// Assistant 2.0 — Pillar 3 verification suite:
// 1. Active-Window Awareness (AT-SPI on Linux / Win32 probe abstraction) + PrivacyShield redaction + Settings toggle
// 2. MemoryStore categories, pins, legacy memory.json backward-compatibility, MemorySettingsPage, and per-request Okapi BM25 ranking
// 3. Full English + Roman-Urdu + Urdu Nastaliq zero-AI fast-path intents (timers, reminders, sessions, apps, audio, media, screen, memory)
//    plus bilingual compound command chaining & negative ordinary-chat guards

#include "app/AppController.h"
#include "app/MemorySettingsPage.h"
#include "app/QuickAssistPalette.h"
#include "core/agent/ActiveWindowContext.h"
#include "core/ai/ProviderRegistry.h"
#include "core/audit/AuditLog.h"
#include "core/config/ConfigStore.h"
#include "core/intent/IntentRouter.h"
#include "core/intent/MemoryIntents.h"
#include "core/intent/MissionIntents.h"
#include "core/intent/PcIntents.h"
#include "core/intent/ProactiveIntents.h"
#include "core/memory/MemoryStore.h"
#include "core/memory/MemoryTools.h"
#include "core/policy/PanicController.h"
#include "core/policy/PolicyEngine.h"
#include "core/proactive/ProactiveEngine.h"
#include "core/proactive/ProactiveTools.h"
#include "core/session/SessionStore.h"
#include "core/tools/FunctionTool.h"
#include "core/tools/ToolExecutor.h"
#include "core/tools/ToolRegistry.h"
#include "system/a11y/ActiveWindowTracker.h"

#include "FakeScreenReader.h"
#include "QtStringMakers.h"
#include "ScriptedProvider.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QListWidget>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

constexpr int kWaitMs = 5'000;

class FakeAppCatalog : public IAppCatalog {
public:
    double score(const QString &query) const override { return scores.value(query.toLower(), 0.0); }
    QHash<QString, double> scores{
        {u"firefox"_s, 1.0},
        {u"chrome"_s, 1.0},
        {u"terminal"_s, 1.0},
        {u"code"_s, 1.0},
    };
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

struct Pillar3Rig {
    Pillar3Rig()
        : configStore(dir.filePath(u"config.json"_s)),
          audit(dir.filePath(u"audit.jsonl"_s)),
          executor(&tools, &policy, &audit),
          router([this](const QString &tool) { return tools.contains(tool); }),
          memory(dir.filePath(u"memory.json"_s)),
          sessions(dir.filePath(u"sessions.json"_s)),
          proactive(dir.filePath(u"proactive.json"_s)),
          tracker(&fakeReader) {
        REQUIRE(memory.load().isOk());
        REQUIRE(sessions.load().isOk());
        REQUIRE(proactive.load().isOk());

        // Register fast-path PC, Memory, and Proactive tools
        tools.add(FunctionTool::sync(
            ToolSpec{u"open_app"_s, u"Open app"_s,
                     schema::object({{u"name"_s, schema::string(u"App"_s)}}, {u"name"_s})},
            [this](const QJsonObject &args) -> Result<ToolResult> {
                const QString app = args.value(u"name"_s).toString();
                executedTools.append(u"open_app:"_s + app);
                return ToolResult{u"Opened "_s + app, std::nullopt};
            }));
        tools.add(FunctionTool::sync(
            ToolSpec{u"close_app"_s, u"Close app"_s,
                     schema::object({{u"name"_s, schema::string(u"App"_s)}}, {u"name"_s})},
            [this](const QJsonObject &args) -> Result<ToolResult> {
                const QString app = args.value(u"name"_s).toString();
                executedTools.append(u"close_app:"_s + app);
                return ToolResult{u"Closed "_s + app, std::nullopt};
            }));
        tools.add(FunctionTool::sync(
            ToolSpec{u"set_volume"_s, u"Set volume"_s, schema::object()},
            [this](const QJsonObject &args) -> Result<ToolResult> {
                if (args.contains(u"level"_s)) {
                    executedTools.append(u"set_volume:"_s + QString::number(args.value(u"level"_s).toInt()));
                } else {
                    executedTools.append(u"change_volume:"_s + QString::number(args.value(u"change"_s).toInt()));
                }
                return ToolResult{u"Volume updated"_s, std::nullopt};
            }));
        tools.add(FunctionTool::sync(
            ToolSpec{u"mute"_s, u"Mute"_s, schema::object()},
            [this](const QJsonObject &args) -> Result<ToolResult> {
                executedTools.append(args.value(u"muted"_s).toBool() ? u"mute:on"_s : u"mute:off"_s);
                return ToolResult{u"Mute toggled"_s, std::nullopt};
            }));
        tools.add(FunctionTool::sync(
            ToolSpec{u"media_control"_s, u"Media"_s, schema::object()},
            [this](const QJsonObject &args) -> Result<ToolResult> {
                executedTools.append(u"media:"_s + args.value(u"action"_s).toString());
                return ToolResult{u"Media updated"_s, std::nullopt};
            }));
        tools.add(FunctionTool::sync(
            ToolSpec{u"take_screenshot"_s, u"Screenshot"_s, schema::object(), /*mutating=*/false},
            [this](const QJsonObject &) -> Result<ToolResult> {
                executedTools.append(u"take_screenshot"_s);
                return ToolResult{u"Screenshot captured"_s, std::nullopt};
            }));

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
        cfg.agent.activeWindowAwareness = true;

        syncMemoryTools(tools, &memory, cfg.memory);
        registerProactiveTools(tools, &proactive);

        router.add(std::make_unique<ControlIntent>());
        router.add(std::make_unique<TaskIntent>());
        router.add(std::make_unique<MemoryIntent>());
        router.add(std::make_unique<ProactiveIntent>());
        router.add(std::make_unique<MediaIntent>());
        router.add(std::make_unique<AudioIntent>());
        router.add(std::make_unique<ScreenIntent>());
        router.add(std::make_unique<AppIntent>(&catalog));
        router.add(std::make_unique<InputIntent>());

        providers.registerKind(u"scripted"_s,
                               [this](const ProviderConfig &, HttpClient *) -> std::unique_ptr<IAiProvider> {
                                   return std::make_unique<QueuedProvider>(&replies, &allRequests);
                               });

        controller = std::make_unique<AppController>(
            AppServices{
                .store = &configStore,
                .providers = &providers,
                .tools = &tools,
                .executor = &executor,
                .router = &router,
                .panic = &panic,
                .policy = &policy,
                .memory = &memory,
                .sessions = &sessions,
                .proactive = &proactive,
                .activeWindow = [this] { return tracker.current(); },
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
    FakeAppCatalog catalog;
    IntentRouter router;
    PanicController panic;
    MemoryStore memory;
    SessionStore sessions;
    ProactiveEngine proactive;
    test::FakeScreenReader fakeReader;
    ActiveWindowTracker tracker;
    QStringList executedTools;
    QList<test::ScriptedProvider::Reply> replies;
    QList<ChatRequest> allRequests;
    std::unique_ptr<AppController> controller;
};

} // namespace

TEST_CASE("ActiveWindowTracker tracks AT-SPI/Win32 foreground windows, enforces PrivacyShield redaction, and respects Settings toggle",
          "[pillar3][activewindow]") {
    Pillar3Rig rig;
    QString probedApp = u"Visual Studio Code"_s;
    QString probedTitle = u"CMakeLists.txt - Ai Assistant"_s;
    rig.tracker.setProbe([&probedApp, &probedTitle](ActiveWindowTracker::ProbeCallback done) {
        done(probedApp, probedTitle);
    });
    rig.tracker.setBlockedApps({u"PayrollPortal"_s});
    rig.tracker.setEnabled(true);

    // 1. Normal coding window is tracked and injected into AppController's system prompt
    CHECK(rig.tracker.current().appName == u"Visual Studio Code"_s);
    CHECK(rig.tracker.current().windowTitle == u"CMakeLists.txt - Ai Assistant"_s);
    CHECK_FALSE(rig.tracker.current().sensitive);

    rig.replies = {test::ScriptedProvider::Reply{u"Looking at CMakeLists.txt."_s, {}, {}}};
    rig.controller->submit(u"Explain this build file"_s, u"gui"_s);
    REQUIRE(QTest::qWaitFor([&rig] { return !rig.controller->isBusy(); }, kWaitMs));
    REQUIRE(!rig.allRequests.isEmpty());
    REQUIRE(!rig.allRequests.last().messages.isEmpty());
    CHECK(rig.allRequests.last().messages.first().role == Role::System);
    CHECK(rig.allRequests.last().messages.first().text.contains(u"Visual Studio Code — \"CMakeLists.txt - Ai Assistant\""_s));

    // 2. Focusing Nexa itself preserves the previous non-Nexa foreground app context!
    probedApp = u"nexa-assistant"_s;
    probedTitle = u"Nexa"_s;
    rig.tracker.probeNow();
    CHECK(rig.tracker.current().appName == u"Visual Studio Code"_s);

    // 3. Password manager / private browser / .env secrets / custom blocked app are redacted in RAM!
    for (const auto &[sensApp, sensTitle] : QList<std::pair<QString, QString>>{
             {u"Bitwarden"_s, u"Production AWS Vault — Master Entry"_s},
             {u"Firefox"_s, u" Tax Return (Private Browsing)"_s},
             {u"nvim"_s, u"~/.env.production - NVIM"_s},
             {u"Chrome"_s, u"PayrollPortal — Q4 Salaries"_s},
         }) {
        INFO(sensApp.toStdString() << " :: " << sensTitle.toStdString());
        probedApp = sensApp;
        probedTitle = sensTitle;
        rig.tracker.probeNow();
        CHECK(rig.tracker.current().sensitive);
        CHECK(rig.tracker.current().appName.isEmpty());
        CHECK(rig.tracker.current().windowTitle.isEmpty());

        const QString promptLine = ActiveWindowContext::promptSentence(rig.tracker.current());
        CHECK(promptLine.contains(u"redacted by Privacy Shield"_s));
        CHECK_FALSE(promptLine.contains(u"AWS Vault"_s));
        CHECK_FALSE(promptLine.contains(u"Tax Return"_s));
        CHECK_FALSE(promptLine.contains(u".env.production"_s));
        CHECK_FALSE(promptLine.contains(u"Q4 Salaries"_s));
    }

    // 4. Linux AT-SPI IScreenReader::appsForScope("windows") path works end-to-end when no custom probe is set!
#ifndef Q_OS_WIN
    ActiveWindowTracker atspiTracker(&rig.fakeReader);
    atspi::Node activeWin;
    activeWin.ref = {u":1.42"_s, u"/org/a11y/atspi/accessible/1"_s};
    activeWin.name = u"Terminal — ~/Ai Assistant"_s;
    activeWin.role = uint(atspi::Role::Frame);
    activeWin.states = (quint64(1) << int(atspi::State::Active)) | (quint64(1) << int(atspi::State::Showing))
                       | (quint64(1) << int(atspi::State::Visible));
    rig.fakeReader.scripted = {AtspiApp{.name = u"GNOME Terminal"_s, .nodes = {activeWin}}};
    atspiTracker.setEnabled(true);
    CHECK(atspiTracker.current().appName == u"GNOME Terminal"_s);
    CHECK(atspiTracker.current().windowTitle == u"Terminal — ~/Ai Assistant"_s);
#endif

    // 5. Customizable Settings toggle turns Active-Window Awareness off completely!
    probedApp = u"Visual Studio Code"_s;
    probedTitle = u"main.cc"_s;
    rig.tracker.probeNow();
    REQUIRE_FALSE(rig.tracker.current().isEmpty());

    Config updated = rig.controller->config();
    updated.agent.activeWindowAwareness = false;
    rig.controller->updateConfig(updated);
    CHECK(rig.controller->activeWindowInfo().isEmpty());

    rig.replies = {test::ScriptedProvider::Reply{u"No window context leaked."_s, {}, {}}};
    rig.controller->submit(u"Hello again"_s, u"gui"_s);
    REQUIRE(QTest::qWaitFor([&rig] { return !rig.controller->isBusy(); }, kWaitMs));
    REQUIRE(!rig.allRequests.last().messages.isEmpty());
    CHECK_FALSE(rig.allRequests.last().messages.first().text.contains(u"Active foreground window"_s));

    rig.tracker.setEnabled(false);
    CHECK(rig.tracker.current().isEmpty());
}

TEST_CASE("MemoryStore supports legacy memory.json, categories, pins, MemorySettingsPage, and per-request Okapi BM25 ranking",
          "[pillar3][memory]") {
    QTemporaryDir dir;
    const QString path = dir.filePath(u"memory.json"_s);

    // 1. Legacy version-1 memory.json without category or pinned fields loads seamlessly
    {
        QFile legacy(path);
        REQUIRE(legacy.open(QIODevice::WriteOnly));
        const QJsonObject legacyRoot{
            {u"version"_s, 1},
            {u"entries"_s, QJsonArray{
                               QJsonObject{
                                   {u"id"_s, u"m100001"_s},
                                   {u"text"_s, u"Legacy fact from v1 memory file"_s},
                                   {u"origin"_s, u"asked"_s},
                                   {u"created"_s, u"2026-11-01T10:00:00.000"_s},
                                   {u"updated"_s, u"2026-11-01T10:00:00.000"_s},
                               },
                           }},
        };
        legacy.write(QJsonDocument(legacyRoot).toJson());
    }

    MemoryStore store(path);
    REQUIRE(store.load().isOk());
    REQUIRE(store.entries().size() == 1);
    CHECK(store.entries().first().category == u"general"_s);
    CHECK_FALSE(store.entries().first().pinned);

    // 2. Save categorized & pinned facts, plus 25 filler facts so total size exceeds a tight prompt budget
    const auto pinnedPref =
        store.remember(u"Always use Ninja and C++20 for builds"_s, u"asked"_s, u"preference"_s, /*pinned=*/true);
    REQUIRE(pinnedPref.isOk());
    CHECK(pinnedPref.value().pinned);
    CHECK(pinnedPref.value().category == u"preference"_s);

    const auto targetWork = store.remember(
        u"Our PostgreSQL staging database runs on port 5439 in Docker"_s, u"asked"_s, u"work"_s, /*pinned=*/false);
    REQUIRE(targetWork.isOk());

    for (int i = 1; i <= 25; ++i) {
        REQUIRE(store.remember(u"Unrelated daily journal note number %1 about groceries and cycling"_s.arg(i),
                               u"learned"_s, u"routine"_s)
                    .isOk());
    }

    // 3. BM25 scoring & category-filtered search
    CHECK(store.bm25Score(u"PostgreSQL Docker port"_s, targetWork.value())
          > store.bm25Score(u"PostgreSQL Docker port"_s, store.entries().last()));
    const QList<MemoryEntry> workOnly = store.search(u""_s, 10, u"work"_s);
    REQUIRE(workOnly.size() == 1);
    CHECK(workOnly.first().id == targetWork.value().id);

    // 4. Constrained budget (180 chars): without query, newest filler notes follow the pinned preference;
    // WITH a query about PostgreSQL Docker port, BM25 surfaces the older PostgreSQL fact right below the pinned fact!
    const QString unqueriedPrompt = store.promptSection(180);
    CHECK(unqueriedPrompt.contains(u"[pinned, preference] Always use Ninja and C++20 for builds"_s));
    CHECK_FALSE(unqueriedPrompt.contains(u"PostgreSQL staging database"_s));

    const QString queriedPrompt = store.promptSection(u"How do I connect to the PostgreSQL staging port in Docker?"_s, 180);
    CHECK(queriedPrompt.contains(u"[pinned, preference] Always use Ninja and C++20 for builds"_s));
    CHECK(queriedPrompt.contains(u"[work] Our PostgreSQL staging database runs on port 5439 in Docker"_s));
    CHECK(queriedPrompt.indexOf(u"Always use Ninja"_s) < queriedPrompt.indexOf(u"PostgreSQL staging"_s));

    // 5. Disk reload + MemorySettingsPage pin/category edits
    MemoryStore reloaded(path);
    REQUIRE(reloaded.load().isOk());
    CHECK(reloaded.entries().size() == store.entries().size());

    MemoryConfig memCfg;
    MemorySettingsPage page(memCfg, &reloaded);
    auto *list = page.findChild<QListWidget *>();
    REQUIRE(list != nullptr);
    list->setCurrentRow(0); // Legacy fact
    for (QPushButton *btn : page.findChildren<QPushButton *>()) {
        if (btn->isCheckable()) {
            btn->click(); // Pin row 0!
            break;
        }
    }
    REQUIRE(page.applyEdits().isOk());
    CHECK(reloaded.entries().first().pinned);
}

TEST_CASE("Bilingual English & Roman-Urdu/Urdu zero-AI fast-path intents and compound chaining work without false positives",
          "[pillar3][intents][bilingual]") {
    Pillar3Rig rig;

    // 1. Timers (English, Roman-Urdu, Urdu Nastaliq)
    {
        const auto enTimer = rig.router.route(u"set a timer for 5 minutes for green tea"_s);
        REQUIRE(enTimer.has_value());
        CHECK(enTimer->toolName == u"set_timer"_s);
        CHECK(enTimer->arguments.value(u"duration_seconds"_s).toInt() == 300);
        CHECK(enTimer->arguments.value(u"label"_s).toString() == u"green tea"_s);

        const auto ruTimer = rig.router.route(u"Nexa zara chai ke liye paanch minute ka timer lagao shukriya"_s);
        REQUIRE(ruTimer.has_value());
        CHECK(ruTimer->toolName == u"set_timer"_s);
        CHECK(ruTimer->arguments.value(u"duration_seconds"_s).toInt() == 300);
        CHECK(ruTimer->arguments.value(u"label"_s).toString().toLower() == u"chai"_s);

        const auto urTimer = rig.router.route(u"چائے کے لیے دس منٹ کا ٹائمر لگاؤ"_s);
        REQUIRE(urTimer.has_value());
        CHECK(urTimer->toolName == u"set_timer"_s);
        CHECK(urTimer->arguments.value(u"duration_seconds"_s).toInt() == 600);
        CHECK(urTimer->arguments.value(u"label"_s).toString() == u"چائے"_s);

        CHECK(rig.router.route(u"sab timer band karo"_s)->toolName == u"cancel_timer"_s);
        CHECK(rig.router.route(u"ٹائمر دکھاؤ"_s)->toolName == u"list_proactive"_s);
    }

    // 2. Reminders (English, Roman-Urdu, Urdu Nastaliq)
    {
        const auto enRem = rig.router.route(u"remind me in 20 minutes to check the deployment"_s);
        REQUIRE(enRem.has_value());
        CHECK(enRem->toolName == u"add_reminder"_s);
        CHECK(enRem->arguments.value(u"in_seconds"_s).toInt() == 1200);
        CHECK(enRem->arguments.value(u"text"_s).toString() == u"check the deployment"_s);

        const auto ruRem = rig.router.route(u"15 minute baad mujhe yaad dilana ke standup meeting hai"_s);
        REQUIRE(ruRem.has_value());
        CHECK(ruRem->toolName == u"add_reminder"_s);
        CHECK(ruRem->arguments.value(u"in_seconds"_s).toInt() == 900);
        CHECK(ruRem->arguments.value(u"text"_s).toString() == u"standup meeting hai"_s);

        const auto urRem = rig.router.route(u"بیس منٹ بعد مجھے یاد دلانا نماز پڑھنی ہے"_s);
        REQUIRE(urRem.has_value());
        CHECK(urRem->toolName == u"add_reminder"_s);
        CHECK(urRem->arguments.value(u"in_seconds"_s).toInt() == 1200);
        CHECK(urRem->arguments.value(u"text"_s).toString() == u"نماز پڑھنی ہے"_s);
    }

    // 3. Session History & Quick Assist controls (EN + Roman-Urdu + Urdu Nastaliq)
    {
        CHECK(rig.router.route(u"new chat"_s)->control == Control::NewSession);
        CHECK(rig.router.route(u"nayi chat shuru karo"_s)->control == Control::NewSession);
        CHECK(rig.router.route(u"نئی چیٹ"_s)->control == Control::NewSession);
        CHECK(rig.router.route(u"purani chats dikhao"_s)->control == Control::ListSessions);
        CHECK(rig.router.route(u"چیٹ ہسٹری دکھاؤ"_s)->control == Control::ListSessions);

        const auto sw = rig.router.route(u"Multan wali chat kholo"_s);
        REQUIRE(sw.has_value());
        CHECK(sw->control == Control::SwitchSession);
        CHECK(sw->target == u"Multan"_s);

        CHECK(rig.router.route(u"open quick assist"_s)->control == Control::QuickAssist);
    }

    // 4. Bilingual Apps, Audio, Media, Screen & Memory
    {
        CHECK(rig.router.route(u"firefox kholo"_s)->toolName == u"open_app"_s);
        CHECK(rig.router.route(u"chrome کھولو"_s)->toolName == u"open_app"_s);
        CHECK(rig.router.route(u"terminal band karo"_s)->toolName == u"close_app"_s);
        CHECK(rig.router.route(u"awaaz 40 karo"_s)->arguments.value(u"level"_s).toInt() == 40);
        CHECK(rig.router.route(u"آواز بڑھاؤ"_s)->arguments.value(u"change"_s).toInt() == 10);
        CHECK(rig.router.route(u"میوٹ کرو"_s)->arguments.value(u"muted"_s).toBool());
        CHECK(rig.router.route(u"gaana chalao"_s)->arguments.value(u"action"_s).toString() == u"play"_s);
        CHECK(rig.router.route(u"اگلا گانا"_s)->arguments.value(u"action"_s).toString() == u"next"_s);
        CHECK(rig.router.route(u"اسکرین شیئر کرو"_s)->shareScreen == true);
        CHECK(rig.router.route(u"میری اسکرین پر کیا ہے"_s)->toolName == u"take_screenshot"_s);

        // Remember with category & pin, plus Roman-Urdu/Urdu memory
        const auto pinMem = rig.router.route(u"pin and remember [work] that our release branch is 2.0"_s);
        REQUIRE(pinMem.has_value());
        CHECK(pinMem->toolName == u"remember"_s);
        CHECK(pinMem->arguments.value(u"category"_s).toString() == u"work"_s);
        CHECK(pinMem->arguments.value(u"pinned"_s).toBool());

        const auto urMem = rig.router.route(u"یاد رکھو کہ میرا دفتر ملتان میں ہے"_s);
        REQUIRE(urMem.has_value());
        CHECK(urMem->toolName == u"remember"_s);
        CHECK(urMem->arguments.value(u"text"_s).toString() == u"میرا دفتر ملتان میں ہے"_s);
        CHECK(rig.router.route(u"میرے بارے میں کیا یاد ہے"_s)->toolName == u"search_memory"_s);
    }

    // 5. Negative tests: ordinary chat & ambiguous phrases MUST NOT be swallowed by fast-path!
    for (const QString &chat : {
             u"explain selection sort in C++"_s,
             u"what is a hardware timer interrupt in Linux?"_s,
             u"remind me that time we went to Lahore?"_s,
             u"bhool jao isse"_s,
             u"unknownsuperapp kholo"_s,
             u"how does chat history sync work internally?"_s,
         }) {
        INFO("Negative phrase: " << chat.toStdString());
        CHECK_FALSE(rig.router.route(chat).has_value());
    }

    // 6. Bilingual Compound Command Chaining (0 LLM calls for pure chains, prefix-exec + agentTail for hybrid!)
    {
        const auto pureChain =
            rig.router.routeCompound(u"firefox kholo aur awaaz 35 karo aur phir 5 minute ka timer lagao"_s);
        REQUIRE(pureChain.has_value());
        CHECK(pureChain->agentTail.isEmpty());
        REQUIRE(pureChain->steps.size() == 3);
        CHECK(pureChain->steps.at(0).toolName == u"open_app"_s);
        CHECK(pureChain->steps.at(1).toolName == u"set_volume"_s);
        CHECK(pureChain->steps.at(2).toolName == u"set_timer"_s);

        // Execute the 3-step Roman-Urdu compound command through AppController with ZERO scripted AI replies!
        rig.controller->submit(u"firefox kholo aur awaaz 35 karo aur phir 5 minute ka timer lagao"_s, u"gui"_s);
        REQUIRE(QTest::qWaitFor([&rig] { return !rig.controller->isBusy(); }, kWaitMs));
        CHECK(rig.allRequests.isEmpty()); // 0 LLM calls!
        CHECK(rig.executedTools == QStringList{u"open_app:firefox"_s, u"set_volume:35"_s});
        REQUIRE(rig.proactive.items().size() == 1);
        CHECK(rig.proactive.items().first().durationSec == 300);

        // Urdu Nastaliq compound chain + trailing verbatim memory containing "and"
        const auto urChain = rig.router.routeCompound(u"chrome کھولو اور آواز 50 کرو"_s);
        REQUIRE(urChain.has_value());
        CHECK(urChain->agentTail.isEmpty());
        REQUIRE(urChain->steps.size() == 2);

        const auto verbatimTailChain =
            rig.router.routeCompound(u"open chrome and remember that Sara and Ali live in Lahore"_s);
        REQUIRE(verbatimTailChain.has_value());
        CHECK(verbatimTailChain->agentTail.isEmpty());
        REQUIRE(verbatimTailChain->steps.size() == 2);
        CHECK(verbatimTailChain->steps.at(0).toolName == u"open_app"_s);
        CHECK(verbatimTailChain->steps.at(1).toolName == u"remember"_s);
        CHECK(verbatimTailChain->steps.at(1).arguments.value(u"text"_s).toString() == u"Sara and Ali live in Lahore"_s);

        // Verbatim middle clause followed by another fast-path tool + multi-span reminder with "and" + single-verbatim guard
        const auto verbatimMidChain = rig.router.routeCompound(
            u"open chrome and remember that Sara and Ali live in Lahore and set volume to 30"_s);
        REQUIRE(verbatimMidChain.has_value());
        CHECK(verbatimMidChain->agentTail.isEmpty());
        REQUIRE(verbatimMidChain->steps.size() == 3);
        CHECK(verbatimMidChain->steps.at(0).toolName == u"open_app"_s);
        CHECK(verbatimMidChain->steps.at(1).toolName == u"remember"_s);
        CHECK(verbatimMidChain->steps.at(1).arguments.value(u"text"_s).toString() == u"Sara and Ali live in Lahore"_s);
        CHECK(verbatimMidChain->steps.at(2).toolName == u"set_volume"_s);
        CHECK(verbatimMidChain->steps.at(2).arguments.value(u"level"_s).toInt() == 30);

        const auto verbatimRemindChain =
            rig.router.routeCompound(u"open chrome and remind me to buy milk and bread in 10 minutes"_s);
        REQUIRE(verbatimRemindChain.has_value());
        CHECK(verbatimRemindChain->agentTail.isEmpty());
        REQUIRE(verbatimRemindChain->steps.size() == 2);
        CHECK(verbatimRemindChain->steps.at(1).toolName == u"add_reminder"_s);
        CHECK(verbatimRemindChain->steps.at(1).arguments.value(u"text"_s).toString() == u"buy milk and bread"_s);
        CHECK(verbatimRemindChain->steps.at(1).arguments.value(u"in_seconds"_s).toInt() == 600);

        const auto verbatimThenAgent = rig.router.routeCompound(
            u"open chrome and remember that Sara and Ali live in Lahore, then explain why CMake failed"_s);
        REQUIRE(verbatimThenAgent.has_value());
        REQUIRE(verbatimThenAgent->steps.size() == 2);
        CHECK(verbatimThenAgent->steps.at(1).arguments.value(u"text"_s).toString() == u"Sara and Ali live in Lahore"_s);
        CHECK(verbatimThenAgent->agentTail == u"explain why CMake failed"_s);

        CHECK_FALSE(rig.router.routeCompound(u"remember that Sara and Ali live in Lahore"_s).has_value());

        // Hybrid fast-path prefix + Agent tail in Roman-Urdu
        const auto hybrid =
            rig.router.routeCompound(u"terminal kholo aur phir explain why CMake failed to find Catch2"_s);
        REQUIRE(hybrid.has_value());
        REQUIRE(hybrid->steps.size() == 1);
        CHECK(hybrid->steps.first().toolName == u"open_app"_s);
        CHECK(hybrid->agentTail == u"explain why CMake failed to find Catch2"_s);
    }
}
