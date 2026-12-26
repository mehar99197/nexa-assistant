#include "LaunchIntent.h"

#ifdef Q_OS_ANDROID
#include <QCoreApplication>
#include <QJniEnvironment>
#include <QJniObject>
#endif

namespace nexa {

#ifdef Q_OS_ANDROID

LaunchIntent LaunchIntent::fromActivity() {
    LaunchIntent intent;
    const QJniObject activity = QNativeInterface::QAndroidApplication::context();
    if (!activity.isValid()) return intent;
    const QJniObject launch = activity.callObjectMethod("getIntent", "()Landroid/content/Intent;");
    if (!launch.isValid()) return intent;
    const auto extraString = [&launch](const char *key) {
        const QJniObject value = launch.callObjectMethod(
            "getStringExtra", "(Ljava/lang/String;)Ljava/lang/String;",
            QJniObject::fromString(QString::fromLatin1(key)).object<jstring>());
        return value.isValid() ? value.toString().trimmed() : QString();
    };
    const auto extraBool = [&launch](const char *key) {
        const jboolean value = launch.callMethod<jboolean>(
            "getBooleanExtra", "(Ljava/lang/String;Z)Z",
            QJniObject::fromString(QString::fromLatin1(key)).object<jstring>(), jboolean(JNI_FALSE));
        return value == JNI_TRUE;
    };

    const QJniObject actionObj = launch.callObjectMethod("getAction", "()Ljava/lang/String;");
    const QString action = actionObj.isValid() ? actionObj.toString().trimmed() : QString();
    if (action == QStringLiteral("android.intent.action.ASSIST")
        || action == QStringLiteral("android.intent.action.VOICE_COMMAND")) {
        intent.assistWake = true;
    }

    intent.address = extraString("nexa.address");
    intent.code = extraString("nexa.code");
    intent.name = extraString("nexa.name");
    intent.assistWake = intent.assistWake || extraBool("nexa.assist_wake");
    intent.voiceCommand = extraString("nexa.voice_command");
    intent.openMode = extraString("nexa.open_mode");
    intent.fromBackground = extraBool("nexa.from_background");

    QJniEnvironment env;
    env.checkAndClearExceptions();
    return intent;
}

#else

LaunchIntent LaunchIntent::fromActivity() {
    return {};
}

#endif

} // namespace nexa
