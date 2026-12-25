// core/ai/OpenAiRealtimeProtocol & OpenAiRealtimeSession: wire-format codecs, 16kHz -> 24kHz PCM
// resampler accuracy, strict API-key redaction, and full loopback WebSocket session tests.

#include "core/ai/OpenAiRealtimeProtocol.h"
#include "core/ai/OpenAiRealtimeSession.h"

#include "QtStringMakers.h"

#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTest>
#include <QUrlQuery>
#include <QWebSocket>
#include <QWebSocketServer>
#include <QtEndian>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstring>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

class MockOpenAiRealtimeServer : public QObject {
public:
    MockOpenAiRealtimeServer()
        : server_(u"mock-openai-realtime"_s, QWebSocketServer::NonSecureMode) {
        connect(&server_, &QWebSocketServer::newConnection, this, [this] {
            while (QWebSocket *raw = server_.nextPendingConnection()) {
                client_ = raw;
                ++connectionCount_;
                capturedAuthHeader_ = raw->request().rawHeader("Authorization");
                capturedBetaHeader_ = raw->request().rawHeader("OpenAI-Beta");
                capturedRequestUrl_ = raw->requestUrl();
                connect(raw, &QWebSocket::textMessageReceived, this, [this](const QString &msg) {
                    received_.append(QJsonDocument::fromJson(msg.toUtf8()).object());
                });
                connect(raw, &QWebSocket::disconnected, this, [this, raw] {
                    if (client_ == raw) client_ = nullptr;
                    raw->deleteLater();
                });
            }
        });
    }

    ~MockOpenAiRealtimeServer() override {
        if (client_) client_->abort();
        server_.close();
    }

    bool listen() { return server_.listen(QHostAddress::LocalHost, 0); }
    QString url() const { return u"ws://127.0.0.1:%1/v1/realtime?model=gpt-realtime"_s.arg(server_.serverPort()); }
    bool waitForClient(int timeoutMs = 3000) const {
        return QTest::qWaitFor([this] { return client_ != nullptr; }, timeoutMs);
    }
    bool waitForConnectionCount(int count, int timeoutMs = 3000) const {
        return QTest::qWaitFor([this, count] { return connectionCount_ >= count && client_ != nullptr; }, timeoutMs);
    }
    bool waitForMessageCount(qsizetype count, int timeoutMs = 3000) const {
        return QTest::qWaitFor([this, count] { return received_.size() >= count; }, timeoutMs);
    }
    void sendJson(const QJsonObject &obj) {
        if (!client_) return;
        client_->sendTextMessage(QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)));
    }
    void closeClient(QWebSocketProtocol::CloseCode code, const QString &reason = {}) {
        if (client_) client_->close(code, reason);
    }

    const QList<QJsonObject> &received() const { return received_; }
    QByteArray capturedAuthHeader() const { return capturedAuthHeader_; }
    QByteArray capturedBetaHeader() const { return capturedBetaHeader_; }
    QUrl capturedRequestUrl() const { return capturedRequestUrl_; }

private:
    QWebSocketServer server_;
    QWebSocket *client_{nullptr};
    int connectionCount_{0};
    QList<QJsonObject> received_;
    QByteArray capturedAuthHeader_;
    QByteArray capturedBetaHeader_;
    QUrl capturedRequestUrl_;
};

QByteArray packSamples(const QList<qint16> &samples) {
    QByteArray out(samples.size() * 2, '\0');
    for (qsizetype i = 0; i < samples.size(); ++i) {
        const qint16 le = qToLittleEndian(samples.at(i));
        std::memcpy(out.data() + i * 2, &le, sizeof(le));
    }
    return out;
}

QList<qint16> unpackSamples(const QByteArray &pcm) {
    QList<qint16> out;
    out.reserve(pcm.size() / 2);
    for (qsizetype i = 0; i + 1 < pcm.size(); i += 2) {
        qint16 le = 0;
        std::memcpy(&le, pcm.constData() + i, sizeof(le));
        out.append(qFromLittleEndian(le));
    }
    return out;
}

int unusedLoopbackPort() {
    QTcpServer probe;
    if (!probe.listen(QHostAddress::LocalHost, 0)) return 0;
    const int port = probe.serverPort();
    probe.close();
    return port;
}

} // namespace

TEST_CASE("OpenAiRealtimeProtocol: connect request headers, secret redaction, and 16kHz -> 24kHz resampler",
          "[live][openai-realtime]") {
    const QString secret = u"sk-proj-TestRealtimeSecretKey9876543210"_s;

    const QUrl url = OpenAiRealtimeProtocol::defaultEndpointUrl(u"gpt-realtime"_s);
    CHECK(url.scheme() == u"wss"_s);
    CHECK(url.host() == u"api.openai.com"_s);
    CHECK(QUrlQuery(url).queryItemValue(u"model"_s) == u"gpt-realtime"_s);
    CHECK_FALSE(url.toString().contains(secret));

    LiveSessionConfig cfg;
    cfg.apiKey = secret;
    cfg.model = u"gpt-realtime"_s;
    const QNetworkRequest req = OpenAiRealtimeProtocol::buildConnectRequest(cfg);
    CHECK(req.rawHeader("Authorization") == QByteArray("Bearer ") + secret.toUtf8());
    CHECK(req.rawHeader("OpenAI-Beta") == QByteArray("realtime=v1"));
    CHECK_FALSE(req.url().toString().contains(secret));

    const QString leaked = u"HTTP 401 Bearer %1 url=wss://api.openai.com/v1/realtime?token=abc sk-live-AnotherSecret12345"_s
                               .arg(secret);
    const QString scrubbed = OpenAiRealtimeProtocol::redactSecrets(leaked, secret);
    CHECK_FALSE(scrubbed.contains(secret));
    CHECK_FALSE(scrubbed.contains(u"sk-live-AnotherSecret12345"_s));
    CHECK_FALSE(scrubbed.contains(u"token=abc"_s));
    CHECK(scrubbed.contains(u"[REDACTED]"_s));

    // Exact 2:3 resampler checks (empty, odd 1-sample edge case, DC preservation, linear ramp, extreme clamping).
    CHECK(OpenAiRealtimeProtocol::resamplePcm16kTo24k(QByteArray{}).isEmpty());
    CHECK(unpackSamples(OpenAiRealtimeProtocol::resamplePcm16kTo24k(packSamples({1234}))) == QList<qint16>{1234, 1234});

    const QList<qint16> dc(160, 12000);
    const QList<qint16> dcUp = unpackSamples(OpenAiRealtimeProtocol::resamplePcm16kTo24k(packSamples(dc)));
    REQUIRE(dcUp.size() == 240);
    for (const qint16 s : dcUp) CHECK(s == 12000);

    // Negative DC must preserve exact value without truncation-toward-zero bias.
    const QList<qint16> negDc(160, -1000);
    const QList<qint16> negDcUp = unpackSamples(OpenAiRealtimeProtocol::resamplePcm16kTo24k(packSamples(negDc)));
    REQUIRE(negDcUp.size() == 240);
    for (const qint16 s : negDcUp) CHECK(s == -1000);

    // Stateful streaming resampler handles arbitrary odd chunk sizes (161 + 159 = 320 -> exact 480 samples).
    OpenAiRealtimeProtocol::ResamplerState resampler;
    const QByteArray partA = OpenAiRealtimeProtocol::resamplePcm16kTo24k(packSamples(QList<qint16>(161, -2000)), resampler);
    const QByteArray partB = OpenAiRealtimeProtocol::resamplePcm16kTo24k(packSamples(QList<qint16>(159, -2000)), resampler);
    CHECK(unpackSamples(partA).size() + unpackSamples(partB).size() == 480);
    CHECK_FALSE(resampler.hasCarry);

    // Extreme Int16 boundary values must never overflow.
    const QList<qint16> extremes{-32768, 32767, -32768, 32767};
    const QList<qint16> extremesUp = unpackSamples(OpenAiRealtimeProtocol::resamplePcm16kTo24k(packSamples(extremes)));
    REQUIRE(extremesUp.size() == 6);
    CHECK(extremesUp.at(0) == -32768);
}

TEST_CASE("OpenAiRealtimeProtocol: outbound message builders and inbound server event parser",
          "[live][openai-realtime]") {
    LiveSessionConfig cfg;
    cfg.voiceName = u"coral"_s;
    cfg.systemInstruction = u"Act fast on desktop tasks."_s;
    cfg.requestAudioOutput = true;
    cfg.lowLatencyVad = true;
    cfg.tools = {ToolSpec{u"screen_act"_s, u"Click and type"_s, schema::object()}};

    const QJsonObject update = OpenAiRealtimeProtocol::buildSessionUpdateMessage(cfg);
    CHECK(update.value(u"type"_s).toString() == u"session.update"_s);
    const QJsonObject session = update.value(u"session"_s).toObject();
    CHECK(session.value(u"modalities"_s).toArray() == QJsonArray{u"audio"_s, u"text"_s});
    CHECK(session.value(u"voice"_s).toString() == u"coral"_s);
    CHECK(session.value(u"instructions"_s).toString() == u"Act fast on desktop tasks."_s);
    CHECK(session.value(u"turn_detection"_s).toObject().value(u"silence_duration_ms"_s).toInt() == 380);
    CHECK(session.value(u"turn_detection"_s).toObject().value(u"interrupt_response"_s).toBool() == true);
    REQUIRE(session.value(u"tools"_s).toArray().size() == 1);
    CHECK(session.value(u"tools"_s).toArray()[0].toObject().value(u"name"_s).toString() == u"screen_act"_s);

    // Text-only modality when Nexa's own voice is selected.
    cfg.requestAudioOutput = false;
    cfg.lowLatencyVad = false;
    const QJsonObject textSession =
        OpenAiRealtimeProtocol::buildSessionUpdateMessage(cfg).value(u"session"_s).toObject();
    CHECK(textSession.value(u"modalities"_s).toArray() == QJsonArray{u"text"_s});
    CHECK_FALSE(textSession.contains(u"voice"_s));
    CHECK(textSession.value(u"turn_detection"_s).toObject().value(u"silence_duration_ms"_s).toInt() == 650);

    // Inbound event decoding.
    const auto ready = OpenAiRealtimeProtocol::parseServerMessage(R"({"type":"session.created"})");
    REQUIRE(ready);
    CHECK(ready.value().kind == OpenAiRealtimeEvent::Kind::SessionReady);

    const QByteArray pcm("\x10\x20\x30\x40", 4);
    const auto audio = OpenAiRealtimeProtocol::parseServerMessage(
        QString(uR"({"type":"response.audio.delta","delta":"%1"})"_s)
            .arg(QString::fromLatin1(pcm.toBase64()))
            .toUtf8());
    REQUIRE(audio);
    CHECK(audio.value().kind == OpenAiRealtimeEvent::Kind::ModelAudio);
    CHECK(audio.value().audioPcm24k == pcm);

    const auto outTx = OpenAiRealtimeProtocol::parseServerMessage(
        R"({"type":"response.audio_transcript.delta","delta":"Clicking Save now."})");
    REQUIRE(outTx);
    CHECK(outTx.value().kind == OpenAiRealtimeEvent::Kind::OutputTranscript);
    CHECK(outTx.value().text == u"Clicking Save now."_s);

    const auto inTx = OpenAiRealtimeProtocol::parseServerMessage(
        R"({"type":"conversation.item.input_audio_transcription.completed","transcript":"click save"})");
    REQUIRE(inTx);
    CHECK(inTx.value().kind == OpenAiRealtimeEvent::Kind::InputTranscript);
    CHECK(inTx.value().text == u"click save"_s);

    const auto call = OpenAiRealtimeProtocol::parseServerMessage(
        R"({"type":"response.function_call_arguments.done","call_id":"fc_1","name":"screen_act","arguments":"{\"actions\":[{\"op\":\"click\",\"x\":10,\"y\":20}]}"})");
    REQUIRE(call);
    CHECK(call.value().kind == OpenAiRealtimeEvent::Kind::ToolCall);
    CHECK(call.value().toolCall.id == u"fc_1"_s);
    CHECK(call.value().toolCall.name == u"screen_act"_s);
    CHECK(call.value().toolCall.arguments.value(u"actions"_s).isArray());

    const auto bargeIn = OpenAiRealtimeProtocol::parseServerMessage(R"({"type":"input_audio_buffer.speech_started"})");
    REQUIRE(bargeIn);
    CHECK(bargeIn.value().kind == OpenAiRealtimeEvent::Kind::Interrupted);

    const auto done = OpenAiRealtimeProtocol::parseServerMessage(R"({"type":"response.done"})");
    REQUIRE(done);
    CHECK(done.value().kind == OpenAiRealtimeEvent::Kind::TurnComplete);

    // Failed response.done must surface as an Error rather than silently succeeding as TurnComplete.
    const auto doneFailed = OpenAiRealtimeProtocol::parseServerMessage(
        R"({"type":"response.done","response":{"status":"failed","status_details":{"type":"failed","error":{"code":"insufficient_quota","message":"You exceeded your current quota"}}}})");
    REQUIRE_FALSE(doneFailed);
    CHECK(doneFailed.error().code == ErrorCode::Http);
    CHECK(doneFailed.error().message.contains(u"quota"_s));

    // Recoverable protocol errors (barge-in race, audio-only input_image rejection) must NOT fail parsing.
    const auto nonFatalCancel = OpenAiRealtimeProtocol::parseServerMessage(
        R"({"type":"error","error":{"code":"response_cancel_not_active","message":"Cancellation failed: no active response found"}})");
    REQUIRE(nonFatalCancel);
    CHECK(nonFatalCancel.value().kind == OpenAiRealtimeEvent::Kind::RecoverableError);

    const auto nonFatalImg = OpenAiRealtimeProtocol::parseServerMessage(
        R"({"type":"error","error":{"code":"invalid_value","message":"Unsupported content type: input_image"}})");
    REQUIRE(nonFatalImg);
    CHECK(nonFatalImg.value().kind == OpenAiRealtimeEvent::Kind::RecoverableError);
    CHECK(OpenAiRealtimeProtocol::isImageUnsupportedError(nonFatalImg.value().errorCode, nonFatalImg.value().text));

    const auto errAuth = OpenAiRealtimeProtocol::parseServerMessage(
        R"({"type":"error","error":{"code":"invalid_api_key","message":"Incorrect API key"}})");
    REQUIRE_FALSE(errAuth);
    CHECK(errAuth.error().code == ErrorCode::Unauthorized);

    const auto errRate = OpenAiRealtimeProtocol::parseServerMessage(
        R"({"type":"error","error":{"code":"rate_limit_exceeded","message":"Too many requests"}})");
    REQUIRE_FALSE(errRate);
    CHECK(errRate.error().code == ErrorCode::Http);

    CHECK_FALSE(OpenAiRealtimeProtocol::parseServerMessage("{bad json"));
}

TEST_CASE("OpenAiRealtimeSession: full loopback handshake, audio/video/text/tools, interrupt, and zero secret leak",
          "[live][openai-realtime]") {
    MockOpenAiRealtimeServer server;
    REQUIRE(server.listen());

    const QString secret = u"sk-proj-LoopbackSecretKey123456789"_s;
    OpenAiRealtimeSession session;

    QSignalSpy connectedSpy(&session, &ILiveSession::connected);
    QSignalSpy audioSpy(&session, &ILiveSession::audioDeltaPcm24k);
    QSignalSpy outTxSpy(&session, &ILiveSession::outputTranscriptDelta);
    QSignalSpy inTxSpy(&session, &ILiveSession::inputTranscriptReceived);
    QSignalSpy toolSpy(&session, &ILiveSession::toolCallRequested);
    QSignalSpy interruptSpy(&session, &ILiveSession::interrupted);
    QSignalSpy doneSpy(&session, &ILiveSession::turnComplete);
    QSignalSpy disconnectedSpy(&session, &ILiveSession::disconnected);

    LiveSessionConfig cfg;
    cfg.apiKey = secret;
    cfg.endpointUrl = server.url();
    cfg.model = u"gpt-realtime"_s;
    cfg.voiceName = u"alloy"_s;
    cfg.systemInstruction = u"Be fast."_s;

    session.connectSession(cfg);
    // Buffer 16 kHz audio pre-ready to verify it flushes resampled to 24 kHz once Ready.
    session.sendAudioPcm16k(packSamples(QList<qint16>(160, 1000)));

    REQUIRE(server.waitForClient());
    CHECK(server.capturedAuthHeader() == QByteArray("Bearer ") + secret.toUtf8());
    CHECK(server.capturedBetaHeader() == QByteArray("realtime=v1"));
    REQUIRE(server.waitForMessageCount(1));
    CHECK(server.received().first().value(u"type"_s).toString() == u"session.update"_s);

    server.sendJson(QJsonObject{{u"type"_s, u"session.created"_s}});
    REQUIRE(QTest::qWaitFor([&] { return connectedSpy.count() == 1; }, 3000));
    CHECK(session.status() == LiveSessionStatus::Ready);

    // Pre-ready audio flushed as 24 kHz PCM16 (240 samples = 480 bytes).
    REQUIRE(server.waitForMessageCount(2));
    const QJsonObject audioMsg = server.received().at(1);
    CHECK(audioMsg.value(u"type"_s).toString() == u"input_audio_buffer.append"_s);
    CHECK(QByteArray::fromBase64(audioMsg.value(u"audio"_s).toString().toLatin1()).size() == 480);

    // Send screen frame & user text; sending a second screen frame deletes the first item first
    // so conversation history stays O(1) instead of leaking images indefinitely.
    const QByteArray fakeJpeg("\xFF\xD8\xFF\xE0" "IMG", 7);
    session.sendVideoFrameJpeg(fakeJpeg);
    session.sendVideoFrameJpeg(fakeJpeg);
    session.sendUserText(u"Click Settings"_s, true);
    REQUIRE(server.waitForMessageCount(7));
    const QJsonObject firstImg = server.received().at(2);
    const QString firstImgId = firstImg.value(u"item"_s).toObject().value(u"id"_s).toString();
    CHECK(firstImg.value(u"item"_s).toObject().value(u"content"_s).toArray()[0].toObject().value(u"type"_s).toString()
          == u"input_image"_s);
    CHECK_FALSE(firstImgId.isEmpty());
    CHECK(server.received().at(3).value(u"type"_s).toString() == u"conversation.item.delete"_s);
    CHECK(server.received().at(3).value(u"item_id"_s).toString() == firstImgId);
    CHECK(server.received().at(4).value(u"type"_s).toString() == u"conversation.item.create"_s);
    CHECK(server.received().at(5).value(u"type"_s).toString() == u"conversation.item.create"_s);
    CHECK(server.received().at(6).value(u"type"_s).toString() == u"response.create"_s);

    // Server sends audio, transcript, parallel tool calls, and turn complete.
    const QByteArray outPcm = packSamples({500, -500, 1000, -1000});
    server.sendJson(QJsonObject{{u"type"_s, u"conversation.item.input_audio_transcription.completed"_s},
                                {u"transcript"_s, u"Click Settings"_s}});
    server.sendJson(QJsonObject{{u"type"_s, u"response.audio.delta"_s},
                                {u"delta"_s, QString::fromLatin1(outPcm.toBase64())}});
    server.sendJson(QJsonObject{{u"type"_s, u"response.audio_transcript.delta"_s},
                                {u"delta"_s, u"Clicking Settings."_s}});
    server.sendJson(QJsonObject{{u"type"_s, u"response.function_call_arguments.done"_s},
                                {u"call_id"_s, u"call_9"_s},
                                {u"name"_s, u"screen_act"_s},
                                {u"arguments"_s, uR"({"actions":[{"op":"click","x":100,"y":200}]})"_s}});
    server.sendJson(QJsonObject{{u"type"_s, u"response.function_call_arguments.done"_s},
                                {u"call_id"_s, u"call_10"_s},
                                {u"name"_s, u"overlay_annotate"_s},
                                {u"arguments"_s, uR"({"kind":"box","x":10,"y":20})"_s}});
    server.sendJson(QJsonObject{{u"type"_s, u"response.done"_s}});

    REQUIRE(QTest::qWaitFor([&] { return doneSpy.count() == 1; }, 3000));
    REQUIRE(inTxSpy.count() == 1);
    REQUIRE(audioSpy.count() == 1);
    CHECK(audioSpy.first().first().toByteArray() == outPcm);
    REQUIRE(outTxSpy.count() == 1);
    CHECK(outTxSpy.first().first().toString() == u"Clicking Settings."_s);
    REQUIRE(toolSpy.count() == 2);
    const LiveToolCall receivedCall = qvariant_cast<LiveToolCall>(toolSpy.first().first());
    CHECK(receivedCall.id == u"call_9"_s);
    CHECK(receivedCall.name == u"screen_act"_s);

    // Parallel tool responses: first call submits output without premature response.create;
    // second call submits output + triggers response.create once all pending calls finish.
    const qsizetype beforeTools = server.received().size();
    session.sendToolResponse(u"call_9"_s, u"screen_act"_s, u"Clicked"_s, true,
                             ImageAttachment{fakeJpeg, u"image/jpeg"_s});
    REQUIRE(server.waitForMessageCount(beforeTools + 3)); // tool_output + delete prev img + new img (NO response.create yet)
    CHECK(server.received().last().value(u"type"_s).toString() != u"response.create"_s);

    session.sendToolResponse(u"call_10"_s, u"overlay_annotate"_s, u"Annotated"_s, true);
    REQUIRE(server.waitForMessageCount(beforeTools + 5)); // tool_output + response.create
    CHECK(server.received().last().value(u"type"_s).toString() == u"response.create"_s);

    // Active response interrupt over WebSocket sends ONLY response.cancel (never WebRTC-only output_audio_buffer.clear).
    const qsizetype beforeInterrupt = server.received().size();
    session.interrupt();
    REQUIRE(server.waitForMessageCount(beforeInterrupt + 1));
    CHECK(interruptSpy.count() == 1);
    CHECK(server.received().last().value(u"type"_s).toString() == u"response.cancel"_s);
    // Calling interrupt() again while idle must NOT emit a redundant response.cancel.
    session.interrupt();
    QTest::qWait(40);
    CHECK(server.received().size() == beforeInterrupt + 1);
    for (const QJsonObject &m : server.received()) {
        CHECK(m.value(u"type"_s).toString() != u"output_audio_buffer.clear"_s);
    }

    // Audio-only model rejecting input_image must degrade gracefully without killing the session.
    QSignalSpy liveFailSpy(&session, &ILiveSession::failed);
    server.sendJson(QJsonObject{
        {u"type"_s, u"error"_s},
        {u"error"_s, QJsonObject{{u"code"_s, u"invalid_value"_s},
                                 {u"message"_s, u"Unsupported content type: input_image"_s}}},
    });
    REQUIRE(QTest::qWaitFor([&] { return !session.imageInputSupported(); }, 2000));
    CHECK(liveFailSpy.isEmpty());
    CHECK(session.status() == LiveSessionStatus::Ready);
    const qsizetype beforeSuppressedImg = server.received().size();
    session.sendVideoFrameJpeg(fakeJpeg);
    QTest::qWait(40);
    CHECK(server.received().size() == beforeSuppressedImg);

    session.disconnectSession();
    REQUIRE(QTest::qWaitFor([&] { return disconnectedSpy.count() == 1; }, 3000));
    CHECK(session.status() == LiveSessionStatus::Disconnected);

    // ASan regression: destroying the session synchronously inside its own failed() signal must NOT UAF.
    {
        auto ephemeral = std::make_unique<OpenAiRealtimeSession>();
        QPointer<OpenAiRealtimeSession> watch(ephemeral.get());
        bool sawFatal = false;
        QObject::connect(ephemeral.get(), &ILiveSession::failed, ephemeral.get(), [&](const Error &) {
            sawFatal = true;
            ephemeral.reset(); // Synchronous destruction during handleServerPayload()!
        });
        ephemeral->connectSession(cfg);
        REQUIRE(server.waitForConnectionCount(2));
        server.sendJson(QJsonObject{{u"type"_s, u"session.created"_s}});
        REQUIRE(QTest::qWaitFor([&] { return watch && watch->status() == LiveSessionStatus::Ready; }, 3000));
        server.sendJson(QJsonObject{
            {u"type"_s, u"error"_s},
            {u"error"_s, QJsonObject{{u"code"_s, u"invalid_api_key"_s}, {u"message"_s, u"Invalid API key"_s}}},
        });
        REQUIRE(QTest::qWaitFor([&] { return sawFatal; }, 3000));
        CHECK(watch.isNull());
    }

    // Verify zero API-key leakage on connection error (Windows loopback SYN retries can exceed 3s,
    // so cap setup timeout and allow ample wait for either ConnectionRefused or Timeout).
    OpenAiRealtimeSession badSession;
    badSession.setSetupTimeoutMs(1500);
    QSignalSpy failedSpy(&badSession, &ILiveSession::failed);
    LiveSessionConfig badCfg;
    badCfg.apiKey = secret;
    badCfg.endpointUrl = u"ws://127.0.0.1:%1/ws?key=%2"_s.arg(unusedLoopbackPort()).arg(secret);
    badSession.connectSession(badCfg);
    REQUIRE(QTest::qWaitFor([&] { return failedSpy.count() == 1; }, 8000));
    const Error err = qvariant_cast<Error>(failedSpy.first().first());
    CHECK_FALSE(err.message.contains(secret));
}

TEST_CASE("OpenAiRealtimeSession: clearScreenContext evicts server image item and drops queued video frames",
          "[live][openai-realtime][privacy]") {
    MockOpenAiRealtimeServer server;
    REQUIRE(server.listen());

    const QByteArray fakeJpeg("\xFF\xD8\xFF\xE0" "SCR", 7);

    SECTION("Ready session evicts active nexa_scr_<N> item idempotently and clears backlogged pendingVideoFrame_") {
        OpenAiRealtimeSession session;
        session.setMaxVideoBacklogBytes(0);
        QSignalSpy connectedSpy(&session, &ILiveSession::connected);

        LiveSessionConfig cfg;
        cfg.apiKey = u"sk-proj-PrivacyBlindTestKey123456"_s;
        cfg.endpointUrl = server.url();
        cfg.model = u"gpt-realtime"_s;

        session.connectSession(cfg);
        REQUIRE(server.waitForClient());
        REQUIRE(server.waitForMessageCount(1));
        server.sendJson(QJsonObject{{u"type"_s, u"session.created"_s}});
        REQUIRE(QTest::qWaitFor([&] { return connectedSpy.count() == 1; }, 3000));

        // Send a large frame so bytesToWrite() > 0, queue two more frames into pendingVideoFrame_
        // (proving via droppedVideoFrames() >= 1 that the Ready backpressure queue is active),
        // then immediately blind the screen with clearScreenContext().
        const QByteArray frame1(128 * 1024, 'A');
        const QByteArray frame2(128 * 1024, 'B');
        const QByteArray frame3(128 * 1024, 'C');
        session.sendVideoFrameJpeg(frame1);
        session.sendVideoFrameJpeg(frame2);
        session.sendVideoFrameJpeg(frame3);
        CHECK(session.droppedVideoFrames() >= 1);
        session.clearScreenContext();

        // Server must receive: session.update (0), create nexa_scr_1 (1), delete nexa_scr_1 (2).
        // The queued frame3 must NEVER flush onto the wire!
        REQUIRE(server.waitForMessageCount(3));
        QTest::qWait(80);
        CHECK(server.received().size() == 3);
        const QString firstId =
            server.received().at(1).value(u"item"_s).toObject().value(u"id"_s).toString();
        CHECK(firstId == u"nexa_scr_1"_s);
        CHECK(server.received().at(2).value(u"type"_s).toString() == u"conversation.item.delete"_s);
        CHECK(server.received().at(2).value(u"item_id"_s).toString() == firstId);

        // Server reporting conversation_item_not_found / "Error deleting item" on delete is non-fatal.
        QSignalSpy failedSpy(&session, &ILiveSession::failed);
        server.sendJson(QJsonObject{
            {u"type"_s, u"error"_s},
            {u"error"_s,
             QJsonObject{{u"code"_s, u"conversation_item_not_found"_s},
                         {u"message"_s, u"Error deleting item: the item with id 'nexa_scr_1' does not exist."_s}}},
        });
        QTest::qWait(40);
        CHECK(failedSpy.isEmpty());
        CHECK(session.status() == LiveSessionStatus::Ready);

        // Calling clearScreenContext() again while already evicted must be a no-op (no duplicate delete).
        session.clearScreenContext();
        QTest::qWait(50);
        CHECK(server.received().size() == 3);

        // After unblinding, sending a fresh frame creates nexa_scr_2 directly without deleting nexa_scr_1 again.
        session.sendVideoFrameJpeg(fakeJpeg);
        REQUIRE(server.waitForMessageCount(4));
        CHECK(server.received().size() == 4);
        CHECK(server.received().at(3).value(u"type"_s).toString() == u"conversation.item.create"_s);
        CHECK(server.received().at(3).value(u"item"_s).toObject().value(u"id"_s).toString() == u"nexa_scr_2"_s);

        // A newer tool image sent while a backlogged video frame is pending discards the stale pending frame
        // so bytesWritten never overwrites the newer tool image.
        const qsizetype beforeTool = server.received().size();
        session.sendVideoFrameJpeg(frame1);
        session.sendVideoFrameJpeg(frame2); // backlogged while bytesToWrite() > 0
        session.sendToolResponse(u"call_img"_s, u"camera_snapshot"_s, u"Fresh camera"_s, true,
                                 ImageAttachment{fakeJpeg, u"image/jpeg"_s});
        // Expect: delete nexa_scr_2, create nexa_scr_3 (frame1), function_call_output, delete nexa_scr_3,
        // create nexa_scr_4 (tool image), response.create -> 6 messages; stale frame2 must NOT flush!
        REQUIRE(server.waitForMessageCount(beforeTool + 6));
        QTest::qWait(80);
        CHECK(server.received().size() == beforeTool + 6);
        CHECK(server.received().at(beforeTool + 4).value(u"type"_s).toString() == u"conversation.item.create"_s);
        CHECK(server.received().at(beforeTool + 4).value(u"item"_s).toObject().value(u"id"_s).toString()
              == u"nexa_scr_4"_s);

        session.disconnectSession();
        REQUIRE(QTest::qWaitFor([&] { return session.status() == LiveSessionStatus::Disconnected; }, 3000));
    }

    SECTION("Pre-ready queued video frame is cleared before session.created flushes it") {
        OpenAiRealtimeSession session;
        QSignalSpy connectedSpy(&session, &ILiveSession::connected);

        LiveSessionConfig cfg;
        cfg.apiKey = u"sk-proj-PreReadyBlindKey123456"_s;
        cfg.endpointUrl = server.url();
        cfg.model = u"gpt-realtime"_s;

        const qsizetype baseCount = server.received().size();
        session.connectSession(cfg);
        session.sendVideoFrameJpeg(fakeJpeg); // Queued in pendingVideoFrame_ while Connecting.
        session.clearScreenContext();         // Must discard pendingVideoFrame_ immediately.

        REQUIRE(server.waitForClient());
        REQUIRE(server.waitForMessageCount(baseCount + 1)); // session.update
        server.sendJson(QJsonObject{{u"type"_s, u"session.created"_s}});
        REQUIRE(QTest::qWaitFor([&] { return connectedSpy.count() == 1; }, 3000));
        QTest::qWait(80);

        // Only session.update was sent — zero image items or deletes leaked onto the wire.
        CHECK(server.received().size() == baseCount + 1);

        session.disconnectSession();
        REQUIRE(QTest::qWaitFor([&] { return session.status() == LiveSessionStatus::Disconnected; }, 3000));
    }
}
