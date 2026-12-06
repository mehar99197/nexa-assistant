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

QString PhoneSettings::preferredRoute() const {
    const QString v = settings_.value(kPreferredRoute, u"auto"_s).toString().trimmed().toLower();
    static const QStringList valid{u"auto"_s, u"lan"_s, u"adb"_s, u"tailscale"_s, u"cloudflare"_s, u"ngrok"_s};
    return valid.contains(v) ? v : u"auto"_s;
}

void PhoneSettings::setPreferredRoute(const QString &route) {
    settings_.setValue(kPreferredRoute, route.trimmed().toLower());
    settings_.sync();
}

QString PhoneSettings::customTailscaleUrl() const { return settings_.value(kTailscaleUrl).toString().trimmed(); }
void PhoneSettings::setCustomTailscaleUrl(const QString &url) {
    settings_.setValue(kTailscaleUrl, url.trimmed());
    settings_.sync();
}

QString PhoneSettings::customDomainUrl() const { return settings_.value(kDomainUrl).toString().trimmed(); }
void PhoneSettings::setCustomDomainUrl(const QString &url) {
    settings_.setValue(kDomainUrl, url.trimmed());
    settings_.sync();
}

QString PhoneSettings::customNgrokUrl() const { return settings_.value(kNgrokUrl).toString().trimmed(); }
void PhoneSettings::setCustomNgrokUrl(const QString &url) {
    settings_.setValue(kNgrokUrl, url.trimmed());
    settings_.sync();
}

QString PhoneSettings::callPhoneNumber() const { return settings_.value(kCallNumber).toString().trimmed(); }
void PhoneSettings::setCallPhoneNumber(const QString &number) {
    settings_.setValue(kCallNumber, number.trimmed());
    settings_.sync();
}

bool PhoneSettings::callContinuousListen() const { return settings_.value(kCallContinuous, true).toBool(); }
void PhoneSettings::setCallContinuousListen(bool on) {
    settings_.setValue(kCallContinuous, on);
    settings_.sync();
}

bool PhoneSettings::callParallelWork() const { return settings_.value(kCallParallel, true).toBool(); }
void PhoneSettings::setCallParallelWork(bool on) {
    settings_.setValue(kCallParallel, on);
    settings_.sync();
}

bool PhoneSettings::callAutoSummary() const { return settings_.value(kCallAutoSummary, true).toBool(); }
void PhoneSettings::setCallAutoSummary(bool on) {
    settings_.setValue(kCallAutoSummary, on);
    settings_.sync();
}

QString PhoneSettings::lastCallSummary() const { return settings_.value(kLastSummary).toString(); }
void PhoneSettings::setLastCallSummary(const QString &summary) {
    settings_.setValue(kLastSummary, summary);
    settings_.sync();
}

} // namespace nexa
