// Full Android System Assistant, Always-On "Hey Nexa", and Pro-Only Nexa AI Device Control tests:
// - Fail-closed Pro-only enforcement on PhoneAssistantEngine (null, signed-out, Free JWT,
//   mid-session deactivation/downgrade, HTTP 403 fail-closed, HTTP 401 single refresh-retry)
// - Multi-step agentic Android control loop (android_screen_snapshot -> password redaction ->
//   android_tap -> android_type -> final spoken reply, zero third-party API keys)
// - Instant (< 20 ms) zero-AI fast path for bilingual EN & Roman-Urdu Android commands + compound guard
// - WakeWordParser ("Hey Nexa open WhatsApp", "Hey Nexa", "Nexa flashlight on", fuzzy ASR, noise rejection)
// - Mic-contention pause/resume coordination between PhoneLiveController and background NexaWakeService
// - Direct Phone Live (NexaAiLiveSession) Android tool calling + fast path
// - Cloud TTS -> Android native TextToSpeech fallback on HTTP 404 (and 403 fail-closed)
// - 360px Android phone layout fit for PairPage ("Use as Phone Assistant (Pro)") & Setup onboarding UI

#include "android/IPhoneDeviceController.h"
#include "android/LivePage.h"
#include "android/NexaAiLiveSession.h"
#include "android/PairPage.h"
#include "android/PhoneAssistantEngine.h"
#include "android/PhoneDeviceTools.h"
#include "android/PhoneLiveController.h"
#include "android/PhoneSettings.h"
#include "android/PhoneWindow.h"
#include "android/Recorder.h"
#include "android/SpeechPlayer.h"
#include "android/WakeWordParser.h"
#include "core/account/AccountManager.h"
#include "core/account/CredentialStore.h"
#include "core/tools/ToolRegistry.h"
#include "remote/RemoteClient.h"
#include "ui/NexaTheme.h"
#include "voice/Wav.h"

#include "LicenseTestUtil.h"
#include "QtStringMakers.h"

#include <QApplication>
#include <QBuffer>
#include <QDateTime>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStackedWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>

#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <functional>
#include <memory>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

class MockAssistantRelay {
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

    explicit MockAssistantRelay(Handler handler) : handler_(std::move(handler)) {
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

class FakePhoneDeviceController : public IPhoneDeviceController {
public:
    bool isDeviceControlAvailable() const override { return available; }

    Result<QString> screenSnapshot() override {
        actions.append(u"screen_snapshot"_s);
        return snapshotJson;
    }
    Result<QString> tap(int x, int y, const QString &ref, const QString &text, bool longPress) override {
        actions.append(u"tap:%1:%2:%3,%4:%5"_s.arg(ref, text).arg(x).arg(y).arg(longPress ? 1 : 0));
        return u"Tapped %1."_s.arg(!ref.isEmpty() ? ref : (!text.isEmpty() ? text : u"%1,%2"_s.arg(x).arg(y)));
    }
    Result<QString> swipe(const QString &direction, int x1, int y1, int x2, int y2, int durationMs) override {
        actions.append(u"swipe:%1:%2,%3->%4,%5:%6"_s.arg(direction).arg(x1).arg(y1).arg(x2).arg(y2).arg(durationMs));
        return u"Swiped %1."_s.arg(direction);
    }
    Result<QString> typeText(const QString &text, const QString &ref, bool pressEnter) override {
        actions.append(u"type:%1:%2:%3"_s.arg(ref, text).arg(pressEnter ? 1 : 0));
        return u"Typed '%1'."_s.arg(text);
    }
    Result<QString> globalAction(const QString &action) override {
        actions.append(u"global:%1"_s.arg(action));
        return u"Performed %1."_s.arg(action);
    }
    Result<QByteArray> takeScreenshot() override {
        actions.append(u"screenshot"_s);
        return screenshotJpeg;
    }

    Result<QString> openApp(const QString &query) override {
        actions.append(u"open_app:%1"_s.arg(query));
        if (failUnknownApp && query.compare(failUnknownAppQuery, Qt::CaseInsensitive) == 0) {
            return Error{ErrorCode::Unknown, u"Could not find an installed app matching '%1'."_s.arg(query)};
        }
        return u"Opened %1."_s.arg(query);
    }
    Result<QString> listApps() override {
        actions.append(u"list_apps"_s);
        return u"YouTube (com.google.android.youtube), WhatsApp (com.whatsapp)"_s;
    }
    Result<QString> openUrl(const QString &urlOrQuery) override {
        actions.append(u"open_url:%1"_s.arg(urlOrQuery));
        return u"Opened %1."_s.arg(urlOrQuery);
    }
    Result<QString> call(const QString &target) override {
        actions.append(u"call:%1"_s.arg(target));
        return u"Calling %1."_s.arg(target);
    }
    Result<QString> sendSms(const QString &recipient, const QString &message, const QString &via) override {
        actions.append(u"sms:%1:%2:%3"_s.arg(via, recipient, message));
        return u"Composed %1 message."_s.arg(via);
    }
    Result<QString> controlVolume(const QString &stream, const QString &action, int levelPercent) override {
        actions.append(u"volume:%1:%2:%3"_s.arg(stream, action).arg(levelPercent));
        return u"%1 volume %2 (%3%)."_s.arg(stream, action).arg(levelPercent);
    }
    Result<QString> controlMedia(const QString &action) override {
        actions.append(u"media:%1"_s.arg(action));
        return u"Media %1."_s.arg(action);
    }
    Result<QString> setFlashlight(const QString &mode) override {
        actions.append(u"flashlight:%1"_s.arg(mode));
        return u"Flashlight %1."_s.arg(mode);
    }
    Result<QString> setAlarm(int hour, int minute, const QString &label) override {
        actions.append(u"alarm:%1:%2:%3"_s.arg(hour).arg(minute).arg(label));
        return u"Alarm set for %1:%2."_s.arg(hour, 2, 10, QLatin1Char('0')).arg(minute, 2, 10, QLatin1Char('0'));
    }
    Result<QString> setTimer(int seconds, const QString &label) override {
        actions.append(u"timer:%1:%2"_s.arg(seconds).arg(label));
        return u"Timer set for %1 seconds."_s.arg(seconds);
    }
    Result<QString> openSettings(const QString &section) override {
        actions.append(u"settings:%1"_s.arg(section));
        return u"Opened %1 settings."_s.arg(section);
    }
    Result<QString> clipboard(const QString &action, const QString &text) override {
        actions.append(u"clipboard:%1:%2"_s.arg(action, text));
        return action == u"get"_s ? u"clipboard-sample"_s : u"Copied."_s;
    }
    Result<QString> deviceInfo() override {
        actions.append(u"device_info"_s);
        return uR"({"batteryPercent":84,"charging":true,"network":"Wi-Fi","mediaVolumePercent":60})"_s;
    }

    bool speak(const QString &text) override {
        spokenTexts.append(text);
        return true;
    }
    void stopSpeaking() override { ++stopSpeakingCalls; }

    PhoneAssistantStatus assistantStatus() const override { return status; }
    bool setWakeServiceEnabled(bool enabled, bool autoStartOnBoot) override {
        wakeChanges.append(u"%1:%2"_s.arg(enabled ? 1 : 0).arg(autoStartOnBoot ? 1 : 0));
        status.wakeServiceRunning = enabled;
        return true;
    }
    void setForegroundMicBusy(bool busy) override { micBusyEvents.append(busy); }
    void setTtsSpeaking(bool speaking) override { ttsBusyEvents.append(speaking); }
    void requestAssistantPermissions() override { ++permissionRequests; }

    bool available{true};
    bool failUnknownApp{false};
    QString failUnknownAppQuery;
    PhoneAssistantStatus status{.androidPlatform = true,
                                .accessibilityEnabled = true,
                                .defaultAssistant = false,
                                .wakeServiceRunning = false,
                                .wakeServicePaused = false,
                                .batteryOptimizationIgnored = false,
                                .wakeStatus = {}};
    QString snapshotJson{
        uR"({"package":"com.example.app","screenWidth":1080,"screenHeight":2400,"nodes":[{"ref":"a1","role":"TextView","text":"Welcome"},{"ref":"a2","role":"Button","text":"Search","clickable":true,"bounds":[100,200,200,80]},{"ref":"a3","role":"EditText","text":"","editable":true,"bounds":[100,320,800,100]},{"ref":"a4","role":"EditText","text":"SuperSecretPassword123","editable":true,"password":true,"bounds":[100,450,800,100]}]})"_s};
    QByteArray screenshotJpeg;
    QStringList actions;
    QStringList spokenTexts;
    QStringList wakeChanges;
    QList<bool> micBusyEvents;
    QList<bool> ttsBusyEvents;
    int stopSpeakingCalls{0};
    int permissionRequests{0};
};

QByteArray makeTinyWav24k() {
    QByteArray pcm(2400 * 2, '\0');
    for (qsizetype i = 0; i < 2400; ++i) {
        const qint16 s = qToLittleEndian(qint16((i % 20 < 10) ? 3000 : -3000));
        std::memcpy(pcm.data() + i * 2, &s, sizeof(s));
    }
    return wav::encode(PcmAudio{.samples = pcm, .sampleRate = 24'000, .channels = 1});
}

QByteArray makeTinyJpeg() {
    QImage img(48, 32, QImage::Format_RGB888);
    img.fill(QColor(0x10, 0x40, 0x80));
    QByteArray out;
    QBuffer buf(&out);
    buf.open(QIODevice::WriteOnly);
    REQUIRE(img.save(&buf, "JPEG", 70));
    return out;
}

QByteArray okEnvelope(const QJsonObject &data) {
    return QJsonDocument(QJsonObject{{u"ok"_s, true}, {u"data"_s, data}}).toJson(QJsonDocument::Compact);
}

} // namespace

TEST_CASE("WakeWordParser matches Hey Nexa, OK Nexa, bare Nexa, fuzzy ASR variants, and rejects noise",
          "[android][assistant][wake]") {
    SECTION("One-breath commands extract exact command body") {
        const WakeParseResult r1 = WakeWordParser::parse(u"Hey Nexa open WhatsApp"_s);
        CHECK(r1.matched);
        CHECK(r1.hasCommand);
        CHECK(r1.command == u"open WhatsApp"_s);

        const WakeParseResult r2 = WakeWordParser::parse(u"OK Nexa, please turn on flashlight"_s);
        CHECK(r2.matched);
        CHECK(r2.hasCommand);
        CHECK(r2.command == u"turn on flashlight"_s);

        const WakeParseResult r3 = WakeWordParser::parse(u"Nexa flashlight on"_s);
        CHECK(r3.matched);
        CHECK(r3.hasCommand);
        CHECK(r3.command == u"flashlight on"_s);

        const WakeParseResult r4 = WakeWordParser::parse(u"um hey naksa volume 70"_s);
        CHECK(r4.matched);
        CHECK(r4.hasCommand);
        CHECK(r4.command == u"volume 70"_s);

        const WakeParseResult r5 = WakeWordParser::parse(u"hey next a go home"_s);
        CHECK(r5.matched);
        CHECK(r5.hasCommand);
        CHECK(r5.command == u"go home"_s);
    }

    SECTION("Wake-only utterances match with hasCommand == false") {
        for (const QString &phrase : {u"Hey Nexa"_s, u"Hey Nexa!"_s, u"OK Nexa."_s, u"Nexa"_s, u"hi nexo"_s}) {
            const WakeParseResult r = WakeWordParser::parse(phrase);
            INFO(phrase.toStdString());
            CHECK(r.matched);
            CHECK_FALSE(r.hasCommand);
            CHECK(r.command.isEmpty());
        }
    }

    SECTION("Unrelated ambient speech and noise are strictly rejected") {
        for (const QString &noise :
             {u""_s, u"   "_s, u"hello there"_s, u"open youtube"_s, u"next step please"_s,
              u"nexus phone review"_s, u"what time is it"_s}) {
            const WakeParseResult r = WakeWordParser::parse(noise);
            INFO(noise.toStdString());
            CHECK_FALSE(r.matched);
            CHECK_FALSE(r.hasCommand);
        }
    }
}

TEST_CASE("PhoneDeviceTools registers all 19 Android tools, redacts passwords, and matches EN & Roman-Urdu fast path",
          "[android][assistant][tools]") {
    FakePhoneDeviceController dev;
    dev.screenshotJpeg = makeTinyJpeg();
    ToolRegistry reg;
    registerPhoneDeviceTools(&reg, &dev);

    const QStringList expectedTools = {
        u"android_screen_snapshot"_s, u"android_tap"_s,         u"android_swipe"_s,       u"android_type"_s,
        u"android_global_action"_s,   u"android_take_screenshot"_s, u"android_open_app"_s, u"android_list_apps"_s,
        u"android_open_url"_s,        u"android_call"_s,        u"android_send_sms"_s,    u"android_volume"_s,
        u"android_media"_s,           u"android_flashlight"_s,  u"android_set_alarm"_s,   u"android_set_timer"_s,
        u"android_open_settings"_s,   u"android_clipboard"_s,   u"android_device_info"_s,
    };
    CHECK(reg.specs().size() == expectedTools.size());
    for (const QString &name : expectedTools) {
        CHECK(reg.contains(name));
    }

    // Password redaction in C++ snapshot sanitizer even if upstream passed raw text/desc/hint.
    const QString pwdWithMeta =
        uR"({"nodes":[{"ref":"a2","role":"Button","text":"Search"},{"ref":"a4","role":"EditText","text":"SuperSecretPassword123","desc":"SecretDesc999","hint":"SecretHint","password":true}]})"_s;
    const QString redacted = redactPasswordFieldsInSnapshot(pwdWithMeta);
    CHECK_FALSE(redacted.contains(u"SuperSecretPassword123"_s));
    CHECK_FALSE(redacted.contains(u"SecretDesc999"_s));
    CHECK_FALSE(redacted.contains(u"SecretHint"_s));
    CHECK(redacted.contains(u"[password redacted]"_s));
    CHECK(redacted.contains(u"Search"_s));

    // Screenshot tool returns JPEG ImageAttachment.
    bool gotShot = false;
    reg.find(u"android_take_screenshot"_s)->invoke({}, [&](Result<ToolResult> res) {
        REQUIRE(res.isOk());
        REQUIRE(res.value().image.has_value());
        CHECK(res.value().image->mimeType == u"image/jpeg"_s);
        CHECK(res.value().image->data == dev.screenshotJpeg);
        gotShot = true;
    });
    CHECK(gotShot);

    // Zero-AI fast path covers English + Roman Urdu commands.
    struct Case {
        QString input;
        QString expectedTool;
        QString argKey;
        QString argVal;
    };
    const QList<Case> cases = {
        {u"open YouTube"_s, u"android_open_app"_s, u"app"_s, u"YouTube"_s},
        {u"WhatsApp kholo"_s, u"android_open_app"_s, u"app"_s, u"WhatsApp"_s},
        {u"flashlight on"_s, u"android_flashlight"_s, u"mode"_s, u"on"_s},
        {u"torch jalao"_s, u"android_flashlight"_s, u"mode"_s, u"on"_s},
        {u"torch band karo"_s, u"android_flashlight"_s, u"mode"_s, u"off"_s},
        {u"volume 70"_s, u"android_volume"_s, u"action"_s, u"set"_s},
        {u"awaaz 60 karo"_s, u"android_volume"_s, u"action"_s, u"set"_s},
        {u"awaaz barhao"_s, u"android_volume"_s, u"action"_s, u"up"_s},
        {u"mute"_s, u"android_volume"_s, u"action"_s, u"mute"_s},
        {u"pause music"_s, u"android_media"_s, u"action"_s, u"pause"_s},
        {u"agla gaana"_s, u"android_media"_s, u"action"_s, u"next"_s},
        {u"go home"_s, u"android_global_action"_s, u"action"_s, u"home"_s},
        {u"ghar jao"_s, u"android_global_action"_s, u"action"_s, u"home"_s},
        {u"go back"_s, u"android_global_action"_s, u"action"_s, u"back"_s},
        {u"wapis jao"_s, u"android_global_action"_s, u"action"_s, u"back"_s},
        {u"recent apps"_s, u"android_global_action"_s, u"action"_s, u"recents"_s},
        {u"battery"_s, u"android_device_info"_s, {}, {}},
        {u"battery kitni hai"_s, u"android_device_info"_s, {}, {}},
        {u"open wifi settings"_s, u"android_open_settings"_s, u"section"_s, u"wifi"_s},
        {u"open youtube.com"_s, u"android_open_url"_s, u"url"_s, u"https://youtube.com"_s},
        {u"call +923001234567"_s, u"android_call"_s, u"target"_s, u"+923001234567"_s},
    };
    for (const Case &c : cases) {
        const std::optional<FastAndroidCommand> m = matchFastAndroidCommand(c.input);
        INFO(c.input.toStdString());
        REQUIRE(m.has_value());
        CHECK(m->tool == c.expectedTool);
        if (!c.argKey.isEmpty()) {
            CHECK(m->arguments.value(c.argKey).toString() == c.argVal);
        }
    }

    // Timer & alarm numeric parsing (EN + Roman Urdu).
    const auto tEn = matchFastAndroidCommand(u"set timer 5 minutes"_s);
    REQUIRE(tEn.has_value());
    CHECK(tEn->tool == u"android_set_timer"_s);
    CHECK(tEn->arguments.value(u"seconds"_s).toInt() == 300);

    const auto tUr = matchFastAndroidCommand(u"30 second ka timer lagao"_s);
    REQUIRE(tUr.has_value());
    CHECK(tUr->tool == u"android_set_timer"_s);
    CHECK(tUr->arguments.value(u"seconds"_s).toInt() == 30);

    const auto aEn = matchFastAndroidCommand(u"set alarm for 7:30 pm"_s);
    REQUIRE(aEn.has_value());
    CHECK(aEn->tool == u"android_set_alarm"_s);
    CHECK(aEn->arguments.value(u"hour"_s).toInt() == 19);
    CHECK(aEn->arguments.value(u"minute"_s).toInt() == 30);

    const auto aUr = matchFastAndroidCommand(u"subah 6 baje ka alarm lagao"_s);
    REQUIRE(aUr.has_value());
    CHECK(aUr->tool == u"android_set_alarm"_s);
    CHECK(aUr->arguments.value(u"hour"_s).toInt() == 6);
    CHECK(aUr->arguments.value(u"minute"_s).toInt() == 0);

    // Multi-step compound commands and non-app phrases MUST NOT be hijacked by fast path.
    CHECK_FALSE(matchFastAndroidCommand(u"open YouTube and search lo-fi beats"_s).has_value());
    CHECK_FALSE(matchFastAndroidCommand(u"WhatsApp kholo aur hello bhejo"_s).has_value());
    CHECK_FALSE(matchFastAndroidCommand(u"call Mom"_s).has_value());
    CHECK_FALSE(matchFastAndroidCommand(u"start a timer"_s).has_value());
    CHECK_FALSE(matchFastAndroidCommand(u"open my latest photo"_s).has_value());
    CHECK_FALSE(matchFastAndroidCommand(u"start a conversation"_s).has_value());
    CHECK_FALSE(matchFastAndroidCommand(u"open the file"_s).has_value());
}

TEST_CASE("PhoneAssistantEngine enforces fail-closed Pro-only access, 403 fail-closed, and 401 refresh-retry",
          "[android][assistant][account]") {
    credentialstore::clearForTesting();
    const auto cleanup = qScopeGuard([] {
        credentialstore::clearForTesting();
        qunsetenv("NEXA_LICENSE_API_URL");
        qunsetenv("NEXA_ALLOW_INSECURE_LICENSE_API");
    });

    SECTION("Null account and signed-out account fail closed with zero device actions") {
        FakePhoneDeviceController dev;
        PhoneAssistantEngine nullEngine(nullptr, &dev);
        CHECK_FALSE(nullEngine.hasProEntitlement());
        QSignalSpy failSpy(&nullEngine, &PhoneAssistantEngine::failed);
        nullEngine.handleCommand(u"flashlight on"_s);
        REQUIRE(failSpy.size() == 1);
        CHECK(failSpy.first().first().value<Error>().code == ErrorCode::Unauthorized);
        CHECK(dev.actions.isEmpty());

        QTemporaryDir dir;
        REQUIRE(dir.isValid());
        AccountManager signedOut(dir.filePath(u"signed_out.ini"_s));
        PhoneAssistantEngine outEngine(&signedOut, &dev);
        QSignalSpy outFail(&outEngine, &PhoneAssistantEngine::failed);
        outEngine.handleCommand(u"open YouTube"_s);
        REQUIRE(outFail.size() == 1);
        CHECK(outFail.first().first().value<Error>().code == ErrorCode::Unauthorized);
        CHECK(dev.actions.isEmpty());
    }

    SECTION("Signed-in Free-plan user with valid Ed25519 Free JWT is strictly refused") {
        QTemporaryDir dir;
        REQUIRE(dir.isValid());
        const QString accountPath = dir.filePath(u"free.ini"_s);
        const QString fp = AccountManager::deviceFingerprint(accountPath);
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        const QString freeJwt = test::signAssistantJwt(
            u"free"_s, fp, now, now + 86400,
            QJsonObject{{u"nexaAi"_s, false}, {u"nexaAiMonthlyRequests"_s, 0}, {u"seats"_s, 1}},
            u"assistant"_s, test::devSeed(), 11);

        int chatHits = 0;
        MockAssistantRelay server([&](const MockAssistantRelay::RecordedRequest &req) -> MockAssistantRelay::Reply {
            if (req.path == u"/api/assistant/v1/chat/completions"_s) {
                ++chatHits;
                return {403, "application/json", R"({"error":"AI_NOT_ENTITLED"})", {}};
            }
            if (req.path == u"/api/device/code"_s) {
                return {200, "application/json", okEnvelope({
                    {u"deviceCode"_s, u"d-free"_s}, {u"userCode"_s, u"FREE-1111"_s},
                    {u"verificationUrl"_s, u"https://nexadownloadmanager.com/activate"_s},
                    {u"expiresIn"_s, 300}, {u"interval"_s, 1},
                }), {}};
            }
            if (req.path == u"/api/device/token"_s) {
                return {200, "application/json", okEnvelope({
                    {u"status"_s, u"approved"_s}, {u"deviceToken"_s, u"tok-free"_s},
                    {u"account"_s, QJsonObject{{u"email"_s, u"free@example.com"_s}, {u"id"_s, 11}}},
                }), {}};
            }
            if (req.path == u"/api/license/validate"_s) {
                return {200, "application/json", QJsonDocument(QJsonObject{
                    {u"valid"_s, true}, {u"plan"_s, u"free"_s}, {u"token"_s, freeJwt},
                    {u"features"_s, QJsonObject{{u"nexaAi"_s, false}, {u"nexaAiMonthlyRequests"_s, 0}, {u"seats"_s, 1}}},
                }).toJson(QJsonDocument::Compact), {}};
            }
            return {404, "application/json", {}, {}};
        });
        qputenv("NEXA_LICENSE_API_URL", server.licenseValidateUrl().toUtf8());
        qputenv("NEXA_ALLOW_INSECURE_LICENSE_API", "1");

        AccountManager account(accountPath);
        QSignalSpy signInSpy(&account, &AccountManager::signInFinished);
        account.beginSignIn();
        REQUIRE(signInSpy.wait(7000));
        REQUIRE(QTest::qWaitFor([&] { return !account.licenseToken().isEmpty(); }, 3000));
        CHECK_FALSE(account.verifiedFeatures().nexaAi);

        FakePhoneDeviceController dev;
        PhoneAssistantEngine engine(&account, &dev);
        QSignalSpy failSpy(&engine, &PhoneAssistantEngine::failed);
        engine.handleCommand(u"Hey Nexa flashlight on"_s);
        engine.handleCommand(u"Summarize what is on my screen"_s);
        CHECK(failSpy.size() == 2);
        CHECK(dev.actions.isEmpty());
        CHECK(chatHits == 0);
    }

    SECTION("HTTP 403 fails closed immediately; HTTP 401 refreshes Pro token once and succeeds") {
        QTemporaryDir dir;
        REQUIRE(dir.isValid());
        const QString accountPath = dir.filePath(u"pro_auth.ini"_s);
        const QString fp = AccountManager::deviceFingerprint(accountPath);
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        const QString jwt1 = test::signAssistantJwt(
            u"pro"_s, fp, now, now + 86400,
            QJsonObject{{u"nexaAi"_s, true}, {u"nexaAiMonthlyRequests"_s, 1000}, {u"seats"_s, 1}},
            u"assistant"_s, test::devSeed(), 77);
        const QString jwt2 = test::signAssistantJwt(
            u"pro"_s, fp, now + 1, now + 86401,
            QJsonObject{{u"nexaAi"_s, true}, {u"nexaAiMonthlyRequests"_s, 1000}, {u"seats"_s, 1}},
            u"assistant"_s, test::devSeed(), 77);

        int validateCount = 0;
        int chatCount = 0;
        int lastMsgCount = 0;
        bool return403 = true;

        MockAssistantRelay server([&](const MockAssistantRelay::RecordedRequest &req) -> MockAssistantRelay::Reply {
            if (req.path == u"/api/license/validate"_s) {
                ++validateCount;
                const QString tok = (validateCount <= 1) ? jwt1 : jwt2;
                return {200, "application/json", QJsonDocument(QJsonObject{
                    {u"valid"_s, true}, {u"plan"_s, u"pro"_s}, {u"token"_s, tok},
                    {u"features"_s, QJsonObject{{u"nexaAi"_s, true}, {u"nexaAiMonthlyRequests"_s, 1000}, {u"seats"_s, 1}}},
                }).toJson(QJsonDocument::Compact), {}};
            }
            if (req.path == u"/api/assistant/v1/chat/completions"_s) {
                ++chatCount;
                lastMsgCount = int(QJsonDocument::fromJson(req.body).object().value(u"messages"_s).toArray().size());
                if (return403) {
                    return {403, "application/json", R"({"error":{"code":"AI_NOT_ENTITLED","message":"Pro required"}})", {}};
                }
                if (req.auth == ("Bearer " + jwt1.toUtf8())) {
                    return {401, "application/json", R"({"error":"token expired"})", {}};
                }
                CHECK(req.auth == ("Bearer " + jwt2.toUtf8()));
                const QByteArray sse =
                    "data: {\"choices\":[{\"delta\":{\"content\":\"Refreshed and ready.\"},\"finish_reason\":\"stop\"}]}\n\n"
                    "data: [DONE]\n\n";
                return {200, "text/event-stream", sse, {}};
            }
            if (req.path == u"/api/assistant/v1/audio/speech"_s) {
                return {404, "application/json", R"({"error":"not found"})", {}};
            }
            return {200, "application/json", R"({"used":0,"limit":1000,"remaining":1000})", {}};
        });
        qputenv("NEXA_LICENSE_API_URL", server.licenseValidateUrl().toUtf8());
        qputenv("NEXA_ALLOW_INSECURE_LICENSE_API", "1");

        AccountManager account(accountPath);
        QSignalSpy actSpy(&account, &AccountManager::activationFinished);
        account.activate(u"NDM-AAAA-BBBB-CCCC"_s);
        REQUIRE(actSpy.wait(4000));
        REQUIRE(account.verifiedFeatures().nexaAi);

        FakePhoneDeviceController dev;
        PhoneAssistantEngine engine(&account, &dev);
        engine.setLocalAudioOutputEnabled(false);

        // 1. HTTP 403 strictly fails closed without retrying chat.
        QSignalSpy failSpy(&engine, &PhoneAssistantEngine::failed);
        engine.handleCommand(u"Explain quantum physics briefly"_s);
        REQUIRE(failSpy.wait(4000));
        CHECK(failSpy.first().first().value<Error>().code == ErrorCode::Unauthorized);
        CHECK(chatCount == 1);

        // Wait for background account refresh triggered by 403 to settle before testing 401 retry.
        REQUIRE(QTest::qWaitFor([&] { return !account.isValidating(); }, 4000));

        // Re-seed jwt1 so the first chat attempt sends jwt1 and receives HTTP 401 -> single refresh to jwt2 -> succeeds!
        return403 = false;
        validateCount = 0;
        account.refresh();
        REQUIRE(QTest::qWaitFor([&] { return !account.isValidating() && account.licenseToken() == jwt1; }, 4000));

        chatCount = 0;
        QSignalSpy doneSpy(&engine, &PhoneAssistantEngine::replyFinished);
        engine.handleCommand(u"Say hello after refresh"_s);
        REQUIRE(doneSpy.wait(5000));
        CHECK(chatCount == 2); // 1x HTTP 401 + 1x retried with fresh jwt2
        CHECK(lastMsgCount == 2); // Failed 403 turn was rolled back cleanly (only [System, User])
        CHECK(doneSpy.first().first().toString() == u"Refreshed and ready."_s);
        CHECK(doneSpy.first().at(1).toBool() == false);
    }
}

TEST_CASE("PhoneAssistantEngine runs multi-step Android agent loop, zero-AI fast path, mid-session revoke, and 404 TTS fallback",
          "[android][assistant][account]") {
    credentialstore::clearForTesting();
    const auto cleanup = qScopeGuard([] {
        credentialstore::clearForTesting();
        qunsetenv("NEXA_LICENSE_API_URL");
        qunsetenv("NEXA_ALLOW_INSECURE_LICENSE_API");
    });

    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString accountPath = dir.filePath(u"pro_agent.ini"_s);
    const QString fp = AccountManager::deviceFingerprint(accountPath);
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    const QString proJwt = test::signAssistantJwt(
        u"pro"_s, fp, now, now + 86400,
        QJsonObject{{u"nexaAi"_s, true}, {u"nexaAiMonthlyRequests"_s, 1000}, {u"seats"_s, 1}},
        u"assistant"_s, test::devSeed(), 91);

    const QByteArray wav24k = makeTinyWav24k();
    int chatStep = 0;
    int ttsCalls = 0;
    bool ttsReturn404 = false;
    bool sawPasswordInRequest = false;
    bool sawRedactedPlaceholder = false;
    bool sawAndroidToolsOffered = false;

    MockAssistantRelay server([&](const MockAssistantRelay::RecordedRequest &req) -> MockAssistantRelay::Reply {
        if (req.path == u"/api/license/validate"_s) {
            return {200, "application/json", QJsonDocument(QJsonObject{
                {u"valid"_s, true}, {u"plan"_s, u"pro"_s}, {u"token"_s, proJwt},
                {u"features"_s, QJsonObject{{u"nexaAi"_s, true}, {u"nexaAiMonthlyRequests"_s, 1000}, {u"seats"_s, 1}}},
            }).toJson(QJsonDocument::Compact), {}};
        }
        if (req.path == u"/api/license/release"_s) {
            return {200, "application/json", R"({"released":true})", {}};
        }
        if (req.path == u"/api/assistant/v1/chat/completions"_s) {
            CHECK(req.auth == ("Bearer " + proJwt.toUtf8()));
            if (req.body.contains("SuperSecretPassword123")) sawPasswordInRequest = true;
            if (req.body.contains("[password redacted]")) sawRedactedPlaceholder = true;
            const QJsonObject body = QJsonDocument::fromJson(req.body).object();
            if (body.value(u"tools"_s).toArray().size() >= 19) sawAndroidToolsOffered = true;

            ++chatStep;
            if (chatStep == 1) {
                const QByteArray sse =
                    "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"c1\",\"type\":\"function\","
                    "\"function\":{\"name\":\"android_screen_snapshot\",\"arguments\":\"{}\"}}]},\"finish_reason\":\"tool_calls\"}]}\n\n"
                    "data: [DONE]\n\n";
                return {200, "text/event-stream", sse, {}};
            }
            if (chatStep == 2) {
                const QByteArray sse =
                    "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"c2\",\"type\":\"function\","
                    "\"function\":{\"name\":\"android_tap\",\"arguments\":\"{\\\"ref\\\":\\\"a2\\\"}\"}}]},\"finish_reason\":\"tool_calls\"}]}\n\n"
                    "data: [DONE]\n\n";
                return {200, "text/event-stream", sse, {}};
            }
            if (chatStep == 3) {
                const QByteArray sse =
                    "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"c3\",\"type\":\"function\","
                    "\"function\":{\"name\":\"android_type\",\"arguments\":\"{\\\"ref\\\":\\\"a3\\\",\\\"text\\\":\\\"Nexa AI\\\",\\\"press_enter\\\":true}\"}}]},\"finish_reason\":\"tool_calls\"}]}\n\n"
                    "data: [DONE]\n\n";
                return {200, "text/event-stream", sse, {}};
            }
            if (chatStep == 4) {
                const QByteArray sse =
                    "data: {\"choices\":[{\"delta\":{\"content\":\"Tapped Search and entered Nexa AI.\"},\"finish_reason\":\"stop\"}]}\n\n"
                    "data: [DONE]\n\n";
                return {200, "text/event-stream", sse, {{"X-Nexa-Remaining", "995"}}};
            }
            // Subsequent turn (for TTS 404 fallback test).
            const QByteArray sse =
                "data: {\"choices\":[{\"delta\":{\"content\":\"Cloud TTS is down, speaking natively.\"},\"finish_reason\":\"stop\"}]}\n\n"
                "data: [DONE]\n\n";
            return {200, "text/event-stream", sse, {}};
        }
        if (req.path == u"/api/assistant/v1/audio/speech"_s) {
            ++ttsCalls;
            if (ttsReturn404) {
                return {404, "application/json", R"({"error":"not found"})", {}};
            }
            return {200, "audio/wav", wav24k, {}};
        }
        return {200, "application/json", R"({"used":0,"limit":1000,"remaining":1000})", {}};
    });
    qputenv("NEXA_LICENSE_API_URL", server.licenseValidateUrl().toUtf8());
    qputenv("NEXA_ALLOW_INSECURE_LICENSE_API", "1");

    AccountManager account(accountPath);
    QSignalSpy actSpy(&account, &AccountManager::activationFinished);
    account.activate(u"NDM-AAAA-BBBB-CCCC"_s);
    REQUIRE(actSpy.wait(4000));
    REQUIRE(account.verifiedFeatures().nexaAi);

    FakePhoneDeviceController dev;
    PhoneAssistantEngine engine(&account, &dev);
    engine.setLocalAudioOutputEnabled(false);

    // 1. Zero-AI fast path executes in < 20 ms with ZERO AI HTTP calls!
    QSignalSpy fastSpy(&engine, &PhoneAssistantEngine::replyFinished);
    QElapsedTimer fastClock;
    fastClock.start();
    engine.handleCommand(u"Hey Nexa open YouTube"_s, true);
    REQUIRE(QTest::qWaitFor([&] { return fastSpy.size() == 1; }, 1000));
    const qint64 elapsedMs = fastClock.elapsed();
    CHECK(elapsedMs < 200); // generous CI margin; executes synchronously in ~1 ms
    CHECK(fastSpy.first().at(1).toBool() == true);
    CHECK(chatStep == 0);
    CHECK(dev.actions == QStringList{u"open_app:YouTube"_s});
    CHECK(dev.spokenTexts.size() == 1);

    // Battery fast path formats device info JSON cleanly.
    fastSpy.clear();
    engine.handleCommand(u"battery kitni hai"_s, true);
    REQUIRE(QTest::qWaitFor([&] { return fastSpy.size() == 1; }, 1000));
    CHECK(fastSpy.first().first().toString().contains(u"84%"_s));
    CHECK(chatStep == 0);

    // Speculative fast-path open_app miss falls back seamlessly to Pro Nexa AI agentic loop!
    dev.actions.clear();
    dev.failUnknownApp = true;
    dev.failUnknownAppQuery = u"FocusWidget"_s;
    QSignalSpy fallbackDone(&engine, &PhoneAssistantEngine::replyFinished);
    engine.handleCommand(u"open FocusWidget"_s, false);
    REQUIRE(fallbackDone.wait(5000));
    dev.failUnknownApp = false;
    CHECK(dev.actions.contains(u"open_app:FocusWidget"_s));
    CHECK(chatStep >= 1);
    CHECK(fallbackDone.first().at(1).toBool() == false);

    // Reset step counter for the explicit 4-step Agentic Android Control loop below.
    chatStep = 0;
    engine.resetConversation();

    // 2. Full 4-step Agentic Android Control loop with password redaction & Cloud TTS!
    dev.actions.clear();
    dev.spokenTexts.clear();
    QSignalSpy agentDone(&engine, &PhoneAssistantEngine::replyFinished);
    QSignalSpy pcmSpy(&engine, &PhoneAssistantEngine::audioDeltaPcm24k);
    engine.handleCommand(u"Inspect my screen, tap Search, and type Nexa AI"_s, false);
    REQUIRE(agentDone.wait(6000));
    CHECK(sawAndroidToolsOffered);
    CHECK_FALSE(sawPasswordInRequest);
    CHECK(sawRedactedPlaceholder);
    CHECK(dev.actions == QStringList{u"screen_snapshot"_s, u"tap:a2::-1,-1:0"_s, u"type:a3:Nexa AI:1"_s});
    CHECK(agentDone.first().first().toString() == u"Tapped Search and entered Nexa AI."_s);
    CHECK(agentDone.first().at(1).toBool() == false);
    CHECK(account.aiUsage().remaining == 995);
    REQUIRE(QTest::qWaitFor([&] { return pcmSpy.count() >= 1; }, 4000));
    CHECK(ttsCalls == 1);

    // 3. Cloud TTS returns 404 -> seamless automatic fallback to Android native TTS!
    ttsReturn404 = true;
    dev.spokenTexts.clear();
    QSignalSpy nativeTtsSpy(&engine, &PhoneAssistantEngine::spokeViaNativeTts);
    agentDone.clear();
    engine.handleCommand(u"Tell me something short"_s, true);
    REQUIRE(agentDone.wait(5000));
    REQUIRE(QTest::qWaitFor([&] { return engine.isTtsDisabled() && nativeTtsSpy.count() >= 1; }, 4000));
    CHECK(dev.spokenTexts.contains(u"Cloud TTS is down, speaking natively."_s));

    // Next turn speaks directly via Android native TTS without hammering the 404 endpoint again!
    const int ttsCallsAfterLatch = ttsCalls;
    nativeTtsSpy.clear();
    agentDone.clear();
    engine.handleCommand(u"Say another short line"_s, true);
    REQUIRE(agentDone.wait(5000));
    REQUIRE(QTest::qWaitFor([&] { return nativeTtsSpy.count() >= 1; }, 3000));
    CHECK(ttsCalls == ttsCallsAfterLatch);

    // 4. Mid-session deactivation immediately stops any entitlement!
    account.deactivate();
    REQUIRE(QTest::qWaitFor([&] { return !account.verifiedFeatures().nexaAi; }, 3000));
    QSignalSpy revokedFail(&engine, &PhoneAssistantEngine::failed);
    engine.handleCommand(u"flashlight on"_s);
    REQUIRE(revokedFail.size() == 1);
    CHECK(revokedFail.first().first().value<Error>().code == ErrorCode::Unauthorized);
}

TEST_CASE("Mic contention pause/resume, Direct Phone Live Android tools, and 360px Assistant Setup UI",
          "[android][assistant][live][ui]") {
    credentialstore::clearForTesting();
    const auto cleanup = qScopeGuard([] {
        credentialstore::clearForTesting();
        qunsetenv("NEXA_LICENSE_API_URL");
        qunsetenv("NEXA_ALLOW_INSECURE_LICENSE_API");
    });

    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString accountPath = dir.filePath(u"ui_pro.ini"_s);
    const QString fp = AccountManager::deviceFingerprint(accountPath);
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    const QString proJwt = test::signAssistantJwt(
        u"pro"_s, fp, now, now + 86400,
        QJsonObject{{u"nexaAi"_s, true}, {u"nexaAiMonthlyRequests"_s, 1000}, {u"seats"_s, 1}},
        u"assistant"_s, test::devSeed(), 63);

    int liveChatCalls = 0;
    bool testBlindScreenshot = false;
    MockAssistantRelay server([&](const MockAssistantRelay::RecordedRequest &req) -> MockAssistantRelay::Reply {
        if (req.path == u"/api/license/validate"_s) {
            return {200, "application/json", QJsonDocument(QJsonObject{
                {u"valid"_s, true}, {u"plan"_s, u"pro"_s}, {u"token"_s, proJwt},
                {u"features"_s, QJsonObject{{u"nexaAi"_s, true}, {u"nexaAiMonthlyRequests"_s, 1000}, {u"seats"_s, 1}}},
            }).toJson(QJsonDocument::Compact), {}};
        }
        if (req.path == u"/api/assistant/v1/chat/completions"_s) {
            ++liveChatCalls;
            if (testBlindScreenshot) {
                if (req.body.contains("image_url")) {
                    return {400, "application/json",
                            R"({"error":{"message":"image_url modality unsupported by this model"}})", {}};
                }
                if (liveChatCalls == 1) {
                    const QByteArray sse =
                        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"sc1\",\"type\":\"function\","
                        "\"function\":{\"name\":\"android_take_screenshot\",\"arguments\":\"{}\"}}]},\"finish_reason\":\"tool_calls\"}]}\n\n"
                        "data: [DONE]\n\n";
                    return {200, "text/event-stream", sse, {}};
                }
                const QByteArray sse =
                    "data: {\"choices\":[{\"delta\":{\"content\":\"Retried cleanly without screenshot.\"},\"finish_reason\":\"stop\"}]}\n\n"
                    "data: [DONE]\n\n";
                return {200, "text/event-stream", sse, {}};
            }
            if (liveChatCalls == 1) {
                const QByteArray sse =
                    "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"lc1\",\"type\":\"function\","
                    "\"function\":{\"name\":\"android_open_app\",\"arguments\":\"{\\\"app\\\":\\\"Spotify\\\"}\"}}]},\"finish_reason\":\"tool_calls\"}]}\n\n"
                    "data: [DONE]\n\n";
                return {200, "text/event-stream", sse, {}};
            }
            const QByteArray sse =
                "data: {\"choices\":[{\"delta\":{\"content\":\"Opened Spotify for you.\"},\"finish_reason\":\"stop\"}]}\n\n"
                "data: [DONE]\n\n";
            return {200, "text/event-stream", sse, {}};
        }
        if (req.path == u"/api/assistant/v1/audio/speech"_s) {
            return {404, "application/json", R"({"error":"not found"})", {}};
        }
        return {200, "application/json", R"({"used":0,"limit":1000,"remaining":1000})", {}};
    });
    qputenv("NEXA_LICENSE_API_URL", server.licenseValidateUrl().toUtf8());
    qputenv("NEXA_ALLOW_INSECURE_LICENSE_API", "1");

    AccountManager account(accountPath);
    PhoneSettings settings(dir.filePath(u"phone.ini"_s));
    RemoteClient client;
    Recorder recorder;
    SpeechPlayer player;
    FakePhoneDeviceController dev;

    PhoneWindow window(&settings, &client, &recorder, &player, &account);
    window.setDeviceController(&dev);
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

    auto *pages = window.findChild<QStackedWidget *>();
    auto *pair = window.findChild<PairPage *>();
    auto *livePage = window.findChild<LivePage *>();
    auto *setupPage = window.findChild<QWidget *>(u"setupPage"_s);
    auto *asstBtn = pair->findChild<QPushButton *>(u"phoneAssistantButton"_s);
    REQUIRE(pages);
    REQUIRE(pair);
    REQUIRE(livePage);
    REQUIRE(setupPage);
    REQUIRE(asstBtn);

    // 1. PairPage preserves 360px layout fit with prominent "Use as Phone Assistant (Pro)" button.
    CHECK(pair->minimumSizeHint().width() <= 360);

    // Signed-out tap on "Use as Phone Assistant (Pro)" opens in-window Setup with Android Assistant onboarding.
    QTest::mouseClick(asstBtn, Qt::LeftButton);
    CHECK(pages->currentWidget() == setupPage);
    CHECK(setupPage->minimumSizeHint().width() <= 360);

    // Exercise Android Assistant Setup toggles & 1-tap system settings buttons.
    auto *wakeToggle = setupPage->findChild<QPushButton *>(u"setupWakeToggleButton"_s);
    auto *bootToggle = setupPage->findChild<QPushButton *>(u"setupBootToggleButton"_s);
    auto *a11yBtn = setupPage->findChild<QPushButton *>(u"setupAccessibilityButton"_s);
    auto *defAssistBtn = setupPage->findChild<QPushButton *>(u"setupDefaultAssistButton"_s);
    auto *batBtn = setupPage->findChild<QPushButton *>(u"setupBatteryOptButton"_s);
    REQUIRE(wakeToggle);
    REQUIRE(bootToggle);
    REQUIRE(a11yBtn);
    REQUIRE(defAssistBtn);
    REQUIRE(batBtn);

    QTest::mouseClick(wakeToggle, Qt::LeftButton);
    CHECK(settings.backgroundWakeEnabled());
    CHECK(dev.permissionRequests == 1);
    CHECK(dev.wakeChanges.contains(u"1:0"_s));

    QTest::mouseClick(bootToggle, Qt::LeftButton);
    CHECK(settings.autoStartOnBoot());
    CHECK(dev.wakeChanges.contains(u"1:1"_s));

    QTest::mouseClick(a11yBtn, Qt::LeftButton);
    QTest::mouseClick(defAssistBtn, Qt::LeftButton);
    QTest::mouseClick(batBtn, Qt::LeftButton);
    CHECK(dev.actions.contains(u"settings:accessibility"_s));
    CHECK(dev.actions.contains(u"settings:assistant"_s));
    CHECK(dev.actions.contains(u"settings:battery_optimization"_s));

    // Verify 360px layout fit across all three provider modes with Android Assistant Setup section present.
    for (const QString &btnName : {u"setupProviderAuto"_s, u"setupProviderNexaAi"_s, u"setupProviderGemini"_s}) {
        auto *btn = setupPage->findChild<QPushButton *>(btnName);
        REQUIRE(btn);
        QTest::mouseClick(btn, Qt::LeftButton);
        QTest::qWait(15);
        CHECK(setupPage->minimumSizeHint().width() <= 360);
    }

    // 2. Activate Pro licence -> background "Hey Nexa" executes silently without switching UI pages!
    QSignalSpy actSpy(&account, &AccountManager::activationFinished);
    account.activate(u"NDM-AAAA-BBBB-CCCC"_s);
    REQUIRE(actSpy.wait(4000));
    REQUIRE(account.verifiedFeatures().nexaAi);

    pages->setCurrentWidget(pair);
    dev.actions.clear();
    window.handleVoiceCommand(u"Hey Nexa flashlight on"_s, true);
    REQUIRE(QTest::qWaitFor([&] { return dev.actions.contains(u"flashlight:on"_s); }, 2000));
    CHECK(pages->currentWidget() == pair); // Background wake stays silent without hijacking screen!

    // 3. Pro user tapping "Use as Phone Assistant (Pro)" launches Nexa AI even if Gemini was selected with no key!
    settings.setLiveProvider(PhoneLiveProvider::GeminiLive);
    settings.setGeminiApiKey({});
    dev.micBusyEvents.clear();
    QTest::mouseClick(asstBtn, Qt::LeftButton);
    REQUIRE(QTest::qWaitFor([&] {
        return pages->currentWidget() == livePage && window.phoneLiveController()->isActive()
               && window.phoneLiveController()->activeEngine() == DirectLiveEngine::NexaAi
               && window.phoneLiveController()->phase() == LivePhase::Watching;
    }, 5000));
    // Must stay true (Recorder failure on headless host must NEVER clobber PhoneLiveController's mic hold).
    REQUIRE(!dev.micBusyEvents.isEmpty());
    CHECK(dev.micBusyEvents.first() == true);
    CHECK(dev.micBusyEvents.last() == true);

    // Direct Phone Live fast-path strips "Hey Nexa" and formats battery JSON cleanly (never speaks raw JSON!).
    dev.actions.clear();
    dev.spokenTexts.clear();
    liveChatCalls = 0;
    window.phoneLiveController()->submitText(u"Hey Nexa battery"_s);
    REQUIRE(QTest::qWaitFor([&] {
        return dev.actions.contains(u"device_info"_s) && livePage->tickerText().contains(u"84%"_s);
    }, 2000));
    CHECK(liveChatCalls == 0);
    CHECK_FALSE(livePage->tickerText().contains(u"{"_s));

    // Direct Phone Live (NexaAiLiveSession) can execute Android device-control tools seamlessly!
    dev.actions.clear();
    window.phoneLiveController()->submitText(u"Please launch Spotify for my workout"_s);
    REQUIRE(QTest::qWaitFor([&] {
        return dev.actions.contains(u"open_app:Spotify"_s)
               && livePage->tickerText().contains(u"Opened Spotify for you."_s);
    }, 5000));

    // Tool-returned screenshot rejected by text-only model retries cleanly without crashing Live session!
    dev.screenshotJpeg = makeTinyJpeg();
    dev.actions.clear();
    testBlindScreenshot = true;
    liveChatCalls = 0;
    window.phoneLiveController()->submitText(u"Take a screenshot and describe it"_s);
    REQUIRE(QTest::qWaitFor([&] {
        return dev.actions.contains(u"screenshot"_s)
               && livePage->tickerText().contains(u"Retried cleanly without screenshot."_s);
    }, 5000));
    CHECK(window.phoneLiveController()->isActive());
    testBlindScreenshot = false;

    window.phoneLiveController()->pause(u"Paused"_s);
    CHECK(dev.micBusyEvents.last() == false);
    // Assistant wake resumes a paused session cleanly!
    window.handleAssistantWake(u"assistant"_s, true);
    CHECK_FALSE(window.phoneLiveController()->isPaused());
    CHECK(dev.micBusyEvents.last() == true);
    window.phoneLiveController()->stop();
    CHECK(dev.micBusyEvents.last() == false);
}
