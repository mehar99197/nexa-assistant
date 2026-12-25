#pragma once

#include "core/agent/ActiveWindowContext.h"

#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <functional>

namespace nexa {

class IScreenReader;

// Cross-platform foreground window observer (Observer / Strategy):
// - Linux: lightweight AT-SPI2 `"windows"` scope via IScreenReader on its worker thread (~2 ms, no full-tree crawl).
// - Windows: Win32 GetForegroundWindow + GetWindowTextW + QueryFullProcessImageNameW.
// Every observation passes through ActiveWindowContext::evaluate (PrivacyShield) in RAM before
// caching or emitting `activeWindowChanged`, and stops completely when disabled in Settings.
class ActiveWindowTracker : public QObject {
    Q_OBJECT
public:
    using ProbeCallback = std::function<void(const QString &appName, const QString &windowTitle)>;
    using ProbeFn = std::function<void(ProbeCallback done)>;
    using Clock = std::function<qint64()>;

    explicit ActiveWindowTracker(IScreenReader *screenReader = nullptr, QObject *parent = nullptr);
    ~ActiveWindowTracker() override = default;

    void setProbe(ProbeFn probe);
    void setClock(Clock clock);
    void setPollIntervalMs(int intervalMs);

    void setEnabled(bool enabled);
    bool isEnabled() const { return enabled_; }

    void setBlockedApps(const QStringList &blockedApps);
    const QStringList &blockedApps() const { return blockedApps_; }

    // Triggers an immediate non-blocking foreground probe when enabled.
    void probeNow();

    const ActiveWindowInfo &current() const { return current_; }

signals:
    void activeWindowChanged(const nexa::ActiveWindowInfo &info);

private:
    void runDefaultProbe(ProbeCallback done);
    void applyObservation(const QString &rawApp, const QString &rawTitle);

    IScreenReader *screenReader_{nullptr};
    ProbeFn customProbe_;
    Clock clock_;
    QStringList blockedApps_;
    QString lastRawApp_;
    QString lastRawTitle_;
    ActiveWindowInfo current_;
    QTimer timer_;
    bool enabled_{false};
    bool probeInFlight_{false};
    quint64 generation_{0};
};

} // namespace nexa
