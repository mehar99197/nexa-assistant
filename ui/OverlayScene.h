#pragma once

#include <QColor>
#include <QList>
#include <QPointF>
#include <QRectF>
#include <QSizeF>
#include <QString>
#include <QtGlobal>

namespace nexa {

struct ThemeTokens;

enum class OverlayKind { Box, Circle, Arrow, Callout, Path, ClickRipple, DragTrail, AiCursor };

// One visual annotation or live action feedback item on the fullscreen click-through overlay.
struct OverlayItem {
    QString id;
    OverlayKind kind{OverlayKind::Box};
    QRectF rect;                    // normalized 0..1 OR pixel coords depending on `normalized`
    QPointF from;                   // Arrow / DragTrail start
    QPointF to;                     // Arrow / DragTrail end / ClickRipple center
    QList<QPointF> points;          // Path / Sketch polyline
    QString label;                  // Callout / Box badge text
    QColor color;                   // invalid = use theme accent
    bool normalized{false};         // false = screen pixels in referenceSize; true = 0..1
    QSizeF referenceSize;           // screen/image size the pixel coords belong to
    qint64 createdMs{0};
    int ttlMs{6000};                // 0 = persistent until cleared
};

// Pure scene model (Document / Value-Model pattern) holding active guide annotations, ephemeral
// click ripples / drag trails, and the live-watch border state. Independent of QWidget so painting
// and coordinate math can be tested deterministically offscreen.
class OverlayScene {
public:
    static constexpr int kFadeInMs = 150;
    static constexpr int kFadeOutMs = 350;
    static constexpr int kClickRippleTtlMs = 650;
    static constexpr int kDragTrailTtlMs = 800;
    static constexpr int kCursorGlideMs = 180;
    static constexpr int kCursorIdleTtlMs = 3500;
    static constexpr qsizetype kMaxItems = 128;

    void upsert(OverlayItem item);
    bool remove(const QString &id);
    void clearAnnotations();        // clears Box/Circle/Arrow/Callout/Path (keeps watchBorder)
    void clearAll();
    void addClickRipple(QPointF pos, QSizeF refSize, qint64 nowMs, const QColor &color = {});
    void addDragTrail(QPointF from, QPointF to, QSizeF refSize, qint64 nowMs, const QColor &color = {});
    void setAiCursor(QPointF pos, QSizeF refSize, qint64 nowMs, const QString &actionLabel = {},
                     const QColor &color = {}, const QString &cursorId = {});
    void hideAiCursor(const QString &cursorId = {});
    void hideAllAiCursors();
    void setWatchBorder(bool active, const QString &badgeText = {});
    bool watchBorderActive() const;
    QString watchBorderBadge() const;
    // Removes expired items; returns true if anything still active/animating.
    bool pruneExpired(qint64 nowMs);
    const QList<OverlayItem> &items() const;
    bool hasActiveVisuals() const;

    static QPointF mapPoint(QPointF pt, bool normalized, QSizeF refSize, QSizeF canvasSize);
    static QRectF mapRect(const QRectF &r, bool normalized, QSizeF refSize, QSizeF canvasSize);
    static QPointF cursorPosition(const OverlayItem &item, QSizeF canvasSize, qint64 nowMs);
    static double fadeOpacity(const OverlayItem &item, qint64 nowMs);
    // Serializes the mapped scene at `nowMs` for native compositor renderers (e.g. GNOME Shell overlay).
    QString toJsonString(const QSizeF &canvasSize, const ThemeTokens &tokens, qint64 nowMs) const;

private:
    QList<OverlayItem> items_;
    bool watchBorderActive_{false};
    QString watchBorderBadge_;
    quint64 nextId_{0};
};

} // namespace nexa
