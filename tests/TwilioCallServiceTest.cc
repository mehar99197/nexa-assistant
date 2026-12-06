// remote/TwilioCallService & RemoteServer Twilio webhooks: HMAC-SHA1 signature validation, TwiML
// generation, outbound REST call placement, and /twilio/voice + /twilio/turn round-trip.

#include "remote/IRemoteHost.h"
#include "remote/PairingManager.h"
#include "remote/RemoteServer.h"
#include "remote/TlsIdentity.h"
#include "remote/TwilioCallService.h"

#include "FakeHttpServer.h"
#include "QtStringMakers.h"

#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTest>
#include <QUrlQuery>

#include <catch2/catch_test_macros.hpp>

#include <optional>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

class StubCallHost : public IRemoteHost {
public:
    bool isBusy() const override { return false; }
    void submit(const QString &text, const QString &) override { lastSpoken = text; }
    void cancel() override {}
    void transcribe(const QByteArray &, std::function<void(Result<QString>)> done) override { done(u"hi"_s); }
    bool canTranscribe() const override { return true; }
    void renderSpeech(const QString &, std::function<void(Result<QByteArray>)> done) override {
        done(Error{ErrorCode::NotSupported, u"test uses TwiML Say"_s});
    }

    QString lastSpoken;
};

int pickFreePortPair() {
    for (int i = 0; i < 40; ++i) {
        QTcpServer a;
        if (!a.listen(QHostAddress::LocalHost, 0)) continue;
        const int p = a.serverPort();
        a.close();
        QTcpServer b, c;
        if (p < 65000 && b.listen(QHostAddress::Any, quint16(p)) && c.listen(QHostAddress::LocalHost, quint16(p + 1))) {
            return p;
        }
    }
    return 0;
}

} // namespace

TEST_CASE("TwilioCallService validates HMAC-SHA1 signatures, escapes XML, and builds TwiML") {
    const QString token = u"12345"_s;
    const QString url = u"https://mycompany.com/myapp.php?foo=1&bar=2"_s;
    const QMap<QString, QString> params{
        {u"CallSid"_s, u"CA1234567890ABCDE"_s},
        {u"Caller"_s, u"+14158675310"_s},
        {u"Digits"_s, u"1234"_s},
        {u"From"_s, u"+14158675310"_s},
        {u"To"_s, u"+18005551212"_s},
    };
    // RFC 2104 HMAC-SHA1 base64 digest for the sorted URL + form params payload
    const QByteArray expected = TwilioCallService::computeSignature(token, url, params);
    CHECK(expected == "GvWf1cFY/Q7PnoempGyD5oXAezc=");
    CHECK(TwilioCallService::verifySignature(token, url, params, expected));
    CHECK_FALSE(TwilioCallService::verifySignature(token, url, params, "bad-sig="));
    CHECK_FALSE(TwilioCallService::verifySignature(u"wrong-token"_s, url, params, expected));

    const auto parsed = TwilioCallService::parseFormBody("SpeechResult=hello+world&CallSid=CA99");
    CHECK(parsed.value(u"SpeechResult"_s) == u"hello world"_s);
    CHECK(parsed.value(u"CallSid"_s) == u"CA99"_s);

    CHECK(TwilioCallService::xmlEscape(u"A & B <C> \"D\" 'E'"_s) == u"A &amp; B &lt;C&gt; &quot;D&quot; &apos;E&apos;"_s);

    const QByteArray sayTwiml =
        TwilioCallService::twimlSpeakAndGather(u"Hi & welcome"_s, false, u"https://ex.test/twilio/turn"_s);
    CHECK(sayTwiml.contains("<Gather input=\"speech\""));
    CHECK(sayTwiml.contains("Hi &amp; welcome"));
    CHECK(sayTwiml.contains("action=\"https://ex.test/twilio/turn\""));

    const QByteArray playTwiml =
        TwilioCallService::twimlSpeakAndGather(u"https://ex.test/speech/1.wav"_s, true, u"https://ex.test/twilio/turn"_s);
    CHECK(playTwiml.contains("<Play>https://ex.test/speech/1.wav</Play>"));

    const QByteArray bye = TwilioCallService::twimlHangup(u"Goodbye!"_s);
    CHECK(bye.contains("<Hangup/>"));
    CHECK(TwilioCallService::isHangupPhrase(u"Okay goodbye now"_s));
    CHECK(TwilioCallService::isHangupPhrase(u"hang up please"_s));
    CHECK_FALSE(TwilioCallService::isHangupPhrase(u"what is the weather"_s));
}

TEST_CASE("TwilioCallService places an outbound call over REST and returns Call SID") {
    nexa::test::FakeHttpServer fake;
    fake.respond({.status = 201,
                  .contentType = "application/json",
                  .chunks = {R"({"sid":"CAaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","status":"queued"})"}});

    CallConfig cfg;
    cfg.twilioEnabled = true;
    cfg.twilioAccountSid = u"AC123456"_s;
    cfg.twilioAuthToken = u"secret_tok"_s;
    cfg.twilioFromNumber = u"+15550001111"_s;
    cfg.userPhoneNumber = u"+923001234567"_s;
    cfg.publicWebhookUrl = u"https://nexa.example.com"_s;

    TwilioCallService svc;
    const QString root = fake.baseUrl().toString().chopped(3); // remove "/v1"
    svc.setApiBaseUrl(root);

    std::optional<Result<QString>> outcome;
    svc.placeCall(cfg, cfg.userPhoneNumber, u"tok42"_s, [&outcome](Result<QString> r) { outcome = std::move(r); });
    REQUIRE(QTest::qWaitFor([&outcome] { return outcome.has_value(); }, 5'000));
    REQUIRE(outcome->isOk());
    CHECK(outcome->value() == u"CAaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"_s);
    CHECK(fake.requestHead().contains("/2010-04-01/Accounts/AC123456/Calls.json"));
    CHECK(fake.requestHead().contains("Authorization: Basic "));
    CHECK(fake.requestBody().contains("To=%2B923001234567"));
    CHECK(fake.requestBody().contains("twilio%2Fvoice%3Fcid%3Dtok42"));
}

TEST_CASE("RemoteServer handles Twilio /twilio/voice and /twilio/turn webhooks with signature check") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    PairingManager pairing(dir.filePath(u"devices.json"_s));
    TlsIdentity tls(dir.filePath(u"tls"_s));
    StubCallHost host;
    RemoteServer server(&pairing, &host, &tls);

    const int port = pickFreePortPair();
    REQUIRE(port > 0);
    bool started = false;
    server.start(port, [&started](Result<QString>) { started = true; });
    REQUIRE(QTest::qWaitFor([&started] { return started; }, 15'000));
    REQUIRE(server.isRunning());

    const QString base = u"http://127.0.0.1:%1"_s.arg(port + 1);
    CallConfig cfg;
    cfg.twilioEnabled = true;
    cfg.twilioAuthToken = u"webhook-secret"_s;
    cfg.publicWebhookUrl = base;
    server.setCallConfig(cfg);

    QNetworkAccessManager nam;
    auto postSigned = [&](const QString &pathAndQuery, const QMap<QString, QString> &params, bool validSig) {
        QUrlQuery q;
        for (auto it = params.cbegin(); it != params.cend(); ++it) q.addQueryItem(it.key(), it.value());
        const QByteArray body = q.toString(QUrl::FullyEncoded).toUtf8();
        const QString fullUrl = base + pathAndQuery;
        QNetworkRequest req(QUrl{fullUrl});
        req.setHeader(QNetworkRequest::ContentTypeHeader, u"application/x-www-form-urlencoded"_s);
        req.setRawHeader("X-Twilio-Signature",
                         validSig ? TwilioCallService::computeSignature(cfg.twilioAuthToken, fullUrl, params)
                                  : QByteArray("invalid-sig"));
        QNetworkReply *reply = nam.post(req, body);
        REQUIRE(QTest::qWaitFor([reply] { return reply->isFinished(); }, 5'000));
        const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray data = reply->readAll();
        reply->deleteLater();
        return QPair<int, QByteArray>(code, data);
    };

    // Invalid signature rejected with 403
    const auto rejected = postSigned(u"/twilio/voice"_s, {{u"CallSid"_s, u"CA1"_s}}, false);
    CHECK(rejected.first == 403);

    // Valid /twilio/voice greets and gathers speech
    const auto voiceResp = postSigned(u"/twilio/voice"_s, {{u"CallSid"_s, u"CA1"_s}}, true);
    CHECK(voiceResp.first == 200);
    CHECK(voiceResp.second.contains("<Gather input=\"speech\""));

    // Valid /twilio/turn runs turn and speaks reply
    const auto turnResp =
        postSigned(u"/twilio/turn"_s, {{u"CallSid"_s, u"CA1"_s}, {u"SpeechResult"_s, u"check my schedule"_s}}, true);
    CHECK(turnResp.first == 200);
    CHECK(host.lastSpoken == u"check my schedule"_s);
    CHECK(turnResp.second.contains("check my schedule"));

    // Hangup phrase hangs up cleanly
    const auto byeResp =
        postSigned(u"/twilio/turn"_s, {{u"CallSid"_s, u"CA1"_s}, {u"SpeechResult"_s, u"goodbye"_s}}, true);
    CHECK(byeResp.first == 200);
    CHECK(byeResp.second.contains("<Hangup/>"));
}
