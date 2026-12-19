// core/agent/CompletionGuard: pure policy for recovering smaller models that stop mid-task.

#include "core/agent/CompletionGuard.h"

#include "QtStringMakers.h"

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

const QSet<QString> kTools{u"open_app"_s, u"run_command"_s, u"android_snapshot"_s, u"screen_snapshot"_s};

} // namespace

TEST_CASE("CompletionGuard recovers from output-length cutoffs and malformed tool markup") {
    const auto lengthCut = CompletionGuard::evaluate(FinishReason::Length, u"First I checked"_s, kTools, 0, 3);
    CHECK(lengthCut.trigger == CompletionGuard::Trigger::LengthCutoff);
    CHECK(lengthCut.prompt.contains(u"cut off"_s));

    const auto brokenXml = CompletionGuard::evaluate(
        FinishReason::Stop, u"Checking now.\n<tool_call>{\"name\": \"open_app\", </tool_call>"_s, kTools, 0, 3);
    CHECK(brokenXml.trigger == CompletionGuard::Trigger::MalformedToolCall);
    CHECK(brokenXml.prompt.contains(u"open_app"_s));
    CHECK(CompletionGuard::cleanVisibleText(u"Checking now.\n<tool_call>{\"name\": \"open_app\", </tool_call>"_s)
          == u"Checking now."_s);

    const auto unknownTool = CompletionGuard::evaluate(
        FinishReason::Stop, u"<tool_call>{\"name\": \"open_browser\", \"arguments\": {}}</tool_call>"_s, kTools, 0, 3);
    CHECK(unknownTool.trigger == CompletionGuard::Trigger::MalformedToolCall);
}

TEST_CASE("CompletionGuard catches mid-task announcements without false-positiving normal replies") {
    // Unfinished mid-task announcements smaller models commonly emit before stopping.
    CHECK(CompletionGuard::evaluate(FinishReason::Stop, u"Let me check the disk space:"_s, kTools, 0, 3).trigger
          == CompletionGuard::Trigger::UnfinishedAnnouncement);
    CHECK(CompletionGuard::evaluate(FinishReason::Stop, u"Okay, now I'll open YouTube on your phone."_s, kTools, 0, 3).trigger
          == CompletionGuard::Trigger::UnfinishedAnnouncement);
    CHECK(CompletionGuard::evaluate(FinishReason::Stop, u"Step 2: Next I will run the command."_s, kTools, 0, 3).trigger
          == CompletionGuard::Trigger::UnfinishedAnnouncement);
    CHECK(CompletionGuard::evaluate(FinishReason::Stop, u"I will call android_snapshot to inspect the buttons."_s, kTools, 0, 3).trigger
          == CompletionGuard::Trigger::UnfinishedAnnouncement);

    // Genuine answers, questions and consent requests must never auto-continue.
    CHECK(CompletionGuard::evaluate(FinishReason::Stop, u"Hi there"_s, kTools, 0, 3).trigger
          == CompletionGuard::Trigger::None);
    CHECK(CompletionGuard::evaluate(FinishReason::Stop, u"Done: x"_s, kTools, 0, 3).trigger
          == CompletionGuard::Trigger::None);
    CHECK(CompletionGuard::evaluate(FinishReason::Stop, u"The capital of France is Paris."_s, kTools, 0, 3).trigger
          == CompletionGuard::Trigger::None);
    CHECK(CompletionGuard::evaluate(FinishReason::Stop, u"I will do it another way"_s, kTools, 0, 3).trigger
          == CompletionGuard::Trigger::None);
    CHECK(CompletionGuard::evaluate(FinishReason::Stop, u"Would you like me to run that command?"_s, kTools, 0, 3).trigger
          == CompletionGuard::Trigger::None);
    CHECK(CompletionGuard::evaluate(FinishReason::Stop, u"Please switch Share screen on so I can inspect the window."_s, kTools, 0, 3).trigger
          == CompletionGuard::Trigger::None);

    // Bounded: once consecutive continuations reach the cap, it stops.
    CHECK(CompletionGuard::evaluate(FinishReason::Stop, u"Let me check the disk space:"_s, kTools, 3, 3).trigger
          == CompletionGuard::Trigger::None);
    CHECK(CompletionGuard::evaluate(FinishReason::Length, u"partial"_s, {}, 0, 3).trigger
          == CompletionGuard::Trigger::None);
}
