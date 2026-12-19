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
        {u"ticker"_s, s.ticker},
        {u"paused"_s, s.paused},
        {u"pauseReason"_s, s.pauseReason},
        {u"guidedAvailable"_s, s.guidedAvailable},
        {u"guidedLabel"_s, s.guidedLabel},
        {u"geminiAvailable"_s, s.geminiAvailable},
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
    s.ticker = o.value(u"ticker"_s).toString();
    s.paused = o.value(u"paused"_s).toBool();
    s.pauseReason = o.value(u"pauseReason"_s).toString();
    s.guidedAvailable = o.value(u"guidedAvailable"_s).toBool();
    s.guidedLabel = o.value(u"guidedLabel"_s).toString();
    s.geminiAvailable = o.value(u"geminiAvailable"_s).toBool();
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

} // namespace nexa::remote
