#include "core/intent/IntentRouter.h"
#include "core/intent/MissionIntents.h"
#include "core/intent/PcIntents.h"

#include "QtStringMakers.h"

#include <QHash>
#include <QJsonArray>
#include <QSet>

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

class FakeCatalog : public IAppCatalog {
public:
    double score(const QString &query) const override { return scores.value(query, 0.0); }
    QHash<QString, double> scores{{u"firefox"_s, 1.0}, {u"terminal"_s, 1.0}, {u"text editor"_s, 1.0}};
};

struct Fixture {
    explicit Fixture(QSet<QString> tools = {u"open_app"_s, u"close_app"_s, u"set_volume"_s, u"mute"_s,
                                            u"media_control"_s, u"take_screenshot"_s, u"run_command"_s})
        : available(std::move(tools)), router([this](const QString &tool) { return available.contains(tool); }) {
        router.add(std::make_unique<ControlIntent>());
        router.add(std::make_unique<TaskIntent>());
        router.add(std::make_unique<MediaIntent>());
        router.add(std::make_unique<AudioIntent>());
        router.add(std::make_unique<ScreenIntent>());
        router.add(std::make_unique<AppIntent>(&catalog));
        router.add(std::make_unique<CommandIntent>(&catalog, [](const QString &program) {
            return program == u"ls" || program == u"echo" || program == u"apt" || program == u"df";
        }));
        router.add(std::make_unique<InputIntent>());
    }

    FakeCatalog catalog;
    QSet<QString> available;
    IntentRouter router;
};

QString toolOf(const IntentRouter &router, const QString &text) {
    const std::optional<IntentMatch> match = router.route(text);
    return match ? match->toolName : u"<none>"_s;
}

} // namespace

TEST_CASE("The fast path takes off the name the user chose") {
    CHECK(IntentRouter::prepare(u"hey jarvis, open firefox"_s, u"Jarvis"_s).text == u"open firefox"_s);
    CHECK(IntentRouter::prepare(u"Jarvis, open firefox"_s, u"Jarvis"_s).text == u"open firefox"_s);
    CHECK(IntentRouter::prepare(u"Hey Nexa, could you please open Firefox for me!"_s).text == u"open Firefox"_s);
    Fixture f;
    f.router.setAssistantName(u"Jarvis"_s);
    CHECK(toolOf(f.router, u"hey jarvis, volume 50"_s) == u"set_volume"_s);
}

TEST_CASE("IntentRouter strips wake words, politeness and punctuation") {
    const IntentInput input = IntentRouter::prepare(u"Hey Nexa, could you please open Firefox for me!"_s);
    CHECK(input.normalized == u"open firefox"_s);
    CHECK(input.text == u"open Firefox"_s);
    CHECK(IntentRouter::prepare(u"  OPEN   the   Terminal.  "_s).normalized == u"open the terminal"_s);
}

TEST_CASE("IntentRouter opens and closes known apps without the model") {
    Fixture f;
    const auto open = f.router.route(u"open firefox"_s);
    REQUIRE(open.has_value());
    CHECK(open->toolName == u"open_app"_s);
    CHECK(open->arguments.value(u"name"_s).toString() == u"firefox"_s);
    CHECK(f.router.route(u"Please launch the text editor app"_s)->arguments.value(u"name"_s).toString() == u"text editor"_s);
    CHECK(toolOf(f.router, u"close the terminal"_s) == u"close_app"_s);
    CHECK(toolOf(f.router, u"open youtube.com"_s) == u"<none>"_s);       // unknown app → the model decides
}

TEST_CASE("IntentRouter leaves compound requests to the agent") {
    Fixture f;
    CHECK(toolOf(f.router, u"open a terminal and set volume to 30%"_s) == u"<none>"_s);
    CHECK(toolOf(f.router, u"open firefox, then mute"_s) == u"<none>"_s);
}

TEST_CASE("IntentRouter recognises volume phrases") {
    Fixture f;
    const auto level = [&f](const QString &text) { return f.router.route(text)->arguments.value(u"level"_s).toInt(); };
    const auto change = [&f](const QString &text) { return f.router.route(text)->arguments.value(u"change"_s).toInt(); };
    CHECK(level(u"volume 30"_s) == 30);
    CHECK(level(u"set the volume to 75%"_s) == 75);
    CHECK(level(u"volume at 40 percent"_s) == 40);
    CHECK(level(u"max volume"_s) == 100);
    CHECK(level(u"volume 250"_s) == 100);
    CHECK(change(u"volume up"_s) == 10);
    CHECK(change(u"turn the volume down by 20"_s) == -20);
    CHECK(change(u"turn up the volume"_s) == 10);
    CHECK(change(u"louder"_s) == 10);
    CHECK(change(u"quieter"_s) == -10);
    CHECK(f.router.route(u"mute"_s)->arguments.value(u"muted"_s).toBool());
    CHECK_FALSE(f.router.route(u"unmute the sound"_s)->arguments.value(u"muted"_s).toBool());
}

TEST_CASE("IntentRouter recognises media phrases but not bare chat words") {
    Fixture f;
    const auto action = [&f](const QString &text) {
        const auto match = f.router.route(text);
        return match ? match->arguments.value(u"action"_s).toString() : u"<none>"_s;
    };
    CHECK(action(u"pause"_s) == u"pause"_s);
    CHECK(action(u"play music"_s) == u"play"_s);
    CHECK(action(u"resume"_s) == u"play"_s);
    CHECK(action(u"next song"_s) == u"next"_s);
    CHECK(action(u"skip"_s) == u"next"_s);
    CHECK(action(u"previous track"_s) == u"previous"_s);
    CHECK(action(u"go back a song"_s) == u"previous"_s);
    CHECK(action(u"stop the music"_s) == u"stop"_s);
    CHECK(action(u"next"_s) == u"<none>"_s);
    CHECK(action(u"continue"_s) == u"<none>"_s);
    CHECK(action(u"back"_s) == u"<none>"_s);
}

TEST_CASE("IntentRouter tells stopping the talk, the task and everything apart") {
    Fixture f;
    const auto control = [&f](const QString &text) {
        const auto match = f.router.route(text);
        return match ? match->control : Control::None;
    };
    for (const QString &text : {u"stop everything"_s, u"Nexa, stop all!"_s, u"panic"_s, u"halt"_s, u"stop all tasks"_s}) {
        INFO(text.toStdString());
        const auto match = f.router.route(text);
        REQUIRE(match.has_value());
        CHECK(match->panic);
    }
    for (const QString &text : {u"stop talking"_s, u"Be quiet."_s, u"shut up"_s, u"hush"_s, u"that's enough"_s,
                                u"Nexa, stop speaking"_s}) {
        INFO(text.toStdString());
        CHECK(control(text) == Control::StopSpeaking);
    }
    for (const QString &text : {u"stop"_s, u"Cancel."_s, u"never mind"_s, u"Nexa, stop!"_s, u"cancel that"_s}) {
        INFO(text.toStdString());
        CHECK(control(text) == Control::StopTask);
        CHECK_FALSE(f.router.route(text)->panic);
    }
    CHECK(f.router.route(u"stop the music"_s)->toolName == u"media_control"_s);
}

TEST_CASE("IntentRouter sends screen questions to the model with a screenshot") {
    Fixture f;
    const auto question = f.router.route(u"What's on my screen?"_s);
    REQUIRE(question.has_value());
    CHECK(question->toolName == u"take_screenshot"_s);
    CHECK(question->forwardToAgent);
    CHECK(question->agentPrompt == u"What's on my screen?"_s);
    CHECK(question->textToolName == u"screen_snapshot"_s);     // the words instead, for a model without eyes

    const auto describe = f.router.route(u"take a screenshot"_s);
    REQUIRE(describe.has_value());
    CHECK(describe->forwardToAgent);
    CHECK(describe->agentPrompt == u"Describe what is on my screen."_s);
    CHECK(describe->textToolName == u"screen_snapshot"_s);
    CHECK(toolOf(f.router, u"see this"_s) == u"take_screenshot"_s);
    CHECK(toolOf(f.router, u"I want to see this movie"_s) == u"<none>"_s);
}

TEST_CASE("IntentRouter switches screen sharing on and off by phrase, without a tool") {
    Fixture f;
    for (const QString &phrase : {u"share my screen"_s, u"Share the screen with you"_s, u"start sharing my screen"_s,
                                  u"hey nexa, share screen"_s, u"turn on screen sharing"_s, u"screen share on"_s}) {
        const auto on = f.router.route(phrase);
        REQUIRE(on.has_value());
        CHECK(on->toolName.isEmpty());
        CHECK(on->shareScreen == true);
    }
    for (const QString &phrase : {u"stop sharing my screen"_s, u"unshare the screen"_s, u"turn off screen sharing"_s,
                                  u"stop screen sharing"_s, u"screen sharing off"_s}) {
        const auto off = f.router.route(phrase);
        REQUIRE(off.has_value());
        CHECK(off->shareScreen == false);
    }
    // Ordinary chat about sharing stays with the model.
    for (const QString &phrase : {u"share this file with bob"_s, u"how do I share my screen in zoom"_s,
                                  u"screen sharing is broken"_s, u"share my screen recording tips"_s}) {
        CHECK_FALSE(f.router.route(phrase).has_value());
    }
    // And the one-off question still takes a picture itself, shared or not.
    CHECK(toolOf(f.router, u"what's on my screen"_s) == u"take_screenshot"_s);
}

TEST_CASE("IntentRouter runs real commands verbatim and ignores chat that starts with run") {
    Fixture f;
    const auto ls = f.router.route(u"run ls -la ~/Downloads"_s);
    REQUIRE(ls.has_value());
    CHECK(ls->toolName == u"run_command"_s);
    CHECK(ls->arguments.value(u"command"_s).toString() == u"ls -la ~/Downloads"_s);

    const auto ps = f.router.route(u"run powershell Get-Date"_s);
    REQUIRE(ps.has_value());
    CHECK(ps->toolName == u"run_command"_s);
    CHECK(ps->arguments.value(u"command"_s).toString() == u"Get-Date"_s);
    CHECK(ps->arguments.value(u"shell"_s).toString() == u"powershell"_s);

    const auto cmd = f.router.route(u"run cmd dir /b"_s);
    REQUIRE(cmd.has_value());
    CHECK(cmd->toolName == u"run_command"_s);
    CHECK(cmd->arguments.value(u"command"_s).toString() == u"dir /b"_s);
    CHECK(cmd->arguments.value(u"shell"_s).toString() == u"cmd"_s);

    const auto shell = f.router.route(u"$ echo Hi && ls"_s);  // && is shell syntax, not a compound request
    REQUIRE(shell.has_value());
    CHECK(shell->arguments.value(u"command"_s).toString() == u"echo Hi && ls"_s);

    CHECK(toolOf(f.router, u"run me through the steps"_s) == u"<none>"_s);
    CHECK(toolOf(f.router, u"run firefox"_s) == u"open_app"_s);
}

TEST_CASE("IntentRouter skips matches whose tool is not available") {
    Fixture f;    // the M2 tool set, without the keyboard, pointer and root tools
    CHECK(toolOf(f.router, u"run apt update as root"_s) == u"<none>"_s);
    CHECK(toolOf(f.router, u"type Hello World"_s) == u"<none>"_s);
}

TEST_CASE("Typing, key presses and root commands reach their tools once installed") {
    Fixture f({u"type_text"_s, u"press_keys"_s, u"run_root_command"_s});

    const auto typed = f.router.route(u"type \"Hello, World\""_s);
    REQUIRE(typed.has_value());
    CHECK(typed->toolName == u"type_text"_s);
    CHECK(typed->arguments.value(u"text"_s).toString() == u"Hello, World"_s);
    // Case and punctuation are kept exactly: this is text, not a command.
    const auto sentence = f.router.route(u"type Dear Sam, I'll be late."_s);
    REQUIRE(sentence.has_value());
    CHECK(sentence->arguments.value(u"text"_s).toString() == u"Dear Sam, I'll be late."_s);
    // So are the words the politeness filter would otherwise take for padding: dropping them
    // would change the text without saying so.
    const auto now = f.router.route(u"please type see you now"_s);
    REQUIRE(now.has_value());
    CHECK(now->arguments.value(u"text"_s).toString() == u"see you now"_s);
    const auto thanks = f.router.route(u"type thank you"_s);
    REQUIRE(thanks.has_value());
    CHECK(thanks->arguments.value(u"text"_s).toString() == u"thank you"_s);

    // press_keys takes the chord as one string, the way its schema asks for it.
    const auto keys = f.router.route(u"press ctrl+alt+t"_s);
    REQUIRE(keys.has_value());
    CHECK(keys->toolName == u"press_keys"_s);
    CHECK(keys->arguments.value(u"keys"_s).toString() == u"ctrl+alt+t"_s);
    const auto spaced = f.router.route(u"hit ctrl shift t"_s);
    REQUIRE(spaced.has_value());
    CHECK(spaced->arguments.value(u"keys"_s).toString() == u"ctrl+shift+t"_s);
    const auto single = f.router.route(u"press enter"_s);
    REQUIRE(single.has_value());
    CHECK(single->arguments.value(u"keys"_s).toString() == u"enter"_s);

    const auto root = f.router.route(u"run apt update as root"_s);
    REQUIRE(root.has_value());
    CHECK(root->toolName == u"run_root_command"_s);
    CHECK(root->arguments.value(u"command"_s).toString() == u"apt update"_s);

    const auto admin = f.router.route(u"run apt update as administrator"_s);
    REQUIRE(admin.has_value());
    CHECK(admin->toolName == u"run_root_command"_s);
    CHECK(admin->arguments.value(u"command"_s).toString() == u"apt update"_s);
}

TEST_CASE("The word type only starts typing when it means typing") {
    Fixture f({u"type_text"_s, u"press_keys"_s});
    // A noun phrase, not an instruction — these must reach the model instead.
    CHECK(toolOf(f.router, u"type of file is this"_s) == u"<none>"_s);
    CHECK(toolOf(f.router, u"type of error you saw"_s) == u"<none>"_s);
    CHECK(toolOf(f.router, u"types of compression"_s) == u"<none>"_s);
    // But a real instruction still works, even one that starts with a different word.
    CHECK(toolOf(f.router, u"type offer accepted"_s) == u"type_text"_s);
    CHECK(toolOf(f.router, u"type out my address"_s) == u"type_text"_s);
}

TEST_CASE("Tasks are paused, resumed, stopped, approved and asked about by voice") {
    Fixture f;
    const auto routed = [&f](const QString &text) { return f.router.route(text); };
    const auto pause2 = routed(u"pause task two"_s);
    REQUIRE(pause2);
    CHECK(pause2->control == Control::PauseTask);
    CHECK(pause2->target == u"2"_s);
    CHECK(routed(u"Pause the browser task"_s)->target == u"browser"_s);
    CHECK(routed(u"resume the code agent"_s)->control == Control::ResumeTask);
    CHECK(routed(u"resume the code agent"_s)->target == u"code"_s);
    CHECK(routed(u"stop browser 01"_s)->control == Control::StopTask);
    CHECK(routed(u"stop browser 01"_s)->target == u"browser 01"_s);
    CHECK(routed(u"cancel task 3"_s)->target == u"3"_s);
    CHECK(routed(u"pause all tasks"_s)->control == Control::PauseAll);
    CHECK(routed(u"resume everything"_s)->control == Control::ResumeAll);
    for (const QString &text : {u"approve"_s, u"Yes, do it"_s, u"go ahead"_s, u"allow it"_s, u"yes"_s}) {
        INFO(text.toStdString());
        CHECK(routed(text)->control == Control::Approve);
    }
    for (const QString &text : {u"deny"_s, u"No, don't"_s, u"don't do it"_s, u"no"_s}) {
        INFO(text.toStdString());
        CHECK(routed(text)->control == Control::Deny);
    }
    for (const QString &text : {u"what are you doing?"_s, u"status"_s, u"how are my tasks going"_s, u"what's running"_s}) {
        INFO(text.toStdString());
        CHECK(routed(text)->control == Control::Status);
    }
    const auto add = routed(u"add a task: write unit tests and run them"_s);
    REQUIRE(add);
    CHECK(add->control == Control::AddTask);
    CHECK(add->target == u"write unit tests and run them"_s);
    for (const QString &text : {u"that's all"_s, u"thats all"_s, u"that is all"_s, u"okay, that's all"_s,
                                u"that's all for now"_s, u"thank you, that's all"_s, u"go to sleep"_s}) {
        INFO(text.toStdString());
        const auto match = routed(text);
        REQUIRE(match);
        CHECK(match->control == Control::EndConversation);
    }

    // Ordinary talk is not a command.
    for (const QString &text : {u"pause the video"_s, u"no problem, thanks"_s, u"yes I know the answer is four"_s,
                                u"what are you doing tomorrow in Lahore"_s, u"add salt to the task list on my phone app"_s,
                                u"stop the music"_s, u"that's all I remember"_s}) {
        INFO(text.toStdString());
        const auto match = routed(text);
        CHECK((!match || match->control == Control::None));
    }
}

TEST_CASE("Hardcore mode is switched on and the laptop unlocked by voice, and nothing else unlocks it") {
    Fixture f;
    const auto routed = [&f](const QString &text) { return f.router.route(text); };
    for (const QString &text : {u"unlock"_s, u"Nexa, unlock"_s, u"unlock the laptop"_s, u"unlock my keyboard and mouse"_s,
                                u"unlock the PC"_s, u"give me my keyboard back"_s, u"give me back my mouse"_s,
                                u"hardcore off"_s, u"turn off hardcore mode"_s, u"stop hardcore mode"_s,
                                u"end hardcore"_s, u"exit hardcore mode"_s}) {
        INFO(text.toStdString());
        const auto match = routed(text);
        REQUIRE(match);
        CHECK(match->control == Control::Unlock);
    }
    for (const QString &text : {u"hardcore on"_s, u"turn on hardcore mode"_s, u"hardcore mode"_s,
                                u"switch on hardcore"_s}) {
        INFO(text.toStdString());
        const auto match = routed(text);
        REQUIRE(match);
        CHECK(match->control == Control::HardcoreOn);
    }
    for (const QString &text : {u"unlock my phone"_s, u"unlock the door"_s, u"how do I unlock a pdf"_s,
                                u"what is hardcore mode in minecraft"_s, u"unlock the phone and open youtube"_s}) {
        INFO(text.toStdString());
        const auto match = routed(text);
        CHECK((!match || (match->control != Control::Unlock && match->control != Control::HardcoreOn)));
    }
}

TEST_CASE("IntentRouter matches glued verb+app names without false positives on English words") {
    Fixture f;
    f.catalog.scores.insert(u"chrome"_s, 1.0);
    f.catalog.scores.insert(u"ly"_s, 0.5);       // below 0.90 glued threshold

    const auto openChrome = f.router.route(u"openchrome"_s);
    REQUIRE(openChrome.has_value());
    CHECK(openChrome->toolName == u"open_app"_s);
    CHECK(openChrome->arguments.value(u"name"_s).toString() == u"chrome"_s);

    const auto launchFirefox = f.router.route(u"launchfirefox"_s);
    REQUIRE(launchFirefox.has_value());
    CHECK(launchFirefox->toolName == u"open_app"_s);
    CHECK(launchFirefox->arguments.value(u"name"_s).toString() == u"firefox"_s);

    const auto closeChrome = f.router.route(u"closechrome"_s);
    REQUIRE(closeChrome.has_value());
    CHECK(closeChrome->toolName == u"close_app"_s);
    CHECK(closeChrome->arguments.value(u"name"_s).toString() == u"chrome"_s);

    // Ordinary words never match glued app intents.
    CHECK(toolOf(f.router, u"openly"_s) == u"<none>"_s);
    CHECK(toolOf(f.router, u"startup"_s) == u"<none>"_s);
    CHECK(toolOf(f.router, u"closely"_s) == u"<none>"_s);
}

TEST_CASE("IntentRouter::routeCompound chains safe fast-path steps and preserves agent tails") {
    Fixture f;
    f.catalog.scores.insert(u"chrome"_s, 1.0);

    // route() still returns nullopt for compound requests (existing contract).
    CHECK_FALSE(f.router.route(u"openchrome and check assaignments"_s).has_value());
    CHECK_FALSE(f.router.route(u"open firefox and set volume to 30"_s).has_value());

    // Prefix-to-agent: "openchrome and check assaignments"
    const auto web = f.router.routeCompound(u"openchrome and check assaignments"_s);
    REQUIRE(web.has_value());
    REQUIRE(web->steps.size() == 1);
    CHECK(web->steps.first().toolName == u"open_app"_s);
    CHECK(web->steps.first().arguments.value(u"name"_s).toString() == u"chrome"_s);
    CHECK(web->agentTail == u"check assaignments"_s);

    // Pure multi-step fast-path (no agent tail).
    const auto pure = f.router.routeCompound(u"open firefox and set volume to 30, then mute"_s);
    REQUIRE(pure.has_value());
    REQUIRE(pure->steps.size() == 3);
    CHECK(pure->steps.at(0).toolName == u"open_app"_s);
    CHECK(pure->steps.at(1).toolName == u"set_volume"_s);
    CHECK(pure->steps.at(1).arguments.value(u"level"_s).toInt() == 30);
    CHECK(pure->steps.at(2).toolName == u"mute"_s);
    CHECK(pure->agentTail.isEmpty());

    // Non-chainable tools (run_command) are never pre-chained.
    CHECK_FALSE(f.router.routeCompound(u"run ls and open firefox"_s).has_value());
}

TEST_CASE("IntentRouter recognises Nexa Live mode control phrases without swallowing ordinary chat") {
    Fixture f;
    const auto routed = [&f](const QString &text) { return f.router.route(text); };

    for (const QString &text : {u"live mode"_s, u"start live mode"_s, u"open live mode"_s, u"enter live mode"_s,
                                u"Hey Nexa, start live mode please"_s, u"turn on live mode"_s}) {
        INFO(text.toStdString());
        const auto match = routed(text);
        REQUIRE(match.has_value());
        CHECK(match->control == Control::LiveModeOn);
    }
    for (const QString &text : {u"exit live mode"_s, u"stop live mode"_s, u"close live mode"_s, u"live mode off"_s}) {
        INFO(text.toStdString());
        const auto match = routed(text);
        REQUIRE(match.has_value());
        CHECK(match->control == Control::LiveModeOff);
    }
    for (const QString &text : {u"guide mode"_s, u"show me mode"_s, u"switch to guide mode"_s}) {
        INFO(text.toStdString());
        const auto match = routed(text);
        REQUIRE(match.has_value());
        CHECK(match->control == Control::LiveGuideMode);
    }
    for (const QString &text : {u"act mode"_s, u"switch to act mode"_s}) {
        INFO(text.toStdString());
        const auto match = routed(text);
        REQUIRE(match.has_value());
        CHECK(match->control == Control::LiveActMode);
        CHECK(match->target.isEmpty());
    }
    for (const QString &text : {u"do it for me"_s, u"Nexa, do it for me!"_s, u"please do it for me"_s}) {
        INFO(text.toStdString());
        const auto match = routed(text);
        REQUIRE(match.has_value());
        CHECK(match->control == Control::LiveActMode);
        CHECK(match->target == u"act-guided"_s);
    }
    // Bare "do it" remains Approve for TaskIntent.
    REQUIRE(routed(u"do it"_s).has_value());
    CHECK(routed(u"do it"_s)->control == Control::Approve);

    // Ordinary chat must never be swallowed.
    for (const QString &text : {u"what is live mode"_s, u"how do I use guide mode"_s, u"show me how to fix cmake"_s,
                                u"can you do it for me tomorrow"_s, u"explain act mode in detail"_s}) {
        INFO(text.toStdString());
        const auto match = routed(text);
        CHECK((!match || match->control == Control::None));
    }
}
