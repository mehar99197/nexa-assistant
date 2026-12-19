// End-to-end integration tests for Nexa Live (Live Mode):
// drives LiveModeController, LiveHudBar, LiveOverlayWindow, fake IScreenStream, MouseTakeoverGuard,
// OverlayTools, fake ILiveSession, and LiveSessionState across full lifecycle, engine routing,
// Guide Mode + "do it for me" handoff, mid-task steering, inline Approve/Deny (button + voice),
// mouse takeover + Esc×2 halt, and offscreen visual rendering (with optional NEXA_TEST_SCREENSHOTS).

#include "app/LiveHudBar.h"
#include "app/LiveModeController.h"
#include "app/LiveOverlayWindow.h"
#include "core/ai/ILiveSession.h"
#include "core/audit/AuditLog.h"
#include "core/config/Config.h"
#include "core/live/LiveSessionState.h"
#include "core/policy/PolicyEngine.h"
#include "core/tools/FunctionTool.h"
#include "core/tools/ToolExecutor.h"
#include "core/tools/ToolRegistry.h"
#include "system/a11y/OverlayTools.h"
#include "system/input/MouseTakeoverGuard.h"
#include "system/screen/IScreenStream.h"
#include "ui/NexaThemes.h"

#include "QtStringMakers.h"

#include <QBuffer>
#include <QDir>
#include <QImage>
#include <QJsonObject>
#include <QLineEdit>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <memory>
#include <optional>
#include <utility>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

QByteArray encodeTestJpeg(const QImage &image) {
    QByteArray bytes;
    QBuffer buffer(&bytes);
    if (buffer.open(QIODevice::WriteOnly)) {
        image.save(&buffer, "JPEG", 75);
    }
    if (bytes.isEmpty()) {
        // Minimal valid JPEG SOI/EOI marker fallback if Qt imageformats plugin is absent.
        bytes = QByteArray("\xFF\xD8\xFF\xD9", 4);
    }
    return bytes;
}

QImage makeDesktopImage(const QSize &size, const QColor &fill = QColor(0x16, 0x1b, 0x24)) {
    QImage img(size, QImage::Format_RGB32);
    img.fill(fill);
    QPainter p(&img);
    p.fillRect(0, 0, size.width(), 36, QColor(0x22, 0x28, 0x36));
    p.fillRect(180, 140, 260, 120, QColor(0x2d, 0x37, 0x48));
    return img;
}

int countNonTransparentPixels(const QImage &image, const QRect &region = {}) {
    if (image.isNull() || image.width() <= 0 || image.height() <= 0) return 0;
    const QImage argb = image.convertToFormat(QImage::Format_ARGB32);
    const QRect area = region.isValid() ? region.intersected(argb.rect()) : argb.rect();
    int count = 0;
    for (int y = area.top(); y <= area.bottom(); ++y) {
        const auto *line = reinterpret_cast<const QRgb *>(argb.constScanLine(y));
        for (int x = area.left(); x <= area.right(); ++x) {
            if (qAlpha(line[x]) > 0) ++count;
        }
    }
    return count;
}

void maybeSaveScreenshot(const QImage &image, const QString &filename) {
    const QString dir = qEnvironmentVariable("NEXA_TEST_SCREENSHOTS");
    if (dir.isEmpty()) return;
    QDir().mkpath(dir);
    image.save(dir + u'/' + filename);
}

// Deterministic in-RAM IScreenStream fake matching Spec §3.2.
class FakeScreenStream : public IScreenStream {
public:
    using IScreenStream::IScreenStream;

    bool start(int maxFps = 2) override {
        lastMaxFps = maxFps;
        ++startCalls;
        if (!running_) {
            running_ = true;
            emit runningChanged(true);
        }
        return true;
    }

    void stop() override {
        ++stopCalls;
        if (running_) {
            running_ = false;
            emit runningChanged(false);
        }
    }

    bool isRunning() const override { return running_; }

    std::optional<ScreenFrame> latestFrame() const override { return latest_; }

    void requestFreshFrame(std::function<void(Result<ScreenFrame>)> done) override {
        ++freshFrameCalls;
        if (latest_) {
            done(*latest_);
            return;
        }
        ScreenFrame frame = buildFrame(makeDesktopImage(QSize(1280, 720)), 1.0);
        latest_ = frame;
        done(frame);
    }

    QString backendName() const override { return u"fake-screen-stream"_s; }

    void pushFrame(const QImage &img, double changeScore = 0.35, qint64 timestampMs = 1000) {
        ScreenFrame frame = buildFrame(img, changeScore, timestampMs);
        latest_ = frame;
        emit frameReady(frame);
    }

    int startCalls{0};
    int stopCalls{0};
    int freshFrameCalls{0};
    int lastMaxFps{0};

private:
    ScreenFrame buildFrame(const QImage &img, double changeScore, qint64 timestampMs = 1000) {
        ScreenFrame frame;
        frame.image = img;
        frame.jpeg = encodeTestJpeg(img);
        frame.imageSize = img.size();
        frame.realSize = QSize(1920, 1080);
        frame.scale = double(frame.realSize.width()) / double(std::max(1, frame.imageSize.width()));
        frame.timestampMs = timestampMs;
        frame.changeScore = changeScore;
        frame.dirtyRect = QRect(QPoint(0, 0), img.size());
        frame.sequence = ++sequence_;
        return frame;
    }

    bool running_{false};
    quint64 sequence_{0};
    std::optional<ScreenFrame> latest_;
};

// Shared log outliving individual ILiveSession instances created and destroyed by LiveModeController.
struct SessionLog {
    struct SentText {
        QString text;
        bool endOfTurn{true};
    };
    struct SentToolResponse {
        QString callId;
        QString toolName;
        QString resultText;
        bool ok{true};
        bool hasImage{false};
    };

    LiveSessionStatus lastStatus{LiveSessionStatus::Disconnected};
    LiveSessionConfig lastConfig;
    int connectCalls{0};
    int disconnectCalls{0};
    int interruptCalls{0};
    QList<QByteArray> sentAudio;
    QList<QByteArray> sentFrames;
    QList<SentText> sentTexts;
    QList<SentToolResponse> sentToolResponses;
    QPointer<ILiveSession> activeSession;
};

// Deterministic ILiveSession fake matching Spec §3.10.
class FakeLiveSession : public ILiveSession {
public:
    explicit FakeLiveSession(std::shared_ptr<SessionLog> log, QObject *parent = nullptr)
        : ILiveSession(parent), log_(std::move(log)) {
        log_->activeSession = this;
    }

    void connectSession(const LiveSessionConfig &config) override {
        ++log_->connectCalls;
        log_->lastConfig = config;
        status_ = LiveSessionStatus::Connecting;
        log_->lastStatus = status_;
        emit statusChanged(status_);
        status_ = LiveSessionStatus::Ready;
        log_->lastStatus = status_;
        emit statusChanged(status_);
        emit connected();
    }

    void disconnectSession() override {
        ++log_->disconnectCalls;
        if (status_ == LiveSessionStatus::Disconnected) return;
        status_ = LiveSessionStatus::Closing;
        log_->lastStatus = status_;
        emit statusChanged(status_);
        status_ = LiveSessionStatus::Disconnected;
        log_->lastStatus = status_;
        emit statusChanged(status_);
        emit disconnected();
    }

    LiveSessionStatus status() const override { return status_; }
    QString providerName() const override { return u"Gemini Live (Fake)"_s; }

    void sendAudioPcm16k(const QByteArray &pcm16kMono) override { log_->sentAudio.append(pcm16kMono); }
    void sendVideoFrameJpeg(const QByteArray &jpegBytes) override { log_->sentFrames.append(jpegBytes); }

    void sendUserText(const QString &text, bool endOfTurn = true) override {
        log_->sentTexts.append({text, endOfTurn});
    }

    void sendToolResponse(const QString &callId, const QString &toolName, const QString &resultText, bool ok = true,
                          const std::optional<ImageAttachment> &image = std::nullopt) override {
        log_->sentToolResponses.append({callId, toolName, resultText, ok, image.has_value()});
    }

    void interrupt() override { ++log_->interruptCalls; }

private:
    std::shared_ptr<SessionLog> log_;
    LiveSessionStatus status_{LiveSessionStatus::Disconnected};
};

// Full integration harness wiring real LiveModeController, LiveHudBar, LiveOverlayWindow,
// MouseTakeoverGuard, and OverlayTools against fake screen stream & live session factory.
struct LiveRig {
    explicit LiveRig(const QString &geminiApiKey = {}, LiveConfig liveCfg = {})
        : sessionLog(std::make_shared<SessionLog>()) {
        hud.setCoreAnimated(false);
        hud.applyTheme(NexaThemes::resolve(u"hud-jarvis"_s));
        overlay.setTheme(NexaThemes::resolve(u"hud-jarvis"_s).tokens);

        config.live = std::move(liveCfg);
        if (!geminiApiKey.isEmpty()) {
            ProviderConfig gemini;
            gemini.id = u"gemini"_s;
            gemini.kind = QString(kKindGemini);
            gemini.name = u"Gemini"_s;
            gemini.apiKey = geminiApiKey;
            config.providers.append(gemini);
        }
        ProviderConfig fallback;
        fallback.id = u"claude-code"_s;
        fallback.kind = QString(kKindClaudeCode);
        fallback.name = u"Claude Code"_s;
        fallback.requiresKey = false;
        config.providers.append(fallback);
        config.activeProvider = fallback.id;

        LiveModeDeps deps;
        deps.hud = &hud;
        deps.overlay = &overlay;
        deps.screenStream = &screenStream;
        deps.takeoverGuard = &takeoverGuard;
        deps.tools = &tools;
        deps.createLiveSession = [log = sessionLog]() -> std::unique_ptr<ILiveSession> {
            return std::make_unique<FakeLiveSession>(log);
        };
        deps.onMainWindowToggle = [this](bool collapsed) { mainWindowToggleEvents.append(collapsed); };
        deps.onGuideInputWithhold = [this](bool withheld) { guideWithholdEvents.append(withheld); };
        deps.onSmartSafeguardsChanged = [this](bool enabled) { smartSafeguardsEvents.append(enabled); };
        deps.onSteerUniversal = [this](const QString &text) { universalSteers.append(text); };

        controller = std::make_unique<LiveModeController>(std::move(deps));
        controller->setConfigOverride(config);

        registerOverlayTools(
            tools, &overlay,
            [this] { return controller->isActive(); },
            [this](const LastGuidedTarget &target) {
                lastRecordedTarget = target;
                controller->noteGuidedTarget(target);
            });
    }

    Result<ToolResult> invokeTool(const QString &name, const QJsonObject &args) {
        ITool *tool = tools.find(name);
        REQUIRE(tool != nullptr);
        Result<ToolResult> out = Error{ErrorCode::Unknown, u"tool did not finish"_s};
        bool finished = false;
        tool->invoke(args, [&out, &finished](Result<ToolResult> res) {
            out = std::move(res);
            finished = true;
        });
        REQUIRE(finished);
        return out;
    }

    Config config;
    LiveHudBar hud;
    LiveOverlayWindow overlay;
    FakeScreenStream screenStream;
    MouseTakeoverGuard takeoverGuard;
    std::shared_ptr<SessionLog> sessionLog;
    ToolRegistry tools;
    std::unique_ptr<LiveModeController> controller;

    QList<bool> mainWindowToggleEvents;
    QList<bool> guideWithholdEvents;
    QList<bool> smartSafeguardsEvents;
    QStringList universalSteers;
    std::optional<LastGuidedTarget> lastRecordedTarget;
};

} // namespace

TEST_CASE("LiveModeController full lifecycle selects Gemini Live or Universal engine and cleans up on exit",
          "[live][integration]") {
    SECTION("Gemini API key present routes auto mode to Gemini Live and forwards screen frames") {
        LiveRig rig(u"AIza-test-gemini-key"_s);
        QSignalSpy activeSpy(rig.controller.get(), &LiveModeController::activeChanged);

        CHECK(rig.controller->state().phase() == LivePhase::Off);
        CHECK_FALSE(rig.screenStream.isRunning());
        CHECK_FALSE(rig.overlay.scene().watchBorderActive());

        rig.controller->enter(LiveModeKind::Act);
        QTest::qWait(20);

        REQUIRE(activeSpy.count() == 1);
        CHECK(activeSpy.at(0).at(0).toBool() == true);
        CHECK(rig.controller->isActive());
        CHECK(rig.controller->mode() == LiveModeKind::Act);
        CHECK(rig.controller->engine() == LiveEngineKind::GeminiLive);
        CHECK(rig.screenStream.isRunning());
        CHECK(rig.overlay.scene().watchBorderActive());
        CHECK(rig.sessionLog->connectCalls == 1);
        CHECK(rig.sessionLog->lastStatus == LiveSessionStatus::Ready);
        CHECK(rig.sessionLog->lastConfig.apiKey == u"AIza-test-gemini-key"_s);
        CHECK(rig.hud.mode() == LiveModeKind::Act);
        CHECK(rig.hud.engine() == LiveEngineKind::GeminiLive);
        REQUIRE_FALSE(rig.mainWindowToggleEvents.isEmpty());
        CHECK(rig.mainWindowToggleEvents.last() == true);

        // Captured screen frame streams straight to the active Gemini Live session.
        rig.screenStream.pushFrame(makeDesktopImage(QSize(1280, 720)), 0.45, 2000);
        CHECK(rig.sessionLog->sentFrames.size() == 1);

        // Exit cleanly stops screen stream, watch border, HUD, and live WebSocket session.
        rig.controller->exit();
        QTest::qWait(20);

        REQUIRE(activeSpy.count() == 2);
        CHECK(activeSpy.at(1).at(0).toBool() == false);
        CHECK(rig.controller->phase() == LivePhase::Off);
        CHECK_FALSE(rig.controller->isActive());
        CHECK_FALSE(rig.controller->state().screenWatchActive());
        CHECK_FALSE(rig.controller->state().inputToolsAllowed());
        CHECK_FALSE(rig.screenStream.isRunning());
        CHECK_FALSE(rig.overlay.scene().watchBorderActive());
        CHECK(rig.sessionLog->disconnectCalls >= 1);
        CHECK(rig.sessionLog->lastStatus == LiveSessionStatus::Disconnected);
        CHECK_FALSE(rig.hud.isVisible());
        CHECK(rig.mainWindowToggleEvents.last() == false);
    }

    SECTION("No Gemini API key falls back seamlessly to Universal engine") {
        LiveRig rig(QString{});

        rig.controller->enter(LiveModeKind::Act);
        QTest::qWait(20);

        CHECK(rig.controller->isActive());
        CHECK(rig.controller->engine() == LiveEngineKind::Universal);
        CHECK(rig.screenStream.isRunning());
        CHECK(rig.overlay.scene().watchBorderActive());
        CHECK(rig.sessionLog->connectCalls == 0);
        CHECK(rig.hud.engine() == LiveEngineKind::Universal);

        rig.controller->exit();
        QTest::qWait(20);

        CHECK(rig.controller->phase() == LivePhase::Off);
        CHECK_FALSE(rig.screenStream.isRunning());
        CHECK_FALSE(rig.overlay.scene().watchBorderActive());
    }
}

TEST_CASE("Guide Mode withholds input tools, renders overlay_annotate targets, and hands off via doItForMe",
          "[live][integration][guide]") {
    LiveRig rig(QString{});

    rig.controller->enter(LiveModeKind::Guide);
    QTest::qWait(20);

    CHECK(rig.controller->mode() == LiveModeKind::Guide);
    CHECK(rig.controller->state().screenWatchActive());
    CHECK_FALSE(rig.controller->state().inputToolsAllowed());
    REQUIRE_FALSE(rig.guideWithholdEvents.isEmpty());
    CHECK(rig.guideWithholdEvents.last() == true);

    // Invoke overlay_annotate through ToolRegistry against real LiveOverlayWindow sink.
    const Result<ToolResult> res = rig.invokeTool(u"overlay_annotate"_s, QJsonObject{
        {u"kind"_s, u"box"_s},
        {u"x"_s, 200},
        {u"y"_s, 160},
        {u"w"_s, 140},
        {u"h"_s, 44},
        {u"label"_s, u"Export Settings"_s},
        {u"id"_s, u"guide-export"_s},
    });
    REQUIRE(res);
    REQUIRE(rig.overlay.scene().items().size() == 1);
    CHECK(rig.overlay.scene().items().first().label == u"Export Settings"_s);
    REQUIRE(rig.lastRecordedTarget.has_value());
    CHECK(rig.lastRecordedTarget->center == QPoint(270, 182));
    CHECK(rig.lastRecordedTarget->label == u"Export Settings"_s);
    REQUIRE(rig.controller->lastGuidedTarget().has_value());
    CHECK(rig.controller->lastGuidedTarget()->label == u"Export Settings"_s);

    // "Do it for me" switches cleanly to Act, lifts input withholding, and dispatches the guided target.
    rig.controller->doItForMe();
    QTest::qWait(20);

    CHECK(rig.controller->mode() == LiveModeKind::Act);
    CHECK(rig.controller->state().inputToolsAllowed());
    CHECK(rig.guideWithholdEvents.last() == false);
    REQUIRE_FALSE(rig.universalSteers.isEmpty());
    CHECK(rig.universalSteers.last().contains(u"Export Settings"_s));
    CHECK(rig.universalSteers.last().contains(u"270"_s));
    CHECK(rig.universalSteers.last().contains(u"182"_s));

    rig.controller->exit();
}

TEST_CASE("Mid-task user steering routes to active engine without tearing down the session",
          "[live][integration][steering]") {
    SECTION("Gemini Live routes HUD text steering straight to ILiveSession::sendUserText") {
        LiveRig rig(u"AIza-steer-key"_s);
        rig.controller->enter(LiveModeKind::Act);
        QTest::qWait(20);
        REQUIRE(rig.sessionLog->connectCalls == 1);

        auto *input = rig.hud.findChild<QLineEdit *>(u"liveTextInput"_s);
        REQUIRE(input != nullptr);
        input->setText(u"Switch to the second browser tab instead"_s);
        QTest::keyClick(input, Qt::Key_Return);
        QTest::qWait(10);

        REQUIRE(rig.sessionLog->sentTexts.size() == 1);
        CHECK(rig.sessionLog->sentTexts.first().text == u"Switch to the second browser tab instead"_s);
        CHECK(rig.sessionLog->sentTexts.first().endOfTurn == true);
        CHECK(rig.sessionLog->disconnectCalls == 0);
        CHECK(rig.sessionLog->connectCalls == 1);
        CHECK(rig.controller->isActive());

        rig.controller->exit();
    }

    SECTION("Universal engine routes steering text through onSteerUniversal without stopping the stream") {
        LiveRig rig(QString{});
        rig.controller->enter(LiveModeKind::Act);
        QTest::qWait(20);
        REQUIRE(rig.controller->engine() == LiveEngineKind::Universal);

        rig.controller->submitUserText(u"Skip formatting and open the terminal"_s);
        QTest::qWait(10);

        REQUIRE(rig.universalSteers.size() == 1);
        CHECK(rig.universalSteers.first() == u"Skip formatting and open the terminal"_s);
        CHECK(rig.screenStream.isRunning());
        CHECK(rig.controller->isActive());

        rig.controller->exit();
    }
}

TEST_CASE("Inline HUD approvals invoke decision callbacks exactly once for button clicks and voice responses",
          "[live][integration][approval]") {
    LiveRig rig(QString{});
    rig.controller->enter(LiveModeKind::Act);
    QTest::qWait(20);

    auto *approveBtn = rig.hud.findChild<QPushButton *>(u"liveApproveButton"_s);
    auto *denyBtn = rig.hud.findChild<QPushButton *>(u"liveDenyButton"_s);
    REQUIRE(approveBtn != nullptr);
    REQUIRE(denyBtn != nullptr);

    SECTION("Clicking Approve invokes callback once with true") {
        int calls = 0;
        bool approved = false;
        rig.controller->presentApproval(
            101, u"run_command"_s, u"rm -rf /tmp/staging"_s, u"deletes files permanently"_s,
            [&calls, &approved](bool ok) {
                ++calls;
                approved = ok;
            });

        CHECK(rig.controller->hasPendingApproval());
        CHECK(rig.hud.hasPendingApproval());
        CHECK(rig.hud.pendingApprovalId() == std::optional<quint64>(101));
        CHECK(rig.controller->phase() == LivePhase::AwaitingApproval);

        approveBtn->click();
        QTest::qWait(10);

        CHECK(calls == 1);
        CHECK(approved == true);
        CHECK_FALSE(rig.hud.hasPendingApproval());
        CHECK_FALSE(rig.controller->hasPendingApproval());

        // Subsequent click after settlement is a strict no-op.
        approveBtn->click();
        CHECK(calls == 1);
    }

    SECTION("Clicking Deny invokes callback once with false") {
        int calls = 0;
        bool approved = true;
        rig.controller->presentApproval(
            102, u"send_email"_s, u"Send Q4 invoice to client"_s, u"sends an external email"_s,
            [&calls, &approved](bool ok) {
                ++calls;
                approved = ok;
            });

        CHECK(rig.hud.hasPendingApproval());
        denyBtn->click();
        QTest::qWait(10);

        CHECK(calls == 1);
        CHECK(approved == false);
        CHECK_FALSE(rig.hud.hasPendingApproval());
    }

    SECTION("Voice approve and voice deny settle pending approval exactly once") {
        int approveCalls = 0;
        bool approveOutcome = false;
        rig.controller->presentApproval(
            103, u"android_sms_send"_s, u"Text Alex: on my way"_s, u"sends an SMS"_s,
            [&approveCalls, &approveOutcome](bool ok) {
                ++approveCalls;
                approveOutcome = ok;
            });

        CHECK(rig.controller->handleVoiceUtterance(u"approve"_s));
        CHECK(approveCalls == 1);
        CHECK(approveOutcome == true);
        CHECK_FALSE(rig.hud.hasPendingApproval());
        CHECK_FALSE(rig.controller->hasPendingApproval());

        // Re-speaking "approve" after settlement never re-invokes the settled callback.
        rig.controller->handleVoiceUtterance(u"approve"_s);
        CHECK(approveCalls == 1);

        int denyCalls = 0;
        bool denyOutcome = true;
        rig.controller->presentApproval(
            104, u"screen_act"_s, u"Click Pay Now"_s, u"triggers a financial or payment action"_s,
            [&denyCalls, &denyOutcome](bool ok) {
                ++denyCalls;
                denyOutcome = ok;
            });

        CHECK(rig.controller->handleVoiceUtterance(u"deny"_s));
        CHECK(denyCalls == 1);
        CHECK(denyOutcome == false);
        CHECK_FALSE(rig.hud.hasPendingApproval());
    }

    rig.controller->exit();
}

TEST_CASE("Mouse takeover pauses into HUD Paused strip, Resume continues, and Esc×2 halts execution",
          "[live][integration][takeover]") {
    LiveConfig cfg;
    cfg.mouseTakeover = true;
    cfg.mouseTakeoverPx = 48;
    LiveRig rig(u"AIza-takeover-key"_s, cfg);

    rig.controller->enter(LiveModeKind::Act);
    QTest::qWait(20);
    REQUIRE(rig.controller->isActive());
    REQUIRE(rig.takeoverGuard.isWatching());

    // Simulate synthetic arrival followed by a physical cursor jump well beyond 48 px threshold.
    rig.takeoverGuard.noteSyntheticMove(QPoint(300, 300), 1000);
    CHECK_FALSE(rig.takeoverGuard.evaluateSample(QPoint(300, 300), 1020));
    REQUIRE(rig.takeoverGuard.evaluateSample(QPoint(760, 620), 1400));
    QTest::qWait(10);

    CHECK(rig.controller->phase() == LivePhase::PausedByUser);
    CHECK_FALSE(rig.controller->state().inputToolsAllowed());
    CHECK_FALSE(rig.screenStream.isRunning());
    CHECK_FALSE(rig.overlay.scene().watchBorderActive());
    CHECK(rig.hud.isPausedVisible());
    CHECK(rig.sessionLog->interruptCalls >= 1);

    // Clicking Resume on the HUD clears the Paused strip and resumes watching + input authorization.
    auto *resumeBtn = rig.hud.findChild<QPushButton *>(u"liveResumeButton"_s);
    REQUIRE(resumeBtn != nullptr);
    resumeBtn->click();
    QTest::qWait(10);

    CHECK(rig.controller->phase() == LivePhase::Watching);
    CHECK(rig.controller->state().inputToolsAllowed());
    CHECK(rig.screenStream.isRunning());
    CHECK(rig.overlay.scene().watchBorderActive());
    CHECK_FALSE(rig.hud.isPausedVisible());

    // Start active execution (Thinking phase), then press Escape twice within 1 second to halt it.
    rig.controller->submitUserText(u"Open system settings"_s);
    REQUIRE(rig.controller->phase() == LivePhase::Thinking);
    const int interruptsBefore = rig.sessionLog->interruptCalls;

    // First Escape warns without halting.
    rig.controller->handleEscapePress(2000);
    CHECK(rig.controller->phase() == LivePhase::Thinking);
    CHECK(rig.sessionLog->interruptCalls == interruptsBefore);

    // Second Escape within 1000 ms immediately halts active execution.
    rig.controller->handleEscapePress(2450);
    CHECK(rig.sessionLog->interruptCalls == interruptsBefore + 1);
    CHECK(rig.controller->phase() == LivePhase::Watching);
    CHECK(rig.hud.transcriptTicker() == u"Stopped"_s);

    // Pressing Escape twice on the HUD while idle exits Live Mode cleanly.
    QTest::keyClick(&rig.hud, Qt::Key_Escape);
    QTest::qWait(30);
    CHECK(rig.controller->isActive());
    QTest::keyClick(&rig.hud, Qt::Key_Escape);
    QTest::qWait(20);
    CHECK_FALSE(rig.controller->isActive());
    CHECK(rig.controller->phase() == LivePhase::Off);
}

TEST_CASE("Offscreen visual rendering produces non-empty LiveHudBar states and LiveOverlayWindow primitives",
          "[live][integration][visual]") {
    const ThemePack pack = NexaThemes::resolve(u"hud-jarvis"_s);

    SECTION("LiveHudBar renders Act, Guide, Approval, and Paused states cleanly offscreen") {
        LiveHudBar hud;
        hud.setCoreAnimated(false);
        hud.applyTheme(pack);
        hud.show();
        QTest::qWait(20);

        // 1. Act mode with live waveform and transcript ticker.
        hud.setMode(LiveModeKind::Act);
        hud.setEngine(LiveEngineKind::GeminiLive);
        hud.setPhase(LivePhase::Acting);
        hud.setAudioLevel(0.72);
        hud.setTranscriptTicker(u"Opening Settings → Live Mode and verifying dual-engine status"_s);
        QTest::qWait(25);
        // Verify zero overlap and zero clipped labels across all primary HUD row widgets.
        const auto checkRowGeometry = [&hud]() {
            const QList<QWidget *> row{
                hud.findChild<QWidget *>(u"liveCore"_s),
                hud.findChild<QWidget *>(u"livePhaseLabel"_s),
                hud.findChild<QWidget *>(u"liveWaveform"_s),
                hud.findChild<QWidget *>(u"liveModePill"_s),
                hud.findChild<QWidget *>(u"liveEngineBadge"_s),
                hud.findChild<QWidget *>(u"liveInputModeButton"_s),
                hud.findChild<QWidget *>(u"liveTextInput"_s),
                hud.findChild<QWidget *>(u"liveDoItButton"_s),
                hud.findChild<QWidget *>(u"liveStopButton"_s),
                hud.findChild<QWidget *>(u"liveExpandButton"_s),
            };
            int prevRight = -1;
            for (QWidget *w : row) {
                REQUIRE(w != nullptr);
                if (!w->isVisible()) continue;
                const QRect g = w->geometry();
                CHECK(g.left() > prevRight);
                CHECK(g.width() >= w->sizeHint().width());
                prevRight = g.right();
            }
            if (auto *actBtn = hud.findChild<QPushButton *>(u"liveModeAct"_s); actBtn && actBtn->isVisible()) {
                CHECK(actBtn->width() >= actBtn->sizeHint().width());
            }
            if (auto *guideBtn = hud.findChild<QPushButton *>(u"liveModeGuide"_s); guideBtn && guideBtn->isVisible()) {
                CHECK(guideBtn->width() >= guideBtn->sizeHint().width());
            }
        };
        checkRowGeometry();
        const QImage actImg = hud.grab().toImage();
        REQUIRE_FALSE(actImg.isNull());
        CHECK(countNonTransparentPixels(actImg) > (actImg.width() * actImg.height()) / 10);
        maybeSaveScreenshot(actImg, u"live-hud-act.png"_s);

        // 2. Guide mode with "Do it" affordance visible.
        hud.setMode(LiveModeKind::Guide);
        hud.setEngine(LiveEngineKind::Universal, u"Claude Code"_s);
        hud.setPhase(LivePhase::Guiding);
        hud.setGuidedTargetAvailable(true, u"Export Settings"_s);
        hud.setTranscriptTicker(u"Highlighted Export Settings — say \"do it for me\" to click it"_s);
        QTest::qWait(25);
        checkRowGeometry();
        const QImage guideImg = hud.grab().toImage();
        REQUIRE_FALSE(guideImg.isNull());
        CHECK(countNonTransparentPixels(guideImg) > (guideImg.width() * guideImg.height()) / 10);
        maybeSaveScreenshot(guideImg, u"live-hud-guide.png"_s);

        // 3. Inline Approval strip visible.
        hud.setMode(LiveModeKind::Act);
        hud.setPhase(LivePhase::AwaitingApproval);
        hud.showApproval(501, u"run_command"_s, u"rm -rf /tmp/old-cache"_s, u"deletes files permanently"_s);
        QTest::qWait(25);
        checkRowGeometry();
        const QImage approvalImg = hud.grab().toImage();
        REQUIRE_FALSE(approvalImg.isNull());
        CHECK(approvalImg.height() > actImg.height());
        CHECK(countNonTransparentPixels(approvalImg) > (approvalImg.width() * approvalImg.height()) / 10);
        maybeSaveScreenshot(approvalImg, u"live-hud-approval.png"_s);
        hud.clearApproval();

        // 4. Inline Paused takeover strip visible.
        hud.setPhase(LivePhase::PausedByUser);
        hud.showPaused(u"You moved the mouse"_s);
        QTest::qWait(25);
        checkRowGeometry();
        const QImage pausedImg = hud.grab().toImage();
        REQUIRE_FALSE(pausedImg.isNull());
        CHECK(pausedImg.height() > actImg.height());
        CHECK(countNonTransparentPixels(pausedImg) > (pausedImg.width() * pausedImg.height()) / 10);
        maybeSaveScreenshot(pausedImg, u"live-hud-paused.png"_s);
    }

    SECTION("LiveOverlayWindow renders Box, Arrow, Callout, ClickRipple, and WatchBorder onto QImage") {
        LiveOverlayWindow overlay;
        overlay.setTheme(pack.tokens);
        overlay.setWatchBorder(true, u"NEXA LIVE · GUIDE"_s);

        const QSize canvas(1280, 720);

        OverlayAnnotationRequest box;
        box.id = u"box-settings"_s;
        box.kind = u"box"_s;
        box.x = 220;
        box.y = 180;
        box.w = 240;
        box.h = 68;
        box.label = u"Settings"_s;
        box.referenceSize = canvas;
        box.ttlMs = 0;
        overlay.addAnnotation(box);

        OverlayAnnotationRequest arrow;
        arrow.id = u"arrow-settings"_s;
        arrow.kind = u"arrow"_s;
        arrow.x = 580;
        arrow.y = 320;
        arrow.toX = 468;
        arrow.toY = 214;
        arrow.referenceSize = canvas;
        arrow.ttlMs = 0;
        overlay.addAnnotation(arrow);

        OverlayAnnotationRequest callout;
        callout.id = u"callout-hint"_s;
        callout.kind = u"callout"_s;
        callout.x = 600;
        callout.y = 330;
        callout.label = u"Click here to configure Live Mode"_s;
        callout.referenceSize = canvas;
        callout.ttlMs = 0;
        overlay.addAnnotation(callout);

        overlay.showClickRipple(QPoint(340, 214), canvas);

        const QImage rendered = overlay.renderToImage(canvas);
        REQUIRE_FALSE(rendered.isNull());
        CHECK(rendered.size() == canvas);

        // Verify watch border pixels near edges AND annotation pixels in interior regions.
        CHECK(countNonTransparentPixels(rendered, QRect(0, 0, canvas.width(), 24)) > 100);
        CHECK(countNonTransparentPixels(rendered, QRect(200, 160, 280, 110)) > 200);
        CHECK(countNonTransparentPixels(rendered, QRect(450, 190, 480, 210)) > 200);
        maybeSaveScreenshot(rendered, u"live-overlay-scene.png"_s);

        // Also save a composite over a dark desktop mockup when NEXA_TEST_SCREENSHOTS is set.
        if (!qEnvironmentVariable("NEXA_TEST_SCREENSHOTS").isEmpty()) {
            QImage composite = makeDesktopImage(canvas);
            QPainter p(&composite);
            p.drawImage(0, 0, rendered);
            maybeSaveScreenshot(composite, u"live-overlay-composite.png"_s);
        }

        overlay.clearAll();
    }
}

TEST_CASE("Gemini Live tool calls strictly refuse withheld tools and Guide-mode input tools",
          "[live][integration][security]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    ToolRegistry tools;
    PolicyEngine policy(PolicyMode::Autonomous);
    AuditLog audit(dir.filePath(u"audit.jsonl"_s));
    ToolExecutor executor(&tools, &policy, &audit);

    int cameraCalls = 0;
    int moveAbsCalls = 0;
    int pressKeysCalls = 0;
    tools.add(FunctionTool::sync(
        ToolSpec{u"camera_snapshot"_s, u"Camera"_s, {}, false, false},
        [&cameraCalls](const QJsonObject &) -> Result<ToolResult> {
            ++cameraCalls;
            return ToolResult{u"frame"_s, std::nullopt};
        }));
    tools.add(FunctionTool::sync(
        ToolSpec{u"mouse_move_abs"_s, u"Move pointer"_s, {}, true, true},
        [&moveAbsCalls](const QJsonObject &) -> Result<ToolResult> {
            ++moveAbsCalls;
            return ToolResult{u"moved"_s, std::nullopt};
        }));
    tools.add(FunctionTool::sync(
        ToolSpec{u"press_keys"_s, u"Press keys"_s, {}, true, true},
        [&pressKeysCalls](const QJsonObject &) -> Result<ToolResult> {
            ++pressKeysCalls;
            return ToolResult{u"pressed"_s, std::nullopt};
        }));
    // Camera sharing is off by default: camera_snapshot is withheld in ToolRegistry.
    tools.withhold(u"camera_snapshot"_s, u"the user is not sharing the camera."_s);

    auto log = std::make_shared<SessionLog>();
    LiveHudBar hud;
    hud.setCoreAnimated(false);
    LiveOverlayWindow overlay;
    FakeScreenStream stream;

    Config config;
    ProviderConfig gemini;
    gemini.id = u"gemini"_s;
    gemini.kind = QString(kKindGemini);
    gemini.name = u"Gemini"_s;
    gemini.apiKey = u"AIza-withhold-test-key"_s;
    config.providers.append(gemini);
    config.activeProvider = gemini.id;

    LiveModeDeps deps;
    deps.hud = &hud;
    deps.overlay = &overlay;
    deps.screenStream = &stream;
    deps.tools = &tools;
    deps.executor = &executor;
    deps.createLiveSession = [log]() -> std::unique_ptr<ILiveSession> {
        return std::make_unique<FakeLiveSession>(log);
    };

    LiveModeController controller(std::move(deps));
    controller.setConfigOverride(config);

    // Act mode: camera_snapshot is STILL withheld and must be refused without executing.
    controller.enter(LiveModeKind::Act);
    QTest::qWait(20);
    REQUIRE(log->activeSession != nullptr);

    emit log->activeSession->toolCallRequested(LiveToolCall{u"call-cam"_s, u"camera_snapshot"_s, QJsonObject{}});
    QTest::qWait(10);
    CHECK(cameraCalls == 0);
    REQUIRE(log->sentToolResponses.size() == 1);
    CHECK(log->sentToolResponses.last().callId == u"call-cam"_s);
    CHECK_FALSE(log->sentToolResponses.last().ok);
    CHECK(log->sentToolResponses.last().resultText.contains(u"not sharing the camera"_s));

    // Guide mode: mouse_move_abs and press_keys are strictly blocked before reaching ToolExecutor.
    controller.setMode(LiveModeKind::Guide);
    emit log->activeSession->toolCallRequested(
        LiveToolCall{u"call-move"_s, u"mouse_move_abs"_s, QJsonObject{{u"x"_s, 100}, {u"y"_s, 200}}});
    emit log->activeSession->toolCallRequested(
        LiveToolCall{u"call-keys"_s, u"press_keys"_s, QJsonObject{{u"keys"_s, u"ctrl+w"_s}}});
    QTest::qWait(10);
    CHECK(moveAbsCalls == 0);
    CHECK(pressKeysCalls == 0);
    REQUIRE(log->sentToolResponses.size() == 3);
    CHECK_FALSE(log->sentToolResponses.at(1).ok);
    CHECK(log->sentToolResponses.at(1).resultText.contains(u"Guide mode"_s));
    CHECK_FALSE(log->sentToolResponses.at(2).ok);
    CHECK(log->sentToolResponses.at(2).resultText.contains(u"Guide mode"_s));

    // Polite "do it for me please" switches cleanly from Guide to Act and sends the prompt.
    CHECK(controller.handleVoiceUtterance(u"do it for me please"_s));
    CHECK(controller.mode() == LiveModeKind::Act);
    REQUIRE_FALSE(log->sentTexts.isEmpty());

    controller.exit();
}

TEST_CASE("Idle mouse movement does not false-pause Live Mode, while Urdu/phonetic voice approvals and new commands never deadlock",
          "[live][integration][fixes]") {
    LiveConfig cfg;
    cfg.mouseTakeover = true;
    cfg.mouseTakeoverPx = 48;
    LiveRig rig(u"AIza-live-fixes-key"_s, cfg);

    rig.controller->enter(LiveModeKind::Act);
    QTest::qWait(20);
    REQUIRE(rig.controller->isActive());
    REQUIRE(rig.controller->phase() == LivePhase::Watching);
    REQUIRE(rig.screenStream.isRunning());

    // 1. Moving the mouse while idle (Watching, zero synthetic moves) must NOT pause Live Mode or stop the stream.
    // Even though MouseTakeoverGuard itself detects physical cursor motion (>48 px from initial baseline),
    // LiveModeController ignores takeover while idle in Watching with no recent synthetic pointer moves.
    REQUIRE(rig.takeoverGuard.evaluateSample(QPoint(800, 600), 1200));
    QTest::qWait(10);
    CHECK(rig.controller->phase() == LivePhase::Watching);
    CHECK(rig.screenStream.isRunning());
    CHECK_FALSE(rig.hud.isPausedVisible());

    // Moving the mouse right after Nexa's synthetic move DOES trigger takeover pause cleanly.
    rig.takeoverGuard.noteSyntheticMove(QPoint(300, 300), 2000);
    CHECK_FALSE(rig.takeoverGuard.evaluateSample(QPoint(300, 300), 2020));
    REQUIRE(rig.takeoverGuard.evaluateSample(QPoint(760, 620), 2400));
    QTest::qWait(10);
    CHECK(rig.controller->phase() == LivePhase::PausedByUser);
    CHECK_FALSE(rig.screenStream.isRunning());

    rig.controller->resumeFromPause();
    REQUIRE(rig.controller->phase() == LivePhase::Watching);

    // 2. Phonetic STT & Roman/Nastaliq Urdu voice approvals settle accurately, with deny-first fail-safe.
    const auto testVoiceApproval = [&rig](quint64 id, const QString &utterance, bool expectedOutcome) {
        int calls = 0;
        bool outcome = !expectedOutcome;
        rig.controller->presentApproval(
            id, u"screen_act"_s, u"Click send"_s, u"sends a message"_s,
            [&calls, &outcome](bool ok) {
                ++calls;
                outcome = ok;
            });
        REQUIRE(rig.controller->hasPendingApproval());
        CHECK(rig.controller->handleVoiceUtterance(utterance));
        CHECK(calls == 1);
        CHECK(outcome == expectedOutcome);
        CHECK_FALSE(rig.controller->hasPendingApproval());
    };

    testVoiceApproval(201, u"Aprovo."_s, true);
    testVoiceApproval(202, u"Haan kar do."_s, true);
    testVoiceApproval(203, u"ہاں"_s, true);
    testVoiceApproval(204, u"Denai."_s, false);
    testVoiceApproval(205, u"Deny approved."_s, false); // fail-safe deny wins
    testVoiceApproval(206, u"نہیں"_s, false);

    // 3. A short ambiguous utterance keeps approval open with a clear hint, while a >=4-word new command
    // auto-dismisses the stale approval and executes the new request instead of deadlocking.
    int staleCalls = 0;
    bool staleOutcome = true;
    rig.controller->presentApproval(
        207, u"run_command"_s, u"rm -rf /tmp/foo"_s, u"runs a destructive command"_s,
        [&staleCalls, &staleOutcome](bool ok) {
            ++staleCalls;
            staleOutcome = ok;
        });
    REQUIRE(rig.controller->hasPendingApproval());

    const qsizetype sentBefore = rig.sessionLog->sentTexts.size();
    rig.controller->submitUserText(u"hello world"_s, u"live-voice"_s);
    CHECK(staleCalls == 0);
    CHECK(rig.controller->hasPendingApproval());
    CHECK(rig.hud.transcriptTicker().contains(u"Waiting for approval"_s));
    CHECK(rig.sessionLog->sentTexts.size() == sentBefore);

    rig.controller->submitUserText(u"Open Chrome and check the weather"_s, u"live-voice"_s);
    CHECK(staleCalls == 1);
    CHECK(staleOutcome == false);
    CHECK_FALSE(rig.controller->hasPendingApproval());
    CHECK(rig.sessionLog->sentTexts.size() == sentBefore + 1);
    CHECK(rig.sessionLog->sentTexts.last().text == u"Open Chrome and check the weather"_s);

    rig.controller->exit();
}

TEST_CASE("Live Mode voice preemption, quiet silencing, Guide auto-clear, and Overlay image coordinate scaling work end-to-end",
          "[live][integration][preempt]") {
    LiveRig rig(u"AIza-preempt-key"_s);
    rig.controller->enter(LiveModeKind::Act);
    QTest::qWait(20);
    REQUIRE(rig.controller->isActive());

    // 1. Start work, then preempt with an Urdu stop-and-switch command: interrupts old work and sends replacement.
    rig.controller->submitUserText(u"Switch terminal twice"_s, u"live-voice"_s);
    REQUIRE(rig.controller->phase() == LivePhase::Thinking);
    const int interruptsBefore = rig.sessionLog->interruptCalls;

    CHECK(rig.controller->handleVoiceUtterance(u"Ruko aur terminal minimize karo"_s));
    CHECK(rig.sessionLog->interruptCalls == interruptsBefore + 1);
    REQUIRE_FALSE(rig.sessionLog->sentTexts.isEmpty());
    CHECK(rig.sessionLog->sentTexts.last().text == u"terminal minimize karo"_s);

    // 2. Saying "chup" silences output without exiting Live Mode.
    CHECK(rig.controller->handleVoiceUtterance(u"Chup raho"_s));
    CHECK(rig.controller->isActive());
    CHECK(rig.hud.transcriptTicker() == u"Silenced"_s);

    // 3. Universal Guide mode natural auto-clear + OverlayTools imageSizeProvider coordinate scaling.
    rig.controller->toggleEngine(); // switch to Universal
    REQUIRE(rig.controller->engine() == LiveEngineKind::Universal);
    rig.controller->setMode(LiveModeKind::Guide);

    ToolRegistry overlayTools;
    LastGuidedTarget capturedTarget;
    registerOverlayTools(
        overlayTools, &rig.overlay, [] { return true; },
        [&capturedTarget, &rig](const LastGuidedTarget &t) {
            capturedTarget = t;
            rig.controller->noteGuidedTarget(t);
        },
        [] { return QSize(1280, 720); });

    ITool *annotate = overlayTools.find(u"overlay_annotate"_s);
    REQUIRE(annotate != nullptr);
    bool annotateOk = false;
    annotate->invoke(
        QJsonObject{{u"kind"_s, u"box"_s}, {u"x"_s, 100}, {u"y"_s, 100}, {u"w"_s, 80}, {u"h"_s, 40}, {u"label"_s, u"Save"_s}},
        [&annotateOk](Result<ToolResult> res) { annotateOk = res.isOk(); });
    REQUIRE(annotateOk);
    // OverlayTools used the attached 1280x720 image reference size (not 1920x1080), avoiding 33% drift!
    CHECK(capturedTarget.referenceSize == QSize(1280, 720));
    CHECK(rig.controller->lastGuidedTarget().has_value());
    CHECK_FALSE(rig.overlay.scene().items().isEmpty());

    // Simulate user clicking the highlighted button >700 ms later: frame change overlapping target auto-clears overlay.
    QTest::qWait(750);
    rig.screenStream.pushFrame(makeDesktopImage(QSize(1280, 720), QColor(0x33, 0x44, 0x55)), 0.15);
    QTest::qWait(10);
    CHECK_FALSE(rig.controller->lastGuidedTarget().has_value());
    CHECK(rig.overlay.scene().items().isEmpty());

    rig.controller->exit();
}
