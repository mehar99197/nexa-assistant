// Assistant 2.0 — Pillar 2 verification suite:
// 1. ProactiveEngine countdown timers, persistent reminders, 5-field cron & daily routines,
//    background event watchers (process, build, battery, URL), and at-most-once wake/startup catch-up
// 2. ProactiveTools end-to-end tool invocations & Safe-Unattended Policy enforcement in AppController
// 3. Persistent searchable multi-chat SessionStore & SessionHistoryDrawer across all 8 window designs
// 4. Floating Global QuickAssistPalette (Explain / Fix / Translate / Summarize / Ask + Copy / Replace / Open in Chat + PrivacyShield)

#include "app/AppController.h"
#include "app/QuickAssistPalette.h"
#include "app/SessionHistoryDrawer.h"
#include "core/ai/ProviderRegistry.h"
#include "core/audit/AuditLog.h"
#include "core/config/ConfigStore.h"
#include "core/intent/IntentRouter.h"
#include "core/policy/PanicController.h"
#include "core/policy/PolicyEngine.h"
#include "core/proactive/ProactiveEngine.h"
#include "core/proactive/ProactiveTools.h"
#include "core/session/SessionStore.h"
#include "core/skills/SkillCatalog.h"
#include "core/tools/FunctionTool.h"
#include "core/tools/ToolExecutor.h"
#include "core/tools/ToolRegistry.h"
#include "proto/KeyMap.h"
#include "system/input/IInputBackend.h"
#include "ui/NexaDesigns.h"
#include "ui/NexaTheme.h"
#include "ui/NexaThemes.h"

#include "QtStringMakers.h"
#include "ScriptedProvider.h"

#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QLabel>
#include <QMainWindow>
#include <QPalette>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

constexpr int kWaitMs = 5'000;

class FakeInputBackend : public IInputBackend {
public:
    using IInputBackend::IInputBackend;
    QString name() const override { return u"fake-input"_s; }
    QString reach() const override { return u"all"_s; }
    void typeText(const QString &text, Done done) override {
        typed.append(text);
        done(QString());
    }
    void pressKeys(const QList<int> &keyCodes, Done done) override {
        pressedChords.append(keyCodes);
        done(QString());
    }
    void mouseMove(int, int, Done done) override { done(QString()); }
    void mouseMoveAbs(int, int, int, int, Done done) override { done(QString()); }
    void mouseClick(int, int, Done done) override { done(QString()); }
    void mouseScroll(int, int, Done done) override { done(QString()); }

    QStringList typed;
    QList<QList<int>> pressedChords;
};

class QueuedProvider : public test::ScriptedProvider {
public:
    QueuedProvider(QList<Reply> *queue, QList<ChatRequest> *allReqs) : queue_(queue), allReqs_(allReqs) {}

    std::shared_ptr<ChatStream> chat(const ChatRequest &request) override {
        if (allReqs_) allReqs_->append(request);
        if (queue_ && !queue_->isEmpty()) {
            script.append(queue_->takeFirst());
        }
        return test::ScriptedProvider::chat(request);
    }

private:
    QList<Reply> *queue_;
    QList<ChatRequest> *allReqs_;
};

struct ControllerRig {
    ControllerRig()
        : configStore(dir.filePath(u"config.json"_s)),
          audit(dir.filePath(u"audit.jsonl"_s)),
          executor(&tools, &policy, &audit),
          sessions(dir.filePath(u"sessions.json"_s)),
          proactive(dir.filePath(u"proactive.json"_s)) {
        REQUIRE(sessions.load().isOk());
        REQUIRE(proactive.load().isOk());
        registerProactiveTools(tools, &proactive);

        // Register a fake AI provider kind so AppController runs completely offline & deterministically.
        providers.registerKind(u"scripted"_s, [this](const ProviderConfig &, HttpClient *) -> std::unique_ptr<IAiProvider> {
            auto p = std::make_unique<QueuedProvider>(&replies, &allRequests);
            createdProviders.append(p.get());
            return p;
        });

        Config cfg;
        ProviderConfig pc;
        pc.id = u"scripted"_s;
        pc.name = u"Scripted"_s;
        pc.kind = u"scripted"_s;
        pc.defaultModel = u"m"_s;
        pc.requiresKey = false;
        cfg.providers = {pc};
        cfg.activeProvider = u"scripted"_s;
        cfg.policyMode = u"autonomous"_s;

        controller = std::make_unique<AppController>(
            AppServices{
                .store = &configStore,
                .providers = &providers,
                .tools = &tools,
                .executor = &executor,
                .router = &router,
                .panic = &panic,
                .policy = &policy,
                .sessions = &sessions,
                .proactive = &proactive,
            },
            cfg, u"Test Linux PC"_s);
        controller->start();
    }

    QTemporaryDir dir;
    ConfigStore configStore;
    ProviderRegistry providers{nullptr};
    ToolRegistry tools;
    PolicyEngine policy;
    AuditLog audit;
    ToolExecutor executor;
    IntentRouter router;
    PanicController panic;
    SessionStore sessions;
    ProactiveEngine proactive;
    QList<test::ScriptedProvider::Reply> replies;
    QList<ChatRequest> allRequests;
    QList<test::ScriptedProvider *> createdProviders;
    std::unique_ptr<AppController> controller;
};

} // namespace

TEST_CASE("ProactiveEngine timers, reminders, and bilingual duration parsing persist and fire accurately",
          "[pillar2][proactive]") {
    CHECK(ProactiveEngine::parseDurationSeconds(u"5m"_s).value() == 300);
    CHECK(ProactiveEngine::parseDurationSeconds(u"1h 30m 15s"_s).value() == 5415);
    CHECK(ProactiveEngine::parseDurationSeconds(u"paanch minute"_s).value() == 300);
    CHECK(ProactiveEngine::parseDurationSeconds(u"آدھا گھنٹہ"_s).value() == 1800);

    QTemporaryDir dir;
    const QString storage = dir.filePath(u"proactive.json"_s);
    qint64 now = QDateTime(QDate(2026, 12, 23), QTime(10, 0, 0)).toMSecsSinceEpoch();

    ProactiveEngine engine(storage);
    engine.setClock([&now] { return now; });
    REQUIRE(engine.load().isOk());

    QList<ProactiveAlert> alerts;
    QObject::connect(&engine, &ProactiveEngine::alertTriggered,
                     [&alerts](const ProactiveAlert &a) { alerts.append(a); });

    const auto t1 = engine.addTimer(120, u"Green tea"_s);
    REQUIRE(t1.isOk());
    const auto r1 = engine.addReminder(now + 600'000, u"Standup call"_s);
    REQUIRE(r1.isOk());
    CHECK(engine.items().size() == 2);

    // Advance 90 seconds: timer not due yet.
    now += 90'000;
    engine.tick();
    CHECK(alerts.isEmpty());
    CHECK(engine.formatSummary().contains(u"30s left"_s));

    // Advance past 120 seconds: timer fires and removes itself; reminder stays persisted.
    now += 31'000;
    engine.tick();
    REQUIRE(alerts.size() == 1);
    CHECK(alerts.first().kind == ProactiveKind::Timer);
    CHECK(alerts.first().title.contains(u"Green tea"_s));
    CHECK(engine.items().size() == 1);

    // Reload from disk after reminder's due time: missed one-shot reminder fires once on startup!
    now += 600'000;
    ProactiveEngine reloaded(storage);
    reloaded.setClock([&now] { return now; });
    QList<ProactiveAlert> reloadAlerts;
    QObject::connect(&reloaded, &ProactiveEngine::alertTriggered,
                     [&reloadAlerts](const ProactiveAlert &a) { reloadAlerts.append(a); });
    REQUIRE(reloaded.load().isOk());
    REQUIRE(reloadAlerts.size() == 1);
    CHECK(reloadAlerts.first().kind == ProactiveKind::Reminder);
    CHECK(reloadAlerts.first().missedCatchUp);
    CHECK(reloaded.items().isEmpty());
}

TEST_CASE("ProactiveEngine coalesces missed recurring cron routines to at-most-once on wake and startup",
          "[pillar2][proactive]") {
    QTemporaryDir dir;
    const QString storage = dir.filePath(u"proactive.json"_s);
    qint64 now = QDateTime(QDate(2026, 12, 23), QTime(9, 0, 0)).toMSecsSinceEpoch();

    ProactiveEngine engine(storage);
    engine.setClock([&now] { return now; });
    REQUIRE(engine.load().isOk());

    // Recurring routine every 10 minutes ("*/10 * * * *").
    const auto routine = engine.addRoutine(u"*/10 * * * *"_s, u"Check CI status"_s, ProactiveAction::Notify);
    REQUIRE(routine.isOk());

    QList<ProactiveAlert> alerts;
    QObject::connect(&engine, &ProactiveEngine::alertTriggered,
                     [&alerts](const ProactiveAlert &a) { alerts.append(a); });

    // Simulate laptop sleeping for 6 hours (36 missed 10-minute cron intervals!).
    now += 6LL * 3600 * 1'000 + 5'000;
    engine.tick();

    // Must fire AT MOST ONCE, mark missedCatchUp = true, and advance dueAtMs strictly past `now`!
    REQUIRE(alerts.size() == 1);
    CHECK(alerts.first().missedCatchUp);
    REQUIRE(engine.items().size() == 1);
    CHECK(engine.items().first().dueAtMs > now);

    // Subsequent ticks 1 second later must NOT fire extra catch-up runs.
    now += 1'000;
    engine.tick();
    CHECK(alerts.size() == 1);

    // Also test cold startup catch-up across 12 hours while Nexa was closed:
    now += 12LL * 3600 * 1'000;
    ProactiveEngine coldStart(storage);
    coldStart.setClock([&now] { return now; });
    QList<ProactiveAlert> startupAlerts;
    QObject::connect(&coldStart, &ProactiveEngine::alertTriggered,
                     [&startupAlerts](const ProactiveAlert &a) { startupAlerts.append(a); });
    REQUIRE(coldStart.load().isOk());
    REQUIRE(startupAlerts.size() == 1);
    CHECK(startupAlerts.first().missedCatchUp);
    CHECK(coldStart.items().first().dueAtMs > now);
}

TEST_CASE("ProactiveEngine background watchers fire on process, build, battery, and URL transitions",
          "[pillar2][proactive]") {
    QTemporaryDir dir;
    qint64 now = 1'700'000'000'000LL;
    ProactiveEngine engine(dir.filePath(u"proactive.json"_s));
    engine.setClock([&now] { return now; });
    engine.setWatcherPollIntervalMs(200);

    bool ninjaAlive = true;
    int batteryPct = 45;
    bool discharging = true;
    bool urlReachable = true;

    ProactiveWatcherProbes probes;
    probes.isProcessRunning = [&ninjaAlive](const QString &target) {
        return target == u"ninja"_s && ninjaAlive;
    };
    probes.batteryPercent = [&batteryPct, &discharging](bool *disOut) -> std::optional<int> {
        if (disOut) *disOut = discharging;
        return batteryPct;
    };
    probes.checkUrl = [&urlReachable](const QString &,
                                      std::function<void(bool ok, int status, const QString &detail)> done) {
        done(urlReachable, urlReachable ? 200 : 503, urlReachable ? u"HTTP 200"_s : u"HTTP 503"_s);
    };
    engine.setWatcherProbes(probes);

    REQUIRE(engine.addWatcher({.watcherKind = u"build"_s, .target = u"ninja"_s, .condition = u"exit"_s}).isOk());
    REQUIRE(engine.addWatcher({.watcherKind = u"battery"_s, .condition = u"below"_s, .threshold = 20, .repeat = true}).isOk());
    REQUIRE(engine.addWatcher({.watcherKind = u"url"_s, .target = u"https://status.example.com"_s, .condition = u"down"_s}).isOk());

    QList<ProactiveAlert> alerts;
    QObject::connect(&engine, &ProactiveEngine::alertTriggered,
                     [&alerts](const ProactiveAlert &a) { alerts.append(a); });

    // Initial poll: ninja still running, battery 45%, URL 200 -> 0 alerts.
    engine.tick();
    CHECK(alerts.isEmpty());

    // Transition 1: ninja build finishes, battery drops to 18%, URL drops to 503!
    ninjaAlive = false;
    batteryPct = 18;
    urlReachable = false;
    now += 1'000;
    engine.tick();
    REQUIRE(alerts.size() == 3);

    // Transition 2: battery drops further from 18% -> 15% (still below 20%): repeat watcher must NOT spam!
    batteryPct = 15;
    now += 1'000;
    engine.tick();
    CHECK(alerts.size() == 3);
}

TEST_CASE("Scheduled proactive prompt runs safe tools automatically and holds destructive tools under Safe-Unattended Policy",
          "[pillar2][proactive][policy]") {
    ControllerRig rig;

    // Register a safe read-only tool and a destructive command tool.
    rig.tools.add(FunctionTool::sync(
        ToolSpec{u"read_status"_s, u"Read status"_s, {}, /*mutating=*/false},
        [](const QJsonObject &) -> Result<ToolResult> { return ToolResult{u"all systems nominal"_s, std::nullopt}; }));
    rig.tools.add(FunctionTool::sync(
        ToolSpec{u"run_command"_s, u"Run shell"_s,
                 schema::object({{u"command"_s, schema::string(u"Cmd"_s)}}, {u"command"_s}), /*mutating=*/true},
        [](const QJsonObject &) -> Result<ToolResult> { return ToolResult{u"ran"_s, std::nullopt}; }));

    // Script 1 (safe read-only tool): runs unattended to completion without asking for approval.
    // Script 2 (destructive rm -rf): held for approval even though global policyMode is "autonomous"!
    rig.replies = {
        test::ScriptedProvider::Reply{{}, {ToolCall{u"c1"_s, u"read_status"_s, u"{}"_s}}, {}},
        test::ScriptedProvider::Reply{u"Checked status automatically."_s, {}, {}},
        test::ScriptedProvider::Reply{
            {}, {ToolCall{u"c2"_s, u"run_command"_s, uR"({"command":"rm -rf /tmp/danger"})"_s}}, {}},
        test::ScriptedProvider::Reply{u"Finished after approval."_s, {}, {}},
    };

    const quint64 safeTaskId = rig.controller->submitProactive(u"Check system health"_s, u"Health Routine"_s);
    REQUIRE(safeTaskId > 0);
    REQUIRE(QTest::qWaitFor([&rig, safeTaskId] {
        const Task *t = rig.controller->mission()->task(safeTaskId);
        return t && t->state == TaskState::Done;
    }, kWaitMs));
    CHECK(rig.controller->mission()->approvals().isEmpty());

    const quint64 riskyTaskId = rig.controller->submitProactive(u"Clean temp folder"_s, u"Cleanup Routine"_s);
    REQUIRE(riskyTaskId > 0);
    REQUIRE(QTest::qWaitFor([&rig, riskyTaskId] {
        const Task *t = rig.controller->mission()->task(riskyTaskId);
        return t && t->state == TaskState::AwaitingYou;
    }, kWaitMs));
    REQUIRE(rig.controller->mission()->approvals().size() == 1);
    CHECK(rig.controller->mission()->approvals().first().tool == u"run_command"_s);

    // Denying from desktop/phone settles it safely without executing rm -rf!
    rig.controller->mission()->deny(rig.controller->mission()->approvals().first().actionId);
    REQUIRE(QTest::qWaitFor([&rig, riskyTaskId] {
        const Task *t = rig.controller->mission()->task(riskyTaskId);
        return t && t->state == TaskState::Done;
    }, kWaitMs));
}

TEST_CASE("SessionStore & SessionHistoryDrawer persist, search, pin, switch, and work across all 8 designs",
          "[pillar2][sessions]") {
    ControllerRig rig;
    rig.replies = {
        test::ScriptedProvider::Reply{u"Multan weather is sunny."_s, {}, {}},
        test::ScriptedProvider::Reply{u"CMake target linked."_s, {}, {}},
        test::ScriptedProvider::Reply{u"Continuing your Multan trip plan!"_s, {}, {}},
    };

    // Session 1
    const QString s1Id = rig.sessions.activeSessionId();
    rig.controller->submit(u"Check weather in Multan"_s, u"gui"_s);
    REQUIRE(QTest::qWaitFor([&rig] { return !rig.controller->isBusy(); }, kWaitMs));
    REQUIRE(rig.sessions.session(s1Id) != nullptr);
    CHECK(rig.sessions.session(s1Id)->turns.size() == 2);

    // Start Session 2
    rig.controller->newConversation();
    const QString s2Id = rig.sessions.activeSessionId();
    CHECK(s2Id != s1Id);
    rig.controller->submit(u"Fix CMake linker flags"_s, u"gui"_s);
    REQUIRE(QTest::qWaitFor([&rig] { return !rig.controller->isBusy(); }, kWaitMs));

    // Search across titles and message bodies, and pin Session 1
    CHECK(rig.sessions.listSummaries(u"sunny"_s).size() == 1);
    CHECK(rig.sessions.listSummaries(u"sunny"_s).first().id == s1Id);
    REQUIRE(rig.controller->pinSession(s1Id, true).isOk());
    CHECK(rig.sessions.listSummaries().first().id == s1Id); // pinned ranks above newer s2!

    // Switch back to Session 1 and submit a follow-up: verify earlier Session 1 turns are seeded into Conversation!
    REQUIRE(rig.controller->switchSession(s1Id).isOk());
    rig.controller->submit(u"What should I pack?"_s, u"gui"_s);
    REQUIRE(QTest::qWaitFor([&rig] { return !rig.controller->isBusy(); }, kWaitMs));
    REQUIRE(!rig.allRequests.isEmpty());
    const ChatRequest &followUpReq = rig.allRequests.last();
    const bool hasSeededTurn = std::any_of(followUpReq.messages.cbegin(), followUpReq.messages.cend(),
                                           [](const ChatMessage &m) { return m.text.contains(u"Multan"_s); });
    CHECK(hasSeededTurn);

    // Verify disk reload preserves sessions, pins, and turns
    SessionStore reopened(rig.dir.filePath(u"sessions.json"_s));
    REQUIRE(reopened.load().isOk());
    CHECK(reopened.listSummaries().size() == 2);
    CHECK(reopened.listSummaries().first().pinned);

    // Verify SessionHistoryDrawer works and stays attached across all 8 Nexa window designs!
    QMainWindow host;
    auto *drawer = new SessionHistoryDrawer(&rig.sessions, &host);
    host.addDockWidget(Qt::LeftDockWidgetArea, drawer);
    host.show();
    drawer->show();

    CHECK(drawer->visibleSessionCount() == 2);
    drawer->setSearchQuery(u"CMake"_s);
    CHECK(drawer->visibleSessionCount() == 1);
    drawer->setSearchQuery({});
    CHECK(drawer->visibleSessionCount() == 2);

    const QString prevStyleSheet = qApp->styleSheet();
    const QPalette prevPalette = qApp->palette();
    const QFont prevFont = qApp->font();
    const auto restoreAppStyle = qScopeGuard([&] {
        qApp->setStyleSheet(prevStyleSheet);
        qApp->setPalette(prevPalette);
        qApp->setFont(prevFont);
    });
    const ThemePack theme = NexaThemes::resolve(u"ocean-dark"_s);
    REQUIRE(NexaDesigns::all().size() >= kWindowLayoutCount);
    for (const DesignSpec &design : NexaDesigns::all()) {
        INFO("Design: " << design.id.toStdString());
        NexaTheme::apply(qApp, theme.tokens, theme.style, design, theme.chrome);
        const bool wasOpen = !drawer->isHidden();
        host.removeDockWidget(drawer);
        host.addDockWidget(Qt::LeftDockWidgetArea, drawer);
        drawer->setVisible(wasOpen);
        QCoreApplication::processEvents();
        CHECK_FALSE(drawer->isHidden());
        CHECK(host.dockWidgetArea(drawer) == Qt::LeftDockWidgetArea);
        CHECK(drawer->visibleSessionCount() == 2);
    }

    // Deleting a NON-active saved session while the active session currently has 0 turns MUST NOT
    // clear or restore the active chat view, whereas deleting the active session DOES switch cleanly!
    rig.controller->newConversation();
    const QString s3Id = rig.sessions.activeSessionId();
    REQUIRE(rig.sessions.activeSession() != nullptr);
    REQUIRE(rig.sessions.activeSession()->turns.isEmpty());
    QSignalSpy clearedSpy(rig.controller.get(), &AppController::conversationCleared);
    QSignalSpy restoredSpy(rig.controller.get(), &AppController::sessionRestored);
    REQUIRE(rig.controller->deleteSession(s2Id).isOk());
    CHECK(rig.sessions.activeSessionId() == s3Id);
    CHECK(clearedSpy.count() == 0);
    CHECK(restoredSpy.count() == 0);

    // Deleting the active session itself clears and restores the next surviving session.
    REQUIRE(rig.controller->deleteSession(s3Id).isOk());
    CHECK(rig.sessions.activeSessionId() == s1Id);
    CHECK(clearedSpy.count() == 1);
    CHECK(restoredSpy.count() == 1);
}

TEST_CASE("QuickAssistPalette respects PrivacyShield, streams actions, copies, replaces in app, and opens in Chat",
          "[pillar2][quickassist]") {
    ControllerRig rig;
    rig.replies = {
        test::ScriptedProvider::Reply{u"int fixedValue = 42;"_s, {}, {}},
    };
    FakeInputBackend fakeInput;
    QuickAssistPalette palette(rig.controller.get(), [&fakeInput] { return &fakeInput; });
    palette.setReplaceSettleDelayMs(10);

    // 1. PrivacyShield protection: clipboard must NOT be auto-ingested when privacyBlocked is true!
    if (QClipboard *cb = QGuiApplication::clipboard()) {
        cb->setText(u"vault-master-entry"_s, QClipboard::Clipboard);
    }
    palette.summon(std::nullopt, /*privacyBlocked=*/true, u"Password manager detected"_s);
    CHECK(palette.sourceText().isEmpty());
    auto *warn = palette.findChild<QLabel *>(u"quickAssistWarn"_s);
    REQUIRE(warn != nullptr);
    CHECK_FALSE(warn->isHidden());

    // 2. Normal summon + Fix action streaming
    palette.summon(u"int brokenValue = ;"_s);
    CHECK(palette.sourceText() == u"int brokenValue = ;"_s);
    palette.runAction(QuickAssistPalette::ActionKind::Fix);
    REQUIRE(QTest::qWaitFor([&palette] { return !palette.isStreaming() && !palette.resultText().isEmpty(); }, kWaitMs));
    CHECK(palette.resultText() == u"int fixedValue = 42;"_s);

    // 3. Copy & Replace in app (copies + presses Ctrl+V via IInputBackend)
    palette.copyResult();
    CHECK(QGuiApplication::clipboard()->text(QClipboard::Clipboard) == u"int fixedValue = 42;"_s);

    QSignalSpy replacedSpy(&palette, &QuickAssistPalette::replacedInApp);
    palette.replaceInApp();
    REQUIRE(QTest::qWaitFor([&replacedSpy] { return replacedSpy.count() == 1; }, kWaitMs));
    CHECK(replacedSpy.first().first().toBool());
    REQUIRE(fakeInput.pressedChords.size() == 1);
    CHECK(fakeInput.pressedChords.first() == keymap::parseChord(u"ctrl+v"_s).value());

    // 4. Open in Chat transfers the prompt & answer into SessionStore
    QObject::connect(&palette, &QuickAssistPalette::openInChatRequested, rig.controller.get(),
                     &AppController::importQuickAssistTurn);
    const int turnsBefore = rig.sessions.activeSession() ? int(rig.sessions.activeSession()->turns.size()) : 0;
    palette.openInChat();
    REQUIRE(rig.sessions.activeSession() != nullptr);
    CHECK(rig.sessions.activeSession()->turns.size() == turnsBefore + 2);
    CHECK(rig.sessions.activeSession()->turns.last().text == u"int fixedValue = 42;"_s);

    // 5. Importing a Quick-Assist turn while a primary chat task is mid-flight detaches the running
    //    task cleanly instead of interleaving its tokens or recording out-of-order assistant turns!
    ITool::Done slowGate;
    rig.tools.add(std::make_unique<FunctionTool>(
        ToolSpec{.name = u"hold_chat"_s, .description = u"Holds chat reply"_s, .mutating = false},
        [&slowGate](const QJsonObject &, ITool::Done done) { slowGate = std::move(done); }));
    ToolCall holdCall;
    holdCall.id = u"c_hold_1"_s;
    holdCall.name = u"hold_chat"_s;
    holdCall.argumentsJson = u"{}"_s;
    rig.replies.append(test::ScriptedProvider::Reply{u""_s, {holdCall}, {}});
    rig.replies.append(test::ScriptedProvider::Reply{u"Background audit done."_s, {}, {}});

    rig.controller->newConversation();
    rig.controller->submit(u"Run slow chat audit"_s, u"gui"_s);
    REQUIRE(QTest::qWaitFor([&slowGate] { return bool(slowGate); }, kWaitMs));
    CHECK(rig.controller->isReplying());

    rig.controller->importQuickAssistTurn(u"Explain x"_s, u"x is 42."_s);
    CHECK_FALSE(rig.controller->isReplying());
    REQUIRE(rig.sessions.activeSession() != nullptr);
    REQUIRE(rig.sessions.activeSession()->turns.size() == 3);
    CHECK(rig.sessions.activeSession()->turns.at(0).text == u"Run slow chat audit"_s);
    CHECK(rig.sessions.activeSession()->turns.at(1).text == u"Explain x"_s);
    CHECK(rig.sessions.activeSession()->turns.at(2).text == u"x is 42."_s);

    QStringList postImportDeltas;
    QObject::connect(rig.controller.get(), &AppController::replyDelta, &palette,
                     [&postImportDeltas](const QString &d) { postImportDeltas.append(d); });
    std::exchange(slowGate, nullptr)(ToolResult{.text = u"ok"_s});
    REQUIRE(QTest::qWaitFor([&rig] { return !rig.controller->isBusy(); }, kWaitMs));
    // Detached task announces completion via backlog banner without appending an out-of-order assistant turn!
    CHECK(rig.sessions.activeSession()->turns.size() == 3);
    CHECK(postImportDeltas.join(QString()).contains(u"Background audit done."_s));
}

TEST_CASE("ProactiveTools end-to-end tool invocations manage timers, reminders, routines, and watchers",
          "[pillar2][proactive][tools]") {
    ControllerRig rig;

    auto exec = [&rig](const QString &tool, const QJsonObject &args) -> Result<ToolResult> {
        std::optional<Result<ToolResult>> out;
        rig.executor.execute(tool, args, u"gui"_s, [&out](Result<ToolResult> res) { out = std::move(res); });
        REQUIRE(QTest::qWaitFor([&out] { return out.has_value(); }, kWaitMs));
        return std::move(*out);
    };

    const auto tRes = exec(u"set_timer"_s, {{u"duration"_s, u"10m"_s}, {u"label"_s, u"Pomodoro"_s}});
    REQUIRE(tRes.isOk());
    CHECK(tRes.value().text.contains(u"Pomodoro"_s));

    const auto rRes = exec(u"add_reminder"_s, {{u"text"_s, u"Deploy release"_s}, {u"when"_s, u"in 30m"_s}});
    REQUIRE(rRes.isOk());

    const auto cronRes = exec(u"add_routine"_s, {{u"schedule"_s, u"09:00"_s},
                                                 {u"label"_s, u"Morning digest"_s},
                                                 {u"action"_s, u"prompt"_s},
                                                 {u"payload"_s, u"Summarize build logs"_s}});
    REQUIRE(cronRes.isOk());

    const auto watchRes = exec(u"add_watcher"_s, {{u"kind"_s, u"battery"_s}, {u"threshold"_s, 15}});
    REQUIRE(watchRes.isOk());

    const auto listRes = exec(u"list_proactive"_s, {});
    REQUIRE(listRes.isOk());
    CHECK(listRes.value().text.contains(u"Pomodoro"_s));
    CHECK(listRes.value().text.contains(u"Deploy release"_s));
    CHECK(listRes.value().text.contains(u"Morning digest"_s));
    CHECK(rig.proactive.items().size() == 4);

    REQUIRE(exec(u"cancel_timer"_s, {{u"target"_s, u"Pomodoro"_s}}).isOk());
    CHECK(rig.proactive.items().size() == 3);

    REQUIRE(exec(u"remove_proactive"_s, {{u"target"_s, u"Morning digest"_s}}).isOk());
    CHECK(rig.proactive.items().size() == 2);
}
