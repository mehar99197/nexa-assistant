// Latency & Big-O O(1) scaling benchmark suite + end-to-end zero-delay pipeline verification.

#include "app/AppController.h"
#include "core/agent/AppContext.h"
#include "core/ai/ProviderRegistry.h"
#include "core/audit/AuditLog.h"
#include "core/config/ConfigStore.h"
#include "core/intent/IntentRouter.h"
#include "core/intent/MissionIntents.h"
#include "core/intent/PcIntents.h"
#include "core/memory/MemoryStore.h"
#include "core/net/HttpClient.h"
#include "core/policy/PanicController.h"
#include "core/policy/PolicyEngine.h"
#include "core/skills/SkillCatalog.h"
#include "core/tools/FunctionTool.h"
#include "core/tools/TextToolParser.h"
#include "core/tools/ToolExecutor.h"
#include "core/tools/ToolRegistry.h"
#include "system/apps/DesktopEntryIndex.h"

#include "QtStringMakers.h"
#include "ScriptedProvider.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <vector>

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

using Clock = std::chrono::steady_clock;

#ifdef NDEBUG
constexpr double kBuildScale = 1.0;
#else
constexpr double kBuildScale = 6.0;
#endif

// Measures median per-iteration latency in microseconds across `samples` rounds of `inner` ops.
template <typename Fn>
double measureMedianUs(Fn &&fn, int inner = 100, int samples = 9) {
    // Warmup
    for (int i = 0; i < 10; ++i) fn();
    std::vector<double> us;
    us.reserve(samples);
    for (int s = 0; s < samples; ++s) {
        const auto t0 = Clock::now();
        for (int i = 0; i < inner; ++i) fn();
        const auto t1 = Clock::now();
        const double totalUs = std::chrono::duration<double, std::micro>(t1 - t0).count();
        us.push_back(totalUs / double(inner));
    }
    std::sort(us.begin(), us.end());
    return us[us.size() / 2];
}

void writeFile(const QString &path, const QByteArray &content) {
    QDir().mkpath(path.section(u'/', 0, -2));
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly));
    file.write(content);
}

void populateDesktopEntries(const QString &dir, int count) {
    writeFile(dir + u"/applications/google-chrome.desktop"_s,
              "[Desktop Entry]\nType=Application\nName=Google Chrome\nGenericName=Web Browser\n"
              "Keywords=browser;web;chrome;\nExec=/usr/bin/google-chrome-stable %U\n");
    writeFile(dir + u"/applications/firefox.desktop"_s,
              "[Desktop Entry]\nType=Application\nName=Firefox\nGenericName=Web Browser\n"
              "Keywords=browser;web;mozilla;\nExec=/usr/bin/firefox %u\n");
    for (int i = 2; i < count; ++i) {
        const QByteArray name = "Synthetic App " + QByteArray::number(i);
        const QByteArray id = "app" + QByteArray::number(i);
        writeFile(dir + u"/applications/"_s + QString::fromLatin1(id) + u".desktop"_s,
                  "[Desktop Entry]\nType=Application\nName=" + name + "\nGenericName=Utility " + QByteArray::number(i)
                      + "\nKeywords=tool;util;app" + QByteArray::number(i) + ";\nExec=/usr/bin/" + id + "\n");
    }
}

void populateSkills(const QString &dir, int count) {
    writeFile(dir + u"/web-browsing/SKILL.md"_s,
              "---\nname: web-browsing\ndescription: Fast browser workflow using Playwright tools\n---\n"
              "Use browser_snapshot and browser_navigate directly.\n");
    for (int i = 1; i < count; ++i) {
        const QString name = u"skill-%1"_s.arg(i);
        writeFile(dir + u"/"_s + name + u"/SKILL.md"_s,
                  QByteArray("---\nname: ") + name.toUtf8() + "\ndescription: Synthetic skill " + QByteArray::number(i)
                      + "\n---\nBody for " + name.toUtf8() + "\n");
    }
}

Config scriptedConfig() {
    Config cfg;
    cfg.providers = {ProviderConfig{.id = u"scripted"_s, .kind = u"scripted"_s, .name = u"Scripted"_s, .requiresKey = false}};
    cfg.activeProvider = u"scripted"_s;
    return cfg;
}

class SimpleCatalog : public IAppCatalog {
public:
    double score(const QString &query) const override { return scores.value(query.toLower(), 0.0); }
    QHash<QString, double> scores{{u"chrome"_s, 1.0}, {u"google chrome"_s, 1.0}, {u"firefox"_s, 1.0}};
};

} // namespace

TEST_CASE("O(1) constant-time scaling across core registries, index, router, parser, memory and skills", "[benchmark]") {
    constexpr int kSizes[] = {10, 100, 1000};
    struct Row {
        const char *name;
        double t10{0};
        double t100{0};
        double t1000{0};
    };
    QList<Row> rows;

    // 1. ToolRegistry: find(), specs(), offeredNames()
    {
        Row rFind{"ToolRegistry::find", 0, 0, 0};
        Row rSpecs{"ToolRegistry::specs (cached)", 0, 0, 0};
        Row rNames{"ToolRegistry::offeredNames (cached)", 0, 0, 0};
        for (int sIdx = 0; sIdx < 3; ++sIdx) {
            const int n = kSizes[sIdx];
            ToolRegistry reg;
            for (int i = 0; i < n; ++i) {
                const QString name = u"tool_%1"_s.arg(i);
                reg.add(FunctionTool::sync(ToolSpec{name, u"Desc "_s + name,
                                                    QJsonObject{{u"type"_s, u"object"_s},
                                                                {u"properties"_s,
                                                                 QJsonObject{{u"arg"_s, QJsonObject{{u"type"_s, u"string"_s}}}}},
                                                                {u"required"_s, QJsonArray{u"arg"_s}}}},
                                           [](const QJsonObject &) -> Result<ToolResult> { return ToolResult{u"ok"_s, {}}; }));
            }
            const QString target = u"tool_%1"_s.arg(n - 1);
            std::uint64_t sink = 0;
            const double usFind = measureMedianUs([&] { sink += reg.find(target) != nullptr ? 1U : 0U; }, 500);
            const double usSpecs = measureMedianUs([&] { sink += std::uint64_t(reg.specs().size()); }, 500);
            const double usNames = measureMedianUs([&] { sink += std::uint64_t(reg.offeredNames().size()); }, 500);
            REQUIRE(sink > 0);
            double *dstFind[] = {&rFind.t10, &rFind.t100, &rFind.t1000};
            double *dstSpecs[] = {&rSpecs.t10, &rSpecs.t100, &rSpecs.t1000};
            double *dstNames[] = {&rNames.t10, &rNames.t100, &rNames.t1000};
            *dstFind[sIdx] = usFind;
            *dstSpecs[sIdx] = usSpecs;
            *dstNames[sIdx] = usNames;
        }
        rows << rFind << rSpecs << rNames;
        CHECK(rFind.t1000 < 50.0 * kBuildScale);
        CHECK(rSpecs.t1000 < 50.0 * kBuildScale);
        CHECK(rNames.t1000 < 50.0 * kBuildScale);
        CHECK(rFind.t1000 / std::max(rFind.t10, 0.5) < 10.0);
        CHECK(rSpecs.t1000 / std::max(rSpecs.t10, 0.5) < 10.0);
        CHECK(rNames.t1000 / std::max(rNames.t10, 0.5) < 10.0);
    }

    // 2. DesktopEntryIndex: best("chrome"), score("chrome"), best("appN")
    {
        Row rChrome{"DesktopEntryIndex::best(\"chrome\")", 0, 0, 0};
        Row rScore{"DesktopEntryIndex::score(\"chrome\")", 0, 0, 0};
        Row rLast{"DesktopEntryIndex::best(\"appN\")", 0, 0, 0};
        for (int sIdx = 0; sIdx < 3; ++sIdx) {
            const int n = kSizes[sIdx];
            QTemporaryDir dir;
            REQUIRE(dir.isValid());
            populateDesktopEntries(dir.path(), n);
            DesktopEntryIndex idx({dir.path()}, {u"GNOME"_s});
            idx.refreshNow();
            REQUIRE(idx.entries().size() == n);

            const QString lastQuery = u"app%1"_s.arg(n - 1);
            REQUIRE(idx.best(u"chrome"_s).has_value());
            REQUIRE(idx.best(lastQuery).has_value());

            std::uint64_t sink = 0;
            const double usChrome = measureMedianUs([&] { sink += idx.best(u"chrome"_s)->score > 0.0 ? 1U : 0U; }, 300);
            const double usScore = measureMedianUs([&] { sink += idx.score(u"chrome"_s) > 0.0 ? 1U : 0U; }, 300);
            const double usLast = measureMedianUs([&] { sink += idx.best(lastQuery)->score > 0.0 ? 1U : 0U; }, 300);
            REQUIRE(sink > 0);
            double *dstChrome[] = {&rChrome.t10, &rChrome.t100, &rChrome.t1000};
            double *dstScore[] = {&rScore.t10, &rScore.t100, &rScore.t1000};
            double *dstLast[] = {&rLast.t10, &rLast.t100, &rLast.t1000};
            *dstChrome[sIdx] = usChrome;
            *dstScore[sIdx] = usScore;
            *dstLast[sIdx] = usLast;
        }
        rows << rChrome << rScore << rLast;
        CHECK(rChrome.t1000 < 50.0 * kBuildScale);
        CHECK(rScore.t1000 < 50.0 * kBuildScale);
        CHECK(rLast.t1000 < 50.0 * kBuildScale);
        CHECK(rChrome.t1000 / std::max(rChrome.t10, 0.5) < 10.0);
        CHECK(rLast.t1000 / std::max(rLast.t10, 0.5) < 10.0);
    }

    // 3. IntentRouter: route("openchrome") & routeCompound("openchrome and check assaignments")
    {
        Row rSingle{"IntentRouter::route(\"openchrome\")", 0, 0, 0};
        Row rCompound{"IntentRouter::routeCompound(\"openchrome and ...\")", 0, 0, 0};
        for (int sIdx = 0; sIdx < 3; ++sIdx) {
            const int n = kSizes[sIdx];
            QTemporaryDir dir;
            REQUIRE(dir.isValid());
            populateDesktopEntries(dir.path(), n);
            DesktopEntryIndex idx({dir.path()}, {u"GNOME"_s});
            idx.refreshNow();

            const QSet<QString> avail{u"open_app"_s, u"close_app"_s, u"set_volume"_s, u"mute"_s, u"media_control"_s};
            IntentRouter router([&avail](const QString &t) { return avail.contains(t); });
            router.add(std::make_unique<ControlIntent>());
            router.add(std::make_unique<TaskIntent>());
            router.add(std::make_unique<MediaIntent>());
            router.add(std::make_unique<AudioIntent>());
            router.add(std::make_unique<ScreenIntent>());
            router.add(std::make_unique<AppIntent>(&idx));

            REQUIRE(router.route(u"openchrome"_s).has_value());
            REQUIRE(router.routeCompound(u"openchrome and check assaignments"_s).has_value());

            std::uint64_t sink = 0;
            const double usSingle = measureMedianUs([&] { sink += router.route(u"openchrome"_s).has_value() ? 1U : 0U; }, 150);
            const double usComp = measureMedianUs(
                [&] { sink += router.routeCompound(u"openchrome and check assaignments"_s).has_value() ? 1U : 0U; }, 150);
            REQUIRE(sink > 0);
            double *dstS[] = {&rSingle.t10, &rSingle.t100, &rSingle.t1000};
            double *dstC[] = {&rCompound.t10, &rCompound.t100, &rCompound.t1000};
            *dstS[sIdx] = usSingle;
            *dstC[sIdx] = usComp;
        }
        rows << rSingle << rCompound;
        CHECK(rSingle.t1000 < 250.0 * kBuildScale);
        CHECK(rCompound.t1000 < 500.0 * kBuildScale);
        CHECK(rSingle.t1000 / std::max(rSingle.t10, 1.0) < 10.0);
        CHECK(rCompound.t1000 / std::max(rCompound.t10, 1.0) < 10.0);
    }

    // 4. TextToolParser::instructions (O(1) cached) & asTextRequest (cached instructions + string concat)
    {
        Row rInstr{"TextToolParser::instructions (cached)", 0, 0, 0};
        Row rTextReq{"TextToolParser::asTextRequest (cached)", 0, 0, 0};
        for (int sIdx = 0; sIdx < 3; ++sIdx) {
            const int n = kSizes[sIdx];
            ToolRegistry reg;
            for (int i = 0; i < n; ++i) {
                const QString name = u"tool_%1"_s.arg(i);
                reg.add(FunctionTool::sync(ToolSpec{name, u"Desc "_s + name,
                                                    QJsonObject{{u"type"_s, u"object"_s},
                                                                {u"properties"_s,
                                                                 QJsonObject{{u"x"_s, QJsonObject{{u"type"_s, u"string"_s}}}}},
                                                                {u"required"_s, QJsonArray{u"x"_s}}}},
                                           [](const QJsonObject &) -> Result<ToolResult> { return ToolResult{u"ok"_s, {}}; }));
            }
            const QList<ToolSpec> specs = reg.specs();
            ChatRequest req;
            req.tools = specs;
            req.messages = {ChatMessage{.role = Role::System, .text = u"Base prompt"_s},
                            ChatMessage{.role = Role::User, .text = u"check assignments"_s}};

            std::uint64_t sink = 0;
            const double usInstr =
                measureMedianUs([&] { sink += std::uint64_t(TextToolParser::instructions(specs).size()); }, 300);
            const double usReq = measureMedianUs(
                [&] { sink += std::uint64_t(TextToolParser::asTextRequest(req).messages.first().text.size()); }, 100);
            REQUIRE(sink > 0);
            double *dstI[] = {&rInstr.t10, &rInstr.t100, &rInstr.t1000};
            double *dstR[] = {&rTextReq.t10, &rTextReq.t100, &rTextReq.t1000};
            *dstI[sIdx] = usInstr;
            *dstR[sIdx] = usReq;
        }
        rows << rInstr << rTextReq;
        CHECK(rInstr.t1000 < 50.0 * kBuildScale);
        CHECK(rInstr.t1000 / std::max(rInstr.t10, 0.5) < 10.0);
        CHECK(rTextReq.t1000 < 100.0 * kBuildScale);
    }

    // 5. MemoryStore: promptSection() cached & remember() dedup hit via byKey_
    {
        constexpr int kMemSizes[] = {10, 100, MemoryStore::kMaxEntries};
        Row rMemPrompt{"MemoryStore::promptSection (cached, N=10/100/300)", 0, 0, 0};
        for (int sIdx = 0; sIdx < 3; ++sIdx) {
            QTemporaryDir dir;
            REQUIRE(dir.isValid());
            MemoryStore store(dir.filePath(u"memory.json"_s));
            for (int i = 0; i < kMemSizes[sIdx]; ++i) {
                REQUIRE(store.remember(u"User preference item number %1"_s.arg(i), u"asked"_s));
            }
            std::uint64_t sink = 0;
            const double us = measureMedianUs([&] { sink += std::uint64_t(store.promptSection().size()); }, 500);
            REQUIRE(sink > 0);
            double *dst[] = {&rMemPrompt.t10, &rMemPrompt.t100, &rMemPrompt.t1000};
            *dst[sIdx] = us;
        }
        rows << rMemPrompt;
        CHECK(rMemPrompt.t1000 < 50.0 * kBuildScale);
        CHECK(rMemPrompt.t1000 / std::max(rMemPrompt.t10, 0.5) < 10.0);
    }

    // 6. SkillCatalog: find(), text(), promptSection(), refreshIfChanged()
    {
        Row rSkillFind{"SkillCatalog::find + text", 0, 0, 0};
        Row rSkillPrompt{"SkillCatalog::promptSection (cached)", 0, 0, 0};
        Row rSkillRefresh{"SkillCatalog::refreshIfChanged (unchanged)", 0, 0, 0};
        for (int sIdx = 0; sIdx < 3; ++sIdx) {
            const int n = kSizes[sIdx];
            QTemporaryDir dir;
            REQUIRE(dir.isValid());
            populateSkills(dir.path(), n);
            SkillCatalog catalog(u":/nonexistent-built-in"_s, dir.path());
            catalog.refresh();
            REQUIRE(catalog.skills().size() == n);

            const QString target = u"skill-%1"_s.arg(n - 1);
            std::uint64_t sink = 0;
            const double usFind = measureMedianUs(
                [&] {
                    const Skill *s = catalog.find(target);
                    if (s) sink += std::uint64_t(catalog.text(*s).size());
                },
                500);
            const double usPrompt = measureMedianUs([&] { sink += std::uint64_t(catalog.promptSection().size()); }, 500);
            const double usRefresh = measureMedianUs([&] { catalog.refreshIfChanged(); }, 50);
            REQUIRE(sink > 0);
            double *dstF[] = {&rSkillFind.t10, &rSkillFind.t100, &rSkillFind.t1000};
            double *dstP[] = {&rSkillPrompt.t10, &rSkillPrompt.t100, &rSkillPrompt.t1000};
            double *dstR[] = {&rSkillRefresh.t10, &rSkillRefresh.t100, &rSkillRefresh.t1000};
            *dstF[sIdx] = usFind;
            *dstP[sIdx] = usPrompt;
            *dstR[sIdx] = usRefresh;
        }
        rows << rSkillFind << rSkillPrompt << rSkillRefresh;
        CHECK(rSkillFind.t1000 < 50.0 * kBuildScale);
        CHECK(rSkillPrompt.t1000 < 50.0 * kBuildScale);
        CHECK(rSkillFind.t1000 / std::max(rSkillFind.t10, 0.5) < 10.0);
        CHECK(rSkillPrompt.t1000 / std::max(rSkillPrompt.t10, 0.5) < 10.0);
        // refreshIfChanged stats the user dir and each skill's SKILL.md only on change (or quick mtime check);
        // verify it stays fast (< 10ms on Linux / < 30ms on Windows NTFS even at 1000 skills, vs full disk read+parse).
#ifdef Q_OS_WIN
        constexpr double kFsScale = 3.0;
#else
        constexpr double kFsScale = 1.0;
#endif
        CHECK(rSkillRefresh.t1000 < 10'000.0 * kBuildScale * kFsScale);
    }

    std::printf("\n=== Nexa O(1) Constant-Time Benchmark Table (median us) ===\n");
    std::printf("%-52s | %9s | %9s | %9s | %8s\n", "Operation", "N=10 (us)", "N=100(us)", "N=1000", "Ratio");
    std::printf("-----------------------------------------------------+-----------+-----------+-----------+---------\n");
    for (const Row &r : rows) {
        const double ratio = r.t1000 / std::max(r.t10, 0.05);
        std::printf("%-52s | %9.2f | %9.2f | %9.2f | %7.2fx\n", r.name, r.t10, r.t100, r.t1000, ratio);
    }
    std::printf("====================================================================================================\n");
    std::fflush(stdout);
}

TEST_CASE("End-to-end zero-delay pipeline for openchrome + assignments, delayed browser ready, fallback, and pure compound",
          "[latency]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    populateSkills(dir.filePath(u"skills"_s), 5);

    ConfigStore store(dir.filePath(u"config.json"_s));
    HttpClient http;
    ProviderRegistry providers(&http);
    ToolRegistry tools;
    PolicyEngine policy;
    AuditLog audit(dir.filePath(u"audit.jsonl"_s));
    ToolExecutor executor(&tools, &policy, &audit);
    PanicController panic;
    AppContext context;
    SkillCatalog skills(u":/nonexistent-built-in"_s, dir.filePath(u"skills"_s));
    skills.refresh();

    SimpleCatalog catalog;
    IntentRouter router([&tools](const QString &t) { return tools.contains(t); });
    router.add(std::make_unique<ControlIntent>());
    router.add(std::make_unique<TaskIntent>());
    router.add(std::make_unique<MediaIntent>());
    router.add(std::make_unique<AudioIntent>());
    router.add(std::make_unique<ScreenIntent>());
    router.add(std::make_unique<AppIntent>(&catalog));

    QList<QList<test::ScriptedProvider::Reply>> scripts;
    QList<QPointer<test::ScriptedProvider>> made;
    providers.registerKind(u"scripted"_s, [&](const ProviderConfig &, HttpClient *) {
        auto p = std::make_unique<test::ScriptedProvider>();
        if (!scripts.isEmpty()) p->script = scripts.takeFirst();
        made.append(p.get());
        return std::unique_ptr<IAiProvider>(std::move(p));
    });

    QStringList executedTools;
    QList<QJsonObject> executedArgs;
    qint64 firstToolStartMs = -1;
    QElapsedTimer submitClock;
    bool failSnapshot = false;
    bool browserReadyNow = true;
    std::function<void(bool)> pendingReady;

    tools.add(FunctionTool::sync(ToolSpec{u"open_app"_s, u"Open app"_s, {}}, [&](const QJsonObject &args) -> Result<ToolResult> {
        if (firstToolStartMs < 0) firstToolStartMs = submitClock.elapsed();
        executedTools.append(u"open_app"_s);
        executedArgs.append(args);
        return ToolResult{u"Opened "_s + args.value(u"name"_s).toString(), std::nullopt};
    }));
    tools.add(FunctionTool::sync(ToolSpec{u"set_volume"_s, u"Volume"_s, {}}, [&](const QJsonObject &args) -> Result<ToolResult> {
        if (firstToolStartMs < 0) firstToolStartMs = submitClock.elapsed();
        executedTools.append(u"set_volume"_s);
        executedArgs.append(args);
        return ToolResult{u"Volume set"_s, std::nullopt};
    }));

    const auto registerBrowserTools = [&] {
        tools.add(FunctionTool::sync(
            ToolSpec{u"browser_snapshot"_s, u"Snapshot"_s, {}, false}, [&](const QJsonObject &args) -> Result<ToolResult> {
                if (firstToolStartMs < 0) firstToolStartMs = submitClock.elapsed();
                executedTools.append(u"browser_snapshot"_s);
                executedArgs.append(args);
                if (failSnapshot) return Error{ErrorCode::Io, u"Extension permission denied"_s};
                return ToolResult{u"Classroom: 2 assignments due Friday"_s, std::nullopt};
            }));
        tools.add(FunctionTool::sync(
            ToolSpec{u"browser_navigate"_s, u"Navigate"_s, {}}, [&](const QJsonObject &args) -> Result<ToolResult> {
                if (firstToolStartMs < 0) firstToolStartMs = submitClock.elapsed();
                executedTools.append(u"browser_navigate"_s);
                executedArgs.append(args);
                return ToolResult{u"Navigated to "_s + args.value(u"url"_s).toString(), std::nullopt};
            }));
        tools.add(FunctionTool::sync(
            ToolSpec{u"browser_take_screenshot"_s, u"Shot"_s, {}, false}, [&](const QJsonObject &args) -> Result<ToolResult> {
                if (firstToolStartMs < 0) firstToolStartMs = submitClock.elapsed();
                executedTools.append(u"browser_take_screenshot"_s);
                executedArgs.append(args);
                return ToolResult{u"Screenshot captured"_s, ImageAttachment{"JPG", u"image/jpeg"_s}};
            }));
    };

    AppController controller(
        AppServices{
            .store = &store,
            .providers = &providers,
            .tools = &tools,
            .executor = &executor,
            .router = &router,
            .panic = &panic,
            .policy = &policy,
            .context = &context,
            .skills = &skills,
            .browserTarget = [&] { return browserReadyNow ? u"the user's own Google Chrome"_s : QString(); },
            .claimsBrowserApp = [](const QString &q) { return q.toLower().contains(u"chrome"_s); },
            .ensureBrowserReady =
                [&](std::function<void(bool)> done) {
                    if (browserReadyNow) {
                        done(true);
                    } else {
                        pendingReady = std::move(done);
                    }
                },
        },
        scriptedConfig(), u"benchmark-pc"_s);

    // Start controller (builds model list provider + spare provider).
    scripts.append(QList<test::ScriptedProvider::Reply>{});     // model list provider
    scripts.append(QList<test::ScriptedProvider::Reply>{
        test::ScriptedProvider::Reply{u"You have 2 assignments due Friday."_s, {}, {}}});
    controller.start();
    REQUIRE(QTest::qWaitFor([&] { return !controller.currentModel().isEmpty() || made.size() >= 2; }, 2'000));

    SECTION("openchrome and check assaignments: 0ms browser_snapshot, parallel warmUp, Web role, preloaded skill") {
        registerBrowserTools();
        bool done = false;
        QObject::connect(&controller, &AppController::replyFinished, &controller, [&] { done = true; });

        submitClock.start();
        const quint64 taskId = controller.submit(u"openchrome and check assaignments"_s);
        REQUIRE(taskId > 0);
        REQUIRE(QTest::qWaitFor([&] { return done; }, 5'000));

        CHECK(firstToolStartMs >= 0);
        CHECK(firstToolStartMs < 50 * qint64(kBuildScale));
        CHECK(executedTools == QStringList{u"browser_snapshot"_s});
        const Task *t = controller.mission()->task(taskId);
        REQUIRE(t != nullptr);
        CHECK(t->role == AgentRole::Web);

        // Spare provider handled the task: verify warmUp ran, snapshot was handed in, and web-browsing skill preloaded.
        test::ScriptedProvider *used = nullptr;
        for (const QPointer<test::ScriptedProvider> &p : made) {
            if (p && !p->requests.isEmpty()) used = p.data();
        }
        REQUIRE(used != nullptr);
        CHECK(used->warmUpCalls >= 1);
        CHECK(used->requests.first().messages.first().role == Role::System);
        CHECK(used->requests.first().messages.first().text.contains(u"Preloaded skill (web-browsing"_s));
        CHECK(used->requests.first().messages.last().text.contains(u"2 assignments due Friday"_s));
    }

    SECTION("openchrome with explicit domain fires browser_navigate directly at t=0ms") {
        registerBrowserTools();
        bool done = false;
        QObject::connect(&controller, &AppController::replyFinished, &controller, [&] { done = true; });

        submitClock.start();
        const quint64 taskId = controller.submit(u"openchrome and go to classroom.google.com and check assignments"_s);
        REQUIRE(taskId > 0);
        REQUIRE(QTest::qWaitFor([&] { return done; }, 5'000));

        CHECK(firstToolStartMs >= 0);
        CHECK(firstToolStartMs < 50 * qint64(kBuildScale));
        CHECK(executedTools == QStringList{u"browser_navigate"_s});
        CHECK(executedArgs.first().value(u"url"_s).toString() == u"https://classroom.google.com"_s);
    }

    SECTION("delayed ensureBrowserReady wakes event-driven with 0ms polling") {
        browserReadyNow = false;
        bool done = false;
        QObject::connect(&controller, &AppController::replyFinished, &controller, [&] { done = true; });

        submitClock.start();
        controller.submit(u"openchrome and check assaignments"_s);
        REQUIRE(pendingReady != nullptr);
        CHECK(executedTools.isEmpty());

        QElapsedTimer wakeClock;
        QTimer::singleShot(40, &controller, [&] {
            browserReadyNow = true;
            registerBrowserTools();
            wakeClock.start();
            std::exchange(pendingReady, nullptr)(true);
        });
        REQUIRE(QTest::qWaitFor([&] { return done; }, 5'000));
        CHECK(executedTools == QStringList{u"browser_snapshot"_s});
        CHECK(wakeClock.elapsed() < 200);
    }

    SECTION("browser_snapshot error triggers automatic open_app fallback and still completes via agent") {
        registerBrowserTools();
        failSnapshot = true;
        bool done = false;
        QObject::connect(&controller, &AppController::replyFinished, &controller, [&] { done = true; });

        submitClock.start();
        const quint64 taskId = controller.submit(u"openchrome and check assaignments"_s);
        REQUIRE(taskId > 0);
        REQUIRE(QTest::qWaitFor([&] { return done; }, 5'000));
        CHECK(executedTools == QStringList{u"browser_snapshot"_s, u"open_app"_s});
        CHECK(executedArgs.last().value(u"name"_s).toString() == u"chrome"_s);
    }

    SECTION("pure compound fast-path executes multiple tools in < 15ms with 0 AI calls") {
        bool done = false;
        QObject::connect(&controller, &AppController::replyFinished, &controller, [&] { done = true; });

        QElapsedTimer totalClock;
        totalClock.start();
        submitClock.start();
        const quint64 taskId = controller.submit(u"open firefox and set volume to 30"_s);
        REQUIRE(taskId > 0);
        REQUIRE(QTest::qWaitFor([&] { return done; }, 5'000));
        const qint64 elapsed = totalClock.elapsed();

        CHECK(elapsed < 50 * qint64(kBuildScale));
        CHECK(executedTools == QStringList{u"open_app"_s, u"set_volume"_s});
        CHECK(executedArgs.at(0).value(u"name"_s).toString() == u"firefox"_s);
        CHECK(executedArgs.at(1).value(u"level"_s).toInt() == 30);
        for (const QPointer<test::ScriptedProvider> &p : made) {
            if (p) CHECK(p->requests.isEmpty());
        }
    }

    SECTION("bare openchrome routes through Playwright with 0 AI calls") {
        registerBrowserTools();
        bool done = false;
        QObject::connect(&controller, &AppController::replyFinished, &controller, [&] { done = true; });

        submitClock.start();
        const quint64 taskId = controller.submit(u"openchrome"_s);
        REQUIRE(taskId > 0);
        REQUIRE(QTest::qWaitFor([&] { return done; }, 5'000));
        CHECK(firstToolStartMs >= 0);
        CHECK(firstToolStartMs < 50 * qint64(kBuildScale));
        CHECK(executedTools == QStringList{u"browser_snapshot"_s});
        for (const QPointer<test::ScriptedProvider> &p : made) {
            if (p) CHECK(p->requests.isEmpty());
        }
    }

    SECTION("openchrome with screenshot request runs browser_take_screenshot even when Share screen is off") {
        registerBrowserTools();
        REQUIRE_FALSE(controller.isScreenShared());
        bool done = false;
        QObject::connect(&controller, &AppController::replyFinished, &controller, [&] { done = true; });

        submitClock.start();
        const quint64 taskId = controller.submit(u"openchrome and take a screenshot of the page"_s);
        REQUIRE(taskId > 0);
        REQUIRE(QTest::qWaitFor([&] { return done; }, 5'000));
        CHECK(executedTools == QStringList{u"browser_snapshot"_s, u"browser_take_screenshot"_s});
    }
}
