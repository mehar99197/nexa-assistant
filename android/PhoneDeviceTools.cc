#include "PhoneDeviceTools.h"

#include "IPhoneDeviceController.h"
#include "core/tools/FunctionTool.h"
#include "core/tools/ToolArguments.h"
#include "core/tools/ToolRegistry.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

bool isCompoundCommand(const QString &lower) {
    static const QRegularExpression kCompound(
        uR"(\b(?:and\s+then|and|then|aur|phir|uske\s+baad)\b)"_s);
    return kCompound.match(lower).hasMatch();
}

QString stripTrailingPoliteness(QString s) {
    static const QRegularExpression kTrail(uR"([\s,.;!?]+(?:please|plz|bro|yaar|nexa)?[\s,.;!?]*$)"_s,
                                           QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kLead(uR"(^(?:please|plz|can you|could you|kindly|zara|mera|meri|mere)\s+)"_s,
                                          QRegularExpression::CaseInsensitiveOption);
    s = s.trimmed();
    s.remove(kLead);
    s.remove(kTrail);
    return s.trimmed();
}

} // namespace

QString redactPasswordFieldsInSnapshot(const QString &snapshotJson) {
    const QJsonDocument doc = QJsonDocument::fromJson(snapshotJson.toUtf8());
    if (!doc.isObject()) return snapshotJson;
    QJsonObject root = doc.object();
    const QJsonValue nodesVal = root.value(u"nodes"_s);
    if (!nodesVal.isArray()) return snapshotJson;

    bool changed = false;
    QJsonArray outNodes;
    for (const QJsonValue &v : nodesVal.toArray()) {
        if (!v.isObject()) {
            outNodes.append(v);
            continue;
        }
        QJsonObject node = v.toObject();
        if (node.value(u"password"_s).toBool()) {
            if (node.contains(u"text"_s) && node.value(u"text"_s).toString() != u"[password redacted]"_s) {
                node.insert(u"text"_s, u"[password redacted]"_s);
                changed = true;
            }
            if (node.contains(u"desc"_s) && !node.value(u"desc"_s).toString().isEmpty()) {
                node.remove(u"desc"_s);
                changed = true;
            }
            if (node.contains(u"hint"_s) && !node.value(u"hint"_s).toString().isEmpty()) {
                node.remove(u"hint"_s);
                changed = true;
            }
        }
        outNodes.append(node);
    }
    if (!changed) return snapshotJson;
    root.insert(u"nodes"_s, outNodes);
    return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact));
}

QString formatAndroidDeviceInfoReply(const QString &raw) {
    const QJsonDocument doc = QJsonDocument::fromJson(raw.toUtf8());
    if (!doc.isObject()) return raw;
    const QJsonObject o = doc.object();
    QStringList parts;
    if (o.contains(u"batteryPercent"_s)) {
        const int pct = o.value(u"batteryPercent"_s).toInt(-1);
        if (pct >= 0) {
            const bool charging = o.value(u"charging"_s).toBool();
            parts.append(charging ? u"Battery is at %1% and charging"_s.arg(pct)
                                  : u"Battery is at %1%"_s.arg(pct));
        }
    }
    if (o.contains(u"network"_s)) {
        const QString net = o.value(u"network"_s).toString().trimmed();
        if (!net.isEmpty()) parts.append(u"connected via %1"_s.arg(net));
    }
    return parts.isEmpty() ? raw : (parts.join(u", "_s) + u'.');
}

void registerPhoneDeviceTools(ToolRegistry *registry, IPhoneDeviceController *controller) {
    if (!registry || !controller) return;

    // 1. android_screen_snapshot
    registry->add(FunctionTool::sync(
        ToolSpec{
            .name = u"android_screen_snapshot"_s,
            .description = u"Inspect the live foreground Android window and return a ref-indexed outline "
                            "(a1, a2, ...) of interactive buttons, text fields, labels, and bounds. "
                            "Password field values are always redacted. Call this before android_tap or android_type."_s,
            .parameters = schema::object({}, {}),
            .mutating = false,
        },
        [controller](const QJsonObject &) -> Result<ToolResult> {
            Result<QString> snap = controller->screenSnapshot();
            if (!snap) return snap.error();
            return toolargs::text(redactPasswordFieldsInSnapshot(snap.value()));
        }));

    // 2. android_tap
    registry->add(FunctionTool::sync(
        ToolSpec{
            .name = u"android_tap"_s,
            .description = u"Tap or long-press on the Android screen by element ref (e.g. 'a2'), visible text, "
                            "or exact screen coordinates (x, y)."_s,
            .parameters = schema::object(
                {
                    {u"ref"_s, schema::string(u"Element ref from android_screen_snapshot (e.g. 'a2')."_s)},
                    {u"text"_s, schema::string(u"Visible label or content description to tap."_s)},
                    {u"x"_s, schema::integer(u"X coordinate in pixels."_s, 0, 10000)},
                    {u"y"_s, schema::integer(u"Y coordinate in pixels."_s, 0, 10000)},
                    {u"long_press"_s, schema::boolean(u"True to long-press instead of tapping."_s)},
                },
                {}),
            .mutating = true,
        },
        [controller](const QJsonObject &args) -> Result<ToolResult> {
            const QString ref = args.value(u"ref"_s).toString().trimmed();
            const QString text = args.value(u"text"_s).toString().trimmed();
            const std::optional<int> x = toolargs::intArg(args, u"x"_s);
            const std::optional<int> y = toolargs::intArg(args, u"y"_s);
            const bool longPress = toolargs::boolArg(args, u"long_press"_s).value_or(false);
            if (ref.isEmpty() && text.isEmpty() && (!x.has_value() || !y.has_value())) {
                return Error{ErrorCode::InvalidArgument,
                             u"android_tap requires ref, text, or both x and y coordinates."_s};
            }
            Result<QString> res = controller->tap(x.value_or(-1), y.value_or(-1), ref, text, longPress);
            if (!res) return res.error();
            return toolargs::text(res.value());
        }));

    // 3. android_swipe
    registry->add(FunctionTool::sync(
        ToolSpec{
            .name = u"android_swipe"_s,
            .description = u"Swipe or scroll the Android screen by direction ('up', 'down', 'left', 'right') "
                            "or explicit coordinates (x1, y1, x2, y2)."_s,
            .parameters = schema::object(
                {
                    {u"direction"_s, schema::choice(u"Scroll/swipe direction."_s,
                                                    {u"up"_s, u"down"_s, u"left"_s, u"right"_s})},
                    {u"x1"_s, schema::integer(u"Start X coordinate."_s, 0, 10000)},
                    {u"y1"_s, schema::integer(u"Start Y coordinate."_s, 0, 10000)},
                    {u"x2"_s, schema::integer(u"End X coordinate."_s, 0, 10000)},
                    {u"y2"_s, schema::integer(u"End Y coordinate."_s, 0, 10000)},
                    {u"duration_ms"_s, schema::integer(u"Gesture duration in milliseconds."_s, 50, 2000)},
                },
                {}),
            .mutating = true,
        },
        [controller](const QJsonObject &args) -> Result<ToolResult> {
            const QString dir = args.value(u"direction"_s).toString().trimmed().toLower();
            const int x1 = toolargs::intArg(args, u"x1"_s).value_or(-1);
            const int y1 = toolargs::intArg(args, u"y1"_s).value_or(-1);
            const int x2 = toolargs::intArg(args, u"x2"_s).value_or(-1);
            const int y2 = toolargs::intArg(args, u"y2"_s).value_or(-1);
            const int dur = std::clamp(toolargs::intArg(args, u"duration_ms"_s).value_or(300), 50, 2000);
            if (dir.isEmpty() && (x1 < 0 || y1 < 0 || x2 < 0 || y2 < 0)) {
                return Error{ErrorCode::InvalidArgument,
                             u"android_swipe requires direction or coordinates x1, y1, x2, y2."_s};
            }
            Result<QString> res = controller->swipe(dir, x1, y1, x2, y2, dur);
            if (!res) return res.error();
            return toolargs::text(res.value());
        }));

    // 4. android_type
    registry->add(FunctionTool::sync(
        ToolSpec{
            .name = u"android_type"_s,
            .description = u"Type or set text into the focused Android input field or a specific ref from "
                            "android_screen_snapshot, optionally pressing Enter/Search."_s,
            .parameters = schema::object(
                {
                    {u"text"_s, schema::string(u"Text to enter into the field."_s)},
                    {u"ref"_s, schema::string(u"Optional element ref (e.g. 'a3') of the editable field."_s)},
                    {u"press_enter"_s, schema::boolean(u"True to press Enter/IME search after typing."_s)},
                },
                {u"text"_s}),
            .mutating = true,
        },
        [controller](const QJsonObject &args) -> Result<ToolResult> {
            Result<QString> text = toolargs::requiredText(args, u"text"_s);
            if (!text) return text.error();
            const QString ref = args.value(u"ref"_s).toString().trimmed();
            const bool enter = toolargs::boolArg(args, u"press_enter"_s).value_or(false);
            Result<QString> res = controller->typeText(text.value(), ref, enter);
            if (!res) return res.error();
            return toolargs::text(res.value());
        }));

    // 5. android_global_action
    registry->add(FunctionTool::sync(
        ToolSpec{
            .name = u"android_global_action"_s,
            .description = u"Perform a global Android navigation or system action."_s,
            .parameters = schema::object(
                {
                    {u"action"_s,
                     schema::choice(u"Global action name."_s,
                                    {u"home"_s, u"back"_s, u"recents"_s, u"notifications"_s,
                                     u"quick_settings"_s, u"lock_screen"_s, u"screenshot"_s, u"power_dialog"_s})},
                },
                {u"action"_s}),
            .mutating = true,
        },
        [controller](const QJsonObject &args) -> Result<ToolResult> {
            Result<QString> action = toolargs::requiredString(args, u"action"_s);
            if (!action) return action.error();
            Result<QString> res = controller->globalAction(action.value().toLower());
            if (!res) return res.error();
            return toolargs::text(res.value());
        }));

    // 6. android_take_screenshot
    registry->add(FunctionTool::sync(
        ToolSpec{
            .name = u"android_take_screenshot"_s,
            .description = u"Capture a JPEG screenshot of the current Android screen (Android 11+ Accessibility Service) "
                            "to visually inspect content."_s,
            .parameters = schema::object({}, {}),
            .mutating = false,
        },
        [controller](const QJsonObject &) -> Result<ToolResult> {
            Result<QByteArray> jpeg = controller->takeScreenshot();
            if (!jpeg) return jpeg.error();
            if (jpeg.value().isEmpty()) {
                return Error{ErrorCode::Unknown, u"Screenshot returned empty image."_s};
            }
            return ToolResult{
                .text = u"Captured Android screen (%1 KB JPEG)."_s.arg(std::max<qsizetype>(1, jpeg.value().size() / 1024)),
                .image = ImageAttachment{jpeg.value(), u"image/jpeg"_s},
            };
        }));

    // 7. android_open_app
    registry->add(FunctionTool::sync(
        ToolSpec{
            .name = u"android_open_app"_s,
            .description = u"Launch an installed Android app by fuzzy name or package ID (e.g. 'YouTube', 'WhatsApp')."_s,
            .parameters = schema::object({{u"app"_s, schema::string(u"App name or package name."_s)}}, {u"app"_s}),
            .mutating = true,
        },
        [controller](const QJsonObject &args) -> Result<ToolResult> {
            Result<QString> app = toolargs::requiredString(args, u"app"_s);
            if (!app) return app.error();
            Result<QString> res = controller->openApp(app.value());
            if (!res) return res.error();
            return toolargs::text(res.value());
        }));

    // 8. android_list_apps
    registry->add(FunctionTool::sync(
        ToolSpec{
            .name = u"android_list_apps"_s,
            .description = u"List launchable Android apps installed on this phone (label and package name)."_s,
            .parameters = schema::object({}, {}),
            .mutating = false,
        },
        [controller](const QJsonObject &) -> Result<ToolResult> {
            Result<QString> res = controller->listApps();
            if (!res) return res.error();
            return toolargs::text(res.value());
        }));

    // 9. android_open_url
    registry->add(FunctionTool::sync(
        ToolSpec{
            .name = u"android_open_url"_s,
            .description = u"Open a URL in the Android browser or run a web search."_s,
            .parameters = schema::object({{u"url"_s, schema::string(u"Full URL or web search query."_s)}}, {u"url"_s}),
            .mutating = true,
        },
        [controller](const QJsonObject &args) -> Result<ToolResult> {
            Result<QString> url = toolargs::requiredString(args, u"url"_s);
            if (!url) return url.error();
            Result<QString> res = controller->openUrl(url.value());
            if (!res) return res.error();
            return toolargs::text(res.value());
        }));

    // 10. android_call
    registry->add(FunctionTool::sync(
        ToolSpec{
            .name = u"android_call"_s,
            .description = u"Place or dial a phone call to a phone number on Android."_s,
            .parameters = schema::object({{u"target"_s, schema::string(u"Phone number to call or dial."_s)}},
                                         {u"target"_s}),
            .mutating = true,
        },
        [controller](const QJsonObject &args) -> Result<ToolResult> {
            Result<QString> target = toolargs::requiredString(args, u"target"_s);
            if (!target) return target.error();
            Result<QString> res = controller->call(target.value());
            if (!res) return res.error();
            return toolargs::text(res.value());
        }));

    // 11. android_send_sms
    registry->add(FunctionTool::sync(
        ToolSpec{
            .name = u"android_send_sms"_s,
            .description = u"Compose or send a message via SMS, WhatsApp, or Email."_s,
            .parameters = schema::object(
                {
                    {u"recipient"_s, schema::string(u"Phone number or email address."_s)},
                    {u"message"_s, schema::string(u"Message body text."_s)},
                    {u"via"_s, schema::choice(u"Channel to use."_s, {u"sms"_s, u"whatsapp"_s, u"email"_s})},
                },
                {u"recipient"_s, u"message"_s}),
            .mutating = true,
        },
        [controller](const QJsonObject &args) -> Result<ToolResult> {
            Result<QString> recipient = toolargs::requiredString(args, u"recipient"_s);
            if (!recipient) return recipient.error();
            Result<QString> message = toolargs::requiredText(args, u"message"_s);
            if (!message) return message.error();
            const QString via = args.value(u"via"_s).toString().trimmed().toLower();
            Result<QString> res = controller->sendSms(recipient.value(), message.value(), via.isEmpty() ? u"sms"_s : via);
            if (!res) return res.error();
            return toolargs::text(res.value());
        }));

    // 12. android_volume
    registry->add(FunctionTool::sync(
        ToolSpec{
            .name = u"android_volume"_s,
            .description = u"Read or change Android volume (media, ring, alarm, notification, call) or mute/unmute."_s,
            .parameters = schema::object(
                {
                    {u"stream"_s, schema::choice(u"Audio stream."_s,
                                                 {u"media"_s, u"ring"_s, u"alarm"_s, u"notification"_s, u"call"_s})},
                    {u"action"_s, schema::choice(u"Volume operation."_s,
                                                 {u"set"_s, u"up"_s, u"down"_s, u"mute"_s, u"unmute"_s, u"get"_s})},
                    {u"level"_s, schema::integer(u"Target volume percentage (0-100) for action='set'."_s, 0, 100)},
                },
                {}),
            .mutating = true,
        },
        [controller](const QJsonObject &args) -> Result<ToolResult> {
            QString stream = args.value(u"stream"_s).toString().trimmed().toLower();
            if (stream.isEmpty()) stream = u"media"_s;
            const std::optional<int> level = toolargs::intArg(args, u"level"_s);
            QString action = args.value(u"action"_s).toString().trimmed().toLower();
            if (action.isEmpty()) action = level.has_value() ? u"set"_s : u"get"_s;
            const int pct = level.has_value() ? std::clamp(*level, 0, 100) : -1;
            Result<QString> res = controller->controlVolume(stream, action, pct);
            if (!res) return res.error();
            return toolargs::text(res.value());
        }));

    // 13. android_media
    registry->add(FunctionTool::sync(
        ToolSpec{
            .name = u"android_media"_s,
            .description = u"Control Android media playback (play, pause, toggle, next, previous, stop)."_s,
            .parameters = schema::object(
                {{u"action"_s, schema::choice(u"Media command."_s,
                                              {u"play"_s, u"pause"_s, u"toggle"_s, u"next"_s, u"previous"_s, u"stop"_s})}},
                {u"action"_s}),
            .mutating = true,
        },
        [controller](const QJsonObject &args) -> Result<ToolResult> {
            Result<QString> action = toolargs::requiredString(args, u"action"_s);
            if (!action) return action.error();
            Result<QString> res = controller->controlMedia(action.value().toLower());
            if (!res) return res.error();
            return toolargs::text(res.value());
        }));

    // 14. android_flashlight
    registry->add(FunctionTool::sync(
        ToolSpec{
            .name = u"android_flashlight"_s,
            .description = u"Turn the Android camera flashlight/torch on, off, or toggle it."_s,
            .parameters = schema::object(
                {{u"mode"_s, schema::choice(u"Flashlight mode."_s, {u"on"_s, u"off"_s, u"toggle"_s})}}, {}),
            .mutating = true,
        },
        [controller](const QJsonObject &args) -> Result<ToolResult> {
            QString mode = args.value(u"mode"_s).toString().trimmed().toLower();
            if (mode.isEmpty()) mode = u"toggle"_s;
            Result<QString> res = controller->setFlashlight(mode);
            if (!res) return res.error();
            return toolargs::text(res.value());
        }));

    // 15. android_set_alarm
    registry->add(FunctionTool::sync(
        ToolSpec{
            .name = u"android_set_alarm"_s,
            .description = u"Set an Android system alarm for a specific 24-hour time (hour 0-23, minute 0-59)."_s,
            .parameters = schema::object(
                {
                    {u"hour"_s, schema::integer(u"Hour in 24-hour time (0-23)."_s, 0, 23)},
                    {u"minute"_s, schema::integer(u"Minute (0-59)."_s, 0, 59)},
                    {u"label"_s, schema::string(u"Optional alarm label."_s)},
                },
                {u"hour"_s}),
            .mutating = true,
        },
        [controller](const QJsonObject &args) -> Result<ToolResult> {
            const std::optional<int> hour = toolargs::intArg(args, u"hour"_s);
            if (!hour.has_value() || *hour < 0 || *hour > 23) {
                return Error{ErrorCode::InvalidArgument, u"android_set_alarm requires hour between 0 and 23."_s};
            }
            const int minute = std::clamp(toolargs::intArg(args, u"minute"_s).value_or(0), 0, 59);
            const QString label = args.value(u"label"_s).toString().trimmed();
            Result<QString> res = controller->setAlarm(*hour, minute, label);
            if (!res) return res.error();
            return toolargs::text(res.value());
        }));

    // 16. android_set_timer
    registry->add(FunctionTool::sync(
        ToolSpec{
            .name = u"android_set_timer"_s,
            .description = u"Set an Android system countdown timer in seconds."_s,
            .parameters = schema::object(
                {
                    {u"seconds"_s, schema::integer(u"Timer duration in seconds."_s, 1, 86400)},
                    {u"label"_s, schema::string(u"Optional timer label."_s)},
                },
                {u"seconds"_s}),
            .mutating = true,
        },
        [controller](const QJsonObject &args) -> Result<ToolResult> {
            const std::optional<int> seconds = toolargs::intArg(args, u"seconds"_s);
            if (!seconds.has_value() || *seconds <= 0) {
                return Error{ErrorCode::InvalidArgument, u"android_set_timer requires positive seconds."_s};
            }
            const QString label = args.value(u"label"_s).toString().trimmed();
            Result<QString> res = controller->setTimer(std::clamp(*seconds, 1, 86400), label);
            if (!res) return res.error();
            return toolargs::text(res.value());
        }));

    // 17. android_open_settings
    registry->add(FunctionTool::sync(
        ToolSpec{
            .name = u"android_open_settings"_s,
            .description = u"Open a specific Android system Settings screen."_s,
            .parameters = schema::object(
                {{u"section"_s,
                  schema::choice(u"Settings screen."_s,
                                 {u"general"_s, u"wifi"_s, u"bluetooth"_s, u"display"_s, u"battery"_s,
                                  u"accessibility"_s, u"assistant"_s, u"battery_optimization"_s, u"apps"_s,
                                  u"location"_s, u"sound"_s, u"notifications"_s})}},
                {}),
            .mutating = true,
        },
        [controller](const QJsonObject &args) -> Result<ToolResult> {
            QString sec = args.value(u"section"_s).toString().trimmed().toLower();
            if (sec.isEmpty()) sec = u"general"_s;
            Result<QString> res = controller->openSettings(sec);
            if (!res) return res.error();
            return toolargs::text(res.value());
        }));

    // 18. android_clipboard
    registry->add(FunctionTool::sync(
        ToolSpec{
            .name = u"android_clipboard"_s,
            .description = u"Read or write the Android clipboard."_s,
            .parameters = schema::object(
                {
                    {u"action"_s, schema::choice(u"Clipboard action."_s, {u"get"_s, u"set"_s})},
                    {u"text"_s, schema::string(u"Text to copy when action='set'."_s)},
                },
                {u"action"_s}),
            .mutating = true,
        },
        [controller](const QJsonObject &args) -> Result<ToolResult> {
            Result<QString> action = toolargs::requiredString(args, u"action"_s);
            if (!action) return action.error();
            const QString act = action.value().toLower();
            const QString text = args.value(u"text"_s).toString();
            if (act == u"set"_s && text.isEmpty()) {
                return Error{ErrorCode::InvalidArgument, u"android_clipboard action='set' requires text."_s};
            }
            Result<QString> res = controller->clipboard(act, text);
            if (!res) return res.error();
            return toolargs::text(res.value());
        }));

    // 19. android_device_info
    registry->add(FunctionTool::sync(
        ToolSpec{
            .name = u"android_device_info"_s,
            .description = u"Read Android battery percentage, charging status, Wi-Fi/network state, "
                            "audio volumes, flashlight state, and system assistant status."_s,
            .parameters = schema::object({}, {}),
            .mutating = false,
        },
        [controller](const QJsonObject &) -> Result<ToolResult> {
            Result<QString> res = controller->deviceInfo();
            if (!res) return res.error();
            return toolargs::text(res.value());
        }));
}

std::optional<FastAndroidCommand> matchFastAndroidCommand(const QString &utterance) {
    const QString cleaned = stripTrailingPoliteness(utterance);
    if (cleaned.isEmpty()) return std::nullopt;
    const QString lower = cleaned.toLower().simplified();

    // Never hijack multi-step instructions ("open YouTube and search ...", "whatsapp kholo aur msg bhejo").
    if (isCompoundCommand(lower)) return std::nullopt;

    // 1. Flashlight / Torch (EN + Roman Urdu)
    static const QRegularExpression kFlashOn(
        uR"(^(?:(?:turn|switch)\s+on\s+(?:the\s+)?(?:flashlight|torch|flash)|(?:flashlight|torch|flash|light)\s+(?:on|jalao|on\s+karo|chala\s*do|chalao))$)"_s);
    if (kFlashOn.match(lower).hasMatch()) {
        return FastAndroidCommand{u"android_flashlight"_s, QJsonObject{{u"mode"_s, u"on"_s}},
                                  u"Flashlight turned on."_s};
    }
    static const QRegularExpression kFlashOff(
        uR"(^(?:(?:turn|switch)\s+off\s+(?:the\s+)?(?:flashlight|torch|flash)|(?:flashlight|torch|flash|light)\s+(?:off|band\s+karo|off\s+karo|bujhao))$)"_s);
    if (kFlashOff.match(lower).hasMatch()) {
        return FastAndroidCommand{u"android_flashlight"_s, QJsonObject{{u"mode"_s, u"off"_s}},
                                  u"Flashlight turned off."_s};
    }
    static const QRegularExpression kFlashToggle(uR"(^(?:toggle\s+(?:the\s+)?(?:flashlight|torch)|flashlight|torch)$)"_s);
    if (kFlashToggle.match(lower).hasMatch()) {
        return FastAndroidCommand{u"android_flashlight"_s, QJsonObject{{u"mode"_s, u"toggle"_s}},
                                  u"Toggled flashlight."_s};
    }

    // 2. Volume (EN + Roman Urdu)
    static const QRegularExpression kVolSet(
        uR"(^(?:(?:set\s+)?(?:media\s+|ring\s+|alarm\s+)?(?:volume|awaaz|awaz)\s+(?:to\s+|at\s+)?(\d{1,3})\s*%?(?:\s+(?:karo|kardo|par\s+karo|pe\s+karo))?)$)"_s);
    if (const QRegularExpressionMatch m = kVolSet.match(lower); m.hasMatch()) {
        const int pct = std::clamp(m.captured(1).toInt(), 0, 100);
        QString stream = u"media"_s;
        if (lower.contains(u"ring"_s)) stream = u"ring"_s;
        else if (lower.contains(u"alarm"_s)) stream = u"alarm"_s;
        return FastAndroidCommand{
            u"android_volume"_s,
            QJsonObject{{u"stream"_s, stream}, {u"action"_s, u"set"_s}, {u"level"_s, pct}},
            u"Volume set to %1%."_s.arg(pct),
        };
    }
    static const QRegularExpression kVolUp(
        uR"(^(?:volume\s+up|turn\s+(?:up\s+)?(?:the\s+)?volume\s*(?:up)?|increase\s+(?:the\s+)?volume|louder|(?:awaaz|awaz|volume)\s+(?:barhao|barhaye|zyada\s+karo|tez\s+karo|oopar\s+karo|up\s+karo))$)"_s);
    if (kVolUp.match(lower).hasMatch()) {
        return FastAndroidCommand{u"android_volume"_s,
                                  QJsonObject{{u"stream"_s, u"media"_s}, {u"action"_s, u"up"_s}},
                                  u"Volume turned up."_s};
    }
    static const QRegularExpression kVolDown(
        uR"(^(?:volume\s+down|turn\s+down\s+(?:the\s+)?volume|decrease\s+(?:the\s+)?volume|lower\s+(?:the\s+)?volume|quieter|(?:awaaz|awaz|volume)\s+(?:kam\s+karo|ahista\s+karo|neeche\s+karo|down\s+karo))$)"_s);
    if (kVolDown.match(lower).hasMatch()) {
        return FastAndroidCommand{u"android_volume"_s,
                                  QJsonObject{{u"stream"_s, u"media"_s}, {u"action"_s, u"down"_s}},
                                  u"Volume turned down."_s};
    }
    static const QRegularExpression kMute(
        uR"(^(?:mute(?:\s+(?:the\s+)?(?:phone|volume|media|audio))?|silent\s+karo|(?:awaaz|awaz)\s+band\s+karo)$)"_s);
    if (kMute.match(lower).hasMatch()) {
        return FastAndroidCommand{u"android_volume"_s,
                                  QJsonObject{{u"stream"_s, u"media"_s}, {u"action"_s, u"mute"_s}},
                                  u"Muted."_s};
    }
    static const QRegularExpression kUnmute(
        uR"(^(?:unmute(?:\s+(?:the\s+)?(?:phone|volume|media|audio))?|(?:awaaz|awaz)\s+kholo)$)"_s);
    if (kUnmute.match(lower).hasMatch()) {
        return FastAndroidCommand{u"android_volume"_s,
                                  QJsonObject{{u"stream"_s, u"media"_s}, {u"action"_s, u"unmute"_s}},
                                  u"Unmuted."_s};
    }

    // 3. Media Playback (EN + Roman Urdu)
    static const QRegularExpression kMediaPause(
        uR"(^(?:pause(?:\s+(?:the\s+)?(?:music|media|song|video|playback))?|(?:gaana|gana|music)\s+(?:roko|rok\s+do|pause\s+karo))$)"_s);
    if (kMediaPause.match(lower).hasMatch()) {
        return FastAndroidCommand{u"android_media"_s, QJsonObject{{u"action"_s, u"pause"_s}}, u"Paused media."_s};
    }
    static const QRegularExpression kMediaPlay(
        uR"(^(?:(?:play|resume)(?:\s+(?:the\s+)?(?:music|media|song|playback))|(?:gaana|gana|music)\s+(?:chalao|chala\s+do|play\s+karo))$)"_s);
    if (kMediaPlay.match(lower).hasMatch()) {
        return FastAndroidCommand{u"android_media"_s, QJsonObject{{u"action"_s, u"play"_s}}, u"Playing media."_s};
    }
    static const QRegularExpression kMediaNext(
        uR"(^(?:(?:next|skip)\s+(?:the\s+)?(?:song|track|music|video)|agla\s+(?:gaana|gana))$)"_s);
    if (kMediaNext.match(lower).hasMatch()) {
        return FastAndroidCommand{u"android_media"_s, QJsonObject{{u"action"_s, u"next"_s}}, u"Skipped to next track."_s};
    }
    static const QRegularExpression kMediaPrev(
        uR"(^(?:(?:previous|prev|last)\s+(?:the\s+)?(?:song|track|music|video)|pichla\s+(?:gaana|gana))$)"_s);
    if (kMediaPrev.match(lower).hasMatch()) {
        return FastAndroidCommand{u"android_media"_s, QJsonObject{{u"action"_s, u"previous"_s}},
                                  u"Previous track."_s};
    }
    static const QRegularExpression kMediaStop(uR"(^(?:stop\s+(?:the\s+)?(?:music|media|playback)|music\s+band\s+karo)$)"_s);
    if (kMediaStop.match(lower).hasMatch()) {
        return FastAndroidCommand{u"android_media"_s, QJsonObject{{u"action"_s, u"stop"_s}}, u"Stopped media."_s};
    }

    // 4. Global Android Navigation Actions (EN + Roman Urdu)
    static const QRegularExpression kHome(
        uR"(^(?:go\s+(?:to\s+)?home(?:\s+screen)?|home\s+screen|home|ghar\s+jao|home\s+par\s+jao)$)"_s);
    if (kHome.match(lower).hasMatch()) {
        return FastAndroidCommand{u"android_global_action"_s, QJsonObject{{u"action"_s, u"home"_s}},
                                  u"Going home."_s};
    }
    static const QRegularExpression kBack(
        uR"(^(?:go\s+back|back|wapis\s+jao|wapas\s+jao|back\s+jao|piche\s+jao)$)"_s);
    if (kBack.match(lower).hasMatch()) {
        return FastAndroidCommand{u"android_global_action"_s, QJsonObject{{u"action"_s, u"back"_s}},
                                  u"Going back."_s};
    }
    static const QRegularExpression kRecents(
        uR"(^(?:(?:open\s+|show\s+)?recent\s+apps|recents|app\s+switcher)$)"_s);
    if (kRecents.match(lower).hasMatch()) {
        return FastAndroidCommand{u"android_global_action"_s, QJsonObject{{u"action"_s, u"recents"_s}},
                                  u"Opened recent apps."_s};
    }
    static const QRegularExpression kNotifs(
        uR"(^(?:(?:open|show|pull\s+down)\s+(?:the\s+)?notifications?(?:\s+shade)?|notifications?\s+dikhao)$)"_s);
    if (kNotifs.match(lower).hasMatch()) {
        return FastAndroidCommand{u"android_global_action"_s, QJsonObject{{u"action"_s, u"notifications"_s}},
                                  u"Opened notifications."_s};
    }
    static const QRegularExpression kQuickSettings(uR"(^(?:open\s+)?quick\s+settings$)"_s);
    if (kQuickSettings.match(lower).hasMatch()) {
        return FastAndroidCommand{u"android_global_action"_s, QJsonObject{{u"action"_s, u"quick_settings"_s}},
                                  u"Opened quick settings."_s};
    }
    static const QRegularExpression kLock(
        uR"(^(?:lock\s+(?:the\s+|my\s+)?(?:screen|phone|device)|(?:phone|screen)\s+lock\s+karo)$)"_s);
    if (kLock.match(lower).hasMatch()) {
        return FastAndroidCommand{u"android_global_action"_s, QJsonObject{{u"action"_s, u"lock_screen"_s}},
                                  u"Screen locked."_s};
    }
    static const QRegularExpression kScreenshot(
        uR"(^(?:take\s+(?:a\s+)?screenshot|screenshot(?:\s+lo|\s+le\s+lo)?)$)"_s);
    if (kScreenshot.match(lower).hasMatch()) {
        return FastAndroidCommand{u"android_global_action"_s, QJsonObject{{u"action"_s, u"screenshot"_s}},
                                  u"Took a screenshot."_s};
    }

    // 5. Timers (EN + Roman Urdu)
    static const QRegularExpression kTimerEn(
        uR"(^(?:(?:set|start)\s+(?:a\s+)?timer\s+(?:for\s+)?|timer\s+(?:for\s+)?)(\d+)\s*(s|sec|secs|second|seconds|m|min|mins|minute|minutes|h|hr|hrs|hour|hours)(?:\s+(?:for|called|named)\s+(.+))?$)"_s);
    static const QRegularExpression kTimerUr(
        uR"(^(\d+)\s*(second|seconds|sec|minute|minutes|min|ghante|ghanta|hour|hours)\s+(?:ka\s+)?timer(?:\s+(?:lagao|set\s+karo|shuru\s+karo))?$)"_s);
    if (const QRegularExpressionMatch m = kTimerEn.match(lower); m.hasMatch()) {
        const int amount = m.captured(1).toInt();
        const QString unit = m.captured(2);
        const int mult = unit.startsWith(u'h') ? 3600 : (unit.startsWith(u'm') ? 60 : 1);
        const int secs = std::clamp(amount * mult, 1, 86400);
        QJsonObject args{{u"seconds"_s, secs}};
        if (!m.captured(3).trimmed().isEmpty()) args.insert(u"label"_s, m.captured(3).trimmed());
        return FastAndroidCommand{u"android_set_timer"_s, args,
                                  u"Timer set for %1 %2."_s.arg(amount).arg(unit)};
    }
    if (const QRegularExpressionMatch m = kTimerUr.match(lower); m.hasMatch()) {
        const int amount = m.captured(1).toInt();
        const QString unit = m.captured(2);
        const int mult = (unit.startsWith(u'h') || unit.startsWith(u'g')) ? 3600 : (unit.startsWith(u'm') ? 60 : 1);
        const int secs = std::clamp(amount * mult, 1, 86400);
        return FastAndroidCommand{u"android_set_timer"_s, QJsonObject{{u"seconds"_s, secs}},
                                  u"Timer set for %1 %2."_s.arg(amount).arg(unit)};
    }

    // 6. Alarms (EN + Roman Urdu)
    static const QRegularExpression kAlarmEn(
        uR"(^(?:set\s+(?:an?\s+)?alarm|alarm)\s+(?:for\s+|at\s+)?(\d{1,2})(?::(\d{2}))?\s*(am|pm)?(?:\s+(?:for|called|named)\s+(.+))?$)"_s);
    static const QRegularExpression kAlarmUr(
        uR"(^(?:(subah|sham|raat)\s+)?(\d{1,2})(?::(\d{2}))?\s*baje\s+(?:ka\s+)?alarm(?:\s+(?:lagao|set\s+karo))?$)"_s);
    if (const QRegularExpressionMatch m = kAlarmEn.match(lower); m.hasMatch()) {
        int hour = m.captured(1).toInt();
        const int min = m.captured(2).isEmpty() ? 0 : m.captured(2).toInt();
        const QString ampm = m.captured(3);
        if (ampm == u"pm"_s && hour >= 1 && hour < 12) hour += 12;
        else if (ampm == u"am"_s && hour == 12) hour = 0;
        if (hour >= 0 && hour <= 23 && min >= 0 && min <= 59) {
            QJsonObject args{{u"hour"_s, hour}, {u"minute"_s, min}};
            if (!m.captured(4).trimmed().isEmpty()) args.insert(u"label"_s, m.captured(4).trimmed());
            return FastAndroidCommand{
                u"android_set_alarm"_s, args,
                u"Alarm set for %1:%2."_s.arg(hour, 2, 10, QLatin1Char('0')).arg(min, 2, 10, QLatin1Char('0'))};
        }
    }
    if (const QRegularExpressionMatch m = kAlarmUr.match(lower); m.hasMatch()) {
        const QString period = m.captured(1);
        int hour = m.captured(2).toInt();
        const int min = m.captured(3).isEmpty() ? 0 : m.captured(3).toInt();
        if ((period == u"sham"_s || period == u"raat"_s) && hour >= 1 && hour < 12) hour += 12;
        else if (period == u"subah"_s && hour == 12) hour = 0;
        if (hour >= 0 && hour <= 23 && min >= 0 && min <= 59) {
            return FastAndroidCommand{
                u"android_set_alarm"_s, QJsonObject{{u"hour"_s, hour}, {u"minute"_s, min}},
                u"Alarm set for %1:%2."_s.arg(hour, 2, 10, QLatin1Char('0')).arg(min, 2, 10, QLatin1Char('0'))};
        }
    }

    // 7. Battery & Device Info (EN + Roman Urdu)
    static const QRegularExpression kBattery(
        uR"(^(?:(?:check\s+|what(?:'s|\s+is)\s+(?:my\s+|the\s+)?)?battery(?:\s+(?:level|percentage|status|percent))?|how\s+much\s+battery(?:\s+do\s+i\s+have)?|battery\s+kitni\s+hai|device\s+info|phone\s+status)$)"_s);
    if (kBattery.match(lower).hasMatch()) {
        return FastAndroidCommand{u"android_device_info"_s, QJsonObject{}, u"Checking device status."_s};
    }

    // 8. Android Settings screens
    static const QRegularExpression kSettings(
        uR"(^(?:open\s+)?(wifi|wi-fi|bluetooth|display|battery|accessibility|assistant|apps|location|sound|notifications?)?\s*settings(?:\s+(?:kholo|open\s+karo))?$)"_s);
    if (const QRegularExpressionMatch m = kSettings.match(lower); m.hasMatch()) {
        QString section = m.captured(1).trimmed();
        if (section == u"wi-fi"_s) section = u"wifi"_s;
        else if (section == u"notification"_s) section = u"notifications"_s;
        else if (section.isEmpty()) section = u"general"_s;
        return FastAndroidCommand{u"android_open_settings"_s, QJsonObject{{u"section"_s, section}},
                                  u"Opening %1 settings."_s.arg(section == u"general"_s ? u"Android"_s : section)};
    }

    // 9. Explicit URL or domain name ("open https://...", "open youtube.com")
    static const QRegularExpression kOpenUrl(uR"(^(?:open\s+)?(https?://\S+)$)"_s,
                                             QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch m = kOpenUrl.match(cleaned); m.hasMatch()) {
        return FastAndroidCommand{u"android_open_url"_s, QJsonObject{{u"url"_s, m.captured(1)}},
                                  u"Opening link."_s};
    }
    static const QRegularExpression kOpenDomain(
        uR"(^(?:open|go\s+to|visit)\s+((?:www\.)?[a-z0-9-]+(?:\.[a-z0-9-]+)*\.(?:com|org|net|io|ai|dev|edu|gov|co|pk|uk|in|app|gg|tv)(?:/\S*)?)$)"_s,
        QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch m = kOpenDomain.match(cleaned); m.hasMatch()) {
        const QString domain = m.captured(1);
        return FastAndroidCommand{u"android_open_url"_s, QJsonObject{{u"url"_s, u"https://"_s + domain}},
                                  u"Opening %1."_s.arg(domain)};
    }

    // 10. Direct numeric phone call (named contacts intentionally fall through to AI agent)
    static const QRegularExpression kCallNum(uR"(^(?:call|dial)\s+(\+?[\d][\d\s-]{2,18})$)"_s,
                                             QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch m = kCallNum.match(cleaned); m.hasMatch()) {
        const QString num = m.captured(1).simplified();
        return FastAndroidCommand{u"android_call"_s, QJsonObject{{u"target"_s, num}}, u"Calling %1."_s.arg(num)};
    }

    // 11. Open App (EN + Roman Urdu)
    static const QRegularExpression kNonAppLead(
        uR"(^(?:a|an|my|this|that|our|your|some|new|last|latest|recent|next|previous)\b)"_s,
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kNonAppNoun(
        uR"(\b(?:timer|alarm|link|url|file|document|photo|picture|image|video|message|email|page|tab|menu|conversation|chat|workout|recording|session|door|window|mode)\b)"_s,
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kOpenAppEn(uR"(^(?:open|launch|start)\s+(?:the\s+)?(.+?)(?:\s+app)?$)"_s,
                                               QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch m = kOpenAppEn.match(cleaned); m.hasMatch()) {
        const QString app = m.captured(1).trimmed();
        // Exclude phrases that look like questions, generic actions, or non-app targets.
        if (!app.isEmpty() && app.split(u' ', Qt::SkipEmptyParts).size() <= 3 && !app.contains(u'?')
            && !kNonAppLead.match(app).hasMatch() && !kNonAppNoun.match(app).hasMatch()) {
            return FastAndroidCommand{u"android_open_app"_s, QJsonObject{{u"app"_s, app}},
                                      u"Opening %1."_s.arg(app)};
        }
    }
    static const QRegularExpression kOpenAppUr(
        uR"(^(.+?)\s+(?:kholo|khol\s+do|open\s+karo|chalao|chala\s+do)$)"_s,
        QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch m = kOpenAppUr.match(cleaned); m.hasMatch()) {
        const QString app = m.captured(1).trimmed();
        if (!app.isEmpty() && app.split(u' ', Qt::SkipEmptyParts).size() <= 3
            && !kNonAppLead.match(app).hasMatch() && !kNonAppNoun.match(app).hasMatch()) {
            return FastAndroidCommand{u"android_open_app"_s, QJsonObject{{u"app"_s, app}},
                                      u"Opening %1."_s.arg(app)};
        }
    }

    return std::nullopt;
}

} // namespace nexa
