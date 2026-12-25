// Android Direct Phone Live via Nexa AI managed relay:
// - Strictly fail-closed Pro/Team entitlement gating (signed-out, null-account, signed-in Free JWT, mid-session revoke)
// - Zero third-party API keys needed for Pro/Team users (no Gemini or OpenAI key)
// - Full /api/assistant/v1 SSE chat streaming, camera vision attachment, X-Nexa-Remaining quota sync,
//   TTS WAV synthesis + 24 kHz resampling, VAD + STT transcription + bilingual voice control, graceful 404 degradation
// - 360px narrow Android phone layout fit for LivePage (Nexa AI pill) and Setup page

#include "android/ChatPage.h"
#include "android/LivePage.h"
#include "android/NexaAiLiveSession.h"
#include "android/PairPage.h"
#include "android/PhoneLiveController.h"
#include "android/PhoneSettings.h"
#include "android/PhoneWindow.h"
#include "android/Recorder.h"
#include "android/SpeechPlayer.h"
#include "core/account/AccountManager.h"
#include "core/account/CredentialStore.h"
#include "remote/RemoteClient.h"
#include "ui/NexaTheme.h"
#include "voice/Wav.h"

#include "LicenseTestUtil.h"
#include "QtStringMakers.h"

#include <QApplication>
#include <QBuffer>
#include <QDateTime>
#include <QHostAddress>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QStackedWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>
#include <QtEndian>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstring>
#include <functional>
#include <memory>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

class MockRelayServer {
public:
    struct Reply {
        int status{200};
        QByteArray contentType{"application/json"};
        QByteArray body;
        QList<QPair<QByteArray, QByteArray>> headers;
    };

    struct RecordedRequest {
        QByteArray method;
        QString path;
        QByteArray body;
        QByteArray auth;
    };

    using Handler = std::function<Reply(const RecordedRequest &)>;

    explicit MockRelayServer(Handler handler) : handler_(std::move(handler)) {
        REQUIRE(server_.listen(QHostAddress::LocalHost, 0));
        QObject::connect(&server_, &QTcpServer::newConnection, &server_, [this] {
            while (QTcpSocket *sock = server_.nextPendingConnection()) {
                auto buf = std::make_shared<QByteArray>();
                QObject::connect(sock, &QTcpSocket::readyRead, sock, [this, sock, buf] {
                    buf->append(sock->readAll());
                    const qsizetype hdrEnd = buf->indexOf("\r\n\r\n");
                    if (hdrEnd < 0) return;
                    const QByteArray head = buf->left(hdrEnd);
                    qsizetype len = 0;
                    QByteArray auth;
                    for (const QByteArray &line : head.split('\n')) {
                        const qsizetype c = line.indexOf(':');
                        if (c <= 0) continue;
                        const QByteArray k = line.left(c).trimmed().toLower();
                        if (k == "content-length") len = line.mid(c + 1).trimmed().toLongLong();
                        else if (k == "authorization") auth = line.mid(c + 1).trimmed();
                    }
                    if (buf->size() < hdrEnd + 4 + len) return;
                    const QList<QByteArray> parts = head.split('\n').first().trimmed().split(' ');
                    RecordedRequest req{
                        .method = parts.value(0),
                        .path = QString::fromUtf8(parts.value(1)),
                        .body = buf->mid(hdrEnd + 4, len),
                        .auth = auth,
                    };
                    requests.append(req);
                    const Reply res = handler_(req);
                    QByteArray out = "HTTP/1.1 " + QByteArray::number(res.status)
                        + (res.status < 400 ? " OK\r\n" : " Error\r\n")
                        + "Content-Type: " + res.contentType + "\r\n"
                        + "Content-Length: " + QByteArray::number(res.body.size()) + "\r\n";
                    for (const auto &[hk, hv] : res.headers) {
                        out += hk + ": " + hv + "\r\n";
                    }
                    out += "Connection: close\r\n\r\n" + res.body;
                    sock->write(out);
                    sock->flush();
                    sock->disconnectFromHost();
                });
            }
        });
    }

    QString licenseValidateUrl() const {
        return u"http://127.0.0.1:%1/api/license/validate"_s.arg(server_.serverPort());
    }

    QList<RecordedRequest> requests;

private:
    QTcpServer server_;
    Handler handler_;
};

QByteArray okEnvelope(const QJsonObject &data) {
    return QJsonDocument(QJsonObject{{u"ok"_s, true}, {u"data"_s, data}}).toJson(QJsonDocument::Compact);
}

QByteArray makeTonePcm16k(int durationMs, double amplitude = 0.35) {
    const qsizetype samples = qsizetype(16'000) * durationMs / 1000;
    QByteArray out(samples * 2, Qt::Uninitialized);
    for (qsizetype i = 0; i < samples; ++i) {
        const double t = double(i) / 16'000.0;
        const qint16 s = qToLittleEndian(qint16(std::lround(std::sin(2.0 * 3.1415926535 * 440.0 * t) * amplitude * 32767.0)));
        std::memcpy(out.data() + i * 2, &s, sizeof(s));
    }
    return out;
}

QByteArray makeSilencePcm16k(int durationMs) {
    return QByteArray(qsizetype(16'000) * 2 * durationMs / 1000, '\0');
}

QByteArray makeTinyWav24k() {
    QByteArray pcm(2400 * 2, '\0'); // 100 ms at 24 kHz mono
    for (qsizetype i = 0; i < 2400; ++i) {
        const qint16 s = qToLittleEndian(qint16((i % 20 < 10) ? 4000 : -4000));
        std::memcpy(pcm.data() + i * 2, &s, sizeof(s));
    }
    return wav::encode(PcmAudio{.samples = pcm, .sampleRate = 24'000, .channels = 1});
}

QByteArray makeTinyJpeg() {
    QImage img(64, 48, QImage::Format_RGB888);
    img.fill(QColor(0x20, 0x60, 0xa0));
    QByteArray jpeg;
    QBuffer buf(&jpeg);
    buf.open(QIODevice::WriteOnly);
    REQUIRE(img.save(&buf, "JPEG", 75));
    return jpeg;
}

} // namespace

TEST_CASE("Android Nexa AI Live fails closed for null account, signed-out user, and signed-in Free-plan user",
          "[live][android][account]") {
    credentialstore::clearForTesting();
    const auto cleanup = qScopeGuard([] {
        credentialstore::clearForTesting();
        qunsetenv("NEXA_LICENSE_API_URL");
        qunsetenv("NEXA_ALLOW_INSECURE_LICENSE_API");
    });

    SECTION("Null AccountManager fails closed everywhere") {
        Recorder recorder;
        PhoneLiveController ctrl(&recorder, nullptr);
        CHECK_FALSE(ctrl.hasProEntitlement());
        CHECK_FALSE(ctrl.isNexaAiReady());
        QSignalSpy errSpy(&ctrl, &PhoneLiveController::errorOccurred);
        ctrl.startNexaAi(u"nexa-fast"_s, u"troy"_s);
        CHECK_FALSE(ctrl.isActive());
        REQUIRE(errSpy.size() == 1);
        CHECK(errSpy.first().first().toString().contains(u"Pro"_s));

        NexaAiLiveSession session(nullptr);
        CHECK_FALSE(session.isEntitled());
        QSignalSpy failSpy(&session, &ILiveSession::failed);
        session.connectSession(LiveSessionConfig{});
        CHECK(session.status() == LiveSessionStatus::Error);
        REQUIRE(failSpy.size() == 1);
        CHECK(failSpy.first().first().value<Error>().code == ErrorCode::Unauthorized);
    }

    SECTION("Signed-out user and signed-in Free-plan user with valid Ed25519 Free JWT cannot use Nexa AI Live") {
        QTemporaryDir dir;
        REQUIRE(dir.isValid());
        const QString accountPath = dir.filePath(u"account.ini"_s);
        const QString fp = AccountManager::deviceFingerprint(accountPath);
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        const QString freeJwt = test::signAssistantJwt(
            u"free"_s, fp, now, now + 86400,
            QJsonObject{{u"nexaAi"_s, false}, {u"nexaAiMonthlyRequests"_s, 0}, {u"seats"_s, 1}},
            u"assistant"_s, test::devSeed(), 42);

        int assistantApiHits = 0;
        MockRelayServer server([&](const MockRelayServer::RecordedRequest &req) -> MockRelayServer::Reply {
            if (req.path.startsWith(u"/api/assistant/v1"_s)) {
                ++assistantApiHits;
                return {403, "application/json", R"({"ok":false,"error":{"code":"AI_NOT_ENTITLED","message":"Pro required"}})"};
            }
            if (req.path == u"/api/device/code"_s) {
                return {200, "application/json", okEnvelope({
                    {u"deviceCode"_s, u"dev-free"_s},
                    {u"userCode"_s, u"FREE-1234"_s},
                    {u"verificationUrl"_s, u"https://nexadownloadmanager.com/activate"_s},
                    {u"expiresIn"_s, 300},
                    {u"interval"_s, 1},
                })};
            }
            if (req.path == u"/api/device/token"_s) {
                return {200, "application/json", okEnvelope({
                    {u"status"_s, u"approved"_s},
                    {u"deviceToken"_s, u"acct-free-tok"_s},
                    {u"account"_s, QJsonObject{{u"email"_s, u"free@example.com"_s}, {u"id"_s, 42}}},
                })};
            }
            if (req.path == u"/api/license/validate"_s) {
                return {200, "application/json", QJsonDocument(QJsonObject{
                    {u"valid"_s, true},
                    {u"plan"_s, u"free"_s},
                    {u"trial"_s, false},
                    {u"seats"_s, 1},
                    {u"activeSeats"_s, 1},
                    {u"account"_s, QJsonObject{{u"email"_s, u"free@example.com"_s}, {u"id"_s, 42}}},
                    {u"token"_s, freeJwt},
                    {u"features"_s, QJsonObject{{u"nexaAi"_s, false}, {u"nexaAiMonthlyRequests"_s, 0}, {u"seats"_s, 1}}},
                }).toJson(QJsonDocument::Compact)};
            }
            return {404, "application/json", {}};
        });

        qputenv("NEXA_LICENSE_API_URL", server.licenseValidateUrl().toUtf8());
        qputenv("NEXA_ALLOW_INSECURE_LICENSE_API", "1");

        AccountManager account(accountPath);
        PhoneSettings settings(dir.filePath(u"phone.ini"_s));
        RemoteClient client;
        Recorder recorder;
        SpeechPlayer player;
        PhoneWindow window(&settings, &client, &recorder, &player, &account);
        NexaTheme::apply(qApp, ThemeScheme::Dark);
        window.setScheme(ThemeScheme::Dark);
        window.show();
        window.start();

        auto *pages = window.findChild<QStackedWidget *>();
        auto *pair = window.findChild<PairPage *>();
        auto *livePage = window.findChild<LivePage *>();
        auto *setupPage = window.findChild<QWidget *>(u"setupPage"_s);
        auto *directBtn = pair->findChild<QPushButton *>(u"directLiveButton"_s);
        auto *saveBtn = setupPage->findChild<QPushButton *>(u"setupSaveButton"_s);
        auto *nexaBtn = setupPage->findChild<QPushButton *>(u"setupProviderNexaAi"_s);
        auto *feedback = setupPage->findChild<QLabel *>(u"setupAccountFeedbackLabel"_s);
        REQUIRE(pages);
        REQUIRE(livePage);
        REQUIRE(setupPage);
        REQUIRE(directBtn);
        REQUIRE(saveBtn);
        REQUIRE(nexaBtn);
        REQUIRE(feedback);

        // 1. Signed-out user clicking Direct Live with no API key lands on Setup with Pro-required notice.
        QTest::mouseClick(directBtn, Qt::LeftButton);
        CHECK(pages->currentWidget() == setupPage);
        CHECK_FALSE(window.phoneLiveController()->isActive());
        CHECK(feedback->text().contains(u"Pro"_s));

        // 2. Trying to force Nexa AI in Setup fails closed and stays on Setup.
        QTest::mouseClick(nexaBtn, Qt::LeftButton);
        QTest::mouseClick(saveBtn, Qt::LeftButton);
        CHECK(pages->currentWidget() == setupPage);
        CHECK_FALSE(window.phoneLiveController()->isActive());
        CHECK(assistantApiHits == 0);

        // 3. Sign in as a real Free-plan user (valid Ed25519 JWT, non-empty licenseToken, nexaAi=false).
        QSignalSpy signInSpy(&account, &AccountManager::signInFinished);
        account.beginSignIn();
        REQUIRE(signInSpy.wait(7000));
        REQUIRE(account.isSignedIn());
        REQUIRE(QTest::qWaitFor([&] { return !account.licenseToken().isEmpty(); }, 3000));
        CHECK_FALSE(account.verifiedFeatures().nexaAi);
        CHECK_FALSE(window.phoneLiveController()->hasProEntitlement());

        // Reset hit counter (AccountManager::validate may call /usage once on validate; chat/stt/tts must stay 0).
        const int hitsBeforeDirectTry = assistantApiHits;

        // Even with liveProvider explicitly forced to NexaAi, Free user is strictly refused.
        settings.setLiveProvider(PhoneLiveProvider::NexaAi);
        QTest::mouseClick(saveBtn, Qt::LeftButton);
        CHECK(pages->currentWidget() == setupPage);
        CHECK_FALSE(window.phoneLiveController()->isActive());
        CHECK(feedback->text().contains(u"Pro"_s));

        // Direct controller call also fails closed for signed-in Free user.
        window.phoneLiveController()->startNexaAi(u"nexa-fast"_s, u"troy"_s);
        CHECK_FALSE(window.phoneLiveController()->isActive());
        CHECK(assistantApiHits == hitsBeforeDirectTry);

        // Even if Free user uses Gemini Live (their own key), tapping the engine toggle to switch to Nexa AI is refused.
        auto *gemBtn = setupPage->findChild<QPushButton *>(u"setupProviderGemini"_s);
        auto *keyEdit = setupPage->findChild<QLineEdit *>(u"setupKeyEdit"_s);
        REQUIRE(gemBtn);
        REQUIRE(keyEdit);
        QTest::mouseClick(gemBtn, Qt::LeftButton);
        keyEdit->setText(u"free-user-own-gemini-key"_s);
        bool geminiStarted = false;
        window.phoneLiveController()->setSessionFactory([&]() -> std::unique_ptr<ILiveSession> {
            class StubGemini : public ILiveSession {
            public:
                void connectSession(const LiveSessionConfig &) override {
                    status_ = LiveSessionStatus::Ready;
                    emit connected();
                }
                void disconnectSession() override { status_ = LiveSessionStatus::Disconnected; }
                LiveSessionStatus status() const override { return status_; }
                QString providerName() const override { return u"StubGemini"_s; }
                void sendAudioPcm16k(const QByteArray &) override {}
                void sendVideoFrameJpeg(const QByteArray &) override {}
                void sendUserText(const QString &, bool) override {}
                void sendToolResponse(const QString &, const QString &, const QString &, bool,
                                      const std::optional<ImageAttachment> &) override {}
                void interrupt() override {}
                LiveSessionStatus status_{LiveSessionStatus::Disconnected};
            };
            geminiStarted = true;
            return std::make_unique<StubGemini>();
        });
        QTest::mouseClick(saveBtn, Qt::LeftButton);
        REQUIRE(QTest::qWaitFor([&] { return geminiStarted && window.phoneLiveController()->isActive(); }, 3000));
        CHECK(window.phoneLiveController()->activeEngine() == DirectLiveEngine::GeminiLive);

        auto *engineBtn = livePage->findChild<QPushButton *>(u"liveEngineButton"_s);
        REQUIRE(engineBtn);
        CHECK(engineBtn->text() == u"Gemini"_s);
        QTest::mouseClick(engineBtn, Qt::LeftButton);
        CHECK(window.phoneLiveController()->activeEngine() == DirectLiveEngine::GeminiLive);
        CHECK(livePage->tickerText().contains(u"Pro"_s));
        CHECK(assistantApiHits == hitsBeforeDirectTry);
    }
}

TEST_CASE("Android Pro user runs Nexa AI Live with no third-party API key: chat SSE, camera vision, TTS, STT, voice control, and quota sync",
          "[live][android][account]") {
    credentialstore::clearForTesting();
    const auto cleanup = qScopeGuard([] {
        credentialstore::clearForTesting();
        qunsetenv("NEXA_LICENSE_API_URL");
        qunsetenv("NEXA_ALLOW_INSECURE_LICENSE_API");
    });

    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString accountPath = dir.filePath(u"account.ini"_s);
    const QString fp = AccountManager::deviceFingerprint(accountPath);
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    const QString proJwt = test::signAssistantJwt(
        u"pro"_s, fp, now, now + 86400,
        QJsonObject{{u"nexaAi"_s, true}, {u"nexaAiMonthlyRequests"_s, 1000}, {u"ownVoice"_s, true},
                    {u"awayFromHome"_s, true}, {u"seats"_s, 1}},
        u"assistant"_s, test::devSeed(), 99);

    const QByteArray sampleWav = makeTinyWav24k();
    int chatCalls = 0;
    int ttsCalls = 0;
    int sttCalls = 0;
    bool sawCameraImageInChat = false;
    QStringList chatUserTexts;

    MockRelayServer server([&](const MockRelayServer::RecordedRequest &req) -> MockRelayServer::Reply {
        if (req.path == u"/api/license/validate"_s) {
            return {200, "application/json", QJsonDocument(QJsonObject{
                {u"valid"_s, true},
                {u"plan"_s, u"pro"_s},
                {u"trial"_s, false},
                {u"seats"_s, 1},
                {u"activeSeats"_s, 1},
                {u"token"_s, proJwt},
                {u"features"_s, QJsonObject{{u"nexaAi"_s, true}, {u"nexaAiMonthlyRequests"_s, 1000},
                                           {u"ownVoice"_s, true}, {u"awayFromHome"_s, true}, {u"seats"_s, 1}}},
            }).toJson(QJsonDocument::Compact)};
        }
        if (req.path == u"/api/assistant/v1/usage"_s) {
            CHECK(req.auth == ("Bearer " + proJwt.toUtf8()));
            return {200, "application/json", QJsonDocument(QJsonObject{
                {u"enabled"_s, true}, {u"plan"_s, u"pro"_s}, {u"month"_s, u"2026-12"_s},
                {u"used"_s, 10}, {u"limit"_s, 1000}, {u"remaining"_s, 990},
                {u"resetsAt"_s, u"2027-01-01T00:00:00Z"_s},
            }).toJson(QJsonDocument::Compact)};
        }
        if (req.path == u"/api/assistant/v1/chat/completions"_s) {
            ++chatCalls;
            CHECK(req.auth == ("Bearer " + proJwt.toUtf8()));
            const QJsonObject body = QJsonDocument::fromJson(req.body).object();
            CHECK(body.value(u"model"_s).toString() == u"nexa-fast"_s);
            CHECK(body.value(u"stream"_s).toBool());
            const QJsonArray msgs = body.value(u"messages"_s).toArray();
            if (!msgs.isEmpty()) {
                const QJsonValue content = msgs.last().toObject().value(u"content"_s);
                if (content.isString()) {
                    chatUserTexts.append(content.toString());
                } else if (content.isArray()) {
                    for (const QJsonValue &part : content.toArray()) {
                        const QJsonObject p = part.toObject();
                        if (p.value(u"type"_s).toString() == u"text"_s) {
                            chatUserTexts.append(p.value(u"text"_s).toString());
                        } else if (p.value(u"type"_s).toString() == u"image_url"_s) {
                            const QString url = p.value(u"image_url"_s).toObject().value(u"url"_s).toString();
                            if (url.startsWith(u"data:image/jpeg;base64,"_s)) sawCameraImageInChat = true;
                        }
                    }
                }
            }
            const QByteArray sse =
                "data: {\"choices\":[{\"delta\":{\"content\":\"Hello from \"}}]}\n\n"
                "data: {\"choices\":[{\"delta\":{\"content\":\"Nexa AI Live.\"},\"finish_reason\":\"stop\"}]}\n\n"
                "data: [DONE]\n\n";
            return {200, "text/event-stream", sse, {{"X-Nexa-Remaining", "989"}}};
        }
        if (req.path == u"/api/assistant/v1/audio/speech"_s) {
            ++ttsCalls;
            CHECK(req.auth == ("Bearer " + proJwt.toUtf8()));
            const QJsonObject body = QJsonDocument::fromJson(req.body).object();
            CHECK(body.value(u"model"_s).toString() == u"nexa-tts"_s);
            CHECK(body.value(u"voice"_s).toString() == u"troy"_s);
            return {200, "audio/wav", sampleWav, {}};
        }
        if (req.path == u"/api/assistant/v1/audio/transcriptions"_s) {
            ++sttCalls;
            CHECK(req.auth == ("Bearer " + proJwt.toUtf8()));
            CHECK(req.body.contains("nexa-transcribe"));
            CHECK(req.body.contains("speech.wav"));
            const QString spoken = (sttCalls == 1) ? u"zara ruko"_s : u"What color is this?"_s;
            return {200, "application/json",
                    QJsonDocument(QJsonObject{{u"text"_s, spoken}}).toJson(QJsonDocument::Compact), {}};
        }
        if (req.path == u"/api/license/release"_s) {
            return {200, "application/json", R"({"released":true})", {}};
        }
        return {404, "application/json", {}, {}};
    });

    qputenv("NEXA_LICENSE_API_URL", server.licenseValidateUrl().toUtf8());
    qputenv("NEXA_ALLOW_INSECURE_LICENSE_API", "1");

    AccountManager account(accountPath);
    PhoneSettings settings(dir.filePath(u"phone.ini"_s));
    REQUIRE(settings.geminiApiKey().isEmpty()); // Zero third-party API keys!

    RemoteClient client;
    Recorder recorder;
    SpeechPlayer player;
    PhoneWindow window(&settings, &client, &recorder, &player, &account);
    NexaTheme::apply(qApp, ThemeScheme::Dark);
    window.setScheme(ThemeScheme::Dark);
    window.resize(360, 800);
    window.show();
    window.start();

    auto *pages = window.findChild<QStackedWidget *>();
    auto *pair = window.findChild<PairPage *>();
    auto *livePage = window.findChild<LivePage *>();
    auto *setupPage = window.findChild<QWidget *>(u"setupPage"_s);
    auto *directBtn = pair->findChild<QPushButton *>(u"directLiveButton"_s);
    REQUIRE(pages);
    REQUIRE(livePage);
    REQUIRE(setupPage);
    REQUIRE(directBtn);

    // Open Setup via Direct Live (unauthenticated initially), activate Pro licence key in-window.
    QTest::mouseClick(directBtn, Qt::LeftButton);
    REQUIRE(pages->currentWidget() == setupPage);
    auto *licEdit = setupPage->findChild<QLineEdit *>(u"setupLicenseKeyEdit"_s);
    auto *activateBtn = setupPage->findChild<QPushButton *>(u"setupActivateKeyButton"_s);
    auto *usageLbl = setupPage->findChild<QLabel *>(u"setupAccountUsageLabel"_s);
    auto *saveBtn = setupPage->findChild<QPushButton *>(u"setupSaveButton"_s);
    REQUIRE(licEdit);
    REQUIRE(activateBtn);
    REQUIRE(usageLbl);
    REQUIRE(saveBtn);

    licEdit->setText(u"NDM-AAAA-BBBB-CCCC"_s);
    QTest::mouseClick(activateBtn, Qt::LeftButton);
    REQUIRE(QTest::qWaitFor([&] { return account.verifiedFeatures().nexaAi && account.aiUsage().known; }, 5'000));
    CHECK(usageLbl->text().contains(u"990 / 1000"_s));

    // In Auto mode for Pro users with no Gemini key, Gemini key section stays hidden — zero third-party key needed!
    auto *geminiSec = setupPage->findChild<QWidget *>(u"setupGeminiSection"_s);
    REQUIRE(geminiSec);
    CHECK_FALSE(geminiSec->isVisibleTo(setupPage));

    // Tap Save & Start -> starts Nexa AI Live immediately with zero Gemini API key!
    QTest::mouseClick(saveBtn, Qt::LeftButton);
    REQUIRE(QTest::qWaitFor([&] {
        return pages->currentWidget() == livePage && window.phoneLiveController()->isActive()
               && window.phoneLiveController()->phase() == LivePhase::Watching;
    }, 5'000));
    CHECK(window.phoneLiveController()->activeEngine() == DirectLiveEngine::NexaAi);
    CHECK(livePage->engine() == u"nexa-ai"_s);
    auto *engineBtn = livePage->findChild<QPushButton *>(u"liveEngineButton"_s);
    REQUIRE(engineBtn);
    CHECK(engineBtn->text() == u"Nexa AI"_s);

    // Send live text steering -> streams SSE reply, triggers TTS WAV, updates remaining quota via X-Nexa-Remaining.
    auto *steerInput = livePage->findChild<QLineEdit *>(u"liveSteerInput"_s);
    auto *steerSend = livePage->findChild<QToolButton *>(u"liveSteerSend"_s);
    REQUIRE(steerInput);
    REQUIRE(steerSend);
    steerInput->setText(u"Hello Nexa"_s);
    QTest::mouseClick(steerSend, Qt::LeftButton);
    REQUIRE(QTest::qWaitFor([&] {
        return chatCalls == 1 && ttsCalls >= 1 && livePage->tickerText() == u"Hello from Nexa AI Live."_s;
    }, 5'000));
    CHECK(account.aiUsage().remaining == 989);
    CHECK(chatUserTexts == QStringList{u"Hello Nexa"_s});

    // Exit and restart directly from PairPage (Auto picks Nexa AI immediately with zero setup prompt!).
    auto *exitBtn = livePage->findChild<QPushButton *>(u"liveExitButton"_s);
    REQUIRE(exitBtn);
    QTest::mouseClick(exitBtn, Qt::LeftButton);
    CHECK_FALSE(window.phoneLiveController()->isActive());
    CHECK(pages->currentWidget() == pair);

    QTest::mouseClick(directBtn, Qt::LeftButton);
    REQUIRE(QTest::qWaitFor([&] {
        return pages->currentWidget() == livePage && window.phoneLiveController()->isActive()
               && window.phoneLiveController()->activeEngine() == DirectLiveEngine::NexaAi;
    }, 5'000));
    window.phoneLiveController()->stop();

    // Direct NexaAiLiveSession checks: camera vision attachment + VAD/STT + bilingual voice control!
    NexaAiLiveSession session(&account);
    QSignalSpy inputSpy(&session, &ILiveSession::inputTranscriptReceived);
    QSignalSpy audioSpy(&session, &ILiveSession::audioDeltaPcm24k);
    QSignalSpy turnSpy(&session, &ILiveSession::turnComplete);

    LiveSessionConfig cfg;
    cfg.model = u"nexa-fast"_s;
    cfg.voiceName = u"troy"_s;
    cfg.requestAudioOutput = true;
    session.connectSession(cfg);
    REQUIRE(session.status() == LiveSessionStatus::Ready);

    // 1. Camera vision frame attaches to next user turn.
    session.sendVideoFrameJpeg(makeTinyJpeg());
    session.sendUserText(u"What is on camera?"_s, true);
    REQUIRE(turnSpy.wait(5'000));
    CHECK(sawCameraImageInChat);
    REQUIRE(QTest::qWaitFor([&] { return audioSpy.count() >= 1; }, 5'000));
    CHECK_FALSE(audioSpy.first().first().toByteArray().isEmpty());

    // 2. VAD + STT with bilingual pause command ("zara ruko"): transcribes & emits inputTranscriptReceived
    //    WITHOUT dispatching a chat completion to /chat/completions!
    const int chatsBeforePauseVoice = chatCalls;
    const QByteArray speechChunk = makeTonePcm16k(100, 0.40);
    const QByteArray silenceChunk = makeSilencePcm16k(100);
    for (int i = 0; i < 5; ++i) session.sendAudioPcm16k(speechChunk);   // 500 ms loud speech
    for (int i = 0; i < 12; ++i) session.sendAudioPcm16k(silenceChunk); // 1200 ms trailing silence
    REQUIRE(QTest::qWaitFor([&] { return sttCalls == 1 && inputSpy.count() == 1; }, 5'000));
    CHECK(inputSpy.last().first().toString() == u"zara ruko"_s);
    QTest::qWait(80);
    CHECK(chatCalls == chatsBeforePauseVoice);

    // 3. Second spoken utterance ("What color is this?"): transcribes AND automatically calls /chat/completions!
    for (int i = 0; i < 5; ++i) session.sendAudioPcm16k(speechChunk);
    for (int i = 0; i < 12; ++i) session.sendAudioPcm16k(silenceChunk);
    REQUIRE(QTest::qWaitFor([&] { return sttCalls == 2 && chatCalls == chatsBeforePauseVoice + 1; }, 5'000));
    CHECK(chatUserTexts.last() == u"What color is this?"_s);

    // 4. Mid-session revocation / deactivation immediately terminates active Nexa AI Live session!
    QSignalSpy sessionFailSpy(&session, &ILiveSession::failed);
    account.deactivate();
    REQUIRE(QTest::qWaitFor([&] { return session.status() == LiveSessionStatus::Error; }, 3'000));
    CHECK(sessionFailSpy.count() >= 1);
    CHECK_FALSE(session.isEntitled());
}

TEST_CASE("Android Nexa AI Live degrades cleanly when TTS/STT are 404, resamples PCM accurately, and fits 360px phones",
          "[live][android][account]") {
    credentialstore::clearForTesting();
    const auto cleanup = qScopeGuard([] {
        credentialstore::clearForTesting();
        qunsetenv("NEXA_LICENSE_API_URL");
        qunsetenv("NEXA_ALLOW_INSECURE_LICENSE_API");
    });

    SECTION("Pure 24 kHz mono resampler preserves format and handles 16 kHz / 48 kHz stereo cleanly") {
        PcmAudio native24k{.samples = QByteArray(240 * 2, '\x12'), .sampleRate = 24'000, .channels = 1};
        CHECK(NexaAiLiveSession::resampleTo24kMono(native24k) == native24k.samples);

        PcmAudio mono16k{.samples = makeTonePcm16k(100, 0.5), .sampleRate = 16'000, .channels = 1};
        const QByteArray up = NexaAiLiveSession::resampleTo24kMono(mono16k);
        CHECK(up.size() == 2400 * 2); // 100 ms @ 24 kHz mono = 2400 samples

        PcmAudio stereo48k{.samples = QByteArray(4800 * 2 * 2, '\0'), .sampleRate = 48'000, .channels = 2};
        const QByteArray down = NexaAiLiveSession::resampleTo24kMono(stereo48k);
        CHECK(down.size() == 2400 * 2);

        CHECK(NexaAiLiveSession::resampleTo24kMono(PcmAudio{}).isEmpty());
    }

    SECTION("404 on TTS and STT degrades gracefully without tearing down Nexa AI Live chat") {
        QTemporaryDir dir;
        REQUIRE(dir.isValid());
        const QString accountPath = dir.filePath(u"account.ini"_s);
        const QString fp = AccountManager::deviceFingerprint(accountPath);
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        const QString proJwt = test::signAssistantJwt(
            u"pro"_s, fp, now, now + 86400,
            QJsonObject{{u"nexaAi"_s, true}, {u"nexaAiMonthlyRequests"_s, 1000}, {u"seats"_s, 1}},
            u"assistant"_s, test::devSeed(), 55);

        int ttsAttempts = 0;
        int sttAttempts = 0;
        MockRelayServer server([&](const MockRelayServer::RecordedRequest &req) -> MockRelayServer::Reply {
            if (req.path == u"/api/license/validate"_s) {
                return {200, "application/json", QJsonDocument(QJsonObject{
                    {u"valid"_s, true}, {u"plan"_s, u"pro"_s}, {u"token"_s, proJwt},
                    {u"features"_s, QJsonObject{{u"nexaAi"_s, true}, {u"nexaAiMonthlyRequests"_s, 1000}, {u"seats"_s, 1}}},
                }).toJson(QJsonDocument::Compact)};
            }
            if (req.path == u"/api/assistant/v1/chat/completions"_s) {
                const QByteArray sse =
                    "data: {\"choices\":[{\"delta\":{\"content\":\"First sentence. Second sentence.\"},\"finish_reason\":\"stop\"}]}\n\n"
                    "data: [DONE]\n\n";
                return {200, "text/event-stream", sse, {}};
            }
            if (req.path == u"/api/assistant/v1/audio/speech"_s) {
                ++ttsAttempts;
                return {404, "application/json", R"({"error":"not found"})", {}};
            }
            if (req.path == u"/api/assistant/v1/audio/transcriptions"_s) {
                ++sttAttempts;
                return {404, "application/json", R"({"error":"not found"})", {}};
            }
            return {200, "application/json", R"({"used":0,"limit":1000,"remaining":1000})", {}};
        });

        qputenv("NEXA_LICENSE_API_URL", server.licenseValidateUrl().toUtf8());
        qputenv("NEXA_ALLOW_INSECURE_LICENSE_API", "1");

        AccountManager account(accountPath);
        QSignalSpy actSpy(&account, &AccountManager::activationFinished);
        account.activate(u"NDM-AAAA-BBBB-CCCC"_s);
        REQUIRE(actSpy.wait(3'000));
        REQUIRE(account.verifiedFeatures().nexaAi);

        NexaAiLiveSession session(&account);
        QSignalSpy turnSpy(&session, &ILiveSession::turnComplete);
        QSignalSpy failSpy(&session, &ILiveSession::failed);
        QSignalSpy noticeSpy(&session, &NexaAiLiveSession::statusNotice);
        QString streamed;
        QObject::connect(&session, &ILiveSession::outputTranscriptDelta, &session,
                         [&](const QString &d) { streamed += d; });

        session.connectSession(LiveSessionConfig{.model = u"nexa-fast"_s, .voiceName = u"troy"_s, .requestAudioOutput = true});
        REQUIRE(session.status() == LiveSessionStatus::Ready);

        session.sendUserText(u"Say hello"_s, true);
        REQUIRE(turnSpy.wait(5'000));
        REQUIRE(QTest::qWaitFor([&] { return ttsAttempts == 1 && session.isTtsDisabled(); }, 5'000));
        CHECK(streamed == u"First sentence. Second sentence."_s);
        CHECK(session.status() == LiveSessionStatus::Ready);
        CHECK(failSpy.isEmpty());

        // Second turn does not keep hammering the 404 TTS endpoint.
        session.sendUserText(u"Another turn"_s, true);
        REQUIRE(turnSpy.wait(5'000));
        QTest::qWait(80);
        CHECK(ttsAttempts == 1);
        CHECK(session.status() == LiveSessionStatus::Ready);

        // 404 on STT emits a non-fatal notice, disables STT for the session, and keeps the session ready.
        const QByteArray speechChunk = makeTonePcm16k(100, 0.40);
        const QByteArray silenceChunk = makeSilencePcm16k(100);
        for (int i = 0; i < 5; ++i) session.sendAudioPcm16k(speechChunk);
        for (int i = 0; i < 12; ++i) session.sendAudioPcm16k(silenceChunk);
        REQUIRE(QTest::qWaitFor([&] { return sttAttempts == 1 && session.isSttDisabled(); }, 5'000));
        CHECK(noticeSpy.count() >= 1);
        CHECK(session.status() == LiveSessionStatus::Ready);
        CHECK(failSpy.isEmpty());
    }

    SECTION("360px narrow Android phone viewport fits LivePage (Nexa AI pill) and Setup page cleanly") {
        QTemporaryDir dir;
        REQUIRE(dir.isValid());
        AccountManager account(dir.filePath(u"account.ini"_s));
        PhoneSettings settings(dir.filePath(u"phone.ini"_s));
        RemoteClient client;
        Recorder recorder;
        SpeechPlayer player;
        PhoneWindow window(&settings, &client, &recorder, &player, &account);
        const QString baseCss = qApp->styleSheet();
        const auto restoreCss = qScopeGuard([&baseCss] { qApp->setStyleSheet(baseCss); });
        NexaTheme::apply(qApp, ThemeScheme::Dark);
        qApp->setStyleSheet(qApp->styleSheet()
                            + u"\nQPushButton { min-height: 44px; padding: 0 16px; }"
                              "QLineEdit { min-height: 40px; }"
                              "QToolButton#moreButton { min-height: 44px; min-width: 44px; }"_s);
        window.setScheme(ThemeScheme::Dark);
        window.resize(360, 800);
        window.show();
        window.start();

        auto *pair = window.findChild<PairPage *>();
        auto *livePage = window.findChild<LivePage *>();
        auto *setupPage = window.findChild<QWidget *>(u"setupPage"_s);
        auto *directBtn = pair->findChild<QPushButton *>(u"directLiveButton"_s);
        REQUIRE(livePage);
        REQUIRE(setupPage);
        REQUIRE(directBtn);

        // Open Setup page and test all three provider modes at 360px width.
        QTest::mouseClick(directBtn, Qt::LeftButton);
        QTest::qWait(30);
        for (const QString &btnName : {u"setupProviderAuto"_s, u"setupProviderNexaAi"_s, u"setupProviderGemini"_s}) {
            auto *btn = setupPage->findChild<QPushButton *>(btnName);
            REQUIRE(btn);
            QTest::mouseClick(btn, Qt::LeftButton);
            QTest::qWait(20);
            CHECK(setupPage->minimumSizeHint().width() <= 360);
        }

        // Check LivePage in PhoneLive mode with Nexa AI engine pill visible at 360px width.
        auto *backBtn = setupPage->findChild<QToolButton *>(u"setupBackButton"_s);
        REQUIRE(backBtn);
        QTest::mouseClick(backBtn, Qt::LeftButton);
        livePage->setTarget(LivePage::Target::PhoneLive);
        livePage->setPhoneLiveState(true, u"watching"_s, u"Nexa AI Live ready"_s, false, {}, false, false, u"troy"_s,
                                    u"nexa-ai"_s, u"Nexa AI"_s);
        QTest::qWait(30);
        CHECK(livePage->minimumSizeHint().width() <= 360);
        auto *engineBtn = livePage->findChild<QPushButton *>(u"liveEngineButton"_s);
        REQUIRE(engineBtn);
        CHECK(engineBtn->text() == u"Nexa AI"_s);
        const QRect engineRect(engineBtn->mapTo(livePage, QPoint(0, 0)), engineBtn->size());
        CHECK(QRect(0, 0, 360, 800).contains(engineRect));
    }
}

TEST_CASE("Android Nexa AI Live supports OAuth device sign-in, stops on mid-session sign-out, and handles 429 quota errors cleanly",
          "[live][android][account]") {
    credentialstore::clearForTesting();
    const auto cleanup = qScopeGuard([] {
        credentialstore::clearForTesting();
        qunsetenv("NEXA_LICENSE_API_URL");
        qunsetenv("NEXA_ALLOW_INSECURE_LICENSE_API");
    });

    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString accountPath = dir.filePath(u"account.ini"_s);
    const QString fp = AccountManager::deviceFingerprint(accountPath);
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    const QString teamJwt = test::signAssistantJwt(
        u"team"_s, fp, now, now + 86400,
        QJsonObject{{u"nexaAi"_s, true}, {u"nexaAiMonthlyRequests"_s, 1000}, {u"seats"_s, 5}},
        u"assistant"_s, test::devSeed(), 88);

    bool forceQuotaExceeded = false;
    MockRelayServer server([&](const MockRelayServer::RecordedRequest &req) -> MockRelayServer::Reply {
        if (req.path == u"/api/device/code"_s) {
            return {200, "application/json", okEnvelope({
                {u"deviceCode"_s, u"dev-team-1"_s},
                {u"userCode"_s, u"TEAM-9876"_s},
                {u"verificationUrl"_s, u"https://nexadownloadmanager.com/activate"_s},
                {u"expiresIn"_s, 300},
                {u"interval"_s, 1},
            }), {}};
        }
        if (req.path == u"/api/device/token"_s) {
            return {200, "application/json", okEnvelope({
                {u"status"_s, u"approved"_s},
                {u"deviceToken"_s, u"acct-team-tok"_s},
                {u"account"_s, QJsonObject{{u"email"_s, u"pro@example.com"_s}, {u"id"_s, 88}}},
            }), {}};
        }
        if (req.path == u"/api/device/signout"_s) {
            return {200, "application/json", okEnvelope({{u"signed_out"_s, true}}), {}};
        }
        if (req.path == u"/api/license/validate"_s) {
            return {200, "application/json", QJsonDocument(QJsonObject{
                {u"valid"_s, true},
                {u"plan"_s, u"team"_s},
                {u"seats"_s, 5},
                {u"activeSeats"_s, 1},
                {u"account"_s, QJsonObject{{u"email"_s, u"pro@example.com"_s}, {u"id"_s, 88}}},
                {u"token"_s, teamJwt},
                {u"features"_s, QJsonObject{{u"nexaAi"_s, true}, {u"nexaAiMonthlyRequests"_s, 1000}, {u"seats"_s, 5}}},
            }).toJson(QJsonDocument::Compact), {}};
        }
        if (req.path == u"/api/assistant/v1/usage"_s) {
            return {200, "application/json",
                    R"({"enabled":true,"plan":"team","used":0,"limit":1000,"remaining":1000})", {}};
        }
        if (req.path == u"/api/assistant/v1/chat/completions"_s) {
            if (forceQuotaExceeded) {
                return {429, "application/json",
                        R"({"ok":false,"error":{"code":"AI_QUOTA_EXCEEDED","message":"This month's 1000 Nexa AI requests are used up"}})",
                        {{"X-Nexa-Remaining", "0"}}};
            }
            const QByteArray sse =
                "data: {\"choices\":[{\"delta\":{\"content\":\"Team Nexa AI online.\"},\"finish_reason\":\"stop\"}]}\n\n"
                "data: [DONE]\n\n";
            return {200, "text/event-stream", sse, {{"X-Nexa-Remaining", "999"}}};
        }
        return {404, "application/json", {}, {}};
    });

    qputenv("NEXA_LICENSE_API_URL", server.licenseValidateUrl().toUtf8());
    qputenv("NEXA_ALLOW_INSECURE_LICENSE_API", "1");

    AccountManager account(accountPath);
    PhoneSettings settings(dir.filePath(u"phone.ini"_s));
    RemoteClient client;
    Recorder recorder;
    SpeechPlayer player;
    PhoneWindow window(&settings, &client, &recorder, &player, &account);
    NexaTheme::apply(qApp, ThemeScheme::Dark);
    window.setScheme(ThemeScheme::Dark);
    window.show();
    window.start();

    auto *pages = window.findChild<QStackedWidget *>();
    auto *pair = window.findChild<PairPage *>();
    auto *livePage = window.findChild<LivePage *>();
    auto *setupPage = window.findChild<QWidget *>(u"setupPage"_s);
    auto *directBtn = pair->findChild<QPushButton *>(u"directLiveButton"_s);
    auto *signInBtn = setupPage->findChild<QPushButton *>(u"setupSignInButton"_s);
    auto *codeLbl = setupPage->findChild<QLabel *>(u"setupSignInCodeLabel"_s);
    auto *saveBtn = setupPage->findChild<QPushButton *>(u"setupSaveButton"_s);
    REQUIRE(directBtn);
    REQUIRE(signInBtn);
    REQUIRE(codeLbl);
    REQUIRE(saveBtn);

    // 1. Tap Direct Live -> opens Setup -> tap Sign in -> displays device code -> polls & unlocks Team plan.
    QTest::mouseClick(directBtn, Qt::LeftButton);
    REQUIRE(pages->currentWidget() == setupPage);
    QTest::mouseClick(signInBtn, Qt::LeftButton);
    REQUIRE(QTest::qWaitFor([&] { return codeLbl->text().contains(u"TEAM-9876"_s); }, 3'000));
    REQUIRE(QTest::qWaitFor([&] { return account.isSignedIn() && account.verifiedFeatures().nexaAi; }, 7'000));

    // 2. Start Nexa AI Live with ZERO Gemini API key.
    REQUIRE(settings.geminiApiKey().isEmpty());
    QTest::mouseClick(saveBtn, Qt::LeftButton);
    REQUIRE(QTest::qWaitFor([&] {
        return pages->currentWidget() == livePage && window.phoneLiveController()->isActive()
               && window.phoneLiveController()->activeEngine() == DirectLiveEngine::NexaAi;
    }, 3'000));

    // 3. 429 quota exceeded surfaces the server's error cleanly AND keeps it visible on LivePage after teardown,
    //    without crashing or leaking the JWT.
    forceQuotaExceeded = true;
    QSignalSpy errSpy(window.phoneLiveController(), &PhoneLiveController::errorOccurred);
    window.phoneLiveController()->submitText(u"Check quota"_s);
    REQUIRE(QTest::qWaitFor([&] { return errSpy.count() >= 1 && !window.phoneLiveController()->isActive(); }, 5'000));
    QTest::qWait(50);
    const QString errMsg = errSpy.last().first().toString();
    CHECK(errMsg.contains(u"429"_s));
    CHECK_FALSE(errMsg.contains(teamJwt));
    CHECK(livePage->tickerText().contains(u"429"_s));

    // 4. Restart Nexa AI Live, then sign out mid-session -> PhoneLiveController immediately stops (fail-closed!)
    //    and leaves the Pro-required notice visible on LivePage.
    forceQuotaExceeded = false;
    window.phoneLiveController()->startNexaAi(u"nexa-fast"_s, u"troy"_s);
    REQUIRE(QTest::qWaitFor([&] { return window.phoneLiveController()->isActive(); }, 3'000));
    account.signOut();
    REQUIRE(QTest::qWaitFor([&] { return !window.phoneLiveController()->isActive(); }, 3'000));
    CHECK_FALSE(window.phoneLiveController()->hasProEntitlement());
    CHECK(livePage->tickerText().contains(u"Pro"_s));
}

TEST_CASE("Android Nexa AI Live handles offline-grace token refresh, queued text, 401 refresh-retry vs 403 fail-closed, vision-blind fallback, and flush/echo-tail",
          "[live][android][account]") {
    credentialstore::clearForTesting();
    const auto cleanup = qScopeGuard([] {
        credentialstore::clearForTesting();
        qunsetenv("NEXA_LICENSE_API_URL");
        qunsetenv("NEXA_ALLOW_INSECURE_LICENSE_API");
    });

    SECTION("Offline-grace cached Pro JWT refreshes cleanly and delivers queued text, fails fast when offline, and fails closed on downgrade") {
        QTemporaryDir dir;
        REQUIRE(dir.isValid());
        const QString accountPath = dir.filePath(u"account.ini"_s);
        const QString fp = AccountManager::deviceFingerprint(accountPath);
        const qint64 now = QDateTime::currentSecsSinceEpoch();

        // Cached Pro JWT issued 1 day ago with 15-min exp already passed -> offlineGraceAllows == true, fresh == false.
        const QString staleCachedJwt = test::signAssistantJwt(
            u"pro"_s, fp, now - 86400, now - 85500,
            QJsonObject{{u"nexaAi"_s, true}, {u"nexaAiMonthlyRequests"_s, 1000}, {u"seats"_s, 1}},
            u"assistant"_s, test::devSeed(), 61);
        const QString freshProJwt = test::signAssistantJwt(
            u"pro"_s, fp, now, now + 900,
            QJsonObject{{u"nexaAi"_s, true}, {u"nexaAiMonthlyRequests"_s, 1000}, {u"seats"_s, 1}},
            u"assistant"_s, test::devSeed(), 61);
        const QString freeDowngradeJwt = test::signAssistantJwt(
            u"free"_s, fp, now, now + 900,
            QJsonObject{{u"nexaAi"_s, false}, {u"nexaAiMonthlyRequests"_s, 0}, {u"seats"_s, 1}},
            u"assistant"_s, test::devSeed(), 61);

        const auto seedOfflineGraceCache = [&] {
            credentialstore::clearForTesting();
            credentialstore::writeLicenseKey(u"NDM-AAAA-BBBB-CCCC"_s);
            QSettings s(accountPath, QSettings::IniFormat);
            s.setValue(u"account/cachedToken"_s, staleCachedJwt);
            s.setValue(u"account/cachedTrial"_s, false);
            s.sync();
        };

        enum class ValidateMode { FreshPro, Server500, DowngradeFree };
        ValidateMode mode = ValidateMode::FreshPro;
        QStringList receivedChatPrompts;

        MockRelayServer server([&](const MockRelayServer::RecordedRequest &req) -> MockRelayServer::Reply {
            if (req.path == u"/api/license/validate"_s) {
                if (mode == ValidateMode::Server500) {
                    return {500, "application/json", R"({"ok":false,"error":{"message":"down"}})", {}};
                }
                const bool isPro = (mode == ValidateMode::FreshPro);
                return {200, "application/json", QJsonDocument(QJsonObject{
                    {u"valid"_s, true},
                    {u"plan"_s, isPro ? u"pro"_s : u"free"_s},
                    {u"token"_s, isPro ? freshProJwt : freeDowngradeJwt},
                    {u"features"_s, QJsonObject{{u"nexaAi"_s, isPro}, {u"nexaAiMonthlyRequests"_s, isPro ? 1000 : 0}, {u"seats"_s, 1}}},
                }).toJson(QJsonDocument::Compact), {}};
            }
            if (req.path == u"/api/assistant/v1/chat/completions"_s) {
                CHECK(req.auth == ("Bearer " + freshProJwt.toUtf8()));
                const QJsonArray msgs = QJsonDocument::fromJson(req.body).object().value(u"messages"_s).toArray();
                if (!msgs.isEmpty()) receivedChatPrompts.append(msgs.last().toObject().value(u"content"_s).toString());
                const QByteArray sse =
                    "data: {\"choices\":[{\"delta\":{\"content\":\"Queued prompt answered.\"},\"finish_reason\":\"stop\"}]}\n\n"
                    "data: [DONE]\n\n";
                return {200, "text/event-stream", sse, {{"X-Nexa-Remaining", "999"}}};
            }
            return {404, "application/json", {}, {}};
        });

        qputenv("NEXA_LICENSE_API_URL", server.licenseValidateUrl().toUtf8());
        qputenv("NEXA_ALLOW_INSECURE_LICENSE_API", "1");

        // Subcase A: Fresh Pro refresh + queued text delivered once connected.
        seedOfflineGraceCache();
        mode = ValidateMode::FreshPro;
        {
            AccountManager account(accountPath);
            account.start();
            REQUIRE(account.verifiedFeatures().nexaAi);
            REQUIRE_FALSE(account.hasFreshLicenseToken());

            Recorder recorder;
            PhoneLiveController ctrl(&recorder, &account);
            ctrl.startNexaAi(u"nexa-fast"_s, u"troy"_s);
            REQUIRE(ctrl.isActive());
            REQUIRE(ctrl.phase() == LivePhase::Starting);
            ctrl.submitText(u"Queued hello during refresh"_s);

            REQUIRE(QTest::qWaitFor([&] {
                return receivedChatPrompts.contains(u"Queued hello during refresh"_s)
                       && ctrl.phase() == LivePhase::Watching;
            }, 5'000));
            ctrl.stop();
        }

        // Subcase B: Server offline (HTTP 500) -> fails FAST (well under 3 s, not hanging 10 s) and preserves error ticker.
        seedOfflineGraceCache();
        mode = ValidateMode::Server500;
        {
            AccountManager account(accountPath);
            account.start();
            REQUIRE(account.verifiedFeatures().nexaAi);
            REQUIRE_FALSE(account.hasFreshLicenseToken());

            Recorder recorder;
            PhoneLiveController ctrl(&recorder, &account);
            QSignalSpy errSpy(&ctrl, &PhoneLiveController::errorOccurred);
            ctrl.startNexaAi(u"nexa-fast"_s, u"troy"_s);
            REQUIRE(QTest::qWaitFor([&] { return !ctrl.isActive() && errSpy.count() >= 1; }, 3'000));
            CHECK_FALSE(ctrl.ticker().isEmpty());
        }

        // Subcase C: Server downgrades account to Free -> fails closed immediately!
        seedOfflineGraceCache();
        mode = ValidateMode::DowngradeFree;
        {
            AccountManager account(accountPath);
            account.start();
            REQUIRE(account.verifiedFeatures().nexaAi);

            Recorder recorder;
            PhoneLiveController ctrl(&recorder, &account);
            QSignalSpy errSpy(&ctrl, &PhoneLiveController::errorOccurred);
            ctrl.startNexaAi(u"nexa-fast"_s, u"troy"_s);
            REQUIRE(QTest::qWaitFor([&] { return !ctrl.isActive() && errSpy.count() >= 1; }, 3'000));
            CHECK_FALSE(ctrl.hasProEntitlement());
            CHECK(ctrl.ticker().contains(u"Pro"_s));
        }
    }

    SECTION("HTTP 401 refreshes expired JWT once and retries cleanly; HTTP 403 on chat or TTS fails closed immediately") {
        QTemporaryDir dir;
        REQUIRE(dir.isValid());
        const QString accountPath = dir.filePath(u"account.ini"_s);
        const QString fp = AccountManager::deviceFingerprint(accountPath);
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        const QString jwt1 = test::signAssistantJwt(
            u"pro"_s, fp, now, now + 900,
            QJsonObject{{u"nexaAi"_s, true}, {u"nexaAiMonthlyRequests"_s, 1000}, {u"seats"_s, 1}},
            u"assistant"_s, test::devSeed(), 71);
        const QString jwt2 = test::signAssistantJwt(
            u"pro"_s, fp, now + 1, now + 1800,
            QJsonObject{{u"nexaAi"_s, true}, {u"nexaAiMonthlyRequests"_s, 1000}, {u"seats"_s, 1}},
            u"assistant"_s, test::devSeed(), 71);

        int validateCalls = 0;
        int chatCalls = 0;
        int ttsCalls = 0;
        bool return403OnChat = false;
        bool return403OnTts = false;

        MockRelayServer server([&](const MockRelayServer::RecordedRequest &req) -> MockRelayServer::Reply {
            if (req.path == u"/api/license/validate"_s) {
                ++validateCalls;
                const QString &tok = (validateCalls == 1) ? jwt1 : jwt2;
                return {200, "application/json", QJsonDocument(QJsonObject{
                    {u"valid"_s, true}, {u"plan"_s, u"pro"_s}, {u"token"_s, tok},
                    {u"features"_s, QJsonObject{{u"nexaAi"_s, true}, {u"nexaAiMonthlyRequests"_s, 1000}, {u"seats"_s, 1}}},
                }).toJson(QJsonDocument::Compact), {}};
            }
            if (req.path == u"/api/assistant/v1/chat/completions"_s) {
                ++chatCalls;
                if (return403OnChat) {
                    return {403, "application/json", R"({"ok":false,"error":{"code":"AI_NOT_ENTITLED","message":"Pro required"}})", {}};
                }
                if (req.auth == ("Bearer " + jwt1.toUtf8())) {
                    return {401, "application/json", R"({"ok":false,"error":{"code":"UNAUTHORIZED","message":"token expired"}})", {}};
                }
                CHECK(req.auth == ("Bearer " + jwt2.toUtf8()));
                const QByteArray sse =
                    "data: {\"choices\":[{\"delta\":{\"content\":\"Sentence one. Sentence two.\"},\"finish_reason\":\"stop\"}]}\n\n"
                    "data: [DONE]\n\n";
                return {200, "text/event-stream", sse, {}};
            }
            if (req.path == u"/api/assistant/v1/audio/speech"_s) {
                ++ttsCalls;
                if (return403OnTts) {
                    return {403, "application/json", R"({"ok":false,"error":{"code":"AI_NOT_ENTITLED","message":"Pro required"}})", {}};
                }
                return {404, "application/json", {}, {}};
            }
            return {200, "application/json", R"({"used":0,"limit":1000,"remaining":1000})", {}};
        });

        qputenv("NEXA_LICENSE_API_URL", server.licenseValidateUrl().toUtf8());
        qputenv("NEXA_ALLOW_INSECURE_LICENSE_API", "1");

        AccountManager account(accountPath);
        QSignalSpy actSpy(&account, &AccountManager::activationFinished);
        account.activate(u"NDM-AAAA-BBBB-CCCC"_s);
        REQUIRE(actSpy.wait(3'000));
        REQUIRE(account.licenseToken() == jwt1);

        // 1. HTTP 401 on chat -> refreshes token to jwt2 and retries seamlessly!
        NexaAiLiveSession session(&account);
        QSignalSpy turnSpy(&session, &ILiveSession::turnComplete);
        QSignalSpy failSpy(&session, &ILiveSession::failed);
        QString streamed;
        QObject::connect(&session, &ILiveSession::outputTranscriptDelta, &session,
                         [&](const QString &d) { streamed += d; });
        session.connectSession(LiveSessionConfig{.model = u"nexa-fast"_s, .voiceName = u"troy"_s, .requestAudioOutput = false});
        session.sendUserText(u"After Doze"_s, true);
        REQUIRE(turnSpy.wait(5'000));
        CHECK(chatCalls == 2);
        CHECK(account.licenseToken() == jwt2);
        CHECK(streamed == u"Sentence one. Sentence two."_s);
        CHECK(failSpy.isEmpty());

        // 2. HTTP 403 on chat -> fails closed IMMEDIATELY without retry!
        const int chatsBefore403 = chatCalls;
        return403OnChat = true;
        session.sendUserText(u"Blocked"_s, true);
        REQUIRE(failSpy.wait(3'000));
        CHECK(session.status() == LiveSessionStatus::Error);
        CHECK(failSpy.last().first().value<Error>().code == ErrorCode::Unauthorized);
        CHECK(chatCalls == chatsBefore403 + 1);

        // 3. HTTP 403 on TTS -> clears queue and fails closed IMMEDIATELY (only 1 TTS hit, not 2 for 2 sentences)!
        return403OnChat = false;
        return403OnTts = true;
        ttsCalls = 0;
        failSpy.clear();
        session.connectSession(LiveSessionConfig{.model = u"nexa-fast"_s, .voiceName = u"troy"_s, .requestAudioOutput = true});
        session.sendUserText(u"Two sentences"_s, true);
        REQUIRE(failSpy.wait(5'000));
        CHECK(session.status() == LiveSessionStatus::Error);
        CHECK(failSpy.last().first().value<Error>().code == ErrorCode::Unauthorized);
        CHECK(ttsCalls == 1);
    }

    SECTION("Vision-blind retry handles HTTP 400 image rejection and HTTP 502 relay refusal, and Talk flush / echo-tail work") {
        QTemporaryDir dir;
        REQUIRE(dir.isValid());
        const QString accountPath = dir.filePath(u"account.ini"_s);
        const QString fp = AccountManager::deviceFingerprint(accountPath);
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        const QString proJwt = test::signAssistantJwt(
            u"pro"_s, fp, now, now + 900,
            QJsonObject{{u"nexaAi"_s, true}, {u"nexaAiMonthlyRequests"_s, 1000}, {u"seats"_s, 1}},
            u"assistant"_s, test::devSeed(), 73);

        int imageRejectionStatus = 400;
        int chatImageRequests = 0;
        int chatTextOnlyRequests = 0;
        int sttHits = 0;

        MockRelayServer server([&](const MockRelayServer::RecordedRequest &req) -> MockRelayServer::Reply {
            if (req.path == u"/api/license/validate"_s) {
                return {200, "application/json", QJsonDocument(QJsonObject{
                    {u"valid"_s, true}, {u"plan"_s, u"pro"_s}, {u"token"_s, proJwt},
                    {u"features"_s, QJsonObject{{u"nexaAi"_s, true}, {u"nexaAiMonthlyRequests"_s, 1000}, {u"seats"_s, 1}}},
                }).toJson(QJsonDocument::Compact), {}};
            }
            if (req.path == u"/api/assistant/v1/chat/completions"_s) {
                const bool hasImage = req.body.contains("image_url");
                if (hasImage) {
                    ++chatImageRequests;
                    if (imageRejectionStatus == 400) {
                        return {400, "application/json",
                                R"({"error":{"message":"content[1].type has unsupported value \"image_url\""}})", {}};
                    }
                    return {502, "application/json",
                            R"({"ok":false,"error":{"code":"AI_UPSTREAM","message":"Nexa AI's model provider refused the request — try again in a moment"}})", {}};
                }
                ++chatTextOnlyRequests;
                const QByteArray sse =
                    "data: {\"choices\":[{\"delta\":{\"content\":\"Text fallback ok.\"},\"finish_reason\":\"stop\"}]}\n\n"
                    "data: [DONE]\n\n";
                return {200, "text/event-stream", sse, {}};
            }
            if (req.path == u"/api/assistant/v1/audio/transcriptions"_s) {
                ++sttHits;
                return {200, "application/json", R"({"text":"flushed prompt"})", {}};
            }
            return {404, "application/json", {}, {}};
        });

        qputenv("NEXA_LICENSE_API_URL", server.licenseValidateUrl().toUtf8());
        qputenv("NEXA_ALLOW_INSECURE_LICENSE_API", "1");

        AccountManager account(accountPath);
        QSignalSpy actSpy(&account, &AccountManager::activationFinished);
        account.activate(u"NDM-AAAA-BBBB-CCCC"_s);
        REQUIRE(actSpy.wait(3'000));

        // 1. HTTP 400 image_url rejection -> single text-only retry succeeds & latches modelBlind_.
        {
            NexaAiLiveSession session(&account);
            QSignalSpy turnSpy(&session, &ILiveSession::turnComplete);
            QSignalSpy failSpy(&session, &ILiveSession::failed);
            session.connectSession(LiveSessionConfig{.model = u"nexa-fast"_s, .requestAudioOutput = false});
            session.sendVideoFrameJpeg(makeTinyJpeg());
            session.sendUserText(u"Describe this"_s, true);
            REQUIRE(turnSpy.wait(5'000));
            CHECK(chatImageRequests == 1);
            CHECK(chatTextOnlyRequests == 1);
            CHECK(session.isModelBlind());
            CHECK(failSpy.isEmpty());

            // Subsequent turn skips image_url immediately without wasting a 400 round-trip.
            session.sendVideoFrameJpeg(makeTinyJpeg());
            session.sendUserText(u"Second turn"_s, true);
            REQUIRE(turnSpy.wait(5'000));
            CHECK(chatImageRequests == 1);
            CHECK(chatTextOnlyRequests == 2);
        }

        // 2. HTTP 502 relay refusal when image attached -> retries text-only & latches modelBlind_.
        imageRejectionStatus = 502;
        chatImageRequests = 0;
        chatTextOnlyRequests = 0;
        {
            NexaAiLiveSession session(&account);
            QSignalSpy turnSpy(&session, &ILiveSession::turnComplete);
            session.connectSession(LiveSessionConfig{.model = u"nexa-fast"_s, .requestAudioOutput = false});
            session.sendVideoFrameJpeg(makeTinyJpeg());
            session.sendUserText(u"Describe via relay"_s, true);
            REQUIRE(turnSpy.wait(5'000));
            CHECK(chatImageRequests == 1);
            CHECK(chatTextOnlyRequests == 1);
            CHECK(session.isModelBlind());

            // 3. Echo-tail cooldown ignores mic right after playback stops.
            const QByteArray loud = makeTonePcm16k(100, 0.40);
            session.setPlaybackActive(true);
            session.setPlaybackActive(false);
            session.sendAudioPcm16k(loud);
            CHECK_FALSE(session.isCapturingSpeech());

            // 4. After cooldown elapses, speech is captured and flushSpeech() dispatches STT immediately without silence wait.
            QTest::qWait(350);
            for (int i = 0; i < 4; ++i) session.sendAudioPcm16k(loud);
            REQUIRE(session.isCapturingSpeech());
            session.flushSpeech();
            CHECK_FALSE(session.isCapturingSpeech());
            REQUIRE(QTest::qWaitFor([&] { return sttHits == 1 && chatTextOnlyRequests == 2; }, 5'000));
        }
    }
}
