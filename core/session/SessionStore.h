#pragma once

#include "core/Result.h"
#include "core/ai/ChatRequest.h"

#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>

namespace nexa {

struct SessionStep {
    QString tool;
    bool ok{true};
    QString summary;
    qint64 elapsedMs{0};

    QJsonObject toJson() const;
    static SessionStep fromJson(const QJsonObject &json);
    bool operator==(const SessionStep &) const = default;
};

struct SessionTurn {
    QString role;           // "user" | "assistant" | "notice" | "error"
    QString text;
    QString source;         // "gui" | "voice" | "phone" | "phone-voice" | "proactive"
    QString attachments;
    QString route;          // "fast" | "agent"
    QString via;
    qint64 timestampMs{0};
    QList<SessionStep> steps;

    QJsonObject toJson() const;
    static SessionTurn fromJson(const QJsonObject &json);
    bool operator==(const SessionTurn &) const = default;
};

struct ChatSession {
    QString id;
    QString title;
    bool customTitle{false};
    bool pinned{false};
    qint64 createdMs{0};
    qint64 updatedMs{0};
    QList<SessionTurn> turns;

    QList<ChatMessage> toConversationMessages() const;
    QJsonObject toJson() const;
    static ChatSession fromJson(const QJsonObject &json);
    bool operator==(const ChatSession &) const = default;
};

struct SessionSummary {
    QString id;
    QString title;
    QString preview;
    bool pinned{false};
    int turnCount{0};
    qint64 updatedMs{0};

    QJsonObject toJson() const;
    bool operator==(const SessionSummary &) const = default;
};

// Persistent searchable multi-chat Session Store (~/.local/share/nexa/sessions.json, 0600).
// Powers the desktop SessionHistoryDrawer across all 8 window designs as well as paired
// Android Phone and Web Remote session continuity.
class SessionStore : public QObject {
    Q_OBJECT
public:
    static constexpr int kMaxSessions = 120;
    static constexpr int kMaxTurnsPerSession = 250;

    explicit SessionStore(QString path = defaultPath(), QObject *parent = nullptr);
    static QString defaultPath();

    Result<void> load();
    Result<void> save();

    QString activeSessionId() const { return activeId_; }
    const ChatSession *activeSession() const;
    const ChatSession *session(const QString &id) const;
    const ChatSession *findSession(const QString &idOrQuery) const;
    const QList<ChatSession> &sessions() const { return sessions_; }

    // Creates a fresh active session (or reuses the current active session if it has zero turns and no custom title).
    ChatSession startNewSession(const QString &title = {});
    Result<ChatSession> switchSession(const QString &idOrQuery);
    Result<ChatSession> renameSession(const QString &id, const QString &newTitle);
    Result<ChatSession> setPinned(const QString &id, bool pinned);
    Result<void> deleteSession(const QString &id);

    void recordUserTurn(const QString &text, const QString &source, const QString &attachments = {});
    void recordAssistantTurn(const QString &text, const QString &route = {}, const QString &via = {},
                             const QList<SessionStep> &steps = {});
    void recordNotice(const QString &text, bool isError = false);

    // Pinned first, then newest updatedMs; filters case-insensitively across title, turn text, and tool summaries.
    QList<SessionSummary> listSummaries(const QString &searchQuery = {}) const;

signals:
    void changed();
    void activeSessionChanged(const QString &sessionId);

private:
    ChatSession &ensureActive();
    qsizetype indexOfId(const QString &id) const;
    qsizetype indexMatching(const QString &idOrQuery) const;
    QString nextId() const;
    void pruneExcessSessions();
    static QString autoTitleFor(const QString &firstUserText);

    QString path_;
    QList<ChatSession> sessions_;
    QString activeId_;
};

} // namespace nexa
