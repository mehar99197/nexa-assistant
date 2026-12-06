#pragma once

#include "core/Result.h"

#include <QDateTime>
#include <QList>
#include <QObject>
#include <QString>

namespace nexa {

struct HistoryMessage {
    QString role;       // "user" | "assistant" | "step"
    QString text;
    QString source;
};

struct HistorySession {
    QString id;
    QString title;
    QDateTime updatedAt;
    QList<HistoryMessage> messages;
};

// Persists past voice and text conversations for the History tab and New Chat flow.
class HistoryStore : public QObject {
    Q_OBJECT
public:
    explicit HistoryStore(QString directory = defaultDirectory(), QObject *parent = nullptr);

    static QString defaultDirectory();

    Result<void> load();
    const QList<HistorySession> &sessions() const { return sessions_; }
    QString saveSession(const QString &title, const QList<HistoryMessage> &messages);
    Result<void> remove(const QString &id);

signals:
    void changed();

private:
    QString directory_;
    QList<HistorySession> sessions_;
};

} // namespace nexa
