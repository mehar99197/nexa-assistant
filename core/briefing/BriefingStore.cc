#include "core/briefing/BriefingStore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>

using namespace Qt::StringLiterals;

namespace nexa {

BriefingStore::BriefingStore(QString path, QObject *parent)
    : QObject(parent), path_(std::move(path)), current_(defaultBriefing()) {}

QString BriefingStore::defaultPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + u"/nexa/briefing.json"_s;
}

DailyBriefing BriefingStore::defaultBriefing() {
    DailyBriefing b;
    b.date = QDate::currentDate();
    b.location = u"Multan"_s;
    b.weather = u"14°"_s;
    b.overview = u"Picked from your memories and daily focus."_s;
    b.picks = {
        BriefingPick{u"From your work"_s,
                     u"Qt 6.12 native desktop performance & C++20 builds"_s,
                     u"Faster startup, cleaner Win32 integration and responsive 60 Hz canvas animations for desktop assistants."_s,
                     u"Let's talk about Qt 6 native desktop performance and ideas to improve Nexa."_s},
        BriefingPick{u"Something you follow"_s,
                     u"Voice-first AI companions on Windows 11"_s,
                     u"Low-latency push-to-talk, floating desktop bars and phone-linked calling are replacing browser chat tabs."_s,
                     u"Tell me the latest trends in voice-first desktop AI companions."_s},
        BriefingPick{u"For your goals"_s,
                     u"Daily focus & system health check"_s,
                     u"Review your notes, check PC status, and plan the top 3 tasks for today in under two minutes."_s,
                     u"Check my system health, review my notes, and help me plan my top 3 priorities for today."_s},
    };
    return b;
}

Result<DailyBriefing> BriefingStore::parseAiReply(const QString &text, const QString &fallbackLocation) {
    qsizetype start = text.indexOf(u'{');
    qsizetype end = text.lastIndexOf(u'}');
    if (start < 0 || end <= start) return Error{ErrorCode::Parse, u"No JSON object in briefing response"_s};
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(text.mid(start, end - start + 1).toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return Error{ErrorCode::Parse, u"Invalid briefing JSON: %1"_s.arg(err.errorString())};
    }
    const QJsonObject obj = doc.object();
    DailyBriefing b;
    b.date = QDate::currentDate();
    b.location = obj.value(u"location"_s).toString(fallbackLocation.isEmpty() ? u"Earth"_s : fallbackLocation);
    b.weather = obj.value(u"weather"_s).toString();
    b.overview = obj.value(u"overview"_s).toString();
    for (const QJsonValue &v : obj.value(u"picks"_s).toArray()) {
        const QJsonObject p = v.toObject();
        BriefingPick pick;
        pick.tag = p.value(u"tag"_s).toString(u"Your World"_s).left(28);
        pick.title = p.value(u"title"_s).toString().trimmed();
        pick.summary = p.value(u"summary"_s).toString().trimmed();
        pick.prompt = p.value(u"prompt"_s).toString().trimmed();
        if (pick.prompt.isEmpty() && !pick.title.isEmpty()) pick.prompt = u"Let's talk about: "_s + pick.title;
        if (!pick.title.isEmpty()) b.picks.append(std::move(pick));
        if (b.picks.size() >= 3) break;
    }
    if (b.picks.isEmpty()) return Error{ErrorCode::Parse, u"Briefing contained no picks"_s};
    return b;
}

Result<void> BriefingStore::load() {
    QFile file(path_);
    if (!file.exists()) {
        current_ = defaultBriefing();
        return {};
    }
    if (!file.open(QIODevice::ReadOnly)) return Error{ErrorCode::Io, file.errorString()};
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject()) return Error{ErrorCode::Parse, u"Briefing file is corrupted"_s};
    const QJsonObject obj = doc.object();
    DailyBriefing b;
    b.date = QDate::fromString(obj.value(u"date"_s).toString(), Qt::ISODate);
    if (!b.date.isValid()) b.date = QDate::currentDate();
    b.location = obj.value(u"location"_s).toString(u"Multan"_s);
    b.weather = obj.value(u"weather"_s).toString(u"14°"_s);
    b.overview = obj.value(u"overview"_s).toString();
    for (const QJsonValue &v : obj.value(u"picks"_s).toArray()) {
        const QJsonObject p = v.toObject();
        BriefingPick pick{p.value(u"tag"_s).toString(), p.value(u"title"_s).toString(),
                          p.value(u"summary"_s).toString(), p.value(u"prompt"_s).toString()};
        if (!pick.title.isEmpty()) b.picks.append(std::move(pick));
    }
    if (!b.picks.isEmpty()) current_ = std::move(b);
    return {};
}

Result<void> BriefingStore::save() const {
    if (!QDir().mkpath(QFileInfo(path_).absolutePath())) return Error{ErrorCode::Io, u"Cannot create briefing folder"_s};
    QJsonArray picks;
    for (const BriefingPick &p : current_.picks) {
        picks.append(QJsonObject{
            {u"tag"_s, p.tag},
            {u"title"_s, p.title},
            {u"summary"_s, p.summary},
            {u"prompt"_s, p.prompt},
        });
    }
    QSaveFile file(path_);
    if (!file.open(QIODevice::WriteOnly)) return Error{ErrorCode::Io, file.errorString()};
    const QJsonObject root{
        {u"date"_s, current_.date.toString(Qt::ISODate)},
        {u"location"_s, current_.location},
        {u"weather"_s, current_.weather},
        {u"overview"_s, current_.overview},
        {u"picks"_s, picks},
    };
    file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    if (!file.commit()) return Error{ErrorCode::Io, file.errorString()};
    return {};
}

void BriefingStore::setBriefing(DailyBriefing briefing) {
    current_ = std::move(briefing);
    (void)save();
    emit changed();
}

} // namespace nexa
