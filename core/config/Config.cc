#include "core/config/Config.h"

#include "core/config/CharacterCatalog.h"

#include <QJsonArray>
#include <QJsonValue>
#include <QRegularExpression>
#include <QStringList>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

// Earlier built-in defaults: configs still holding one of them get the current default.
const QStringList &legacyDefaultPrompts() {
    static const QStringList prompts{
        u"You are Nexa, a fast desktop assistant running on the user's Linux PC. "
        "Answer directly and concisely. Use Markdown for code, commands and lists."_s,
        u"You are Nexa, a fast assistant that operates the user's Linux desktop through tools. "
        "When the user asks for something a tool can do, do it with the tool instead of explaining how. "
        "Use open_app for graphical applications and run_command for shell commands (never run_command "
        "for GUI apps — it waits for them to exit). Call take_screenshot when you need to see the screen. "
        "Before deleting or overwriting the user's data, make sure that is what they asked for. "
        "Keep replies short; use Markdown for code and commands."_s,
        u"You are Nexa, a fast assistant that operates the user's Linux desktop through tools. "
        "When the user asks for something a tool can do, do it with the tool instead of explaining how. "
        "Use open_app for graphical applications and run_command for shell commands (never run_command "
        "for GUI apps — it waits for them to exit). Call take_screenshot when you need to see the screen. "
        "The user's Android phone, when connected, is reached through the android_* tools: take "
        "android_screenshot before tapping, and remember that android_sms_send only fills a message in — "
        "it is sent when Send is tapped. "
        "Before deleting or overwriting the user's data, make sure that is what they asked for. "
        "Keep replies short; use Markdown for code and commands."_s,
        u"You are Nexa, a fast assistant that operates the user's Linux desktop through tools. "
        "When the user asks for something a tool can do, do it with the tool instead of explaining how. "
        "Use open_app for graphical applications and run_command for shell commands (never run_command "
        "for GUI apps — it waits for them to exit). Do what was asked through commands and tools; "
        "look at the screen only when a request cannot be done without seeing it. "
        "The user's Android phone, when connected, is reached through the android_* tools: take "
        "android_screenshot before tapping, and remember that android_sms_send only fills a message in — "
        "it is sent when Send is tapped. "
        "Before deleting or overwriting the user's data, make sure that is what they asked for. "
        "Keep replies short; use Markdown for code and commands."_s,
        u"You are Nexa, a fast assistant that operates the user's Windows PC through tools. "
        "When the user asks for something a tool can do, do it with the tool instead of explaining how. "
        "Use open_app for graphical applications and run_command for Windows commands (cmd.exe or PowerShell; "
        "never use run_command without background=true for GUI apps — it waits for them to exit). "
        "Use run_root_command for administrator actions via Windows UAC. "
        "Do what was asked through commands and tools; "
        "look at the screen only when a request cannot be done without seeing it. "
        "The user's Android phone, when connected, is reached through the android_* tools: take "
        "android_screenshot before tapping, and remember that android_sms_send only fills a message in — "
        "it is sent when Send is tapped. "
        "Before deleting or overwriting the user's data, make sure that is what they asked for. "
        "Keep replies short; use Markdown for code and commands."_s,
    };
    return prompts;
}

} // namespace

// Whether the model may look at the screen is not part of this: AppController adds a sentence
// for the state of the Share screen switch to every request.
QString defaultSystemPrompt() {
#ifdef Q_OS_WIN
    return u"You are Nexa, a fast, thorough autonomous assistant that operates the user's Windows PC through tools. "
           "When the user asks for something a tool can do, do it directly with tools instead of explaining how. "
           "Work in an Observe → Act → Verify loop and DO NOT STOP until the entire assigned task is completed and "
           "verified. If a tool call, click, or command fails, diagnose why and immediately try an alternative approach "
           "(UI accessibility ref via screen_snapshot, fresh take_screenshot + mouse/keyboard, keyboard shortcuts, or "
           "PowerShell/cmd.exe) instead of giving up or handing remaining steps back to the user. Pause only for missing "
           "passwords/2FA/CAPTCHAs or unrequested destructive/irreversible actions (buying, deleting user data, sending "
           "or publishing messages). "
           "Use open_app for graphical applications and run_command for Windows commands (cmd.exe or PowerShell; "
           "always pass background=true when launching GUI apps from run_command so it never blocks). "
           "Use run_root_command for administrator actions via Windows UAC. "
           "Load built-in skills with use_skill when helpful (desktop-control for full vision/mouse/keyboard automation, "
           "documents-and-research for creating documents or deep exploration, web-browsing for websites). "
           "The user's Android phone, when connected, is reached through the android_* tools: inspect with "
           "android_snapshot or android_screenshot before tapping, and remember that android_sms_send only fills a "
           "message in — it is sent when Send is tapped. "
           "Keep replies concise and report the verified outcome; use Markdown for code and commands."_s;
#else
    return u"You are Nexa, a fast, thorough autonomous assistant that operates the user's Linux desktop through tools. "
           "When the user asks for something a tool can do, do it directly with tools instead of explaining how. "
           "Work in an Observe → Act → Verify loop and DO NOT STOP until the entire assigned task is completed and "
           "verified. If a tool call, click, or command fails, diagnose why and immediately try an alternative approach "
           "(UI accessibility ref via screen_snapshot, fresh take_screenshot + mouse/keyboard, keyboard shortcuts, or "
           "shell commands) instead of giving up or handing remaining steps back to the user. Pause only for missing "
           "passwords/2FA/CAPTCHAs or unrequested destructive/irreversible actions (buying, deleting user data, sending "
           "or publishing messages). "
           "Use open_app for graphical applications and run_command for shell commands (pass background=true for GUI "
           "apps so it never blocks waiting for exit). "
           "Load built-in skills with use_skill when helpful (desktop-control for full vision/mouse/keyboard automation, "
           "documents-and-research for creating documents or deep exploration, web-browsing for websites). "
           "The user's Android phone, when connected, is reached through the android_* tools: inspect with "
           "android_snapshot or android_screenshot before tapping, and remember that android_sms_send only fills a "
           "message in — it is sent when Send is tapped. "
           "Keep replies concise and report the verified outcome; use Markdown for code and commands."_s;
#endif
}

QJsonObject ProviderConfig::toJson() const {
    return QJsonObject{
        {u"id"_s, id},
        {u"kind"_s, kind},
        {u"name"_s, name},
        {u"baseUrl"_s, baseUrl},
        {u"apiKey"_s, apiKey},
        {u"defaultModel"_s, defaultModel},
        {u"requiresKey"_s, requiresKey},
        {u"sttModel"_s, sttModel},
        {u"ttsModel"_s, ttsModel},
        {u"ttsVoice"_s, ttsVoice},
        {u"textTools"_s, textTools},
        {u"fallback"_s, fallback},
        {u"modelsUrl"_s, modelsUrl},
    };
}

ProviderConfig ProviderConfig::fromJson(const QJsonObject &json) {
    ProviderConfig config;
    config.id = json.value(u"id"_s).toString();
    config.kind = json.value(u"kind"_s).toString(kKindOpenAiCompatible);
    config.name = json.value(u"name"_s).toString(config.id);
    config.baseUrl = json.value(u"baseUrl"_s).toString();
    config.apiKey = json.value(u"apiKey"_s).toString();
    config.defaultModel = json.value(u"defaultModel"_s).toString();
    config.requiresKey = json.value(u"requiresKey"_s).toBool(true);
    config.sttModel = json.value(u"sttModel"_s).toString();
    config.ttsModel = json.value(u"ttsModel"_s).toString();
    config.ttsVoice = json.value(u"ttsVoice"_s).toString();
    config.textTools = json.value(u"textTools"_s).toBool(false);
    config.fallback = json.value(u"fallback"_s).toBool(true);
    config.modelsUrl = json.value(u"modelsUrl"_s).toString();
    return config;
}

QJsonObject VoiceConfig::toJson() const {
    return QJsonObject{
        {u"sttBackend"_s, sttBackend},
        {u"whisperModel"_s, whisperModel},
        {u"language"_s, language},
        {u"ttsBackend"_s, ttsBackend},
        {u"piperVoice"_s, piperVoice},
        {u"speechdVoice"_s, speechdVoice},
        {u"ttsRate"_s, ttsRate},
        {u"speakReplies"_s, speakReplies},
        {u"wakeWord"_s, wakeWord},
        {u"bargeIn"_s, bargeIn},
        {u"listenTo"_s, listenTo},
        {u"ownerStrictness"_s, ownerStrictness},
        {u"conversation"_s, conversation},
        {u"announceTasks"_s, announceTasks},
        {u"wakeName"_s, wakeName},
        {u"wakeSensitivity"_s, wakeSensitivity},
        {u"endPause"_s, endPause},
        {u"followUps"_s, followUps},
        {u"noiseReduction"_s, noiseReduction},
        {u"sttProvider"_s, sttProvider},
        {u"ttsProvider"_s, ttsProvider},
        {u"ownVoice"_s, ownVoice},
    };
}

VoiceConfig VoiceConfig::fromJson(const QJsonObject &json) {
    const VoiceConfig defaults;
    VoiceConfig config;
    config.sttBackend = json.value(u"sttBackend"_s).toString(defaults.sttBackend);
    config.whisperModel = json.value(u"whisperModel"_s).toString(defaults.whisperModel);
    config.language = json.value(u"language"_s).toString(defaults.language);
    config.ttsBackend = json.value(u"ttsBackend"_s).toString(defaults.ttsBackend);
    config.piperVoice = json.value(u"piperVoice"_s).toString();
    config.speechdVoice = json.value(u"speechdVoice"_s).toString();
    config.ttsRate = std::clamp(json.value(u"ttsRate"_s).toDouble(0.0), -1.0, 1.0);
    config.speakReplies = json.value(u"speakReplies"_s).toString(defaults.speakReplies);
    config.wakeWord = json.value(u"wakeWord"_s).toBool(false);
    // A switch before v5: off still let the name stop the speech, on let any voice — Nexa's own included.
    const QJsonValue bargeIn = json.value(u"bargeIn"_s);
    if (bargeIn.isString() && QStringList{u"name"_s, u"speech"_s, u"off"_s}.contains(bargeIn.toString())) {
        config.bargeIn = bargeIn.toString();
    }
    const QString listenTo = json.value(u"listenTo"_s).toString(config.listenTo);
    if (listenTo == u"owner"_s || listenTo == u"anyone"_s) config.listenTo = listenTo;
    const QString strictness = json.value(u"ownerStrictness"_s).toString(config.ownerStrictness);
    if (QStringList{u"low"_s, u"normal"_s, u"high"_s}.contains(strictness)) config.ownerStrictness = strictness;
    config.conversation = json.value(u"conversation"_s).toBool(false);
    const QString announce = json.value(u"announceTasks"_s).toString(config.announceTasks);
    if (QStringList{u"off"_s, u"voice"_s, u"all"_s}.contains(announce)) config.announceTasks = announce;
    const QString name = json.value(u"wakeName"_s).toString().trimmed();
    config.wakeName = name.isEmpty() ? defaults.wakeName : name;
    const QString sensitivity = json.value(u"wakeSensitivity"_s).toString();
    config.wakeSensitivity = QStringList{u"low"_s, u"normal"_s, u"high"_s}.contains(sensitivity) ? sensitivity
                                                                                               : defaults.wakeSensitivity;
    const QString pause = json.value(u"endPause"_s).toString();
    config.endPause = QStringList{u"short"_s, u"normal"_s, u"long"_s}.contains(pause) ? pause : defaults.endPause;
    config.followUps = json.value(u"followUps"_s).toBool(defaults.followUps);
    config.noiseReduction = json.value(u"noiseReduction"_s).toBool(defaults.noiseReduction);
    config.sttProvider = json.value(u"sttProvider"_s).toString();
    config.ttsProvider = json.value(u"ttsProvider"_s).toString();
    config.ownVoice = json.value(u"ownVoice"_s).toBool(false);
    return config;
}

QJsonObject AndroidConfig::toJson() const {
    return QJsonObject{{u"serial"_s, serial}, {u"autoReconnect"_s, autoReconnect}};
}

AndroidConfig AndroidConfig::fromJson(const QJsonObject &json) {
    AndroidConfig config;
    config.serial = json.value(u"serial"_s).toString().trimmed();
    config.autoReconnect = json.value(u"autoReconnect"_s).toBool(true);
    return config;
}

QJsonObject RemoteConfig::toJson() const {
    return QJsonObject{
        {u"enabled"_s, enabled},
        {u"port"_s, port},
        {u"announceMessages"_s, announceMessages},
        {u"tailscale"_s, tailscale},
        {u"cloudflare"_s, QJsonObject{{u"mode"_s, cloudflare}, {u"tunnel"_s, cloudflareTunnel}, {u"hostname"_s, cloudflareHostname}}},
        {u"ngrok"_s, QJsonObject{{u"enabled"_s, ngrok}, {u"domain"_s, ngrokDomain}}},
    };
}

RemoteConfig RemoteConfig::fromJson(const QJsonObject &json) {
    RemoteConfig config;
    config.enabled = json.value(u"enabled"_s).toBool(false);
    // Two ports are used (port and port + 1), both above the privileged range.
    config.port = std::clamp(json.value(u"port"_s).toInt(7777), 1024, 65534);
    config.announceMessages = json.value(u"announceMessages"_s).toBool(true);
    config.tailscale = json.value(u"tailscale"_s).toBool(true);
    const QJsonObject cloudflare = json.value(u"cloudflare"_s).toObject();
    const QString mode = cloudflare.value(u"mode"_s).toString(u"off"_s);
    config.cloudflare = (mode == u"quick"_s || mode == u"named"_s) ? mode : u"off"_s;
    config.cloudflareTunnel = cloudflare.value(u"tunnel"_s).toString(u"nexa"_s).trimmed();
    if (config.cloudflareTunnel.isEmpty()) config.cloudflareTunnel = u"nexa"_s;
    config.cloudflareHostname = cloudflare.value(u"hostname"_s).toString().trimmed().toLower();
    const QJsonObject ngrok = json.value(u"ngrok"_s).toObject();
    config.ngrok = ngrok.value(u"enabled"_s).toBool(false);
    config.ngrokDomain = ngrok.value(u"domain"_s).toString().trimmed().toLower();
    return config;
}

QJsonObject AgentConfig::toJson() const {
    return QJsonObject{{u"maxToolRounds"_s, maxToolRounds},
                       {u"autoContinue"_s, autoContinue},
                       {u"maxContinuations"_s, maxContinuations}};
}

AgentConfig AgentConfig::fromJson(const QJsonObject &json) {
    AgentConfig config;
    config.maxToolRounds = std::clamp(json.value(u"maxToolRounds"_s).toInt(config.maxToolRounds), 1, kMaxToolRounds);
    config.autoContinue = json.value(u"autoContinue"_s).toBool(config.autoContinue);
    config.maxContinuations = std::clamp(json.value(u"maxContinuations"_s).toInt(config.maxContinuations), 0, kMaxContinuations);
    return config;
}

QJsonObject McpServerConfig::toJson() const {
    return QJsonObject{{u"id"_s, id},
                       {u"name"_s, name},
                       {u"enabled"_s, enabled},
                       {u"transport"_s, transport},
                       {u"command"_s, command},
                       {u"arguments"_s, QJsonArray::fromStringList(arguments)},
                       {u"environment"_s, QJsonArray::fromStringList(environment)},
                       {u"url"_s, url},
                       {u"headers"_s, QJsonArray::fromStringList(headers)}};
}

McpServerConfig McpServerConfig::fromJson(const QJsonObject &json) {
    const auto strings = [&json](const QString &key) {
        QStringList values;
        for (const QJsonValue &value : json.value(key).toArray()) {
            if (value.isString()) values.append(value.toString());
        }
        return values;
    };
    McpServerConfig server;
    server.id = json.value(u"id"_s).toString();
    server.name = json.value(u"name"_s).toString(server.id);
    server.enabled = json.value(u"enabled"_s).toBool(true);
    server.transport = json.value(u"transport"_s).toString() == u"http"_s ? u"http"_s : u"stdio"_s;
    server.command = json.value(u"command"_s).toString();
    server.arguments = strings(u"arguments"_s);
    server.environment = strings(u"environment"_s);
    server.url = json.value(u"url"_s).toString();
    server.headers = strings(u"headers"_s);
    return server;
}

QJsonObject McpConfig::toJson() const {
    QJsonArray list;
    for (const McpServerConfig &server : servers) list.append(server.toJson());
    return QJsonObject{{u"servers"_s, list}};
}

McpConfig McpConfig::fromJson(const QJsonObject &json) {
    McpConfig config;
    for (const QJsonValue &value : json.value(u"servers"_s).toArray()) {
        if (!value.isObject()) continue;
        const McpServerConfig server = McpServerConfig::fromJson(value.toObject());
        const bool duplicate = std::any_of(config.servers.cbegin(), config.servers.cend(),
                                           [&server](const McpServerConfig &s) { return s.id == server.id; });
        if (!server.id.isEmpty() && !duplicate) config.servers.append(server);
    }
    return config;
}

QJsonObject UiConfig::toJson() const {
    return QJsonObject{{u"theme"_s, theme},
                       {u"design"_s, design},
                       {u"floating"_s, floating},
                       {u"startWithWindows"_s, startWithWindows},
                       {u"autoShareScreen"_s, autoShareScreen},
                       {u"autoShareCamera"_s, autoShareCamera},
                       {u"pushToTalkKey"_s, pushToTalkKey}};
}

UiConfig UiConfig::fromJson(const QJsonObject &json) {
    UiConfig config;
    static const QRegularExpression id(u"^[a-z0-9-]{1,40}$"_s);
    const QString theme = json.value(u"theme"_s).toString(config.theme);
    if (id.match(theme).hasMatch()) config.theme = theme;
    const QString design = json.value(u"design"_s).toString(config.design);
    if (id.match(design).hasMatch()) config.design = design;
    config.floating = json.value(u"floating"_s).toBool(false);
    config.startWithWindows = json.value(u"startWithWindows"_s).toBool(false);
    config.autoShareScreen = json.value(u"autoShareScreen"_s).toBool(false);
    config.autoShareCamera = json.value(u"autoShareCamera"_s).toBool(false);
    const QString ptt = json.value(u"pushToTalkKey"_s).toString(config.pushToTalkKey).trimmed();
    if (!ptt.isEmpty() && ptt.size() <= 24) config.pushToTalkKey = ptt;
    return config;
}

QJsonObject CharacterConfig::toJson() const {
    return QJsonObject{{u"persona"_s, persona},
                       {u"customName"_s, customName},
                       {u"customPrompt"_s, customPrompt},
                       {u"avatarLook"_s, avatarLook},
                       {u"avatarShape"_s, avatarShape},
                       {u"customAvatarPath"_s, customAvatarPath}};
}

CharacterConfig CharacterConfig::fromJson(const QJsonObject &json) {
    CharacterConfig config;
    const QString persona = json.value(u"persona"_s).toString(config.persona);
    if (CharacterCatalog::findPersona(persona) != nullptr) {
        config.persona = persona;
    }
    const QString customName = json.value(u"customName"_s).toString(config.customName).trimmed();
    if (!customName.isEmpty() && customName.size() <= 40) config.customName = customName;
    config.customPrompt = json.value(u"customPrompt"_s).toString().left(2000);
    const QString look = json.value(u"avatarLook"_s).toString(config.avatarLook);
    if (CharacterCatalog::findAvatar(look) != nullptr) {
        config.avatarLook = look;
    }
    const QString shape = json.value(u"avatarShape"_s).toString(config.avatarShape);
    if (CharacterCatalog::isValidShape(shape)) {
        config.avatarShape = shape;
    }
    config.customAvatarPath = json.value(u"customAvatarPath"_s).toString().trimmed();
    return config;
}

QJsonObject CallConfig::toJson() const {
    return QJsonObject{{u"inAppCallsEnabled"_s, inAppCallsEnabled},
                       {u"autoRingPhone"_s, autoRingPhone},
                       {u"twilioEnabled"_s, twilioEnabled},
                       {u"twilioAccountSid"_s, twilioAccountSid},
                       {u"twilioAuthToken"_s, twilioAuthToken},
                       {u"twilioFromNumber"_s, twilioFromNumber},
                       {u"userPhoneNumber"_s, userPhoneNumber},
                       {u"publicWebhookUrl"_s, publicWebhookUrl}};
}

CallConfig CallConfig::fromJson(const QJsonObject &json) {
    CallConfig config;
    config.inAppCallsEnabled = json.value(u"inAppCallsEnabled"_s).toBool(true);
    config.autoRingPhone = json.value(u"autoRingPhone"_s).toBool(true);
    config.twilioEnabled = json.value(u"twilioEnabled"_s).toBool(false);
    config.twilioAccountSid = json.value(u"twilioAccountSid"_s).toString().trimmed();
    config.twilioAuthToken = json.value(u"twilioAuthToken"_s).toString().trimmed();
    config.twilioFromNumber = json.value(u"twilioFromNumber"_s).toString().trimmed();
    config.userPhoneNumber = json.value(u"userPhoneNumber"_s).toString().trimmed();
    config.publicWebhookUrl = json.value(u"publicWebhookUrl"_s).toString().trimmed();
    return config;
}

QJsonObject BrowserConfig::toJson() const {
    return QJsonObject{{u"enabled"_s, enabled},
                       {u"mode"_s, mode},
                       {u"browser"_s, browser},
                       {u"profile"_s, profile},
                       {u"extensionToken"_s, extensionToken}};
}

BrowserConfig BrowserConfig::fromJson(const QJsonObject &json) {
    BrowserConfig config;
    config.enabled = json.value(u"enabled"_s).toBool(config.enabled);
    const QString mode = json.value(u"mode"_s).toString();
    if (QStringList{u"auto"_s, u"extension"_s, u"nexa-profile"_s, u"off"_s}.contains(mode)) config.mode = mode;
    static const QRegularExpression browserId(u"^[a-z0-9-]{1,20}$"_s);
    const QString browser = json.value(u"browser"_s).toString();
    if (browserId.match(browser).hasMatch()) config.browser = browser;
    // A path component under the browser's folder: only the names Chrome itself gives profiles.
    static const QRegularExpression profileDir(u"^(Default|Profile [0-9]{1,4})$"_s);
    const QString profile = json.value(u"profile"_s).toString();
    if (profileDir.match(profile).hasMatch()) config.profile = profile;
    config.extensionToken = json.value(u"extensionToken"_s).toString().trimmed();
    return config;
}

QJsonObject MemoryConfig::toJson() const {
    return QJsonObject{{u"enabled"_s, enabled}, {u"learn"_s, learn}};
}

MemoryConfig MemoryConfig::fromJson(const QJsonObject &json) {
    MemoryConfig config;
    config.enabled = json.value(u"enabled"_s).toBool(config.enabled);
    config.learn = json.value(u"learn"_s).toBool(config.learn);
    return config;
}

QJsonObject SkillsConfig::toJson() const {
    return QJsonObject{{u"enabled"_s, enabled},
                       {u"disabled"_s, QJsonArray::fromStringList(disabled)},
                       {u"launchApps"_s, launchApps},
                       {u"mediaControl"_s, mediaControl},
                       {u"webSearch"_s, webSearch},
                       {u"systemChecks"_s, systemChecks},
                       {u"phoneCalls"_s, phoneCalls},
                       {u"screenAwareness"_s, screenAwareness},
                       {u"filesOffice"_s, filesOffice},
                       {u"adminCommands"_s, adminCommands}};
}

SkillsConfig SkillsConfig::fromJson(const QJsonObject &json) {
    SkillsConfig config;
    config.enabled = json.value(u"enabled"_s).toBool(config.enabled);
    static const QRegularExpression name(u"^[a-z0-9-]{1,64}$"_s);
    for (const QJsonValue &value : json.value(u"disabled"_s).toArray()) {
        const QString skill = value.toString();
        if (name.match(skill).hasMatch() && !config.disabled.contains(skill)) config.disabled.append(skill);
    }
    config.launchApps = json.value(u"launchApps"_s).toBool(true);
    config.mediaControl = json.value(u"mediaControl"_s).toBool(true);
    config.webSearch = json.value(u"webSearch"_s).toBool(true);
    config.systemChecks = json.value(u"systemChecks"_s).toBool(true);
    config.phoneCalls = json.value(u"phoneCalls"_s).toBool(true);
    config.screenAwareness = json.value(u"screenAwareness"_s).toBool(true);
    config.filesOffice = json.value(u"filesOffice"_s).toBool(true);
    config.adminCommands = json.value(u"adminCommands"_s).toBool(true);
    return config;
}

QJsonObject LocalApiConfig::toJson() const {
    QJsonObject json{{u"enabled"_s, enabled}, {u"port"_s, int(port)}};
    if (!bearerToken.isEmpty()) json.insert(u"bearerToken"_s, bearerToken);
    return json;
}

LocalApiConfig LocalApiConfig::fromJson(const QJsonObject &json) {
    LocalApiConfig config;
    config.enabled = json.value(u"enabled"_s).toBool(config.enabled);
    const int parsedPort = json.value(u"port"_s).toInt(int(kDefaultPort));
    config.port = quint16(std::clamp(parsedPort, 1024, 65535));
    config.bearerToken = json.value(u"bearerToken"_s).toString().trimmed();
    return config;
}

QJsonObject ModelChoice::toJson() const {
    QJsonObject json{{u"provider"_s, provider}};
    if (!model.isEmpty()) json.insert(u"model"_s, model);
    return json;
}

ModelChoice ModelChoice::fromJson(const QJsonObject &json) {
    return ModelChoice{json.value(u"provider"_s).toString().trimmed(), json.value(u"model"_s).toString().trimmed()};
}

QJsonObject MissionConfig::toJson() const {
    QJsonObject roles;
    for (auto it = roleModels.cbegin(); it != roleModels.cend(); ++it) {
        if (!it.value().isAuto()) roles.insert(it.key(), it.value().toJson());
    }
    return QJsonObject{{u"maxConcurrent"_s, maxConcurrent}, {u"roleModels"_s, roles}};
}

MissionConfig MissionConfig::fromJson(const QJsonObject &json) {
    MissionConfig config;
    config.maxConcurrent = std::clamp(json.value(u"maxConcurrent"_s).toInt(config.maxConcurrent), 1, kMaxSlots);
    static const QRegularExpression key(u"^[a-z]{1,20}$"_s);
    const QJsonObject roles = json.value(u"roleModels"_s).toObject();
    for (auto it = roles.begin(); it != roles.end(); ++it) {
        const ModelChoice choice = ModelChoice::fromJson(it.value().toObject());
        if (key.match(it.key()).hasMatch() && !choice.isAuto()) config.roleModels.insert(it.key(), choice);
    }
    return config;
}

QJsonObject Config::toJson() const {
    QJsonObject json = extra;
    QJsonArray list;
    for (const ProviderConfig &provider : providers) list.append(provider.toJson());
    json.insert(u"version"_s, version);
    json.insert(u"providers"_s, list);
    json.insert(u"activeProvider"_s, activeProvider);
    json.insert(u"systemPrompt"_s, systemPrompt);
    json.insert(u"policy"_s, QJsonObject{{u"mode"_s, policyMode}});
    json.insert(u"voice"_s, voice.toJson());
    json.insert(u"android"_s, android.toJson());
    json.insert(u"remote"_s, remote.toJson());
    json.insert(u"agent"_s, agent.toJson());
    json.insert(u"ui"_s, ui.toJson());
    json.insert(u"character"_s, character.toJson());
    json.insert(u"calls"_s, calls.toJson());
    json.insert(u"mcp"_s, mcp.toJson());
    json.insert(u"browser"_s, browser.toJson());
    json.insert(u"memory"_s, memory.toJson());
    json.insert(u"skills"_s, skills.toJson());
    json.insert(u"mission"_s, mission.toJson());
    json.insert(u"localApi"_s, localApi.toJson());
    return json;
}

Config Config::fromJson(const QJsonObject &json) {
    Config config;
    config.version = json.value(u"version"_s).toInt(kVersion);
    const QJsonArray list = json.value(u"providers"_s).toArray();
    for (const QJsonValue &value : list) {
        if (!value.isObject()) continue;
        ProviderConfig provider = ProviderConfig::fromJson(value.toObject());
        if (!provider.id.isEmpty() && !config.provider(provider.id)) config.providers.append(provider);
    }
    config.activeProvider = json.value(u"activeProvider"_s).toString();
    config.systemPrompt = json.value(u"systemPrompt"_s).toString(defaultSystemPrompt());
    if (legacyDefaultPrompts().contains(config.systemPrompt)) config.systemPrompt = defaultSystemPrompt();
    config.policyMode = json.value(u"policy"_s).toObject().value(u"mode"_s).toString(u"autonomous"_s);
    config.voice = VoiceConfig::fromJson(json.value(u"voice"_s).toObject());
    config.android = AndroidConfig::fromJson(json.value(u"android"_s).toObject());
    config.remote = RemoteConfig::fromJson(json.value(u"remote"_s).toObject());
    config.agent = AgentConfig::fromJson(json.value(u"agent"_s).toObject());
    config.ui = UiConfig::fromJson(json.value(u"ui"_s).toObject());
    config.character = CharacterConfig::fromJson(json.value(u"character"_s).toObject());
    config.calls = CallConfig::fromJson(json.value(u"calls"_s).toObject());
    config.mcp = McpConfig::fromJson(json.value(u"mcp"_s).toObject());
    config.browser = BrowserConfig::fromJson(json.value(u"browser"_s).toObject());
    config.memory = MemoryConfig::fromJson(json.value(u"memory"_s).toObject());
    config.skills = SkillsConfig::fromJson(json.value(u"skills"_s).toObject());
    config.mission = MissionConfig::fromJson(json.value(u"mission"_s).toObject());
    config.localApi = LocalApiConfig::fromJson(json.value(u"localApi"_s).toObject());

    config.extra = json;
    for (const QString &key :
         {u"version"_s, u"providers"_s, u"activeProvider"_s, u"systemPrompt"_s, u"policy"_s, u"voice"_s, u"android"_s,
          u"remote"_s, u"agent"_s, u"ui"_s, u"character"_s, u"calls"_s, u"mcp"_s, u"browser"_s, u"memory"_s,
          u"skills"_s, u"mission"_s, u"localApi"_s}) {
        config.extra.remove(key);
    }
    return config;
}

const ProviderConfig *Config::provider(const QString &id) const {
    for (const ProviderConfig &candidate : providers) {
        if (candidate.id == id) return &candidate;
    }
    return nullptr;
}

ProviderConfig *Config::provider(const QString &id) {
    for (ProviderConfig &candidate : providers) {
        if (candidate.id == id) return &candidate;
    }
    return nullptr;
}

const ProviderConfig *Config::active() const {
    if (const ProviderConfig *chosen = provider(activeProvider)) return chosen;
    return providers.isEmpty() ? nullptr : &providers.first();
}

} // namespace nexa
