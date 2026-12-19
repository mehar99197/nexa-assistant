// system/input/MouseTakeoverGuard: physical mouse takeover detection, synthetic self-move
// suppression within settle window + tolerance, drag-path tolerance, and Hardcore Mode lock.

#include "system/input/MouseTakeoverGuard.h"

#include "QtStringMakers.h"

#include <QSignalSpy>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace nexa;

TEST_CASE("MouseTakeoverGuard detects deliberate physical mouse movement beyond threshold") {
    MouseTakeoverGuard guard;
    guard.setThresholdPx(48);
    QSignalSpy spy(&guard, &MouseTakeoverGuard::userTookOver);

    // First sample establishes anchor baseline without triggering.
    CHECK_FALSE(guard.evaluateSample(QPoint(100, 100), 1000));
    CHECK(spy.isEmpty());

    // Sub-threshold jitter does not trigger.
    CHECK_FALSE(guard.evaluateSample(QPoint(120, 110), 1050));
    CHECK_FALSE(guard.evaluateSample(QPoint(140, 100), 1100));
    CHECK(spy.isEmpty());

    // Cumulative slow movement crossing 48px from anchor (100, 100) triggers takeover!
    CHECK(guard.evaluateSample(QPoint(160, 100), 1150));
    REQUIRE(spy.count() == 1);
    CHECK(spy.first().at(0).toPoint() == QPoint(160, 100));
    CHECK(spy.first().at(1).toDouble() == Catch::Approx(60.0));

    // Staying at the new position does not re-trigger.
    CHECK_FALSE(guard.evaluateSample(QPoint(165, 102), 1200));
    CHECK(spy.count() == 1);
}

TEST_CASE("MouseTakeoverGuard ignores Nexa synthetic moves within settle window and tolerance") {
    MouseTakeoverGuard guard;
    guard.setThresholdPx(48);
    QSignalSpy spy(&guard, &MouseTakeoverGuard::userTookOver);

    CHECK_FALSE(guard.evaluateSample(QPoint(100, 100), 1000));

    // Nexa initiates a synthetic move to (700, 500).
    guard.noteSyntheticMove(QPoint(700, 500), 1010);

    // Sample while OS hasn't moved cursor yet (still at old anchor).
    CHECK_FALSE(guard.evaluateSample(QPoint(102, 101), 1040));

    // Sample in-flight along the synthetic move/drag segment.
    CHECK_FALSE(guard.evaluateSample(QPoint(400, 300), 1080));

    // Sample arrives at target within HiDPI rounding tolerance.
    CHECK_FALSE(guard.evaluateSample(QPoint(703, 498), 1120));
    CHECK(spy.isEmpty());

    // Small drift after settle window stays silent.
    CHECK_FALSE(guard.evaluateSample(QPoint(710, 500), 1500));
    CHECK(spy.isEmpty());

    // Deliberate human move away from the new synthetic position triggers takeover.
    CHECK(guard.evaluateSample(QPoint(800, 500), 1550));
    REQUIRE(spy.count() == 1);
    CHECK(spy.first().at(0).toPoint() == QPoint(800, 500));
}

TEST_CASE("MouseTakeoverGuard catches deliberate user fight even during a synthetic settle window") {
    MouseTakeoverGuard guard;
    guard.setThresholdPx(48);
    QSignalSpy spy(&guard, &MouseTakeoverGuard::userTookOver);

    CHECK_FALSE(guard.evaluateSample(QPoint(100, 100), 1000));
    guard.noteSyntheticMove(QPoint(600, 100), 1010);

    // User yanks cursor far off-axis to (100, 600) — far from baseline, target, and segment.
    CHECK(guard.evaluateSample(QPoint(100, 600), 1100));
    REQUIRE(spy.count() == 1);
    CHECK(spy.first().at(0).toPoint() == QPoint(100, 600));
    CHECK(spy.first().at(1).toDouble() > 400.0);
}

TEST_CASE("MouseTakeoverGuard adopts delayed synthetic arrival cleanly without false positive") {
    MouseTakeoverGuard guard;
    guard.setThresholdPx(48);
    QSignalSpy spy(&guard, &MouseTakeoverGuard::userTookOver);

    CHECK_FALSE(guard.evaluateSample(QPoint(50, 50), 1000));
    guard.noteSyntheticMove(QPoint(500, 400), 1010);

    // First sample arrives slightly after the 600ms settle window right on target.
    CHECK_FALSE(guard.evaluateSample(QPoint(502, 399), 1690));
    CHECK(spy.isEmpty());
}

TEST_CASE("MouseTakeoverGuard synthetic gesture brackets suppress self-pause across multi-step moves") {
    MouseTakeoverGuard guard;
    guard.setThresholdPx(48);
    guard.setPhysicalScreenSize(QSize(1920, 1080));
    QSignalSpy spy(&guard, &MouseTakeoverGuard::userTookOver);

    CHECK_FALSE(guard.evaluateSample(QPoint(120, 140), 1000));
    REQUIRE(guard.lastPhysicalPosition().has_value());
    CHECK(*guard.lastPhysicalPosition() == QPoint(120, 140));

    // Multi-step synthetic gesture (e.g. multi_click across distant corners) never self-pauses.
    guard.beginSyntheticGesture(1010);
    CHECK_FALSE(guard.evaluateSample(QPoint(1600, 900), 1060));
    CHECK_FALSE(guard.evaluateSample(QPoint(300, 820), 1120));
    CHECK_FALSE(guard.evaluateSample(QPoint(950, 200), 1800));
    CHECK(spy.isEmpty());
    CHECK(guard.hasRecentSyntheticMove(3000));

    // Ending gesture hands off final coordinate cleanly; subsequent real user movement still pauses.
    guard.endSyntheticGesture(QPoint(950, 200), 1820);
    CHECK_FALSE(guard.evaluateSample(QPoint(952, 201), 1860));
    CHECK(spy.isEmpty());
    CHECK_FALSE(guard.evaluateSample(QPoint(955, 202), 2500));
    CHECK(spy.isEmpty());

    CHECK(guard.evaluateSample(QPoint(1100, 202), 2550));
    REQUIRE(spy.count() == 1);
    CHECK(*guard.lastPhysicalPosition() == QPoint(1100, 202));

    // Changing physical screen size resets baseline cleanly without spurious takeover.
    guard.setPhysicalScreenSize(QSize(2560, 1440));
    CHECK_FALSE(guard.evaluateSample(QPoint(200, 200), 2600));
    CHECK(spy.count() == 1);
}

TEST_CASE("MouseTakeoverGuard post-gesture grace absorbs Wayland fractional-scale overshoot and late replies") {
    MouseTakeoverGuard guard;
    guard.setThresholdPx(48);
    guard.setPhysicalScreenSize(QSize(1920, 1080));
    QSignalSpy spy(&guard, &MouseTakeoverGuard::userTookOver);

    CHECK_FALSE(guard.evaluateSample(QPoint(500, 400), 1000));

    // Simulate click at right-edge (1758, 880) followed by parking back to (500, 400).
    guard.beginSyntheticGesture(1010);
    guard.noteSyntheticMove(QPoint(1758, 880), 1010);
    guard.endSyntheticGesture(QPoint(1758, 880), 1030);

    guard.beginSyntheticGesture(1035);
    guard.noteSyntheticMove(QPoint(500, 400), 1035);
    guard.endSyntheticGesture(QPoint(500, 400), 1050);

    // 78ms after gesture start (inside 450ms post-gesture grace): delayed waypoint (1758, 880)
    // and compositor-accelerated landing (650, 420) must NEVER false-trigger takeover!
    CHECK_FALSE(guard.evaluateSample(QPoint(1758, 880), 1088));
    CHECK_FALSE(guard.evaluateSample(QPoint(650, 420), 1150));
    CHECK_FALSE(guard.evaluateSample(QPoint(502, 401), 1300));
    CHECK(spy.isEmpty());

    // Once the 450ms grace window expires (1050 + 450 = 1500), pointer resting at (502, 401)
    // stays quiet, and real human movement > 48px triggers takeover immediately.
    CHECK_FALSE(guard.evaluateSample(QPoint(505, 402), 1550));
    CHECK(spy.isEmpty());
    CHECK(guard.evaluateSample(QPoint(610, 402), 1600));
    REQUIRE(spy.count() == 1);
}

TEST_CASE("MouseTakeoverGuard suppresses takeover when disabled or Hardcore Mode is locked") {
    MouseTakeoverGuard guard;
    guard.setThresholdPx(48);
    QSignalSpy spy(&guard, &MouseTakeoverGuard::userTookOver);

    CHECK_FALSE(guard.evaluateSample(QPoint(100, 100), 1000));

    SECTION("Hardcore lock suppresses all takeovers and refreshes baseline on unlock") {
        guard.setHardcoreLocked(true);
        CHECK_FALSE(guard.evaluateSample(QPoint(900, 900), 1050));
        CHECK_FALSE(guard.evaluateSample(QPoint(1200, 300), 1100));
        CHECK(spy.isEmpty());

        guard.setHardcoreLocked(false);
        // Near the position observed while locked -> no spurious jump upon unlock.
        CHECK_FALSE(guard.evaluateSample(QPoint(1210, 305), 1150));
        CHECK(spy.isEmpty());
        // Subsequent physical move triggers normally.
        CHECK(guard.evaluateSample(QPoint(1300, 305), 1200));
        CHECK(spy.count() == 1);
    }

    SECTION("Disabled guard never triggers") {
        guard.setEnabled(false);
        CHECK_FALSE(guard.evaluateSample(QPoint(800, 800), 1050));
        CHECK(spy.isEmpty());
    }
}

TEST_CASE("MouseTakeoverGuard startWatching and stopWatching toggle watching state cleanly") {
    MouseTakeoverGuard guard;
    CHECK_FALSE(guard.isWatching());
    guard.startWatching();
    CHECK(guard.isWatching());
    guard.stopWatching();
    CHECK_FALSE(guard.isWatching());
}
