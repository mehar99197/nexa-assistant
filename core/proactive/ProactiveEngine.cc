#include "core/proactive/ProactiveEngine.h"

#include "core/Logging.h"
#include "core/config/Portable.h"
#include "core/net/HttpClient.h"

#include <QCoreApplication>
#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QNetworkReply>
#include <QPointer>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTime>
#include <QUrl>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>
#endif

#include <algorithm>
#include <array>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr int kStorageVersion = 1;
constexpr QFileDevice::Permissions kPrivateFile = QFileDevice::ReadOwner | QFileDevice::WriteOwner;
constexpr QFileDevice::Permissions kGroupOrOther = QFileDevice::ReadGroup | QFileDevice::WriteGroup
    | QFileDevice::ExeGroup | QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther;

struct CronSpec {
    std::array<bool, 60> minutes{};
    std::array<bool, 24> hours{};
    std::array<bool, 32> dom{};     // 1..31
    std::array<bool, 13> months{};  // 1..12
    std::array<bool, 7> dow{};      // 0..6 (0 = Sunday)
    bool domWildcard{false};
    bool dowWildcard{false};
};

template <size_t N>
bool parseCronField(const QString &field, int minVal, int maxVal, std::array<bool, N> &bits, bool mapSevenToZero = false,
                    bool *isWildcardOut = nullptr) {
    bits.fill(false);
    const QString trimmed = field.trimmed();
    if (trimmed.isEmpty()) return false;
    if (trimmed == u"*"_s) {
        if (isWildcardOut) *isWildcardOut = true;
        for (int v = minVal; v <= maxVal; ++v) {
            const int mapped = (mapSevenToZero && v == 7) ? 0 : v;
            if (mapped >= 0 && size_t(mapped) < N) bits[size_t(mapped)] = true;
        }
        return true;
    }
    if (isWildcardOut) *isWildcardOut = false;

    for (const QString &part : trimmed.split(u',', Qt::SkipEmptyParts)) {
        int step = 1;
        QString rangePart = part.trimmed();
        if (const qsizetype slash = rangePart.indexOf(u'/'); slash >= 0) {
            bool stepOk = false;
            step = rangePart.mid(slash + 1).toInt(&stepOk);
            if (!stepOk || step <= 0) return false;
            rangePart = rangePart.left(slash).trimmed();
        }
        int lo = minVal;
        int hi = maxVal;
        if (rangePart == u"*"_s) {
            // keep full minVal..maxVal with step
        } else if (const qsizetype dash = rangePart.indexOf(u'-'); dash >= 0) {
            bool loOk = false;
            bool hiOk = false;
            lo = rangePart.left(dash).toInt(&loOk);
            hi = rangePart.mid(dash + 1).toInt(&hiOk);
            if (!loOk || !hiOk || lo < minVal || hi > maxVal || lo > hi) return false;
        } else {
            bool valOk = false;
            lo = rangePart.toInt(&valOk);
            if (!valOk || lo < minVal || lo > maxVal) return false;
            hi = (part.contains(u'/')) ? maxVal : lo;
        }
        for (int v = lo; v <= hi; v += step) {
            const int mapped = (mapSevenToZero && v == 7) ? 0 : v;
            if (mapped >= 0 && size_t(mapped) < N) bits[size_t(mapped)] = true;
        }
    }
    return std::any_of(bits.cbegin(), bits.cend(), [](bool b) { return b; });
}

std::optional<QTime> parseClockTime(const QString &raw) {
    static const QRegularExpression clockRe(
        u"^(?:daily\\s+(?:at\\s+)?|every\\s+day\\s+(?:at\\s+)?|at\\s+|roz(?:ana)?\\s+)?"
        u"(\\d{1,2})(?::(\\d{2}))?\\s*(am|pm|a\\.m\\.|p\\.m\\.|baje|bjay|بجے)?$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    const QRegularExpressionMatch m = clockRe.match(raw.trimmed());
    if (!m.hasMatch()) return std::nullopt;
    int hour = m.captured(1).toInt();
    const int minute = m.captured(2).isEmpty() ? 0 : m.captured(2).toInt();
    const QString ampm = m.captured(3).toLower();
    if (minute < 0 || minute > 59) return std::nullopt;
    if (ampm == u"am"_s || ampm == u"a.m."_s || ampm == u"pm"_s || ampm == u"p.m."_s) {
        if (hour < 1 || hour > 12) return std::nullopt;
        const bool isPm = ampm.startsWith(u'p');
        if (hour == 12) hour = isPm ? 12 : 0;
        else if (isPm) hour += 12;
    } else if (hour < 0 || hour > 23) {
        return std::nullopt;
    }
    return QTime(hour, minute, 0);
}

Result<CronSpec> compileSchedule(const QString &schedule) {
    const QString clean = schedule.simplified();
    if (clean.isEmpty()) return Error{ErrorCode::InvalidArgument, u"Schedule cannot be empty."_s};

    QString cronExpr = clean;
    const QString lower = clean.toLower();
    if (lower == u"@hourly"_s || lower == u"hourly"_s) {
        cronExpr = u"0 * * * *"_s;
    } else if (lower == u"@daily"_s || lower == u"@midnight"_s || lower == u"daily"_s) {
        cronExpr = u"0 9 * * *"_s;
    } else if (lower == u"@weekly"_s || lower == u"weekly"_s) {
        cronExpr = u"0 9 * * 1"_s;
    } else if (const auto dailyTime = parseClockTime(clean)) {
        cronExpr = u"%1 %2 * * *"_s.arg(dailyTime->minute()).arg(dailyTime->hour());
    } else {
        static const QRegularExpression everyRe(
            u"^every\\s+(\\d{1,3})\\s*(m|min|mins|minutes?|h|hr|hrs|hours?)$"_s,
            QRegularExpression::CaseInsensitiveOption);
        if (const QRegularExpressionMatch em = everyRe.match(clean); em.hasMatch()) {
            const int n = em.captured(1).toInt();
            const bool hours = em.captured(2).startsWith(u'h', Qt::CaseInsensitive);
            if (!hours && n >= 1 && n <= 59) {
                cronExpr = u"*/%1 * * * *"_s.arg(n);
            } else if (hours && n >= 1 && n <= 23) {
                cronExpr = u"0 */%1 * * *"_s.arg(n);
            } else {
                return Error{ErrorCode::InvalidArgument,
                             u"Recurring interval out of cron range: \"%1\"."_s.arg(schedule)};
            }
        }
    }

    const QStringList fields = cronExpr.split(u' ', Qt::SkipEmptyParts);
    if (fields.size() != 5) {
        return Error{ErrorCode::InvalidArgument,
                     u"Invalid schedule \"%1\": expected \"HH:MM\" or 5-field cron \"min hour dom month dow\"."_s
                         .arg(schedule)};
    }

    CronSpec spec;
    if (!parseCronField(fields[0], 0, 59, spec.minutes)
        || !parseCronField(fields[1], 0, 23, spec.hours)
        || !parseCronField(fields[2], 1, 31, spec.dom, false, &spec.domWildcard)
        || !parseCronField(fields[3], 1, 12, spec.months)
        || !parseCronField(fields[4], 0, 7, spec.dow, true, &spec.dowWildcard)) {
        return Error{ErrorCode::InvalidArgument,
                     u"Invalid cron field in schedule \"%1\"."_s.arg(schedule)};
    }
    return spec;
}

bool cronDayMatches(const CronSpec &spec, const QDate &date) {
    if (!date.isValid()) return false;
    const int dom = date.day();
    const int dow = date.dayOfWeek() % 7; // Qt: Mon=1..Sun=7 -> Sun=0, Mon=1..Sat=6
    const bool domOk = spec.dom[size_t(dom)];
    const bool dowOk = spec.dow[size_t(dow)];
    // Standard Vixie cron semantics: if both DOM and DOW are restricted (non-*), match either; otherwise match both.
    if (!spec.domWildcard && !spec.dowWildcard) return domOk || dowOk;
    return domOk && dowOk;
}

QStringList defaultBuildProcessNames() {
    return {u"ninja"_s, u"cmake"_s, u"make"_s, u"gmake"_s, u"cargo"_s, u"rustc"_s, u"g++"_s, u"clang++"_s,
            u"cc1plus"_s, u"npm"_s, u"pnpm"_s, u"yarn"_s, u"gradle"_s, u"mvn"_s, u"msbuild"_s, u"cl.exe"_s};
}

} // namespace

QString proactiveKindKey(ProactiveKind kind) {
    switch (kind) {
    case ProactiveKind::Timer: return u"timer"_s;
    case ProactiveKind::Reminder: return u"reminder"_s;
    case ProactiveKind::Routine: return u"routine"_s;
    case ProactiveKind::Watcher: return u"watcher"_s;
    }
    return u"timer"_s;
}

ProactiveKind proactiveKindFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == u"reminder"_s) return ProactiveKind::Reminder;
    if (k == u"routine"_s || k == u"cron"_s) return ProactiveKind::Routine;
    if (k == u"watcher"_s) return ProactiveKind::Watcher;
    return ProactiveKind::Timer;
}

QString proactiveActionKey(ProactiveAction action) {
    switch (action) {
    case ProactiveAction::Notify: return u"notify"_s;
    case ProactiveAction::Prompt: return u"prompt"_s;
    case ProactiveAction::Skill: return u"skill"_s;
    }
    return u"notify"_s;
}

ProactiveAction proactiveActionFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == u"prompt"_s || k == u"ask"_s) return ProactiveAction::Prompt;
    if (k == u"skill"_s) return ProactiveAction::Skill;
    return ProactiveAction::Notify;
}

QJsonObject ProactiveItem::toJson() const {
    return QJsonObject{
        {u"id"_s, id},
        {u"kind"_s, proactiveKindKey(kind)},
        {u"label"_s, label},
        {u"action"_s, proactiveActionKey(action)},
        {u"payload"_s, payload},
        {u"enabled"_s, enabled},
        {u"createdMs"_s, createdMs},
        {u"dueAtMs"_s, dueAtMs},
        {u"lastRunMs"_s, lastRunMs},
        {u"durationSec"_s, durationSec},
        {u"schedule"_s, schedule},
        {u"watcherKind"_s, watcherKind},
        {u"watcherTarget"_s, watcherTarget},
        {u"watcherCondition"_s, watcherCondition},
        {u"watcherThreshold"_s, watcherThreshold},
        {u"repeat"_s, repeat},
        {u"fireCount"_s, fireCount},
    };
}

std::optional<ProactiveItem> ProactiveItem::fromJson(const QJsonObject &json) {
    ProactiveItem item;
    item.id = json.value(u"id"_s).toString().trimmed();
    if (item.id.isEmpty()) return std::nullopt;
    item.kind = proactiveKindFromKey(json.value(u"kind"_s).toString());
    item.label = json.value(u"label"_s).toString().trimmed();
    item.action = proactiveActionFromKey(json.value(u"action"_s).toString());
    item.payload = json.value(u"payload"_s).toString().trimmed();
    item.enabled = json.value(u"enabled"_s).toBool(true);
    item.createdMs = json.value(u"createdMs"_s).toInteger();
    item.dueAtMs = json.value(u"dueAtMs"_s).toInteger();
    item.lastRunMs = json.value(u"lastRunMs"_s).toInteger();
    item.durationSec = json.value(u"durationSec"_s).toInt();
    item.schedule = json.value(u"schedule"_s).toString().trimmed();
    item.watcherKind = json.value(u"watcherKind"_s).toString().trimmed().toLower();
    item.watcherTarget = json.value(u"watcherTarget"_s).toString().trimmed();
    item.watcherCondition = json.value(u"watcherCondition"_s).toString().trimmed().toLower();
    item.watcherThreshold = json.value(u"watcherThreshold"_s).toInt(20);
    item.repeat = json.value(u"repeat"_s).toBool(false);
    item.fireCount = json.value(u"fireCount"_s).toInt();
    return item;
}

QJsonObject ProactiveAlert::toJson() const {
    return QJsonObject{
        {u"itemId"_s, itemId},
        {u"kind"_s, proactiveKindKey(kind)},
        {u"title"_s, title},
        {u"message"_s, message},
        {u"action"_s, proactiveActionKey(action)},
        {u"payload"_s, payload},
        {u"missedCatchUp"_s, missedCatchUp},
        {u"triggeredAtMs"_s, triggeredAtMs},
    };
}

ProactiveEngine::ProactiveEngine(QString storagePath, HttpClient *http, QObject *parent)
    : QObject(parent),
      path_(std::move(storagePath)),
      http_(http),
      clock_([] { return QDateTime::currentMSecsSinceEpoch(); }) {
    probes_.isProcessRunning = &ProactiveEngine::defaultIsProcessRunning;
    probes_.batteryPercent = &ProactiveEngine::defaultBatteryPercent;
    probes_.checkUrl = [this](const QString &urlStr,
                              std::function<void(bool ok, int httpStatus, const QString &detail)> done) {
        if (!http_) {
            done(false, 0, u"HTTP client unavailable"_s);
            return;
        }
        const QUrl url(urlStr);
        if (!url.isValid() || (url.scheme() != u"http"_s && url.scheme() != u"https"_s)) {
            done(false, 0, u"Invalid URL"_s);
            return;
        }
        QNetworkRequest req(url);
        req.setHeader(QNetworkRequest::UserAgentHeader, u"NexaAssistant-ProactiveWatcher/2.0"_s);
        QPointer<QNetworkReply> reply;
        reply = http_->get(req, 6'000, this, [reply, done = std::move(done)](Result<QByteArray> body) {
            const int code = reply ? HttpClient::httpStatus(reply) : (body ? 200 : 0);
            const bool up = body.isOk() && (code == 0 || (code >= 200 && code < 400));
            done(up, code, body ? u"HTTP %1"_s.arg(code > 0 ? code : 200) : body.error().message);
        });
    };

    timer_.setInterval(1'000);
    connect(&timer_, &QTimer::timeout, this, &ProactiveEngine::tick);
}

QString ProactiveEngine::defaultPath() {
    return portable::dataDir() + u"/proactive.json"_s;
}

void ProactiveEngine::setClock(Clock clock) {
    if (clock) clock_ = std::move(clock);
}

void ProactiveEngine::setWatcherProbes(ProactiveWatcherProbes probes) {
    if (probes.isProcessRunning) probes_.isProcessRunning = std::move(probes.isProcessRunning);
    if (probes.batteryPercent) probes_.batteryPercent = std::move(probes.batteryPercent);
    if (probes.checkUrl) probes_.checkUrl = std::move(probes.checkUrl);
}

void ProactiveEngine::setTickIntervalMs(int ms) {
    timer_.setInterval(std::max(50, ms));
}

void ProactiveEngine::start() {
    lastTickMs_ = nowMs();
    if (!timer_.isActive()) timer_.start();
}

void ProactiveEngine::stop() {
    timer_.stop();
}

qint64 ProactiveEngine::nowMs() const {
    return clock_ ? clock_() : QDateTime::currentMSecsSinceEpoch();
}

QString ProactiveEngine::nextId(QChar prefix) const {
    for (;;) {
        const QString candidate =
            QString(prefix) + QString::number(QRandomGenerator::global()->bounded(0x1000, 0xffff), 16);
        const bool exists = std::any_of(items_.cbegin(), items_.cend(),
                                        [&candidate](const ProactiveItem &it) { return it.id == candidate; });
        if (!exists) return candidate;
    }
}

qsizetype ProactiveEngine::findIndex(const QString &idOrLabel, std::optional<ProactiveKind> filterKind) const {
    const QString needle = idOrLabel.trimmed();
    if (needle.isEmpty()) return -1;
    for (qsizetype i = 0; i < items_.size(); ++i) {
        if (filterKind && items_.at(i).kind != *filterKind) continue;
        if (items_.at(i).id.compare(needle, Qt::CaseInsensitive) == 0) return i;
    }
    for (qsizetype i = 0; i < items_.size(); ++i) {
        if (filterKind && items_.at(i).kind != *filterKind) continue;
        if (items_.at(i).label.compare(needle, Qt::CaseInsensitive) == 0) return i;
    }
    for (qsizetype i = 0; i < items_.size(); ++i) {
        if (filterKind && items_.at(i).kind != *filterKind) continue;
        if (items_.at(i).label.contains(needle, Qt::CaseInsensitive)) return i;
    }
    return -1;
}

std::optional<ProactiveItem> ProactiveEngine::item(const QString &idOrLabel) const {
    const qsizetype idx = findIndex(idOrLabel);
    if (idx < 0) return std::nullopt;
    return items_.at(idx);
}

Result<void> ProactiveEngine::load() {
    items_.clear();
    watcherState_.clear();
    QFile file(path_);
    if (!file.exists()) {
        lastTickMs_ = nowMs();
        return {};
    }
    if (!file.open(QIODevice::ReadOnly)) {
        return Error{ErrorCode::Io, u"Cannot read %1: %2"_s.arg(path_, file.errorString())};
    }
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseError);
    file.close();
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()
        || doc.object().value(u"version"_s).toInt() != kStorageVersion) {
        const QString aside = path_ + u".broken-"_s + QDateTime::currentDateTime().toString(u"yyyyMMdd-HHmmss"_s);
        QFile::rename(path_, aside);
        return Error{ErrorCode::Parse,
                     u"%1 could not be read; moved to %2 and proactive state starts empty"_s.arg(path_, aside)};
    }

    QSet<QString> seenIds;
    for (const QJsonValue &val : doc.object().value(u"items"_s).toArray()) {
        if (!val.isObject()) continue;
        auto parsed = ProactiveItem::fromJson(val.toObject());
        if (!parsed || seenIds.contains(parsed->id)) continue;
        seenIds.insert(parsed->id);
        items_.append(std::move(*parsed));
        if (items_.size() >= kMaxItems) break;
    }
    if (file.permissions().testAnyFlags(kGroupOrOther)) file.setPermissions(kPrivateFile);

    const qint64 now = nowMs();
    lastTickMs_ = now;
    // Catch up any due timers, reminders, or missed recurring routines (at most once per routine!).
    fireDueItems(now, /*isStartupOrWake=*/true);
    return {};
}

Result<void> ProactiveEngine::save() {
    if (path_.isEmpty()) return {};
    const QString directory = QFileInfo(path_).absolutePath();
    if (!QDir().mkpath(directory)) return Error{ErrorCode::Io, u"Cannot create %1"_s.arg(directory)};
    QSaveFile file(path_);
    if (!file.open(QIODevice::WriteOnly)) {
        return Error{ErrorCode::Io, u"Cannot write %1: %2"_s.arg(path_, file.errorString())};
    }
    file.setPermissions(kPrivateFile);
    QJsonArray arr;
    for (const ProactiveItem &it : items_) arr.append(it.toJson());
    file.write(
        QJsonDocument(QJsonObject{{u"version"_s, kStorageVersion}, {u"items"_s, arr}}).toJson(QJsonDocument::Indented));
    if (!file.commit()) return Error{ErrorCode::Io, u"Cannot save %1: %2"_s.arg(path_, file.errorString())};
    QFile::setPermissions(path_, kPrivateFile);
    emit changed();
    return {};
}

Result<ProactiveItem> ProactiveEngine::addTimer(int durationSeconds, const QString &label) {
    if (durationSeconds <= 0 || durationSeconds > 30 * 24 * 3600) {
        return Error{ErrorCode::InvalidArgument, u"Timer duration must be between 1 second and 30 days."_s};
    }
    if (items_.size() >= kMaxItems) {
        return Error{ErrorCode::InvalidArgument, u"Too many active proactive items (%1 max)."_s.arg(kMaxItems)};
    }
    const qint64 now = nowMs();
    ProactiveItem item;
    item.id = nextId(u't');
    item.kind = ProactiveKind::Timer;
    item.label = label.trimmed().isEmpty() ? u"%1 timer"_s.arg(formatDuration(durationSeconds)) : label.trimmed();
    item.action = ProactiveAction::Notify;
    item.payload = item.label;
    item.createdMs = now;
    item.dueAtMs = now + qint64(durationSeconds) * 1'000;
    item.durationSec = durationSeconds;
    items_.append(item);
    if (const Result<void> saved = save(); !saved) {
        items_.removeLast();
        return saved.error();
    }
    return item;
}

Result<int> ProactiveEngine::cancelTimer(const QString &idOrLabelOrAll) {
    const QString needle = idOrLabelOrAll.trimmed();
    int removed = 0;
    if (needle.isEmpty() || needle.compare(u"all"_s, Qt::CaseInsensitive) == 0
        || needle.compare(u"sab"_s, Qt::CaseInsensitive) == 0) {
        // If empty and there is exactly 1 active timer, cancel it; if "all"/"sab", cancel every timer.
        const int timerCount = int(std::count_if(items_.cbegin(), items_.cend(), [](const ProactiveItem &it) {
            return it.kind == ProactiveKind::Timer;
        }));
        if (timerCount == 0) return Error{ErrorCode::NotFound, u"No countdown timer is running."_s};
        if (needle.isEmpty() && timerCount > 1) {
            return Error{ErrorCode::InvalidArgument,
                         u"%1 timers are running — name which timer to cancel, or say \"cancel all timers\"."_s
                             .arg(timerCount)};
        }
        for (qsizetype i = items_.size() - 1; i >= 0; --i) {
            if (items_.at(i).kind == ProactiveKind::Timer) {
                items_.removeAt(i);
                ++removed;
            }
        }
    } else {
        const qsizetype idx = findIndex(needle, ProactiveKind::Timer);
        if (idx < 0) return Error{ErrorCode::NotFound, u"No active timer matches \"%1\"."_s.arg(needle)};
        items_.removeAt(idx);
        removed = 1;
    }
    if (removed > 0) (void)save();
    return removed;
}

Result<ProactiveItem> ProactiveEngine::addReminder(qint64 dueAtMs, const QString &text, ProactiveAction action,
                                                   const QString &payload) {
    const QString cleanText = text.simplified();
    if (cleanText.isEmpty()) return Error{ErrorCode::InvalidArgument, u"Reminder text cannot be empty."_s};
    const qint64 now = nowMs();
    if (dueAtMs <= now) {
        return Error{ErrorCode::InvalidArgument, u"Reminder time must be in the future."_s};
    }
    if (items_.size() >= kMaxItems) {
        return Error{ErrorCode::InvalidArgument, u"Too many proactive items (%1 max)."_s.arg(kMaxItems)};
    }
    ProactiveItem item;
    item.id = nextId(u'r');
    item.kind = ProactiveKind::Reminder;
    item.label = cleanText;
    item.action = action;
    item.payload = payload.trimmed().isEmpty() ? cleanText : payload.trimmed();
    item.createdMs = now;
    item.dueAtMs = dueAtMs;
    items_.append(item);
    if (const Result<void> saved = save(); !saved) {
        items_.removeLast();
        return saved.error();
    }
    return item;
}

Result<ProactiveItem> ProactiveEngine::addRoutine(const QString &schedule, const QString &label,
                                                  ProactiveAction action, const QString &payload) {
    const QString cleanLabel = label.simplified();
    if (cleanLabel.isEmpty()) return Error{ErrorCode::InvalidArgument, u"Routine label cannot be empty."_s};
    const qint64 now = nowMs();
    const Result<qint64> nextRun = nextScheduleRunMs(schedule, now);
    if (!nextRun) return nextRun.error();
    if ((action == ProactiveAction::Prompt || action == ProactiveAction::Skill) && payload.trimmed().isEmpty()
        && cleanLabel.isEmpty()) {
        return Error{ErrorCode::InvalidArgument, u"Prompt/skill routine needs instructions or a skill name."_s};
    }
    if (items_.size() >= kMaxItems) {
        return Error{ErrorCode::InvalidArgument, u"Too many proactive items (%1 max)."_s.arg(kMaxItems)};
    }
    ProactiveItem item;
    item.id = nextId(u'c');
    item.kind = ProactiveKind::Routine;
    item.label = cleanLabel;
    item.schedule = schedule.simplified();
    item.action = action;
    item.payload = payload.trimmed().isEmpty() ? cleanLabel : payload.trimmed();
    item.createdMs = now;
    item.dueAtMs = nextRun.value();
    items_.append(item);
    if (const Result<void> saved = save(); !saved) {
        items_.removeLast();
        return saved.error();
    }
    return item;
}

Result<ProactiveItem> ProactiveEngine::addWatcher(const WatcherSpec &spec) {
    const QString wk = spec.watcherKind.trimmed().toLower();
    if (wk != u"process"_s && wk != u"build"_s && wk != u"battery"_s && wk != u"url"_s) {
        return Error{ErrorCode::InvalidArgument,
                     u"Unsupported watcher kind \"%1\" (expected process, build, battery, or url)."_s
                         .arg(spec.watcherKind)};
    }
    QString target = spec.target.trimmed();
    if ((wk == u"process"_s || wk == u"url"_s) && target.isEmpty()) {
        return Error{ErrorCode::InvalidArgument, u"Watcher kind \"%1\" requires a target."_s.arg(wk)};
    }
    if (wk == u"url"_s) {
        if (!target.contains(u"://"_s)) target = u"https://"_s + target;
        const QUrl parsed(target);
        if (!parsed.isValid() || (parsed.scheme() != u"http"_s && parsed.scheme() != u"https"_s)) {
            return Error{ErrorCode::InvalidArgument, u"Invalid watcher URL \"%1\"."_s.arg(spec.target)};
        }
    }
    if (wk == u"build"_s && target.isEmpty()) target = u"auto"_s;

    QString cond = spec.condition.trimmed().toLower();
    if (cond.isEmpty()) {
        if (wk == u"process"_s || wk == u"build"_s) cond = u"exit"_s;
        else if (wk == u"battery"_s) cond = u"below"_s;
        else if (wk == u"url"_s) cond = u"down"_s;
    }

    if (items_.size() >= kMaxItems) {
        return Error{ErrorCode::InvalidArgument, u"Too many proactive items (%1 max)."_s.arg(kMaxItems)};
    }
    const qint64 now = nowMs();
    ProactiveItem item;
    item.id = nextId(u'w');
    item.kind = ProactiveKind::Watcher;
    item.watcherKind = wk;
    item.watcherTarget = target;
    item.watcherCondition = cond;
    item.watcherThreshold = std::clamp(spec.threshold, 1, 999);
    item.repeat = spec.repeat;
    item.action = spec.action;
    if (!spec.label.trimmed().isEmpty()) {
        item.label = spec.label.trimmed();
    } else if (wk == u"battery"_s) {
        item.label = u"Battery %1 %2%"_s.arg(cond).arg(item.watcherThreshold);
    } else if (wk == u"url"_s) {
        item.label = u"URL %1 (%2)"_s.arg(target, cond);
    } else if (wk == u"build"_s) {
        item.label = u"Build watcher (%1)"_s.arg(target);
    } else {
        item.label = u"Process %1 (%2)"_s.arg(target, cond);
    }
    item.payload = spec.payload.trimmed().isEmpty() ? item.label : spec.payload.trimmed();
    item.createdMs = now;
    items_.append(item);
    if (const Result<void> saved = save(); !saved) {
        items_.removeLast();
        return saved.error();
    }
    return item;
}

Result<ProactiveItem> ProactiveEngine::removeItem(const QString &idOrLabel) {
    const qsizetype idx = findIndex(idOrLabel);
    if (idx < 0) return Error{ErrorCode::NotFound, u"No proactive item matches \"%1\"."_s.arg(idOrLabel.trimmed())};
    const ProactiveItem removed = items_.takeAt(idx);
    watcherState_.remove(removed.id);
    (void)save();
    return removed;
}

Result<ProactiveItem> ProactiveEngine::setItemEnabled(const QString &idOrLabel, bool enabled) {
    const qsizetype idx = findIndex(idOrLabel);
    if (idx < 0) return Error{ErrorCode::NotFound, u"No proactive item matches \"%1\"."_s.arg(idOrLabel.trimmed())};
    ProactiveItem &item = items_[idx];
    item.enabled = enabled;
    if (enabled && item.kind == ProactiveKind::Routine) {
        if (const Result<qint64> next = nextScheduleRunMs(item.schedule, nowMs())) item.dueAtMs = next.value();
    }
    (void)save();
    return item;
}

void ProactiveEngine::tick() {
    const qint64 now = nowMs();
    const bool wokeFromSleep = (lastTickMs_ > 0 && (now - lastTickMs_) > 15'000);
    lastTickMs_ = now;
    fireDueItems(now, wokeFromSleep);
    if (lastWatcherPollMs_ == 0 || (now - lastWatcherPollMs_) >= watcherPollMs_ || wokeFromSleep) {
        lastWatcherPollMs_ = now;
        pollWatchers(now);
    }
}

ProactiveAlert ProactiveEngine::buildAlert(const ProactiveItem &item, const QString &message, qint64 now,
                                           bool missed) const {
    ProactiveAlert alert;
    alert.itemId = item.id;
    alert.kind = item.kind;
    alert.action = item.action;
    alert.payload = item.payload;
    alert.missedCatchUp = missed;
    alert.triggeredAtMs = now;
    switch (item.kind) {
    case ProactiveKind::Timer:
        alert.title = u"Timer finished: %1"_s.arg(item.label);
        break;
    case ProactiveKind::Reminder:
        alert.title = u"Reminder: %1"_s.arg(item.label);
        break;
    case ProactiveKind::Routine:
        alert.title = missed ? u"Routine (catch-up): %1"_s.arg(item.label) : u"Routine: %1"_s.arg(item.label);
        break;
    case ProactiveKind::Watcher:
        alert.title = u"Watcher alert: %1"_s.arg(item.label);
        break;
    }
    alert.message = message;
    return alert;
}

void ProactiveEngine::fireDueItems(qint64 now, bool isStartupOrWake) {
    QList<ProactiveAlert> pendingAlerts;
    bool dirty = false;

    for (qsizetype i = 0; i < items_.size();) {
        ProactiveItem &item = items_[i];
        if (!item.enabled || item.kind == ProactiveKind::Watcher) {
            ++i;
            continue;
        }
        if (item.dueAtMs <= 0) {
            if (item.kind == ProactiveKind::Routine) {
                if (const Result<qint64> next = nextScheduleRunMs(item.schedule, now)) {
                    item.dueAtMs = next.value();
                    dirty = true;
                }
            }
            ++i;
            continue;
        }
        if (item.dueAtMs > now) {
            ++i;
            continue;
        }

        const bool missed = isStartupOrWake || (now - item.dueAtMs >= 60'000);
        if (item.kind == ProactiveKind::Timer) {
            const QString msg = missed ? u"Timer \"%1\" finished while Nexa was away."_s.arg(item.label)
                                       : u"Timer \"%1\" is up!"_s.arg(item.label);
            pendingAlerts.append(buildAlert(item, msg, now, missed));
            items_.removeAt(i);
            dirty = true;
            continue;
        }
        if (item.kind == ProactiveKind::Reminder) {
            const QString msg = missed ? u"Missed reminder: %1"_s.arg(item.label) : u"Reminder: %1"_s.arg(item.label);
            pendingAlerts.append(buildAlert(item, msg, now, missed));
            items_.removeAt(i);
            dirty = true;
            continue;
        }
        if (item.kind == ProactiveKind::Routine) {
            // Coalesce missed recurring intervals: fire AT MOST ONCE regardless of how many intervals elapsed,
            // and advance dueAtMs strictly past `now`!
            item.lastRunMs = now;
            ++item.fireCount;
            const Result<qint64> next = nextScheduleRunMs(item.schedule, now);
            if (next) {
                item.dueAtMs = next.value();
            } else {
                item.enabled = false;
            }
            const QString msg = missed
                                    ? u"Scheduled routine \"%1\" ran once on wake/startup."_s.arg(item.label)
                                    : u"Scheduled routine: %1"_s.arg(item.label);
            pendingAlerts.append(buildAlert(item, msg, now, missed));
            dirty = true;
            ++i;
            continue;
        }
        ++i;
    }

    if (dirty) (void)save();
    for (const ProactiveAlert &alert : pendingAlerts) {
        emit alertTriggered(alert);
    }
}

void ProactiveEngine::triggerWatcher(qsizetype index, const QString &message, qint64 now, bool *dirtyOut) {
    if (index < 0 || index >= items_.size()) return;
    ProactiveItem copy = items_.at(index);
    items_[index].lastRunMs = now;
    ++items_[index].fireCount;
    const ProactiveAlert alert = buildAlert(copy, message, now, false);
    if (!copy.repeat) {
        watcherState_.remove(copy.id);
        items_.removeAt(index);
    }
    if (dirtyOut) *dirtyOut = true;
    emit alertTriggered(alert);
}

void ProactiveEngine::pollWatchers(qint64 now) {
    bool dirty = false;
    for (qsizetype i = items_.size() - 1; i >= 0; --i) {
        if (i >= items_.size()) continue;
        const ProactiveItem &item = items_.at(i);
        if (!item.enabled || item.kind != ProactiveKind::Watcher) continue;

        WatcherRuntime &rt = watcherState_[item.id];
        if (item.watcherKind == u"process"_s || item.watcherKind == u"build"_s) {
            // Build watcher also supports watching a target artifact file's modification timestamp!
            if (item.watcherKind == u"build"_s && item.watcherTarget != u"auto"_s
                && (item.watcherCondition == u"changed"_s || QFileInfo::exists(item.watcherTarget))) {
                const QFileInfo fi(item.watcherTarget);
                const qint64 mtime = fi.exists() ? fi.lastModified().toMSecsSinceEpoch() : 0;
                if (!rt.seeded) {
                    rt.seeded = true;
                    rt.lastMtimeMs = mtime;
                } else if (mtime > 0 && mtime != rt.lastMtimeMs) {
                    rt.lastMtimeMs = mtime;
                    triggerWatcher(i, u"Build artifact updated: %1"_s.arg(item.watcherTarget), now, &dirty);
                }
                continue;
            }

            bool running = false;
            if (item.watcherKind == u"build"_s && item.watcherTarget == u"auto"_s) {
                for (const QString &procName : defaultBuildProcessNames()) {
                    if (probes_.isProcessRunning && probes_.isProcessRunning(procName)) {
                        running = true;
                        break;
                    }
                }
            } else if (probes_.isProcessRunning) {
                running = probes_.isProcessRunning(item.watcherTarget);
            }

            if (item.watcherCondition == u"running"_s || item.watcherCondition == u"started"_s) {
                if ((!rt.seeded || !rt.lastBool) && running) {
                    rt.seeded = true;
                    rt.lastBool = running;
                    triggerWatcher(i, u"%1 is now running."_s.arg(item.label), now, &dirty);
                    continue;
                }
            } else {
                // "exit" / completion: if process is already gone (or transitions from running -> not running)
                if (!running) {
                    const QString msg = item.watcherKind == u"build"_s
                                            ? u"Build finished (%1)."_s.arg(item.watcherTarget)
                                            : u"Process exited: %1."_s.arg(item.watcherTarget);
                    triggerWatcher(i, msg, now, &dirty);
                    continue;
                }
            }
            rt.seeded = true;
            rt.lastBool = running;
        } else if (item.watcherKind == u"battery"_s) {
            bool discharging = true;
            const std::optional<int> pct = probes_.batteryPercent ? probes_.batteryPercent(&discharging) : std::nullopt;
            if (!pct) continue;
            const bool wantBelow = item.watcherCondition != u"above"_s;
            const bool hit = wantBelow ? (*pct <= item.watcherThreshold && discharging)
                                       : (*pct >= item.watcherThreshold);
            const bool prevHit = rt.seeded && rt.lastBool;
            rt.seeded = true;
            rt.lastInt = *pct;
            rt.lastBool = hit;
            if (hit && !prevHit) {
                triggerWatcher(i,
                               wantBelow ? u"Battery dropped to %1% (threshold %2%)."_s.arg(*pct).arg(item.watcherThreshold)
                                         : u"Battery reached %1%."_s.arg(*pct),
                               now, &dirty);
            }
        } else if (item.watcherKind == u"url"_s) {
            if (rt.urlProbeInFlight || !probes_.checkUrl) continue;
            rt.urlProbeInFlight = true;
            const QString id = item.id;
            const QString target = item.watcherTarget;
            const QString cond = item.watcherCondition;
            const QPointer<ProactiveEngine> self(this);
            probes_.checkUrl(target, [self, id, target, cond](bool ok, int status, const QString &detail) {
                if (!self) return;
                auto it = self->watcherState_.find(id);
                if (it != self->watcherState_.end()) it->urlProbeInFlight = false;
                const qsizetype idx = self->findIndex(id, ProactiveKind::Watcher);
                if (idx < 0) return;
                WatcherRuntime &state = self->watcherState_[id];
                const bool wantUp = (cond == u"up"_s || cond == u"online"_s || cond == u"200"_s);
                const bool matched = wantUp ? ok : !ok;
                const bool wasMatched = state.seeded && state.lastBool;
                state.seeded = true;
                state.lastBool = matched;
                state.lastInt = status;
                if (matched && !wasMatched) {
                    bool urlDirty = false;
                    self->triggerWatcher(
                        idx,
                        wantUp ? u"URL %1 is now reachable (%2)."_s.arg(target, detail)
                               : u"URL %1 check failed (%2)."_s.arg(target, detail),
                        self->nowMs(), &urlDirty);
                    if (urlDirty) (void)self->save();
                }
            });
        }
    }
    if (dirty) (void)save();
}

QString ProactiveEngine::formatSummary() const {
    if (items_.isEmpty()) return u"No active timers, reminders, routines, or watchers."_s;
    const qint64 now = nowMs();
    QStringList lines;
    lines.reserve(items_.size());
    for (const ProactiveItem &it : items_) {
        switch (it.kind) {
        case ProactiveKind::Timer: {
            const qint64 remSec = std::max<qint64>(0, (it.dueAtMs - now + 999) / 1'000);
            lines.append(u"- [%1] Timer: %2 — %3 left"_s.arg(it.id, it.label, formatDuration(remSec)));
            break;
        }
        case ProactiveKind::Reminder: {
            const QString due = QDateTime::fromMSecsSinceEpoch(it.dueAtMs).toString(u"yyyy-MM-dd HH:mm"_s);
            lines.append(u"- [%1] Reminder: %2 — at %3 (%4)"_s.arg(it.id, it.label, due, proactiveActionKey(it.action)));
            break;
        }
        case ProactiveKind::Routine: {
            const QString next = it.dueAtMs > 0
                                     ? QDateTime::fromMSecsSinceEpoch(it.dueAtMs).toString(u"yyyy-MM-dd HH:mm"_s)
                                     : u"disabled"_s;
            lines.append(u"- [%1] Routine (%2): %3 — next %4 [%5]"_s.arg(
                it.id, it.schedule, it.label, next, proactiveActionKey(it.action)));
            break;
        }
        case ProactiveKind::Watcher:
            lines.append(u"- [%1] Watcher (%2:%3 %4): %5"_s.arg(
                it.id, it.watcherKind, it.watcherTarget, it.watcherCondition, it.label));
            break;
        }
    }
    return lines.join(u'\n');
}

QString ProactiveEngine::formatDuration(qint64 seconds) {
    if (seconds <= 0) return u"0s"_s;
    const qint64 h = seconds / 3600;
    const qint64 m = (seconds % 3600) / 60;
    const qint64 s = seconds % 60;
    QStringList parts;
    if (h > 0) parts.append(u"%1h"_s.arg(h));
    if (m > 0) parts.append(u"%1m"_s.arg(m));
    if (s > 0 || parts.isEmpty()) parts.append(u"%1s"_s.arg(s));
    return parts.join(u' ');
}

Result<int> ProactiveEngine::parseDurationSeconds(const QString &text) {
    QString clean = text.trimmed().toLower();
    if (clean.startsWith(u"in "_s)) clean = clean.mid(3).trimmed();
    if (clean.isEmpty()) return Error{ErrorCode::InvalidArgument, u"Duration is empty."_s};

    // Map common English & Roman-Urdu/Urdu number words for natural voice commands ("five minutes", "paanch minute").
    static const QList<std::pair<QString, QString>> kNumberWords{
        {u"half an hour"_s, u"30 minutes"_s}, {u"aadha ghanta"_s, u"30 minutes"_s}, {u"adha ghanta"_s, u"30 minutes"_s},
        {u"آدھا گھنٹہ"_s, u"30 minutes"_s},  {u"ek ghanta"_s, u"1 hour"_s},        {u"aik ghanta"_s, u"1 hour"_s},
        {u"an hour"_s, u"1 hour"_s},          {u"a minute"_s, u"1 minute"_s},       {u"ek minute"_s, u"1 minute"_s},
        {u"aik minute"_s, u"1 minute"_s},     {u"ایک منٹ"_s, u"1 minute"_s},        {u"ایک گھنٹہ"_s, u"1 hour"_s},
        {u"پانچ"_s, u"5"_s},                  {u"دس"_s, u"10"_s},                   {u"پندرہ"_s, u"15"_s},
        {u"بیس"_s, u"20"_s},                  {u"تیس"_s, u"30"_s},                  {u"دو"_s, u"2"_s},
        {u"تین"_s, u"3"_s},                   {u"چار"_s, u"4"_s},
    };
    for (const auto &[word, num] : kNumberWords) clean.replace(word, num);

    static const QHash<QString, int> kWordNums{
        {u"one"_s, 1},      {u"two"_s, 2},     {u"three"_s, 3},   {u"four"_s, 4},     {u"five"_s, 5},
        {u"six"_s, 6},      {u"seven"_s, 7},   {u"eight"_s, 8},   {u"nine"_s, 9},     {u"ten"_s, 10},
        {u"fifteen"_s, 15}, {u"twenty"_s, 20}, {u"thirty"_s, 30}, {u"forty"_s, 40},   {u"forty-five"_s, 45},
        {u"fifty"_s, 50},   {u"sixty"_s, 60},  {u"ek"_s, 1},      {u"aik"_s, 1},      {u"do"_s, 2},
        {u"teen"_s, 3},     {u"char"_s, 4},    {u"chaar"_s, 4},   {u"paanch"_s, 5},   {u"panch"_s, 5},
        {u"chhe"_s, 6},     {u"saat"_s, 7},    {u"aath"_s, 8},    {u"nau"_s, 9},      {u"das"_s, 10},
        {u"pandrah"_s, 15}, {u"bees"_s, 20},   {u"pachees"_s, 25},{u"tees"_s, 30},    {u"paintees"_s, 35},
        {u"chalees"_s, 40}, {u"pachas"_s, 50},
    };
    QStringList tokens = clean.split(QRegularExpression(u"\\s+"_s), Qt::SkipEmptyParts);
    for (QString &tok : tokens) {
        if (const auto it = kWordNums.constFind(tok); it != kWordNums.cend()) {
            tok = QString::number(it.value());
        }
    }
    clean = tokens.join(u' ');

    bool pureInt = false;
    const int directSec = clean.toInt(&pureInt);
    if (pureInt && directSec > 0) return directSec;

    static const QRegularExpression segRe(
        u"(\\d+)\\s*(h|hr|hrs|hour|hours|ghanta|ghante|ghantay|گھنٹہ|گھنٹے|"
        u"m|min|mins|minute|minutes|منٹ|"
        u"s|sec|secs|second|seconds|سیکنڈ)"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    qint64 totalSec = 0;
    int matches = 0;
    auto it = segRe.globalMatch(clean);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        const qint64 val = m.captured(1).toLongLong();
        const QString unit = m.captured(2).toLower();
        if (unit.startsWith(u'h') || unit.startsWith(u"ghant"_s) || unit.startsWith(u"گھنٹ"_s)) {
            totalSec += val * 3600;
        } else if (unit.startsWith(u'm') || unit == u"منٹ"_s) {
            totalSec += val * 60;
        } else {
            totalSec += val;
        }
        ++matches;
    }
    if (matches == 0 || totalSec <= 0 || totalSec > 30LL * 24 * 3600) {
        return Error{ErrorCode::InvalidArgument, u"Could not parse duration \"%1\"."_s.arg(text)};
    }
    return int(totalSec);
}

Result<qint64> ProactiveEngine::parseWhenMs(const QString &when, qint64 nowMs) {
    const QString trimmed = when.trimmed();
    if (trimmed.isEmpty()) return Error{ErrorCode::InvalidArgument, u"Reminder time is empty."_s};

    // 1. Relative duration ("in 15m", "10 minutes", "paanch minute baad")
    QString relCandidate = trimmed;
    relCandidate.remove(QRegularExpression(u"^(?:in|after)\\s+"_s, QRegularExpression::CaseInsensitiveOption));
    relCandidate.remove(QRegularExpression(u"\\s+(?:baad|bad|بعد)$"_s, QRegularExpression::CaseInsensitiveOption));
    if (const Result<int> dur = parseDurationSeconds(relCandidate)) {
        return nowMs + qint64(dur.value()) * 1'000;
    }

    // 2. ISO-8601 date-time ("2026-12-23T15:30" or "2026-12-23 15:30")
    QString isoNorm = trimmed;
    if (isoNorm.size() >= 16 && isoNorm.at(10) == u' ') isoNorm[10] = u'T';
    if (const QDateTime dt = QDateTime::fromString(isoNorm, Qt::ISODate); dt.isValid()) {
        const qint64 ms = dt.toMSecsSinceEpoch();
        if (ms <= nowMs) return Error{ErrorCode::InvalidArgument, u"Reminder timestamp is in the past."_s};
        return ms;
    }

    // 3. Clock time ("15:30", "3:30 pm", "tomorrow 9:00", "kal 10:00")
    QString clockText = trimmed;
    bool tomorrow = false;
    static const QRegularExpression tomRe(u"^(?:tomorrow|kal|کل)\\s+(?:at\\s+)?"_s,
                                          QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch tm = tomRe.match(clockText); tm.hasMatch()) {
        tomorrow = true;
        clockText = clockText.mid(tm.capturedLength()).trimmed();
    }
    if (const auto t = parseClockTime(clockText)) {
        const QDateTime nowDt = QDateTime::fromMSecsSinceEpoch(nowMs);
        QDate targetDate = nowDt.date();
        if (tomorrow) targetDate = targetDate.addDays(1);
        QDateTime candidate(targetDate, *t);
        if (!tomorrow && candidate.toMSecsSinceEpoch() <= nowMs) {
            candidate = QDateTime(targetDate.addDays(1), *t);
        }
        return candidate.toMSecsSinceEpoch();
    }

    return Error{ErrorCode::InvalidArgument,
                 u"Could not parse time \"%1\" (use e.g. \"in 20m\", \"17:30\", \"tomorrow 09:00\", or ISO date-time)."_s
                     .arg(when)};
}

Result<qint64> ProactiveEngine::nextScheduleRunMs(const QString &schedule, qint64 afterMs) {
    const Result<CronSpec> compiled = compileSchedule(schedule);
    if (!compiled) return compiled.error();
    const CronSpec &spec = compiled.value();

    // Advance strictly to the next whole minute after `afterMs`.
    QDateTime base = QDateTime::fromMSecsSinceEpoch(afterMs);
    base = base.addSecs(60 - base.time().second());
    base.setTime(QTime(base.time().hour(), base.time().minute(), 0, 0));
    if (base.toMSecsSinceEpoch() <= afterMs) base = base.addSecs(60);

    // Search up to 400 days forward, jumping whole days/hours when month, day, or hour does not match.
    const QDate limitDate = base.date().addDays(400);
    QDate date = base.date();
    int startHour = base.time().hour();
    int startMin = base.time().minute();

    while (date <= limitDate) {
        if (!spec.months[size_t(date.month())]) {
            date = QDate(date.year(), date.month(), 1).addMonths(1);
            startHour = 0;
            startMin = 0;
            continue;
        }
        if (!cronDayMatches(spec, date)) {
            date = date.addDays(1);
            startHour = 0;
            startMin = 0;
            continue;
        }
        for (int h = startHour; h < 24; ++h) {
            if (!spec.hours[size_t(h)]) {
                startMin = 0;
                continue;
            }
            for (int m = startMin; m < 60; ++m) {
                if (spec.minutes[size_t(m)]) {
                    const QDateTime hit(date, QTime(h, m, 0, 0));
                    if (hit.isValid() && hit.toMSecsSinceEpoch() > afterMs) {
                        return hit.toMSecsSinceEpoch();
                    }
                }
            }
            startMin = 0;
        }
        date = date.addDays(1);
        startHour = 0;
        startMin = 0;
    }

    return Error{ErrorCode::InvalidArgument,
                 u"Schedule \"%1\" has no matching occurrence within the next year."_s.arg(schedule)};
}

bool ProactiveEngine::defaultIsProcessRunning(const QString &target) {
    const QString needle = target.trimmed();
    if (needle.isEmpty()) return false;
    bool isPid = false;
    const qint64 wantedPid = needle.toLongLong(&isPid);
    const qint64 selfPid = QCoreApplication::applicationPid();

#ifdef Q_OS_WIN
    if (isPid && wantedPid > 0) {
        HANDLE proc = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, DWORD(wantedPid));
        if (!proc) return false;
        DWORD exitCode = 0;
        const bool alive = ::GetExitCodeProcess(proc, &exitCode) && exitCode == STILL_ACTIVE;
        ::CloseHandle(proc);
        return alive;
    }
    HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool found = false;
    if (::Process32FirstW(snap, &entry)) {
        do {
            if (qint64(entry.th32ProcessID) == selfPid) continue;
            const QString exe = QString::fromWCharArray(entry.szExeFile);
            if (exe.compare(needle, Qt::CaseInsensitive) == 0
                || QFileInfo(exe).completeBaseName().compare(needle, Qt::CaseInsensitive) == 0
                || exe.contains(needle, Qt::CaseInsensitive)) {
                found = true;
                break;
            }
        } while (::Process32NextW(snap, &entry));
    }
    ::CloseHandle(snap);
    return found;
#else
    if (isPid && wantedPid > 0) {
        return QDir(u"/proc/%1"_s.arg(wantedPid)).exists();
    }
    const QDir procDir(u"/proc"_s);
    if (!procDir.exists()) return false;
    const QStringList entries = procDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &entry : entries) {
        bool okPid = false;
        const qint64 pid = entry.toLongLong(&okPid);
        if (!okPid || pid <= 0 || pid == selfPid) continue;
        QFile commFile(u"/proc/%1/comm"_s.arg(entry));
        if (commFile.open(QIODevice::ReadOnly)) {
            const QString comm = QString::fromUtf8(commFile.readAll()).trimmed();
            if (comm.compare(needle, Qt::CaseInsensitive) == 0) return true;
        }
        QFile cmdFile(u"/proc/%1/cmdline"_s.arg(entry));
        if (cmdFile.open(QIODevice::ReadOnly)) {
            QByteArray raw = cmdFile.read(4096);
            raw.replace('\0', ' ');
            const QString cmdline = QString::fromUtf8(raw).trimmed();
            if (!cmdline.isEmpty() && cmdline.contains(needle, Qt::CaseInsensitive)) return true;
        }
    }
    return false;
#endif
}

std::optional<int> ProactiveEngine::defaultBatteryPercent(bool *dischargingOut) {
#ifdef Q_OS_WIN
    SYSTEM_POWER_STATUS sps{};
    if (!::GetSystemPowerStatus(&sps) || sps.BatteryLifePercent > 100 || (sps.BatteryFlag & 128) != 0) {
        return std::nullopt;
    }
    if (dischargingOut) *dischargingOut = (sps.ACLineStatus == 0);
    return int(sps.BatteryLifePercent);
#else
    const QDir psDir(u"/sys/class/power_supply"_s);
    if (!psDir.exists()) return std::nullopt;
    const QStringList supplies = psDir.entryList({u"BAT*"_s, u"CMB*"_s}, QDir::Dirs);
    for (const QString &bat : supplies) {
        QFile capFile(psDir.filePath(bat + u"/capacity"_s));
        if (!capFile.open(QIODevice::ReadOnly)) continue;
        bool ok = false;
        const int pct = QString::fromLatin1(capFile.readAll()).trimmed().toInt(&ok);
        if (!ok) continue;
        if (dischargingOut) {
            QFile stFile(psDir.filePath(bat + u"/status"_s));
            if (stFile.open(QIODevice::ReadOnly)) {
                const QString st = QString::fromLatin1(stFile.readAll()).trimmed();
                *dischargingOut = st.compare(u"Discharging"_s, Qt::CaseInsensitive) == 0;
            } else {
                *dischargingOut = true;
            }
        }
        return std::clamp(pct, 0, 100);
    }
    return std::nullopt;
#endif
}

} // namespace nexa
