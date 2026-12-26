#include "PhoneDeviceBridge.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QPointer>

#ifdef Q_OS_ANDROID
#include <QJniEnvironment>
#include <QJniObject>
#include <iterator>
#include <mutex>
#endif

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

#ifdef Q_OS_ANDROID

constexpr const char *kBridgeClass = "org/nexa/phone/NexaNativeBridge";
constexpr const char *kControllerClass = "org/nexa/phone/NexaDeviceController";
constexpr const char *kAccessibilityClass = "org/nexa/phone/NexaAccessibilityService";

std::mutex gBridgeMutex;
QPointer<PhoneDeviceBridge> gBridgeInstance;

template <typename Fn>
void *jniFnPtr(Fn fn) {
    // cppcheck-suppress [invalidPointerCast,castFunctionPointer]
    return reinterpret_cast<void *>(fn);
}

QString fromJString(JNIEnv *env, jstring str) {
    if (!env || !str) return {};
    const char *utf = env->GetStringUTFChars(str, nullptr);
    if (!utf) return {};
    const QString out = QString::fromUtf8(utf);
    env->ReleaseStringUTFChars(str, utf);
    return out;
}

void JNICALL jniOnVoiceCommand(JNIEnv *env, jclass, jstring command, jboolean fromBackground) {
    const QString cmd = fromJString(env, command);
    QPointer<PhoneDeviceBridge> target;
    {
        std::lock_guard<std::mutex> lock(gBridgeMutex);
        target = gBridgeInstance;
    }
    if (target) target->postVoiceCommand(cmd, fromBackground == JNI_TRUE);
}

void JNICALL jniOnAssistWake(JNIEnv *env, jclass, jstring mode, jboolean autoListen) {
    const QString m = fromJString(env, mode);
    QPointer<PhoneDeviceBridge> target;
    {
        std::lock_guard<std::mutex> lock(gBridgeMutex);
        target = gBridgeInstance;
    }
    if (target) target->postAssistWake(m, autoListen == JNI_TRUE);
}

void JNICALL jniOnWakeStateChanged(JNIEnv *, jclass, jboolean, jboolean, jstring) {
    QPointer<PhoneDeviceBridge> target;
    {
        std::lock_guard<std::mutex> lock(gBridgeMutex);
        target = gBridgeInstance;
    }
    if (target) target->postStatusChanged();
}

void JNICALL jniOnAccessibilityStateChanged(JNIEnv *, jclass, jboolean) {
    QPointer<PhoneDeviceBridge> target;
    {
        std::lock_guard<std::mutex> lock(gBridgeMutex);
        target = gBridgeInstance;
    }
    if (target) target->postStatusChanged();
}

Result<QString> parseJavaEnvelope(const QJniObject &obj, const QString &fallbackError) {
    QJniEnvironment env;
    if (env.checkAndClearExceptions()) {
        return Error{ErrorCode::Unknown, fallbackError};
    }
    if (!obj.isValid()) {
        return Error{ErrorCode::Unknown, fallbackError};
    }
    const QString raw = obj.toString();
    if (raw.isEmpty()) {
        return Error{ErrorCode::Unknown, fallbackError};
    }
    const QJsonDocument doc = QJsonDocument::fromJson(raw.toUtf8());
    if (!doc.isObject()) return raw;
    const QJsonObject json = doc.object();
    if (!json.contains(u"ok"_s)) return raw;
    if (json.value(u"ok"_s).toBool()) {
        const QString msg = json.value(u"message"_s).toString();
        return msg.isEmpty() ? raw : msg;
    }
    const QString err = json.value(u"error"_s).toString();
    return Error{ErrorCode::Unknown, err.isEmpty() ? fallbackError : err};
}

#else

Result<QString> desktopUnavailable() {
    return Error{ErrorCode::NotSupported, u"Android device control is only available on Android devices."_s};
}

#endif

} // namespace

PhoneDeviceBridge::PhoneDeviceBridge(QObject *parent) : QObject(parent) {}

PhoneDeviceBridge::~PhoneDeviceBridge() {
#ifdef Q_OS_ANDROID
    if (nativeInstalled_) {
        QJniObject::callStaticMethod<void>(kBridgeClass, "markNativeStopped", "()V");
        QJniEnvironment env;
        env.checkAndClearExceptions();
    }
    std::lock_guard<std::mutex> lock(gBridgeMutex);
    if (gBridgeInstance == this) gBridgeInstance.clear();
#endif
}

void PhoneDeviceBridge::installNativeBridge() {
    if (nativeInstalled_) return;
    nativeInstalled_ = true;
#ifdef Q_OS_ANDROID
    {
        std::lock_guard<std::mutex> lock(gBridgeMutex);
        gBridgeInstance = this;
    }
    static const JNINativeMethod kMethods[] = {
        {"nativeOnVoiceCommand", "(Ljava/lang/String;Z)V", jniFnPtr(&jniOnVoiceCommand)},
        {"nativeOnAssistWake", "(Ljava/lang/String;Z)V", jniFnPtr(&jniOnAssistWake)},
        {"nativeOnWakeStateChanged", "(ZZLjava/lang/String;)V", jniFnPtr(&jniOnWakeStateChanged)},
        {"nativeOnAccessibilityStateChanged", "(Z)V", jniFnPtr(&jniOnAccessibilityStateChanged)},
    };
    QJniEnvironment env;
    env.registerNativeMethods(kBridgeClass, kMethods, int(std::size(kMethods)));
    env.checkAndClearExceptions();
    QJniObject::callStaticMethod<void>(kBridgeClass, "markNativeReady", "()V");
    env.checkAndClearExceptions();
#endif
}

bool PhoneDeviceBridge::isDeviceControlAvailable() const {
#ifdef Q_OS_ANDROID
    return true;
#else
    return false;
#endif
}

Result<QString> PhoneDeviceBridge::screenSnapshot() {
#ifdef Q_OS_ANDROID
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kAccessibilityClass, "captureScreenSnapshotJson", "()Ljava/lang/String;");
    return parseJavaEnvelope(res, u"Accessibility Service is not enabled or could not read the active screen."_s);
#else
    return desktopUnavailable();
#endif
}

Result<QString> PhoneDeviceBridge::tap(int x, int y, const QString &ref, const QString &text, bool longPress) {
#ifdef Q_OS_ANDROID
    const QJniObject jRef = QJniObject::fromString(ref);
    const QJniObject jText = QJniObject::fromString(text);
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kAccessibilityClass, "performTap", "(IILjava/lang/String;Ljava/lang/String;Z)Ljava/lang/String;",
        jint(x), jint(y), jRef.object<jstring>(), jText.object<jstring>(), jboolean(longPress ? JNI_TRUE : JNI_FALSE));
    return parseJavaEnvelope(res, u"Could not perform tap gesture on Android."_s);
#else
    Q_UNUSED(x);
    Q_UNUSED(y);
    Q_UNUSED(ref);
    Q_UNUSED(text);
    Q_UNUSED(longPress);
    return desktopUnavailable();
#endif
}

Result<QString> PhoneDeviceBridge::swipe(const QString &direction, int x1, int y1, int x2, int y2, int durationMs) {
#ifdef Q_OS_ANDROID
    const QJniObject jDir = QJniObject::fromString(direction);
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kAccessibilityClass, "performSwipe", "(Ljava/lang/String;IIIII)Ljava/lang/String;",
        jDir.object<jstring>(), jint(x1), jint(y1), jint(x2), jint(y2), jint(durationMs));
    return parseJavaEnvelope(res, u"Could not perform swipe gesture on Android."_s);
#else
    Q_UNUSED(direction);
    Q_UNUSED(x1);
    Q_UNUSED(y1);
    Q_UNUSED(x2);
    Q_UNUSED(y2);
    Q_UNUSED(durationMs);
    return desktopUnavailable();
#endif
}

Result<QString> PhoneDeviceBridge::typeText(const QString &text, const QString &ref, bool pressEnter) {
#ifdef Q_OS_ANDROID
    const QJniObject jText = QJniObject::fromString(text);
    const QJniObject jRef = QJniObject::fromString(ref);
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kAccessibilityClass, "performTypeText", "(Ljava/lang/String;Ljava/lang/String;Z)Ljava/lang/String;",
        jText.object<jstring>(), jRef.object<jstring>(), jboolean(pressEnter ? JNI_TRUE : JNI_FALSE));
    return parseJavaEnvelope(res, u"Could not type text on Android."_s);
#else
    Q_UNUSED(text);
    Q_UNUSED(ref);
    Q_UNUSED(pressEnter);
    return desktopUnavailable();
#endif
}

Result<QString> PhoneDeviceBridge::globalAction(const QString &action) {
#ifdef Q_OS_ANDROID
    const QJniObject jAction = QJniObject::fromString(action);
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kAccessibilityClass, "performGlobalActionByName", "(Ljava/lang/String;)Ljava/lang/String;",
        jAction.object<jstring>());
    return parseJavaEnvelope(res, u"Could not perform Android global action."_s);
#else
    Q_UNUSED(action);
    return desktopUnavailable();
#endif
}

Result<QByteArray> PhoneDeviceBridge::takeScreenshot() {
#ifdef Q_OS_ANDROID
    const QJniObject arrObj = QJniObject::callStaticObjectMethod(
        kAccessibilityClass, "takeScreenshotJpeg", "(II)[B", jint(720), jint(72));
    QJniEnvironment env;
    if (env.checkAndClearExceptions() || !arrObj.isValid()) {
        return Error{ErrorCode::Unknown,
                     u"Could not capture Android screenshot (requires Accessibility Service on Android 11+)."_s};
    }
    auto *jarr = static_cast<jbyteArray>(arrObj.object());
    if (!jarr) {
        return Error{ErrorCode::Unknown, u"Android screenshot returned null buffer."_s};
    }
    const jsize len = env->GetArrayLength(jarr);
    if (len <= 0) {
        return Error{ErrorCode::Unknown, u"Android screenshot returned empty image."_s};
    }
    QByteArray out(int(len), Qt::Uninitialized);
    env->GetByteArrayRegion(jarr, 0, len, reinterpret_cast<jbyte *>(out.data()));
    if (env.checkAndClearExceptions()) {
        return Error{ErrorCode::Unknown, u"Failed reading Android screenshot bytes."_s};
    }
    return out;
#else
    return Error{ErrorCode::NotSupported, u"Android screenshot capture is only available on Android devices."_s};
#endif
}

Result<QString> PhoneDeviceBridge::openApp(const QString &query) {
#ifdef Q_OS_ANDROID
    const QJniObject jQuery = QJniObject::fromString(query);
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kControllerClass, "openApp", "(Ljava/lang/String;)Ljava/lang/String;", jQuery.object<jstring>());
    return parseJavaEnvelope(res, u"Could not launch Android app."_s);
#else
    Q_UNUSED(query);
    return desktopUnavailable();
#endif
}

Result<QString> PhoneDeviceBridge::listApps() {
#ifdef Q_OS_ANDROID
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kControllerClass, "listInstalledAppsJson", "()Ljava/lang/String;");
    return parseJavaEnvelope(res, u"Could not list installed Android apps."_s);
#else
    return desktopUnavailable();
#endif
}

Result<QString> PhoneDeviceBridge::openUrl(const QString &urlOrQuery) {
#ifdef Q_OS_ANDROID
    const QJniObject jUrl = QJniObject::fromString(urlOrQuery);
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kControllerClass, "openUrl", "(Ljava/lang/String;)Ljava/lang/String;", jUrl.object<jstring>());
    return parseJavaEnvelope(res, u"Could not open URL on Android."_s);
#else
    Q_UNUSED(urlOrQuery);
    return desktopUnavailable();
#endif
}

Result<QString> PhoneDeviceBridge::call(const QString &target) {
#ifdef Q_OS_ANDROID
    const QJniObject jTarget = QJniObject::fromString(target);
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kControllerClass, "makeCall", "(Ljava/lang/String;)Ljava/lang/String;", jTarget.object<jstring>());
    return parseJavaEnvelope(res, u"Could not start phone call."_s);
#else
    Q_UNUSED(target);
    return desktopUnavailable();
#endif
}

Result<QString> PhoneDeviceBridge::sendSms(const QString &recipient, const QString &message, const QString &via) {
#ifdef Q_OS_ANDROID
    const QJniObject jRecip = QJniObject::fromString(recipient);
    const QJniObject jMsg = QJniObject::fromString(message);
    const QJniObject jVia = QJniObject::fromString(via);
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kControllerClass, "sendSms", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;",
        jRecip.object<jstring>(), jMsg.object<jstring>(), jVia.object<jstring>());
    return parseJavaEnvelope(res, u"Could not compose message on Android."_s);
#else
    Q_UNUSED(recipient);
    Q_UNUSED(message);
    Q_UNUSED(via);
    return desktopUnavailable();
#endif
}

Result<QString> PhoneDeviceBridge::controlVolume(const QString &stream, const QString &action, int levelPercent) {
#ifdef Q_OS_ANDROID
    const QJniObject jStream = QJniObject::fromString(stream);
    const QJniObject jAction = QJniObject::fromString(action);
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kControllerClass, "controlVolume", "(Ljava/lang/String;Ljava/lang/String;I)Ljava/lang/String;",
        jStream.object<jstring>(), jAction.object<jstring>(), jint(levelPercent));
    return parseJavaEnvelope(res, u"Could not adjust Android volume."_s);
#else
    Q_UNUSED(stream);
    Q_UNUSED(action);
    Q_UNUSED(levelPercent);
    return desktopUnavailable();
#endif
}

Result<QString> PhoneDeviceBridge::controlMedia(const QString &action) {
#ifdef Q_OS_ANDROID
    const QJniObject jAction = QJniObject::fromString(action);
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kControllerClass, "controlMedia", "(Ljava/lang/String;)Ljava/lang/String;", jAction.object<jstring>());
    return parseJavaEnvelope(res, u"Could not control Android media playback."_s);
#else
    Q_UNUSED(action);
    return desktopUnavailable();
#endif
}

Result<QString> PhoneDeviceBridge::setFlashlight(const QString &mode) {
#ifdef Q_OS_ANDROID
    const QJniObject jMode = QJniObject::fromString(mode);
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kControllerClass, "setFlashlight", "(Ljava/lang/String;)Ljava/lang/String;", jMode.object<jstring>());
    return parseJavaEnvelope(res, u"Could not control Android flashlight."_s);
#else
    Q_UNUSED(mode);
    return desktopUnavailable();
#endif
}

Result<QString> PhoneDeviceBridge::setAlarm(int hour, int minute, const QString &label) {
#ifdef Q_OS_ANDROID
    const QJniObject jLabel = QJniObject::fromString(label);
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kControllerClass, "setAlarm", "(IILjava/lang/String;)Ljava/lang/String;",
        jint(hour), jint(minute), jLabel.object<jstring>());
    return parseJavaEnvelope(res, u"Could not set Android alarm."_s);
#else
    Q_UNUSED(hour);
    Q_UNUSED(minute);
    Q_UNUSED(label);
    return desktopUnavailable();
#endif
}

Result<QString> PhoneDeviceBridge::setTimer(int seconds, const QString &label) {
#ifdef Q_OS_ANDROID
    const QJniObject jLabel = QJniObject::fromString(label);
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kControllerClass, "setTimer", "(ILjava/lang/String;)Ljava/lang/String;",
        jint(seconds), jLabel.object<jstring>());
    return parseJavaEnvelope(res, u"Could not set Android timer."_s);
#else
    Q_UNUSED(seconds);
    Q_UNUSED(label);
    return desktopUnavailable();
#endif
}

Result<QString> PhoneDeviceBridge::openSettings(const QString &section) {
#ifdef Q_OS_ANDROID
    const QJniObject jSection = QJniObject::fromString(section);
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kControllerClass, "openSettings", "(Ljava/lang/String;)Ljava/lang/String;", jSection.object<jstring>());
    return parseJavaEnvelope(res, u"Could not open Android settings."_s);
#else
    Q_UNUSED(section);
    return desktopUnavailable();
#endif
}

Result<QString> PhoneDeviceBridge::clipboard(const QString &action, const QString &text) {
#ifdef Q_OS_ANDROID
    const QJniObject jAction = QJniObject::fromString(action);
    const QJniObject jText = QJniObject::fromString(text);
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kControllerClass, "clipboardAction", "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;",
        jAction.object<jstring>(), jText.object<jstring>());
    return parseJavaEnvelope(res, u"Could not access Android clipboard."_s);
#else
    Q_UNUSED(action);
    Q_UNUSED(text);
    return desktopUnavailable();
#endif
}

Result<QString> PhoneDeviceBridge::deviceInfo() {
#ifdef Q_OS_ANDROID
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kControllerClass, "getDeviceInfoJson", "()Ljava/lang/String;");
    return parseJavaEnvelope(res, u"Could not read Android device info."_s);
#else
    return desktopUnavailable();
#endif
}

bool PhoneDeviceBridge::speak(const QString &text) {
#ifdef Q_OS_ANDROID
    if (text.trimmed().isEmpty()) return false;
    const QJniObject jText = QJniObject::fromString(text);
    const jboolean ok = QJniObject::callStaticMethod<jboolean>(
        kControllerClass, "speakText", "(Ljava/lang/String;)Z", jText.object<jstring>());
    QJniEnvironment env;
    if (env.checkAndClearExceptions()) return false;
    return ok == JNI_TRUE;
#else
    Q_UNUSED(text);
    return false;
#endif
}

void PhoneDeviceBridge::stopSpeaking() {
#ifdef Q_OS_ANDROID
    QJniObject::callStaticMethod<void>(kControllerClass, "stopSpeaking", "()V");
    QJniEnvironment env;
    env.checkAndClearExceptions();
#endif
}

PhoneAssistantStatus PhoneDeviceBridge::assistantStatus() const {
    PhoneAssistantStatus st;
#ifdef Q_OS_ANDROID
    st.androidPlatform = true;
    const QJniObject res = QJniObject::callStaticObjectMethod(
        kControllerClass, "getAssistantStatusJson", "()Ljava/lang/String;");
    QJniEnvironment env;
    if (env.checkAndClearExceptions() || !res.isValid()) return st;
    const QJsonDocument doc = QJsonDocument::fromJson(res.toString().toUtf8());
    if (!doc.isObject()) return st;
    const QJsonObject obj = doc.object();
    st.accessibilityEnabled = obj.value(u"accessibilityEnabled"_s).toBool();
    st.defaultAssistant = obj.value(u"defaultAssistant"_s).toBool();
    st.wakeServiceRunning = obj.value(u"wakeServiceRunning"_s).toBool();
    st.wakeServicePaused = obj.value(u"wakeServicePaused"_s).toBool();
    st.batteryOptimizationIgnored = obj.value(u"batteryOptimizationIgnored"_s).toBool();
    st.wakeStatus = obj.value(u"wakeStatus"_s).toString();
#endif
    return st;
}

bool PhoneDeviceBridge::setWakeServiceEnabled(bool enabled, bool autoStartOnBoot) {
#ifdef Q_OS_ANDROID
    const jboolean ok = QJniObject::callStaticMethod<jboolean>(
        kControllerClass, "setWakeServiceEnabled", "(ZZ)Z",
        jboolean(enabled ? JNI_TRUE : JNI_FALSE),
        jboolean(autoStartOnBoot ? JNI_TRUE : JNI_FALSE));
    QJniEnvironment env;
    if (env.checkAndClearExceptions()) return false;
    return ok == JNI_TRUE;
#else
    Q_UNUSED(enabled);
    Q_UNUSED(autoStartOnBoot);
    return false;
#endif
}

void PhoneDeviceBridge::setForegroundMicBusy(bool busy) {
#ifdef Q_OS_ANDROID
    QJniObject::callStaticMethod<void>(
        kControllerClass, "setForegroundMicBusy", "(Z)V",
        jboolean(busy ? JNI_TRUE : JNI_FALSE));
    QJniEnvironment env;
    env.checkAndClearExceptions();
#else
    Q_UNUSED(busy);
#endif
}

void PhoneDeviceBridge::setTtsSpeaking(bool speaking) {
#ifdef Q_OS_ANDROID
    QJniObject::callStaticMethod<void>(
        kControllerClass, "setExternalTtsSpeaking", "(Z)V",
        jboolean(speaking ? JNI_TRUE : JNI_FALSE));
    QJniEnvironment env;
    env.checkAndClearExceptions();
#else
    Q_UNUSED(speaking);
#endif
}

void PhoneDeviceBridge::requestAssistantPermissions() {
#ifdef Q_OS_ANDROID
    QJniObject::callStaticMethod<void>(kControllerClass, "requestAssistantPermissions", "()V");
    QJniEnvironment env;
    env.checkAndClearExceptions();
#endif
}

void PhoneDeviceBridge::postVoiceCommand(const QString &command, bool fromBackground) {
    const QString cleaned = command.trimmed();
    if (cleaned.isEmpty()) return;
    QMetaObject::invokeMethod(
        this,
        [this, cleaned, fromBackground] { emit voiceCommandReceived(cleaned, fromBackground); },
        Qt::QueuedConnection);
}

void PhoneDeviceBridge::postAssistWake(const QString &mode, bool autoListen) {
    QMetaObject::invokeMethod(
        this,
        [this, mode, autoListen] { emit assistWakeReceived(mode, autoListen); },
        Qt::QueuedConnection);
}

void PhoneDeviceBridge::postStatusChanged() {
    QMetaObject::invokeMethod(
        this,
        [this] { emit assistantStatusChanged(); },
        Qt::QueuedConnection);
}

} // namespace nexa
