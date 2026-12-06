#pragma once

#include <QDateTime>
#include <QList>
#include <QString>
#include <QStringList>

namespace nexa {

// Pure tracker for an active live voice call (In-App WebSocket/TLS or Twilio PSTN): records every
// spoken turn, tracks side-by-side background work tasks started during the call, distinguishes
// conversational turns from actionable PC/phone work, and produces crisp call summaries & recaps.
class CallSession {
public:
    struct Turn {
        QString speaker;        // "user" | "nexa" | "system"
        QString text;
        QDateTime timestamp;
        bool isWorkTask{false};
    };

    struct SideTask {
        quint64 id{0};
        QString title;
        QString status;         // "running" | "done" | "failed"
        QString detail;
    };

    void begin(const QString &callId, const QDateTime &now = QDateTime::currentDateTimeUtc());
    void clear();

    bool isActive() const { return !callId_.isEmpty(); }
    const QString &callId() const { return callId_; }
    int durationSeconds(const QDateTime &now = QDateTime::currentDateTimeUtc()) const;
    int turnCount() const { return int(turns_.size()); }
    const QList<Turn> &turns() const { return turns_; }
    const QList<SideTask> &tasks() const { return tasks_; }

    void addTurn(const QString &speaker, const QString &text, bool isWorkTask = false,
                 const QDateTime &now = QDateTime::currentDateTimeUtc());
    void trackTask(quint64 id, const QString &title);
    // Returns pointer to updated task when `id` belongs to this call, else nullptr.
    const SideTask *updateTask(quint64 id, const QString &status, const QString &detail = {});
    bool hasTask(quint64 id) const;

    // Structured Markdown/plain-text call summary saved to desktop & shown on phone.
    QString buildSummary(const QDateTime &now = QDateTime::currentDateTimeUtc()) const;
    // Plain timestamped transcript lines.
    QString buildTranscript() const;
    // Short natural spoken recap read aloud inside the call when the user asks for a summary.
    QString buildSpokenRecap(const QDateTime &now = QDateTime::currentDateTimeUtc()) const;

    // True when the caller asked Nexa to summarize / recap the current call.
    static bool isSummaryRequest(const QString &text);
    // True when a spoken call utterance asks Nexa to perform actionable side-by-side work on the PC/web/phone
    // rather than pure back-and-forth conversation.
    static bool isWorkRequest(const QString &text);
    // Short human title for a side-by-side task pill (<= 56 chars).
    static QString shortTitle(const QString &text);
    static QString formatDuration(int seconds);

private:
    QString callId_;
    QDateTime startedAt_;
    QList<Turn> turns_;
    QList<SideTask> tasks_;
};

} // namespace nexa
