#pragma once

#include "core/Result.h"

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <QTimer>

#include <functional>
#include <optional>

namespace nexa {

class HttpClient;

enum class ProactiveKind {
    Timer,      // countdown timer ("in 5 minutes")
    Reminder,   // persistent one-shot reminder at a wall-clock time
    Routine,    // recurring 5-field cron or daily "HH:MM" schedule
    Watcher,    // background event monitor (process, build, battery, url)
};

enum class ProactiveAction {
    Notify,     // spoken + desktop tray + chat + paired Phone/Web Remote alert
    Prompt,     // run an unattended AI prompt under Safe-Unattended Policy
    Skill,      // trigger a named skill (optionally with extra instructions) under Safe-Unattended Policy
};

QString proactiveKindKey(ProactiveKind kind);
ProactiveKind proactiveKindFromKey(const QString &key);
QString proactiveActionKey(ProactiveAction action);
ProactiveAction proactiveActionFromKey(const QString &key);

struct ProactiveItem {
    QString id;
    ProactiveKind kind{ProactiveKind::Timer};
    QString label;
    ProactiveAction action{ProactiveAction::Notify};
    QString payload;            // message (Notify), prompt (Prompt), or "skill_name[: args]" (Skill)
    bool enabled{true};
    qint64 createdMs{0};
    qint64 dueAtMs{0};          // Timer, Reminder, Routine: next fire epoch ms
    qint64 lastRunMs{0};
    int durationSec{0};         // Timer: original duration in seconds
    QString schedule;           // Routine: "HH:MM", "daily HH:MM", "@hourly", "@daily", or 5-field cron
    QString watcherKind;        // Watcher: "process" | "build" | "battery" | "url"
    QString watcherTarget;      // Watcher: process name/PID, build tool/artifact path, or URL
    QString watcherCondition;   // Watcher: "exit" | "running" | "below" | "above" | "up" | "down" | "changed"
    int watcherThreshold{20};   // Watcher: e.g. battery percentage threshold (default 20%)
    bool repeat{false};         // Watcher: false = one-shot alert (default), true = re-arm on transition
    int fireCount{0};

    QJsonObject toJson() const;
    static std::optional<ProactiveItem> fromJson(const QJsonObject &json);

    bool operator==(const ProactiveItem &) const = default;
};

struct ProactiveAlert {
    QString itemId;
    ProactiveKind kind{ProactiveKind::Timer};
    QString title;
    QString message;
    ProactiveAction action{ProactiveAction::Notify};
    QString payload;
    bool missedCatchUp{false};  // true when coalesced after system sleep or while Nexa was closed
    qint64 triggeredAtMs{0};

    QJsonObject toJson() const;
    bool operator==(const ProactiveAlert &) const = default;
};

// Injectable OS/network probes for background event watchers (defaults read Linux /proc & /sys or
// Win32 Toolhelp/Power APIs and HttpClient; tests override deterministically).
struct ProactiveWatcherProbes {
    std::function<bool(const QString &target)> isProcessRunning;
    std::function<std::optional<int>(bool *dischargingOut)> batteryPercent;
    std::function<void(const QString &url, std::function<void(bool ok, int httpStatus, const QString &detail)>)> checkUrl;
};

// Proactive Engine (Pillar 2): manages countdown timers, persistent reminders, recurring 5-field
// cron / daily routines (Notify, Prompt, or Skill), and background watchers (process, build,
// battery, URL). Persists atomically to ~/.local/share/nexa/proactive.json (0600).
//
// Wake & startup safety:
// - Missed recurring routines (whether Nexa was closed or the PC slept across N intervals) run AT
//   MOST ONCE on startup/wake and advance `dueAtMs` strictly past `now`.
// - Prompt/Skill routines dispatch through Safe-Unattended Policy (`source = "proactive"`).
class ProactiveEngine : public QObject {
    Q_OBJECT
public:
    static constexpr int kMaxItems = 200;
    using Clock = std::function<qint64()>;

    explicit ProactiveEngine(QString storagePath = defaultPath(), HttpClient *http = nullptr, QObject *parent = nullptr);
    static QString defaultPath();

    void setClock(Clock clock);
    void setWatcherProbes(ProactiveWatcherProbes probes);
    void setTickIntervalMs(int ms);
    void setWatcherPollIntervalMs(int ms) { watcherPollMs_ = std::max(200, ms); }

    void start();
    void stop();

    // Loads persisted items from disk and coalesces any missed reminders/timers/routines (at most once each).
    Result<void> load();
    const QList<ProactiveItem> &items() const { return items_; }
    std::optional<ProactiveItem> item(const QString &idOrLabel) const;

    // 1. Countdown timers
    Result<ProactiveItem> addTimer(int durationSeconds, const QString &label = {});
    Result<int> cancelTimer(const QString &idOrLabelOrAll);

    // 2. Persistent one-shot reminders
    Result<ProactiveItem> addReminder(qint64 dueAtMs, const QString &text,
                                      ProactiveAction action = ProactiveAction::Notify,
                                      const QString &payload = {});

    // 3. Recurring cron / daily routines
    Result<ProactiveItem> addRoutine(const QString &schedule, const QString &label,
                                     ProactiveAction action = ProactiveAction::Notify,
                                     const QString &payload = {});

    // 4. Background event watchers (process, build, battery, url)
    struct WatcherSpec {
        QString watcherKind;        // "process" | "build" | "battery" | "url"
        QString target;
        QString condition;          // optional; defaults sensibly per watcherKind
        int threshold{20};
        QString label;
        ProactiveAction action{ProactiveAction::Notify};
        QString payload;
        bool repeat{false};
    };
    Result<ProactiveItem> addWatcher(const WatcherSpec &spec);

    Result<ProactiveItem> removeItem(const QString &idOrLabel);
    Result<ProactiveItem> setItemEnabled(const QString &idOrLabel, bool enabled);

    // Evaluates due timers, reminders, cron routines, and due watcher polls immediately.
    void tick();

    // Human-readable summary of all active timers, reminders, routines, and watchers.
    QString formatSummary() const;

    // Pure schedule & duration helpers (public for fast-path intents and unit tests).
    static Result<int> parseDurationSeconds(const QString &text);
    static Result<qint64> parseWhenMs(const QString &when, qint64 nowMs);
    static Result<qint64> nextScheduleRunMs(const QString &schedule, qint64 afterMs);
    static QString formatDuration(qint64 seconds);

    // Built-in cross-platform OS probes.
    static bool defaultIsProcessRunning(const QString &target);
    static std::optional<int> defaultBatteryPercent(bool *dischargingOut);

signals:
    void changed();
    void alertTriggered(const nexa::ProactiveAlert &alert);

private:
    struct WatcherRuntime {
        bool seeded{false};
        bool lastBool{false};
        int lastInt{-1};
        qint64 lastMtimeMs{0};
        bool urlProbeInFlight{false};
    };

    qint64 nowMs() const;
    QString nextId(QChar prefix) const;
    qsizetype findIndex(const QString &idOrLabel, std::optional<ProactiveKind> filterKind = std::nullopt) const;
    Result<void> save();
    void fireDueItems(qint64 now, bool isStartupOrWake);
    void pollWatchers(qint64 now);
    void triggerWatcher(qsizetype index, const QString &message, qint64 now, bool *dirtyOut);
    ProactiveAlert buildAlert(const ProactiveItem &item, const QString &message, qint64 now, bool missed) const;

    QString path_;
    HttpClient *http_{nullptr};
    Clock clock_;
    ProactiveWatcherProbes probes_;
    QList<ProactiveItem> items_;
    QHash<QString, WatcherRuntime> watcherState_;
    QTimer timer_;
    qint64 lastTickMs_{0};
    qint64 lastWatcherPollMs_{0};
    int watcherPollMs_{5'000};
};

} // namespace nexa
