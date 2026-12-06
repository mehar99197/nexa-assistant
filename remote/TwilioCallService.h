#pragma once

#include "core/Result.h"
#include "core/config/Config.h"

#include <QByteArray>
#include <QMap>
#include <QObject>
#include <QString>

#include <functional>

class QNetworkAccessManager;

namespace nexa {

// Twilio PSTN Voice Calling (Adapter): places real outbound phone calls via Twilio's Calls REST
// API so Nexa can ring the user's Android cellular number, validates incoming Twilio webhook
// signatures (HMAC-SHA1 X-Twilio-Signature), and generates TwiML responses for interactive
// two-way speech conversations over /twilio/voice and /twilio/turn.
class TwilioCallService : public QObject {
    Q_OBJECT
public:
    explicit TwilioCallService(QObject *parent = nullptr);
    ~TwilioCallService() override;

    // Override base URL in tests (defaults to "https://api.twilio.com").
    void setApiBaseUrl(const QString &baseUrl) { apiBaseUrl_ = baseUrl; }

    // Places an outbound call to `toNumber`, pointing Twilio at `<publicWebhookUrl>/twilio/voice?cid=<callToken>`.
    // Returns the Twilio Call SID on success. Never logs the Auth Token.
    void placeCall(const CallConfig &config, const QString &toNumber, const QString &callToken,
                   std::function<void(Result<QString>)> done);

    // Pure helpers (unit-tested).
    static bool verifySignature(const QString &authToken, const QString &fullUrl,
                                const QMap<QString, QString> &postParams, const QByteArray &signatureHeader);
    static QByteArray computeSignature(const QString &authToken, const QString &fullUrl,
                                       const QMap<QString, QString> &postParams);
    static QMap<QString, QString> parseFormBody(const QByteArray &body);
    static QString xmlEscape(const QString &text);
    static QByteArray twimlSpeakAndGather(const QString &textOrPlayUrl, bool isPlayUrl,
                                          const QString &gatherActionUrl, const QString &language = QStringLiteral("en-US"));
    static QByteArray twimlHangup(const QString &farewell);
    static bool isHangupPhrase(const QString &spoken);

private:
    QNetworkAccessManager *network_{nullptr};
    QString apiBaseUrl_{QStringLiteral("https://api.twilio.com")};
};

} // namespace nexa
