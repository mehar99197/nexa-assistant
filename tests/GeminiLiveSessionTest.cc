// core/ai/GeminiLiveSession & voice/tts/LiveAudioPlayer: loopback QWebSocketServer tests covering
// the full Gemini Live handshake, bidirectional audio/video/text/tool exchange, binary & text
// server frames, interruption, clean disconnect, strict API-key redaction, and low-latency PCM
// playback / instant barge-in flushing.

#include "core/ai/GeminiLiveProtocol.h"
#include "core/ai/GeminiLiveSession.h"
#include "voice/tts/LiveAudioPlayer.h"

#include "QtStringMakers.h"

#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTest>
#include <QWebSocket>
#include <QWebSocketServer>
#include <QtEndian>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstring>
#include <memory>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

// Minimal in-process loopback Gemini Live mock WebSocket server for deterministic tests.
class MockGeminiLiveServer : public QObject {
public:
    MockGeminiLiveServer()
        : server_(u"mock-gemini-live"_s, QWebSocketServer::NonSecureMode) {
        connect(&server_, &QWebSocketServer::newConnection, this, [this] {
            while (QWebSocket *raw = server_.nextPendingConnection()) {
                client_ = raw;
                capturedApiKeyHeader_ = raw->request().rawHeader("x-goog-api-key");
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

    ~MockGeminiLiveServer() override {
        if (client_) client_->abort();
        server_.close();
    }

    bool listen() { return server_.listen(QHostAddress::LocalHost, 0); }

    QString url() const {
        return u"ws://127.0.0.1:%1/ws/test"_s.arg(server_.serverPort());
    }

    bool waitForClient(int timeoutMs = 3000) const {
        return QTest::qWaitFor([this] { return client_ != nullptr; }, timeoutMs);
    }

    bool waitForMessageCount(qsizetype count, int timeoutMs = 3000) const {
        return QTest::qWaitFor([this, count] { return received_.size() >= count; }, timeoutMs);
    }

    void sendTextJson(const QJsonObject &obj) {
        if (!client_) return;
        client_->sendTextMessage(QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)));
    }

    void sendBinaryJson(const QJsonObject &obj) {
        if (!client_) return;
        client_->sendBinaryMessage(QJsonDocument(obj).toJson(QJsonDocument::Compact));
    }

    void closeClient(QWebSocketProtocol::CloseCode code, const QString &reason = {}) {
        if (client_) client_->close(code, reason);
    }

    const QList<QJsonObject> &received() const { return received_; }
    QByteArray capturedApiKeyHeader() const { return capturedApiKeyHeader_; }
    QUrl capturedRequestUrl() const { return capturedRequestUrl_; }

private:
    QWebSocketServer server_;
    QWebSocket *client_{nullptr};
    QList<QJsonObject> received_;
    QByteArray capturedApiKeyHeader_;
    QUrl capturedRequestUrl_;
};

int unusedLoopbackPort() {
    QTcpServer probe;
    if (!probe.listen(QHostAddress::LocalHost, 0)) return 0;
    const int port = probe.serverPort();
    probe.close();
    return port;
}

QByteArray sinePcm16(int sampleRate, int durationMs, double amplitude) {
    const int count = sampleRate * durationMs / 1000;
    QByteArray out(count * 2, '\0');
    constexpr double kTwoPi = 6.28318530717958647692;
    for (int i = 0; i < count; ++i) {
        const double s = std::sin(kTwoPi * 440.0 * double(i) / double(sampleRate));
        const auto val = qint16(std::clamp(s * amplitude * 32767.0, -32768.0, 32767.0));
        const qint16 le = qToLittleEndian(val);
        std::memcpy(out.data() + i * 2, &le, sizeof(le));
    }
    return out;
}

} // namespace

TEST_CASE("GeminiLiveSession: full handshake, streaming audio/video/text/tools, interrupt, and clean disconnect") {
    MockGeminiLiveServer server;
    REQUIRE(server.listen());

    const QString apiKey = u"AIzaSyLoopbackSecretKey000111222"_s;

    GeminiLiveSession session;
    CHECK(session.status() == LiveSessionStatus::Disconnected);
    CHECK(session.providerName() == u"Gemini Live"_s);

    QSignalSpy statusSpy(&session, &ILiveSession::statusChanged);
    QSignalSpy connectedSpy(&session, &ILiveSession::connected);
    QSignalSpy disconnectedSpy(&session, &ILiveSession::disconnected);
    QSignalSpy audioSpy(&session, &ILiveSession::audioDeltaPcm24k);
    QSignalSpy outTxSpy(&session, &ILiveSession::outputTranscriptDelta);
    QSignalSpy inTxSpy(&session, &ILiveSession::inputTranscriptReceived);
    QSignalSpy toolSpy(&session, &ILiveSession::toolCallRequested);
    QSignalSpy cancelToolSpy(&session, &ILiveSession::toolCallCancelled);
    QSignalSpy turnCompleteSpy(&session, &ILiveSession::turnComplete);
    QSignalSpy interruptedSpy(&session, &ILiveSession::interrupted);
    QSignalSpy failedSpy(&session, &ILiveSession::failed);
    QSignalSpy goAwaySpy(&session, &GeminiLiveSession::goAwayReceived);

    LiveSessionConfig config;
    config.apiKey = apiKey;
    config.endpointUrl = server.url();
    config.model = u"gemini-2.5-flash-native-audio-preview-12-2025"_s;
    config.voiceName = u"Aoede"_s;
    config.systemInstruction = u"Help the user live."_s;
    config.tools = {ToolSpec{.name = u"screen_act"_s, .description = u"Act on screen"_s,
                             .parameters = schema::object({{u"x"_s, schema::integer(u"X"_s, 0, 4000)}}, {u"x"_s})}};

    session.connectSession(config);
    CHECK(session.status() == LiveSessionStatus::Connecting);

    // Pre-ready buffering: queue audio, multiple video frames (stale ones dropped), and user text.
    const QByteArray preAudio("\x01\x02\x03\x04", 4);
    const QByteArray staleFrame("STALE_JPEG");
    const QByteArray freshFrame("FRESH_JPEG");
    session.sendAudioPcm16k(preAudio);
    session.sendVideoFrameJpeg(staleFrame);
    session.sendVideoFrameJpeg(freshFrame);
    session.sendUserText(u"What is on my screen?"_s, true);
    CHECK(session.droppedVideoFrames() == 1);

    // Wait for server to receive handshake + setup message.
    REQUIRE(server.waitForClient());
    REQUIRE(server.waitForMessageCount(1));
    CHECK(server.capturedApiKeyHeader() == apiKey.toUtf8());
    CHECK_FALSE(server.capturedRequestUrl().toString().contains(apiKey));

    const QJsonObject setupMsg = server.received().at(0);
    REQUIRE(setupMsg.contains(u"setup"_s));
    CHECK(setupMsg.value(u"setup"_s).toObject().value(u"model"_s).toString()
          == u"models/gemini-2.5-flash-native-audio-preview-12-2025"_s);
    CHECK(session.status() == LiveSessionStatus::Connecting);
    CHECK(connectedSpy.isEmpty());

    // Server replies setupComplete as a binary UTF-8 JSON frame (matching real Google Gemini Live).
    server.sendBinaryJson(QJsonObject{{u"setupComplete"_s, QJsonObject{}}});
    REQUIRE(connectedSpy.wait(3000));
    CHECK(session.status() == LiveSessionStatus::Ready);

    // Pre-ready buffered messages should flush: audio + fresh video + user text (total 4 messages).
    REQUIRE(server.waitForMessageCount(4));
    CHECK(QByteArray::fromBase64(
              server.received()[1].value(u"realtimeInput"_s).toObject().value(u"audio"_s).toObject().value(u"data"_s).toString().toLatin1())
          == preAudio);
    CHECK(QByteArray::fromBase64(
              server.received()[2].value(u"realtimeInput"_s).toObject().value(u"video"_s).toObject().value(u"data"_s).toString().toLatin1())
          == freshFrame);
    CHECK(server.received()[3]
              .value(u"clientContent"_s)
              .toObject()
              .value(u"turns"_s)
              .toArray()[0]
              .toObject()
              .value(u"parts"_s)
              .toArray()[0]
              .toObject()
              .value(u"text"_s)
              .toString()
          == u"What is on my screen?"_s);

    // Server sends input transcription, binary PCM 24k audio, output transcription, and tool call.
    server.sendTextJson(QJsonObject{
        {u"serverContent"_s, QJsonObject{{u"inputTranscription"_s, QJsonObject{{u"text"_s, u"click save"_s}}}}}});
    REQUIRE(inTxSpy.wait(3000));
    CHECK(inTxSpy.first().at(0).toString() == u"click save"_s);

    const QByteArray pcm24k("\xAA\xBB\xCC\xDD\xEE\xFF", 6);
    server.sendBinaryJson(QJsonObject{
        {u"serverContent"_s,
         QJsonObject{{u"modelTurn"_s,
                      QJsonObject{{u"parts"_s,
                                   QJsonArray{QJsonObject{
                                       {u"inlineData"_s,
                                        QJsonObject{{u"mimeType"_s, u"audio/pcm;rate=24000"_s},
                                                    {u"data"_s, QString::fromLatin1(pcm24k.toBase64())}}}}}}}},
                     {u"outputTranscription"_s, QJsonObject{{u"text"_s, u"Clicking Save."_s}}}}}});
    REQUIRE(QTest::qWaitFor([&] { return audioSpy.count() == 1 && outTxSpy.count() == 1; }, 3000));
    CHECK(audioSpy.first().at(0).toByteArray() == pcm24k);
    CHECK(outTxSpy.first().at(0).toString() == u"Clicking Save."_s);

    // Server requests a tool call.
    server.sendBinaryJson(QJsonObject{
        {u"toolCall"_s,
         QJsonObject{{u"functionCalls"_s,
                      QJsonArray{QJsonObject{{u"id"_s, u"call-42"_s},
                                             {u"name"_s, u"screen_act"_s},
                                             {u"args"_s, QJsonObject{{u"x"_s, 320}}}}}}}}});
    REQUIRE(toolSpy.wait(3000));
    const LiveToolCall receivedCall = toolSpy.first().at(0).value<LiveToolCall>();
    CHECK(receivedCall.id == u"call-42"_s);
    CHECK(receivedCall.name == u"screen_act"_s);
    CHECK(receivedCall.arguments.value(u"x"_s).toInt() == 320);

    // Client responds with tool result + attached post-action screenshot.
    const ImageAttachment postShot{.data = QByteArray("POST_ACTION_JPEG"), .mimeType = u"image/jpeg"_s};
    session.sendToolResponse(u"call-42"_s, u"screen_act"_s, u"Clicked at 320"_s, true, postShot);
    REQUIRE(server.waitForMessageCount(6));
    const QJsonObject toolResp =
        server.received()[4].value(u"toolResponse"_s).toObject().value(u"functionResponses"_s).toArray()[0].toObject();
    CHECK(toolResp.value(u"id"_s).toString() == u"call-42"_s);
    CHECK(toolResp.value(u"name"_s).toString() == u"screen_act"_s);
    CHECK(toolResp.value(u"response"_s).toObject().value(u"result"_s).toString() == u"Clicked at 320"_s);
    CHECK(QByteArray::fromBase64(
              server.received()[5].value(u"realtimeInput"_s).toObject().value(u"video"_s).toObject().value(u"data"_s).toString().toLatin1())
          == postShot.data);

    // Tool cancellation, turnComplete, and goAway.
    server.sendTextJson(QJsonObject{{u"toolCallCancellation"_s, QJsonObject{{u"ids"_s, QJsonArray{u"call-99"_s}}}}});
    REQUIRE(cancelToolSpy.wait(3000));
    CHECK(cancelToolSpy.first().at(0).toStringList() == QStringList{u"call-99"_s});

    server.sendTextJson(QJsonObject{{u"serverContent"_s, QJsonObject{{u"turnComplete"_s, true}}}});
    REQUIRE(turnCompleteSpy.wait(3000));

    server.sendTextJson(QJsonObject{{u"goAway"_s, QJsonObject{{u"timeLeft"_s, u"20s"_s}}}});
    REQUIRE(goAwaySpy.wait(3000));
    CHECK(goAwaySpy.first().at(0).toString() == u"20s"_s);

    // Server-initiated barge-in interruption.
    server.sendTextJson(QJsonObject{{u"serverContent"_s, QJsonObject{{u"interrupted"_s, true}}}});
    REQUIRE(interruptedSpy.wait(3000));
    CHECK(interruptedSpy.count() == 1);

    // Client-initiated interrupt sends turnComplete message, emits interrupted once, and dedupes echo.
    session.interrupt();
    CHECK(interruptedSpy.count() == 2);
    REQUIRE(server.waitForMessageCount(7));
    CHECK(server.received()[6].value(u"clientContent"_s).toObject().value(u"turnComplete"_s).toBool() == true);
    server.sendTextJson(QJsonObject{{u"serverContent"_s, QJsonObject{{u"interrupted"_s, true}}}});
    QTest::qWait(80);
    CHECK(interruptedSpy.count() == 2);

    // Clean disconnect must NOT emit any spurious failed() signal.
    session.disconnectSession();
    REQUIRE(QTest::qWaitFor([&] { return session.status() == LiveSessionStatus::Disconnected; }, 3000));
    CHECK(disconnectedSpy.count() == 1);
    CHECK(failedSpy.isEmpty());
}

TEST_CASE("GeminiLiveSession: zero API key leakage across connection, server, and close errors") {
    const QString secret = u"AIzaSyNeverLeakThisKey9876543210"_s;

    SECTION("Connection refused with key in custom URL never exposes key") {
        const int deadPort = unusedLoopbackPort();
        REQUIRE(deadPort > 0);

        GeminiLiveSession session;
        QSignalSpy failedSpy(&session, &ILiveSession::failed);

        LiveSessionConfig cfg;
        cfg.apiKey = secret;
        cfg.endpointUrl = u"ws://127.0.0.1:%1/ws?key=%2"_s.arg(deadPort).arg(secret);
        session.connectSession(cfg);

        REQUIRE(failedSpy.wait(5000));
        const Error err = failedSpy.first().at(0).value<Error>();
        CHECK(err.code == ErrorCode::ConnectionRefused);
        CHECK(session.status() == LiveSessionStatus::Error);
        CHECK(failedSpy.count() == 1);
        CHECK_FALSE(err.message.contains(secret));
        CHECK_FALSE(err.message.contains(u"AIzaSy"_s));
    }

    SECTION("Server JSON error echoing API key is redacted") {
        MockGeminiLiveServer server;
        REQUIRE(server.listen());

        GeminiLiveSession session;
        QSignalSpy failedSpy(&session, &ILiveSession::failed);

        LiveSessionConfig cfg;
        cfg.apiKey = secret;
        cfg.endpointUrl = server.url();
        session.connectSession(cfg);
        REQUIRE(server.waitForMessageCount(1));

        server.sendTextJson(QJsonObject{
            {u"error"_s, QJsonObject{{u"code"_s, 401},
                                     {u"message"_s, u"Rejected key %1 on ?key=%1"_s.arg(secret)}}}});
        REQUIRE(failedSpy.wait(3000));
        const Error err = failedSpy.first().at(0).value<Error>();
        CHECK(err.code == ErrorCode::Unauthorized);
        CHECK_FALSE(err.message.contains(secret));
        CHECK(err.message.contains(u"[REDACTED]"_s));
    }

    SECTION("Server policy close echoing API key is redacted") {
        MockGeminiLiveServer server;
        REQUIRE(server.listen());

        GeminiLiveSession session;
        QSignalSpy failedSpy(&session, &ILiveSession::failed);

        LiveSessionConfig cfg;
        cfg.apiKey = secret;
        cfg.endpointUrl = server.url();
        session.connectSession(cfg);
        REQUIRE(server.waitForMessageCount(1));

        server.closeClient(QWebSocketProtocol::CloseCodePolicyViolated,
                           u"Invalid API key %1"_s.arg(secret));
        REQUIRE(failedSpy.wait(3000));
        const Error err = failedSpy.first().at(0).value<Error>();
        CHECK(err.code == ErrorCode::Unauthorized);
        CHECK_FALSE(err.message.contains(secret));
    }

    SECTION("Setup handshake timeout reports ErrorCode::Timeout") {
        MockGeminiLiveServer server;
        REQUIRE(server.listen());

        GeminiLiveSession session;
        session.setSetupTimeoutMs(150);
        QSignalSpy failedSpy(&session, &ILiveSession::failed);

        LiveSessionConfig cfg;
        cfg.apiKey = secret;
        cfg.endpointUrl = server.url();
        session.connectSession(cfg);

        REQUIRE(failedSpy.wait(3000));
        const Error err = failedSpy.first().at(0).value<Error>();
        CHECK(err.code == ErrorCode::Timeout);
        CHECK_FALSE(err.message.contains(secret));
    }

    SECTION("Default endpoint without API key fails immediately with Unauthorized") {
        GeminiLiveSession session;
        QSignalSpy failedSpy(&session, &ILiveSession::failed);

        LiveSessionConfig cfg;
        session.connectSession(cfg);
        REQUIRE(failedSpy.count() == 1);
        CHECK(failedSpy.first().at(0).value<Error>().code == ErrorCode::Unauthorized);
        CHECK(session.status() == LiveSessionStatus::Error);
    }
}

TEST_CASE("LiveAudioPlayer: level calculation, streaming playback, and instant barge-in flush") {
    SECTION("computeLevel maps silence to 0 and loud tone near 1 safely") {
        CHECK(LiveAudioPlayer::computeLevel({}) == 0.0);
        CHECK(LiveAudioPlayer::computeLevel(QByteArray(1, '\x7F')) == 0.0);

        const QByteArray silence(960, '\0');
        CHECK(LiveAudioPlayer::computeLevel(silence) == 0.0);

        const QByteArray quiet = sinePcm16(24'000, 20, 0.02);
        const QByteArray loud = sinePcm16(24'000, 20, 0.8);
        const double quietLvl = LiveAudioPlayer::computeLevel(quiet);
        const double loudLvl = LiveAudioPlayer::computeLevel(loud);
        CHECK(quietLvl > 0.0);
        CHECK(quietLvl < loudLvl);
        CHECK(loudLvl > 0.9);
        CHECK(loudLvl <= 1.0);
    }

    SECTION("Streaming push, level updates, volume clamping, and immediate flush in headless fallback") {
        LiveAudioPlayer player;
        player.setSilentFallbackForced(true);

        player.setVolume(-0.5);
        CHECK(player.volume() == Catch::Approx(0.0));
        player.setVolume(2.0);
        CHECK(player.volume() == Catch::Approx(1.0));
        player.setVolume(0.6);
        CHECK(player.volume() == Catch::Approx(0.6));

        QSignalSpy startedSpy(&player, &LiveAudioPlayer::started);
        QSignalSpy stoppedSpy(&player, &LiveAudioPlayer::stopped);
        QSignalSpy levelSpy(&player, &LiveAudioPlayer::levelChanged);

        // Push 400 ms of audible 24 kHz PCM so playback is active and mid-stream when flushed.
        player.pushPcm24k(sinePcm16(24'000, 400, 0.7));
        CHECK(player.isPlaying());
        CHECK(startedSpy.count() == 1);
        CHECK(player.queuedBytes() > 0);
        CHECK(player.currentLevel() > 0.0);
        CHECK_FALSE(levelSpy.isEmpty());

        // Mid-syllable barge-in flush silences and clears immediately.
        player.flush();
        CHECK_FALSE(player.isPlaying());
        CHECK(player.queuedBytes() == 0);
        CHECK(player.currentLevel() == Catch::Approx(0.0));
        CHECK(stoppedSpy.count() == 1);

        // Calling flush again while already idle does not emit duplicate stopped().
        player.flush();
        CHECK(stoppedSpy.count() == 1);

        // Short chunk drains naturally and emits stopped().
        player.pushPcm24k(sinePcm16(24'000, 20, 0.5));
        CHECK(player.isPlaying());
        CHECK(startedSpy.count() == 2);
        REQUIRE(stoppedSpy.wait(1000));
        CHECK_FALSE(player.isPlaying());
        CHECK(player.currentLevel() == Catch::Approx(0.0));
    }

    SECTION("Auto audio-device mode handles muted playback and immediate flush safely") {
        LiveAudioPlayer player;
        player.setVolume(0.0);
        QSignalSpy startedSpy(&player, &LiveAudioPlayer::started);
        QSignalSpy stoppedSpy(&player, &LiveAudioPlayer::stopped);

        player.pushPcm24k(sinePcm16(24'000, 120, 0.4));
        CHECK(player.isPlaying());
        CHECK(startedSpy.count() == 1);

        QTest::qWait(25);
        player.flush();
        CHECK_FALSE(player.isPlaying());
        CHECK(player.queuedBytes() == 0);
        CHECK(stoppedSpy.count() == 1);
    }
}

TEST_CASE("GeminiLiveSession: adaptive video backpressure drops stale frames while Ready") {
    MockGeminiLiveServer server;
    REQUIRE(server.listen());

    GeminiLiveSession session;
    session.setMaxVideoBacklogBytes(0);
    QSignalSpy connectedSpy(&session, &ILiveSession::connected);

    LiveSessionConfig cfg;
    cfg.apiKey = u"AIzaSyBackpressureTestKey123456"_s;
    cfg.endpointUrl = server.url();
    session.connectSession(cfg);

    REQUIRE(server.waitForMessageCount(1));
    server.sendTextJson(QJsonObject{{u"setupComplete"_s, QJsonObject{}}});
    REQUIRE(connectedSpy.wait(3000));

    // Blast several large frames back-to-back without yielding to the event loop:
    // bytesToWrite() > 0 triggers backpressure so intermediate frames are dropped and only the newest flushes.
    const QByteArray payloadA(128 * 1024, 'A');
    const QByteArray payloadB(128 * 1024, 'B');
    const QByteArray payloadC(128 * 1024, 'C');
    const QByteArray payloadD(128 * 1024, 'D');
    session.sendVideoFrameJpeg(payloadA);
    session.sendVideoFrameJpeg(payloadB);
    session.sendVideoFrameJpeg(payloadC);
    session.sendVideoFrameJpeg(payloadD);

    CHECK(session.droppedVideoFrames() >= 2);
    // Setup (1) + first frame (A) + latest deferred frame (D) arrive cleanly without lag.
    REQUIRE(server.waitForMessageCount(3));
    const QByteArray lastReceived = QByteArray::fromBase64(
        server.received().last().value(u"realtimeInput"_s).toObject().value(u"video"_s).toObject().value(u"data"_s).toString().toLatin1());
    CHECK(lastReceived == payloadD);

    session.disconnectSession();
    REQUIRE(QTest::qWaitFor([&] { return session.status() == LiveSessionStatus::Disconnected; }, 3000));
}

TEST_CASE("GeminiLiveSession: clearScreenContext drops queued video frames immediately", "[live][gemini][privacy]") {
    MockGeminiLiveServer server;
    REQUIRE(server.listen());

    GeminiLiveSession session;
    session.setMaxVideoBacklogBytes(0);
    QSignalSpy connectedSpy(&session, &ILiveSession::connected);

    LiveSessionConfig cfg;
    cfg.apiKey = u"AIzaSyPrivacyClearKey12345678"_s;
    cfg.endpointUrl = server.url();
    session.connectSession(cfg);
    // Queue a pre-ready video frame while Connecting, then clear it before setupComplete.
    session.sendVideoFrameJpeg(QByteArray("\xFF\xD8\xFF\xE0" "PRE", 7));
    session.clearScreenContext();

    REQUIRE(server.waitForMessageCount(1)); // setup
    server.sendTextJson(QJsonObject{{u"setupComplete"_s, QJsonObject{}}});
    REQUIRE(connectedSpy.wait(3000));
    QTest::qWait(60);
    CHECK(server.received().size() == 1);

    // Backlogged frame while Ready is also dropped when clearScreenContext() is invoked.
    // Queue two backlogged frames (B, C) to prove via droppedVideoFrames() >= 1 that backpressure held a frame.
    session.sendVideoFrameJpeg(QByteArray(128 * 1024, 'A'));
    session.sendVideoFrameJpeg(QByteArray(128 * 1024, 'B'));
    session.sendVideoFrameJpeg(QByteArray(128 * 1024, 'C'));
    CHECK(session.droppedVideoFrames() >= 1);
    session.clearScreenContext();
    REQUIRE(server.waitForMessageCount(2));
    QTest::qWait(80);
    CHECK(server.received().size() == 2); // Only frame A sent; queued frame C dropped!

    session.disconnectSession();
    REQUIRE(QTest::qWaitFor([&] { return session.status() == LiveSessionStatus::Disconnected; }, 3000));
}
