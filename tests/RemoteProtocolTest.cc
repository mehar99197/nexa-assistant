// remote/RemoteProtocol: the web remote's messages. Anything a client sends that is not exactly
// right is refused, because the other end is a network.

#include "remote/RemoteProtocol.h"
#include "remote/RemoteRoutes.h"

#include "QtStringMakers.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

QJsonObject parsed(const QByteArray &frame) {
    return QJsonDocument::fromJson(frame).object();
}

} // namespace

TEST_CASE("Client messages are read when they are exactly right") {
    const auto hello = remote::decode(R"({"t":"hello","token":"abc"})");
    REQUIRE(hello);
    CHECK(hello->type == remote::ClientMessage::Type::Hello);
    CHECK(hello->token == u"abc"_s);

    const auto text = remote::decode(R"({"t":"text","text":"  open firefox  "})");
    REQUIRE(text);
    CHECK(text->type == remote::ClientMessage::Type::Text);
    CHECK(text->text == u"open firefox"_s);

    CHECK(remote::decode(R"({"t":"cancel"})")->type == remote::ClientMessage::Type::Cancel);
    CHECK(remote::decode(R"({"t":"ping"})")->type == remote::ClientMessage::Type::Ping);
}

TEST_CASE("Anything else is refused, not guessed at") {
    CHECK_FALSE(remote::decode(""));
    CHECK_FALSE(remote::decode("not json"));
    CHECK_FALSE(remote::decode("[1,2,3]"));
    CHECK_FALSE(remote::decode(R"({"t":"reboot"})"));
    CHECK_FALSE(remote::decode(R"({"text":"no type"})"));
    CHECK_FALSE(remote::decode(R"({"t":"hello"})"));                 // no token
    CHECK_FALSE(remote::decode(R"({"t":"hello","token":42})"));      // not a string
    CHECK_FALSE(remote::decode(R"({"t":"text","text":"   "})"));     // nothing to do
    QByteArray huge = R"({"t":"text","text":")";
    huge += QByteArray(remote::kMaxTextFrame, 'a') + R"("})";
    CHECK_FALSE(remote::decode(huge));
}

TEST_CASE("Server messages carry their type and their fields") {
    CHECK(parsed(remote::welcome(u"Phone"_s, true, false))
          == QJsonObject{{u"t"_s, u"welcome"_s}, {u"version"_s, remote::kVersion}, {u"device"_s, u"Phone"_s},
                         {u"voice"_s, true}, {u"busy"_s, false}});
    CHECK(parsed(remote::accepted(u"open firefox"_s, u"phone"_s))
          == QJsonObject{{u"t"_s, u"accepted"_s}, {u"text"_s, u"open firefox"_s}, {u"source"_s, u"phone"_s}});
    CHECK(parsed(remote::delta(u"Hel"_s)).value(u"text"_s).toString() == u"Hel"_s);
    CHECK(parsed(remote::step(u"open_app — Firefox · 12 ms"_s, true)).value(u"ok"_s).toBool());
    CHECK(parsed(remote::finished(u"stop"_s)).value(u"reason"_s).toString() == u"stop"_s);
    CHECK(parsed(remote::speech(u"/speech/abc.wav"_s)).value(u"url"_s).toString() == u"/speech/abc.wav"_s);
    CHECK(parsed(remote::error(u"busy"_s, u"Nexa is busy"_s))
          == QJsonObject{{u"t"_s, u"error"_s}, {u"code"_s, u"busy"_s}, {u"text"_s, u"Nexa is busy"_s}});
    CHECK(parsed(remote::pong()) == QJsonObject{{u"t"_s, u"pong"_s}});
    // Text with quotes and newlines survives the trip.
    CHECK(parsed(remote::delta(u"say \"hi\"\nthen"_s)).value(u"text"_s).toString() == u"say \"hi\"\nthen"_s);
}

TEST_CASE("The core's state travels to the phone, and an older PC's welcome still reads") {
    using Type = remote::ServerMessage::Type;
    CHECK(parsed(remote::welcome(u"Phone"_s, true, false, u"listen"_s)).value(u"mode"_s).toString() == u"listen"_s);
    CHECK_FALSE(parsed(remote::welcome(u"Phone"_s, true, false)).contains(u"mode"_s));
    CHECK(parsed(remote::state(u"act"_s, {u"pc"_s, u"tools"_s}))
          == QJsonObject{{u"t"_s, u"state"_s}, {u"mode"_s, u"act"_s}, {u"nodes"_s, QJsonArray{u"pc"_s, u"tools"_s}}});

    const auto state = remote::decodeServer(remote::state(u"act"_s, {u"pc"_s, u"tools"_s}));
    REQUIRE(state);
    CHECK(state->type == Type::State);
    CHECK(state->mode == u"act"_s);
    CHECK(state->nodes == QStringList{u"pc"_s, u"tools"_s});
    CHECK(remote::decodeServer(remote::welcome(u"Phone"_s, true, false, u"idle"_s))->mode == u"idle"_s);
    CHECK(remote::decodeServer(remote::welcome(u"Phone"_s, true, false))->mode.isEmpty());
    CHECK(remote::decodeServer(remote::state(u"idle"_s))->nodes.isEmpty());
}

TEST_CASE("The phone app reads every server message back, and writes what the page writes") {
    using Type = remote::ServerMessage::Type;
    const auto welcome = remote::decodeServer(remote::welcome(u"Phone"_s, true, false));
    REQUIRE(welcome);
    CHECK(welcome->type == Type::Welcome);
    CHECK(welcome->device == u"Phone"_s);
    CHECK(welcome->voice);
    CHECK_FALSE(welcome->busy);
    CHECK(welcome->version == remote::kVersion);

    const auto accepted = remote::decodeServer(remote::accepted(u"open firefox"_s, u"pc"_s));
    REQUIRE(accepted);
    CHECK(accepted->type == Type::Accepted);
    CHECK(accepted->text == u"open firefox"_s);
    CHECK(accepted->source == u"pc"_s);
    CHECK(remote::decodeServer(remote::delta(u"Hel"_s))->text == u"Hel"_s);
    const auto step = remote::decodeServer(remote::step(u"open_app — failed"_s, false));
    REQUIRE(step);
    CHECK(step->type == Type::Step);
    CHECK_FALSE(step->ok);
    CHECK(remote::decodeServer(remote::finished(u"cancelled"_s))->reason == u"cancelled"_s);
    CHECK(remote::decodeServer(remote::failed(u"no model"_s))->text == u"no model"_s);
    CHECK(remote::decodeServer(remote::transcript(u"volume up"_s))->text == u"volume up"_s);
    CHECK(remote::decodeServer(remote::speech(u"/speech/abc.wav"_s))->url == u"/speech/abc.wav"_s);
    CHECK(remote::decodeServer(remote::busy(true))->busy);
    const auto error = remote::decodeServer(remote::error(u"unauthorized"_s, u"Pair again."_s));
    REQUIRE(error);
    CHECK(error->type == Type::Error);
    CHECK(error->code == u"unauthorized"_s);
    CHECK(error->text == u"Pair again."_s);
    CHECK(remote::decodeServer(remote::pong())->type == Type::Pong);
    // A step without an `ok` field is fine; an unknown type or no JSON is not.
    CHECK(remote::decodeServer(R"({"t":"step","text":"x"})")->ok);
    CHECK_FALSE(remote::decodeServer(R"({"t":"reboot"})"));
    CHECK_FALSE(remote::decodeServer("nope"));
    CHECK_FALSE(remote::decodeServer("[]"));

    // The client side writes exactly what the server reads.
    CHECK(remote::decode(remote::hello(u"abc"_s))->token == u"abc"_s);
    CHECK(remote::decode(remote::text(u"open firefox"_s))->text == u"open firefox"_s);
    CHECK(remote::decode(remote::cancel())->type == remote::ClientMessage::Type::Cancel);
    CHECK(remote::decode(remote::ping())->type == remote::ClientMessage::Type::Ping);
}

TEST_CASE("Hardcore mode on the phone: the lock, Unlock PC, and the questions a task waits on") {
    using Type = remote::ServerMessage::Type;
    const auto lock = remote::decodeServer(remote::lock(true, u"Keyboard and mouse locked until “sort photos” is done."_s));
    REQUIRE(lock);
    CHECK(lock->type == Type::Lock);
    CHECK(lock->locked);
    CHECK(lock->text.contains(u"sort photos"_s));
    CHECK_FALSE(remote::decodeServer(remote::lock(false, {}))->locked);

    const auto approval = remote::decodeServer(remote::approval(7, u"CODE-02"_s, u"run_command"_s, u"Run `make`?"_s));
    REQUIRE(approval);
    CHECK(approval->type == Type::Approval);
    CHECK(approval->id == 7);
    CHECK(approval->agent == u"CODE-02"_s);
    CHECK(approval->tool == u"run_command"_s);
    CHECK(approval->text == u"Run `make`?"_s);
    const auto settled = remote::decodeServer(remote::settled(7, false));
    REQUIRE(settled);
    CHECK(settled->type == Type::Settled);
    CHECK(settled->id == 7);
    CHECK_FALSE(settled->allow);

    // The phone's side: what it writes, the server reads.
    CHECK(remote::decode(remote::unlock())->type == remote::ClientMessage::Type::Unlock);
    const auto answer = remote::decode(remote::answer(7, true));
    REQUIRE(answer);
    CHECK(answer->type == remote::ClientMessage::Type::Answer);
    CHECK(answer->id == 7);
    CHECK(answer->allow);
    // An answer must say to what and which way.
    CHECK_FALSE(remote::decode(R"({"t":"answer","allow":true})"));
    CHECK_FALSE(remote::decode(R"({"t":"answer","id":0,"allow":true})"));
    CHECK_FALSE(remote::decode(R"({"t":"answer","id":-3,"allow":true})"));
    CHECK_FALSE(remote::decode(R"({"t":"answer","id":7})"));
    CHECK_FALSE(remote::decode(R"({"t":"answer","id":7,"allow":"yes"})"));
    CHECK_FALSE(remote::decode(R"({"t":"answer","id":"7","allow":true})"));
}

TEST_CASE("The welcome tells a phone every way to this PC and the certificate to expect on the direct ones") {
    using Type = remote::ServerMessage::Type;
    const QList<RemoteRoute> routes{{RemoteRoute::Kind::Lan, u"https://192.168.0.109:7777"_s},
                                    {RemoteRoute::Kind::Tailscale, u"https://100.101.102.103:7777"_s},
                                    {RemoteRoute::Kind::Cloudflare, u"https://nexa.nexacodesolutions.online"_s}};
    const auto welcome = remote::decodeServer(remote::welcome(u"Phone"_s, true, false, u"idle"_s, routes, u"AB:CD:EF"_s));
    REQUIRE(welcome);
    CHECK(welcome->type == Type::Welcome);
    CHECK(welcome->routes == routes);
    CHECK(welcome->fingerprint == u"AB:CD:EF"_s);
    // An older PC's welcome has neither: nothing is assumed.
    const auto old = remote::decodeServer(remote::welcome(u"Phone"_s, true, false));
    REQUIRE(old);
    CHECK(old->routes.isEmpty());
    CHECK(old->fingerprint.isEmpty());

    const auto changed = remote::decodeServer(remote::routes(routes.mid(0, 2)));
    REQUIRE(changed);
    CHECK(changed->type == Type::Routes);
    CHECK(changed->routes == routes.mid(0, 2));
}

TEST_CASE("RemoteProtocol carries ThemeStyle and accepted attachments while staying backwards-compatible") {
    using Type = remote::ServerMessage::Type;
    remote::ThemeStyle style;
    style.themeId = u"abyss"_s;
    style.designId = u"console"_s;
    style.ground = u"#0b0e14"_s;
    style.panel = u"#141923"_s;
    style.panelRaised = u"#1b2230"_s;
    style.line = u"#273043"_s;
    style.text = u"#e6edf3"_s;
    style.muted = u"#8b949e"_s;
    style.idle = u"#39c5bb"_s;
    style.wake = u"#6fd38a"_s;
    style.listen = u"#5be3d6"_s;
    style.stt = u"#9db4ff"_s;
    style.think = u"#b39dff"_s;
    style.act = u"#f0b24b"_s;
    style.speak = u"#7be8c0"_s;
    style.fast = u"#e6fffb"_s;
    style.error = u"#ff7a66"_s;
    style.onAccent = u"#06201c"_s;
    style.fontFace = u"mono"_s;
    style.bubbleStyle = u"lines"_s;
    style.radius = 4;

    const auto welcomeMsg = remote::decodeServer(remote::welcome(u"Phone"_s, true, false, u"idle"_s, {}, {}, style));
    REQUIRE(welcomeMsg);
    REQUIRE(welcomeMsg->theme);
    CHECK(*welcomeMsg->theme == style);

    const auto liveTheme = remote::decodeServer(remote::theme(style));
    REQUIRE(liveTheme);
    CHECK(liveTheme->type == Type::Theme);
    REQUIRE(liveTheme->theme);
    CHECK(*liveTheme->theme == style);

    const auto acc = remote::decodeServer(remote::accepted(u"check file"_s, u"phone"_s, u"notes.txt (12 B)"_s));
    REQUIRE(acc);
    CHECK(acc->type == Type::Accepted);
    CHECK(acc->attachments == u"notes.txt (12 B)"_s);
}

TEST_CASE("RemoteProtocol round-trips Nexa Live state, frame notifications, overlays, and live actions", "[live][remote]") {
    using Type = remote::ServerMessage::Type;
    remote::LiveState st;
    st.active = true;
    st.phase = u"approval"_s;
    st.mode = u"guide"_s;
    st.engine = u"gemini-live"_s;
    st.engineLabel = u"Gemini Live"_s;
    st.inputMode = u"voice"_s;
    st.micMuted = true;
    st.ticker = u"Highlighting Settings button"_s;
    st.paused = false;
    st.guidedAvailable = true;
    st.guidedLabel = u"Settings"_s;
    st.geminiAvailable = true;
    st.approvalId = 42;
    st.approvalTool = u"run_command"_s;
    st.approvalSummary = u"rm -rf /tmp/test"_s;
    st.approvalRisk = u"deletes files"_s;

    const auto decodedState = remote::decodeServer(remote::liveState(st));
    REQUIRE(decodedState);
    CHECK(decodedState->type == Type::LiveState);
    REQUIRE(decodedState->live);
    CHECK(*decodedState->live == st);

    // OpenAI Realtime engine state, availability flag, and Privacy Shield screenBlinded round-trip cleanly.
    remote::LiveState oaiState = st;
    oaiState.engine = u"openai-realtime"_s;
    oaiState.engineLabel = u"OpenAI Realtime"_s;
    oaiState.openAiRealtimeAvailable = true;
    oaiState.screenBlinded = true;
    const auto decodedOai = remote::decodeServer(remote::liveState(oaiState));
    REQUIRE(decodedOai);
    REQUIRE(decodedOai->live);
    CHECK(decodedOai->live->engine == u"openai-realtime"_s);
    CHECK(decodedOai->live->engineLabel == u"OpenAI Realtime"_s);
    CHECK(decodedOai->live->openAiRealtimeAvailable);
    CHECK(decodedOai->live->screenBlinded);
    CHECK(*decodedOai->live == oaiState);

    // Backwards compatibility: legacy live_state without screenBlinded / openAiRealtimeAvailable defaults cleanly to false.
    const auto legacyOai = remote::decodeServer(
        R"({"t":"live_state","active":true,"phase":"watching","mode":"act","engine":"openai-realtime","engineLabel":"OpenAI Realtime"})");
    REQUIRE(legacyOai);
    REQUIRE(legacyOai->live);
    CHECK(legacyOai->live->engine == u"openai-realtime"_s);
    CHECK_FALSE(legacyOai->live->screenBlinded);
    CHECK_FALSE(legacyOai->live->openAiRealtimeAvailable);

    const auto decodedFrame = remote::decodeServer(remote::liveFrame(99, 1280, 720, 1920, 1080));
    REQUIRE(decodedFrame);
    CHECK(decodedFrame->type == Type::LiveFrame);
    CHECK(decodedFrame->seq == 99);
    CHECK(decodedFrame->width == 1280);
    CHECK(decodedFrame->height == 720);
    CHECK(decodedFrame->realWidth == 1920);
    CHECK(decodedFrame->realHeight == 1080);

    const QString sceneJson = uR"({"watchBorder":true,"items":[{"kind":"box","x":10,"y":20,"w":80,"h":40}]})"_s;
    const auto decodedOverlay = remote::decodeServer(remote::liveOverlay(sceneJson));
    REQUIRE(decodedOverlay);
    CHECK(decodedOverlay->type == Type::LiveOverlay);
    CHECK(decodedOverlay->overlayJson == sceneJson);

    // Client live_action validation
    const auto enterMsg = remote::decode(remote::liveAction(u"enter"_s, u"guide"_s));
    REQUIRE(enterMsg);
    CHECK(enterMsg->type == remote::ClientMessage::Type::LiveAction);
    CHECK(enterMsg->action == u"enter"_s);
    CHECK(enterMsg->arg == u"guide"_s);

    const auto steerMsg = remote::decode(remote::liveAction(u"steer"_s, u"click the top right button"_s));
    REQUIRE(steerMsg);
    CHECK(steerMsg->action == u"steer"_s);
    CHECK(steerMsg->arg == u"click the top right button"_s);

    const auto ansMsg = remote::decode(remote::liveAction(u"answer"_s, {}, 42, true));
    REQUIRE(ansMsg);
    CHECK(ansMsg->action == u"answer"_s);
    CHECK(ansMsg->id == 42);
    CHECK(ansMsg->allow);

    // Invalid live_action inputs are strictly rejected.
    CHECK_FALSE(remote::decode(R"({"t":"live_action","action":"hack"})"));
    CHECK_FALSE(remote::decode(R"({"t":"live_action","action":"steer","arg":""})"));
    CHECK_FALSE(remote::decode(R"({"t":"live_action","action":"answer","id":0,"allow":true})"));
    CHECK_FALSE(remote::decode(R"({"t":"live_action","action":"answer","id":42})"));
}
