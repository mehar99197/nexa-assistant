#include "core/history/HistoryStore.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace nexa {

HistoryStore::HistoryStore(QString directory, QObject *parent)
    : QObject(parent), directory_(std::move(directory)) {}

QString HistoryStore::defaultDirectory() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + u"/nexa/history"_s;
}

Result<void> HistoryStore::load() {
    sessions_.clear();
    QDir dir(directory_);
    if (!dir.exists()) return {};
    for (const QString &name : dir.entryList({u"*.json"_s}, QDir::Files)) {
        QFile f(dir.filePath(name));
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QJsonObject obj = QJsonDocument::fromJson(f.readAll()).object();
        HistorySession s;
        s.id = obj.value(u"id"_s).toString();
        s.title = obj.value(u"title"_s).toString(u"Conversation"_s);
        s.updatedAt = QDateTime::fromString(obj.value(u"updatedAt"_s).toString(), Qt::ISODate);
        for (const QJsonValue &v : obj.value(u"messages"_s).toArray()) {
            const QJsonObject m = v.toObject();
            s.messages.append(HistoryMessage{m.value(u"role"_s).toString(), m.value(u"text"_s).toString(),
                                             m.value(u"source"_s).toString()});
        }
        if (!s.id.isEmpty() && !s.messages.isEmpty()) sessions_.append(std::move(s));
    }
    std::sort(sessions_.begin(), sessions_.end(), [](const HistorySession &a, const HistorySession &b) {
        return a.updatedAt > b.updatedAt;
    });
    return {};
}

QString HistoryStore::saveSession(const QString &title, const QList<HistoryMessage> &messages) {
    if (messages.isEmpty()) return {};
    QDir().mkpath(directory_);
    const QString id = QDateTime::currentDateTimeUtc().toString(u"yyyyMMdd-hhmmss-"_s)
        + QString::number(QRandomGenerator::global()->generate() & 0xFFFF, 16);
    HistorySession session{id, title.trimmed().isEmpty() ? messages.first().text.left(48) : title.trimmed().left(60),
                           QDateTime::currentDateTimeUtc(), messages};
    QJsonArray arr;
    for (const HistoryMessage &m : session.messages) {
        arr.append(QJsonObject{{u"role"_s, m.role}, {u"text"_s, m.text}, {u"source"_s, m.source}});
    }
    QSaveFile f(directory_ + u'/' + id + u".json"_s);
    if (f.open(QIODevice::WriteOnly)) {
        f.write(QJsonDocument(QJsonObject{
                    {u"id"_s, session.id},
                    {u"title"_s, session.title},
                    {u"updatedAt"_s, session.updatedAt.toString(Qt::ISODate)},
                    {u"messages"_s, arr},
                }).toJson(QJsonDocument::Indented));
        f.commit();
        QFile::setPermissions(directory_ + u'/' + id + u".json"_s, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    }
    sessions_.prepend(std::move(session));
    if (sessions_.size() > 50) sessions_.resize(50);
    emit changed();
    return id;
}

Result<void> HistoryStore::remove(const QString &id) {
    const qsizetype before = sessions_.size();
    sessions_.removeIf([&id](const HistorySession &s) { return s.id == id; });
    QFile::remove(directory_ + u'/' + id + u".json"_s);
    if (sessions_.size() == before) return Error{ErrorCode::NotFound, u"Session not found"_s};
    emit changed();
    return {};
}

} // namespace nexa
