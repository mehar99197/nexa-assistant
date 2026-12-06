#pragma once

#include "core/Result.h"

#include <QDateTime>
#include <QJsonArray>
#include <QList>
#include <QObject>
#include <QString>

namespace nexa {

struct NoteItem {
    QString id;
    QString text;
    bool isTodo{true};
    bool done{false};
    QDateTime createdAt;

    bool operator==(const NoteItem &) const = default;
};

// Persists quick Notes & To-do items in notes.json and emits changed() whenever the user or an
// assistant tool modifies them so desktop UI and Phone Remote stay in sync.
class NotesStore : public QObject {
    Q_OBJECT
public:
    explicit NotesStore(QString path = defaultPath(), QObject *parent = nullptr);

    static QString defaultPath();

    Result<void> load();
    Result<void> save() const;

    const QList<NoteItem> &items() const { return items_; }
    QJsonArray toJsonArray() const;

    Result<NoteItem> add(const QString &text, bool isTodo = true);
    Result<bool> setDone(const QString &id, bool done);
    Result<void> remove(const QString &id);
    Result<void> clearCompleted();

signals:
    void changed();

private:
    QString path_;
    QList<NoteItem> items_;
};

} // namespace nexa
