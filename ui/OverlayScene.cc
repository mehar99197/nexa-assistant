#include "ui/OverlayScene.h"

#include "ui/NexaTheme.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <cmath>
#include <utility>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

bool isAnnotationKind(OverlayKind kind) {
    switch (kind) {
    case OverlayKind::Box:
    case OverlayKind::Circle:
    case OverlayKind::Arrow:
    case OverlayKind::Callout:
    case OverlayKind::Path:
        return true;
    case OverlayKind::ClickRipple:
    case OverlayKind::DragTrail:
    case OverlayKind::AiCursor:
        return false;
    }
    return false;
}

const QString kAiCursorId = QStringLiteral("nexa-ai-cursor");

QString kindName(OverlayKind kind) {
    switch (kind) {
    case OverlayKind::Box: return u"box"_s;
    case OverlayKind::Circle: return u"circle"_s;
    case OverlayKind::Arrow: return u"arrow"_s;
    case OverlayKind::Callout: return u"callout"_s;
    case OverlayKind::Path: return u"path"_s;
    case OverlayKind::ClickRipple: return u"ripple"_s;
    case OverlayKind::DragTrail: return u"drag"_s;
    case OverlayKind::AiCursor: return u"cursor"_s;
    }
    return u"box"_s;
}

double finiteOrZero(double value) {
    return std::isfinite(value) ? value : 0.0;
}

} // namespace

void OverlayScene::upsert(OverlayItem item) {
    if (item.id.trimmed().isEmpty()) {
        item.id = u"overlay-%1"_s.arg(++nextId_);
    }
    for (OverlayItem &existing : items_) {
        if (existing.id == item.id) {
            existing = std::move(item);
            return;
        }
    }
    if (items_.size() >= kMaxItems) {
        items_.removeFirst();
    }
    items_.append(std::move(item));
}

bool OverlayScene::remove(const QString &id) {
    for (qsizetype i = 0; i < items_.size(); ++i) {
        if (items_.at(i).id == id) {
            items_.removeAt(i);
            return true;
        }
    }
    return false;
}

void OverlayScene::clearAnnotations() {
    items_.removeIf([](const OverlayItem &item) { return isAnnotationKind(item.kind); });
}

void OverlayScene::clearAll() {
    items_.clear();
    watchBorderActive_ = false;
    watchBorderBadge_.clear();
}

void OverlayScene::addClickRipple(QPointF pos, QSizeF refSize, qint64 nowMs, const QColor &color) {
    OverlayItem item;
    item.id = u"ripple-%1"_s.arg(++nextId_);
    item.kind = OverlayKind::ClickRipple;
    item.from = pos;
    item.to = pos;
    item.color = color;
    item.normalized = false;
    item.referenceSize = refSize;
    item.createdMs = nowMs;
    item.ttlMs = kClickRippleTtlMs;
    upsert(std::move(item));
}

void OverlayScene::addDragTrail(QPointF from, QPointF to, QSizeF refSize, qint64 nowMs, const QColor &color) {
    OverlayItem item;
    item.id = u"drag-%1"_s.arg(++nextId_);
    item.kind = OverlayKind::DragTrail;
    item.from = from;
    item.to = to;
    item.color = color;
    item.normalized = false;
    item.referenceSize = refSize;
    item.createdMs = nowMs;
    item.ttlMs = kDragTrailTtlMs;
    upsert(std::move(item));
}

void OverlayScene::setAiCursor(QPointF pos, QSizeF refSize, qint64 nowMs, const QString &actionLabel,
                               const QColor &color, const QString &cursorId) {
    const QString id = cursorId.trimmed().isEmpty() ? kAiCursorId : cursorId.trimmed();
    QPointF startPos = pos;
    for (const OverlayItem &existing : items_) {
        if (existing.id == id && existing.kind == OverlayKind::AiCursor) {
            if (existing.referenceSize == refSize && !existing.normalized) {
                startPos = cursorPosition(existing, refSize, nowMs);
            } else {
                startPos = existing.to;
            }
            break;
        }
    }
    OverlayItem item;
    item.id = id;
    item.kind = OverlayKind::AiCursor;
    item.from = startPos;
    item.to = pos;
    item.label = actionLabel;
    item.color = color;
    item.normalized = false;
    item.referenceSize = refSize;
    item.createdMs = nowMs;
    item.ttlMs = kCursorIdleTtlMs;
    upsert(std::move(item));
}

void OverlayScene::hideAiCursor(const QString &cursorId) {
    const QString id = cursorId.trimmed().isEmpty() ? kAiCursorId : cursorId.trimmed();
    remove(id);
}

void OverlayScene::hideAllAiCursors() {
    items_.removeIf([](const OverlayItem &item) { return item.kind == OverlayKind::AiCursor; });
}

void OverlayScene::setWatchBorder(bool active, const QString &badgeText) {
    watchBorderActive_ = active;
    watchBorderBadge_ = active ? badgeText : QString();
}

bool OverlayScene::watchBorderActive() const {
    return watchBorderActive_;
}

QString OverlayScene::watchBorderBadge() const {
    return watchBorderBadge_;
}

bool OverlayScene::pruneExpired(qint64 nowMs) {
    items_.removeIf([nowMs](const OverlayItem &item) {
        return item.ttlMs > 0 && (nowMs - item.createdMs) >= item.ttlMs;
    });
    return hasActiveVisuals();
}

const QList<OverlayItem> &OverlayScene::items() const {
    return items_;
}

bool OverlayScene::hasActiveVisuals() const {
    return watchBorderActive_ || !items_.isEmpty();
}

QPointF OverlayScene::mapPoint(QPointF pt, bool normalized, QSizeF refSize, QSizeF canvasSize) {
    const double cw = finiteOrZero(canvasSize.width());
    const double ch = finiteOrZero(canvasSize.height());
    if (cw <= 0.0 || ch <= 0.0) return QPointF(0.0, 0.0);

    const double px = finiteOrZero(pt.x());
    const double py = finiteOrZero(pt.y());
    if (normalized) {
        return QPointF(px * cw, py * ch);
    }

    const double rw = finiteOrZero(refSize.width());
    const double rh = finiteOrZero(refSize.height());
    if (rw > 0.0 && rh > 0.0) {
        return QPointF(px * (cw / rw), py * (ch / rh));
    }
    return QPointF(px, py);
}

QRectF OverlayScene::mapRect(const QRectF &r, bool normalized, QSizeF refSize, QSizeF canvasSize) {
    const QRectF nr = r.normalized();
    const QPointF topLeft = mapPoint(nr.topLeft(), normalized, refSize, canvasSize);
    const QPointF bottomRight = mapPoint(nr.bottomRight(), normalized, refSize, canvasSize);
    return QRectF(topLeft, bottomRight);
}

QPointF OverlayScene::cursorPosition(const OverlayItem &item, QSizeF canvasSize, qint64 nowMs) {
    const QPointF from = mapPoint(item.from, item.normalized, item.referenceSize, canvasSize);
    const QPointF to = mapPoint(item.to, item.normalized, item.referenceSize, canvasSize);
    const double t = std::clamp(double(nowMs - item.createdMs) / double(kCursorGlideMs), 0.0, 1.0);
    // Ease-out cubic glide for crisp Skydive pointer motion.
    const double eased = 1.0 - std::pow(1.0 - t, 3.0);
    return QPointF(from.x() + (to.x() - from.x()) * eased, from.y() + (to.y() - from.y()) * eased);
}

QString OverlayScene::toJsonString(const QSizeF &canvasSize, const ThemeTokens &tokens, qint64 nowMs) const {
    const QColor defaultAccent = tokens.act.isValid() ? tokens.act : QColor(0x38, 0xbd, 0xf8);
    const QColor panelColor = tokens.panel.isValid() ? tokens.panel : QColor(0x0f, 0x17, 0x2a);
    const QColor textColor = tokens.text.isValid() ? tokens.text : QColor(0xf8, 0xfa, 0xfc);

    QJsonObject root;
    root.insert(u"watchBorder"_s, watchBorderActive_);
    root.insert(u"watchBadge"_s, watchBorderBadge_.isEmpty() ? u"NEXA LIVE · WATCHING"_s : watchBorderBadge_);
    root.insert(u"accent"_s, defaultAccent.name(QColor::HexRgb));
    root.insert(u"panel"_s, panelColor.name(QColor::HexRgb));
    root.insert(u"text"_s, textColor.name(QColor::HexRgb));
    root.insert(u"canvasW"_s, canvasSize.width());
    root.insert(u"canvasH"_s, canvasSize.height());

    QJsonArray arr;
    for (const OverlayItem &item : items_) {
        const double opacity = fadeOpacity(item, nowMs);
        if (opacity <= 0.001) continue;
        QJsonObject obj;
        obj.insert(u"id"_s, item.id);
        obj.insert(u"kind"_s, kindName(item.kind));
        obj.insert(u"opacity"_s, opacity);
        obj.insert(u"color"_s, (item.color.isValid() ? item.color : defaultAccent).name(QColor::HexRgb));
        if (!item.label.isEmpty()) obj.insert(u"label"_s, item.label);

        if (item.kind == OverlayKind::Box || item.kind == OverlayKind::Circle || item.kind == OverlayKind::Callout) {
            const QRectF r = mapRect(item.rect, item.normalized, item.referenceSize, canvasSize);
            obj.insert(u"x"_s, r.x());
            obj.insert(u"y"_s, r.y());
            obj.insert(u"w"_s, r.width());
            obj.insert(u"h"_s, r.height());
            const QPointF p = mapPoint(item.to, item.normalized, item.referenceSize, canvasSize);
            obj.insert(u"toX"_s, p.x());
            obj.insert(u"toY"_s, p.y());
        } else if (item.kind == OverlayKind::Arrow || item.kind == OverlayKind::DragTrail) {
            const QPointF from = mapPoint(item.from, item.normalized, item.referenceSize, canvasSize);
            const QPointF to = mapPoint(item.to, item.normalized, item.referenceSize, canvasSize);
            obj.insert(u"x"_s, from.x());
            obj.insert(u"y"_s, from.y());
            obj.insert(u"toX"_s, to.x());
            obj.insert(u"toY"_s, to.y());
        } else if (item.kind == OverlayKind::ClickRipple) {
            const QPointF p = mapPoint(item.to, item.normalized, item.referenceSize, canvasSize);
            const double progress =
                std::clamp(double(nowMs - item.createdMs) / double(std::max(1, item.ttlMs)), 0.0, 1.0);
            obj.insert(u"x"_s, p.x());
            obj.insert(u"y"_s, p.y());
            obj.insert(u"progress"_s, progress);
        } else if (item.kind == OverlayKind::AiCursor) {
            const QPointF p = cursorPosition(item, canvasSize, nowMs);
            obj.insert(u"x"_s, p.x());
            obj.insert(u"y"_s, p.y());
        } else if (item.kind == OverlayKind::Path) {
            QJsonArray pts;
            for (const QPointF &raw : item.points) {
                const QPointF mp = mapPoint(raw, item.normalized, item.referenceSize, canvasSize);
                pts.append(QJsonArray{mp.x(), mp.y()});
            }
            obj.insert(u"points"_s, pts);
        }
        arr.append(obj);
    }
    root.insert(u"items"_s, arr);
    return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact));
}

double OverlayScene::fadeOpacity(const OverlayItem &item, qint64 nowMs) {
    const qint64 elapsed = nowMs - item.createdMs;
    if (elapsed < 0) return 0.0;
    if (item.ttlMs > 0 && elapsed >= item.ttlMs) return 0.0;

    if (item.kind == OverlayKind::ClickRipple) {
        if (item.ttlMs <= 0) return 1.0;
        const double progress = double(elapsed) / double(item.ttlMs);
        return std::clamp(1.0 - progress, 0.0, 1.0);
    }

    if (item.kind == OverlayKind::DragTrail) {
        if (item.ttlMs <= 0) return 1.0;
        const qint64 remaining = item.ttlMs - elapsed;
        const int outWindow = std::min(item.ttlMs, kFadeOutMs);
        return std::clamp(double(remaining) / double(std::max(1, outWindow)), 0.0, 1.0);
    }

    const double fadeIn = std::clamp(double(elapsed) / double(kFadeInMs), 0.0, 1.0);
    double fadeOut = 1.0;
    if (item.ttlMs > 0) {
        const qint64 remaining = item.ttlMs - elapsed;
        fadeOut = std::clamp(double(remaining) / double(kFadeOutMs), 0.0, 1.0);
    }
    return std::min(fadeIn, fadeOut);
}

} // namespace nexa
