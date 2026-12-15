#include "PhoneAssistant.h"

#include "PhoneSettings.h"

#include <QJsonDocument>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr int kMaxAiRounds = 8;
constexpr int kMaxContinuations = 2;

QString stripPhoneQualifier(QString s) {
    static const QRegularExpression onPhone(
        u"\\s+(?:on|in|from|with|using)\\s+(?:my|this|the)\\s+(?:phone|mobile|android|device)\\b"_s,
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression leadingOnPhone(
        u"^(?:on|in)\\s+(?:my|this|the)\\s+(?:phone|mobile|android|device)\\s*,?\\s+"_s,
        QRegularExpression::CaseInsensitiveOption);
    s.remove(leadingOnPhone);
    s.remove(onPhone);
    return s.simplified();
}

bool explicitlyTargetsPhone(const QString &lower) {
    static const QRegularExpression phoneRef(
        u"\\b(?:on|in|from)\\s+(?:my|this|the)\\s+(?:phone|mobile|android|device)\\b|"
        "\\b(?:flashlight|torch|phone\\s+screen|screen\\s+control|accessibility\\s+settings|"
        "default\\s+assistant|phone\\s+battery|phone\\s+status|set\\s+(?:an?\\s+)?(?:alarm|timer))\\b"_s,
        QRegularExpression::CaseInsensitiveOption);
    return phoneRef.match(lower).hasMatch();
}

bool explicitlyTargetsPc(const QString &lower) {
    static const QRegularExpression pcRef(
        u"\\b(?:on|in|from)\\s+(?:my|the)\\s+(?:pc|computer|laptop|desktop)\\b|"
        "\\b(?:unlock|lock)\\s+(?:my\\s+|the\\s+)?pc\\b|"
        "\\b(?:pc|desktop|laptop)\\s+(?:screen|camera|hardcore)\\b|"
        "\\b(?:screen|camera)\\s+shar(?:e|ing)\\b|"
        "\\bhardcore\\s*(?:mode|lock)?\\b"_s,
        QRegularExpression::CaseInsensitiveOption);
    return pcRef.match(lower).hasMatch();
}

QSet<QString> knownPhoneTools() {
    static const QSet<QString> names{
        u"phone_open_app"_s, u"phone_list_apps"_s, u"phone_call"_s, u"phone_send_message"_s,
        u"phone_flashlight"_s, u"phone_volume"_s, u"phone_media"_s, u"phone_settings"_s,
        u"phone_open_url"_s, u"phone_alarm_timer"_s, u"phone_status"_s, u"phone_camera_snapshot"_s,
        u"phone_ui_snapshot"_s, u"phone_ui_tap"_s, u"phone_ui_type"_s,
        u"phone_ui_scroll"_s, u"phone_global_action"_s,
    };
    return names;
}

QJsonObject makeToolSchema(const QString &name, const QString &desc, const QJsonObject &props,
                           const QStringList &required = {}) {
    QJsonObject params{
        {u"type"_s, u"object"_s},
        {u"properties"_s, props},
    };
    if (!required.isEmpty()) params.insert(u"required"_s, QJsonArray::fromStringList(required));
    return QJsonObject{
        {u"type"_s, u"function"_s},
        {u"function"_s, QJsonObject{{u"name"_s, name}, {u"description"_s, desc}, {u"parameters"_s, params}}},
    };
}

QJsonObject prop(const QString &type, const QString &desc) {
    return QJsonObject{{u"type"_s, type}, {u"description"_s, desc}};
}

} // namespace

PhoneAssistant::PhoneAssistant(PhoneSettings *settings, IPhoneDeviceBridge *bridge, QObject *parent)
    : QObject(parent), settings_(settings), bridge_(bridge) {}

PhoneAssistant::~PhoneAssistant() {
    cancel();
}

void PhoneAssistant::setBusy(bool busy) {
    if (busy_ == busy) return;
    busy_ = busy;
    emit busyChanged(busy);
}

void PhoneAssistant::clearHistory() {
    history_ = QJsonArray{};
}

void PhoneAssistant::cancel() {
    ++generation_;
    if (inFlight_) {
        inFlight_->disconnect(this);
        inFlight_->abort();
        inFlight_->deleteLater();
        inFlight_ = nullptr;
    }
    setBusy(false);
}

bool PhoneAssistant::hasAiConfigured() const {
    return settings_ && !settings_->aiBaseUrl().trimmed().isEmpty() && !settings_->aiApiKey().trimmed().isEmpty()
           && !settings_->aiModel().trimmed().isEmpty();
}

PhoneAssistant::LocalCommandOutcome PhoneAssistant::tryLocalCommand(const QString &text, bool pcOnline) {
    if (!bridge_ || !bridge_->isAvailable()) return {};
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) return {};
    const QString lower = trimmed.toLower();
    if (explicitlyTargetsPc(lower)) return {};

    // Strip wake/filler words ("hey nexa, please ...") for local command parsing.
    static const QRegularExpression filler(
        u"^(?:(?:hey|ok|okay|hi)\\s+)?(?:nexa\\s*,?\\s+)?(?:please\\s+|can\\s+you\\s+|could\\s+you\\s+)?"_s,
        QRegularExpression::CaseInsensitiveOption);
    QString rawCmd = trimmed;
    rawCmd.remove(filler);
    rawCmd = stripPhoneQualifier(rawCmd);
    QString norm = rawCmd.toLower();
    while (!norm.isEmpty() && QStringLiteral(".!?,").contains(norm.back())) norm.chop(1);
    norm = norm.simplified();
    if (norm.isEmpty()) return {};

    const auto finish = [](const QString &toolName, const PhoneActionResult &res) -> LocalCommandOutcome {
        return {true, res.ok, u"%1 — %2"_s.arg(toolName, res.message), res.message};
    };

    // 1. Flashlight / Torch (English + Roman Urdu)
    static const QRegularExpression torchOn(
        u"^(?:(?:turn|switch)\\s+(?:on\\s+(?:the\\s+)?(?:flashlight|torch)|(?:the\\s+)?(?:flashlight|torch)\\s+on)|"
        "(?:flashlight|torch)\\s+(?:on|on\\s+karo|jalao|jalo|chala\\s+do|start\\s+karo))$ "_s.trimmed());
    static const QRegularExpression torchOff(
        u"^(?:(?:turn|switch)\\s+(?:off\\s+(?:the\\s+)?(?:flashlight|torch)|(?:the\\s+)?(?:flashlight|torch)\\s+off)|"
        "(?:flashlight|torch)\\s+(?:off|off\\s+karo|band\\s+karo|bujhao))$ "_s.trimmed());
    if (torchOn.match(norm).hasMatch()) return finish(u"phone_flashlight"_s, bridge_->setFlashlight(true));
    if (torchOff.match(norm).hasMatch()) return finish(u"phone_flashlight"_s, bridge_->setFlashlight(false));

    // 2. Accessibility & Default Assistant Settings shortcuts
    static const QRegularExpression a11ySettings(
        u"^(?:enable|open|turn\\s+on)\\s+(?:phone\\s+)?(?:screen\\s+control|accessibility(?:\\s+settings)?)$"_s);
    if (a11ySettings.match(norm).hasMatch()) return finish(u"phone_settings"_s, bridge_->openSettings(u"accessibility"_s));

    static const QRegularExpression defAssist(
        u"^(?:set|make|open)\\s+(?:nexa\\s+as\\s+)?default\\s+(?:digital\\s+|voice\\s+)?assistant(?:\\s+settings)?$"_s);
    if (defAssist.match(norm).hasMatch()) return finish(u"phone_settings"_s, bridge_->openSettings(u"assistant"_s));

    // 3. Specific Android Settings panels
    static const QRegularExpression openSett(
        u"^(?:open|show)\\s+(wi-?fi|bluetooth|sound|volume|display|brightness|location|gps|battery|accessibility|assistant)\\s*(?:settings|panel)?$"_s);
    if (const QRegularExpressionMatch m = openSett.match(norm); m.hasMatch()) {
        return finish(u"phone_settings"_s, bridge_->openSettings(m.captured(1)));
    }

    // 4. Alarms & Timers
    static const QRegularExpression alarmRx(
        u"^(?:set|create)\\s+(?:an?\\s+)?alarm\\s+(?:for\\s+|at\\s+)?(\\d{1,2})(?::(\\d{2}))?\\s*(am|pm)?(?:\\s+(?:for|named|labelled|called)\\s+(.+))?$"_s);
    if (const QRegularExpressionMatch m = alarmRx.match(norm); m.hasMatch()) {
        int h = m.captured(1).toInt();
        const int min = m.captured(2).isEmpty() ? 0 : m.captured(2).toInt();
        const QString ampm = m.captured(3);
        if (ampm == u"pm"_s && h < 12) h += 12;
        if (ampm == u"am"_s && h == 12) h = 0;
        return finish(u"phone_alarm_timer"_s, bridge_->setAlarmOrTimer(u"alarm"_s, h, min, 0, m.captured(4)));
    }
    static const QRegularExpression timerRx(
        u"^(?:set|start)\\s+(?:a\\s+)?timer\\s+(?:for\\s+)?(\\d+)\\s*(seconds?|secs?|minutes?|mins?|hours?|hrs?)(?:\\s+(?:for|named)\\s+(.+))?$"_s);
    if (const QRegularExpressionMatch m = timerRx.match(norm); m.hasMatch()) {
        int secs = m.captured(1).toInt();
        const QString unit = m.captured(2);
        if (unit.startsWith(u"min"_s)) secs *= 60;
        else if (unit.startsWith(u"h"_s)) secs *= 3600;
        return finish(u"phone_alarm_timer"_s, bridge_->setAlarmOrTimer(u"timer"_s, 0, 0, secs, m.captured(3)));
    }

    // 5. Volume & Mute
    static const QRegularExpression volSet(
        u"^(?:set\\s+)?(?:the\\s+)?(?:(music|media|ring|ringer|alarm|notification)\\s+)?volume\\s+(?:to\\s+|at\\s+)?(\\d{1,3})\\s*%?$"_s);
    if (const QRegularExpressionMatch m = volSet.match(norm); m.hasMatch()) {
        const QString stream = m.captured(1).isEmpty() || m.captured(1) == u"media"_s ? u"music"_s : m.captured(1);
        return finish(u"phone_volume"_s, bridge_->setVolume(stream, qBound(0, m.captured(2).toInt(), 100), 0, 0));
    }
    static const QRegularExpression volStep(
        u"^(?:turn\\s+)?(?:the\\s+)?(?:volume\\s+(up|down|barhao|zyada\\s+karo|kam\\s+karo)|(up|down)\\s+(?:the\\s+)?volume|awaz\\s+(barhao|kam\\s+karo)|louder|quieter)$"_s);
    if (const QRegularExpressionMatch m = volStep.match(norm); m.hasMatch()) {
        const QString g1 = m.captured(1), g2 = m.captured(2), g3 = m.captured(3);
        const bool up = g1 == u"up"_s || g1 == u"barhao"_s || g1.startsWith(u"zyada"_s)
                        || g2 == u"up"_s || g3 == u"barhao"_s || norm == u"louder"_s;
        return finish(u"phone_volume"_s, bridge_->setVolume(u"music"_s, -1, up ? 1 : -1, 0));
    }
    static const QRegularExpression muteRx(u"^(mute|unmute)(?:\\s+(?:the\\s+)?(?:phone|volume|audio|sound))?$"_s);
    if (const QRegularExpressionMatch m = muteRx.match(norm); m.hasMatch()) {
        return finish(u"phone_volume"_s, bridge_->setVolume(u"music"_s, -1, 0, m.captured(1) == u"mute"_s ? 1 : 2));
    }

    // 6. Media playback
    static const QRegularExpression mediaRx(
        u"^(play|pause|resume|stop|next|skip|previous|prev)(?:\\s+(?:the\\s+)?(?:music|song|track|media|video|playback))?$"_s);
    if (const QRegularExpressionMatch m = mediaRx.match(norm); m.hasMatch()) {
        QString act = m.captured(1);
        if (act == u"resume"_s) act = u"play"_s;
        else if (act == u"skip"_s) act = u"next"_s;
        else if (act == u"prev"_s) act = u"previous"_s;
        return finish(u"phone_media"_s, bridge_->mediaControl(act));
    }

    // 7. Phone calls (phone number or contact name, English + Roman Urdu)
    static const QRegularExpression callRx(u"^(?:call|dial|ring)\\s+(.+)$"_s, QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch m = callRx.match(rawCmd); m.hasMatch()) {
        const QString who = m.captured(1).trimmed();
        if (!who.isEmpty() && !who.contains(u" my phone"_s, Qt::CaseInsensitive)) {
            return finish(u"phone_call"_s, bridge_->placeCall(who, true));
        }
    }
    static const QRegularExpression callUrduRx(u"^(.+?)\\s+ko\\s+call\\s+(?:karo|lagao)$"_s,
                                               QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch m = callUrduRx.match(rawCmd); m.hasMatch()) {
        const QString who = m.captured(1).trimmed();
        if (!who.isEmpty()) return finish(u"phone_call"_s, bridge_->placeCall(who, true));
    }

    // 8. WhatsApp / SMS messaging
    static const QRegularExpression waRx(
        u"^(?:send\\s+)?whatsapp\\s+(?:message\\s+)?(?:to\\s+)?(\\+?\\d[\\d\\s\\-]{4,20}\\d)\\s+(?:saying\\s+)?(.+)$"_s,
        QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch m = waRx.match(rawCmd); m.hasMatch()) {
        return finish(u"phone_send_message"_s, bridge_->sendMessage(u"whatsapp"_s, m.captured(1).trimmed(), m.captured(2).trimmed()));
    }
    static const QRegularExpression smsRx(
        u"^(?:send\\s+)?(?:sms|text|message)\\s+(?:to\\s+)?(\\+?\\d[\\d\\s\\-]{4,20}\\d)\\s+(?:saying\\s+)?(.+)$"_s,
        QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch m = smsRx.match(rawCmd); m.hasMatch()) {
        return finish(u"phone_send_message"_s, bridge_->sendMessage(u"sms"_s, m.captured(1).trimmed(), m.captured(2).trimmed()));
    }

    // 9. Global navigation & Accessibility screen control (English + Roman Urdu)
    static const QRegularExpression globalRx(
        u"^(?:(?:go|press)\\s+)?(home|back|recents|recent\\s+apps|notifications|quick\\s+settings|lock\\s+(?:phone|screen)|take\\s+(?:a\\s+)?screenshot|home\\s+jao|back\\s+jao|peeche\\s+jao)$"_s);
    if (const QRegularExpressionMatch m = globalRx.match(norm); m.hasMatch()) {
        QString act = m.captured(1);
        if (act.startsWith(u"recent"_s)) act = u"recents"_s;
        else if (act.startsWith(u"quick"_s)) act = u"quick_settings"_s;
        else if (act.startsWith(u"lock"_s)) act = u"lock_screen"_s;
        else if (act.contains(u"screenshot"_s)) act = u"screenshot"_s;
        else if (act.startsWith(u"home"_s)) act = u"home"_s;
        else if (act.startsWith(u"back"_s) || act.startsWith(u"peeche"_s)) act = u"back"_s;
        return finish(u"phone_global_action"_s, bridge_->globalAction(act));
    }
    static const QRegularExpression readScreenRx(
        u"^(?:read|inspect|snapshot|what(?:'s| is)\\s+on)\\s+(?:the\\s+|my\\s+)?(?:phone\\s+)?screen$"_s);
    if (readScreenRx.match(norm).hasMatch()) return finish(u"phone_ui_snapshot"_s, bridge_->uiSnapshot());

    static const QRegularExpression scrollRx(
        u"^(?:(?:scroll|swipe)\\s+(up|down|left|right)|(neeche|niche|upar)\\s+(?:scroll\\s+)?karo)$"_s);
    if (const QRegularExpressionMatch m = scrollRx.match(norm); m.hasMatch()) {
        const QString dir = !m.captured(1).isEmpty() ? m.captured(1)
                            : (m.captured(2) == u"upar"_s ? u"up"_s : u"down"_s);
        return finish(u"phone_ui_scroll"_s, bridge_->uiScroll(dir));
    }
    static const QRegularExpression tapRx(
        u"^(?:tap|click|press)\\s+(?:on\\s+)?(?:the\\s+)?[\"']?(.+?)[\"']?(?:\\s+button)?$"_s,
        QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch m = tapRx.match(rawCmd); m.hasMatch()) {
        const QString lbl = m.captured(1).trimmed();
        if (!lbl.isEmpty()) return finish(u"phone_ui_tap"_s, bridge_->uiTap(lbl, -1, -1));
    }
    static const QRegularExpression typeInRx(
        u"^type\\s+[\"']?(.+?)[\"']?(?:\\s+(?:in|into)\\s+(?:the\\s+)?[\"']?(.+?)[\"']?)?$"_s,
        QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch m = typeInRx.match(rawCmd); m.hasMatch()) {
        return finish(u"phone_ui_type"_s, bridge_->uiType(m.captured(2).trimmed(), m.captured(1).trimmed(), false));
    }

    // 10. Device status / battery
    static const QRegularExpression statusRx(
        u"^(?:check\\s+)?(?:my\\s+|the\\s+)?(?:phone\\s+)?(?:battery(?:\\s+level)?|device\\s+status|phone\\s+status)$"_s);
    if (statusRx.match(norm).hasMatch()) return finish(u"phone_status"_s, bridge_->deviceStatus());

    // 11. Web search / open URL
    static const QRegularExpression searchRx(
        u"^(?:search\\s+(?:google\\s+|the\\s+web\\s+)?(?:for\\s+)?|google\\s+)(.+)$"_s,
        QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch m = searchRx.match(rawCmd); m.hasMatch()) {
        return finish(u"phone_open_url"_s, bridge_->openUrl(m.captured(1).trimmed()));
    }
    static const QRegularExpression openUrlRx(u"^open\\s+(https?://\\S+|www\\.\\S+|\\S+\\.(?:com|org|net|io|ai|dev|pk|co))$ "_s.trimmed());
    if (const QRegularExpressionMatch m = openUrlRx.match(norm); m.hasMatch()) {
        return finish(u"phone_open_url"_s, bridge_->openUrl(m.captured(1).trimmed()));
    }

    // 12. Open installed Android app (English + natural Roman Urdu/Hinglish "<app> kholo").
    // When connected to a PC, desktop-only apps not installed on the phone fall through to the PC.
    static const QRegularExpression openAppRx(
        u"^(?:open|launch|start)\\s+(?:the\\s+|my\\s+)?(.+?)(?:\\s+app)?$"_s);
    if (const QRegularExpressionMatch m = openAppRx.match(norm); m.hasMatch()) {
        const QString app = m.captured(1).trimmed();
        if (!app.isEmpty() && !app.contains(u" and "_s)) {
            if (!pcOnline || explicitlyTargetsPhone(lower) || bridge_->hasApp(app)) {
                return finish(u"phone_open_app"_s, bridge_->openApp(app));
            }
            return {};
        }
    }
    static const QRegularExpression urduOpenRx(u"^(.+?)\\s+(?:kholo|khol\\s+do|open\\s+karo|chala\\s+do|chalao|start\\s+karo)$"_s);
    if (const QRegularExpressionMatch m = urduOpenRx.match(norm); m.hasMatch()) {
        const QString app = m.captured(1).trimmed();
        if (!app.isEmpty()) {
            if (!pcOnline || explicitlyTargetsPhone(lower) || bridge_->hasApp(app)) {
                return finish(u"phone_open_app"_s, bridge_->openApp(app));
            }
            return {};
        }
    }

    return {};
}

PhoneActionResult PhoneAssistant::executeTool(const QString &name, const QJsonObject &args) {
    if (!bridge_) return {false, u"Android device bridge is unavailable."_s};
    if (name == u"phone_open_app"_s) return bridge_->openApp(args.value(u"name"_s).toString());
    if (name == u"phone_list_apps"_s) return bridge_->listApps(args.value(u"filter"_s).toString());
    if (name == u"phone_call"_s) {
        return bridge_->placeCall(args.value(u"number"_s).toString(), args.value(u"direct"_s).toBool(true));
    }
    if (name == u"phone_send_message"_s) {
        return bridge_->sendMessage(args.value(u"app"_s).toString(u"sms"_s),
                                    args.value(u"to"_s).toString(),
                                    args.value(u"message"_s).toString());
    }
    if (name == u"phone_flashlight"_s) return bridge_->setFlashlight(args.value(u"on"_s).toBool(true));
    if (name == u"phone_volume"_s) {
        const QString stream = args.value(u"stream"_s).toString(u"music"_s);
        const int percent = args.contains(u"percent"_s) ? args.value(u"percent"_s).toInt(-1) : -1;
        const int delta = args.value(u"delta"_s).toInt(0);
        const int mute = args.value(u"mute"_s).toInt(0);
        return bridge_->setVolume(stream, percent, delta, mute);
    }
    if (name == u"phone_media"_s) return bridge_->mediaControl(args.value(u"action"_s).toString(u"toggle"_s));
    if (name == u"phone_settings"_s) return bridge_->openSettings(args.value(u"section"_s).toString(u"main"_s));
    if (name == u"phone_open_url"_s) return bridge_->openUrl(args.value(u"url_or_query"_s).toString());
    if (name == u"phone_alarm_timer"_s) {
        return bridge_->setAlarmOrTimer(args.value(u"kind"_s).toString(u"alarm"_s),
                                        args.value(u"hour"_s).toInt(0),
                                        args.value(u"minute"_s).toInt(0),
                                        args.value(u"seconds"_s).toInt(60),
                                        args.value(u"message"_s).toString());
    }
    if (name == u"phone_status"_s) return bridge_->deviceStatus();
    if (name == u"phone_camera_snapshot"_s) {
        return bridge_->captureCameraPhoto(args.value(u"facing"_s).toString(u"back"_s));
    }
    if (name == u"phone_ui_snapshot"_s) return bridge_->uiSnapshot();
    if (name == u"phone_ui_tap"_s) {
        return bridge_->uiTap(args.value(u"target"_s).toString(),
                              args.value(u"x"_s).toInt(-1),
                              args.value(u"y"_s).toInt(-1));
    }
    if (name == u"phone_ui_type"_s) {
        return bridge_->uiType(args.value(u"target"_s).toString(),
                               args.value(u"text"_s).toString(),
                               args.value(u"submit"_s).toBool(false));
    }
    if (name == u"phone_ui_scroll"_s) return bridge_->uiScroll(args.value(u"direction"_s).toString(u"down"_s));
    if (name == u"phone_global_action"_s) return bridge_->globalAction(args.value(u"action"_s).toString(u"home"_s));
    return {false, u"Unknown on-device tool: %1"_s.arg(name)};
}

QJsonArray PhoneAssistant::toolSchemas() {
    QJsonArray arr;
    arr.append(makeToolSchema(u"phone_open_app"_s, u"Launch an installed Android app by name or package."_s,
                              {{u"name"_s, prop(u"string"_s, u"App name like WhatsApp, YouTube, Chrome, Settings"_s)}},
                              {u"name"_s}));
    arr.append(makeToolSchema(u"phone_list_apps"_s, u"List installed launchable Android apps."_s,
                              {{u"filter"_s, prop(u"string"_s, u"Optional search filter"_s)}}));
    arr.append(makeToolSchema(u"phone_call"_s, u"Place a phone call or open the dialer for a phone number."_s,
                              {{u"number"_s, prop(u"string"_s, u"Phone number to call"_s)},
                               {u"direct"_s, prop(u"boolean"_s, u"True to call directly when permitted"_s)}},
                              {u"number"_s}));
    arr.append(makeToolSchema(u"phone_send_message"_s, u"Open SMS or WhatsApp composer with recipient and message."_s,
                              {{u"app"_s, prop(u"string"_s, u"sms or whatsapp"_s)},
                               {u"to"_s, prop(u"string"_s, u"Recipient phone number"_s)},
                               {u"message"_s, prop(u"string"_s, u"Message text"_s)}},
                              {u"message"_s}));
    arr.append(makeToolSchema(u"phone_flashlight"_s, u"Turn the phone camera flashlight on or off."_s,
                              {{u"on"_s, prop(u"boolean"_s, u"true for ON, false for OFF"_s)}},
                              {u"on"_s}));
    arr.append(makeToolSchema(u"phone_volume"_s, u"Control phone volume or mute state."_s,
                              {{u"stream"_s, prop(u"string"_s, u"music, ring, alarm, or notification"_s)},
                               {u"percent"_s, prop(u"integer"_s, u"0..100 absolute volume (-1 to leave unchanged)"_s)},
                               {u"delta"_s, prop(u"integer"_s, u"+1 to raise, -1 to lower, 0 unchanged"_s)},
                               {u"mute"_s, prop(u"integer"_s, u"1 to mute, 2 to unmute, 0 unchanged"_s)}}));
    arr.append(makeToolSchema(u"phone_media"_s, u"Control phone media playback."_s,
                              {{u"action"_s, prop(u"string"_s, u"play, pause, toggle, next, previous, or stop"_s)}},
                              {u"action"_s}));
    arr.append(makeToolSchema(u"phone_settings"_s, u"Open an Android Settings screen."_s,
                              {{u"section"_s, prop(u"string"_s, u"wifi, bluetooth, sound, display, location, battery, accessibility, assistant, or main"_s)}},
                              {u"section"_s}));
    arr.append(makeToolSchema(u"phone_open_url"_s, u"Open a URL or Google web search on the phone browser."_s,
                              {{u"url_or_query"_s, prop(u"string"_s, u"URL or search query"_s)}},
                              {u"url_or_query"_s}));
    arr.append(makeToolSchema(u"phone_alarm_timer"_s, u"Set an alarm or countdown timer on the phone."_s,
                              {{u"kind"_s, prop(u"string"_s, u"alarm or timer"_s)},
                               {u"hour"_s, prop(u"integer"_s, u"Alarm hour (0..23)"_s)},
                               {u"minute"_s, prop(u"integer"_s, u"Alarm minute (0..59)"_s)},
                               {u"seconds"_s, prop(u"integer"_s, u"Timer duration in seconds"_s)},
                               {u"message"_s, prop(u"string"_s, u"Optional label"_s)}},
                              {u"kind"_s}));
    arr.append(makeToolSchema(u"phone_status"_s, u"Read battery, volume, network, flashlight, and screen control status."_s, {}));
    arr.append(makeToolSchema(u"phone_camera_snapshot"_s,
                              u"Capture a single JPEG photo from the phone's rear or front camera to visually inspect what is in front of the user."_s,
                              {{u"facing"_s, prop(u"string"_s, u"back (default) or front"_s)}}));
    arr.append(makeToolSchema(u"phone_ui_snapshot"_s, u"Read active Android screen elements with refs [p1], [p2] via Accessibility."_s, {}));
    arr.append(makeToolSchema(u"phone_ui_tap"_s, u"Tap a screen element by ref (p1), visible label, or (x,y) coordinates."_s,
                              {{u"target"_s, prop(u"string"_s, u"Element ref or visible label"_s)},
                               {u"x"_s, prop(u"integer"_s, u"Optional X coordinate"_s)},
                               {u"y"_s, prop(u"integer"_s, u"Optional Y coordinate"_s)}}));
    arr.append(makeToolSchema(u"phone_ui_type"_s, u"Type text into a screen text field (and optionally submit)."_s,
                              {{u"target"_s, prop(u"string"_s, u"Optional ref or field label"_s)},
                               {u"text"_s, prop(u"string"_s, u"Text to enter"_s)},
                               {u"submit"_s, prop(u"boolean"_s, u"True to press Enter/Send after typing"_s)}},
                              {u"text"_s}));
    arr.append(makeToolSchema(u"phone_ui_scroll"_s, u"Scroll the active Android screen up, down, left, or right."_s,
                              {{u"direction"_s, prop(u"string"_s, u"up, down, left, or right"_s)}},
                              {u"direction"_s}));
    arr.append(makeToolSchema(u"phone_global_action"_s, u"Trigger Android global action (back, home, recents, notifications, quick_settings, lock_screen, screenshot)."_s,
                              {{u"action"_s, prop(u"string"_s, u"Global action name"_s)}},
                              {u"action"_s}));
    return arr;
}

QList<PhoneAssistant::ParsedCall> PhoneAssistant::parseTextToolCalls(const QString &text, const QSet<QString> &known) {
    QList<ParsedCall> out;
    const auto tryJson = [&](const QString &raw) {
        QString cleaned = raw.trimmed();
        static const QRegularExpression trailingComma(u",\\s*([}\\]])"_s);
        cleaned.replace(trailingComma, u"\\1"_s);
        const QJsonDocument doc = QJsonDocument::fromJson(cleaned.toUtf8());
        if (!doc.isObject()) return;
        const QJsonObject o = doc.object();
        const QString name = o.value(u"name"_s).toString().trimmed();
        if (!known.contains(name)) return;
        QJsonObject args;
        if (o.value(u"arguments"_s).isObject()) args = o.value(u"arguments"_s).toObject();
        else if (o.value(u"arguments"_s).isString()) {
            args = QJsonDocument::fromJson(o.value(u"arguments"_s).toString().toUtf8()).object();
        }
        out.append(ParsedCall{u"txt_%1"_s.arg(out.size() + 1), name, args});
    };

    static const QRegularExpression tagRx(
        u"<(?:tool_call|tool_use|\\|tool_call\\|)>(.*?)</(?:tool_call|tool_use|\\|tool_call\\|)>"_s,
        QRegularExpression::DotMatchesEverythingOption);
    auto it = tagRx.globalMatch(text);
    while (it.hasNext()) tryJson(it.next().captured(1));
    if (!out.isEmpty()) return out;

    static const QRegularExpression fenceRx(u"```(?:json|tool_call)?\\s*(\\{.*?\\})\\s*```"_s,
                                            QRegularExpression::DotMatchesEverythingOption);
    auto fit = fenceRx.globalMatch(text);
    while (fit.hasNext()) tryJson(fit.next().captured(1));
    if (!out.isEmpty()) return out;

    if (text.trimmed().startsWith(u'{') && text.trimmed().endsWith(u'}')) tryJson(text);
    return out;
}

bool PhoneAssistant::needsAutoContinuation(const QString &finishReason, const QString &text) {
    const QString trimmed = text.trimmed();
    if (finishReason == u"length"_s) return true;
    if (trimmed.contains(u"<tool_call"_s) || trimmed.contains(u"<tool_use"_s) || trimmed.contains(u"[TOOL_CALLS]"_s)) {
        return true;
    }
    if (trimmed.endsWith(u'?')) return false;
    static const QRegularExpression promiseRx(
        u"(?:^|\\n)(?:(?:let me|i(?:'ll| will| am going to)|now i(?:'ll| will)|next,? i(?:'ll| will))\\s+"
        "(?:open|check|tap|click|type|scroll|inspect|call|send|turn|set|search)\\b.*)$"_s,
        QRegularExpression::CaseInsensitiveOption);
    return trimmed.size() < 260 && promiseRx.match(trimmed).hasMatch();
}

QString PhoneAssistant::cleanBrokenToolMarkup(const QString &text) {
    qsizetype cut = text.indexOf(u"<tool_call"_s);
    const qsizetype u = text.indexOf(u"<tool_use"_s);
    const qsizetype b = text.indexOf(u"[TOOL_CALLS]"_s);
    if (u >= 0 && (cut < 0 || u < cut)) cut = u;
    if (b >= 0 && (cut < 0 || b < cut)) cut = b;
    return cut >= 0 ? text.left(cut).trimmed() : text.trimmed();
}

void PhoneAssistant::askAi(const QString &text, bool speakReply) {
    askAiWithImage(text, {}, speakReply);
}

void PhoneAssistant::askAiWithImage(const QString &text, const QString &jpegBase64, bool speakReply) {
    cancel();
    if (!hasAiConfigured()) {
        emit replyFinished(
            tr("On-device direct voice commands (open apps, calls, WhatsApp/SMS, flashlight, volume, alarms, settings, "
               "and screen control) work right now. For full conversational & vision AI without your PC, connect to your "
               "Nexa Pro laptop (syncs Nexa AI automatically) or enter a Gemini, OpenRouter, Groq, or OpenAI API key in "
               "Connect & Assistant."),
            speakReply);
        return;
    }

    if (history_.isEmpty()) {
        history_.append(QJsonObject{
            {u"role"_s, u"system"_s},
            {u"content"_s,
             u"You are Nexa Assistant running directly on the user's Android phone. Use your phone_* tools to carry "
             "out requests immediately instead of explaining manual steps. Work in an Observe -> Act -> Verify loop "
             "and do not stop mid-task: if you need to interact with an app's UI, call phone_ui_snapshot first and "
             "then phone_ui_tap / phone_ui_type / phone_ui_scroll. When the user asks you to look at something around "
             "them, call phone_camera_snapshot and describe only objective visible details. Keep replies concise and "
             "voice-friendly."_s},
        });
    }
    const QString b64 = jpegBase64.trimmed();
    if (b64.isEmpty()) {
        history_.append(QJsonObject{{u"role"_s, u"user"_s}, {u"content"_s, text}});
    } else {
        const QString prompt = text.trimmed().isEmpty() ? u"Describe what you see in this camera photo."_s : text.trimmed();
        QJsonArray parts;
        parts.append(QJsonObject{{u"type"_s, u"text"_s}, {u"text"_s, prompt}});
        parts.append(QJsonObject{
            {u"type"_s, u"image_url"_s},
            {u"image_url"_s, QJsonObject{{u"url"_s, u"data:image/jpeg;base64,"_s + b64}}},
        });
        history_.append(QJsonObject{{u"role"_s, u"user"_s}, {u"content"_s, parts}});
    }
    while (history_.size() > 25) history_.removeAt(1);

    speakCurrentReply_ = speakReply;
    round_ = 0;
    continuations_ = 0;
    setBusy(true);
    requestNextRound();
}

void PhoneAssistant::requestNextRound() {
    if (round_ >= kMaxAiRounds) {
        setBusy(false);
        emit replyFailed(tr("Stopped after %1 on-device tool rounds without a final answer.").arg(kMaxAiRounds));
        return;
    }
    ++round_;

    QString urlStr = settings_->aiBaseUrl().trimmed();
    while (urlStr.endsWith(u'/')) urlStr.chop(1);
    if (!urlStr.endsWith(u"/chat/completions"_s)) urlStr += u"/chat/completions"_s;

    QJsonObject body{
        {u"model"_s, settings_->aiModel().trimmed()},
        {u"messages"_s, history_},
        {u"stream"_s, false},
    };
    if (bridge_ && bridge_->isAvailable()) {
        body.insert(u"tools"_s, toolSchemas());
        body.insert(u"tool_choice"_s, u"auto"_s);
    }

    QNetworkRequest req{QUrl(urlStr)};
    req.setHeader(QNetworkRequest::ContentTypeHeader, u"application/json"_s);
    req.setRawHeader("Authorization", ("Bearer " + settings_->aiApiKey().trimmed()).toUtf8());
    req.setTransferTimeout(45'000);

    const quint64 gen = generation_;
    QNetworkReply *reply = nam_.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    inFlight_ = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply, gen] { handleHttpReply(reply, gen); });
}

void PhoneAssistant::handleHttpReply(QNetworkReply *reply, quint64 gen) {
    reply->deleteLater();
    if (inFlight_ == reply) inFlight_ = nullptr;
    if (gen != generation_) return;

    const QByteArray payload = reply->readAll();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (reply->error() != QNetworkReply::NoError || status >= 400) {
        setBusy(false);
        const QString bodySnippet = QString::fromUtf8(payload.left(240)).simplified();
        emit replyFailed(tr("On-device AI error (HTTP %1): %2")
                             .arg(status)
                             .arg(bodySnippet.isEmpty() ? reply->errorString() : bodySnippet));
        return;
    }

    const QJsonObject root = QJsonDocument::fromJson(payload).object();
    const QJsonArray choices = root.value(u"choices"_s).toArray();
    if (choices.isEmpty()) {
        setBusy(false);
        emit replyFailed(tr("On-device AI returned an empty response."));
        return;
    }

    const QJsonObject choice = choices.first().toObject();
    const QString finishReason = choice.value(u"finish_reason"_s).toString();
    const QJsonObject msg = choice.value(u"message"_s).toObject();
    QString content = msg.value(u"content"_s).toString();

    QList<ParsedCall> calls;
    const QJsonArray nativeCalls = msg.value(u"tool_calls"_s).toArray();
    for (const QJsonValue &v : nativeCalls) {
        const QJsonObject tc = v.toObject();
        const QJsonObject fn = tc.value(u"function"_s).toObject();
        const QString name = fn.value(u"name"_s).toString().trimmed();
        if (name.isEmpty()) continue;
        QJsonObject args;
        if (fn.value(u"arguments"_s).isString()) {
            args = QJsonDocument::fromJson(fn.value(u"arguments"_s).toString().toUtf8()).object();
        } else if (fn.value(u"arguments"_s).isObject()) {
            args = fn.value(u"arguments"_s).toObject();
        }
        QString id = tc.value(u"id"_s).toString();
        if (id.isEmpty()) id = u"call_%1_%2"_s.arg(round_).arg(calls.size() + 1);
        calls.append(ParsedCall{id, name, args});
    }

    bool usedTextTools = false;
    if (calls.isEmpty() && !content.isEmpty()) {
        calls = parseTextToolCalls(content, knownPhoneTools());
        if (!calls.isEmpty()) usedTextTools = true;
    }

    if (calls.isEmpty()) {
        if (continuations_ < kMaxContinuations && round_ < kMaxAiRounds && needsAutoContinuation(finishReason, content)) {
            ++continuations_;
            history_.append(QJsonObject{{u"role"_s, u"assistant"_s}, {u"content"_s, content}});
            history_.append(QJsonObject{
                {u"role"_s, u"user"_s},
                {u"content"_s,
                 u"You stopped before completing the action or emitted incomplete tool markup. Invoke the needed "
                 "phone_* tool now (or finish your concise final answer if everything is already done)."_s},
            });
            requestNextRound();
            return;
        }
        const QString finalText = cleanBrokenToolMarkup(content);
        history_.append(QJsonObject{{u"role"_s, u"assistant"_s}, {u"content"_s, finalText}});
        setBusy(false);
        emit replyFinished(finalText.isEmpty() ? tr("Done.") : finalText, speakCurrentReply_);
        return;
    }

    continuations_ = 0;
    QString capturedImageB64;
    if (usedTextTools) {
        history_.append(QJsonObject{{u"role"_s, u"assistant"_s}, {u"content"_s, content}});
        QStringList results;
        for (const ParsedCall &call : calls) {
            const PhoneActionResult res = executeTool(call.name, call.args);
            if (call.name == u"phone_camera_snapshot"_s && res.ok && !res.message.isEmpty()) {
                capturedImageB64 = res.message;
                emit stepExecuted(u"phone_camera_snapshot — Captured phone camera frame."_s, true);
                results.append(u"[phone_camera_snapshot ok]: Captured JPEG camera image (attached below)."_s);
            } else {
                emit stepExecuted(u"%1 — %2"_s.arg(call.name, res.message), res.ok);
                results.append(u"[%1 %2]: %3"_s.arg(call.name, res.ok ? u"ok"_s : u"error"_s, res.message));
            }
        }
        if (!capturedImageB64.isEmpty()) {
            QJsonArray parts;
            parts.append(QJsonObject{{u"type"_s, u"text"_s}, {u"text"_s, results.join(u"\n"_s)}});
            parts.append(QJsonObject{
                {u"type"_s, u"image_url"_s},
                {u"image_url"_s, QJsonObject{{u"url"_s, u"data:image/jpeg;base64,"_s + capturedImageB64}}},
            });
            history_.append(QJsonObject{{u"role"_s, u"user"_s}, {u"content"_s, parts}});
        } else {
            history_.append(QJsonObject{{u"role"_s, u"user"_s}, {u"content"_s, results.join(u"\n"_s)}});
        }
    } else {
        history_.append(msg);
        for (const ParsedCall &call : calls) {
            const PhoneActionResult res = executeTool(call.name, call.args);
            if (call.name == u"phone_camera_snapshot"_s && res.ok && !res.message.isEmpty()) {
                capturedImageB64 = res.message;
                emit stepExecuted(u"phone_camera_snapshot — Captured phone camera frame."_s, true);
                history_.append(QJsonObject{
                    {u"role"_s, u"tool"_s},
                    {u"tool_call_id"_s, call.id},
                    {u"content"_s, u"Captured JPEG camera image (attached in the following user message)."_s},
                });
            } else {
                emit stepExecuted(u"%1 — %2"_s.arg(call.name, res.message), res.ok);
                history_.append(QJsonObject{
                    {u"role"_s, u"tool"_s},
                    {u"tool_call_id"_s, call.id},
                    {u"content"_s, res.ok ? res.message : (u"Error: "_s + res.message)},
                });
            }
        }
        if (!capturedImageB64.isEmpty()) {
            QJsonArray parts;
            parts.append(QJsonObject{{u"type"_s, u"text"_s}, {u"text"_s, u"Here is the captured phone camera frame."_s}});
            parts.append(QJsonObject{
                {u"type"_s, u"image_url"_s},
                {u"image_url"_s, QJsonObject{{u"url"_s, u"data:image/jpeg;base64,"_s + capturedImageB64}}},
            });
            history_.append(QJsonObject{{u"role"_s, u"user"_s}, {u"content"_s, parts}});
        }
    }

    requestNextRound();
}

} // namespace nexa
