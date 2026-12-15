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
    if (!s.avatarLook.isEmpty()) obj.insert(u"avatarLook"_s, s.avatarLook);
    if (!s.avatarShape.isEmpty()) obj.insert(u"avatarShape"_s, s.avatarShape);
    if (!s.avatarName.isEmpty()) obj.insert(u"avatarName"_s, s.avatarName);
    if (!s.avatarUrl.isEmpty()) obj.insert(u"avatarUrl"_s, s.avatarUrl);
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
    s.avatarLook = o.value(u"avatarLook"_s).toString();
    s.avatarShape = o.value(u"avatarShape"_s).toString();
    s.avatarName = o.value(u"avatarName"_s).toString();
    s.avatarUrl = o.value(u"avatarUrl"_s).toString();
    if (s.isEmpty()) return std::nullopt;
    return s;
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
    } else if (type == u"set_control") {
        const QString ctrl = object.value(u"control"_s).toString();
        const QJsonValue en = object.value(u"enabled"_s);
        if ((ctrl != u"screen" && ctrl != u"camera" && ctrl != u"hardcore") || !en.isBool()) return std::nullopt;
        parsed.type = ClientMessage::Type::SetControl;
        parsed.control = ctrl;
        parsed.enabled = en.toBool();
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
    } else if (type == u"call_start") {
        parsed.type = ClientMessage::Type::CallStart;
    } else if (type == u"call_accept") {
        parsed.type = ClientMessage::Type::CallAccept;
        parsed.callId = object.value(u"callId"_s).toString();
    } else if (type == u"call_decline") {
        parsed.type = ClientMessage::Type::CallDecline;
        parsed.callId = object.value(u"callId"_s).toString();
    } else if (type == u"call_end") {
        parsed.type = ClientMessage::Type::CallEnd;
        parsed.callId = object.value(u"callId"_s).toString();
    } else if (type == u"call_audio_done") {
        parsed.type = ClientMessage::Type::CallAudioDone;
        parsed.callId = object.value(u"callId"_s).toString();
    } else if (type == u"call_mute") {
        parsed.type = ClientMessage::Type::CallMute;
        parsed.callId = object.value(u"callId"_s).toString();
        parsed.muted = object.value(u"muted"_s).toBool();
    } else if (type == u"call_summary_request") {
        parsed.type = ClientMessage::Type::CallSummaryRequest;
        parsed.callId = object.value(u"callId"_s).toString();
    } else if (type == u"call_pstn") {
        parsed.type = ClientMessage::Type::CallPstn;
        parsed.text = object.value(u"reason"_s).toString().trimmed().left(240);
    } else if (type == u"call_mode") {
        parsed.type = ClientMessage::Type::CallMode;
        parsed.parallelWork = object.value(u"parallelWork"_s).toBool(true);
        parsed.autoSummary = object.value(u"autoSummary"_s).toBool(true);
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

QByteArray controls(const PcControls &c) {
    return message(u"controls"_s, {{u"screenShared"_s, c.screenShared},
                                   {u"cameraShared"_s, c.cameraShared},
                                   {u"hardcoreSwitch"_s, c.hardcoreSwitch},
                                   {u"hardcoreLocked"_s, c.hardcoreLocked},
                                   {u"hardcoreAvailable"_s, c.hardcoreAvailable}});
}

QByteArray accountSync(const AccountSync &a) {
    QJsonObject fields{{u"signedIn"_s, a.signedIn},
                       {u"proEntitled"_s, a.proEntitled},
                       {u"plan"_s, a.plan}};
    if (!a.email.isEmpty()) fields.insert(u"email"_s, a.email);
    if (a.proEntitled && !a.nexaAiToken.isEmpty()) {
        fields.insert(u"nexaAiBaseUrl"_s, a.nexaAiBaseUrl);
        fields.insert(u"nexaAiToken"_s, a.nexaAiToken);
        fields.insert(u"nexaAiModel"_s, a.nexaAiModel);
    }
    return message(u"account"_s, fields);
}

QByteArray approval(quint64 id, const QString &agent, const QString &tool, const QString &question) {
    return message(u"approval"_s,
                   {{u"id"_s, qint64(id)}, {u"agent"_s, agent}, {u"tool"_s, tool}, {u"text"_s, question}});
}

QByteArray settled(quint64 id, bool allowed) {
    return message(u"settled"_s, {{u"id"_s, qint64(id)}, {u"allow"_s, allowed}});
}

QByteArray callIncoming(const QString &callId, const QString &caller, const QString &reason) {
    QJsonObject fields{{u"callId"_s, callId}, {u"caller"_s, caller}};
    if (!reason.isEmpty()) fields.insert(u"reason"_s, reason);
    return message(u"call_incoming"_s, fields);
}

QByteArray callAccepted(const QString &callId) {
    return message(u"call_accepted"_s, {{u"callId"_s, callId}});
}

QByteArray callEnded(const QString &callId, const QString &reason) {
    QJsonObject fields{{u"callId"_s, callId}};
    if (!reason.isEmpty()) fields.insert(u"reason"_s, reason);
    return message(u"call_ended"_s, fields);
}

QByteArray callState(const QString &callId, const QString &state) {
    return message(u"call_state"_s, {{u"callId"_s, callId}, {u"state"_s, state}});
}

QByteArray callTranscript(const QString &callId, const QString &speaker, const QString &text) {
    return message(u"call_transcript"_s, {{u"callId"_s, callId}, {u"source"_s, speaker}, {u"text"_s, text}});
}

QByteArray callTask(const QString &callId, quint64 taskId, const QString &title, const QString &status,
                    const QString &detail) {
    QJsonObject fields{{u"callId"_s, callId},
                       {u"id"_s, qint64(taskId)},
                       {u"title"_s, title},
                       {u"status"_s, status}};
    if (!detail.isEmpty()) fields.insert(u"text"_s, detail);
    return message(u"call_task"_s, fields);
}

QByteArray callSummary(const QString &callId, int durationSec, const QString &summary, const QString &transcript) {
    QJsonObject fields{{u"callId"_s, callId}, {u"durationSec"_s, durationSec}, {u"summary"_s, summary}};
    if (!transcript.isEmpty()) fields.insert(u"transcript"_s, transcript);
    return message(u"call_summary"_s, fields);
}

std::optional<ServerMessage> decodeServer(QByteArrayView frame) {
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(frame.toByteArray(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) return std::nullopt;
    const QJsonObject object = document.object();

    using Type = ServerMessage::Type;
    static const QHash<QString, Type> types{
        {u"welcome"_s, Type::Welcome},   {u"accepted"_s, Type::Accepted}, {u"delta"_s, Type::Delta},
        {u"step"_s, Type::Step},         {u"finished"_s, Type::Finished}, {u"failed"_s, Type::Failed},
        {u"transcript"_s, Type::Transcript}, {u"speech"_s, Type::Speech}, {u"busy"_s, Type::Busy},
        {u"error"_s, Type::Error},       {u"pong"_s, Type::Pong},         {u"state"_s, Type::State},
        {u"lock"_s, Type::Lock},         {u"approval"_s, Type::Approval}, {u"settled"_s, Type::Settled},
        {u"routes"_s, Type::Routes},     {u"theme"_s, Type::Theme},
        {u"controls"_s, Type::Controls}, {u"account"_s, Type::Account},
        {u"call_incoming"_s, Type::CallIncoming}, {u"call_accepted"_s, Type::CallAccepted},
        {u"call_ended"_s, Type::CallEnded},       {u"call_state"_s, Type::CallState},
        {u"call_transcript"_s, Type::CallTranscript}, {u"call_task"_s, Type::CallTask},
        {u"call_summary"_s, Type::CallSummary},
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
    parsed.callId = object.value(u"callId"_s).toString();
    parsed.caller = object.value(u"caller"_s).toString();
    parsed.callState = object.value(u"state"_s).toString();
    parsed.title = object.value(u"title"_s).toString();
    parsed.status = object.value(u"status"_s).toString();
    parsed.summary = object.value(u"summary"_s).toString();
    parsed.transcript = object.value(u"transcript"_s).toString();
    parsed.durationSec = object.value(u"durationSec"_s).toInt();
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
    if (parsed.type == Type::Controls) {
        parsed.controls.screenShared = object.value(u"screenShared"_s).toBool();
        parsed.controls.cameraShared = object.value(u"cameraShared"_s).toBool();
        parsed.controls.hardcoreSwitch = object.value(u"hardcoreSwitch"_s).toBool();
        parsed.controls.hardcoreLocked = object.value(u"hardcoreLocked"_s).toBool();
        parsed.controls.hardcoreAvailable = object.value(u"hardcoreAvailable"_s).toBool();
    } else if (parsed.type == Type::Account) {
        parsed.account.signedIn = object.value(u"signedIn"_s).toBool();
        parsed.account.proEntitled = object.value(u"proEntitled"_s).toBool();
        parsed.account.plan = object.value(u"plan"_s).toString();
        parsed.account.email = object.value(u"email"_s).toString();
        parsed.account.nexaAiBaseUrl = object.value(u"nexaAiBaseUrl"_s).toString();
        parsed.account.nexaAiToken = object.value(u"nexaAiToken"_s).toString();
        parsed.account.nexaAiModel = object.value(u"nexaAiModel"_s).toString();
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

QByteArray setControl(const QString &control, bool enabled) {
    return message(u"set_control"_s, {{u"control"_s, control}, {u"enabled"_s, enabled}});
}

QByteArray answer(quint64 id, bool allow) {
    return message(u"answer"_s, {{u"id"_s, qint64(id)}, {u"allow"_s, allow}});
}

QByteArray callStart() {
    return message(u"call_start"_s);
}

QByteArray callAccept(const QString &callId) {
    return message(u"call_accept"_s, {{u"callId"_s, callId}});
}

QByteArray callDecline(const QString &callId) {
    return message(u"call_decline"_s, {{u"callId"_s, callId}});
}

QByteArray callEnd(const QString &callId) {
    return message(u"call_end"_s, {{u"callId"_s, callId}});
}

QByteArray callAudioDone(const QString &callId) {
    return message(u"call_audio_done"_s, {{u"callId"_s, callId}});
}

QByteArray callMute(const QString &callId, bool muted) {
    return message(u"call_mute"_s, {{u"callId"_s, callId}, {u"muted"_s, muted}});
}

QByteArray callSummaryRequest(const QString &callId) {
    QJsonObject fields;
    if (!callId.isEmpty()) fields.insert(u"callId"_s, callId);
    return message(u"call_summary_request"_s, fields);
}

QByteArray callPstn(const QString &reason) {
    QJsonObject fields;
    if (!reason.isEmpty()) fields.insert(u"reason"_s, reason);
    return message(u"call_pstn"_s, fields);
}

QByteArray callMode(bool parallelWork, bool autoSummary) {
    return message(u"call_mode"_s, {{u"parallelWork"_s, parallelWork}, {u"autoSummary"_s, autoSummary}});
}

} // namespace nexa::remote
