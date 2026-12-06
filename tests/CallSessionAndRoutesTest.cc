// CallSession (side-by-side work classification, turn tracking, summaries, spoken recaps),
// new call wire messages, and RemoteClient preferred-route ordering + PhoneSettings persistence.

#include "remote/CallSession.h"
#include "remote/RemoteClient.h"
#include "remote/RemoteProtocol.h"

#include "QtStringMakers.h"

#include <QDateTime>
#include <QTimeZone>

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

TEST_CASE("CallSession classifies work requests vs casual chat and summary requests") {
    CHECK(CallSession::isWorkRequest(u"open chrome and check github"_s));
    CHECK(CallSession::isWorkRequest(u"please create a PDF report for sales"_s));
    CHECK(CallSession::isWorkRequest(u"fix the bug in main.cc"_s));
    CHECK(CallSession::isWorkRequest(u"search the web for latest Qt release"_s));
    CHECK(CallSession::isWorkRequest(u"can you do this in the background while we talk"_s));

    CHECK_FALSE(CallSession::isWorkRequest(u"hi"_s));
    CHECK_FALSE(CallSession::isWorkRequest(u"how are you?"_s));
    CHECK_FALSE(CallSession::isWorkRequest(u"thanks!"_s));
    CHECK_FALSE(CallSession::isWorkRequest(u"summarize our call"_s));

    CHECK(CallSession::isSummaryRequest(u"summarize our call"_s));
    CHECK(CallSession::isSummaryRequest(u"give me a call recap please"_s));
    CHECK(CallSession::isSummaryRequest(u"what did we talk about?"_s));
    CHECK_FALSE(CallSession::isSummaryRequest(u"open calculator"_s));
}

TEST_CASE("CallSession tracks turns and side-by-side tasks and builds summary & spoken recap") {
    const QDateTime t0(QDate(2026, 12, 6), QTime(12, 0, 0), QTimeZone::UTC);
    const QDateTime t1 = t0.addSecs(125);
    CallSession session;
    session.begin(u"call-42"_s, t0);
    session.addTurn(u"user"_s, u"How is my day looking?"_s, false, t0.addSecs(5));
    session.addTurn(u"nexa"_s, u"You have two meetings and one build pending."_s, false, t0.addSecs(9));
    session.addTurn(u"user"_s, u"Create a PDF project report"_s, true, t0.addSecs(20));
    session.trackTask(7, u"Create a PDF project report"_s);
    session.trackTask(8, u"Build the release package"_s);
    REQUIRE(session.hasTask(7));
    REQUIRE(session.updateTask(7, u"done"_s, u"Saved report.pdf"_s) != nullptr);

    const QString summary = session.buildSummary(t1);
    CHECK(summary.contains(u"02:05"_s));
    CHECK(summary.contains(u"3 turn(s)"_s));
    CHECK(summary.contains(u"2 side-by-side task(s)"_s));
    CHECK(summary.contains(u"✓ Create a PDF project report (done) — Saved report.pdf"_s));
    CHECK(summary.contains(u"⏳ Build the release package (running)"_s));
    CHECK(summary.contains(u"1 task(s) still running"_s));

    const QString recap = session.buildSpokenRecap(t1);
    CHECK(recap.contains(u"02:05"_s));
    CHECK(recap.contains(u"1 finished"_s));
    CHECK(recap.contains(u"1 still running"_s));

    const QString transcript = session.buildTranscript();
    CHECK(transcript.contains(u"You: How is my day looking?"_s));
    CHECK(transcript.contains(u"Nexa: You have two meetings"_s));
}

TEST_CASE("RemoteProtocol round-trips call summary, call tasks, captions, PSTN, and call mode") {
    const auto reqSum = remote::decode(remote::callSummaryRequest(u"c1"_s));
    REQUIRE(reqSum.has_value());
    CHECK(reqSum->type == remote::ClientMessage::Type::CallSummaryRequest);
    CHECK(reqSum->callId == u"c1"_s);

    const auto pstn = remote::decode(remote::callPstn(u"urgent update"_s));
    REQUIRE(pstn.has_value());
    CHECK(pstn->type == remote::ClientMessage::Type::CallPstn);
    CHECK(pstn->text == u"urgent update"_s);

    const auto mode = remote::decode(remote::callMode(true, false));
    REQUIRE(mode.has_value());
    CHECK(mode->type == remote::ClientMessage::Type::CallMode);
    CHECK(mode->parallelWork);
    CHECK_FALSE(mode->autoSummary);

    const auto caption = remote::decodeServer(remote::callTranscript(u"c1"_s, u"user"_s, u"hello"_s));
    REQUIRE(caption.has_value());
    CHECK(caption->type == remote::ServerMessage::Type::CallTranscript);
    CHECK(caption->source == u"user"_s);
    CHECK(caption->text == u"hello"_s);

    const auto task = remote::decodeServer(remote::callTask(u"c1"_s, 9, u"Open Chrome"_s, u"done"_s, u"Opened"_s));
    REQUIRE(task.has_value());
    CHECK(task->type == remote::ServerMessage::Type::CallTask);
    CHECK(task->id == 9);
    CHECK(task->title == u"Open Chrome"_s);
    CHECK(task->status == u"done"_s);
    CHECK(task->text == u"Opened"_s);

    const auto sum = remote::decodeServer(remote::callSummary(u"c1"_s, 90, u"Summary body"_s, u"Full log"_s));
    REQUIRE(sum.has_value());
    CHECK(sum->type == remote::ServerMessage::Type::CallSummary);
    CHECK(sum->durationSec == 90);
    CHECK(sum->summary == u"Summary body"_s);
    CHECK(sum->transcript == u"Full log"_s);
}

TEST_CASE("RemoteClient prioritizes the selected transport route (Tailscale / Domain / ngrok)") {
    RemoteClient client;
    auto lan = RemoteEndpoint::parse(u"https://192.168.1.50:7777"_s);
    auto ts = RemoteEndpoint::fromRoute({RemoteRoute::Kind::Tailscale, u"https://100.64.0.10:7777"_s});
    auto cf = RemoteEndpoint::fromRoute({RemoteRoute::Kind::Cloudflare, u"https://nexa.example.com"_s});
    auto ng = RemoteEndpoint::fromRoute({RemoteRoute::Kind::Ngrok, u"https://my-nexa.ngrok-free.app"_s});
    REQUIRE(lan); REQUIRE(ts); REQUIRE(cf); REQUIRE(ng);

    client.setEndpoint(*lan);
    client.setAlternates({*ts, *cf, *ng});

    client.setPreferredRoute(u"tailscale"_s);
    CHECK(client.endpointInUse().via == u"Tailscale"_s);

    client.setPreferredRoute(u"cloudflare"_s);
    CHECK(client.endpointInUse().via == u"Cloudflare"_s);

    client.setPreferredRoute(u"ngrok"_s);
    CHECK(client.endpointInUse().via == u"ngrok"_s);

    client.setPreferredRoute(u"auto"_s);
    CHECK(client.endpointInUse().host == u"192.168.1.50"_s);
}

TEST_CASE("RemoteProtocol round-trips desktop avatar metadata inside ThemeStyle") {
    remote::ThemeStyle style;
    style.ground = u"#0b0f17"_s;
    style.text = u"#e7ecf2"_s;
    style.radius = 12;
    style.avatarLook = u"custom"_s;
    style.avatarShape = u"full"_s;
    style.avatarName = u"Nexa"_s;
    style.avatarUrl = u"/avatar/deadbeef1234.jpg"_s;

    const QByteArray wire = remote::theme(style);
    const auto decoded = remote::decodeServer(wire);
    REQUIRE(decoded.has_value());
    REQUIRE(decoded->theme.has_value());
    CHECK(decoded->theme->avatarLook == u"custom"_s);
    CHECK(decoded->theme->avatarShape == u"full"_s);
    CHECK(decoded->theme->avatarName == u"Nexa"_s);
    CHECK(decoded->theme->avatarUrl == u"/avatar/deadbeef1234.jpg"_s);
}
