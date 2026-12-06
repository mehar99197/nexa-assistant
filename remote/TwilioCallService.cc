#include "remote/TwilioCallService.h"

#include "core/Logging.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageAuthenticationCode>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QUrl>
#include <QUrlQuery>

using namespace Qt::StringLiterals;

namespace nexa {

TwilioCallService::TwilioCallService(QObject *parent)
    : QObject(parent), network_(new QNetworkAccessManager(this)) {}

TwilioCallService::~TwilioCallService() = default;

void TwilioCallService::placeCall(const CallConfig &config, const QString &toNumber, const QString &callToken,
                                  std::function<void(Result<QString>)> done) {
    const QString to = toNumber.trimmed().isEmpty() ? config.userPhoneNumber.trimmed() : toNumber.trimmed();
    if (config.twilioAccountSid.isEmpty() || config.twilioAuthToken.isEmpty()
        || config.twilioFromNumber.isEmpty() || to.isEmpty() || config.publicWebhookUrl.isEmpty()) {
        done(Error{ErrorCode::InvalidArgument,
                   u"Twilio calling needs Account SID, Auth Token, From number, your phone number, and Public Webhook URL in Settings → Calls."_s});
        return;
    }

    QString webhookBase = config.publicWebhookUrl.trimmed();
    while (webhookBase.endsWith(u'/')) webhookBase.chop(1);
    const QString voiceUrl = u"%1/twilio/voice?cid=%2"_s.arg(webhookBase, QString::fromUtf8(QUrl::toPercentEncoding(callToken)));

    QString base = apiBaseUrl_.trimmed();
    while (base.endsWith(u'/')) base.chop(1);
    const QUrl endpoint(u"%1/2010-04-01/Accounts/%2/Calls.json"_s.arg(base, config.twilioAccountSid));

    QNetworkRequest req(endpoint);
    req.setHeader(QNetworkRequest::ContentTypeHeader, u"application/x-www-form-urlencoded"_s);
    const QByteArray creds = (config.twilioAccountSid + u':' + config.twilioAuthToken).toUtf8().toBase64();
    req.setRawHeader("Authorization", "Basic " + creds);

    const auto encodeField = [](const QString &k, const QString &v) {
        return QUrl::toPercentEncoding(k) + '=' + QUrl::toPercentEncoding(v);
    };
    const QByteArray body = encodeField(u"To"_s, to) + '&'
                            + encodeField(u"From"_s, config.twilioFromNumber.trimmed()) + '&'
                            + encodeField(u"Url"_s, voiceUrl) + '&'
                            + encodeField(u"Method"_s, u"POST"_s);

    QNetworkReply *reply = network_->post(req, body);
    connect(reply, &QNetworkReply::finished, this, [reply, done = std::move(done)] {
        reply->deleteLater();
        const QByteArray body = reply->readAll();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->error() != QNetworkReply::NoError || status < 200 || status >= 300) {
            const QString apiMsg = QJsonDocument::fromJson(body).object().value(u"message"_s).toString();
            done(Error{ErrorCode::Network,
                       u"Twilio call failed (%1): %2"_s.arg(status).arg(apiMsg.isEmpty() ? reply->errorString() : apiMsg)});
            return;
        }
        const QString sid = QJsonDocument::fromJson(body).object().value(u"sid"_s).toString();
        qCInfo(lcApp).noquote() << "twilio: placed outbound call" << sid;
        done(sid.isEmpty() ? u"queued"_s : sid);
    });
}

QByteArray TwilioCallService::computeSignature(const QString &authToken, const QString &fullUrl,
                                               const QMap<QString, QString> &postParams) {
    QByteArray payload = fullUrl.toUtf8();
    // QMap iterates keys in sorted ascending order, matching Twilio's validation algorithm.
    for (auto it = postParams.cbegin(); it != postParams.cend(); ++it) {
        payload.append(it.key().toUtf8());
        payload.append(it.value().toUtf8());
    }
    return QMessageAuthenticationCode::hash(payload, authToken.toUtf8(), QCryptographicHash::Sha1).toBase64();
}

bool TwilioCallService::verifySignature(const QString &authToken, const QString &fullUrl,
                                        const QMap<QString, QString> &postParams, const QByteArray &signatureHeader) {
    if (authToken.isEmpty() || signatureHeader.isEmpty()) return false;
    const QByteArray expected = computeSignature(authToken, fullUrl, postParams);
    if (expected.size() != signatureHeader.size()) return false;
    // Constant-time compare.
    unsigned char diff = 0;
    for (qsizetype i = 0; i < expected.size(); ++i) {
        diff |= static_cast<unsigned char>(expected.at(i) ^ signatureHeader.at(i));
    }
    return diff == 0;
}

QMap<QString, QString> TwilioCallService::parseFormBody(const QByteArray &body) {
    QMap<QString, QString> params;
    for (const QByteArray &pair : body.split('&')) {
        if (pair.isEmpty()) continue;
        const qsizetype eq = pair.indexOf('=');
        QByteArray rawKey = eq >= 0 ? pair.left(eq) : pair;
        QByteArray rawVal = eq >= 0 ? pair.mid(eq + 1) : QByteArray();
        rawKey.replace('+', ' ');
        rawVal.replace('+', ' ');
        params.insert(QUrl::fromPercentEncoding(rawKey), QUrl::fromPercentEncoding(rawVal));
    }
    return params;
}

QString TwilioCallService::xmlEscape(const QString &text) {
    QString out;
    out.reserve(text.size() + 16);
    for (const QChar c : text) {
        switch (c.unicode()) {
        case '&': out += u"&amp;"_s; break;
        case '<': out += u"&lt;"_s; break;
        case '>': out += u"&gt;"_s; break;
        case '"': out += u"&quot;"_s; break;
        case '\'': out += u"&apos;"_s; break;
        default: out += c; break;
        }
    }
    return out;
}

QByteArray TwilioCallService::twimlSpeakAndGather(const QString &textOrPlayUrl, bool isPlayUrl,
                                                  const QString &gatherActionUrl, const QString &language) {
    const QString speakTag = isPlayUrl
        ? u"<Play>%1</Play>"_s.arg(xmlEscape(textOrPlayUrl))
        : u"<Say language=\"%1\">%2</Say>"_s.arg(xmlEscape(language), xmlEscape(textOrPlayUrl));
    const QString xml =
        u"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<Response>\n"
        "  <Gather input=\"speech\" speechTimeout=\"auto\" language=\"%1\" action=\"%2\" method=\"POST\">\n"
        "    %3\n"
        "  </Gather>\n"
        "  <Say language=\"%1\">Are you still there? Say something whenever you are ready.</Say>\n"
        "  <Redirect method=\"POST\">%2</Redirect>\n"
        "</Response>\n"_s.arg(xmlEscape(language), xmlEscape(gatherActionUrl), speakTag);
    return xml.toUtf8();
}

QByteArray TwilioCallService::twimlHangup(const QString &farewell) {
    const QString xml =
        u"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<Response>\n"
        "  <Say>%1</Say>\n"
        "  <Hangup/>\n"
        "</Response>\n"_s.arg(xmlEscape(farewell));
    return xml.toUtf8();
}

bool TwilioCallService::isHangupPhrase(const QString &spoken) {
    const QString s = spoken.trimmed().toLower();
    if (s == u"bye"_s) return true;
    static const QRegularExpression re(u"\\b(goodbye|bye\\s+bye|hang\\s+up|end\\s+(the\\s+)?call)\\b"_s,
                                       QRegularExpression::CaseInsensitiveOption);
    return re.match(s).hasMatch();
}

} // namespace nexa
