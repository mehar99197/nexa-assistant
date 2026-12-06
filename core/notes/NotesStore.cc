#include "core/notes/NotesStore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QStandardPaths>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

QString makeId() {
    return QString::number(QRandomGenerator::global()->generate64(), 16).rightJustified(12, u'0');
}

} // namespace

NotesStore::NotesStore(QString path, QObject *parent) : QObject(parent), path_(std::move(path)) {}

QString NotesStore::defaultPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + u"/nexa/notes.json"_s;
}

Result<void> NotesStore::load() {
    items_.clear();
    QFile file(path_);
    if (!file.exists()) return {};
    if (!file.open(QIODevice::ReadOnly)) return Error{ErrorCode::Io, file.errorString()};
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return Error{ErrorCode::Parse, u"Notes file is invalid: %1"_s.arg(err.errorString())};
    }
    for (const QJsonValue &val : doc.object().value(u"items"_s).toArray()) {
        const QJsonObject obj = val.toObject();
        NoteItem item;
        item.id = obj.value(u"id"_s).toString();
        item.text = obj.value(u"text"_s).toString().trimmed();
        item.isTodo = obj.value(u"isTodo"_s).toBool(true);
        item.done = obj.value(u"done"_s).toBool(false);
        item.createdAt = QDateTime::fromString(obj.value(u"createdAt"_s).toString(), Qt::ISODate);
        if (!item.id.isEmpty() && !item.text.isEmpty()) items_.append(std::move(item));
    }
    return {};
}

Result<void> NotesStore::save() const {
    if (!QDir().mkpath(QFileInfo(path_).absolutePath())) return Error{ErrorCode::Io, u"Cannot create notes folder"_s};
    QSaveFile file(path_);
    if (!file.open(QIODevice::WriteOnly)) return Error{ErrorCode::Io, file.errorString()};
    const QJsonObject root{{u"version"_s, 1}, {u"items"_s, toJsonArray()}};
    file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    if (!file.commit()) return Error{ErrorCode::Io, file.errorString()};
    QFile::setPermissions(path_, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    return {};
}

QJsonArray NotesStore::toJsonArray() const {
    QJsonArray arr;
    for (const NoteItem &item : items_) {
        arr.append(QJsonObject{
            {u"id"_s, item.id},
            {u"text"_s, item.text},
            {u"isTodo"_s, item.isTodo},
            {u"done"_s, item.done},
            {u"createdAt"_s, item.createdAt.toString(Qt::ISODate)},
        });
    }
    return arr;
}

Result<NoteItem> NotesStore::add(const QString &text, bool isTodo) {
    const QString cleaned = text.simplified();
    if (cleaned.isEmpty()) return Error{ErrorCode::InvalidArgument, u"Note text cannot be empty."_s};
    NoteItem item{makeId(), cleaned.left(400), isTodo, false, QDateTime::currentDateTimeUtc()};
    items_.prepend(item);
    if (const Result<void> saved = save(); !saved) return saved.error();
    emit changed();
    return item;
}

Result<bool> NotesStore::setDone(const QString &id, bool done) {
    for (NoteItem &item : items_) {
        if (item.id == id || item.text.compare(id, Qt::CaseInsensitive) == 0) {
            item.done = done;
            if (const Result<void> saved = save(); !saved) return saved.error();
            emit changed();
            return true;
        }
    }
    return Error{ErrorCode::NotFound, u"Note not found."_s};
}

Result<void> NotesStore::remove(const QString &id) {
    const qsizetype before = items_.size();
    items_.removeIf([&id](const NoteItem &item) {
        return item.id == id || item.text.compare(id, Qt::CaseInsensitive) == 0;
    });
    if (items_.size() == before) return Error{ErrorCode::NotFound, u"Note not found."_s};
    if (const Result<void> saved = save(); !saved) return saved.error();
    emit changed();
    return {};
}

Result<void> NotesStore::clearCompleted() {
    items_.removeIf([](const NoteItem &item) { return item.isTodo && item.done; });
    if (const Result<void> saved = save(); !saved) return saved.error();
    emit changed();
    return {};
}

} // namespace nexa
