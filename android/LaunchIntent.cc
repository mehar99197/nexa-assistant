#include "LaunchIntent.h"

#ifdef Q_OS_ANDROID
#include <QCoreApplication>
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
    const auto extra = [&launch](const char *key) {
        const QJniObject value = launch.callObjectMethod("getStringExtra", "(Ljava/lang/String;)Ljava/lang/String;",
                                                         QJniObject::fromString(QString::fromLatin1(key)).object<jstring>());
        return value.isValid() ? value.toString().trimmed() : QString();
    };
    intent.address = extra("nexa.address");
    intent.code = extra("nexa.code");
    intent.name = extra("nexa.name");
    const QJniObject actionObj = launch.callObjectMethod("getAction", "()Ljava/lang/String;");
    const QString action = actionObj.isValid() ? actionObj.toString() : QString();
    const bool assistExtra = launch.callMethod<jboolean>(
        "getBooleanExtra", "(Ljava/lang/String;Z)Z",
        QJniObject::fromString(QStringLiteral("nexa.assist")).object<jstring>(), jboolean(JNI_FALSE)) == JNI_TRUE;
    if (assistExtra || action == QStringLiteral("android.intent.action.ASSIST")
        || action == QStringLiteral("android.intent.action.VOICE_COMMAND")
        || action == QStringLiteral("android.intent.action.SEARCH_LONG_PRESS")
        || action == QStringLiteral("android.speech.action.WEB_SEARCH")) {
        intent.assist = true;
        intent.query = extra("nexa.query");
        if (intent.query.isEmpty()) intent.query = extra("query");
        if (intent.query.isEmpty()) intent.query = extra("android.intent.extra.TEXT");
    }
    return intent;
}

#else

LaunchIntent LaunchIntent::fromActivity() {
    return {};
}

#endif

} // namespace nexa
