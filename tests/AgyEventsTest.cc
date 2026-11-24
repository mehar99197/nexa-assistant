// core/ai/AgyEvents: `agy models` parsing and error mapping.

#include "core/ai/AgyEvents.h"

#include "QtStringMakers.h"

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

TEST_CASE("parseModels reads agy models' output", "[agy]") {
    const QString output = u"Fetching available models...\ngemini-3.8-flash-high\tGemini 3.8 Flash (High)\n"
                           "claude-sonnet-4-6\tClaude Sonnet 4.6 (Thinking)\n"_s;
    CHECK(AgyEvents::parseModels(output) == QStringList{u"gemini-3.8-flash-high"_s, u"claude-sonnet-4-6"_s});
    CHECK(AgyEvents::parseModels(QString()).isEmpty());
}

TEST_CASE("exitError and resultError say what to do", "[agy]") {
    const Error signIn = AgyEvents::exitError(1, u"Print mode: not authenticated, trying silent auth\n"_s);
    CHECK(signIn.code == ErrorCode::Unauthorized);
    CHECK(signIn.message.contains(u"run agy once"_s));

    const Error crashed = AgyEvents::exitError(2, u"first line\nsegmentation fault\n"_s);
    CHECK(crashed.code == ErrorCode::ConnectionRefused);
    CHECK(crashed.message == u"agy stopped (exit 2): segmentation fault"_s);

    const Error quota = AgyEvents::resultError(u"RESOURCE_EXHAUSTED: quota exceeded"_s);
    CHECK(quota.code == ErrorCode::Http);
    CHECK(quota.message.startsWith(u"HTTP 429: agy: "_s));

    const Error other = AgyEvents::resultError(u"something broke"_s);
    CHECK(other.code == ErrorCode::Unknown);
    CHECK(other.message == u"agy: something broke"_s);
}

TEST_CASE("An unknown model says which and what to do, and counts as this provider unable to answer", "[agy]") {
    // Print-mode wording (agy 1.4.8):
    const Error printError = AgyEvents::resultError(
        u"invalid model selection (--model \"gemini-3.1-pro-high\" --effort \"\"): model gemini-3.1-pro-high is not "
        "recognized as a known model or custom model in settings\nAvailable models:\n  Gemini 3.8 Flash (High)\n  "
        "Claude Sonnet 4.6 (Thinking)"_s);
    CHECK(printError.code == ErrorCode::NotFound);
    CHECK(printError.message.contains(u"agy has no model \"gemini-3.1-pro-high\""_s));
    CHECK(printError.message.contains(u"choose one in the toolbar"_s));
    CHECK(printError.message.contains(u"Gemini 3.8 Flash (High)"_s));

    // ACP `session/set_model` wording (agy 1.5.15), with the available list from `session/new`:
    const Error acpError = AgyEvents::resultError(
        u"Unknown model ID: no-such-model"_s, {u"gemini-4-neon-high"_s, u"gemini-3.8-flash-low"_s});
    CHECK(acpError.code == ErrorCode::NotFound);
    CHECK(acpError.message.contains(u"agy has no model \"no-such-model\""_s));
    CHECK(acpError.message.contains(u"choose one in the toolbar"_s));
    CHECK(acpError.message.contains(u"gemini-4-neon-high"_s));
    CHECK(acpError.message.contains(u"gemini-3.8-flash-low"_s));
}
