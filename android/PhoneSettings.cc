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
const QString kPreferredRoute = QStringLiteral("nexa/preferredRoute");
const QString kTailscaleUrl = QStringLiteral("nexa/customTailscaleUrl");
const QString kDomainUrl = QStringLiteral("nexa/customDomainUrl");
const QString kNgrokUrl = QStringLiteral("nexa/customNgrokUrl");
const QString kCallNumber = QStringLiteral("nexa/callPhoneNumber");
const QString kCallContinuous = QStringLiteral("nexa/callContinuousListen");
const QString kCallParallel = QStringLiteral("nexa/callParallelWork");
const QString kCallAutoSummary = QStringLiteral("nexa/callAutoSummary");
const QString kLastSummary = QStringLiteral("nexa/lastCallSummary");
const QString kStandaloneMode = QStringLiteral("nexa/standaloneMode");
const QString kAiPreset = QStringLiteral("nexa/aiPreset");
const QString kAiBaseUrl = QStringLiteral("nexa/aiBaseUrl");
const QString kAiApiKey = QStringLiteral("nexa/aiApiKey");
const QString kAiModel = QStringLiteral("nexa/aiModel");
const QString kPhoneSpeak = QStringLiteral("nexa/phoneSpeakReplies");
const QString kProEntitled = QStringLiteral("nexa/proEntitled");
const QString kProPlan = QStringLiteral("nexa/proPlan");
const QString kProEmail = QStringLiteral("nexa/proEmail");
const QString kProBaseUrl = QStringLiteral("nexa/proBaseUrl");
const QString kProToken = QStringLiteral("nexa/proLicenseToken");
const QString kProModel = QStringLiteral("nexa/proModel");

QString modelName() {
#ifdef Q_OS_ANDROID
    const QString model = QJniObject::getStaticObjectField<jstring>("android/os/Build", "MODEL").toString();
    if (!model.isEmpty()) return model;
#endif
    return QSysInfo::prettyProductName();
}

} // namespace

PhoneSettings::PhoneSettings(const QString &file)
    : settings_(file.isEmpty() ? QSettings() : QSettings(file, QSettings::IniFormat)) {
    syncTimer_.setSingleShot(true);
    syncTimer_.setInterval(200);
    QObject::connect(&syncTimer_, &QTimer::timeout, &syncTimer_, [this] { flush(); });
}

PhoneSettings::~PhoneSettings() {
    syncTimer_.stop();
    flush();
}

void PhoneSettings::flush() {
    if (!dirty_) return;
    dirty_ = false;
    settings_.sync();
}

void PhoneSettings::scheduleSync() {
    dirty_ = true;
    if (!syncTimer_.isActive()) syncTimer_.start();
}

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
    dirty_ = false;
    syncTimer_.stop();
    settings_.sync();
}

QList<RemoteRoute> PhoneSettings::routes() const {
    return decodeRoutes(QJsonDocument::fromJson(settings_.value(kRoutes).toByteArray()).array());
}

void PhoneSettings::setRoutes(const QList<RemoteRoute> &routes) {
    settings_.setValue(kRoutes, QJsonDocument(encodeRoutes(routes)).toJson(QJsonDocument::Compact));
    scheduleSync();
}

void PhoneSettings::setFingerprint(const QString &fingerprint) {
    settings_.setValue(kFingerprint, fingerprint);
    scheduleSync();
}

void PhoneSettings::setDeviceName(const QString &name) {
    settings_.setValue(kName, name.trimmed());
    scheduleSync();
}

void PhoneSettings::forgetToken() {
    settings_.remove(kToken);
    dirty_ = false;
    syncTimer_.stop();
    settings_.sync();
}

QString PhoneSettings::preferredRoute() const {
    const QString v = settings_.value(kPreferredRoute, u"auto"_s).toString().trimmed().toLower();
    static const QStringList valid{u"auto"_s, u"lan"_s, u"adb"_s, u"tailscale"_s, u"cloudflare"_s, u"ngrok"_s};
    return valid.contains(v) ? v : u"auto"_s;
}

void PhoneSettings::setPreferredRoute(const QString &route) {
    settings_.setValue(kPreferredRoute, route.trimmed().toLower());
    scheduleSync();
}

QString PhoneSettings::customTailscaleUrl() const { return settings_.value(kTailscaleUrl).toString().trimmed(); }
void PhoneSettings::setCustomTailscaleUrl(const QString &url) {
    settings_.setValue(kTailscaleUrl, url.trimmed());
    scheduleSync();
}

QString PhoneSettings::customDomainUrl() const { return settings_.value(kDomainUrl).toString().trimmed(); }
void PhoneSettings::setCustomDomainUrl(const QString &url) {
    settings_.setValue(kDomainUrl, url.trimmed());
    scheduleSync();
}

QString PhoneSettings::customNgrokUrl() const { return settings_.value(kNgrokUrl).toString().trimmed(); }
void PhoneSettings::setCustomNgrokUrl(const QString &url) {
    settings_.setValue(kNgrokUrl, url.trimmed());
    scheduleSync();
}

QString PhoneSettings::callPhoneNumber() const { return settings_.value(kCallNumber).toString().trimmed(); }
void PhoneSettings::setCallPhoneNumber(const QString &number) {
    settings_.setValue(kCallNumber, number.trimmed());
    scheduleSync();
}

bool PhoneSettings::callContinuousListen() const { return settings_.value(kCallContinuous, true).toBool(); }
void PhoneSettings::setCallContinuousListen(bool on) {
    settings_.setValue(kCallContinuous, on);
    scheduleSync();
}

bool PhoneSettings::callParallelWork() const { return settings_.value(kCallParallel, true).toBool(); }
void PhoneSettings::setCallParallelWork(bool on) {
    settings_.setValue(kCallParallel, on);
    scheduleSync();
}

bool PhoneSettings::callAutoSummary() const { return settings_.value(kCallAutoSummary, true).toBool(); }
void PhoneSettings::setCallAutoSummary(bool on) {
    settings_.setValue(kCallAutoSummary, on);
    scheduleSync();
}

QString PhoneSettings::lastCallSummary() const { return settings_.value(kLastSummary).toString(); }
void PhoneSettings::setLastCallSummary(const QString &summary) {
    settings_.setValue(kLastSummary, summary);
    scheduleSync();
}

bool PhoneSettings::standaloneMode() const { return settings_.value(kStandaloneMode, false).toBool(); }
void PhoneSettings::setStandaloneMode(bool on) {
    settings_.setValue(kStandaloneMode, on);
    scheduleSync();
}

QString PhoneSettings::aiProviderPreset() const {
    return settings_.value(kAiPreset, u"gemini"_s).toString().trimmed().toLower();
}
void PhoneSettings::setAiProviderPreset(const QString &preset) {
    settings_.setValue(kAiPreset, preset.trimmed().toLower());
    scheduleSync();
}

QString PhoneSettings::aiBaseUrl() const {
    return settings_.value(kAiBaseUrl, u"https://generativelanguage.googleapis.com/v1beta/openai"_s).toString().trimmed();
}
void PhoneSettings::setAiBaseUrl(const QString &url) {
    settings_.setValue(kAiBaseUrl, url.trimmed());
    scheduleSync();
}

QString PhoneSettings::aiApiKey() const { return settings_.value(kAiApiKey).toString().trimmed(); }
void PhoneSettings::setAiApiKey(const QString &key) {
    settings_.setValue(kAiApiKey, key.trimmed());
    scheduleSync();
}

QString PhoneSettings::aiModel() const {
    return settings_.value(kAiModel, u"gemini-2.5-flash"_s).toString().trimmed();
}
void PhoneSettings::setAiModel(const QString &model) {
    settings_.setValue(kAiModel, model.trimmed());
    scheduleSync();
}

bool PhoneSettings::phoneSpeakReplies() const { return settings_.value(kPhoneSpeak, true).toBool(); }
void PhoneSettings::setPhoneSpeakReplies(bool on) {
    settings_.setValue(kPhoneSpeak, on);
    scheduleSync();
}

bool PhoneSettings::proEntitled() const { return settings_.value(kProEntitled, false).toBool(); }
void PhoneSettings::setProEntitled(bool on) {
    settings_.setValue(kProEntitled, on);
    scheduleSync();
}

QString PhoneSettings::proPlan() const { return settings_.value(kProPlan, u"free"_s).toString().trimmed(); }
void PhoneSettings::setProPlan(const QString &plan) {
    settings_.setValue(kProPlan, plan.trimmed().toLower());
    scheduleSync();
}

QString PhoneSettings::proEmail() const { return settings_.value(kProEmail).toString().trimmed(); }
void PhoneSettings::setProEmail(const QString &email) {
    settings_.setValue(kProEmail, email.trimmed());
    scheduleSync();
}

QString PhoneSettings::proBaseUrl() const {
    return settings_.value(kProBaseUrl, u"https://nexadownloadmanager.com/api/assistant/v1"_s).toString().trimmed();
}
void PhoneSettings::setProBaseUrl(const QString &url) {
    settings_.setValue(kProBaseUrl, url.trimmed());
    scheduleSync();
}

QString PhoneSettings::proLicenseToken() const { return settings_.value(kProToken).toString().trimmed(); }
void PhoneSettings::setProLicenseToken(const QString &token) {
    settings_.setValue(kProToken, token.trimmed());
    scheduleSync();
}

QString PhoneSettings::proModel() const { return settings_.value(kProModel, u"nexa-fast"_s).toString().trimmed(); }
void PhoneSettings::setProModel(const QString &model) {
    settings_.setValue(kProModel, model.trimmed());
    scheduleSync();
}

} // namespace nexa
