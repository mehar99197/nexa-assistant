#include "core/live/LiveSessionState.h"

#include "QtStringMakers.h"

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

TEST_CASE("LiveSessionState starts off with all live capture and input tools disabled") {
    LiveSessionState state;
    CHECK(state.phase() == LivePhase::Off);
    CHECK(state.mode() == LiveModeKind::Act);
    CHECK(state.engine() == LiveEngineKind::Universal);
    CHECK(state.inputMode() == LiveInputMode::Voice);
    CHECK_FALSE(state.isActive());
    CHECK_FALSE(state.screenWatchActive());
    CHECK_FALSE(state.micActive());
    CHECK_FALSE(state.inputToolsAllowed());
    CHECK_FALSE(state.isMicMuted());
    CHECK(state.pauseReason().isEmpty());
}

TEST_CASE("LiveSessionState enter and exit manage active flags, screen watch, mic, and input tools") {
    LiveSessionState state;

    SECTION("Act mode allows input tools, screen watch, and unmuted voice mic") {
        state.enter(LiveModeKind::Act, LiveEngineKind::GeminiLive);
        CHECK(state.phase() == LivePhase::Watching);
        CHECK(state.mode() == LiveModeKind::Act);
        CHECK(state.engine() == LiveEngineKind::GeminiLive);
        CHECK(state.isActive());
        CHECK(state.screenWatchActive());
        CHECK(state.micActive());
        CHECK(state.inputToolsAllowed());

        state.setPhase(LivePhase::Acting);
        CHECK(state.screenWatchActive());
        CHECK(state.micActive());
        CHECK(state.inputToolsAllowed());

        state.setPhase(LivePhase::AwaitingApproval);
        CHECK(state.screenWatchActive());
        CHECK(state.micActive());
        CHECK(state.inputToolsAllowed());

        state.setPhase(LivePhase::Stopping);
        CHECK_FALSE(state.isActive());
        CHECK_FALSE(state.screenWatchActive());
        CHECK_FALSE(state.micActive());
        CHECK_FALSE(state.inputToolsAllowed());

        state.exit();
        CHECK(state.phase() == LivePhase::Off);
        CHECK_FALSE(state.isActive());
        CHECK_FALSE(state.screenWatchActive());
        CHECK_FALSE(state.micActive());
        CHECK_FALSE(state.inputToolsAllowed());
    }

    SECTION("Guide mode strictly forbids desktop input tools while keeping watch and mic active") {
        state.enter(LiveModeKind::Guide, LiveEngineKind::Universal);
        CHECK(state.isActive());
        CHECK(state.screenWatchActive());
        CHECK(state.micActive());
        CHECK_FALSE(state.inputToolsAllowed());

        state.setPhase(LivePhase::Guiding);
        CHECK(state.screenWatchActive());
        CHECK_FALSE(state.inputToolsAllowed());

        // Switching Act <-> Guide immediately toggles inputToolsAllowed().
        state.setMode(LiveModeKind::Act);
        CHECK(state.inputToolsAllowed());
        state.setMode(LiveModeKind::Guide);
        CHECK_FALSE(state.inputToolsAllowed());
    }
}

TEST_CASE("LiveSessionState pauseByUser stops watch, mic, and input tools until resumed") {
    LiveSessionState state;

    // Pausing while Off is a no-op.
    state.pauseByUser(u"Mouse moved"_s);
    CHECK(state.phase() == LivePhase::Off);
    CHECK(state.pauseReason().isEmpty());

    state.enter(LiveModeKind::Act, LiveEngineKind::GeminiLive);
    REQUIRE(state.screenWatchActive());
    REQUIRE(state.micActive());
    REQUIRE(state.inputToolsAllowed());

    state.pauseByUser(u"  Mouse takeover detected  "_s);
    CHECK(state.phase() == LivePhase::PausedByUser);
    CHECK(state.pauseReason() == u"Mouse takeover detected"_s);
    CHECK(state.isActive());
    CHECK_FALSE(state.screenWatchActive());
    CHECK_FALSE(state.micActive());
    CHECK_FALSE(state.inputToolsAllowed());

    state.resumeFromPause();
    CHECK(state.phase() == LivePhase::Watching);
    CHECK(state.pauseReason().isEmpty());
    CHECK(state.screenWatchActive());
    CHECK(state.micActive());
    CHECK(state.inputToolsAllowed());

    // Calling resumeFromPause when not paused does not clobber the current phase.
    state.setPhase(LivePhase::Listening);
    state.resumeFromPause();
    CHECK(state.phase() == LivePhase::Listening);
}

TEST_CASE("LiveSessionState micActive tracks input mode and mute state") {
    LiveSessionState state;
    state.enter(LiveModeKind::Act, LiveEngineKind::Universal);
    CHECK(state.micActive());

    state.setMicMuted(true);
    CHECK(state.isMicMuted());
    CHECK_FALSE(state.micActive());

    state.setMicMuted(false);
    CHECK(state.micActive());

    state.setInputMode(LiveInputMode::Text);
    CHECK(state.inputMode() == LiveInputMode::Text);
    CHECK_FALSE(state.micActive());

    state.setInputMode(LiveInputMode::Voice);
    CHECK(state.micActive());

    // Re-entering resets mute so a new live session starts unmuted.
    state.setMicMuted(true);
    state.exit();
    CHECK_FALSE(state.isMicMuted());
    state.enter(LiveModeKind::Act, LiveEngineKind::GeminiLive);
    CHECK_FALSE(state.isMicMuted());
    CHECK(state.micActive());
}

TEST_CASE("LiveSessionState recordEscapePress detects double-Escape within the timing window") {
    LiveSessionState state;

    // Single press never triggers.
    CHECK_FALSE(state.recordEscapePress(1000, 1000));
    // Press outside the window does not trigger and starts a fresh window.
    CHECK_FALSE(state.recordEscapePress(2001, 1000));
    // Press exactly on the inclusive boundary triggers.
    CHECK(state.recordEscapePress(3001, 1000));
    // Immediately following 3rd press must NOT re-trigger (window reset after match).
    CHECK_FALSE(state.recordEscapePress(3100, 1000));
    // 4th press within window of 3rd triggers cleanly.
    CHECK(state.recordEscapePress(3600, 1000));

    // Non-monotonic timestamp resets safely rather than triggering falsely.
    CHECK_FALSE(state.recordEscapePress(5000, 1000));
    CHECK_FALSE(state.recordEscapePress(4900, 1000));
    CHECK(state.recordEscapePress(5200, 1000));

    // Exiting clears any pending Escape timestamp.
    state.enter(LiveModeKind::Act, LiveEngineKind::Universal);
    CHECK_FALSE(state.recordEscapePress(8000, 1000));
    state.exit();
    CHECK_FALSE(state.recordEscapePress(8200, 1000));
}

TEST_CASE("LiveSessionState phaseLabel provides readable labels for every LivePhase") {
    CHECK(LiveSessionState::phaseLabel(LivePhase::Off) == u"Off"_s);
    CHECK(LiveSessionState::phaseLabel(LivePhase::Starting) == u"Starting"_s);
    CHECK(LiveSessionState::phaseLabel(LivePhase::Watching) == u"Watching"_s);
    CHECK(LiveSessionState::phaseLabel(LivePhase::Listening) == u"Listening"_s);
    CHECK(LiveSessionState::phaseLabel(LivePhase::Thinking) == u"Thinking"_s);
    CHECK(LiveSessionState::phaseLabel(LivePhase::Acting) == u"Acting"_s);
    CHECK(LiveSessionState::phaseLabel(LivePhase::Guiding) == u"Guiding"_s);
    CHECK(LiveSessionState::phaseLabel(LivePhase::AwaitingApproval) == u"Awaiting approval"_s);
    CHECK(LiveSessionState::phaseLabel(LivePhase::PausedByUser) == u"Paused"_s);
    CHECK(LiveSessionState::phaseLabel(LivePhase::Stopping) == u"Stopping"_s);
}
