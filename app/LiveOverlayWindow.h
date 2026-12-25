#pragma once

#include "system/a11y/OverlayTools.h"
#include "ui/NexaTheme.h"
#include "ui/OverlayScene.h"

#include <QElapsedTimer>
#include <QImage>
#include <QPointer>
#include <QTimer>
#include <QWidget>

class QScreen;

namespace nexa {

// Transparent, frameless, click-through, non-focus-stealing fullscreen overlay window
// (Adapter / View pattern over OverlayScene + OverlayPainter, implementing IOverlaySink).
// Runs a 60 fps animation timer ONLY while active visuals exist and hides when completely idle.
class LiveOverlayWindow : public QWidget, public IOverlaySink {
    Q_OBJECT
public:
    explicit LiveOverlayWindow(QWidget *parent = nullptr);
    ~LiveOverlayWindow() override = default;

    void setTheme(const ThemeTokens &tokens);
    const ThemeTokens &theme() const { return tokens_; }

    void setWatchBorder(bool active, const QString &badge = {});
    void setTargetScreen(QScreen *screen);
    QScreen *targetScreen() const;

    OverlayScene &scene() { return scene_; }
    const OverlayScene &scene() const { return scene_; }

    void clearAll();
    bool isAnimating() const { return timer_.isActive(); }
    QString sceneJson() const;

    // Deterministic offscreen renderer for screenshot QA and unit tests.
    QImage renderToImage(const QSize &size, qint64 nowMs = -1) const;

signals:
    void sceneJsonChanged(const QString &json);

public:
    // IOverlaySink
    void addAnnotation(const OverlayAnnotationRequest &req) override;
    void removeAnnotation(const QString &id);
    void clearAnnotations() override;
    void showClickRipple(QPoint screenPos, QSize refSize) override;
    void showDragTrail(QPoint from, QPoint to, QSize refSize) override;
    void moveAiCursor(QPoint screenPos, QSize refSize, const QString &actionLabel = {}) override;
    void showMultiCursor(int index, QPoint screenPos, QSize refSize, const QString &actionLabel = {}) override;
    void clearMultiCursors() override;
    void hideAiCursor() override;
    QSize overlayScreenSize() const override;

protected:
    void paintEvent(QPaintEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    void attachScreenSignals(QScreen *screen);
    void syncToScreen();
    void syncVisualState();
    void applyPlatformClickThrough();
    bool hasCompositorOverlay() const;
    void pushCompositorScene();
    void clearCompositorScene();
    void notifyRemoteScene(bool force = false);
    void tick();

    OverlayScene scene_;
    ThemeTokens tokens_;
    QPointer<QScreen> screen_;
    bool followPrimary_{true};
    bool compositorActive_{false};
    QString lastCompositorJson_;
    qint64 lastCompositorPushMs_{0};
    QString lastRemoteJson_;
    qint64 lastRemotePushMs_{0};
    QElapsedTimer clock_;
    QTimer timer_;
};

} // namespace nexa
