// Assistant 2.0 — Pillar 1 verification suite:
// 1. Parallel read-only tool batching vs serialized mutating tools in Agent
// 2. delegate_parallel multi-agent fan-out & task_checklist live progress in MissionControl
// 3. Deterministic conversation context compaction with prefix hysteresis
// 4. Native C++ file & coding tools (read_file line ranges, edit_file atomic hunks, search_files, grep_files)
//    + workspace roots & ~/.ssh, ~/.gnupg, .env secret protection
// 5. Safe-Unattended Policy for scheduled/proactive runs

#include "app/TaskTranscriptDrawer.h"
#include "core/agent/Agent.h"
#include "core/agent/Conversation.h"
#include "core/audit/AuditLog.h"
#include "core/mission/DelegateTool.h"
#include "core/mission/MissionControl.h"
#include "core/policy/PolicyEngine.h"
#include "core/tools/FunctionTool.h"
#include "core/tools/ToolExecutor.h"
#include "core/tools/ToolRegistry.h"
#include "system/SystemTools.h"
#include "system/files/FileAccess.h"

#include "MissionRig.h"
#include "QtStringMakers.h"
#include "ScriptedProvider.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

constexpr int kWaitMs = 5'000;

ToolCall makeCall(const QString &id, const QString &name, const QJsonObject &args) {
    return ToolCall{id, name, QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact))};
}

Result<ToolResult> execToolSync(ToolExecutor &executor, const QString &name, const QJsonObject &args,
                                const QString &source = u"gui"_s) {
    std::optional<Result<ToolResult>> out;
    executor.execute(name, args, source, [&out](Result<ToolResult> r) { out = std::move(r); });
    REQUIRE(QTest::qWaitFor([&out] { return out.has_value(); }, kWaitMs));
    return std::move(*out);
}

} // namespace

TEST_CASE("Agent runs consecutive read-only tools in parallel and preserves result order", "[pillar1][agent]") {
    QTemporaryDir auditDir;
    AuditLog audit(auditDir.filePath(u"audit.jsonl"_s));
    ToolRegistry registry;
    PolicyEngine policy;
    ToolExecutor executor(&registry, &policy, &audit);
    Agent agent(&executor, &registry);

    QHash<QString, ITool::Done> inFlightRead;
    QStringList startLog;

    ToolSpec readSpec{u"async_read"_s, u"Async read"_s,
                      schema::object({{u"key"_s, schema::string(u"Key"_s)}}, {u"key"_s}),
                      /*mutating=*/false};
    registry.add(std::make_unique<FunctionTool>(
        readSpec,
        [&inFlightRead, &startLog](const QJsonObject &args, ITool::Done done) {
            const QString key = args.value(u"key"_s).toString();
            startLog.append(u"read:"_s + key);
            inFlightRead.insert(key, std::move(done));
        },
        [&inFlightRead] {
            auto copy = std::exchange(inFlightRead, {});
            for (auto &fn : copy) fn(Error{ErrorCode::Cancelled, u"Cancelled"_s});
        }));

    ITool::Done inFlightWrite;
    ToolSpec writeSpec{u"async_write"_s, u"Async write"_s,
                       schema::object({{u"val"_s, schema::string(u"Val"_s)}}, {u"val"_s}),
                       /*mutating=*/true};
    registry.add(std::make_unique<FunctionTool>(
        writeSpec,
        [&inFlightWrite, &startLog](const QJsonObject &args, ITool::Done done) {
            startLog.append(u"write:"_s + args.value(u"val"_s).toString());
            inFlightWrite = std::move(done);
        },
        [&inFlightWrite] {
            if (inFlightWrite) std::exchange(inFlightWrite, nullptr)(Error{ErrorCode::Cancelled, u"Cancelled"_s});
        }));

    test::ScriptedProvider provider;
    // Turn 1 requests: [read A, read B, read C, write W, read D, read E]
    provider.script = {
        {u""_s,
         {
             makeCall(u"c0"_s, u"async_read"_s, QJsonObject{{u"key"_s, u"A"_s}}),
             makeCall(u"c1"_s, u"async_read"_s, QJsonObject{{u"key"_s, u"B"_s}}),
             makeCall(u"c2"_s, u"async_read"_s, QJsonObject{{u"key"_s, u"C"_s}}),
             makeCall(u"c3"_s, u"async_write"_s, QJsonObject{{u"val"_s, u"W"_s}}),
             makeCall(u"c4"_s, u"async_read"_s, QJsonObject{{u"key"_s, u"D"_s}}),
             makeCall(u"c5"_s, u"async_read"_s, QJsonObject{{u"key"_s, u"E"_s}}),
         },
         {}},
        {u"All six completed."_s, {}, {}},
    };

    Conversation conv(u"sys"_s);
    conv.addUser(u"inspect and update"_s);
    std::optional<FinishReason> finish;
    QObject::connect(&agent, &Agent::finished, [&finish](FinishReason r) { finish = r; });

    agent.run(&provider, &conv, u"m"_s, u"gui"_s);

    // 1. All 3 leading read-only calls must launch concurrently, while mutating write W has NOT started yet!
    REQUIRE(QTest::qWaitFor([&inFlightRead] { return inFlightRead.size() == 3; }, kWaitMs));
    CHECK(startLog == QStringList{u"read:A"_s, u"read:B"_s, u"read:C"_s});
    CHECK_FALSE(inFlightWrite);

    // Complete out of order: C -> A -> B
    inFlightRead.take(u"C"_s)(ToolResult{u"res-C"_s, std::nullopt});
    CHECK_FALSE(inFlightWrite);
    inFlightRead.take(u"A"_s)(ToolResult{u"res-A"_s, std::nullopt});
    CHECK_FALSE(inFlightWrite);
    inFlightRead.take(u"B"_s)(ToolResult{u"res-B"_s, std::nullopt});

    // 2. Now the mutating write W runs serialized alone (reads D and E have NOT started yet).
    REQUIRE(QTest::qWaitFor([&inFlightWrite] { return bool(inFlightWrite); }, kWaitMs));
    CHECK(startLog == QStringList{u"read:A"_s, u"read:B"_s, u"read:C"_s, u"write:W"_s});
    CHECK(inFlightRead.isEmpty());

    std::exchange(inFlightWrite, nullptr)(ToolResult{u"res-W"_s, std::nullopt});

    // 3. Trailing read-only calls D and E launch in parallel!
    REQUIRE(QTest::qWaitFor([&inFlightRead] { return inFlightRead.size() == 2; }, kWaitMs));
    inFlightRead.take(u"E"_s)(ToolResult{u"res-E"_s, std::nullopt});
    inFlightRead.take(u"D"_s)(ToolResult{u"res-D"_s, std::nullopt});

    REQUIRE(QTest::qWaitFor([&finish] { return finish.has_value(); }, kWaitMs));
    CHECK(*finish == FinishReason::Stop);

    // Verify exact 0..5 ordering in Conversation despite out-of-order completions.
    const QList<ChatMessage> &msgs = conv.messages();
    REQUIRE(msgs.size() == 9); // user + assistant(6 calls) + 6 tool results + final assistant
    CHECK(msgs[2].toolCallId == u"c0"_s);
    CHECK(msgs[2].text == u"res-A"_s);
    CHECK(msgs[3].toolCallId == u"c1"_s);
    CHECK(msgs[3].text == u"res-B"_s);
    CHECK(msgs[4].toolCallId == u"c2"_s);
    CHECK(msgs[4].text == u"res-C"_s);
    CHECK(msgs[5].toolCallId == u"c3"_s);
    CHECK(msgs[5].text == u"res-W"_s);
    CHECK(msgs[6].toolCallId == u"c4"_s);
    CHECK(msgs[6].text == u"res-D"_s);
    CHECK(msgs[7].toolCallId == u"c5"_s);
    CHECK(msgs[7].text == u"res-E"_s);
    CHECK(msgs[8].text == u"All six completed."_s);
}

TEST_CASE("Agent cancel mid-parallel-batch closes every open tool call cleanly", "[pillar1][agent]") {
    QTemporaryDir auditDir;
    AuditLog audit(auditDir.filePath(u"audit.jsonl"_s));
    ToolRegistry registry;
    PolicyEngine policy;
    ToolExecutor executor(&registry, &policy, &audit);
    Agent agent(&executor, &registry);

    QHash<QString, ITool::Done> inFlight;
    ToolSpec readSpec{u"async_read"_s, u"Async read"_s,
                      schema::object({{u"key"_s, schema::string(u"Key"_s)}}, {u"key"_s}), false};
    registry.add(std::make_unique<FunctionTool>(
        readSpec,
        [&inFlight](const QJsonObject &args, ITool::Done done) {
            inFlight.insert(args.value(u"key"_s).toString(), std::move(done));
        },
        [&inFlight] {
            auto copy = std::exchange(inFlight, {});
            for (auto &fn : copy) fn(Error{ErrorCode::Cancelled, u"Cancelled"_s});
        }));

    test::ScriptedProvider provider;
    provider.script = {{u""_s,
                        {
                            makeCall(u"c0"_s, u"async_read"_s, QJsonObject{{u"key"_s, u"A"_s}}),
                            makeCall(u"c1"_s, u"async_read"_s, QJsonObject{{u"key"_s, u"B"_s}}),
                        },
                        {}}};

    Conversation conv(u"sys"_s);
    conv.addUser(u"read both"_s);
    std::optional<FinishReason> finish;
    QObject::connect(&agent, &Agent::finished, [&finish](FinishReason r) { finish = r; });

    agent.run(&provider, &conv, u"m"_s, u"gui"_s);
    REQUIRE(QTest::qWaitFor([&inFlight] { return inFlight.size() == 2; }, kWaitMs));

    // Finish B first, leave A running, then cancel!
    inFlight.take(u"B"_s)(ToolResult{u"res-B"_s, std::nullopt});
    agent.cancel(u"Paused by user."_s);

    REQUIRE(QTest::qWaitFor([&finish] { return finish.has_value(); }, kWaitMs));
    CHECK(*finish == FinishReason::Cancelled);

    // Both c0 and c1 must have tool result entries so the next turn is valid.
    const QList<ChatMessage> &msgs = conv.messages();
    REQUIRE(msgs.size() == 4);
    CHECK(msgs[2].role == Role::Tool);
    CHECK(msgs[2].toolCallId == u"c0"_s);
    CHECK(msgs[3].role == Role::Tool);
    CHECK(msgs[3].toolCallId == u"c1"_s);
}

TEST_CASE("delegate_parallel fans out sub-agents across Mission Control slots and aggregates results",
          "[pillar1][mission]") {
    test::Board board(3);
    const QJsonObject fanOutArgs{
        {u"tasks"_s,
         QJsonArray{
             QJsonObject{{u"role"_s, u"code"_s}, {u"task"_s, u"audit core/"_s}},
             QJsonObject{{u"role"_s, u"web"_s}, {u"task"_s, u"check docs"_s}},
             QJsonObject{{u"role"_s, u"general"_s}, {u"task"_s, u"summarize notes"_s}},
         }}};

    // Lead provider script (turn 1 calls delegate_parallel, turn 2 summarizes aggregated output).
    // Plus 3 child provider scripts.
    board.env.scripts = {
        {test::Reply{{}, {makeCall(u"dp1"_s, u"delegate_parallel"_s, fanOutArgs)}, {}},
         test::Reply{u"Combined synthesis ready."_s, {}, {}}},
        {test::Reply{u"Core audit clean."_s, {}, {}}},
        {test::Reply{u"Docs verified."_s, {}, {}}},
        {test::Reply{u"Notes summarized."_s, {}, {}}},
    };

    const TaskId lead = board.ask(u"Run parallel architecture check"_s);
    REQUIRE(board.waitFor(lead, TaskState::Done));
    CHECK(board.mission->transcript(lead)->lastReply() == u"Combined synthesis ready."_s);

    // Verify all 3 sub-tasks ran at depth 1 with delegate_parallel hidden from them, and their answers were aggregated in order.
    REQUIRE(board.env.providers.size() == 4);
    for (int i = 1; i <= 3; ++i) {
        const QList<ToolSpec> &childOffered = board.env.providers.at(i)->requests.first().tools;
        const bool hasDelegateParallel = std::any_of(
            childOffered.cbegin(), childOffered.cend(),
            [](const ToolSpec &s) { return s.name == u"delegate_parallel"_s || s.name == u"delegate_task"_s; });
        CHECK_FALSE(hasDelegateParallel);
    }

    const QList<ChatMessage> &leadTurn2 = board.env.providers.at(0)->requests.at(1).messages;
    const QString aggregated = leadTurn2.last().text;
    CHECK(aggregated.contains(u"3 of 3 succeeded"_s));
    const qsizetype p1 = aggregated.indexOf(u"Core audit clean."_s);
    const qsizetype p2 = aggregated.indexOf(u"Docs verified."_s);
    const qsizetype p3 = aggregated.indexOf(u"Notes summarized."_s);
    CHECK(p1 >= 0);
    CHECK(p2 > p1);
    CHECK(p3 > p2);
}

TEST_CASE("task_checklist updates live task progress, subStatus, and TaskTranscriptDrawer", "[pillar1][mission]") {
    test::Board board(2);
    const QJsonObject step1Args{
        {u"steps"_s,
         QJsonArray{
             QJsonObject{{u"title"_s, u"Read existing files"_s}, {u"status"_s, u"done"_s}},
             QJsonObject{{u"title"_s, u"Apply surgical patch"_s}, {u"status"_s, u"in_progress"_s}},
             QJsonObject{{u"title"_s, u"Run unit tests"_s}, {u"status"_s, u"pending"_s}},
         }}};

    // Turn 1 updates checklist; Turn 2 hangs in-flight so we can inspect live Running checklist & UI before Done!
    board.env.scripts = {
        {test::Reply{{}, {makeCall(u"cl1"_s, u"task_checklist"_s, step1Args)}, {}}},
    };

    QSignalSpy checklistSpy(board.mission.get(), &MissionControl::taskChecklistChanged);
    const TaskId id = board.ask(u"Implement feature with checklist"_s);
    REQUIRE(QTest::qWaitFor([&checklistSpy] { return checklistSpy.count() >= 1; }, kWaitMs));

    const Task *t = board.mission->task(id);
    REQUIRE(t != nullptr);
    REQUIRE(t->checklist.size() == 3);
    CHECK(t->checklist.at(0).status == u"done"_s);
    CHECK(t->checklist.at(1).status == u"in_progress"_s);
    CHECK(t->checklist.at(2).status == u"pending"_s);
    CHECK(t->progress == 50);

    TaskTranscriptDrawer drawer(board.mission.get());
    drawer.show();
    drawer.showTask(id);
    auto *clLabel = drawer.findChild<QLabel *>(u"sectionNote"_s);
    REQUIRE(clLabel != nullptr);
    CHECK_FALSE(clLabel->isHidden());
    CHECK(clLabel->text().contains(u"✓ 1. Read existing files"_s));
    CHECK(clLabel->text().contains(u"● 2. Apply surgical patch"_s));
    CHECK(clLabel->text().contains(u"○ 3. Run unit tests"_s));

    // Finish the in-flight second turn and confirm checklist auto-completes on TaskState::Done.
    REQUIRE(QTest::qWaitFor([&board] { return board.env.providers.at(0)->requests.size() == 2; }, kWaitMs));
    board.env.providers.at(0)->lastStream->play(u"All checklist items done."_s, {}, {});
    REQUIRE(board.waitFor(id, TaskState::Done));
    CHECK(board.mission->task(id)->checklist.at(1).status == u"done"_s);
    CHECK(board.mission->task(id)->checklist.at(2).status == u"done"_s);
}

TEST_CASE("Conversation deterministic context compaction preserves goal, files, outcomes and prefix stability",
          "[pillar1][conversation]") {
    Conversation conv(u"System prompt"_s);
    conv.setHistoryBudget(900); // >= kMinCompactionBudget (400)

    conv.addUser(u"Refactor MemoryStore to add Okapi BM25 ranking and pinned memories"_s);
    for (int i = 1; i <= 8; ++i) {
        const QString callId = u"call_%1"_s.arg(i);
        const QString tool = (i % 2 == 1) ? u"read_file"_s : u"edit_file"_s;
        const QString file = u"core/memory/File%1.cc"_s.arg(i);
        conv.addAssistant(u"Step %1 analysis: checking invariants and preparing update."_s.arg(i),
                          {makeCall(callId, tool, QJsonObject{{u"path"_s, file}})});
        conv.addToolResult(callId, tool,
                           QString(u"Processed %1 successfully — "_s.arg(file) + QString(110, u'x')));
    }
    conv.addUser(u"Now verify edge cases and summarize."_s);

    const ChatRequest req1 = conv.buildRequest(u"m"_s);
    CHECK(conv.compactionCount() == 1);
    // req1.messages[0] is System, req1.messages[1] is the deterministic compaction User summary,
    // req1.messages[2] is the assistant bridge acknowledgment, followed by recent verbatim turns.
    REQUIRE(req1.messages.size() >= 4);
    CHECK(req1.messages[0].role == Role::System);
    CHECK(req1.messages[1].role == Role::User);
    const QString summary = req1.messages[1].text;
    CHECK(summary.contains(u"[Compacted earlier session context"_s));
    CHECK(summary.contains(u"Refactor MemoryStore to add Okapi BM25 ranking"_s));
    CHECK(summary.contains(u"core/memory/File1.cc"_s));
    CHECK(summary.contains(u"✓ read_file"_s));
    CHECK(req1.messages.last().text == u"Now verify edge cases and summarize."_s);

    // Hysteresis / prefix stability: a short follow-up turn within the remaining 45% headroom must NOT
    // re-compact, so warm CLI sessions (TurnLedger) see an identical message prefix!
    conv.addAssistant(u"Edge cases verified."_s);
    conv.addUser(u"Thanks!"_s);
    const ChatRequest req2 = conv.buildRequest(u"m"_s);
    CHECK(conv.compactionCount() == 1);
    CHECK(req2.messages[1].text == summary);
}

TEST_CASE("Native C++ file & coding tools support line ranges, surgical atomic edits, search, grep, and secret protection",
          "[pillar1][files]") {
    QTemporaryDir homeSim;
    QTemporaryDir extraWs;
    REQUIRE(homeSim.isValid());
    REQUIRE(extraWs.isValid());

    FileAccess files({homeSim.path()});
    files.setExtraRoots({extraWs.path()});

    ToolRegistry registry;
    PolicyEngine policy;
    AuditLog audit(homeSim.filePath(u"audit.jsonl"_s));
    ToolExecutor executor(&registry, &policy, &audit);
    registerSystemTools(registry, SystemServices{.files = &files});

    // 1. Secret protection blocks .ssh, .gnupg, .env, .env.local, id_rsa, id_ed25519 even inside allowed roots,
    //    while permitting .env.example!
    CHECK_FALSE(files.resolve(homeSim.filePath(u".ssh/config"_s)).isOk());
    CHECK_FALSE(files.resolve(homeSim.filePath(u".ssh/authorized_keys"_s)).isOk());
    CHECK_FALSE(files.resolve(homeSim.filePath(u".gnupg/secring.gpg"_s)).isOk());
    CHECK_FALSE(files.resolve(extraWs.filePath(u".env"_s)).isOk());
    CHECK_FALSE(files.resolve(extraWs.filePath(u"config/.env.production"_s)).isOk());
    CHECK_FALSE(files.resolve(extraWs.filePath(u"keys/id_ed25519"_s)).isOk());
    CHECK(files.resolve(extraWs.filePath(u".env.example"_s)).isOk());

    // Write a real C++ file in the extra workspace folder + a secret .env next to it (via raw QFile) to verify
    // search_files and grep_files skip secret files automatically!
    const QString srcPath = extraWs.filePath(u"src/Widget.cc"_s);
    REQUIRE(files.write(srcPath,
                        u"#include \"Widget.h\"\n"
                        "int computeAlpha() {\n"
                        "    return 10;\n"
                        "}\n"
                        "int computeBeta() {\n"
                        "    return 20;\n"
                        "}\n"_s,
                        false)
                .isOk());
    {
        QFile envSecret(extraWs.filePath(u".env"_s));
        REQUIRE(envSecret.open(QIODevice::WriteOnly));
        envSecret.write("SUPER_SECRET_TOKEN=computeAlpha_leak\n");
    }

    // 2. read_file with start_line / end_line / line_numbers
    const Result<ToolResult> ranged = execToolSync(
        executor, u"read_file"_s,
        QJsonObject{{u"path"_s, srcPath}, {u"start_line"_s, 2}, {u"end_line"_s, 4}, {u"line_numbers"_s, true}});
    REQUIRE(ranged.isOk());
    CHECK(ranged.value().text.contains(u"2: int computeAlpha()"_s));
    CHECK(ranged.value().text.contains(u"3:     return 10;"_s));
    CHECK_FALSE(ranged.value().text.contains(u"computeBeta"_s));

    // 3. edit_file atomic multi-hunk replacement & rollback on failure
    const Result<ToolResult> failedEdit = execToolSync(
        executor, u"edit_file"_s,
        QJsonObject{{u"path"_s, srcPath},
                    {u"edits"_s,
                     QJsonArray{
                         QJsonObject{{u"old_text"_s, u"return 10;"_s}, {u"new_text"_s, u"return 999;"_s}},
                         QJsonObject{{u"old_text"_s, u"NON_EXISTENT_LINE"_s}, {u"new_text"_s, u"noop"_s}},
                     }}});
    CHECK_FALSE(failedEdit.isOk());
    // Must be atomic: hunk 1 must NOT have modified the file on disk!
    CHECK(files.read(srcPath).value().contains(u"return 10;"_s));

    const Result<ToolResult> goodEdit = execToolSync(
        executor, u"edit_file"_s,
        QJsonObject{{u"path"_s, srcPath},
                    {u"edits"_s,
                     QJsonArray{
                         QJsonObject{{u"old_text"_s, u"return 10;"_s}, {u"new_text"_s, u"return 100;"_s}},
                         QJsonObject{{u"old_text"_s, u"return 20;"_s}, {u"new_text"_s, u"return 200;"_s}},
                     }}});
    REQUIRE(goodEdit.isOk());
    const QString afterEdit = files.read(srcPath).value();
    CHECK(afterEdit.contains(u"return 100;"_s));
    CHECK(afterEdit.contains(u"return 200;"_s));

    // 4. search_files finds Widget.cc in extra workspace root and skips protected .env
    const Result<ToolResult> foundFiles =
        execToolSync(executor, u"search_files"_s, QJsonObject{{u"path"_s, extraWs.path()}, {u"pattern"_s, u"*"_s}});
    REQUIRE(foundFiles.isOk());
    CHECK(foundFiles.value().text.contains(u"src/Widget.cc"_s));
    CHECK_FALSE(foundFiles.value().text.contains(u".env"_s));

    // 5. grep_files finds regex match with context and never leaks .env contents
    const Result<ToolResult> grepped = execToolSync(
        executor, u"grep_files"_s,
        QJsonObject{{u"path"_s, extraWs.path()}, {u"pattern"_s, u"compute(Alpha|Beta)"_s}, {u"is_regex"_s, true}});
    REQUIRE(grepped.isOk());
    CHECK(grepped.value().text.contains(u"src/Widget.cc:2: int computeAlpha()"_s));
    CHECK(grepped.value().text.contains(u"src/Widget.cc:5: int computeBeta()"_s));
    CHECK_FALSE(grepped.value().text.contains(u"SUPER_SECRET_TOKEN"_s));
}

TEST_CASE("Safe-Unattended Policy auto-runs safe tools and holds destructive/privileged/sensitive tools",
          "[pillar1][policy]") {
    PolicyEngine policy;
    policy.setMode(PolicyMode::Autonomous); // Even when global policy is Autonomous!

    const ToolSpec readTool{u"read_file"_s, u"Read"_s, {}, /*mutating=*/false, /*privileged=*/false};
    const ToolSpec safeCmd{u"run_command"_s, u"Run"_s, {}, /*mutating=*/true, /*privileged=*/false};
    const ToolSpec rootCmd{u"run_root_command"_s, u"Root"_s, {}, /*mutating=*/true, /*privileged=*/true};
    const ToolSpec guiType{u"type_text"_s, u"Type"_s, {}, /*mutating=*/true, /*privileged=*/false};

    CHECK_FALSE(policy.evaluate(readTool, QJsonObject{{u"path"_s, u"~/notes.txt"_s}}, u"proactive"_s).needsConfirmation);
    CHECK_FALSE(
        policy.evaluate(safeCmd, QJsonObject{{u"command"_s, u"git status"_s}}, u"proactive-cron"_s).needsConfirmation);

    // Destructive command must hold for confirmation in unattended run:
    const PolicyDecision rmDec =
        policy.evaluate(safeCmd, QJsonObject{{u"command"_s, u"rm -rf /tmp/build"_s}}, u"proactive"_s);
    CHECK(rmDec.needsConfirmation);

    // Root command must hold for confirmation in unattended run:
    CHECK(policy.evaluate(rootCmd, QJsonObject{{u"command"_s, u"apt update"_s}}, u"proactive"_s).needsConfirmation);

    // Unattended GUI input injection must hold for confirmation:
    CHECK(policy.evaluate(guiType, QJsonObject{{u"text"_s, u"hello"_s}}, u"proactive"_s).needsConfirmation);
}
