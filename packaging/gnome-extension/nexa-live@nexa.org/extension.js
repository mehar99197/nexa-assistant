import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import Meta from 'gi://Meta';
import St from 'gi://St';
import Cairo from 'gi://cairo';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';

const DBUS_IFACE = `
<node>
  <interface name="org.nexa.LiveOverlay">
    <method name="SetScene">
      <arg type="s" direction="in" name="sceneJson"/>
    </method>
    <method name="Clear"/>
    <method name="PinHudWindow">
      <arg type="s" direction="in" name="title"/>
      <arg type="i" direction="in" name="marginTop"/>
    </method>
    <method name="GetPointer">
      <arg type="i" direction="out" name="x"/>
      <arg type="i" direction="out" name="y"/>
    </method>
  </interface>
</node>`;

function parseHexColor(hex, fallback) {
    if (!hex || typeof hex !== 'string') return fallback;
    const clean = hex.replace(/^#/, '');
    if (clean.length !== 6) return fallback;
    const r = parseInt(clean.slice(0, 2), 16) / 255.0;
    const g = parseInt(clean.slice(2, 4), 16) / 255.0;
    const b = parseInt(clean.slice(4, 6), 16) / 255.0;
    if (Number.isNaN(r) || Number.isNaN(g) || Number.isNaN(b)) return fallback;
    return [r, g, b];
}

function roundedRect(cr, x, y, w, h, r) {
    const rad = Math.max(0, Math.min(r, w / 2, h / 2));
    cr.newSubPath();
    cr.arc(x + w - rad, y + rad, rad, -Math.PI / 2, 0);
    cr.arc(x + w - rad, y + h - rad, rad, 0, Math.PI / 2);
    cr.arc(x + rad, y + h - rad, rad, Math.PI / 2, Math.PI);
    cr.arc(x + rad, y + rad, rad, Math.PI, (3 * Math.PI) / 2);
    cr.closePath();
}

export default class NexaLiveExtension extends Extension {
    enable() {
        this._scene = null;
        this._hudTitle = null;
        this._hudMarginTop = 16;
        this._area = new St.DrawingArea({
            reactive: false,
            can_focus: false,
            visible: false,
        });
        this._area.connect('repaint', area => this._repaint(area));
        Main.layoutManager.uiGroup.add_child(this._area);
        this._syncMonitorGeometry();

        this._monitorsChangedId = Main.layoutManager.connect('monitors-changed', () => {
            this._syncMonitorGeometry();
        });
        this._windowCreatedId = global.display.connect('window-created', (_d, win) => {
            this._maybePinWindow(win, true);
        });

        this._dbus = Gio.DBusExportedObject.wrapJSObject(DBUS_IFACE, this);
        this._dbus.export(Gio.DBus.session, '/org/nexa/LiveOverlay');
        this._busNameId = Gio.bus_own_name_on_connection(
            Gio.DBus.session,
            'org.nexa.LiveOverlay',
            Gio.BusNameOwnerFlags.REPLACE,
            null,
            null,
        );
    }

    disable() {
        if (this._busNameId) {
            Gio.bus_unown_name(this._busNameId);
            this._busNameId = 0;
        }
        if (this._dbus) {
            this._dbus.unexport();
            this._dbus = null;
        }
        if (this._monitorsChangedId) {
            Main.layoutManager.disconnect(this._monitorsChangedId);
            this._monitorsChangedId = 0;
        }
        if (this._windowCreatedId) {
            global.display.disconnect(this._windowCreatedId);
            this._windowCreatedId = 0;
        }
        if (this._area) {
            this._area.destroy();
            this._area = null;
        }
        this._scene = null;
        this._hudTitle = null;
    }

    SetScene(sceneJson) {
        try {
            this._scene = JSON.parse(sceneJson);
        } catch (_e) {
            return;
        }
        const hasVisuals = Boolean(this._scene?.watchBorder) || (Array.isArray(this._scene?.items) && this._scene.items.length > 0);
        if (!hasVisuals) {
            this.Clear();
            return;
        }
        this._syncMonitorGeometry();
        if (!this._area.visible) {
            this._area.show();
        }
        Main.layoutManager.uiGroup.set_child_above_sibling(this._area, null);
        this._area.queue_repaint();
    }

    Clear() {
        this._scene = null;
        if (this._area) {
            this._area.hide();
        }
    }

    PinHudWindow(title, marginTop) {
        this._hudTitle = title || 'Nexa Live';
        this._hudMarginTop = typeof marginTop === 'number' ? marginTop : 16;
        for (const actor of global.get_window_actors()) {
            const win = actor.meta_window;
            if (win) this._maybePinWindow(win, false);
        }
    }

    GetPointer() {
        const [x, y] = global.get_pointer();
        return [Math.round(x), Math.round(y)];
    }

    _syncMonitorGeometry() {
        const mon = Main.layoutManager.primaryMonitor;
        if (!mon || !this._area) return;
        this._area.set_position(mon.x, mon.y);
        this._area.set_size(mon.width, mon.height);
    }

    _maybePinWindow(win, delayForMap) {
        if (!win || !this._hudTitle) return;
        const applyPin = () => {
            if (!win || win.get_title() !== this._hudTitle) return;
            try {
                win.make_above();
                win.stick();
                const mon = Main.layoutManager.primaryMonitor;
                if (mon) {
                    const rect = win.get_frame_rect();
                    const w = rect.width > 100 ? rect.width : 820;
                    const targetX = mon.x + Math.max(0, Math.round((mon.width - w) / 2));
                    const targetY = mon.y + Math.max(4, this._hudMarginTop);
                    win.move_frame(true, targetX, targetY);
                }
            } catch (_e) {
                // Window may already have been unmanaged.
            }
        };
        if (delayForMap) {
            GLib.timeout_add(GLib.PRIORITY_DEFAULT, 80, () => {
                applyPin();
                return GLib.SOURCE_REMOVE;
            });
        } else {
            applyPin();
        }
    }

    _repaint(area) {
        const cr = area.get_context();
        const [w, h] = area.get_surface_size();
        cr.setOperator(Cairo.Operator.CLEAR);
        cr.paint();
        cr.setOperator(Cairo.Operator.OVER);

        const scene = this._scene;
        if (!scene) return;

        const sx = scene.canvasW > 0 ? w / scene.canvasW : 1.0;
        const sy = scene.canvasH > 0 ? h / scene.canvasH : 1.0;
        const accent = parseHexColor(scene.accent, [0.22, 0.74, 0.97]);
        const panel = parseHexColor(scene.panel, [0.06, 0.09, 0.16]);
        const textCol = parseHexColor(scene.text, [0.97, 0.98, 0.99]);

        if (scene.watchBorder) {
            cr.save();
            cr.setSourceRGBA(accent[0], accent[1], accent[2], 0.20);
            cr.setLineWidth(8);
            cr.rectangle(4, 4, w - 8, h - 8);
            cr.stroke();
            cr.setSourceRGBA(accent[0], accent[1], accent[2], 0.78);
            cr.setLineWidth(2.5);
            cr.rectangle(1.5, 1.5, w - 3, h - 3);
            cr.stroke();

            const badge = scene.watchBadge || 'NEXA LIVE';
            cr.selectFontFace('Sans', Cairo.FontSlant.NORMAL, Cairo.FontWeight.BOLD);
            cr.setFontSize(11);
            const ext = cr.textExtents(badge);
            const bw = ext.width + 26;
            const bh = 24;
            const bx = w - bw - 14;
            const by = 14;
            roundedRect(cr, bx, by, bw, bh, bh / 2);
            cr.setSourceRGBA(panel[0], panel[1], panel[2], 0.90);
            cr.fillPreserve();
            cr.setSourceRGBA(accent[0], accent[1], accent[2], 0.85);
            cr.setLineWidth(1.3);
            cr.stroke();
            cr.arc(bx + 11, by + bh / 2, 3.8, 0, Math.PI * 2);
            cr.setSourceRGBA(accent[0], accent[1], accent[2], 1.0);
            cr.fill();
            cr.setSourceRGBA(textCol[0], textCol[1], textCol[2], 0.96);
            cr.moveTo(bx + 20, by + 16);
            cr.showText(badge);
            cr.restore();
        }

        const items = Array.isArray(scene.items) ? scene.items : [];
        for (const item of items) {
            const op = typeof item.opacity === 'number' ? item.opacity : 1.0;
            if (op <= 0.01) continue;
            const col = parseHexColor(item.color, accent);
            cr.save();
            switch (item.kind) {
            case 'box': {
                const x = item.x * sx, y = item.y * sy, rw = item.w * sx, rh = item.h * sy;
                roundedRect(cr, x, y, rw, rh, 8);
                cr.setSourceRGBA(col[0], col[1], col[2], 0.14 * op);
                cr.fillPreserve();
                cr.setSourceRGBA(col[0], col[1], col[2], 0.92 * op);
                cr.setLineWidth(2.6);
                cr.stroke();
                if (item.label) this._drawPill(cr, x + rw / 2, Math.max(24, y - 16), item.label, col, panel, textCol, op);
                break;
            }
            case 'circle': {
                const cx = (item.x + item.w / 2) * sx;
                const cy = (item.y + item.h / 2) * sy;
                const r = Math.max(14, (Math.max(item.w, item.h) / 2) * Math.min(sx, sy));
                cr.arc(cx, cy, r, 0, Math.PI * 2);
                cr.setSourceRGBA(col[0], col[1], col[2], 0.14 * op);
                cr.fillPreserve();
                cr.setSourceRGBA(col[0], col[1], col[2], 0.94 * op);
                cr.setLineWidth(2.8);
                cr.stroke();
                if (item.label) this._drawPill(cr, cx, Math.max(24, cy - r - 16), item.label, col, panel, textCol, op);
                break;
            }
            case 'arrow': {
                const x1 = item.x * sx, y1 = item.y * sy, x2 = item.toX * sx, y2 = item.toY * sy;
                const ang = Math.atan2(y2 - y1, x2 - x1);
                cr.setLineCap(Cairo.LineCap.ROUND);
                cr.setSourceRGBA(col[0], col[1], col[2], 0.95 * op);
                cr.setLineWidth(3.4);
                cr.moveTo(x1, y1);
                cr.lineTo(x2, y2);
                cr.stroke();
                const hl = 15;
                cr.moveTo(x2 - hl * Math.cos(ang - 0.5), y2 - hl * Math.sin(ang - 0.5));
                cr.lineTo(x2, y2);
                cr.lineTo(x2 - hl * Math.cos(ang + 0.5), y2 - hl * Math.sin(ang + 0.5));
                cr.stroke();
                if (item.label) this._drawPill(cr, x1, Math.max(24, y1 - 16), item.label, col, panel, textCol, op);
                break;
            }
            case 'callout': {
                const ax = (item.w > 0 ? item.x + item.w / 2 : item.toX) * sx;
                const ay = (item.h > 0 ? item.y + item.h / 2 : item.toY) * sy;
                cr.arc(ax, ay, 5, 0, Math.PI * 2);
                cr.setSourceRGBA(col[0], col[1], col[2], 0.96 * op);
                cr.fill();
                this._drawPill(cr, ax, Math.max(28, ay - 28), item.label || 'Here', col, panel, textCol, op);
                break;
            }
            case 'path': {
                if (Array.isArray(item.points) && item.points.length >= 2) {
                    cr.setLineCap(Cairo.LineCap.ROUND);
                    cr.setLineJoin(Cairo.LineJoin.ROUND);
                    cr.setSourceRGBA(col[0], col[1], col[2], 0.92 * op);
                    cr.setLineWidth(3.0);
                    cr.moveTo(item.points[0][0] * sx, item.points[0][1] * sy);
                    for (let i = 1; i < item.points.length; i++) {
                        cr.lineTo(item.points[i][0] * sx, item.points[i][1] * sy);
                    }
                    cr.stroke();
                }
                break;
            }
            case 'ripple': {
                const rx = item.x * sx, ry = item.y * sy;
                const p = typeof item.progress === 'number' ? item.progress : 0.3;
                const rad = 8 + 30 * p;
                cr.arc(rx, ry, rad, 0, Math.PI * 2);
                cr.setSourceRGBA(col[0], col[1], col[2], 0.85 * op);
                cr.setLineWidth(2.6);
                cr.stroke();
                cr.arc(rx, ry, 5, 0, Math.PI * 2);
                cr.setSourceRGBA(col[0], col[1], col[2], 0.65 * op);
                cr.fill();
                break;
            }
            case 'drag': {
                const x1 = item.x * sx, y1 = item.y * sy, x2 = item.toX * sx, y2 = item.toY * sy;
                cr.setLineCap(Cairo.LineCap.ROUND);
                cr.setDash([7, 5], 0);
                cr.setSourceRGBA(col[0], col[1], col[2], 0.9 * op);
                cr.setLineWidth(3.0);
                cr.moveTo(x1, y1);
                cr.lineTo(x2, y2);
                cr.stroke();
                break;
            }
            case 'cursor': {
                const cx = item.x * sx, cy = item.y * sy;
                cr.arc(cx, cy, 11, 0, Math.PI * 2);
                cr.setSourceRGBA(col[0], col[1], col[2], 0.24 * op);
                cr.fill();
                cr.moveTo(cx, cy);
                cr.lineTo(cx, cy + 22);
                cr.lineTo(cx + 5.5, cy + 16.5);
                cr.lineTo(cx + 10.5, cy + 25);
                cr.lineTo(cx + 13.8, cy + 23.2);
                cr.lineTo(cx + 8.8, cy + 15);
                cr.lineTo(cx + 16, cy + 14.5);
                cr.closePath();
                cr.setSourceRGBA(col[0], col[1], col[2], 0.96 * op);
                cr.fillPreserve();
                cr.setSourceRGBA(textCol[0], textCol[1], textCol[2], 0.96 * op);
                cr.setLineWidth(1.5);
                cr.stroke();
                const tag = item.label ? `NEXA · ${item.label}` : 'NEXA';
                this._drawPill(cr, cx + 48, cy + 26, tag, col, panel, textCol, op);
                break;
            }
            }
            cr.restore();
        }
    }

    _drawPill(cr, centerX, centerY, text, accent, panel, textCol, op) {
        cr.selectFontFace('Sans', Cairo.FontSlant.NORMAL, Cairo.FontWeight.BOLD);
        cr.setFontSize(12);
        const ext = cr.textExtents(text);
        const pw = ext.width + 18;
        const ph = 24;
        const x = Math.max(8, centerX - pw / 2);
        const y = Math.max(8, centerY - ph / 2);
        roundedRect(cr, x, y, pw, ph, ph / 2);
        cr.setSourceRGBA(panel[0], panel[1], panel[2], 0.94 * op);
        cr.fillPreserve();
        cr.setSourceRGBA(accent[0], accent[1], accent[2], 0.88 * op);
        cr.setLineWidth(1.4);
        cr.stroke();
        cr.setSourceRGBA(textCol[0], textCol[1], textCol[2], 0.98 * op);
        cr.moveTo(x + 9, y + 16);
        cr.showText(text);
    }
}
