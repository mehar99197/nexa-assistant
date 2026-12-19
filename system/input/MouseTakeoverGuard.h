#pragma once

#include <QObject>
#include <QPoint>
#include <QSize>
#include <QTimer>

#include <optional>

namespace nexa {

// Guard observing physical cursor movement during Live Mode to auto-pause agent actions when the
// user deliberately takes back the mouse. Ignores Nexa's own synthetic pointer moves within a
// short settle window + distance tolerance, and suppresses takeover completely during Hardcore Mode.
class MouseTakeoverGuard : public QObject {
    Q_OBJECT
public:
    static constexpr int kDefaultThresholdPx = 48;
    static constexpr int kPollIntervalMs = 50;
    static constexpr qint64 kSyntheticSettleMs = 600;
    static constexpr qint64 kPostGestureGraceMs = 450;

    explicit MouseTakeoverGuard(QObject *parent = nullptr);

    void setEnabled(bool enabled);
    void setThresholdPx(int px);
    void setHardcoreLocked(bool locked);
    // Supplies exact physical framebuffer size (e.g. 1920x1080 from ScreenStream::realSize) so
    // Wayland logical pointer coordinates (e.g. 1536x864 at 125% fractional scaling) convert to
    // exact physical pixels instead of Qt Wayland's rounded integer devicePixelRatio (2.0).
    void setPhysicalScreenSize(QSize physicalSize);
    std::optional<QPoint> lastPhysicalPosition() const { return lastObservedPos_; }
    void startWatching();
    void stopWatching();
    bool isWatching() const;

    // Called right before/after Nexa moves the pointer synthetically so self-moves are ignored.
    void noteSyntheticMove(QPoint screenPos, qint64 nowMs = 0);
    // Wraps a multi-step synthetic gesture (e.g. multi-hop D-Bus drag) so intermediate pointer
    // samples during the gesture never false-trigger takeover, even if the gesture exceeds 350 ms.
    void beginSyntheticGesture(qint64 nowMs = 0);
    void endSyntheticGesture(std::optional<QPoint> finalScreenPos = std::nullopt, qint64 nowMs = 0);
    // True when Nexa issued a synthetic pointer move within `windowMs` of the last sample/call.
    bool hasRecentSyntheticMove(qint64 windowMs = 3000) const;

    // Pure filter usable in unit tests without OS cursor polling. Returns true (and emits
    // userTookOver) when deliberate physical movement exceeds thresholdPx_.
    bool evaluateSample(QPoint physicalPos, qint64 nowMs);

signals:
    void userTookOver(QPoint position, double distancePx);

private:
    void pollCursor();

    bool enabled_{true};
    int thresholdPx_{kDefaultThresholdPx};
    bool hardcoreLocked_{false};
    bool watching_{false};

    std::optional<QPoint> baselinePos_;
    std::optional<QPoint> lastObservedPos_;
    std::optional<QPoint> preSyntheticPos_;
    std::optional<QPoint> syntheticTarget_;
    QSize physicalScreenSize_;
    qint64 syntheticUntilMs_{0};
    qint64 gestureGraceUntilMs_{0};
    qint64 lastSyntheticMs_{-1};
    qint64 lastSampleMs_{-1};
    quint64 syntheticGeneration_{0};
    int syntheticGestureDepth_{0};
    bool syntheticArrived_{false};
    bool dbusQueryInFlight_{false};

    QTimer pollTimer_;
};

} // namespace nexa
