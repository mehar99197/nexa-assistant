#include "remote/RemoteProtocol.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>

#include <cmath>

using namespace Qt::StringLiterals;

namespace nexa::remote {

namespace {

QByteArray message(const QString &type, QJsonObject fields = {}) {
    fields.insert(u"t"_s, type);
    return QJsonDocument(fields).toJson(QJsonDocument::Compact);
}

QJsonObject encodeTheme(const ThemeStyle &s) {
    QJsonObject obj{
        {u"themeId"_s, s.themeId},
        {u"designId"_s, s.designId},
        {u"ground"_s, s.ground},
        {u"panel"_s, s.panel},
        {u"panelRaised"_s, s.panelRaised},
        {u"line"_s, s.line},
        {u"text"_s, s.text},
        {u"muted"_s, s.muted},
        {u"idle"_s, s.idle},
        {u"wake"_s, s.wake},
        {u"listen"_s, s.listen},
        {u"stt"_s, s.stt},
        {u"think"_s, s.think},
        {u"act"_s, s.act},
        {u"speak"_s, s.speak},
        {u"fast"_s, s.fast},
        {u"error"_s, s.error},
        {u"onAccent"_s, s.onAccent},
        {u"fontFace"_s, s.fontFace},
        {u"bubbleStyle"_s, s.bubbleStyle},
        {u"radius"_s, s.radius},
    };
    return obj;
}

std::optional<ThemeStyle> decodeTheme(const QJsonValue &val) {
    if (!val.isObject()) return std::nullopt;
    const QJsonObject o = val.toObject();
    ThemeStyle s;
    s.themeId = o.value(u"themeId"_s).toString();
    s.designId = o.value(u"designId"_s).toString();
    s.ground = o.value(u"ground"_s).toString();
    s.panel = o.value(u"panel"_s).toString();
    s.panelRaised = o.value(u"panelRaised"_s).toString();
    s.line = o.value(u"line"_s).toString();
    s.text = o.value(u"text"_s).toString();
    s.muted = o.value(u"muted"_s).toString();
    s.idle = o.value(u"idle"_s).toString();
    s.wake = o.value(u"wake"_s).toString();
    s.listen = o.value(u"listen"_s).toString();
    s.stt = o.value(u"stt"_s).toString();
    s.think = o.value(u"think"_s).toString();
    s.act = o.value(u"act"_s).toString();
    s.speak = o.value(u"speak"_s).toString();
    s.fast = o.value(u"fast"_s).toString();
    s.error = o.value(u"error"_s).toString();
    s.onAccent = o.value(u"onAccent"_s).toString();
    s.fontFace = o.value(u"fontFace"_s).toString();
    s.bubbleStyle = o.value(u"bubbleStyle"_s).toString();
    s.radius = o.value(u"radius"_s).toInt(10);
    if (s.isEmpty()) return std::nullopt;
    return s;
}

QJsonObject encodeLiveState(const LiveState &s) {
    QJsonObject obj{
        {u"active"_s, s.active},
        {u"phase"_s, s.phase},
        {u"mode"_s, s.mode},
        {u"engine"_s, s.engine},
        {u"engineLabel"_s, s.engineLabel},
        {u"inputMode"_s, s.inputMode},
        {u"micMuted"_s, s.micMuted},
        {u"screenBlinded"_s, s.screenBlinded},
        {u"ticker"_s, s.ticker},
        {u"paused"_s, s.paused},
        {u"pauseReason"_s, s.pauseReason},
        {u"guidedAvailable"_s, s.guidedAvailable},
        {u"guidedLabel"_s, s.guidedLabel},
        {u"geminiAvailable"_s, s.geminiAvailable},
        {u"openAiRealtimeAvailable"_s, s.openAiRealtimeAvailable},
    };
    if (s.approvalId > 0) {
        obj.insert(u"approvalId"_s, qint64(s.approvalId));
        obj.insert(u"approvalTool"_s, s.approvalTool);
        obj.insert(u"approvalSummary"_s, s.approvalSummary);
        obj.insert(u"approvalRisk"_s, s.approvalRisk);
    }
    return obj;
}

LiveState decodeLiveState(const QJsonObject &o) {
    LiveState s;
    s.active = o.value(u"active"_s).toBool();
    s.phase = o.value(u"phase"_s).toString();
    s.mode = o.value(u"mode"_s).toString();
    s.engine = o.value(u"engine"_s).toString();
    s.engineLabel = o.value(u"engineLabel"_s).toString();
    s.inputMode = o.value(u"inputMode"_s).toString();
    s.micMuted = o.value(u"micMuted"_s).toBool();
    s.screenBlinded = o.value(u"screenBlinded"_s).toBool();
    s.ticker = o.value(u"ticker"_s).toString();
    s.paused = o.value(u"paused"_s).toBool();
    s.pauseReason = o.value(u"pauseReason"_s).toString();
    s.guidedAvailable = o.value(u"guidedAvailable"_s).toBool();
    s.guidedLabel = o.value(u"guidedLabel"_s).toString();
    s.geminiAvailable = o.value(u"geminiAvailable"_s).toBool();
    s.openAiRealtimeAvailable = o.value(u"openAiRealtimeAvailable"_s).toBool();
    s.approvalId = quint64(std::max<qint64>(0, o.value(u"approvalId"_s).toInteger()));
    s.approvalTool = o.value(u"approvalTool"_s).toString();
    s.approvalSummary = o.value(u"approvalSummary"_s).toString();
    s.approvalRisk = o.value(u"approvalRisk"_s).toString();
    return s;
}

bool isKnownLiveAction(const QString &action) {
    static const QHash<QString, bool> allowed{
        {u"enter"_s, true},     {u"exit"_s, true},       {u"mode"_s, true},      {u"engine"_s, true},
        {u"steer"_s, true},     {u"pause"_s, true},      {u"resume"_s, true},    {u"stop"_s, true},
        {u"do_it"_s, true},     {u"answer"_s, true},     {u"input_mode"_s, true}, {u"mic_mute"_s, true},
    };
    return allowed.contains(action);
}

bool parsePositiveId(const QJsonValue &val, quint64 *out) {
    if (!val.isDouble()) return false;
    const double number = val.toDouble();
    if (number < 1 || number > 9.0e15 || number != std::floor(number)) return false;
    *out = quint64(number);
    return true;
}

QJsonObject encodeSessionsSnapshot(const SessionsSnapshot &s) {
    QJsonArray list;
    for (const RemoteSessionSummary &item : s.sessions) {
        list.append(QJsonObject{
            {u"id"_s, item.id},
            {u"title"_s, item.title},
            {u"preview"_s, item.preview},
            {u"pinned"_s, item.pinned},
            {u"turnCount"_s, item.turnCount},
            {u"updatedMs"_s, item.updatedMs},
        });
    }
    QJsonObject obj{
        {u"activeId"_s, s.activeSessionId},
        {u"activeTitle"_s, s.activeTitle},
        {u"includeTurns"_s, s.includeTurns},
        {u"sessions"_s, list},
    };
    if (s.includeTurns) {
        QJsonArray turns;
        for (const RemoteSessionTurn &turn : s.activeTurns) {
            QJsonObject t{
                {u"role"_s, turn.role},
                {u"text"_s, turn.text},
            };
            if (!turn.source.isEmpty()) t.insert(u"source"_s, turn.source);
            if (!turn.attachments.isEmpty()) t.insert(u"attachments"_s, turn.attachments);
            if (!turn.steps.isEmpty()) t.insert(u"steps"_s, QJsonArray::fromStringList(turn.steps));
            turns.append(t);
        }
        obj.insert(u"turns"_s, turns);
    }
    return obj;
}

SessionsSnapshot decodeSessionsSnapshot(const QJsonObject &o) {
    SessionsSnapshot s;
    s.activeSessionId = o.value(u"activeId"_s).toString();
    s.activeTitle = o.value(u"activeTitle"_s).toString();
    s.includeTurns = o.value(u"includeTurns"_s).toBool(o.contains(u"turns"_s));
    for (const QJsonValue &v : o.value(u"sessions"_s).toArray()) {
        if (!v.isObject()) continue;
        const QJsonObject item = v.toObject();
        RemoteSessionSummary sum;
        sum.id = item.value(u"id"_s).toString();
        sum.title = item.value(u"title"_s).toString();
        sum.preview = item.value(u"preview"_s).toString();
        sum.pinned = item.value(u"pinned"_s).toBool();
        sum.turnCount = item.value(u"turnCount"_s).toInt();
        sum.updatedMs = item.value(u"updatedMs"_s).toInteger();
        if (!sum.id.isEmpty()) s.sessions.append(std::move(sum));
    }
    if (s.includeTurns) {
        for (const QJsonValue &v : o.value(u"turns"_s).toArray()) {
            if (!v.isObject()) continue;
            const QJsonObject item = v.toObject();
            RemoteSessionTurn turn;
            turn.role = item.value(u"role"_s).toString();
            turn.text = item.value(u"text"_s).toString();
            turn.source = item.value(u"source"_s).toString();
            turn.attachments = item.value(u"attachments"_s).toString();
            for (const QJsonValue &step : item.value(u"steps"_s).toArray()) {
                if (step.isString()) turn.steps.append(step.toString());
            }
            s.activeTurns.append(std::move(turn));
        }
    }
    return s;
}

QJsonObject encodeMissionSnapshot(const MissionSnapshot &m) {
    QJsonArray tasks;
    for (const RemoteTaskItem &item : m.tasks) {
        QJsonObject t{
            {u"id"_s, qint64(item.id)},
            {u"parentId"_s, qint64(item.parentId)},
            {u"agentId"_s, item.agentId},
            {u"role"_s, item.role},
            {u"title"_s, item.title},
            {u"state"_s, item.state},
            {u"subStatus"_s, item.subStatus},
            {u"progress"_s, item.progress},
            {u"steps"_s, item.steps},
            {u"toolCalls"_s, item.toolCalls},
        };
        if (!item.checklist.isEmpty()) t.insert(u"checklist"_s, QJsonArray::fromStringList(item.checklist));
        if (!item.lastError.isEmpty()) t.insert(u"lastError"_s, item.lastError);
        tasks.append(t);
    }
    return QJsonObject{
        {u"running"_s, m.running},
        {u"queued"_s, m.queued},
        {u"awaiting"_s, m.awaiting},
        {u"slotsTotal"_s, m.slotsTotal},
        {u"doneToday"_s, m.doneToday},
        {u"tasks"_s, tasks},
    };
}

MissionSnapshot decodeMissionSnapshot(const QJsonObject &o) {
    MissionSnapshot m;
    m.running = o.value(u"running"_s).toInt();
    m.queued = o.value(u"queued"_s).toInt();
    m.awaiting = o.value(u"awaiting"_s).toInt();
    m.slotsTotal = o.value(u"slotsTotal"_s).toInt();
    m.doneToday = o.value(u"doneToday"_s).toInt();
    for (const QJsonValue &v : o.value(u"tasks"_s).toArray()) {
        if (!v.isObject()) continue;
        const QJsonObject item = v.toObject();
        RemoteTaskItem t;
        t.id = quint64(std::max<qint64>(0, item.value(u"id"_s).toInteger()));
        t.parentId = quint64(std::max<qint64>(0, item.value(u"parentId"_s).toInteger()));
        t.agentId = item.value(u"agentId"_s).toString();
        t.role = item.value(u"role"_s).toString();
        t.title = item.value(u"title"_s).toString();
        t.state = item.value(u"state"_s).toString();
        t.subStatus = item.value(u"subStatus"_s).toString();
        t.progress = item.value(u"progress"_s).toInt();
        t.steps = item.value(u"steps"_s).toInt();
        t.toolCalls = item.value(u"toolCalls"_s).toInt();
        for (const QJsonValue &c : item.value(u"checklist"_s).toArray()) {
            if (c.isString()) t.checklist.append(c.toString());
        }
        t.lastError = item.value(u"lastError"_s).toString();
        if (t.id > 0) m.tasks.append(std::move(t));
    }
    return m;
}

QJsonArray encodeProactiveItems(const QList<RemoteProactiveItem> &items) {
    QJsonArray arr;
    for (const RemoteProactiveItem &item : items) {
        arr.append(QJsonObject{
            {u"id"_s, item.id},
            {u"kind"_s, item.kind},
            {u"label"_s, item.label},
            {u"action"_s, item.action},
            {u"detail"_s, item.detail},
            {u"enabled"_s, item.enabled},
            {u"dueAtMs"_s, item.dueAtMs},
            {u"durationSec"_s, item.durationSec},
        });
    }
    return arr;
}

QList<RemoteProactiveItem> decodeProactiveItems(const QJsonArray &arr) {
    QList<RemoteProactiveItem> out;
    for (const QJsonValue &v : arr) {
        if (!v.isObject()) continue;
        const QJsonObject o = v.toObject();
        RemoteProactiveItem item;
        item.id = o.value(u"id"_s).toString();
        item.kind = o.value(u"kind"_s).toString();
        item.label = o.value(u"label"_s).toString();
        item.action = o.value(u"action"_s).toString();
        item.detail = o.value(u"detail"_s).toString();
        item.enabled = o.value(u"enabled"_s).toBool(true);
        item.dueAtMs = o.value(u"dueAtMs"_s).toInteger();
        item.durationSec = o.value(u"durationSec"_s).toInt();
        if (!item.id.isEmpty()) out.append(std::move(item));
    }
    return out;
}

QJsonObject encodeProactiveAlert(const RemoteProactiveAlert &a) {
    return QJsonObject{
        {u"itemId"_s, a.itemId},
        {u"kind"_s, a.kind},
        {u"title"_s, a.title},
        {u"message"_s, a.message},
        {u"action"_s, a.action},
        {u"missedCatchUp"_s, a.missedCatchUp},
        {u"triggeredAtMs"_s, a.triggeredAtMs},
    };
}

RemoteProactiveAlert decodeProactiveAlert(const QJsonObject &o) {
    RemoteProactiveAlert a;
    a.itemId = o.value(u"itemId"_s).toString();
    a.kind = o.value(u"kind"_s).toString();
    a.title = o.value(u"title"_s).toString();
    a.message = o.value(u"message"_s).toString();
    a.action = o.value(u"action"_s).toString();
    a.missedCatchUp = o.value(u"missedCatchUp"_s).toBool();
    a.triggeredAtMs = o.value(u"triggeredAtMs"_s).toInteger();
    return a;
}

} // namespace

std::optional<ClientMessage> decode(QByteArrayView frame) {
    if (frame.isEmpty() || frame.size() > kMaxTextFrame) return std::nullopt;
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(frame.toByteArray(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) return std::nullopt;
    const QJsonObject object = document.object();
    const QString type = object.value(u"t"_s).toString();

    ClientMessage parsed;
    if (type == u"hello") {
        parsed.type = ClientMessage::Type::Hello;
        parsed.token = object.value(u"token"_s).toString();
        if (parsed.token.isEmpty()) return std::nullopt;
    } else if (type == u"text") {
        parsed.type = ClientMessage::Type::Text;
        parsed.text = object.value(u"text"_s).toString().trimmed();
        if (parsed.text.isEmpty()) return std::nullopt;
    } else if (type == u"cancel") {
        parsed.type = ClientMessage::Type::Cancel;
    } else if (type == u"ping") {
        parsed.type = ClientMessage::Type::Ping;
    } else if (type == u"unlock") {
        parsed.type = ClientMessage::Type::Unlock;
    } else if (type == u"answer") {
        // Exactly a positive whole number and a yes or no: an answer is never guessed into a "yes".
        const QJsonValue id = object.value(u"id"_s);
        const QJsonValue allow = object.value(u"allow"_s);
        if (!id.isDouble() || !allow.isBool()) return std::nullopt;
        const double number = id.toDouble();
        if (number < 1 || number > 9.0e15 || number != std::floor(number)) return std::nullopt;
        parsed.type = ClientMessage::Type::Answer;
        parsed.id = quint64(number);
        parsed.allow = allow.toBool();
    } else if (type == u"live_action") {
        const QString action = object.value(u"action"_s).toString().trimmed().toLower();
        if (!isKnownLiveAction(action)) return std::nullopt;
        parsed.type = ClientMessage::Type::LiveAction;
        parsed.action = action;
        parsed.arg = object.value(u"arg"_s).toString().trimmed();
        if (action == u"steer" && parsed.arg.isEmpty()) return std::nullopt;
        if (action == u"answer") {
            const QJsonValue id = object.value(u"id"_s);
            const QJsonValue allow = object.value(u"allow"_s);
            if (!id.isDouble() || !allow.isBool()) return std::nullopt;
            const double number = id.toDouble();
            if (number < 1 || number > 9.0e15 || number != std::floor(number)) return std::nullopt;
            parsed.id = quint64(number);
            parsed.allow = allow.toBool();
        } else if (action == u"mic_mute") {
            parsed.allow = object.value(u"allow"_s).toBool();
        }
    } else if (type == u"session_action") {
        const QString action = object.value(u"action"_s).toString().trimmed().toLower();
        const QString target = object.value(u"target"_s).toString().trimmed();
        const QString arg = object.value(u"arg"_s).toString().trimmed();
        if (action == u"new") {
            // Optional `arg` holds custom title.
        } else if (action == u"switch" || action == u"delete") {
            if (target.isEmpty()) return std::nullopt;
        } else if (action == u"rename") {
            if (target.isEmpty() || arg.isEmpty()) return std::nullopt;
        } else if (action == u"pin") {
            if (target.isEmpty() || !object.value(u"allow"_s).isBool()) return std::nullopt;
            parsed.allow = object.value(u"allow"_s).toBool();
        } else {
            return std::nullopt;
        }
        parsed.type = ClientMessage::Type::SessionAction;
        parsed.action = action;
        parsed.target = target;
        parsed.arg = arg;
    } else if (type == u"mission_action") {
        const QString action = object.value(u"action"_s).toString().trimmed().toLower();
        const QString arg = object.value(u"arg"_s).toString().trimmed();
        quint64 id = 0;
        if (action == u"pause" || action == u"resume" || action == u"stop" || action == u"remove") {
            if (!parsePositiveId(object.value(u"id"_s), &id)) return std::nullopt;
        } else if (action == u"add") {
            if (arg.isEmpty()) return std::nullopt;
        } else if (action != u"pause_all" && action != u"stop_all") {
            return std::nullopt;
        }
        parsed.type = ClientMessage::Type::MissionAction;
        parsed.action = action;
        parsed.id = id;
        parsed.arg = arg;
    } else if (type == u"proactive_action") {
        const QString action = object.value(u"action"_s).toString().trimmed().toLower();
        const QString target = object.value(u"target"_s).toString().trimmed();
        const QString arg = object.value(u"arg"_s).toString().trimmed();
        if (action == u"add_timer") {
            if (arg.isEmpty()) return std::nullopt;
        } else if (action == u"cancel_timer" || action == u"remove") {
            if (target.isEmpty()) return std::nullopt;
        } else if (action == u"toggle") {
            if (target.isEmpty() || !object.value(u"allow"_s).isBool()) return std::nullopt;
            parsed.allow = object.value(u"allow"_s).toBool();
        } else {
            return std::nullopt;
        }
        parsed.type = ClientMessage::Type::ProactiveAction;
        parsed.action = action;
        parsed.target = target;
        parsed.arg = arg;
    } else {
        return std::nullopt;
    }
    return parsed;
}

QByteArray welcome(const QString &device, bool voice, bool busy, const QString &mode, const QList<RemoteRoute> &routes,
                   const QString &fingerprint, const std::optional<ThemeStyle> &themeStyle) {
    QJsonObject fields{{u"version"_s, kVersion}, {u"device"_s, device}, {u"voice"_s, voice}, {u"busy"_s, busy}};
    if (!mode.isEmpty()) fields.insert(u"mode"_s, mode);
    if (!routes.isEmpty()) fields.insert(u"routes"_s, encodeRoutes(routes));
    if (!fingerprint.isEmpty()) fields.insert(u"fingerprint"_s, fingerprint);
    if (themeStyle && !themeStyle->isEmpty()) fields.insert(u"theme"_s, encodeTheme(*themeStyle));
    return message(u"welcome"_s, fields);
}

QByteArray theme(const ThemeStyle &style) {
    return message(u"theme"_s, {{u"theme"_s, encodeTheme(style)}});
}

QByteArray routes(const QList<RemoteRoute> &list) {
    return message(u"routes"_s, {{u"routes"_s, encodeRoutes(list)}});
}

QByteArray state(const QString &mode, const QStringList &nodes) {
    return message(u"state"_s, {{u"mode"_s, mode}, {u"nodes"_s, QJsonArray::fromStringList(nodes)}});
}

QByteArray accepted(const QString &text, const QString &source, const QString &attachments) {
    QJsonObject fields{{u"text"_s, text}, {u"source"_s, source}};
    if (!attachments.isEmpty()) fields.insert(u"attachments"_s, attachments);
    return message(u"accepted"_s, fields);
}

QByteArray delta(const QString &text) {
    return message(u"delta"_s, {{u"text"_s, text}});
}

QByteArray step(const QString &description, bool ok) {
    return message(u"step"_s, {{u"text"_s, description}, {u"ok"_s, ok}});
}

QByteArray finished(const QString &reason) {
    return message(u"finished"_s, {{u"reason"_s, reason}});
}

QByteArray failed(const QString &text) {
    return message(u"failed"_s, {{u"text"_s, text}});
}

QByteArray transcript(const QString &text) {
    return message(u"transcript"_s, {{u"text"_s, text}});
}

QByteArray speech(const QString &url) {
    return message(u"speech"_s, {{u"url"_s, url}});
}

QByteArray busy(bool value) {
    return message(u"busy"_s, {{u"busy"_s, value}});
}

QByteArray error(const QString &code, const QString &text) {
    return message(u"error"_s, {{u"code"_s, code}, {u"text"_s, text}});
}

QByteArray pong() {
    return message(u"pong"_s);
}

QByteArray lock(bool locked, const QString &text) {
    return message(u"lock"_s, {{u"locked"_s, locked}, {u"text"_s, text}});
}

QByteArray approval(quint64 id, const QString &agent, const QString &tool, const QString &question) {
    return message(u"approval"_s,
                   {{u"id"_s, qint64(id)}, {u"agent"_s, agent}, {u"tool"_s, tool}, {u"text"_s, question}});
}

QByteArray settled(quint64 id, bool allowed) {
    return message(u"settled"_s, {{u"id"_s, qint64(id)}, {u"allow"_s, allowed}});
}

QByteArray liveState(const LiveState &state) {
    return message(u"live_state"_s, encodeLiveState(state));
}

QByteArray liveFrame(quint64 seq, int width, int height, int realWidth, int realHeight) {
    return message(u"live_frame"_s, {{u"seq"_s, qint64(seq)},
                                     {u"w"_s, width},
                                     {u"h"_s, height},
                                     {u"realW"_s, realWidth},
                                     {u"realH"_s, realHeight}});
}

QByteArray liveOverlay(const QString &sceneJson) {
    return message(u"live_overlay"_s, {{u"scene"_s, sceneJson}});
}

QByteArray sessionsState(const SessionsSnapshot &snapshot) {
    return message(u"sessions_state"_s, encodeSessionsSnapshot(snapshot));
}

QByteArray missionState(const MissionSnapshot &snapshot) {
    return message(u"mission_state"_s, encodeMissionSnapshot(snapshot));
}

QByteArray proactiveState(const QList<RemoteProactiveItem> &items) {
    return message(u"proactive_state"_s, {{u"items"_s, encodeProactiveItems(items)}});
}

QByteArray proactiveAlert(const RemoteProactiveAlert &alert) {
    return message(u"proactive_alert"_s, encodeProactiveAlert(alert));
}

std::optional<ServerMessage> decodeServer(QByteArrayView frame) {
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(frame.toByteArray(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) return std::nullopt;
    const QJsonObject object = document.object();

    using Type = ServerMessage::Type;
    static const QHash<QString, Type> types{
        {u"welcome"_s, Type::Welcome},     {u"accepted"_s, Type::Accepted},   {u"delta"_s, Type::Delta},
        {u"step"_s, Type::Step},           {u"finished"_s, Type::Finished},   {u"failed"_s, Type::Failed},
        {u"transcript"_s, Type::Transcript}, {u"speech"_s, Type::Speech},     {u"busy"_s, Type::Busy},
        {u"error"_s, Type::Error},         {u"pong"_s, Type::Pong},           {u"state"_s, Type::State},
        {u"lock"_s, Type::Lock},           {u"approval"_s, Type::Approval},   {u"settled"_s, Type::Settled},
        {u"routes"_s, Type::Routes},       {u"theme"_s, Type::Theme},         {u"live_state"_s, Type::LiveState},
        {u"live_frame"_s, Type::LiveFrame}, {u"live_overlay"_s, Type::LiveOverlay},
        {u"sessions_state"_s, Type::SessionsState},
        {u"mission_state"_s, Type::MissionState},
        {u"proactive_state"_s, Type::ProactiveState},
        {u"proactive_alert"_s, Type::ProactiveAlert},
    };
    const auto type = types.constFind(object.value(u"t"_s).toString());
    if (type == types.cend()) return std::nullopt;

    ServerMessage parsed;
    parsed.type = *type;
    parsed.text = object.value(u"text"_s).toString();
    parsed.source = object.value(u"source"_s).toString();
    parsed.attachments = object.value(u"attachments"_s).toString();
    parsed.device = object.value(u"device"_s).toString();
    parsed.reason = object.value(u"reason"_s).toString();
    parsed.url = object.value(u"url"_s).toString();
    parsed.code = object.value(u"code"_s).toString();
    parsed.version = object.value(u"version"_s).toInt();
    parsed.ok = object.value(u"ok"_s).toBool(true);
    parsed.busy = object.value(u"busy"_s).toBool();
    parsed.voice = object.value(u"voice"_s).toBool();
    parsed.mode = object.value(u"mode"_s).toString();
    parsed.locked = object.value(u"locked"_s).toBool();
    parsed.id = quint64(std::max<qint64>(0, object.value(u"id"_s).toInteger()));
    parsed.agent = object.value(u"agent"_s).toString();
    parsed.tool = object.value(u"tool"_s).toString();
    parsed.allow = object.value(u"allow"_s).toBool();
    parsed.routes = decodeRoutes(object.value(u"routes"_s).toArray());
    parsed.fingerprint = object.value(u"fingerprint"_s).toString();
    parsed.theme = decodeTheme(object.value(u"theme"_s));
    if (parsed.type == Type::LiveState) {
        parsed.live = decodeLiveState(object);
    } else if (parsed.type == Type::LiveFrame) {
        parsed.seq = quint64(std::max<qint64>(0, object.value(u"seq"_s).toInteger()));
        parsed.width = object.value(u"w"_s).toInt();
        parsed.height = object.value(u"h"_s).toInt();
        parsed.realWidth = object.value(u"realW"_s).toInt();
        parsed.realHeight = object.value(u"realH"_s).toInt();
    } else if (parsed.type == Type::LiveOverlay) {
        parsed.overlayJson = object.value(u"scene"_s).toString();
    } else if (parsed.type == Type::SessionsState) {
        parsed.sessions = decodeSessionsSnapshot(object);
    } else if (parsed.type == Type::MissionState) {
        parsed.mission = decodeMissionSnapshot(object);
    } else if (parsed.type == Type::ProactiveState) {
        parsed.proactiveItems = decodeProactiveItems(object.value(u"items"_s).toArray());
    } else if (parsed.type == Type::ProactiveAlert) {
        parsed.proactiveAlert = decodeProactiveAlert(object);
    }
    for (const QJsonValue &node : object.value(u"nodes"_s).toArray()) {
        if (node.isString()) parsed.nodes.append(node.toString());
    }
    return parsed;
}

QByteArray hello(const QString &token) {
    return message(u"hello"_s, {{u"token"_s, token}});
}

QByteArray text(const QString &request) {
    return message(u"text"_s, {{u"text"_s, request}});
}

QByteArray cancel() {
    return message(u"cancel"_s);
}

QByteArray ping() {
    return message(u"ping"_s);
}

QByteArray unlock() {
    return message(u"unlock"_s);
}

QByteArray answer(quint64 id, bool allow) {
    return message(u"answer"_s, {{u"id"_s, qint64(id)}, {u"allow"_s, allow}});
}

QByteArray liveAction(const QString &action, const QString &arg, quint64 id, bool allow) {
    QJsonObject fields{{u"action"_s, action}};
    if (!arg.isEmpty()) fields.insert(u"arg"_s, arg);
    if (id > 0) fields.insert(u"id"_s, qint64(id));
    if (action == u"answer" || action == u"mic_mute") fields.insert(u"allow"_s, allow);
    return message(u"live_action"_s, fields);
}

QByteArray sessionAction(const QString &action, const QString &target, const QString &arg, bool allow) {
    QJsonObject fields{{u"action"_s, action}};
    if (!target.isEmpty()) fields.insert(u"target"_s, target);
    if (!arg.isEmpty()) fields.insert(u"arg"_s, arg);
    if (action == u"pin") fields.insert(u"allow"_s, allow);
    return message(u"session_action"_s, fields);
}

QByteArray missionAction(const QString &action, quint64 id, const QString &arg) {
    QJsonObject fields{{u"action"_s, action}};
    if (id > 0) fields.insert(u"id"_s, qint64(id));
    if (!arg.isEmpty()) fields.insert(u"arg"_s, arg);
    return message(u"mission_action"_s, fields);
}

QByteArray proactiveAction(const QString &action, const QString &target, const QString &arg, bool allow) {
    QJsonObject fields{{u"action"_s, action}};
    if (!target.isEmpty()) fields.insert(u"target"_s, target);
    if (!arg.isEmpty()) fields.insert(u"arg"_s, arg);
    if (action == u"toggle") fields.insert(u"allow"_s, allow);
    return message(u"proactive_action"_s, fields);
}

} // namespace nexa::remote
