#include "system/input/MouseTakeoverGuard.h"

#include <QCursor>
#include <QDateTime>
#include <QGuiApplication>
#include <QPointer>
#include <QScreen>

#if defined(Q_OS_UNIX) && !defined(Q_OS_ANDROID) && !defined(Q_OS_MACOS)
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#endif

#include <algorithm>
#include <cmath>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr double kSyntheticToleranceCapPx = 24.0;

double distanceBetween(QPoint a, QPoint b) {
    return std::hypot(double(a.x() - b.x()), double(a.y() - b.y()));
}

// Shortest distance from point `p` to the line segment [a, b]. Used to recognize intermediate
// cursor samples sampled mid-flight during a synthetic move or drag.
double distanceToSegment(QPoint p, QPoint a, QPoint b) {
    const double dx = double(b.x() - a.x());
    const double dy = double(b.y() - a.y());
    const double lenSq = dx * dx + dy * dy;
    if (lenSq <= 1e-6) return distanceBetween(p, a);
    const double t = std::clamp(((p.x() - a.x()) * dx + (p.y() - a.y()) * dy) / lenSq, 0.0, 1.0);
    const double projX = a.x() + t * dx;
    const double projY = a.y() + t * dy;
    return std::hypot(double(p.x()) - projX, double(p.y()) - projY);
}

QPoint logicalToPhysical(QPoint logical, QSize physicalScreenSize) {
    const QScreen *screen = QGuiApplication::screenAt(logical);
    if (!screen) screen = QGuiApplication::primaryScreen();
    if (!screen) return logical;
    const QRect geo = screen->geometry();
    if (physicalScreenSize.isValid() && !physicalScreenSize.isEmpty() && geo.width() > 0 && geo.height() > 0) {
        const double sx = double(physicalScreenSize.width()) / double(geo.width());
        const double sy = double(physicalScreenSize.height()) / double(geo.height());
        return QPoint(int(std::lround((logical.x() - geo.x()) * sx)),
                      int(std::lround((logical.y() - geo.y()) * sy)));
    }
    const double dpr = screen->devicePixelRatio();
    if (dpr <= 0.0 || std::abs(dpr - 1.0) < 0.001) return logical;
    const QPoint origin = geo.topLeft();
    return origin + QPoint(int(std::lround((logical.x() - origin.x()) * dpr)),
                           int(std::lround((logical.y() - origin.y()) * dpr)));
}

QPoint physicalCursorPos(QSize physicalScreenSize) {
    return logicalToPhysical(QCursor::pos(), physicalScreenSize);
}

} // namespace

MouseTakeoverGuard::MouseTakeoverGuard(QObject *parent) : QObject(parent) {
    pollTimer_.setInterval(kPollIntervalMs);
    connect(&pollTimer_, &QTimer::timeout, this, &MouseTakeoverGuard::pollCursor);
}

void MouseTakeoverGuard::setEnabled(bool enabled) {
    enabled_ = enabled;
    if (!enabled_) {
        baselinePos_.reset();
    }
}

void MouseTakeoverGuard::setThresholdPx(int px) {
    thresholdPx_ = std::clamp(px, 8, 2000);
}

void MouseTakeoverGuard::setHardcoreLocked(bool locked) {
    hardcoreLocked_ = locked;
}

void MouseTakeoverGuard::setPhysicalScreenSize(QSize physicalSize) {
    if (!physicalSize.isValid() || physicalSize.isEmpty()) return;
    if (physicalScreenSize_ == physicalSize) return;
    physicalScreenSize_ = physicalSize;
    // Reset baseline when coordinate scale changes so the next sample re-anchors cleanly.
    baselinePos_.reset();
}

void MouseTakeoverGuard::startWatching() {
    if (watching_) return;
    watching_ = true;
    baselinePos_.reset();
    lastObservedPos_.reset();
    preSyntheticPos_.reset();
    syntheticTarget_.reset();
    syntheticUntilMs_ = 0;
    gestureGraceUntilMs_ = 0;
    lastSyntheticMs_ = -1;
    lastSampleMs_ = -1;
    ++syntheticGeneration_;
    syntheticGestureDepth_ = 0;
    syntheticArrived_ = false;
    if (QGuiApplication::instance() != nullptr && QGuiApplication::primaryScreen() != nullptr) {
        const QString platform = QGuiApplication::platformName().toLower();
        if (!platform.contains(u"wayland"_s) || platform.contains(u"offscreen"_s)) {
            baselinePos_ = physicalCursorPos(physicalScreenSize_);
            lastObservedPos_ = baselinePos_;
        }
    }
    pollTimer_.start();
}

void MouseTakeoverGuard::stopWatching() {
    if (!watching_) return;
    watching_ = false;
    pollTimer_.stop();
    baselinePos_.reset();
    preSyntheticPos_.reset();
    syntheticTarget_.reset();
    syntheticUntilMs_ = 0;
    gestureGraceUntilMs_ = 0;
    lastSyntheticMs_ = -1;
    lastSampleMs_ = -1;
    ++syntheticGeneration_;
    syntheticGestureDepth_ = 0;
    syntheticArrived_ = false;
}

bool MouseTakeoverGuard::isWatching() const {
    return watching_;
}

void MouseTakeoverGuard::noteSyntheticMove(QPoint screenPos, qint64 nowMs) {
    const qint64 ts = nowMs > 0 ? nowMs : QDateTime::currentMSecsSinceEpoch();
    ++syntheticGeneration_;
    if (syntheticTarget_.has_value() && *syntheticTarget_ != screenPos && ts <= syntheticUntilMs_) {
        preSyntheticPos_ = syntheticTarget_;
    } else if (!syntheticTarget_.has_value() || *syntheticTarget_ != screenPos) {
        preSyntheticPos_ = baselinePos_;
    }
    syntheticTarget_ = screenPos;
    lastSyntheticMs_ = ts;
    syntheticUntilMs_ = ts + kSyntheticSettleMs;
    syntheticArrived_ = false;
}

void MouseTakeoverGuard::beginSyntheticGesture(qint64 nowMs) {
    ++syntheticGestureDepth_;
    ++syntheticGeneration_;
    lastSyntheticMs_ = nowMs > 0 ? nowMs : QDateTime::currentMSecsSinceEpoch();
}

void MouseTakeoverGuard::endSyntheticGesture(std::optional<QPoint> finalScreenPos, qint64 nowMs) {
    if (syntheticGestureDepth_ > 0) --syntheticGestureDepth_;
    ++syntheticGeneration_;
    const qint64 ts = nowMs > 0 ? nowMs : QDateTime::currentMSecsSinceEpoch();
    lastSyntheticMs_ = ts;
    if (syntheticGestureDepth_ == 0) {
        // Give the compositor/Wayland portal time to finish applying absolute + relative motion
        // (and drain in-flight GetPointer replies) before resuming takeover checks.
        gestureGraceUntilMs_ = std::max(gestureGraceUntilMs_, ts + kPostGestureGraceMs);
    }
    if (finalScreenPos.has_value()) {
        noteSyntheticMove(*finalScreenPos, ts);
    } else {
        syntheticUntilMs_ = std::max(syntheticUntilMs_, ts + kSyntheticSettleMs);
    }
}

bool MouseTakeoverGuard::hasRecentSyntheticMove(qint64 windowMs) const {
    if (syntheticGestureDepth_ > 0) return true;
    if (lastSyntheticMs_ < 0) return false;
    const qint64 refMs = lastSampleMs_ >= lastSyntheticMs_ ? lastSampleMs_ : QDateTime::currentMSecsSinceEpoch();
    return (refMs - lastSyntheticMs_) <= windowMs;
}

bool MouseTakeoverGuard::evaluateSample(QPoint physicalPos, qint64 nowMs) {
    lastSampleMs_ = nowMs;
    lastObservedPos_ = physicalPos;
    const bool inGestureOrGrace = syntheticGestureDepth_ > 0 || nowMs <= gestureGraceUntilMs_;
    if (!enabled_ || hardcoreLocked_ || inGestureOrGrace) {
        baselinePos_ = physicalPos;
        if (inGestureOrGrace) {
            preSyntheticPos_.reset();
            syntheticTarget_.reset();
            syntheticArrived_ = false;
        }
        return false;
    }
    if (!baselinePos_.has_value()) {
        baselinePos_ = physicalPos;
        return false;
    }

    const double threshold = double(thresholdPx_);
    const double tolerance = std::min(kSyntheticToleranceCapPx, threshold);

    if (syntheticTarget_.has_value()) {
        const double distToTarget = distanceBetween(physicalPos, *syntheticTarget_);
        const double distToBaseline = distanceBetween(physicalPos, *baselinePos_);

        if (nowMs <= syntheticUntilMs_) {
            // Synthetic pointer reached (or is right next to) its target.
            if (distToTarget <= tolerance) {
                baselinePos_ = physicalPos;
                preSyntheticPos_.reset();
                syntheticArrived_ = true;
                return false;
            }
            // Still near the previous anchor before the OS applies the synthetic move.
            if (distToBaseline <= threshold) {
                return false;
            }
            // In-flight along the synthetic travel or drag segment.
            if (!syntheticArrived_ && preSyntheticPos_.has_value()
                && distanceToSegment(physicalPos, *preSyntheticPos_, *syntheticTarget_) <= tolerance) {
                baselinePos_ = physicalPos;
                return false;
            }
            // Deliberate user movement far away from both baseline and synthetic path.
            const double effectiveDist = std::min(distToBaseline, distToTarget);
            if (effectiveDist > threshold) {
                baselinePos_ = physicalPos;
                preSyntheticPos_.reset();
                syntheticTarget_.reset();
                syntheticArrived_ = false;
                emit userTookOver(physicalPos, effectiveDist);
                return true;
            }
            return false;
        }

        // Settle window has elapsed: if the pointer arrived right at the pending target and was not
        // sampled during the window, adopt it as the new baseline without false-triggering.
        if (!syntheticArrived_ && distToTarget <= tolerance) {
            baselinePos_ = physicalPos;
            preSyntheticPos_.reset();
            syntheticTarget_.reset();
            return false;
        }
        preSyntheticPos_.reset();
        syntheticTarget_.reset();
        syntheticArrived_ = false;
    }

    const double dist = distanceBetween(physicalPos, *baselinePos_);
    if (dist > threshold) {
        baselinePos_ = physicalPos;
        emit userTookOver(physicalPos, dist);
        return true;
    }
    // Keep baselinePos_ anchored so cumulative slow human movement still crosses thresholdPx_.
    return false;
}

void MouseTakeoverGuard::pollCursor() {
    if (!watching_) return;
#if defined(Q_OS_UNIX) && !defined(Q_OS_ANDROID) && !defined(Q_OS_MACOS)
    const QString platform = QGuiApplication::platformName().toLower();
    if (platform.contains(u"wayland"_s) && !platform.contains(u"offscreen"_s)) {
        const QDBusConnection bus = QDBusConnection::sessionBus();
        if (bus.isConnected() && bus.interface()
            && bus.interface()->isServiceRegistered(u"org.nexa.LiveOverlay"_s)) {
            if (dbusQueryInFlight_) return;
            dbusQueryInFlight_ = true;
            QDBusMessage call = QDBusMessage::createMethodCall(u"org.nexa.LiveOverlay"_s, u"/org/nexa/LiveOverlay"_s,
                                                               u"org.nexa.LiveOverlay"_s, u"GetPointer"_s);
            const quint64 reqGen = syntheticGeneration_;
            auto *watcher = new QDBusPendingCallWatcher(bus.asyncCall(call, 200), this);
            const QPointer<MouseTakeoverGuard> self(this);
            connect(watcher, &QDBusPendingCallWatcher::finished, this, [self, reqGen](QDBusPendingCallWatcher *reply) {
                reply->deleteLater();
                if (!self) return;
                self->dbusQueryInFlight_ = false;
                if (!self->watching_) return;
                const QDBusPendingReply<int, int> res = *reply;
                if (!res.isError()) {
                    const QPoint logical(res.argumentAt<0>(), res.argumentAt<1>());
                    const QPoint physical = logicalToPhysical(logical, self->physicalScreenSize_);
                    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
                    if (reqGen != self->syntheticGeneration_) {
                        // Reply belongs to a poll issued before/during a synthetic move — resync only.
                        self->lastSampleMs_ = nowMs;
                        self->lastObservedPos_ = physical;
                        self->baselinePos_ = physical;
                        return;
                    }
                    self->evaluateSample(physical, nowMs);
                }
            });
            return;
        }
        // Without org.nexa.LiveOverlay on Wayland, QCursor::pos() only reports stale/window-local
        // coordinates that jump whenever entering/leaving Nexa's HUD bar — skip polling until the
        // compositor extension is active.
        return;
    }
#endif
    evaluateSample(physicalCursorPos(physicalScreenSize_), QDateTime::currentMSecsSinceEpoch());
}

} // namespace nexa
