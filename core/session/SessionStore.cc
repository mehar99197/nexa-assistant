#include "core/session/SessionStore.h"

#include "core/config/Portable.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QSet>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr int kVersion = 1;
constexpr QFileDevice::Permissions kPrivateFile = QFileDevice::ReadOwner | QFileDevice::WriteOwner;
constexpr QFileDevice::Permissions kGroupOrOther = QFileDevice::ReadGroup | QFileDevice::WriteGroup
    | QFileDevice::ExeGroup | QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther;

QString excerptAround(const QString &text, const QString &needle, int maxChars = 84) {
    const QString single = text.simplified();
    if (single.isEmpty()) return {};
    if (needle.isEmpty() || single.size() <= maxChars) {
        return single.size() <= maxChars ? single : (single.left(maxChars - 1) + u"…"_s);
    }
    const qsizetype pos = single.indexOf(needle, 0, Qt::CaseInsensitive);
    if (pos < 0) return single.left(maxChars - 1) + u"…"_s;
    const qsizetype start = std::max<qsizetype>(0, pos - 24);
    QString slice = single.mid(start, maxChars);
    if (start > 0) slice = u"…"_s + slice;
    if (start + maxChars < single.size()) slice += u"…"_s;
    return slice;
}

} // namespace

QJsonObject SessionStep::toJson() const {
    return QJsonObject{
        {u"tool"_s, tool},
        {u"ok"_s, ok},
        {u"summary"_s, summary},
        {u"elapsedMs"_s, elapsedMs},
    };
}

SessionStep SessionStep::fromJson(const QJsonObject &json) {
    return SessionStep{
        .tool = json.value(u"tool"_s).toString(),
        .ok = json.value(u"ok"_s).toBool(true),
        .summary = json.value(u"summary"_s).toString(),
        .elapsedMs = json.value(u"elapsedMs"_s).toInteger(),
    };
}

QJsonObject SessionTurn::toJson() const {
    QJsonObject obj{
        {u"role"_s, role},
        {u"text"_s, text},
        {u"timestampMs"_s, timestampMs},
    };
    if (!source.isEmpty()) obj.insert(u"source"_s, source);
    if (!attachments.isEmpty()) obj.insert(u"attachments"_s, attachments);
    if (!route.isEmpty()) obj.insert(u"route"_s, route);
    if (!via.isEmpty()) obj.insert(u"via"_s, via);
    if (!steps.isEmpty()) {
        QJsonArray arr;
        for (const SessionStep &st : steps) arr.append(st.toJson());
        obj.insert(u"steps"_s, arr);
    }
    return obj;
}

SessionTurn SessionTurn::fromJson(const QJsonObject &json) {
    SessionTurn turn;
    turn.role = json.value(u"role"_s).toString();
    turn.text = json.value(u"text"_s).toString();
    turn.source = json.value(u"source"_s).toString();
    turn.attachments = json.value(u"attachments"_s).toString();
    turn.route = json.value(u"route"_s).toString();
    turn.via = json.value(u"via"_s).toString();
    turn.timestampMs = json.value(u"timestampMs"_s).toInteger();
    for (const QJsonValue &v : json.value(u"steps"_s).toArray()) {
        if (v.isObject()) turn.steps.append(SessionStep::fromJson(v.toObject()));
    }
    return turn;
}

QList<ChatMessage> ChatSession::toConversationMessages() const {
    QList<ChatMessage> msgs;
    for (const SessionTurn &turn : turns) {
        if (turn.role == u"user"_s) {
            if (!turn.text.trimmed().isEmpty()) {
                msgs.append(ChatMessage{.role = Role::User, .text = turn.text});
            }
        } else if (turn.role == u"assistant"_s) {
            QString body = turn.text.trimmed();
            if (body.isEmpty() && !turn.steps.isEmpty()) {
                QStringList stepLines;
                for (const SessionStep &st : turn.steps) {
                    stepLines.append(u"[%1: %2]"_s.arg(st.tool, st.summary));
                }
                body = stepLines.join(u"\n"_s);
            }
            if (!body.isEmpty()) {
                msgs.append(ChatMessage{.role = Role::Assistant, .text = body});
            }
        }
    }
    return msgs;
}

QJsonObject ChatSession::toJson() const {
    QJsonArray turnArr;
    for (const SessionTurn &turn : turns) turnArr.append(turn.toJson());
    return QJsonObject{
        {u"id"_s, id},
        {u"title"_s, title},
        {u"customTitle"_s, customTitle},
        {u"pinned"_s, pinned},
        {u"createdMs"_s, createdMs},
        {u"updatedMs"_s, updatedMs},
        {u"turns"_s, turnArr},
    };
}

ChatSession ChatSession::fromJson(const QJsonObject &json) {
    ChatSession s;
    s.id = json.value(u"id"_s).toString().trimmed();
    s.title = json.value(u"title"_s).toString().trimmed();
    if (s.title.isEmpty()) s.title = u"New chat"_s;
    s.customTitle = json.value(u"customTitle"_s).toBool(false);
    s.pinned = json.value(u"pinned"_s).toBool(false);
    s.createdMs = json.value(u"createdMs"_s).toInteger();
    s.updatedMs = json.value(u"updatedMs"_s).toInteger(s.createdMs);
    for (const QJsonValue &v : json.value(u"turns"_s).toArray()) {
        if (v.isObject()) s.turns.append(SessionTurn::fromJson(v.toObject()));
    }
    return s;
}

QJsonObject SessionSummary::toJson() const {
    return QJsonObject{
        {u"id"_s, id},
        {u"title"_s, title},
        {u"preview"_s, preview},
        {u"pinned"_s, pinned},
        {u"turnCount"_s, turnCount},
        {u"updatedMs"_s, updatedMs},
    };
}

SessionStore::SessionStore(QString path, QObject *parent) : QObject(parent), path_(std::move(path)) {}

QString SessionStore::defaultPath() {
    return portable::dataDir() + u"/sessions.json"_s;
}

Result<void> SessionStore::load() {
    sessions_.clear();
    activeId_.clear();
    QFile file(path_);
    if (!file.exists()) {
        ensureActive();
        return {};
    }
    if (!file.open(QIODevice::ReadOnly)) {
        ensureActive();
        return Error{ErrorCode::Io, u"Cannot read %1: %2"_s.arg(path_, file.errorString())};
    }
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseError);
    file.close();
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()
        || doc.object().value(u"version"_s).toInt() != kVersion) {
        const QString aside = path_ + u".broken-"_s + QDateTime::currentDateTime().toString(u"yyyyMMdd-HHmmss"_s);
        QFile::rename(path_, aside);
        ensureActive();
        return Error{ErrorCode::Parse,
                     u"%1 could not be read; moved to %2 and sessions started fresh"_s.arg(path_, aside)};
    }
    const QJsonObject root = doc.object();
    QSet<QString> seen;
    for (const QJsonValue &v : root.value(u"sessions"_s).toArray()) {
        if (!v.isObject()) continue;
        ChatSession s = ChatSession::fromJson(v.toObject());
        if (s.id.isEmpty() || seen.contains(s.id)) continue;
        seen.insert(s.id);
        if (s.turns.size() > kMaxTurnsPerSession) {
            s.turns = s.turns.mid(s.turns.size() - kMaxTurnsPerSession);
        }
        sessions_.append(std::move(s));
        if (sessions_.size() >= kMaxSessions) break;
    }
    const QString savedActive = root.value(u"activeId"_s).toString().trimmed();
    if (!savedActive.isEmpty() && indexOfId(savedActive) >= 0) {
        activeId_ = savedActive;
    } else if (!sessions_.isEmpty()) {
        // Default to the most recently updated session.
        qsizetype newestIdx = 0;
        for (qsizetype i = 1; i < sessions_.size(); ++i) {
            if (sessions_.at(i).updatedMs > sessions_.at(newestIdx).updatedMs) newestIdx = i;
        }
        activeId_ = sessions_.at(newestIdx).id;
    } else {
        ensureActive();
    }
    if (file.permissions().testAnyFlags(kGroupOrOther)) file.setPermissions(kPrivateFile);
    return {};
}

Result<void> SessionStore::save() {
    if (path_.isEmpty()) return {};
    const QString directory = QFileInfo(path_).absolutePath();
    if (!QDir().mkpath(directory)) return Error{ErrorCode::Io, u"Cannot create %1"_s.arg(directory)};
    QSaveFile file(path_);
    if (!file.open(QIODevice::WriteOnly)) {
        return Error{ErrorCode::Io, u"Cannot write %1: %2"_s.arg(path_, file.errorString())};
    }
    file.setPermissions(kPrivateFile);
    QJsonArray arr;
    for (const ChatSession &s : sessions_) {
        // Skip persisting completely empty transient sessions unless pinned, custom-titled, or the sole session.
        if (s.turns.isEmpty() && !s.pinned && !s.customTitle && sessions_.size() > 1 && s.id != activeId_) {
            continue;
        }
        arr.append(s.toJson());
    }
    file.write(QJsonDocument(QJsonObject{
                                 {u"version"_s, kVersion},
                                 {u"activeId"_s, activeId_},
                                 {u"sessions"_s, arr},
                             })
                   .toJson(QJsonDocument::Indented));
    if (!file.commit()) return Error{ErrorCode::Io, u"Cannot save %1: %2"_s.arg(path_, file.errorString())};
    QFile::setPermissions(path_, kPrivateFile);
    return {};
}

const ChatSession *SessionStore::activeSession() const {
    const qsizetype idx = indexOfId(activeId_);
    return idx >= 0 ? &sessions_.at(idx) : nullptr;
}

const ChatSession *SessionStore::session(const QString &id) const {
    const qsizetype idx = indexOfId(id);
    return idx >= 0 ? &sessions_.at(idx) : nullptr;
}

const ChatSession *SessionStore::findSession(const QString &idOrQuery) const {
    const qsizetype idx = indexMatching(idOrQuery);
    return idx >= 0 ? &sessions_.at(idx) : nullptr;
}

qsizetype SessionStore::indexOfId(const QString &id) const {
    const QString needle = id.trimmed();
    if (needle.isEmpty()) return -1;
    for (qsizetype i = 0; i < sessions_.size(); ++i) {
        if (sessions_.at(i).id == needle) return i;
    }
    return -1;
}

qsizetype SessionStore::indexMatching(const QString &idOrQuery) const {
    const QString needle = idOrQuery.trimmed();
    if (needle.isEmpty()) return -1;
    if (const qsizetype exactId = indexOfId(needle); exactId >= 0) return exactId;

    // Exact title match (case-insensitive)
    for (qsizetype i = 0; i < sessions_.size(); ++i) {
        if (sessions_.at(i).title.compare(needle, Qt::CaseInsensitive) == 0) return i;
    }
    // 1-indexed numeric index in listSummaries() order ("session 2", "2")
    bool numOk = false;
    const int ordinal = needle.toInt(&numOk);
    if (numOk && ordinal >= 1) {
        const QList<SessionSummary> ordered = listSummaries();
        if (ordinal <= ordered.size()) return indexOfId(ordered.at(ordinal - 1).id);
    }
    // Substring match in title, preferring most recently updated
    qsizetype best = -1;
    for (qsizetype i = 0; i < sessions_.size(); ++i) {
        if (sessions_.at(i).title.contains(needle, Qt::CaseInsensitive)) {
            if (best < 0 || sessions_.at(i).updatedMs > sessions_.at(best).updatedMs) best = i;
        }
    }
    if (best >= 0) return best;
    // Substring match inside turn text
    for (qsizetype i = 0; i < sessions_.size(); ++i) {
        const bool inTurns = std::any_of(sessions_.at(i).turns.cbegin(), sessions_.at(i).turns.cend(),
                                         [&needle](const SessionTurn &t) {
                                             return t.text.contains(needle, Qt::CaseInsensitive);
                                         });
        if (inTurns && (best < 0 || sessions_.at(i).updatedMs > sessions_.at(best).updatedMs)) best = i;
    }
    return best;
}

QString SessionStore::nextId() const {
    for (;;) {
        const QString id = u"s"_s + QString::number(QRandomGenerator::global()->bounded(0x100000, 0xffffff), 16);
        if (indexOfId(id) < 0) return id;
    }
}

QString SessionStore::autoTitleFor(const QString &firstUserText) {
    QString line = firstUserText.section(u'\n', 0, 0).simplified();
    if (line.isEmpty()) return u"New chat"_s;
    if (line.size() > 60) line = line.left(59).trimmed() + u"…"_s;
    return line;
}

ChatSession &SessionStore::ensureActive() {
    if (const qsizetype idx = indexOfId(activeId_); idx >= 0) return sessions_[idx];
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    ChatSession fresh;
    fresh.id = nextId();
    fresh.title = u"New chat"_s;
    fresh.createdMs = now;
    fresh.updatedMs = now;
    sessions_.append(fresh);
    activeId_ = fresh.id;
    return sessions_.last();
}

void SessionStore::pruneExcessSessions() {
    while (sessions_.size() > kMaxSessions) {
        qsizetype victim = -1;
        for (qsizetype i = 0; i < sessions_.size(); ++i) {
            const ChatSession &s = sessions_.at(i);
            if (s.id == activeId_ || s.pinned) continue;
            if (victim < 0 || s.updatedMs < sessions_.at(victim).updatedMs) victim = i;
        }
        if (victim < 0) break;
        sessions_.removeAt(victim);
    }
}

ChatSession SessionStore::startNewSession(const QString &title) {
    const QString custom = title.simplified();
    if (const qsizetype curIdx = indexOfId(activeId_); curIdx >= 0) {
        ChatSession &cur = sessions_[curIdx];
        if (cur.turns.isEmpty() && !cur.pinned && !cur.customTitle && custom.isEmpty()) {
            cur.updatedMs = QDateTime::currentMSecsSinceEpoch();
            emit activeSessionChanged(cur.id);
            emit changed();
            return cur;
        }
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    ChatSession fresh;
    fresh.id = nextId();
    fresh.title = custom.isEmpty() ? u"New chat"_s : custom;
    fresh.customTitle = !custom.isEmpty();
    fresh.createdMs = now;
    fresh.updatedMs = now;
    sessions_.append(fresh);
    activeId_ = fresh.id;
    pruneExcessSessions();
    (void)save();
    emit activeSessionChanged(fresh.id);
    emit changed();
    return fresh;
}

Result<ChatSession> SessionStore::switchSession(const QString &idOrQuery) {
    const qsizetype idx = indexMatching(idOrQuery);
    if (idx < 0) {
        return Error{ErrorCode::NotFound, u"No saved chat session matches \"%1\"."_s.arg(idOrQuery.trimmed())};
    }
    const QString newId = sessions_.at(idx).id;
    const bool switched = (activeId_ != newId);
    activeId_ = newId;
    (void)save();
    if (switched) emit activeSessionChanged(activeId_);
    emit changed();
    return sessions_.at(idx);
}

Result<ChatSession> SessionStore::renameSession(const QString &id, const QString &newTitle) {
    const QString clean = newTitle.simplified();
    if (clean.isEmpty()) return Error{ErrorCode::InvalidArgument, u"Session title cannot be empty."_s};
    const qsizetype idx = indexOfId(id.isEmpty() ? activeId_ : id);
    if (idx < 0) return Error{ErrorCode::NotFound, u"Session not found."_s};
    sessions_[idx].title = clean.left(100);
    sessions_[idx].customTitle = true;
    sessions_[idx].updatedMs = QDateTime::currentMSecsSinceEpoch();
    (void)save();
    emit changed();
    return sessions_.at(idx);
}

Result<ChatSession> SessionStore::setPinned(const QString &id, bool pinned) {
    const qsizetype idx = indexOfId(id.isEmpty() ? activeId_ : id);
    if (idx < 0) return Error{ErrorCode::NotFound, u"Session not found."_s};
    sessions_[idx].pinned = pinned;
    (void)save();
    emit changed();
    return sessions_.at(idx);
}

Result<void> SessionStore::deleteSession(const QString &id) {
    const qsizetype idx = indexMatching(id);
    if (idx < 0) return Error{ErrorCode::NotFound, u"No chat session matches \"%1\"."_s.arg(id)};
    const QString deletedId = sessions_.at(idx).id;
    sessions_.removeAt(idx);
    const bool deletedActive = (deletedId == activeId_);
    if (sessions_.isEmpty()) {
        activeId_.clear();
        ensureActive();
    } else if (deletedActive) {
        const QList<SessionSummary> ordered = listSummaries();
        activeId_ = ordered.first().id;
    }
    (void)save();
    if (deletedActive) emit activeSessionChanged(activeId_);
    emit changed();
    return {};
}

void SessionStore::recordUserTurn(const QString &text, const QString &source, const QString &attachments) {
    ChatSession &s = ensureActive();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (!s.customTitle && s.turns.isEmpty() && !text.trimmed().isEmpty()) {
        s.title = autoTitleFor(text);
    }
    SessionTurn turn;
    turn.role = u"user"_s;
    turn.text = text;
    turn.source = source;
    turn.attachments = attachments;
    turn.timestampMs = now;
    s.turns.append(std::move(turn));
    if (s.turns.size() > kMaxTurnsPerSession) {
        s.turns.removeFirst();
    }
    s.updatedMs = now;
    (void)save();
    emit changed();
}

void SessionStore::recordAssistantTurn(const QString &text, const QString &route, const QString &via,
                                       const QList<SessionStep> &steps) {
    if (text.trimmed().isEmpty() && steps.isEmpty()) return;
    ChatSession &s = ensureActive();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    SessionTurn turn;
    turn.role = u"assistant"_s;
    turn.text = text;
    turn.route = route;
    turn.via = via;
    turn.timestampMs = now;
    turn.steps = steps;
    s.turns.append(std::move(turn));
    if (s.turns.size() > kMaxTurnsPerSession) {
        s.turns.removeFirst();
    }
    s.updatedMs = now;
    (void)save();
    emit changed();
}

void SessionStore::recordNotice(const QString &text, bool isError) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) return;
    ChatSession &s = ensureActive();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    SessionTurn turn;
    turn.role = isError ? u"error"_s : u"notice"_s;
    turn.text = trimmed;
    turn.timestampMs = now;
    s.turns.append(std::move(turn));
    if (s.turns.size() > kMaxTurnsPerSession) {
        s.turns.removeFirst();
    }
    s.updatedMs = now;
    (void)save();
    emit changed();
}

QList<SessionSummary> SessionStore::listSummaries(const QString &searchQuery) const {
    const QString query = searchQuery.trimmed();
    QList<SessionSummary> out;
    out.reserve(sessions_.size());

    for (const ChatSession &s : sessions_) {
        QString matchedPreview;
        bool match = query.isEmpty();
        if (!match && s.title.contains(query, Qt::CaseInsensitive)) {
            match = true;
        }
        if (!match) {
            for (auto it = s.turns.crbegin(); it != s.turns.crend(); ++it) {
                if (it->text.contains(query, Qt::CaseInsensitive)) {
                    match = true;
                    matchedPreview = excerptAround(it->text, query);
                    break;
                }
                for (const SessionStep &st : it->steps) {
                    if (st.tool.contains(query, Qt::CaseInsensitive)
                        || st.summary.contains(query, Qt::CaseInsensitive)) {
                        match = true;
                        matchedPreview = excerptAround(u"%1: %2"_s.arg(st.tool, st.summary), query);
                        break;
                    }
                }
                if (match) break;
            }
        }
        if (!match) continue;

        if (matchedPreview.isEmpty()) {
            for (auto it = s.turns.crbegin(); it != s.turns.crend(); ++it) {
                if (!it->text.trimmed().isEmpty()) {
                    matchedPreview = excerptAround(it->text, {});
                    break;
                }
                if (!it->steps.isEmpty()) {
                    matchedPreview = excerptAround(it->steps.last().summary, {});
                    break;
                }
            }
            if (matchedPreview.isEmpty()) matchedPreview = u"Empty conversation"_s;
        }

        out.append(SessionSummary{
            .id = s.id,
            .title = s.title,
            .preview = matchedPreview,
            .pinned = s.pinned,
            .turnCount = int(s.turns.size()),
            .updatedMs = s.updatedMs,
        });
    }

    std::stable_sort(out.begin(), out.end(), [](const SessionSummary &a, const SessionSummary &b) {
        if (a.pinned != b.pinned) return a.pinned > b.pinned;
        return a.updatedMs > b.updatedMs;
    });
    return out;
}

} // namespace nexa
