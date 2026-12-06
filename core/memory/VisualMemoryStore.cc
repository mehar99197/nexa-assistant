#include "core/memory/VisualMemoryStore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QStandardPaths>

using namespace Qt::StringLiterals;

namespace nexa {

VisualMemoryStore::VisualMemoryStore(QString directory, QObject *parent)
    : QObject(parent), directory_(std::move(directory)) {}

QString VisualMemoryStore::defaultDirectory() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + u"/nexa/visual-memories"_s;
}

QString VisualMemoryStore::indexPath() const {
    return directory_ + u"/index.json"_s;
}

Result<void> VisualMemoryStore::load() {
    items_.clear();
    QFile f(indexPath());
    if (!f.exists()) return {};
    if (!f.open(QIODevice::ReadOnly)) return Error{ErrorCode::Io, f.errorString()};
    const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
    for (const QJsonValue &v : root.value(u"items"_s).toArray()) {
        const QJsonObject o = v.toObject();
        VisualMemory vm{o.value(u"id"_s).toString(), o.value(u"imagePath"_s).toString(),
                        o.value(u"caption"_s).toString(), o.value(u"story"_s).toString(),
                        QDateTime::fromString(o.value(u"createdAt"_s).toString(), Qt::ISODate)};
        if (!vm.id.isEmpty() && QFileInfo::exists(vm.imagePath)) items_.append(std::move(vm));
    }
    return {};
}

Result<void> VisualMemoryStore::save() const {
    if (!QDir().mkpath(directory_)) return Error{ErrorCode::Io, u"Cannot create visual memories directory"_s};
    QJsonArray arr;
    for (const VisualMemory &vm : items_) {
        arr.append(QJsonObject{
            {u"id"_s, vm.id},
            {u"imagePath"_s, vm.imagePath},
            {u"caption"_s, vm.caption},
            {u"story"_s, vm.story},
            {u"createdAt"_s, vm.createdAt.toString(Qt::ISODate)},
        });
    }
    QSaveFile f(indexPath());
    if (!f.open(QIODevice::WriteOnly)) return Error{ErrorCode::Io, f.errorString()};
    f.write(QJsonDocument(QJsonObject{{u"version"_s, 1}, {u"items"_s, arr}}).toJson(QJsonDocument::Indented));
    if (!f.commit()) return Error{ErrorCode::Io, f.errorString()};
    return {};
}

Result<VisualMemory> VisualMemoryStore::addFromFile(const QString &sourceImagePath, const QString &caption,
                                                    const QString &story) {
    QFileInfo src(sourceImagePath);
    if (!src.exists() || !src.isFile()) return Error{ErrorCode::NotFound, u"Image file not found"_s};
    if (!QDir().mkpath(directory_)) return Error{ErrorCode::Io, u"Cannot create visual memories folder"_s};
    const QString id = QString::number(QRandomGenerator::global()->generate64(), 16).rightJustified(12, u'0');
    const QString ext = src.suffix().isEmpty() ? u"png"_s : src.suffix().toLower();
    const QString dest = directory_ + u'/' + id + u'.' + ext;
    if (!QFile::copy(sourceImagePath, dest)) return Error{ErrorCode::Io, u"Could not copy image"_s};
    VisualMemory vm{id, dest, caption.trimmed().isEmpty() ? src.completeBaseName() : caption.trimmed(),
                    story.trimmed(), QDateTime::currentDateTimeUtc()};
    items_.prepend(vm);
    if (const Result<void> saved = save(); !saved) return saved.error();
    emit changed();
    return vm;
}

Result<void> VisualMemoryStore::remove(const QString &id) {
    for (qsizetype i = 0; i < items_.size(); ++i) {
        if (items_.at(i).id == id) {
            QFile::remove(items_.at(i).imagePath);
            items_.removeAt(i);
            if (const Result<void> saved = save(); !saved) return saved.error();
            emit changed();
            return {};
        }
    }
    return Error{ErrorCode::NotFound, u"Visual memory not found"_s};
}

} // namespace nexa
