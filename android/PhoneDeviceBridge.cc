#include "PhoneDeviceBridge.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#ifdef Q_OS_ANDROID
#include <QCoreApplication>
#include <QJniEnvironment>
#include <QJniObject>
#endif

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

#ifdef Q_OS_ANDROID
PhoneActionResult parseBridgeReply(const QString &raw) {
    if (raw.startsWith(u"OK:"_s)) {
        return {true, raw.mid(3).trimmed()};
    }
    if (raw.startsWith(u"ERR:"_s)) {
        return {false, raw.mid(4).trimmed()};
    }
    if (raw.trimmed().isEmpty()) {
        return {false, u"Android bridge returned an empty response."_s};
    }
    return {true, raw.trimmed()};
}

constexpr const char *kBridgeClass = "org/nexa/phone/NexaAndroidBridge";
constexpr const char *kA11yClass = "org/nexa/phone/NexaAccessibilityService";

QJniObject androidContext() {
    return QNativeInterface::QAndroidApplication::context();
}

QString takeJniString(const QJniObject &obj) {
    QJniEnvironment env;
    if (env.checkAndClearExceptions() || !obj.isValid()) return {};
    return obj.toString();
}
#endif

} // namespace

bool AndroidPhoneDeviceBridge::isAvailable() const {
#ifdef Q_OS_ANDROID
    return androidContext().isValid();
#else
    return false;
#endif
}

bool AndroidPhoneDeviceBridge::isAccessibilityEnabled() const {
#ifdef Q_OS_ANDROID
    QJniEnvironment env;
    const jboolean ok = QJniObject::callStaticMethod<jboolean>(kBridgeClass, "isAccessibilityEnabled", "()Z");
    if (env.checkAndClearExceptions()) return false;
    return ok == JNI_TRUE;
#else
    return false;
#endif
}

bool AndroidPhoneDeviceBridge::isSpeechRecognitionAvailable() const {
#ifdef Q_OS_ANDROID
    const QJniObject ctx = androidContext();
    if (!ctx.isValid()) return false;
    QJniEnvironment env;
    const jboolean ok = QJniObject::callStaticMethod<jboolean>(
        kBridgeClass, "isSpeechRecognitionAvailable", "(Landroid/content/Context;)Z", ctx.object());
    if (env.checkAndClearExceptions()) return false;
    return ok == JNI_TRUE;
#else
    return false;
#endif
}

bool AndroidPhoneDeviceBridge::hasApp(const QString &query) const {
#ifdef Q_OS_ANDROID
    const QJniObject ctx = androidContext();
    if (!ctx.isValid()) return false;
    QJniEnvironment env;
    const jboolean ok = QJniObject::callStaticMethod<jboolean>(
        kBridgeClass, "hasMatchingApp", "(Landroid/content/Context;Ljava/lang/String;)Z",
        ctx.object(), QJniObject::fromString(query).object<jstring>());
    if (env.checkAndClearExceptions()) return false;
    return ok == JNI_TRUE;
#else
    Q_UNUSED(query);
    return false;
#endif
}

void AndroidPhoneDeviceBridge::syncAssistantConfig(const QString &baseUrl, const QString &apiKey,
                                                   const QString &model, bool speakReplies) {
#ifdef Q_OS_ANDROID
    const QJniObject ctx = androidContext();
    if (!ctx.isValid()) return;
    QJniEnvironment env;
    QJniObject::callStaticMethod<void>(
        kBridgeClass, "syncAssistantConfig",
        "(Landroid/content/Context;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Z)V",
        ctx.object(), QJniObject::fromString(baseUrl).object<jstring>(),
        QJniObject::fromString(apiKey).object<jstring>(), QJniObject::fromString(model).object<jstring>(),
        jboolean(speakReplies ? JNI_TRUE : JNI_FALSE));
    env.checkAndClearExceptions();
#else
    Q_UNUSED(baseUrl);
    Q_UNUSED(apiKey);
    Q_UNUSED(model);
    Q_UNUSED(speakReplies);
#endif
}

PhoneActionResult AndroidPhoneDeviceBridge::openApp(const QString &query) {
#ifdef Q_OS_ANDROID
    const QJniObject ctx = androidContext();
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kBridgeClass, "openApp", "(Landroid/content/Context;Ljava/lang/String;)Ljava/lang/String;",
        ctx.object(), QJniObject::fromString(query).object<jstring>());
    return parseBridgeReply(takeJniString(res));
#else
    Q_UNUSED(query);
    return {false, u"On-device Android control is only available on Android."_s};
#endif
}

PhoneActionResult AndroidPhoneDeviceBridge::listApps(const QString &filter) {
#ifdef Q_OS_ANDROID
    const QJniObject ctx = androidContext();
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kBridgeClass, "listApps", "(Landroid/content/Context;Ljava/lang/String;)Ljava/lang/String;",
        ctx.object(), QJniObject::fromString(filter).object<jstring>());
    return parseBridgeReply(takeJniString(res));
#else
    Q_UNUSED(filter);
    return {false, u"On-device Android control is only available on Android."_s};
#endif
}

PhoneActionResult AndroidPhoneDeviceBridge::placeCall(const QString &number, bool direct) {
#ifdef Q_OS_ANDROID
    const QJniObject ctx = androidContext();
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kBridgeClass, "placeCall", "(Landroid/content/Context;Ljava/lang/String;Z)Ljava/lang/String;",
        ctx.object(), QJniObject::fromString(number).object<jstring>(), jboolean(direct ? JNI_TRUE : JNI_FALSE));
    return parseBridgeReply(takeJniString(res));
#else
    Q_UNUSED(number);
    Q_UNUSED(direct);
    return {false, u"On-device Android control is only available on Android."_s};
#endif
}

PhoneActionResult AndroidPhoneDeviceBridge::sendMessage(const QString &app, const QString &to, const QString &body) {
#ifdef Q_OS_ANDROID
    const QJniObject ctx = androidContext();
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kBridgeClass, "sendMessage",
        "(Landroid/content/Context;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;",
        ctx.object(), QJniObject::fromString(app).object<jstring>(),
        QJniObject::fromString(to).object<jstring>(), QJniObject::fromString(body).object<jstring>());
    return parseBridgeReply(takeJniString(res));
#else
    Q_UNUSED(app);
    Q_UNUSED(to);
    Q_UNUSED(body);
    return {false, u"On-device Android control is only available on Android."_s};
#endif
}

PhoneActionResult AndroidPhoneDeviceBridge::setFlashlight(bool on) {
#ifdef Q_OS_ANDROID
    const QJniObject ctx = androidContext();
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kBridgeClass, "setFlashlight", "(Landroid/content/Context;Z)Ljava/lang/String;",
        ctx.object(), jboolean(on ? JNI_TRUE : JNI_FALSE));
    return parseBridgeReply(takeJniString(res));
#else
    Q_UNUSED(on);
    return {false, u"On-device Android control is only available on Android."_s};
#endif
}

PhoneActionResult AndroidPhoneDeviceBridge::setVolume(const QString &stream, int percent, int deltaDir, int muteMode) {
#ifdef Q_OS_ANDROID
    const QJniObject ctx = androidContext();
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kBridgeClass, "setVolume", "(Landroid/content/Context;Ljava/lang/String;III)Ljava/lang/String;",
        ctx.object(), QJniObject::fromString(stream).object<jstring>(), jint(percent), jint(deltaDir), jint(muteMode));
    return parseBridgeReply(takeJniString(res));
#else
    Q_UNUSED(stream);
    Q_UNUSED(percent);
    Q_UNUSED(deltaDir);
    Q_UNUSED(muteMode);
    return {false, u"On-device Android control is only available on Android."_s};
#endif
}

PhoneActionResult AndroidPhoneDeviceBridge::mediaControl(const QString &action) {
#ifdef Q_OS_ANDROID
    const QJniObject ctx = androidContext();
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kBridgeClass, "mediaControl", "(Landroid/content/Context;Ljava/lang/String;)Ljava/lang/String;",
        ctx.object(), QJniObject::fromString(action).object<jstring>());
    return parseBridgeReply(takeJniString(res));
#else
    Q_UNUSED(action);
    return {false, u"On-device Android control is only available on Android."_s};
#endif
}

PhoneActionResult AndroidPhoneDeviceBridge::openSettings(const QString &section) {
#ifdef Q_OS_ANDROID
    const QJniObject ctx = androidContext();
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kBridgeClass, "openSettings", "(Landroid/content/Context;Ljava/lang/String;)Ljava/lang/String;",
        ctx.object(), QJniObject::fromString(section).object<jstring>());
    return parseBridgeReply(takeJniString(res));
#else
    Q_UNUSED(section);
    return {false, u"On-device Android control is only available on Android."_s};
#endif
}

PhoneActionResult AndroidPhoneDeviceBridge::openUrl(const QString &urlOrQuery) {
#ifdef Q_OS_ANDROID
    const QJniObject ctx = androidContext();
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kBridgeClass, "openUrl", "(Landroid/content/Context;Ljava/lang/String;)Ljava/lang/String;",
        ctx.object(), QJniObject::fromString(urlOrQuery).object<jstring>());
    return parseBridgeReply(takeJniString(res));
#else
    Q_UNUSED(urlOrQuery);
    return {false, u"On-device Android control is only available on Android."_s};
#endif
}

PhoneActionResult AndroidPhoneDeviceBridge::setAlarmOrTimer(const QString &kind, int hour, int minute, int seconds,
                                                            const QString &message) {
#ifdef Q_OS_ANDROID
    const QJniObject ctx = androidContext();
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kBridgeClass, "setAlarmOrTimer",
        "(Landroid/content/Context;Ljava/lang/String;IIILjava/lang/String;)Ljava/lang/String;",
        ctx.object(), QJniObject::fromString(kind).object<jstring>(), jint(hour), jint(minute), jint(seconds),
        QJniObject::fromString(message).object<jstring>());
    return parseBridgeReply(takeJniString(res));
#else
    Q_UNUSED(kind);
    Q_UNUSED(hour);
    Q_UNUSED(minute);
    Q_UNUSED(seconds);
    Q_UNUSED(message);
    return {false, u"On-device Android control is only available on Android."_s};
#endif
}

PhoneActionResult AndroidPhoneDeviceBridge::deviceStatus() {
#ifdef Q_OS_ANDROID
    const QJniObject ctx = androidContext();
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kBridgeClass, "deviceStatus", "(Landroid/content/Context;)Ljava/lang/String;", ctx.object());
    return parseBridgeReply(takeJniString(res));
#else
    return {false, u"On-device Android control is only available on Android."_s};
#endif
}

PhoneActionResult AndroidPhoneDeviceBridge::captureCameraPhoto(const QString &facing) {
#ifdef Q_OS_ANDROID
    const QJniObject ctx = androidContext();
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kBridgeClass, "captureCameraJpegBase64", "(Landroid/content/Context;Ljava/lang/String;)Ljava/lang/String;",
        ctx.object(), QJniObject::fromString(facing).object<jstring>());
    const QString raw = takeJniString(res);
    if (raw.startsWith(u"OK_B64:"_s)) {
        return {true, raw.mid(7)};
    }
    return parseBridgeReply(raw);
#else
    Q_UNUSED(facing);
    return {false, u"Phone camera capture is only available on Android."_s};
#endif
}

void AndroidPhoneDeviceBridge::syncPcRelayState(bool pcOnline, bool proEntitled, const QString &proPlan) {
#ifdef Q_OS_ANDROID
    QJniEnvironment env;
    QJniObject::callStaticMethod<void>(
        kBridgeClass, "setPcRelayState", "(ZZLjava/lang/String;)V",
        jboolean(pcOnline ? JNI_TRUE : JNI_FALSE), jboolean(proEntitled ? JNI_TRUE : JNI_FALSE),
        QJniObject::fromString(proPlan).object<jstring>());
    env.checkAndClearExceptions();
#else
    Q_UNUSED(pcOnline);
    Q_UNUSED(proEntitled);
    Q_UNUSED(proPlan);
#endif
}

void AndroidPhoneDeviceBridge::pushOverlayPcReply(const QString &status, const QString &text, bool done) {
#ifdef Q_OS_ANDROID
    QJniEnvironment env;
    QJniObject::callStaticMethod<void>(
        kBridgeClass, "pushOverlayPcUpdate", "(Ljava/lang/String;Ljava/lang/String;Z)V",
        QJniObject::fromString(status).object<jstring>(), QJniObject::fromString(text).object<jstring>(),
        jboolean(done ? JNI_TRUE : JNI_FALSE));
    env.checkAndClearExceptions();
#else
    Q_UNUSED(status);
    Q_UNUSED(text);
    Q_UNUSED(done);
#endif
}

PhoneActionResult AndroidPhoneDeviceBridge::uiSnapshot() {
#ifdef Q_OS_ANDROID
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kA11yClass, "snapshotScreen", "()Ljava/lang/String;");
    return parseBridgeReply(takeJniString(res));
#else
    return {false, u"Android Accessibility screen control is only available on Android."_s};
#endif
}

PhoneActionResult AndroidPhoneDeviceBridge::uiTap(const QString &target, int x, int y) {
#ifdef Q_OS_ANDROID
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kA11yClass, "tapTarget", "(Ljava/lang/String;II)Ljava/lang/String;",
        QJniObject::fromString(target).object<jstring>(), jint(x), jint(y));
    return parseBridgeReply(takeJniString(res));
#else
    Q_UNUSED(target);
    Q_UNUSED(x);
    Q_UNUSED(y);
    return {false, u"Android Accessibility screen control is only available on Android."_s};
#endif
}

PhoneActionResult AndroidPhoneDeviceBridge::uiType(const QString &target, const QString &text, bool submit) {
#ifdef Q_OS_ANDROID
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kA11yClass, "typeText", "(Ljava/lang/String;Ljava/lang/String;Z)Ljava/lang/String;",
        QJniObject::fromString(target).object<jstring>(), QJniObject::fromString(text).object<jstring>(),
        jboolean(submit ? JNI_TRUE : JNI_FALSE));
    return parseBridgeReply(takeJniString(res));
#else
    Q_UNUSED(target);
    Q_UNUSED(text);
    Q_UNUSED(submit);
    return {false, u"Android Accessibility screen control is only available on Android."_s};
#endif
}

PhoneActionResult AndroidPhoneDeviceBridge::uiScroll(const QString &direction) {
#ifdef Q_OS_ANDROID
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kA11yClass, "scrollScreen", "(Ljava/lang/String;)Ljava/lang/String;",
        QJniObject::fromString(direction).object<jstring>());
    return parseBridgeReply(takeJniString(res));
#else
    Q_UNUSED(direction);
    return {false, u"Android Accessibility screen control is only available on Android."_s};
#endif
}

PhoneActionResult AndroidPhoneDeviceBridge::globalAction(const QString &action) {
#ifdef Q_OS_ANDROID
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kA11yClass, "performGlobal", "(Ljava/lang/String;)Ljava/lang/String;",
        QJniObject::fromString(action).object<jstring>());
    return parseBridgeReply(takeJniString(res));
#else
    Q_UNUSED(action);
    return {false, u"Android Accessibility screen control is only available on Android."_s};
#endif
}

PhoneActionResult AndroidPhoneDeviceBridge::startSpeechRecognition(const QString &languageTag) {
#ifdef Q_OS_ANDROID
    const QJniObject ctx = androidContext();
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kBridgeClass, "startSpeechRecognition", "(Landroid/content/Context;Ljava/lang/String;)Ljava/lang/String;",
        ctx.object(), QJniObject::fromString(languageTag).object<jstring>());
    return parseBridgeReply(takeJniString(res));
#else
    Q_UNUSED(languageTag);
    return {false, u"Native Android speech recognition is only available on Android."_s};
#endif
}

void AndroidPhoneDeviceBridge::stopSpeechRecognition() {
#ifdef Q_OS_ANDROID
    const QJniObject ctx = androidContext();
    if (!ctx.isValid()) return;
    QJniEnvironment env;
    QJniObject::callStaticMethod<void>(kBridgeClass, "stopSpeechRecognition", "(Landroid/content/Context;)V",
                                       ctx.object());
    env.checkAndClearExceptions();
#endif
}

void AndroidPhoneDeviceBridge::speak(const QString &text) {
#ifdef Q_OS_ANDROID
    const QJniObject ctx = androidContext();
    if (!ctx.isValid()) return;
    QJniEnvironment env;
    QJniObject::callStaticMethod<void>(kBridgeClass, "speakText",
                                       "(Landroid/content/Context;Ljava/lang/String;)V",
                                       ctx.object(), QJniObject::fromString(text).object<jstring>());
    env.checkAndClearExceptions();
#else
    Q_UNUSED(text);
#endif
}

void AndroidPhoneDeviceBridge::stopSpeaking() {
#ifdef Q_OS_ANDROID
    QJniEnvironment env;
    QJniObject::callStaticMethod<void>(kBridgeClass, "stopSpeaking", "()V");
    env.checkAndClearExceptions();
#endif
}

bool AndroidPhoneDeviceBridge::isSpeaking() const {
#ifdef Q_OS_ANDROID
    QJniEnvironment env;
    const jboolean speaking = QJniObject::callStaticMethod<jboolean>(kBridgeClass, "isSpeaking", "()Z");
    if (env.checkAndClearExceptions()) return false;
    return speaking == JNI_TRUE;
#else
    return false;
#endif
}

QList<PhoneBridgeEvent> AndroidPhoneDeviceBridge::pollEvents() {
    QList<PhoneBridgeEvent> events;
#ifdef Q_OS_ANDROID
    const QJniObject raw = QJniObject::callStaticObjectMethod(
        kBridgeClass, "consumePendingEventsJson", "()Ljava/lang/String;");
    const QString json = takeJniString(raw);
    if (json.isEmpty() || json == u"[]"_s) return events;
    const QJsonDocument doc = QJsonDocument::fromJson(json.toUtf8());
    for (const QJsonValue &val : doc.array()) {
        if (!val.isObject()) continue;
        const QJsonObject o = val.toObject();
        PhoneBridgeEvent ev;
        ev.type = o.value(u"type"_s).toString();
        ev.text = o.value(u"text"_s).toString();
        if (ev.text.isEmpty()) ev.text = o.value(u"query"_s).toString();
        ev.address = o.value(u"address"_s).toString();
        ev.code = o.value(u"code"_s).toString();
        ev.name = o.value(u"name"_s).toString();
        ev.level = o.value(u"level"_s).toDouble(0.0);
        if (!ev.type.isEmpty()) events.append(ev);
    }
#endif
    return events;
}

} // namespace nexa
