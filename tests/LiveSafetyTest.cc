// core/live/LiveSafety: Smart Live Safeguards classification matrix separating safe supervised
// local GUI navigation from sensitive, destructive, elevated, or external-communication actions.

#include "core/live/LiveSafety.h"

#include "QtStringMakers.h"

#include <QJsonArray>
#include <QJsonObject>

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

ToolSpec makeSpec(const QString &name, bool mutating = true, bool privileged = true, const QString &risk = {}) {
    ToolSpec spec;
    spec.name = name;
    spec.mutating = mutating;
    spec.privileged = privileged;
    spec.risk = risk;
    return spec;
}

} // namespace

TEST_CASE("LiveSafety::isGuiNavigationTool recognizes supervised desktop and browser navigation tools") {
    for (const QString &name : {u"screen_act"_s, u"screen_click"_s, u"screen_type"_s, u"screen_snapshot"_s,
                                u"screen_read"_s, u"screen_wait_for"_s, u"mouse_move"_s, u"mouse_move_abs"_s,
                                u"mouse_click"_s, u"mouse_scroll"_s, u"type_text"_s, u"press_keys"_s,
                                u"take_screenshot"_s, u"open_app"_s, u"overlay_annotate"_s, u"overlay_clear"_s,
                                u"browser_navigate"_s, u"browser_snapshot"_s, u"browser_click"_s, u"browser_type"_s}) {
        INFO(name.toStdString());
        CHECK(LiveSafety::isGuiNavigationTool(name));
    }

    for (const QString &name : {u"run_command"_s, u"run_root_command"_s, u"delete_file"_s, u"write_file"_s,
                                u"send_email"_s, u"android_sms_send"_s, u"android_call"_s, u"browser_file_upload"_s,
                                u"browser_evaluate"_s, u"mcp_gmail_send_message"_s}) {
        INFO(name.toStdString());
        CHECK_FALSE(LiveSafety::isGuiNavigationTool(name));
    }
}

TEST_CASE("LiveSafety allows benign supervised GUI navigation and read-only tools without prompt") {
    const LiveSafetyAssessment act = LiveSafety::classify(
        makeSpec(u"screen_act"_s, true, true, u"controls your pointer"_s),
        QJsonObject{{u"actions"_s, QJsonArray{
                                       QJsonObject{{u"op"_s, u"click"_s}, {u"x"_s, 200}, {u"y"_s, 300}, {u"label"_s, u"Settings"_s}},
                                       QJsonObject{{u"op"_s, u"type"_s}, {u"text"_s, u"Display brightness"_s}},
                                   }}});
    CHECK(act.allowedWithoutPrompt);
    CHECK_FALSE(act.sensitive);

    const LiveSafetyAssessment click = LiveSafety::classify(
        makeSpec(u"browser_click"_s, true, true, u"acts on web pages"_s),
        QJsonObject{{u"element"_s, u"Next page"_s}});
    CHECK(click.allowedWithoutPrompt);
    CHECK_FALSE(click.sensitive);

    // Guide Mode overlay annotations pointing at sensitive buttons do NOT click anything, so stay allowed.
    const LiveSafetyAssessment callout = LiveSafety::classify(
        makeSpec(u"overlay_annotate"_s, false, false),
        QJsonObject{{u"kind"_s, u"callout"_s}, {u"label"_s, u"Click Buy Now here"_s}});
    CHECK(callout.allowedWithoutPrompt);
    CHECK_FALSE(callout.sensitive);

    // Non-false-positive word boundaries ("Display", "Payload", "Replay", "Save").
    for (const QString &benign : {u"Display Settings"_s, u"Payload JSON"_s, u"Replay video"_s, u"Save draft"_s}) {
        INFO(benign.toStdString());
        const LiveSafetyAssessment res = LiveSafety::classify(
            makeSpec(u"screen_click"_s, true, true), QJsonObject{{u"label"_s, benign}});
        CHECK(res.allowedWithoutPrompt);
        CHECK_FALSE(res.sensitive);
    }

    // Safe non-destructive shell command and safe /tmp write.
    CHECK(LiveSafety::classify(makeSpec(u"run_command"_s, true, false),
                               QJsonObject{{u"command"_s, u"git status"_s}})
              .allowedWithoutPrompt);
    CHECK(LiveSafety::classify(makeSpec(u"write_file"_s, true, false),
                               QJsonObject{{u"path"_s, u"/tmp/nexa-scratch.txt"_s}, {u"content"_s, u"ok"_s}})
              .allowedWithoutPrompt);
    CHECK(LiveSafety::classify(makeSpec(u"mcp_github_get_me"_s, false, false), QJsonObject{})
              .allowedWithoutPrompt);
}

TEST_CASE("LiveSafety gates elevated, destructive, file-delete/overwrite, messaging, and MCP write tools") {
    struct Case {
        ToolSpec spec;
        QJsonObject args;
    };

    const QList<Case> cases{
        {makeSpec(u"run_root_command"_s, true, true), QJsonObject{{u"command"_s, u"apt update"_s}}},
        {makeSpec(u"run_command"_s, true, false), QJsonObject{{u"command"_s, u"rm -rf /tmp/old"_s}}},
        {makeSpec(u"run_command"_s, true, false), QJsonObject{{u"command"_s, u"rm notes.txt"_s}}},
        {makeSpec(u"run_command"_s, true, false), QJsonObject{{u"command"_s, u"sudo apt upgrade"_s}}},
        {makeSpec(u"run_command"_s, true, false), QJsonObject{{u"command"_s, u"Remove-Item -Recurse -Force C:\\old"_s}}},
        {makeSpec(u"delete_file"_s, true, true), QJsonObject{{u"path"_s, u"~/notes.txt"_s}}},
        {makeSpec(u"write_file"_s, true, false), QJsonObject{{u"path"_s, u"~/.bashrc"_s}, {u"content"_s, u"export X=1"_s}}},
        {makeSpec(u"write_file"_s, true, false), QJsonObject{{u"path"_s, u"/tmp/../etc/hosts"_s}, {u"content"_s, u"x"_s}}},
        {makeSpec(u"send_email"_s, true, true), QJsonObject{{u"to"_s, u"a@b.com"_s}}},
        {makeSpec(u"android_send_sms"_s, true, true), QJsonObject{{u"to"_s, u"Mom"_s}, {u"message"_s, u"hi"_s}}},
        {makeSpec(u"android_sms_send"_s, true, true), QJsonObject{{u"to"_s, u"Mom"_s}, {u"message"_s, u"hi"_s}}},
        {makeSpec(u"android_call"_s, true, true), QJsonObject{{u"to"_s, u"Mom"_s}}},
        {makeSpec(u"browser_file_upload"_s, true, true), QJsonObject{{u"paths"_s, QJsonArray{u"/home/u/doc.pdf"_s}}}},
        {makeSpec(u"mcp_gmail_send_message"_s, true, true), QJsonObject{{u"to"_s, u"boss@co.com"_s}}},
        {makeSpec(u"mcp_github_create_issue"_s, true, true), QJsonObject{{u"title"_s, u"bug"_s}}},
    };

    for (const Case &c : cases) {
        INFO(c.spec.name.toStdString());
        const LiveSafetyAssessment res = LiveSafety::classify(c.spec, c.args);
        CHECK_FALSE(res.allowedWithoutPrompt);
        CHECK(res.sensitive);
        CHECK_FALSE(res.reason.isEmpty());
    }
}

TEST_CASE("LiveSafety gates screen_act, type_text, and browser_click targeting sensitive keywords or commands") {
    SECTION("browser_click targeting irreversible buttons") {
        for (const QString &label : {u"Send"_s, u"Delete"_s, u"Purchase"_s, u"Buy Now"_s, u"Pay"_s,
                                     u"Submit Order"_s, u"Confirm Transfer"_s}) {
            INFO(label.toStdString());
            QString reason;
            CHECK(LiveSafety::looksSensitiveTextOrAction(u"browser_click"_s, QJsonObject{{u"element"_s, label}}, &reason));
            CHECK_FALSE(reason.isEmpty());
            const LiveSafetyAssessment res =
                LiveSafety::classify(makeSpec(u"browser_click"_s, true, true), QJsonObject{{u"element"_s, label}});
            CHECK_FALSE(res.allowedWithoutPrompt);
            CHECK(res.sensitive);
        }
    }

    SECTION("type_text typing destructive shell commands or sensitive confirmation phrases") {
        const LiveSafetyAssessment rm = LiveSafety::classify(
            makeSpec(u"type_text"_s, true, true), QJsonObject{{u"text"_s, u"rm -rf ~/projects\n"_s}});
        CHECK_FALSE(rm.allowedWithoutPrompt);
        CHECK(rm.sensitive);
        CHECK(rm.reason.contains(u"rm"_s));
    }

    SECTION("screen_act batch containing a sensitive step is blocked as a whole") {
        const QJsonObject args{{u"actions"_s, QJsonArray{
            QJsonObject{{u"op"_s, u"click"_s}, {u"x"_s, 100}, {u"y"_s, 100}},
            QJsonObject{{u"op"_s, u"type"_s}, {u"text"_s, u"rm -rf /var/tmp/x\n"_s}},
        }}};
        const LiveSafetyAssessment res = LiveSafety::classify(makeSpec(u"screen_act"_s, true, true), args);
        CHECK_FALSE(res.allowedWithoutPrompt);
        CHECK(res.sensitive);

        const QJsonObject buyArgs{{u"actions"_s, QJsonArray{
            QJsonObject{{u"op"_s, u"click"_s}, {u"x"_s, 450}, {u"y"_s, 620}, {u"label"_s, u"Buy Now"_s}},
        }}};
        const LiveSafetyAssessment buyRes = LiveSafety::classify(makeSpec(u"screen_act"_s, true, true), buyArgs);
        CHECK_FALSE(buyRes.allowedWithoutPrompt);
        CHECK(buyRes.sensitive);
    }

    SECTION("press_keys catches ctrl+alt+delete") {
        const LiveSafetyAssessment res = LiveSafety::classify(
            makeSpec(u"press_keys"_s, true, true), QJsonObject{{u"keys"_s, u"ctrl+alt+delete"_s}});
        CHECK_FALSE(res.allowedWithoutPrompt);
        CHECK(res.sensitive);
    }
}
