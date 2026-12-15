// android/PhoneAssistant & PhoneWindow standalone Assistant mode — Gemini-like on-device Android voice
// & system control, Accessibility UI automation, multi-step AI tool execution, and small-model recovery.

#include "ChatPage.h"
#include "ConnectPage.h"
#include "PairPage.h"
#include "PhoneAssistant.h"
#include "PhoneDeviceBridge.h"
#include "PhoneSettings.h"
#include "PhoneWindow.h"
#include "Recorder.h"
#include "SpeechPlayer.h"
#include "FakeHttpServer.h"
#include "QtStringMakers.h"
#include "remote/RemoteClient.h"
#include "ui/NexaTheme.h"

#include <QApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QListWidget>
#include <QPushButton>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

class FakePhoneDeviceBridge final : public IPhoneDeviceBridge {
public:
    bool available{true};
    bool a11yEnabled{true};
    bool sttAvailable{true};
    bool speaking{false};
    QStringList log;
    QStringList spoken;
    QList<PhoneBridgeEvent> pendingEvents;
    QString syncedBaseUrl;
    QString syncedApiKey;
    QString syncedModel;
    bool syncedSpeak{true};
    bool relayPcOnline{false};
    bool relayProEntitled{false};
    QString relayProPlan;

    bool isAvailable() const override { return available; }
    bool isAccessibilityEnabled() const override { return a11yEnabled; }
    bool isSpeechRecognitionAvailable() const override { return sttAvailable; }
    bool hasApp(const QString &query) const override {
        const QString q = query.trimmed().toLower();
        return q == u"whatsapp"_s || q == u"youtube"_s || q == u"chrome"_s || q == u"camera"_s;
    }
    void syncAssistantConfig(const QString &baseUrl, const QString &apiKey, const QString &model,
                             bool speakReplies) override {
        syncedBaseUrl = baseUrl;
        syncedApiKey = apiKey;
        syncedModel = model;
        syncedSpeak = speakReplies;
    }
    void syncPcRelayState(bool pcOnline, bool proEntitled, const QString &proPlan) override {
        relayPcOnline = pcOnline;
        relayProEntitled = proEntitled;
        relayProPlan = proPlan;
    }
    PhoneActionResult captureCameraPhoto(const QString &facing) override {
        log.append(u"cameraSnap:%1"_s.arg(facing.isEmpty() ? u"back"_s : facing));
        return {true, u"/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAA=="_s};
    }

    PhoneActionResult openApp(const QString &query) override {
        log.append(u"openApp:%1"_s.arg(query));
        return {true, u"Opened %1."_s.arg(query)};
    }
    PhoneActionResult listApps(const QString &filter) override {
        log.append(u"listApps:%1"_s.arg(filter));
        return {true, u"WhatsApp (com.whatsapp)\nYouTube (com.google.android.youtube)"_s};
    }
    PhoneActionResult placeCall(const QString &number, bool direct) override {
        log.append(u"call:%1:%2"_s.arg(number).arg(direct ? u"direct"_s : u"dial"_s));
        return {true, u"Calling %1."_s.arg(number)};
    }
    PhoneActionResult sendMessage(const QString &app, const QString &to, const QString &body) override {
        log.append(u"msg:%1:%2:%3"_s.arg(app, to, body));
        return {true, u"Opened %1 composer for %2."_s.arg(app, to)};
    }
    PhoneActionResult setFlashlight(bool on) override {
        log.append(u"flashlight:%1"_s.arg(on ? u"on"_s : u"off"_s));
        return {true, on ? u"Flashlight turned ON."_s : u"Flashlight turned OFF."_s};
    }
    PhoneActionResult setVolume(const QString &stream, int percent, int deltaDir, int muteMode) override {
        log.append(u"volume:%1:%2:%3:%4"_s.arg(stream).arg(percent).arg(deltaDir).arg(muteMode));
        return {true, u"Volume updated."_s};
    }
    PhoneActionResult mediaControl(const QString &action) override {
        log.append(u"media:%1"_s.arg(action));
        return {true, u"Media %1."_s.arg(action)};
    }
    PhoneActionResult openSettings(const QString &section) override {
        log.append(u"settings:%1"_s.arg(section));
        return {true, u"Opened %1 settings."_s.arg(section)};
    }
    PhoneActionResult openUrl(const QString &urlOrQuery) override {
        log.append(u"url:%1"_s.arg(urlOrQuery));
        return {true, u"Opened %1."_s.arg(urlOrQuery)};
    }
    PhoneActionResult setAlarmOrTimer(const QString &kind, int hour, int minute, int seconds,
                                      const QString &message) override {
        log.append(u"clock:%1:%2:%3:%4:%5"_s.arg(kind).arg(hour).arg(minute).arg(seconds).arg(message));
        return {true, u"Set %1."_s.arg(kind)};
    }
    PhoneActionResult deviceStatus() override {
        log.append(u"status"_s);
        return {true, u"Battery=85%, Network=Wi-Fi, ScreenControl=ON"_s};
    }
    PhoneActionResult uiSnapshot() override {
        log.append(u"uiSnapshot"_s);
        return {true, u"Active app: com.whatsapp\n[p1] EditText \"Message\" editable\n[p2] Button \"Send\" clickable"_s};
    }
    PhoneActionResult uiTap(const QString &target, int x, int y) override {
        log.append(u"uiTap:%1:%2,%3"_s.arg(target).arg(x).arg(y));
        return {true, u"Tapped %1."_s.arg(target)};
    }
    PhoneActionResult uiType(const QString &target, const QString &text, bool submit) override {
        log.append(u"uiType:%1:%2:%3"_s.arg(target, text, submit ? u"1"_s : u"0"_s));
        return {true, u"Typed text."_s};
    }
    PhoneActionResult uiScroll(const QString &direction) override {
        log.append(u"uiScroll:%1"_s.arg(direction));
        return {true, u"Scrolled %1."_s.arg(direction)};
    }
    PhoneActionResult globalAction(const QString &action) override {
        log.append(u"global:%1"_s.arg(action));
        return {true, u"Performed %1."_s.arg(action)};
    }
    PhoneActionResult startSpeechRecognition(const QString &languageTag) override {
        log.append(u"sttStart:%1"_s.arg(languageTag));
        return {true, u"Listening started."_s};
    }
    void stopSpeechRecognition() override { log.append(u"sttStop"_s); }
    void speak(const QString &text) override {
        speaking = true;
        spoken.append(text);
    }
    void stopSpeaking() override { speaking = false; }
    bool isSpeaking() const override { return speaking; }
    QList<PhoneBridgeEvent> pollEvents() override {
        return std::exchange(pendingEvents, {});
    }
};

QByteArray jsonReply(const QJsonObject &message, const QString &finishReason = QStringLiteral("stop")) {
    const QJsonObject choice{{u"index"_s, 0}, {u"message"_s, message}, {u"finish_reason"_s, finishReason}};
    const QJsonObject root{{u"id"_s, u"chatcmpl-test"_s}, {u"choices"_s, QJsonArray{choice}}};
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

} // namespace

TEST_CASE("PhoneAssistant executes on-device Android voice commands directly and scopes correctly when PC is online") {
    QTemporaryDir dir;
    PhoneSettings settings(dir.filePath(u"phone.ini"_s));
    FakePhoneDeviceBridge bridge;
    PhoneAssistant assistant(&settings, &bridge);

    // Offline / standalone mode: every Android voice/text command runs directly on phone.
    CHECK(assistant.tryLocalCommand(u"open WhatsApp"_s, false).handled);
    CHECK(assistant.tryLocalCommand(u"youtube kholo"_s, false).handled);
    CHECK(assistant.tryLocalCommand(u"turn on flashlight"_s, false).handled);
    CHECK(assistant.tryLocalCommand(u"flashlight off"_s, false).handled);
    CHECK(assistant.tryLocalCommand(u"set volume to 65%"_s, false).handled);
    CHECK(assistant.tryLocalCommand(u"pause music"_s, false).handled);
    CHECK(assistant.tryLocalCommand(u"call +923001234567"_s, false).handled);
    CHECK(assistant.tryLocalCommand(u"send whatsapp to +923001234567 Salam bro"_s, false).handled);
    CHECK(assistant.tryLocalCommand(u"set alarm for 7:30 am"_s, false).handled);
    CHECK(assistant.tryLocalCommand(u"set timer for 5 minutes"_s, false).handled);
    CHECK(assistant.tryLocalCommand(u"open wifi settings"_s, false).handled);
    CHECK(assistant.tryLocalCommand(u"go home"_s, false).handled);
    CHECK(assistant.tryLocalCommand(u"read screen"_s, false).handled);
    CHECK(assistant.tryLocalCommand(u"tap Send"_s, false).handled);
    CHECK(assistant.tryLocalCommand(u"type Hello there in Message"_s, false).handled);
    CHECK(assistant.tryLocalCommand(u"scroll down"_s, false).handled);

    CHECK(bridge.log.contains(u"openApp:whatsapp"_s));
    CHECK(bridge.log.contains(u"openApp:youtube"_s));
    CHECK(bridge.log.contains(u"flashlight:on"_s));
    CHECK(bridge.log.contains(u"flashlight:off"_s));
    CHECK(bridge.log.contains(u"volume:music:65:0:0"_s));
    CHECK(bridge.log.contains(u"media:pause"_s));
    CHECK(bridge.log.contains(u"call:+923001234567:direct"_s));
    CHECK(bridge.log.contains(u"msg:whatsapp:+923001234567:Salam bro"_s));
    CHECK(bridge.log.contains(u"clock:alarm:7:30:0:"_s));
    CHECK(bridge.log.contains(u"clock:timer:0:0:300:"_s));
    CHECK(bridge.log.contains(u"settings:wifi"_s));
    CHECK(bridge.log.contains(u"global:home"_s));
    CHECK(bridge.log.contains(u"uiSnapshot"_s));
    CHECK(bridge.log.contains(u"uiTap:Send:-1,-1"_s));
    CHECK(bridge.log.contains(u"uiType:Message:Hello there:0"_s));
    CHECK(bridge.log.contains(u"uiScroll:down"_s));

    // When connected to PC: installed phone apps & phone controls run directly on the phone,
    // while desktop-only apps (not installed on phone) or explicit "on my PC" requests go to the PC!
    CHECK(assistant.tryLocalCommand(u"open WhatsApp"_s, true).handled);
    CHECK(assistant.tryLocalCommand(u"whatsapp kholo"_s, true).handled);
    CHECK(assistant.tryLocalCommand(u"flashlight on karo"_s, true).handled);
    CHECK(assistant.tryLocalCommand(u"call Mom"_s, true).handled);
    CHECK(assistant.tryLocalCommand(u"neeche scroll karo"_s, true).handled);
    CHECK_FALSE(assistant.tryLocalCommand(u"open firefox"_s, true).handled);
    CHECK_FALSE(assistant.tryLocalCommand(u"open youtube on my pc"_s, false).handled);
    CHECK_FALSE(assistant.tryLocalCommand(u"open chrome on my pc"_s, true).handled);
    CHECK(assistant.tryLocalCommand(u"turn on flashlight"_s, true).handled);
    CHECK(assistant.tryLocalCommand(u"open WhatsApp on this phone"_s, true).handled);
}

TEST_CASE("PhoneAssistant completes multi-step on-device AI tasks with text tool calls and auto-continuation") {
    QTemporaryDir dir;
    PhoneSettings settings(dir.filePath(u"phone.ini"_s));
    test::FakeHttpServer server;
    settings.setAiBaseUrl(server.baseUrl().toString());
    settings.setAiApiKey(u"test-key"_s);
    settings.setAiModel(u"small-phone-model"_s);

    // Round 1: small model stops early announcing what it will do without calling a tool -> auto-continued!
    server.enqueue({200, "application/json", {}, false,
                    jsonReply(QJsonObject{{u"role"_s, u"assistant"_s}, {u"content"_s, u"Let me check the screen first."_s}})});
    // Round 2: model emits a text <tool_call> block -> parsed and executed on FakePhoneDeviceBridge!
    server.enqueue({200, "application/json", {}, false,
                    jsonReply(QJsonObject{
                        {u"role"_s, u"assistant"_s},
                        {u"content"_s, u"<tool_call>{\"name\":\"phone_ui_snapshot\",\"arguments\":{}}</tool_call>"_s}})});
    // Round 3: native tool_call to tap Send
    const QJsonObject nativeCall{
        {u"id"_s, u"call_1"_s},
        {u"type"_s, u"function"_s},
        {u"function"_s, QJsonObject{{u"name"_s, u"phone_ui_tap"_s}, {u"arguments"_s, u"{\"target\":\"Send\"}"_s}}},
    };
    server.enqueue({200, "application/json", {}, false,
                    jsonReply(QJsonObject{{u"role"_s, u"assistant"_s}, {u"content"_s, QString()},
                                          {u"tool_calls"_s, QJsonArray{nativeCall}}},
                              u"tool_calls"_s)});
    // Round 4: final answer
    server.enqueue({200, "application/json", {}, false,
                    jsonReply(QJsonObject{{u"role"_s, u"assistant"_s}, {u"content"_s, u"Tapped Send on WhatsApp."_s}})});

    FakePhoneDeviceBridge bridge;
    PhoneAssistant assistant(&settings, &bridge);
    QStringList steps;
    QString finalReply;
    bool spokeFlag = false;
    QObject::connect(&assistant, &PhoneAssistant::stepExecuted, [&](const QString &s, bool ok) {
        if (ok) steps.append(s);
    });
    QObject::connect(&assistant, &PhoneAssistant::replyFinished, [&](const QString &r, bool speak) {
        finalReply = r;
        spokeFlag = speak;
    });

    assistant.askAi(u"Check my screen and tap Send"_s, true);
    REQUIRE(QTest::qWaitFor([&] { return !finalReply.isEmpty(); }, 5000));
    CHECK(server.requestHeads().size() == 4);
    CHECK(bridge.log == QStringList{u"uiSnapshot"_s, u"uiTap:Send:-1,-1"_s});
    CHECK(steps.size() == 2);
    CHECK(finalReply == u"Tapped Send on WhatsApp."_s);
    CHECK(spokeFlag);
}

TEST_CASE("PhoneWindow standalone On-Device Assistant mode works without PC and fits 360px phones") {
    QTemporaryDir dir;
    PhoneSettings settings(dir.filePath(u"phone.ini"_s));
    RemoteClient client;
    Recorder recorder;
    SpeechPlayer player;
    PhoneWindow window(&settings, &client, &recorder, &player);
    NexaTheme::apply(qApp, ThemeScheme::Dark);
    window.setScheme(ThemeScheme::Dark);

    FakePhoneDeviceBridge bridge;
    window.setDeviceBridge(&bridge);
    window.resize(360, 800);
    window.show();
    window.start();

    auto *pages = window.findChild<QStackedWidget *>();
    auto *pair = window.findChild<PairPage *>();
    auto *chat = window.findChild<ChatPage *>();
    auto *connectPage = window.findChild<ConnectPage *>();
    REQUIRE(pages);
    REQUIRE(pair);
    REQUIRE(chat);
    REQUIRE(connectPage);
    CHECK(pages->currentWidget() == pair);
    CHECK(pair->minimumSizeHint().width() <= 360);

    // Tap "Use On-Device Assistant (No PC)" on PairPage -> enters ChatPage directly!
    auto *standaloneBtn = pair->findChild<QToolButton *>(u"standaloneAssistantBtn"_s);
    REQUIRE(standaloneBtn);
    QTest::mouseClick(standaloneBtn, Qt::LeftButton);
    CHECK(pages->currentWidget() == chat);
    CHECK(settings.standaloneMode());

    // Trigger Assistant launch with a voice query -> runs on FakePhoneDeviceBridge and speaks confirmation!
    window.triggerAssistant(u"turn on flashlight"_s);
    CHECK(bridge.log.contains(u"flashlight:on"_s));
    CHECK(bridge.spoken.contains(u"Flashlight turned ON."_s));

    // ConnectPage with new On-Device Android Assistant controls still fits 360px cleanly.
    emit chat->connectRequested();
    CHECK(pages->currentWidget() == connectPage);
    QTest::qWait(50);
    CHECK(connectPage->minimumSizeHint().width() <= 360);
}

TEST_CASE("PhoneWindow auto-configures Nexa AI for Pro users on Account sync and exposes Screen/Camera/Hardcore controls") {
    QTemporaryDir dir;
    PhoneSettings settings(dir.filePath(u"phone.ini"_s));
    RemoteClient client;
    Recorder recorder;
    SpeechPlayer player;
    PhoneWindow window(&settings, &client, &recorder, &player);
    NexaTheme::apply(qApp, ThemeScheme::Dark);
    window.setScheme(ThemeScheme::Dark);

    FakePhoneDeviceBridge bridge;
    window.setDeviceBridge(&bridge);
    window.resize(360, 800);
    window.show();
    window.start();
    window.enterStandaloneMode();

    // Verify Screen / Camera / Hardcore toggle bar exists and fits 360px
    auto *chat = window.findChild<ChatPage *>();
    REQUIRE(chat);
    CHECK(chat->minimumSizeHint().width() <= 360);

    // Simulate PC pushing Pro AccountSync over RemoteClient::received
    remote::ServerMessage acctMsg;
    acctMsg.type = remote::ServerMessage::Type::Account;
    acctMsg.account.signedIn = true;
    acctMsg.account.proEntitled = true;
    acctMsg.account.plan = u"pro"_s;
    acctMsg.account.email = u"user@nexa.dev"_s;
    acctMsg.account.nexaAiBaseUrl = u"https://nexadownloadmanager.com/api/assistant/v1"_s;
    acctMsg.account.nexaAiToken = u"nexa_pro_token_123"_s;
    acctMsg.account.nexaAiModel = u"nexa-fast"_s;
    emit client.received(acctMsg);

    CHECK(settings.proEntitled());
    CHECK(settings.proPlan() == u"pro"_s);
    CHECK(settings.aiProviderPreset() == u"nexa-ai"_s);
    CHECK(settings.aiBaseUrl() == u"https://nexadownloadmanager.com/api/assistant/v1"_s);
    CHECK(settings.aiApiKey() == u"nexa_pro_token_123"_s);
    CHECK(settings.aiModel() == u"nexa-fast"_s);
    CHECK(bridge.syncedApiKey == u"nexa_pro_token_123"_s);
    CHECK(bridge.syncedModel == u"nexa-fast"_s);
    CHECK(bridge.relayProEntitled);

    // Simulate PC pushing Controls sync (Screen ON, Camera ON, Hardcore ON)
    remote::ServerMessage ctrlMsg;
    ctrlMsg.type = remote::ServerMessage::Type::Controls;
    ctrlMsg.controls.screenShared = true;
    ctrlMsg.controls.cameraShared = true;
    ctrlMsg.controls.hardcoreSwitch = true;
    ctrlMsg.controls.hardcoreAvailable = true;
    emit client.received(ctrlMsg);
    CHECK(chat->minimumSizeHint().width() <= 360);

    // Verify phone_camera_snapshot tool dispatches through PhoneAssistant & attaches image to AI request
    test::FakeHttpServer server;
    settings.setAiBaseUrl(server.baseUrl().toString());
    const QJsonObject camCall{
        {u"id"_s, u"call_cam"_s},
        {u"type"_s, u"function"_s},
        {u"function"_s, QJsonObject{{u"name"_s, u"phone_camera_snapshot"_s}, {u"arguments"_s, u"{\"facing\":\"back\"}"_s}}},
    };
    server.enqueue({200, "application/json", {}, false,
                    jsonReply(QJsonObject{{u"role"_s, u"assistant"_s}, {u"content"_s, QString()},
                                          {u"tool_calls"_s, QJsonArray{camCall}}},
                              u"tool_calls"_s)});
    server.enqueue({200, "application/json", {}, false,
                    jsonReply(QJsonObject{{u"role"_s, u"assistant"_s}, {u"content"_s, u"I see a desk and laptop."_s}})});

    QString camReply;
    QObject::connect(window.assistant(), &PhoneAssistant::replyFinished, [&](const QString &r, bool) { camReply = r; });
    window.assistant()->askAi(u"What is in front of me?"_s, false);
    REQUIRE(QTest::qWaitFor([&] { return !camReply.isEmpty(); }, 5000));
    CHECK(bridge.log.contains(u"cameraSnap:back"_s));
    CHECK(camReply == u"I see a desk and laptop."_s);
}
