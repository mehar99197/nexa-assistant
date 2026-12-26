#include "PhoneSettings.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QSysInfo>
#ifdef Q_OS_ANDROID
#include <QJniObject>
#endif

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

const QString kHost = QStringLiteral("nexa/host");
const QString kPort = QStringLiteral("nexa/port");
const QString kTls = QStringLiteral("nexa/tls");
const QString kToken = QStringLiteral("nexa/token");
const QString kFingerprint = QStringLiteral("nexa/fingerprint");
const QString kName = QStringLiteral("nexa/name");
const QString kRoutes = QStringLiteral("nexa/routes");
const QString kLiveProvider = QStringLiteral("nexa/live/provider");
const QString kNexaAiModel = QStringLiteral("nexa/live/nexaAiModel");
const QString kNexaAiVoice = QStringLiteral("nexa/live/nexaAiVoice");
const QString kDefaultNexaAiModel = QStringLiteral("nexa-fast");
const QString kDefaultNexaAiVoice = QStringLiteral("troy");
const QString kGeminiApiKey = QStringLiteral("nexa/live/geminiApiKey");
const QString kGeminiModel = QStringLiteral("nexa/live/geminiModel");
const QString kGeminiVoice = QStringLiteral("nexa/live/geminiVoice");
const QString kDefaultGeminiModel = QStringLiteral("gemini-2.5-flash-native-audio-preview-12-2025");
const QString kDefaultGeminiVoice = QStringLiteral("Aoede");
const QString kBackgroundWake = QStringLiteral("nexa/assistant/backgroundWake");
const QString kAutoStartBoot = QStringLiteral("nexa/assistant/autoStartOnBoot");

QString modelName() {
#ifdef Q_OS_ANDROID
    const QString model = QJniObject::getStaticObjectField<jstring>("android/os/Build", "MODEL").toString();
    if (!model.isEmpty()) return model;
#endif
    return QSysInfo::prettyProductName();
}

} // namespace

PhoneSettings::PhoneSettings(const QString &file)
    : settings_(file.isEmpty() ? QSettings() : QSettings(file, QSettings::IniFormat)) {}

RemoteEndpoint PhoneSettings::endpoint() const {
    RemoteEndpoint endpoint;
    endpoint.host = settings_.value(kHost).toString();
    endpoint.port = settings_.value(kPort, RemoteEndpoint::kDefaultPort).toInt();
    endpoint.tls = settings_.value(kTls, true).toBool();
    return endpoint;
}

QString PhoneSettings::token() const {
    return settings_.value(kToken).toString();
}

QString PhoneSettings::fingerprint() const {
    return settings_.value(kFingerprint).toString();
}

QString PhoneSettings::deviceName() const {
    const QString chosen = settings_.value(kName).toString().trimmed();
    return chosen.isEmpty() ? u"Nexa app on %1"_s.arg(modelName()) : chosen;
}

void PhoneSettings::save(const RemoteEndpoint &endpoint, const QString &token, const QString &fingerprint) {
    settings_.setValue(kHost, endpoint.host);
    settings_.setValue(kPort, endpoint.port);
    settings_.setValue(kTls, endpoint.tls);
    settings_.setValue(kToken, token);
    settings_.setValue(kFingerprint, fingerprint);
    settings_.sync();
}

QList<RemoteRoute> PhoneSettings::routes() const {
    return decodeRoutes(QJsonDocument::fromJson(settings_.value(kRoutes).toByteArray()).array());
}

void PhoneSettings::setRoutes(const QList<RemoteRoute> &routes) {
    settings_.setValue(kRoutes, QJsonDocument(encodeRoutes(routes)).toJson(QJsonDocument::Compact));
    settings_.sync();
}

void PhoneSettings::setFingerprint(const QString &fingerprint) {
    settings_.setValue(kFingerprint, fingerprint);
    settings_.sync();
}

void PhoneSettings::setDeviceName(const QString &name) {
    settings_.setValue(kName, name.trimmed());
}

void PhoneSettings::forgetToken() {
    settings_.remove(kToken);
    settings_.sync();
}

PhoneLiveProvider PhoneSettings::liveProvider() const {
    const QString val = settings_.value(kLiveProvider).toString().trimmed().toLower();
    if (val == u"nexa-ai"_s) return PhoneLiveProvider::NexaAi;
    if (val == u"gemini-live"_s) return PhoneLiveProvider::GeminiLive;
    return PhoneLiveProvider::Auto;
}

void PhoneSettings::setLiveProvider(PhoneLiveProvider provider) {
    QString val = u"auto"_s;
    if (provider == PhoneLiveProvider::NexaAi) val = u"nexa-ai"_s;
    else if (provider == PhoneLiveProvider::GeminiLive) val = u"gemini-live"_s;
    settings_.setValue(kLiveProvider, val);
    settings_.sync();
}

QString PhoneSettings::nexaAiModel() const {
    const QString val = settings_.value(kNexaAiModel).toString().trimmed();
    return val.isEmpty() ? kDefaultNexaAiModel : val;
}

void PhoneSettings::setNexaAiModel(const QString &model) {
    const QString cleaned = model.trimmed();
    settings_.setValue(kNexaAiModel, cleaned.isEmpty() ? kDefaultNexaAiModel : cleaned);
    settings_.sync();
}

QString PhoneSettings::nexaAiVoice() const {
    const QString val = settings_.value(kNexaAiVoice).toString().trimmed();
    return val.isEmpty() ? kDefaultNexaAiVoice : val;
}

void PhoneSettings::setNexaAiVoice(const QString &voice) {
    const QString cleaned = voice.trimmed();
    settings_.setValue(kNexaAiVoice, cleaned.isEmpty() ? kDefaultNexaAiVoice : cleaned);
    settings_.sync();
}

QString PhoneSettings::geminiApiKey() const {
    return settings_.value(kGeminiApiKey).toString().trimmed();
}

void PhoneSettings::setGeminiApiKey(const QString &apiKey) {
    const QString cleaned = apiKey.trimmed();
    if (cleaned.isEmpty()) {
        settings_.remove(kGeminiApiKey);
    } else {
        settings_.setValue(kGeminiApiKey, cleaned);
    }
    settings_.sync();
}

QString PhoneSettings::geminiModel() const {
    const QString val = settings_.value(kGeminiModel).toString().trimmed();
    return val.isEmpty() ? kDefaultGeminiModel : val;
}

void PhoneSettings::setGeminiModel(const QString &model) {
    const QString cleaned = model.trimmed();
    settings_.setValue(kGeminiModel, cleaned.isEmpty() ? kDefaultGeminiModel : cleaned);
    settings_.sync();
}

QString PhoneSettings::geminiVoice() const {
    const QString val = settings_.value(kGeminiVoice).toString().trimmed();
    return val.isEmpty() ? kDefaultGeminiVoice : val;
}

void PhoneSettings::setGeminiVoice(const QString &voice) {
    const QString cleaned = voice.trimmed();
    settings_.setValue(kGeminiVoice, cleaned.isEmpty() ? kDefaultGeminiVoice : cleaned);
    settings_.sync();
}

bool PhoneSettings::backgroundWakeEnabled() const {
    return settings_.value(kBackgroundWake, false).toBool();
}

void PhoneSettings::setBackgroundWakeEnabled(bool enabled) {
    settings_.setValue(kBackgroundWake, enabled);
    settings_.sync();
}

bool PhoneSettings::autoStartOnBoot() const {
    return settings_.value(kAutoStartBoot, false).toBool();
}

void PhoneSettings::setAutoStartOnBoot(bool enabled) {
    settings_.setValue(kAutoStartBoot, enabled);
    settings_.sync();
}

} // namespace nexa
