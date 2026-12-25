#include "system/a11y/ActiveWindowTracker.h"

#include "system/a11y/IScreenReader.h"

#include <QDateTime>
#include <QPointer>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <QFileInfo>
#include <windows.h>
#endif

#include <algorithm>
#include <utility>

using namespace Qt::StringLiterals;

namespace nexa {

ActiveWindowTracker::ActiveWindowTracker(IScreenReader *screenReader, QObject *parent)
    : QObject(parent), screenReader_(screenReader) {
    timer_.setInterval(1'200);
    connect(&timer_, &QTimer::timeout, this, &ActiveWindowTracker::probeNow);
}

void ActiveWindowTracker::setProbe(ProbeFn probe) {
    customProbe_ = std::move(probe);
}

void ActiveWindowTracker::setClock(Clock clock) {
    clock_ = std::move(clock);
}

void ActiveWindowTracker::setPollIntervalMs(int intervalMs) {
    timer_.setInterval(std::max(100, intervalMs));
}

void ActiveWindowTracker::setEnabled(bool enabled) {
    if (enabled_ == enabled) return;
    enabled_ = enabled;
    ++generation_;
    probeInFlight_ = false;
    if (!enabled_) {
        timer_.stop();
        lastRawApp_.clear();
        lastRawTitle_.clear();
        if (!current_.isEmpty()) {
            current_ = {};
            emit activeWindowChanged(current_);
        }
        return;
    }
    probeNow();
    timer_.start();
}

void ActiveWindowTracker::setBlockedApps(const QStringList &blockedApps) {
    if (blockedApps_ == blockedApps) return;
    blockedApps_ = blockedApps;
    if (!enabled_) return;
    if (!lastRawApp_.isEmpty() || !lastRawTitle_.isEmpty()) {
        applyObservation(lastRawApp_, lastRawTitle_);
    } else {
        probeNow();
    }
}

void ActiveWindowTracker::probeNow() {
    if (!enabled_ || probeInFlight_) return;
    probeInFlight_ = true;
    const quint64 gen = generation_;
    const QPointer<ActiveWindowTracker> self(this);

    auto finish = [self, gen](const QString &app, const QString &title) {
        if (!self || gen != self->generation_) return;
        self->probeInFlight_ = false;
        if (!self->enabled_) return;
        self->applyObservation(app, title);
    };

    if (customProbe_) {
        customProbe_(std::move(finish));
        return;
    }
    runDefaultProbe(std::move(finish));
}

void ActiveWindowTracker::runDefaultProbe(ProbeCallback done) {
#ifdef Q_OS_WIN
    Q_UNUSED(screenReader_);
    const HWND fg = ::GetForegroundWindow();
    if (!fg) {
        done({}, {});
        return;
    }
    wchar_t titleBuf[256]{};
    const QString title =
        (::GetWindowTextW(fg, titleBuf, 255) > 0) ? QString::fromWCharArray(titleBuf) : QString();
    QString appName;
    DWORD pid = 0;
    ::GetWindowThreadProcessId(fg, &pid);
    if (pid != 0) {
        if (HANDLE proc = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
            wchar_t exeBuf[MAX_PATH]{};
            DWORD len = MAX_PATH;
            if (::QueryFullProcessImageNameW(proc, 0, exeBuf, &len) && len > 0) {
                appName = QFileInfo(QString::fromWCharArray(exeBuf, int(len))).completeBaseName();
            }
            ::CloseHandle(proc);
        }
    }
    done(appName, title);
#else
    if (!screenReader_ || !screenReader_->isAvailable()) {
        done({}, {});
        return;
    }
    screenReader_->appsForScope(u"windows"_s, [done = std::move(done)](Result<QList<AtspiApp>> apps) {
        if (!apps) {
            done({}, {});
            return;
        }
        const quint64 activeBit = quint64(1) << int(atspi::State::Active);
        for (const AtspiApp &app : apps.value()) {
            for (const atspi::Node &node : app.nodes) {
                if ((node.states & activeBit) == 0) continue;
                if (ActiveWindowContext::isIgnoredApp(app.name, node.name)) continue;
                done(app.name, node.name);
                return;
            }
        }
        done({}, {});
    });
#endif
}

void ActiveWindowTracker::applyObservation(const QString &rawApp, const QString &rawTitle) {
    // When Nexa itself temporarily takes focus (e.g. user clicked Nexa's chat box or summoned
    // Quick Assist), keep the last non-Nexa foreground window if one was observed recently so
    // "help me with this window" or Quick Assist PrivacyShield still knows what was behind Nexa!
    if (ActiveWindowContext::isIgnoredApp(rawApp, rawTitle) && (!rawApp.trimmed().isEmpty())) {
        const QString lower = rawApp.trimmed().toLower();
        if (lower == u"nexa"_s || lower == u"nexa-assistant"_s || lower == u"nexa_assistant"_s
            || lower == u"org.nexa.assistant"_s) {
            return;
        }
    }

    lastRawApp_ = rawApp;
    lastRawTitle_ = rawTitle;
    const qint64 now = clock_ ? clock_() : QDateTime::currentMSecsSinceEpoch();
    ActiveWindowInfo next = ActiveWindowContext::evaluate(rawApp, rawTitle, blockedApps_, now);

    // Avoid noisy timestamp-only signal emissions when app, title, sensitivity, and reason match.
    const bool meaningfulChange = next.appName != current_.appName
                                  || next.windowTitle != current_.windowTitle
                                  || next.sensitive != current_.sensitive
                                  || next.privacyReason != current_.privacyReason;
    current_ = std::move(next);
    if (meaningfulChange) {
        emit activeWindowChanged(current_);
    }
}

} // namespace nexa
