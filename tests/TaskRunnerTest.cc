// core/mission/TaskRunner: one task's run — the fast path's tool, the model after it, and what it measures.

#include "core/audit/AuditLog.h"
#include "core/mission/TaskRunner.h"
#include "core/policy/PolicyEngine.h"
#include "core/tools/FunctionTool.h"
#include "core/tools/ToolExecutor.h"
#include "core/tools/ToolRegistry.h"

#include "QtStringMakers.h"
#include "ScriptedProvider.h"

#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;
using Reply = test::ScriptedProvider::Reply;

namespace {

constexpr int kWaitMs = 5'000;

struct Rig {
    Rig() : audit(dir.filePath(u"audit.jsonl"_s)), executor(&registry, &policy, &audit), runner(7, u"voice"_s, &executor, &registry) {
        registry.add(FunctionTool::sync(ToolSpec{u"echo"_s, u"Echo"_s, {}}, [](const QJsonObject &) -> Result<ToolResult> {
            return ToolResult{u"echoed\nsecond line"_s, std::nullopt};
        }));
        provider = std::make_shared<test::ScriptedProvider>();
        runner.setProvider(provider, u"m"_s);
        QObject::connect(&runner, &TaskRunner::finished, [this](FinishReason reason, bool) { finished = reason; });
        QObject::connect(&runner, &TaskRunner::failed, [this](const Error &e) { error = e; });
    }
    bool waitDone() { return QTest::qWaitFor([this] { return finished.has_value() || error.has_value(); }, kWaitMs); }

    QTemporaryDir dir;
    ToolRegistry registry;
    PolicyEngine policy;
    AuditLog audit;
    ToolExecutor executor;
    TaskRunner runner;
    std::shared_ptr<test::ScriptedProvider> provider;
    std::optional<FinishReason> finished;
    std::optional<Error> error;
};

} // namespace

TEST_CASE("A spoken request is marked for the model, and the first word's time and the pace are measured") {
    Rig rig;
    rig.provider->script = {Reply{u" and the rest of the answer"_s, {}, {}, {u"First words"_s, u" keep coming"_s}}};
    QSignalSpy metrics(&rig.runner, &TaskRunner::metricsChanged);
    rig.runner.start(u"system"_s, u"what time is it"_s);
    REQUIRE(rig.waitDone());
    CHECK(rig.finished == FinishReason::Stop);
    CHECK(rig.provider->requests.first().messages.last().text == u"[voice] what time is it"_s);
    const TaskRunner::Metrics measured = rig.runner.metrics();
    CHECK(measured.firstTokenMs >= 0);
    CHECK(measured.tokensPerSecond > 0);
    CHECK(measured.steps == 1);
    CHECK(metrics.size() >= 1);
}

TEST_CASE("The fast path's tool answers, with its output shown, and the conversation keeps it") {
    Rig rig;
    QSignalSpy deltas(&rig.runner, &TaskRunner::textDelta);
    QSignalSpy route(&rig.runner, &TaskRunner::route);
    rig.runner.startFastPath(u"system"_s, u"echo it"_s, IntentMatch{.toolName = u"echo"_s});
    REQUIRE(rig.waitDone());
    CHECK(route.at(0).at(0).toString() == u"fast"_s);
    REQUIRE(deltas.size() == 1);
    CHECK(deltas.at(0).at(0).toString().contains(u"second line"_s));
    CHECK(rig.runner.conversation().messages().last().text == u"echoed\nsecond line"_s);
    CHECK(rig.provider->requests.isEmpty());
}

TEST_CASE("A fast path that misses hands the request to the model") {
    Rig rig;
    rig.provider->script = {Reply{u"I will do it another way"_s, {}, {}}};
    rig.runner.startFastPath(u"system"_s, u"open frobnicator"_s, IntentMatch{.toolName = u"no_such_tool"_s});
    REQUIRE(rig.waitDone());
    CHECK(rig.finished == FinishReason::Stop);
    REQUIRE(rig.provider->requests.size() == 1);
    CHECK(rig.provider->requests.first().messages.last().text == u"[voice] open frobnicator"_s);
}

TEST_CASE("A runner gives its provider up only while idle") {
    Rig rig;
    rig.runner.start(u"system"_s, u"hang"_s);          // empty script: the stream hangs
    CHECK(rig.runner.releaseProvider() == nullptr);
    rig.runner.stop();
    CHECK(rig.finished == FinishReason::Cancelled);
    CHECK(rig.runner.releaseProvider() != nullptr);
    CHECK_FALSE(rig.runner.hasProvider());
}

TEST_CASE("A model that takes no images gets the text twin of a picture tool on the fast path") {
    Rig rig;
    rig.registry.add(FunctionTool::sync(ToolSpec{u"picture"_s, u"A picture"_s, {}, false}, [](const QJsonObject &) -> Result<ToolResult> {
        return ToolResult{u"a picture"_s, ImageAttachment{"JPEG", u"image/jpeg"_s}};
    }));
    rig.registry.add(FunctionTool::sync(ToolSpec{u"words"_s, u"The words"_s, {}, false}, [](const QJsonObject &) -> Result<ToolResult> {
        return ToolResult{u"the window in words"_s, std::nullopt};
    }));
    rig.provider->script = {Reply{u"Described."_s, {}, {}}};
    IntentMatch match{.toolName = u"picture"_s, .forwardToAgent = true, .agentPrompt = u"what is on my screen?"_s,
                      .textToolName = u"words"_s};
    QStringList ran;
    QObject::connect(&rig.runner, &TaskRunner::toolFinished, [&ran](const QString &tool, bool, const QString &, qint64) { ran.append(tool); });
    SECTION("a model without eyes reads the words") {
        rig.provider->images = false;
        rig.runner.startFastPath(u"system"_s, u"what is on my screen?"_s, match);
        REQUIRE(rig.waitDone());
        CHECK(ran == QStringList{u"words"_s});
        REQUIRE(rig.provider->requests.size() == 1);
        const ChatMessage &asked = rig.provider->requests.first().messages.last();
        CHECK(asked.text.contains(u"the window in words"_s));
        CHECK(asked.images.isEmpty());
    }
    SECTION("a model that sees gets the picture") {
        rig.provider->images = true;
        rig.runner.startFastPath(u"system"_s, u"what is on my screen?"_s, match);
        REQUIRE(rig.waitDone());
        CHECK(ran == QStringList{u"picture"_s});
        REQUIRE(rig.provider->requests.size() == 1);
        CHECK(rig.provider->requests.first().messages.last().images.size() == 1);
    }
    SECTION("the provider's own word on vision when it does not know the model") {
        rig.provider->images = std::nullopt;
        rig.provider->vision = false;
        rig.runner.startFastPath(u"system"_s, u"what is on my screen?"_s, match);
        REQUIRE(rig.waitDone());
        CHECK(ran == QStringList{u"words"_s});
    }
    SECTION("no text twin registered: the picture, as before") {
        rig.provider->images = false;
        rig.registry.remove(u"words"_s);
        rig.runner.startFastPath(u"system"_s, u"what is on my screen?"_s, match);
        REQUIRE(rig.waitDone());
        CHECK(ran == QStringList{u"picture"_s});
    }
}

TEST_CASE("TaskRunner::startPipeline runs pure multi-step fast paths without calling the model or building systemPrompt") {
    Rig rig;
    QStringList order;
    rig.registry.add(FunctionTool::sync(ToolSpec{u"step_a"_s, u"A"_s, {}}, [&order](const QJsonObject &) -> Result<ToolResult> {
        order.append(u"step_a"_s);
        return ToolResult{u"A ok"_s, std::nullopt};
    }));
    rig.registry.add(FunctionTool::sync(ToolSpec{u"step_b"_s, u"B"_s, {}}, [&order](const QJsonObject &) -> Result<ToolResult> {
        order.append(u"step_b"_s);
        return ToolResult{u"B ok"_s, std::nullopt};
    }));

    int promptBuilds = 0;
    rig.runner.startPipeline(
        [&promptBuilds] {
            ++promptBuilds;
            return u"system"_s;
        },
        u"do a and b"_s,
        {PipelineStep{.primary = IntentMatch{.toolName = u"step_a"_s}},
         PipelineStep{.primary = IntentMatch{.toolName = u"step_b"_s}}},
        {});
    REQUIRE(rig.waitDone());
    CHECK(rig.finished == FinishReason::Stop);
    CHECK(order == QStringList{u"step_a"_s, u"step_b"_s});
    CHECK(rig.provider->requests.isEmpty());
    CHECK(rig.provider->warmUpCalls == 0);
    CHECK(promptBuilds == 0);
}

TEST_CASE("TaskRunner::startPipeline warms provider in parallel, supports fallback, and builds systemPrompt after pre-steps") {
    Rig rig;
    QStringList events;
    bool browserConnected = false;

    rig.registry.add(std::make_unique<FunctionTool>(
        ToolSpec{u"browser_snapshot"_s, u"Snap"_s, {}, false},
        [&](const QJsonObject &, ITool::Done done) {
            // Provider warmUp() must have already been invoked before pre-step completes.
            CHECK(rig.provider->warmUpCalls == 1);
            events.append(u"browser_snapshot"_s);
            browserConnected = true;
            done(ToolResult{u"Page: Google Classroom — Assignment 1 due tomorrow"_s, std::nullopt});
        }));
    rig.registry.add(FunctionTool::sync(ToolSpec{u"fail_primary"_s, u"Fail"_s, {}},
                                        [&](const QJsonObject &) -> Result<ToolResult> {
                                            events.append(u"fail_primary"_s);
                                            return Error{ErrorCode::Io, u"Extension denied"_s};
                                        }));
    rig.registry.add(FunctionTool::sync(ToolSpec{u"fallback_open"_s, u"Fallback"_s, {}},
                                        [&](const QJsonObject &) -> Result<ToolResult> {
                                            events.append(u"fallback_open"_s);
                                            return ToolResult{u"Opened Chrome"_s, std::nullopt};
                                        }));

    SECTION("prefix-to-agent hands snapshot to model and evaluates systemPrompt post-step") {
        rig.provider->script = {Reply{u"You have Assignment 1 due tomorrow."_s, {}, {}}};
        bool promptSawConnected = false;
        rig.runner.startPipeline(
            [&] {
                promptSawConnected = browserConnected;
                return u"system-connected"_s;
            },
            u"openchrome and check assaignments"_s,
            {PipelineStep{.primary = IntentMatch{.toolName = u"browser_snapshot"_s}}},
            u"check assaignments"_s);
        REQUIRE(rig.waitDone());
        CHECK(rig.finished == FinishReason::Stop);
        CHECK(promptSawConnected);
        REQUIRE(rig.provider->requests.size() == 1);
        CHECK(rig.provider->requests.first().messages.first().role == Role::System);
        CHECK(rig.provider->requests.first().messages.first().text == u"system-connected"_s);
        CHECK(rig.provider->requests.first().messages.last().text.contains(u"Assignment 1 due tomorrow"_s));
    }

    SECTION("primary failure runs step fallback before handing off to agent") {
        rig.provider->script = {Reply{u"Opened Chrome directly."_s, {}, {}}};
        rig.runner.startPipeline(
            [] { return u"system"_s; },
            u"openchrome and check assaignments"_s,
            {PipelineStep{.primary = IntentMatch{.toolName = u"fail_primary"_s},
                          .fallback = IntentMatch{.toolName = u"fallback_open"_s}}},
            u"check assaignments"_s);
        REQUIRE(rig.waitDone());
        CHECK(rig.finished == FinishReason::Stop);
        CHECK(events == QStringList{u"fail_primary"_s, u"fallback_open"_s});
        REQUIRE(rig.provider->requests.size() == 1);
        CHECK(rig.provider->requests.first().messages.last().text.contains(u"Opened Chrome"_s));
    }
}
