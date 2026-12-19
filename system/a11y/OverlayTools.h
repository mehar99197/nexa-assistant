#pragma once

#include <QList>
#include <QPoint>
#include <QPointF>
#include <QSize>
#include <QString>

#include <functional>

namespace nexa {

class ToolRegistry;

// Pure description of one visual guide annotation sent from the model to the screen overlay.
// Lives in nexa_system with zero ui/ or app/ dependencies.
struct OverlayAnnotationRequest {
    QString id;
    QString kind;                   // box | circle | arrow | callout | path
    double x{0}, y{0}, w{0}, h{0};
    double toX{0}, toY{0};
    QList<QPointF> points;
    QString label;
    QString colorHex;
    bool normalized{false};
    QSize referenceSize;
    int ttlMs{8000};
};

// Sink interface (Observer / Bridge pattern) implemented by app/LiveOverlayWindow so system/
// tools can project visual guide annotations and action ripples without depending on QtWidgets.
class IOverlaySink {
public:
    virtual ~IOverlaySink() = default;
    virtual void addAnnotation(const OverlayAnnotationRequest &req) = 0;
    virtual void clearAnnotations() = 0;
    virtual void showClickRipple(QPoint screenPos, QSize refSize) = 0;
    virtual void showDragTrail(QPoint from, QPoint to, QSize refSize) = 0;
    virtual void moveAiCursor(QPoint screenPos, QSize refSize, const QString &actionLabel = {}) {
        Q_UNUSED(screenPos)
        Q_UNUSED(refSize)
        Q_UNUSED(actionLabel)
    }
    virtual void showMultiCursor(int index, QPoint screenPos, QSize refSize, const QString &actionLabel = {}) {
        Q_UNUSED(index)
        moveAiCursor(screenPos, refSize, actionLabel);
    }
    virtual void clearMultiCursors() {}
    virtual void hideAiCursor() {}
    virtual QSize overlayScreenSize() const = 0;
};

// Target memory for the last Guide-mode annotation so "do it for me" handoff knows where to act.
struct LastGuidedTarget {
    QPoint center;
    QSize referenceSize;
    QString label;
    QString kind;
};

// Registers `overlay_annotate` and `overlay_clear` (both non-mutating, non-privileged — safe in
// Act and Guide modes alike). Optional `imageSizeProvider` supplies the latest attached frame's
// image dimensions so pixel coordinates read off the downscaled Live image map 1:1 onto the screen.
void registerOverlayTools(ToolRegistry &registry, IOverlaySink *sink,
                          std::function<bool()> allowed,
                          std::function<void(const LastGuidedTarget &)> onGuidedTarget = {},
                          std::function<QSize()> imageSizeProvider = {});

} // namespace nexa
