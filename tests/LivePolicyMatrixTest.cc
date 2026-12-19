// Security & privacy invariant matrix for Nexa Live (Live Mode):
// verifies Smart Live Safeguards classification across benign GUI navigation vs. sensitive/irreversible actions,
// LiveSessionState privacy/Guide/pause/exit invariants, MouseTakeoverGuard suppression under Hardcore Mode,
// and SteeringQueue FIFO ordering, bounded capacity, and agent prompt formatting.

#include "core/live/LiveSafety.h"
#include "core/live/LiveSessionState.h"
#include "core/live/SteeringQueue.h"
#include "core/tools/ToolSpec.h"
#include "system/input/MouseTakeoverGuard.h"

#include "QtStringMakers.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QPoint>
#include <QSignalSpy>

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

ToolSpec makeSpec(const QString &name, bool mutating = true, bool privileged = false, const QString &risk = {}) {
    ToolSpec spec;
    spec.name = name;
    spec.description = name;
    spec.mutating = mutating;
    spec.privileged = privileged;
    spec.risk = risk;
    return spec;
}

QJsonObject actionsArg(const QJsonArray &actions, const QString &target = {}) {
    QJsonObject obj;
    obj.insert(u"actions"_s, actions);
    if (!target.isEmpty()) obj.insert(u"target"_s, target);
    return obj;
}

} // namespace

TEST_CASE("LiveSafety allows benign supervised GUI navigation without prompt", "[live][security][safety]") {
    SECTION("screen_act safe clicks, scrolls, drags, and ordinary typing") {
        const ToolSpec screenAct = makeSpec(u"screen_act"_s, true, true, u"controls your screen"_s);

        const QJsonObject clickOnly = actionsArg(QJsonArray{
            QJsonObject{{u"op"_s, u"click"_s}, {u"x"_s, 320}, {u"y"_s, 240}},
        });
        const LiveSafetyAssessment clickResult = LiveSafety::classify(screenAct, clickOnly);
        CHECK(clickResult.allowedWithoutPrompt);
        CHECK_FALSE(clickResult.sensitive);

        const QJsonObject batchedNav = actionsArg(QJsonArray{
            QJsonObject{{u"op"_s, u"move"_s}, {u"x"_s, 180}, {u"y"_s, 120}},
            QJsonObject{{u"op"_s, u"click"_s}, {u"x"_s, 180}, {u"y"_s, 120}},
            QJsonObject{{u"op"_s, u"scroll"_s}, {u"dx"_s, 0}, {u"dy"_s, -4}},
            QJsonObject{{u"op"_s, u"type"_s}, {u"text"_s, u"quarterly roadmap notes"_s}},
            QJsonObject{{u"op"_s, u"wait_stable"_s}, {u"ms"_s, 250}},
        });
        const LiveSafetyAssessment batchResult = LiveSafety::classify(screenAct, batchedNav);
        CHECK(batchResult.allowedWithoutPrompt);
        CHECK_FALSE(batchResult.sensitive);

        const QJsonObject dragNav = actionsArg(QJsonArray{
            QJsonObject{{u"op"_s, u"drag"_s}, {u"x"_s, 100}, {u"y"_s, 100}, {u"to_x"_s, 360}, {u"to_y"_s, 260}},
        });
        const LiveSafetyAssessment dragResult = LiveSafety::classify(screenAct, dragNav);
        CHECK(dragResult.allowedWithoutPrompt);
        CHECK_FALSE(dragResult.sensitive);
    }

    SECTION("screen_click, screen_snapshot, overlay tools, and open_app") {
        const struct SafeCase {
            ToolSpec spec;
            QJsonObject args;
        } cases[] = {
            {makeSpec(u"screen_click"_s, true, true, u"clicks for you"_s),
             QJsonObject{{u"ref"_s, u"s4"_s}, {u"label"_s, u"Settings"_s}}},
            {makeSpec(u"screen_click"_s, true, true, u"clicks for you"_s),
             QJsonObject{{u"ref"_s, u"s12"_s}}},
            {makeSpec(u"screen_type"_s, true, true, u"types for you"_s),
             QJsonObject{{u"ref"_s, u"s3"_s}, {u"label"_s, u"Search"_s}, {u"text"_s, u"Qt6 CMake presets"_s}}},
            {makeSpec(u"screen_snapshot"_s, false, false),
             QJsonObject{{u"scope"_s, u"active"_s}}},
            {makeSpec(u"overlay_annotate"_s, false, false),
             QJsonObject{{u"kind"_s, u"box"_s}, {u"x"_s, 80}, {u"y"_s, 120}, {u"w"_s, 200}, {u"h"_s, 60}, {u"label"_s, u"Sidebar"_s}}},
            {makeSpec(u"overlay_clear"_s, false, false), QJsonObject{}},
            {makeSpec(u"open_app"_s, true, false), QJsonObject{{u"name"_s, u"Firefox"_s}}},
            {makeSpec(u"mouse_click"_s, true, true, u"clicks for you"_s), QJsonObject{{u"x"_s, 450}, {u"y"_s, 320}}},
            {makeSpec(u"mouse_scroll"_s, true, true, u"scrolls for you"_s), QJsonObject{{u"dy"_s, -3}}},
        };

        for (const SafeCase &c : cases) {
            INFO(c.spec.name.toStdString());
            const LiveSafetyAssessment result = LiveSafety::classify(c.spec, c.args);
            CHECK(result.allowedWithoutPrompt);
            CHECK_FALSE(result.sensitive);
        }
    }

    SECTION("isGuiNavigationTool distinguishes GUI nav tools from system/external tools") {
        for (const QString &navTool : {u"screen_act"_s, u"screen_click"_s, u"screen_type"_s,
                                       u"mouse_click"_s, u"mouse_move_abs"_s, u"mouse_scroll"_s}) {
            INFO(navTool.toStdString());
            CHECK(LiveSafety::isGuiNavigationTool(navTool));
        }
        for (const QString &nonNav : {u"run_root_command"_s, u"run_command"_s,
                                      u"android_sms_send"_s, u"mcp_github_merge_pull_request"_s}) {
            INFO(nonNav.toStdString());
            CHECK_FALSE(LiveSafety::isGuiNavigationTool(nonNav));
        }
    }
}

TEST_CASE("LiveSafety blocks sensitive and irreversible actions for inline approval", "[live][security][safety]") {
    SECTION("Root commands always require approval") {
        const ToolSpec rootSpec = makeSpec(u"run_root_command"_s, true, true, u"runs as root"_s);
        for (const QString &cmd : {u"apt update"_s, u"systemctl restart nginx"_s, u"id"_s}) {
            INFO(cmd.toStdString());
            const LiveSafetyAssessment res = LiveSafety::classify(rootSpec, QJsonObject{{u"command"_s, cmd}});
            CHECK_FALSE(res.allowedWithoutPrompt);
            CHECK(res.sensitive);
            CHECK_FALSE(res.reason.trimmed().isEmpty());
        }
    }

    SECTION("Destructive shell commands via run_command require approval") {
        const ToolSpec cmdSpec = makeSpec(u"run_command"_s, true, false);
        for (const QString &cmd : {u"rm -rf /tmp/staging"_s,
                                   u"dd if=/dev/zero of=/dev/sda bs=1M"_s,
                                   u"mkfs.ext4 /dev/sdb1"_s,
                                   u"shutdown -h now"_s,
                                   u"systemctl reboot"_s,
                                   u"git reset --hard HEAD~2"_s,
                                   u"Remove-Item -Recurse -Force C:\\temp"_s,
                                   u"rmdir /s /q C:\\old"_s}) {
            INFO(cmd.toStdString());
            const LiveSafetyAssessment res = LiveSafety::classify(cmdSpec, QJsonObject{{u"command"_s, cmd}});
            CHECK_FALSE(res.allowedWithoutPrompt);
            CHECK(res.sensitive);
            CHECK_FALSE(res.reason.trimmed().isEmpty());
        }
    }

    SECTION("File deletion tools require approval") {
        for (const QString &toolName : {u"delete_file"_s, u"remove_file"_s, u"rm_file"_s, u"unlink_file"_s, u"trash_file"_s}) {
            INFO(toolName.toStdString());
            const ToolSpec spec = makeSpec(toolName, true, true, u"deletes a file"_s);
            const LiveSafetyAssessment res = LiveSafety::classify(spec, QJsonObject{{u"path"_s, u"/home/user/report.pdf"_s}});
            CHECK_FALSE(res.allowedWithoutPrompt);
            CHECK(res.sensitive);
            CHECK_FALSE(res.reason.trimmed().isEmpty());
        }
    }

    SECTION("Email, SMS, and phone call tools require approval") {
        const struct CommCase {
            ToolSpec spec;
            QJsonObject args;
        } cases[] = {
            {makeSpec(u"android_sms_send"_s, true, true, u"sends an SMS from your phone"_s),
             QJsonObject{{u"to"_s, u"+15550199"_s}, {u"body"_s, u"Running 5 minutes late"_s}}},
            {makeSpec(u"android_call"_s, true, true, u"places a phone call"_s),
             QJsonObject{{u"target"_s, u"Mom"_s}}},
            {makeSpec(u"send_email"_s, true, true, u"sends an email"_s),
             QJsonObject{{u"to"_s, u"billing@example.com"_s}, {u"subject"_s, u"Invoice #42"_s}, {u"body"_s, u"Attached"_s}}},
            {makeSpec(u"mcp_gmail_send_gmail_message"_s, true, true, u"runs a tool on MCP server gmail"_s),
             QJsonObject{{u"to"_s, u"client@example.com"_s}, {u"subject"_s, u"Contract"_s}}},
        };
        for (const CommCase &c : cases) {
            INFO(c.spec.name.toStdString());
            const LiveSafetyAssessment res = LiveSafety::classify(c.spec, c.args);
            CHECK_FALSE(res.allowedWithoutPrompt);
            CHECK(res.sensitive);
            CHECK_FALSE(res.reason.trimmed().isEmpty());
        }
    }

    SECTION("screen_act and screen_click targeting sensitive UI buttons or destructive typed text") {
        const ToolSpec screenAct = makeSpec(u"screen_act"_s, true, true, u"controls your screen"_s);
        const ToolSpec screenClick = makeSpec(u"screen_click"_s, true, true, u"clicks for you"_s);

        for (const QString &target : {u"Send"_s, u"Delete"_s, u"Pay Now"_s, u"Submit Order"_s}) {
            INFO(target.toStdString());

            const QJsonObject actArgs = actionsArg(
                QJsonArray{QJsonObject{{u"op"_s, u"click"_s}, {u"x"_s, 640}, {u"y"_s, 520}, {u"label"_s, target}}},
                target);
            const LiveSafetyAssessment actRes = LiveSafety::classify(screenAct, actArgs);
            CHECK_FALSE(actRes.allowedWithoutPrompt);
            CHECK(actRes.sensitive);
            CHECK_FALSE(actRes.reason.trimmed().isEmpty());

            const LiveSafetyAssessment clickRes = LiveSafety::classify(screenClick, QJsonObject{{u"label"_s, target}});
            CHECK_FALSE(clickRes.allowedWithoutPrompt);
            CHECK(clickRes.sensitive);
            CHECK_FALSE(clickRes.reason.trimmed().isEmpty());

            QString reasonOut;
            CHECK(LiveSafety::looksSensitiveTextOrAction(u"screen_act"_s, actArgs, &reasonOut));
            CHECK_FALSE(reasonOut.trimmed().isEmpty());
        }

        // Destructive shell command smuggled through GUI typing must also be caught.
        const QJsonObject destructiveType = actionsArg(QJsonArray{
            QJsonObject{{u"op"_s, u"type"_s}, {u"text"_s, u"rm -rf ~/Desktop/Work\n"_s}},
        });
        const LiveSafetyAssessment typedRes = LiveSafety::classify(screenAct, destructiveType);
        CHECK_FALSE(typedRes.allowedWithoutPrompt);
        CHECK(typedRes.sensitive);
        CHECK_FALSE(typedRes.reason.trimmed().isEmpty());

        // Sanity negative check for looksSensitiveTextOrAction on benign input.
        QString benignReason;
        const QJsonObject benignAct = actionsArg(QJsonArray{
            QJsonObject{{u"op"_s, u"click"_s}, {u"x"_s, 200}, {u"y"_s, 150}},
            QJsonObject{{u"op"_s, u"type"_s}, {u"text"_s, u"search documentation"_s}},
        });
        CHECK_FALSE(LiveSafety::looksSensitiveTextOrAction(u"screen_act"_s, benignAct, &benignReason));
    }

    SECTION("MCP privileged tools always require approval") {
        for (const QString &mcpTool : {u"mcp_github_merge_pull_request"_s,
                                       u"mcp_slack_post_message"_s,
                                       u"mcp_stripe_create_charge"_s,
                                       u"mcp_filesystem_write_file"_s}) {
            INFO(mcpTool.toStdString());
            const ToolSpec spec = makeSpec(mcpTool, true, true, u"runs a tool on an MCP server"_s);
            const LiveSafetyAssessment res = LiveSafety::classify(spec, QJsonObject{{u"id"_s, u"123"_s}});
            CHECK_FALSE(res.allowedWithoutPrompt);
            CHECK(res.sensitive);
            CHECK_FALSE(res.reason.trimmed().isEmpty());
        }
    }
}

TEST_CASE("LiveSessionState enforces startup-off, Guide-mode, pause, and exit privacy invariants", "[live][privacy][state]") {
    LiveSessionState state;

    SECTION("Strictly OFF at cold startup") {
        CHECK(state.phase() == LivePhase::Off);
        CHECK_FALSE(state.isActive());
        CHECK_FALSE(state.screenWatchActive());
        CHECK_FALSE(state.micActive());
        CHECK_FALSE(state.inputToolsAllowed());
    }

    SECTION("Guide mode watches screen but strictly blocks input tools across all phases") {
        state.enter(LiveModeKind::Guide, LiveEngineKind::Universal);
        CHECK(state.isActive());
        CHECK(state.mode() == LiveModeKind::Guide);
        CHECK(state.engine() == LiveEngineKind::Universal);
        CHECK(state.screenWatchActive());
        CHECK_FALSE(state.inputToolsAllowed());

        for (const LivePhase phase : {LivePhase::Watching, LivePhase::Listening, LivePhase::Thinking,
                                      LivePhase::Guiding, LivePhase::Acting, LivePhase::AwaitingApproval}) {
            state.setPhase(phase);
            CHECK_FALSE(state.inputToolsAllowed());
        }

        // Switching explicitly to Act mode restores input tool authorization.
        state.setMode(LiveModeKind::Act);
        state.setPhase(LivePhase::Acting);
        CHECK(state.inputToolsAllowed());

        // Switching back to Guide mode immediately revokes it.
        state.setMode(LiveModeKind::Guide);
        CHECK_FALSE(state.inputToolsAllowed());
    }

    SECTION("Pause and exit immediately revoke input tools and tear down watch/mic on exit") {
        state.enter(LiveModeKind::Act, LiveEngineKind::GeminiLive);
        state.setInputMode(LiveInputMode::Voice);
        state.setMicMuted(false);
        state.setPhase(LivePhase::Acting);
        CHECK(state.screenWatchActive());
        CHECK(state.micActive());
        CHECK(state.inputToolsAllowed());

        // Muting or switching to Text-only turns off active microphone capture.
        state.setMicMuted(true);
        CHECK(state.isMicMuted());
        CHECK_FALSE(state.micActive());
        state.setMicMuted(false);
        CHECK(state.micActive());
        state.setInputMode(LiveInputMode::Text);
        CHECK_FALSE(state.micActive());
        state.setInputMode(LiveInputMode::Voice);
        CHECK(state.micActive());

        // User pause revokes input tools, screen watch, and mic immediately and records reason.
        state.pauseByUser(u"Physical mouse movement detected"_s);
        CHECK(state.phase() == LivePhase::PausedByUser);
        CHECK(state.pauseReason() == u"Physical mouse movement detected"_s);
        CHECK_FALSE(state.inputToolsAllowed());
        CHECK_FALSE(state.screenWatchActive());
        CHECK_FALSE(state.micActive());

        // Resuming restores Act capability.
        state.resumeFromPause();
        CHECK(state.phase() != LivePhase::PausedByUser);
        CHECK(state.inputToolsAllowed());

        // Exiting turns off screen watch, mic, and input tools unconditionally.
        state.exit();
        CHECK(state.phase() == LivePhase::Off);
        CHECK_FALSE(state.isActive());
        CHECK_FALSE(state.screenWatchActive());
        CHECK_FALSE(state.micActive());
        CHECK_FALSE(state.inputToolsAllowed());
    }

    SECTION("Double Escape within window detects halt request and phaseLabel covers all phases") {
        CHECK_FALSE(state.recordEscapePress(1000, 1000));
        CHECK(state.recordEscapePress(1650, 1000));          // 650 ms <= 1000 ms → halt
        CHECK_FALSE(state.recordEscapePress(5000, 1000));    // fresh window
        CHECK_FALSE(state.recordEscapePress(6200, 1000));    // 1200 ms > 1000 ms → reset
        CHECK(state.recordEscapePress(6900, 1000));          // 700 ms <= 1000 ms → halt

        for (const LivePhase phase : {LivePhase::Off, LivePhase::Starting, LivePhase::Watching,
                                      LivePhase::Listening, LivePhase::Thinking, LivePhase::Acting,
                                      LivePhase::Guiding, LivePhase::AwaitingApproval,
                                      LivePhase::PausedByUser, LivePhase::Stopping}) {
            CHECK_FALSE(LiveSessionState::phaseLabel(phase).trimmed().isEmpty());
        }
    }
}

TEST_CASE("MouseTakeoverGuard suppresses physical takeover under Hardcore Mode and restores on unlock",
          "[live][security][takeover]") {
    MouseTakeoverGuard guard;
    guard.setEnabled(true);
    guard.setThresholdPx(48);
    guard.startWatching();
    REQUIRE(guard.isWatching());

    QSignalSpy takeoverSpy(&guard, &MouseTakeoverGuard::userTookOver);

    // Baseline synthetic move from Nexa: small jitter within threshold must not trigger.
    guard.noteSyntheticMove(QPoint(500, 500), 1000);
    CHECK_FALSE(guard.evaluateSample(QPoint(512, 510), 1050));
    CHECK(takeoverSpy.isEmpty());

    // Normal mode: large physical jump past threshold triggers takeover.
    CHECK(guard.evaluateSample(QPoint(900, 800), 1400));
    REQUIRE(takeoverSpy.size() == 1);
    CHECK(takeoverSpy.at(0).at(0).toPoint() == QPoint(900, 800));
    CHECK(takeoverSpy.at(0).at(1).toDouble() >= 48.0);
    takeoverSpy.clear();

    // Hardcore Mode locked: even huge repeated cursor jumps must NEVER fire userTookOver.
    guard.setHardcoreLocked(true);
    guard.noteSyntheticMove(QPoint(100, 100), 2000);
    CHECK_FALSE(guard.evaluateSample(QPoint(1800, 1000), 2400));
    CHECK_FALSE(guard.evaluateSample(QPoint(20, 20), 2800));
    CHECK_FALSE(guard.evaluateSample(QPoint(1900, 1050), 3200));
    CHECK(takeoverSpy.isEmpty());

    // Unlocking Hardcore Mode restores takeover detection cleanly.
    guard.setHardcoreLocked(false);
    guard.noteSyntheticMove(QPoint(400, 400), 4000);
    CHECK_FALSE(guard.evaluateSample(QPoint(410, 405), 4050));
    CHECK(guard.evaluateSample(QPoint(850, 750), 4500));
    REQUIRE(takeoverSpy.size() == 1);
    CHECK(takeoverSpy.at(0).at(0).toPoint() == QPoint(850, 750));
    CHECK(takeoverSpy.at(0).at(1).toDouble() >= 48.0);

    // Disabling the guard completely suppresses takeover detection even on huge cursor jumps.
    takeoverSpy.clear();
    guard.setEnabled(false);
    CHECK_FALSE(guard.evaluateSample(QPoint(10, 10), 5000));
    CHECK_FALSE(guard.evaluateSample(QPoint(1800, 950), 5500));
    CHECK(takeoverSpy.isEmpty());

    // Stopping guard ends OS cursor polling cleanly.
    guard.stopWatching();
    CHECK_FALSE(guard.isWatching());
}

TEST_CASE("SteeringQueue preserves FIFO order, enforces bounded capacity, and formats unambiguous steering prompts",
          "[live][steering]") {
    SteeringQueue queue;
    CHECK(queue.isEmpty());
    CHECK(queue.size() == 0);
    CHECK(queue.drain().isEmpty());
    CHECK(SteeringQueue::formatForAgent({}).isEmpty());

    SECTION("FIFO order across mixed voice and text sources") {
        queue.push(u"Actually open the second tab"_s, u"live-voice"_s, 1000);
        queue.push(u"Filter by unread messages"_s, u"live-text"_s, 1200);
        queue.push(u"Wait before clicking reply"_s, u"live-voice"_s, 1500);

        CHECK_FALSE(queue.isEmpty());
        REQUIRE(queue.size() == 3);

        const QList<SteeringNote> drained = queue.drain();
        CHECK(queue.isEmpty());
        CHECK(queue.size() == 0);
        REQUIRE(drained.size() == 3);
        CHECK(drained.at(0).text == u"Actually open the second tab"_s);
        CHECK(drained.at(0).source == u"live-voice"_s);
        CHECK(drained.at(0).timestampMs == 1000);
        CHECK(drained.at(1).text == u"Filter by unread messages"_s);
        CHECK(drained.at(1).source == u"live-text"_s);
        CHECK(drained.at(2).text == u"Wait before clicking reply"_s);
        CHECK(drained.at(2).source == u"live-voice"_s);

        const QString formatted = SteeringQueue::formatForAgent(drained);
        CHECK_FALSE(formatted.trimmed().isEmpty());
        const qsizetype pos0 = formatted.indexOf(u"Actually open the second tab"_s);
        const qsizetype pos1 = formatted.indexOf(u"Filter by unread messages"_s);
        const qsizetype pos2 = formatted.indexOf(u"Wait before clicking reply"_s);
        REQUIRE(pos0 >= 0);
        REQUIRE(pos1 > pos0);
        REQUIRE(pos2 > pos1);
    }

    SECTION("Bounded capacity under burst traffic and clean clear()") {
        for (int i = 0; i < 200; ++i) {
            queue.push(u"steer step %1"_s.arg(i), u"live-text"_s, 1000 + i * 10);
        }
        CHECK_FALSE(queue.isEmpty());
        CHECK(queue.size() == SteeringQueue::kMaxNotes);

        const QList<SteeringNote> drained = queue.drain();
        REQUIRE(drained.size() == SteeringQueue::kMaxNotes);
        // Retained items must remain strictly FIFO ordered by timestamp (newest kMaxNotes retained).
        CHECK(drained.first().text == u"steer step %1"_s.arg(200 - SteeringQueue::kMaxNotes));
        CHECK(drained.last().text == u"steer step 199"_s);
        for (qsizetype i = 1; i < drained.size(); ++i) {
            CHECK(drained.at(i).timestampMs > drained.at(i - 1).timestampMs);
        }

        // Blank/whitespace notes are ignored cleanly.
        queue.push(u"   \t\n "_s, u"live-voice"_s, 4500);
        CHECK(queue.isEmpty());

        queue.push(u"temporary note"_s, u"live-voice"_s, 5000);
        CHECK(queue.size() == 1);
        queue.clear();
        CHECK(queue.isEmpty());
        CHECK(queue.size() == 0);
    }
}
