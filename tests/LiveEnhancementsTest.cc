// Nexa Live 2.0 enhancements: C++ latency benchmarks, tri-engine routing (Gemini Live / OpenAI
// Realtime / Universal), smart WebSocket video gating, goAway handover reconnect, Privacy Shield
// HUD & voice blind toggle, visual pre-action approval preview, screen_act op="zoom" + visual diff
// verification, LiveSafety multi_click target-label guard, and zero-AI C++ fast path in Live Mode.

#include "app/AppController.h"
#include "app/LiveHudBar.h"
#include "app/LiveModeController.h"
#include "app/LiveOverlayWindow.h"
#include "app/RemoteBridge.h"
#include "core/ai/GeminiLiveProtocol.h"
#include "core/ai/ILiveSession.h"
#include "core/ai/OpenAiRealtimeProtocol.h"
#include "core/ai/OpenAiRealtimeSession.h"
#include "core/ai/ProviderRegistry.h"
#include "core/audit/AuditLog.h"
#include "core/config/Config.h"
#include "core/config/ConfigStore.h"
#include "core/intent/IntentRouter.h"
#include "core/intent/PcIntents.h"
#include "core/live/LiveSafety.h"
#include "core/live/LiveVoiceControl.h"
#include "core/live/PrivacyShield.h"
#include "core/net/HttpClient.h"
#include "core/policy/PanicController.h"
#include "core/policy/PolicyEngine.h"
#include "core/tools/FunctionTool.h"
#include "core/tools/ToolExecutor.h"
#include "core/tools/ToolRegistry.h"
#include "system/a11y/FastActionTools.h"
#include "system/input/IInputBackend.h"
#include "system/screen/FrameDiff.h"
#include "system/screen/IScreenStream.h"
#include "system/screen/ScreenStream.h"
#include "ui/NexaThemes.h"

#include "QtStringMakers.h"
#include "ScriptedProvider.h"

#include <QBuffer>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>
#include <QWebSocket>
#include <QWebSocketServer>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>
#include <vector>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

#ifdef NDEBUG
constexpr double kBuildScale = 1.0;
#else
constexpr double kBuildScale = 6.0;
#endif

QImage makePatternImage(int w, int h, const QColor &bg, const QColor &accent = QColor(0x38, 0xbd, 0xf8)) {
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(bg);
    QPainter p(&img);
    p.fillRect(w / 8, h / 8, w / 3, h / 4, accent);
    p.fillRect(w / 2, h / 2, w / 4, h / 5, QColor(0xfb, 0xbf, 0x24));
    return img;
}

QByteArray jpegOf(const QImage &img) {
    QByteArray bytes;
    QBuffer buf(&bytes);
    if (buf.open(QIODevice::WriteOnly)) img.save(&buf, "JPEG", 75);
    return bytes;
}

class FakeStream : public IScreenStream {
public:
    bool running{false};
    std::optional<ScreenFrame> latest;
    QImage rawNative;
    int startCalls{0};
    int stopCalls{0};
    quint64 seq{0};

    bool start(int) override {
        ++startCalls;
        running = true;
        emit runningChanged(true);
        return true;
    }
    void stop() override {
        ++stopCalls;
        running = false;
        if (pendingFreshCallback) {
            auto cb = std::exchange(pendingFreshCallback, nullptr);
            cb(Error{ErrorCode::Cancelled, u"Live screen stream stopped."_s});
        }
        emit runningChanged(false);
    }
    bool isRunning() const override { return running; }
    std::optional<ScreenFrame> latestFrame() const override { return latest; }
    void requestFreshFrame(std::function<void(Result<ScreenFrame>)> done) override {
        if (deferFreshRequests) {
            pendingFreshCallback = std::move(done);
            return;
        }
        if (latest) {
            done(*latest);
        } else {
            done(Error{ErrorCode::NotSupported, u"no frame"_s});
        }
    }
    bool deferFreshRequests{false};
    std::function<void(Result<ScreenFrame>)> pendingFreshCallback;
    QString backendName() const override { return u"fake-enhanced"_s; }
    void clearCachedFrame() override { latest.reset(); }

    std::optional<ScreenFrame> cropRegion(const QRect &imageRect, int maxSide = 960, int quality = 85) const override {
        Q_UNUSED(maxSide);
        if (!latest || rawNative.isNull()) return std::nullopt;
        const double sx = double(rawNative.width()) / double(std::max(1, latest->imageSize.width()));
        const double sy = double(rawNative.height()) / double(std::max(1, latest->imageSize.height()));
        const QRect nativeRect(int(imageRect.x() * sx), int(imageRect.y() * sy),
                               int(imageRect.width() * sx), int(imageRect.height() * sy));
        const QRect clamped = nativeRect.intersected(rawNative.rect());
        if (clamped.isEmpty()) return std::nullopt;
        QImage cut = rawNative.copy(clamped);
        ScreenFrame out;
        QBuffer buf(&out.jpeg);
        if (!buf.open(QIODevice::WriteOnly) || !cut.save(&buf, "JPEG", quality)) return std::nullopt;
        out.image = cut;
        out.imageSize = cut.size();
        out.realSize = clamped.size();
        out.cropScreenRect = clamped;
        out.scale = 1.0;
        out.sequence = latest->sequence;
        return out;
    }

    void push(const QImage &img, double changeScore, qint64 tsMs, double encodeMs = 1.2, bool reused = false,
              std::optional<QRect> dirtyRectOverride = std::nullopt) {
        ScreenFrame f;
        f.image = img;
        f.jpeg = jpegOf(img);
        f.imageSize = img.size();
        f.realSize = rawNative.isNull() ? img.size() : rawNative.size();
        f.scale = double(f.realSize.width()) / double(std::max(1, f.imageSize.width()));
        f.timestampMs = tsMs;
        f.changeScore = changeScore;
        f.dirtyRect = dirtyRectOverride.has_value() ? *dirtyRectOverride : (changeScore > 0.0 ? img.rect() : QRect{});
        f.sequence = ++seq;
        f.encodeMs = encodeMs;
        f.jpegReused = reused;
        latest = f;
        emit frameReady(f);
    }
};

struct MockLog {
    struct ToolResp {
        QString callId;
        QString toolName;
        QString resultText;
        bool ok{true};
        bool hasImage{false};
    };

    QString name;
    int connects{0};
    int disconnects{0};
    int clearScreenCalls{0};
    QList<QByteArray> frames;
    QList<ToolResp> toolResponses;
    QPointer<ILiveSession> active;
};

class MockLiveSession : public ILiveSession {
public:
    MockLiveSession(QString name, std::shared_ptr<MockLog> log) : name_(std::move(name)), log_(std::move(log)) {
        log_->active = this;
    }
    void connectSession(const LiveSessionConfig &) override {
        ++log_->connects;
        status_ = LiveSessionStatus::Ready;
        emit statusChanged(status_);
        emit connected();
    }
    void disconnectSession() override {
        ++log_->disconnects;
        status_ = LiveSessionStatus::Disconnected;
        emit statusChanged(status_);
        emit disconnected();
    }
    LiveSessionStatus status() const override { return status_; }
    QString providerName() const override { return name_; }
    void sendAudioPcm16k(const QByteArray &) override {}
    void sendVideoFrameJpeg(const QByteArray &jpeg) override { log_->frames.append(jpeg); }
    void clearScreenContext() override { ++log_->clearScreenCalls; }
    void sendUserText(const QString &, bool) override {}
    void sendToolResponse(const QString &callId, const QString &toolName, const QString &resultText, bool ok,
                          const std::optional<ImageAttachment> &image) override {
        log_->toolResponses.append(MockLog::ToolResp{callId, toolName, resultText, ok, image.has_value()});
    }
    void interrupt() override {}

private:
    QString name_;
    std::shared_ptr<MockLog> log_;
    LiveSessionStatus status_{LiveSessionStatus::Disconnected};
};

class StubInput : public IInputBackend {
public:
    QString name() const override { return u"stub"_s; }
    QString reach() const override { return u"all"_s; }
    void typeText(const QString &, Done done) override { done(QString()); }
    void pressKeys(const QList<int> &, Done done) override { done(QString()); }
    void mouseMove(int, int, Done done) override { done(QString()); }
    void mouseMoveAbs(int, int, int, int, Done done) override { done(QString()); }
    void mouseClick(int, int, Done done) override { done(QString()); }
    void mouseScroll(int, int, Done done) override { done(QString()); }
};

} // namespace

TEST_CASE("Nexa Live C++ latency benchmark: diff-first zero-encode skip, FrameDiff, PrivacyShield, and PCM resampler",
          "[live][benchmark]") {
    using Clock = std::chrono::steady_clock;

    // 1. 1920x1080 ScreenStream::encodeFrame changed vs identical zero-encode reuse.
    const QImage raw1080 = makePatternImage(1920, 1080, QColor(0x12, 0x18, 0x24));
    const ScreenFrame first =
        ScreenStream::encodeFrame(raw1080, QImage{}, QByteArray{}, 1, 1000, 1280, 75, true, false, {}, {});
    REQUIRE_FALSE(first.jpeg.isEmpty());
    CHECK_FALSE(first.jpegReused);

    // Measure changed frame vs identical frame (diff-first zero-encode skip).
    QImage rawChanged = raw1080.copy();
    {
        QPainter p(&rawChanged);
        p.fillRect(300, 200, 260, 140, QColor(0xef, 0x44, 0x44));
    }

    auto measureMs = [](auto &&fn, int iters) {
        std::vector<double> samples;
        samples.reserve(iters);
        for (int i = 0; i < iters; ++i) {
            const auto t0 = Clock::now();
            fn();
            const auto t1 = Clock::now();
            samples.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
        }
        std::sort(samples.begin(), samples.end());
        return samples[samples.size() / 2];
    };

    ScreenFrame lastSkipped;
    const double changedMs = measureMs([&] {
        (void)ScreenStream::encodeFrame(rawChanged, first.image, first.jpeg, 2, 1100, 1280, 75, true, false, {}, {});
    }, 7);
    const double skippedMs = measureMs([&] {
        lastSkipped = ScreenStream::encodeFrame(raw1080, first.image, first.jpeg, 3, 1200, 1280, 75, true, false, {}, {});
    }, 11);

    CHECK(lastSkipped.jpegReused);
    CHECK(lastSkipped.changeScore == 0.0);
    CHECK(lastSkipped.jpeg == first.jpeg);
    CHECK(skippedMs < changedMs);
    CHECK(skippedMs < 15.0 * kBuildScale);

    // 2. FrameDiff 1280x720 latency.
    const double diffMs = measureMs([&] {
        const FrameDiff d = computeFrameDiff(first.image, first.image);
        REQUIRE(d.changeScore == 0.0);
    }, 15);
    CHECK(diffMs < 5.0 * kBuildScale);

    // 3. 16kHz -> 24kHz PCM16 resampler for 100 ms audio chunk (1600 samples = 3200 bytes).
    const QByteArray audio100ms(3200, '\x12');
    const double resampleMs = measureMs([&] {
        const QByteArray out = OpenAiRealtimeProtocol::resamplePcm16kTo24k(audio100ms);
        REQUIRE(out.size() == 4800);
    }, 25);
    CHECK(resampleMs < 2.0 * kBuildScale);

    // 4. PrivacyShield window classification + full-frame redaction latency.
    const double shieldMs = measureMs([&] {
        const PrivacyAssessment a = PrivacyShield::classifyWindow(u"1Password"_s, u"Vault"_s);
        REQUIRE(a.sensitive);
        QImage copy = first.image.copy();
        REQUIRE(ScreenStream::applyPrivacyRedaction(copy, true, a.reason, {}));
    }, 7);
    CHECK(shieldMs < 15.0 * kBuildScale);

    std::printf("\n=== Nexa Live 2.0 C++ Latency Benchmarks (median ms) ===\n"
                "  1080p->720p changed frame encode : %6.2f ms\n"
                "  1080p->720p identical skip reuse : %6.2f ms (%.1fx faster)\n"
                "  720p FrameDiff (160x90 grid)     : %6.3f ms\n"
                "  100ms PCM 16kHz->24kHz resample  : %6.3f ms\n"
                "  PrivacyShield classify + redact  : %6.2f ms\n"
                "========================================================\n",
                changedMs, skippedMs, changedMs / std::max(skippedMs, 0.01), diffMs, resampleMs, shieldMs);
    std::fflush(stdout);
}

TEST_CASE("Tri-engine routing, smart video gating, goAway handover, Privacy blind toggle, and approval preview",
          "[live][integration][enhancements]") {
    Config cfg;
    ProviderConfig gem;
    gem.id = u"gemini"_s;
    gem.kind = QString(kKindGemini);
    gem.name = u"Gemini"_s;
    gem.apiKey = u"AIza-tri-test-key"_s;
    ProviderConfig oai;
    oai.id = u"openai"_s;
    oai.kind = QString(kKindOpenAiCompatible);
    oai.name = u"OpenAI"_s;
    oai.baseUrl = u"https://api.openai.com/v1"_s;
    oai.apiKey = u"sk-proj-tri-test-key"_s;
    ProviderConfig uni;
    uni.id = u"claude-code"_s;
    uni.kind = QString(kKindClaudeCode);
    uni.name = u"Claude Code"_s;
    cfg.providers = {gem, oai, uni};
    cfg.activeProvider = uni.id;

    // Pure engine resolution matrix.
    CHECK(LiveModeController::resolveEngine(cfg, true, true) == LiveEngineKind::GeminiLive);
    CHECK(LiveModeController::resolveEngine(cfg, false, true) == LiveEngineKind::OpenAiRealtime);
    cfg.live.engine = u"openai-realtime"_s;
    CHECK(LiveModeController::resolveEngine(cfg, true, true) == LiveEngineKind::OpenAiRealtime);
    cfg.live.engine = u"auto"_s;

    auto gemLog = std::make_shared<MockLog>(MockLog{u"Gemini"_s});
    auto oaiLog = std::make_shared<MockLog>(MockLog{u"OpenAI"_s});
    LiveHudBar hud;
    hud.setCoreAnimated(false);
    hud.applyTheme(NexaThemes::resolve(u"hud-jarvis"_s));
    LiveOverlayWindow overlay;
    FakeStream stream;

    LiveModeController controller(LiveModeDeps{
        .screenStream = &stream,
        .overlay = &overlay,
        .hud = &hud,
        .createLiveSession = [gemLog]() -> std::unique_ptr<ILiveSession> {
            return std::make_unique<MockLiveSession>(u"Gemini Live"_s, gemLog);
        },
        .createOpenAiRealtimeSession = [oaiLog]() -> std::unique_ptr<ILiveSession> {
            return std::make_unique<MockLiveSession>(u"OpenAI Realtime"_s, oaiLog);
        },
    });
    controller.setConfigOverride(cfg);
    controller.enter(LiveModeKind::Act);
    REQUIRE(controller.engine() == LiveEngineKind::GeminiLive);
    REQUIRE(gemLog->connects == 1);

    // Smart video frame gating: 1st frame sends, identical 0.0 frame is skipped, changed frame sends!
    const QImage img = makePatternImage(640, 360, QColor(0x16, 0x20, 0x30));
    stream.push(img, 0.0, 1000, 12.0, false);
    CHECK(gemLog->frames.size() == 1);
    stream.push(img, 0.0, 1500, 0.4, true);
    CHECK(gemLog->frames.size() == 1); // identical frame skipped!
    CHECK(controller.metrics().videoFramesSkipped == 1);
    CHECK(controller.metrics().bytesSaved > 0);
    stream.push(img, 0.12, 2000, 10.0, false);
    CHECK(gemLog->frames.size() == 2); // real UI change sent immediately!

    // Proactive goAway handover reconnects cleanly while idle without falling back to Universal.
    REQUIRE(gemLog->active != nullptr);
    emit gemLog->active->goAwayReceived(u"30s"_s);
    CHECK(controller.engine() == LiveEngineKind::GeminiLive);
    CHECK(gemLog->connects == 2);

    // HUD engine cycle: GeminiLive -> OpenAiRealtime -> Universal -> GeminiLive.
    controller.toggleEngine();
    CHECK(controller.engine() == LiveEngineKind::OpenAiRealtime);
    CHECK(oaiLog->connects == 1);
    CHECK(hud.engine() == LiveEngineKind::OpenAiRealtime);

    controller.toggleEngine();
    CHECK(controller.engine() == LiveEngineKind::Universal);
    controller.toggleEngine();
    CHECK(controller.engine() == LiveEngineKind::GeminiLive);

    // Privacy Shield screen blind toggle via voice & HUD button keeps Live session active while stopping screen stream.
    CHECK(LiveVoiceControl::parse(u"hide my screen"_s).kind == VoiceControlKind::HideScreen);
    CHECK(LiveVoiceControl::parse(u"screen chhupao"_s).kind == VoiceControlKind::HideScreen);
    CHECK(LiveVoiceControl::parse(u"show my screen"_s).kind == VoiceControlKind::ShowScreen);
    CHECK(LiveVoiceControl::parse(u"screen dikhao"_s).kind == VoiceControlKind::ShowScreen);

    CHECK(controller.handleVoiceUtterance(u"hide my screen"_s));
    CHECK(controller.isActive());
    CHECK(controller.state().isScreenBlinded());
    CHECK_FALSE(controller.state().screenWatchActive());
    CHECK_FALSE(stream.isRunning());
    CHECK_FALSE(stream.latestFrame().has_value()); // Stale cached frame cleared on blind!
    CHECK_FALSE(overlay.scene().watchBorderActive());
    CHECK(hud.isScreenBlinded());

    // Clicking HUD privacy button unblinds screen watching cleanly.
    auto *privacyBtn = hud.findChild<QToolButton *>(u"livePrivacyButton"_s);
    REQUIRE(privacyBtn != nullptr);
    privacyBtn->click();
    CHECK_FALSE(controller.state().isScreenBlinded());
    CHECK(controller.state().screenWatchActive());
    CHECK(stream.isRunning());
    CHECK(overlay.scene().watchBorderActive());

    // Visual Pre-Action Approval Preview draws and cleans up the exact confirmation highlight box on the overlay.
    bool decision = false;
    controller.presentApproval(
        901, u"screen_act"_s, u"Click Delete"_s, u"performs a destructive or delete action"_s,
        [&decision](bool ok) { decision = ok; }, QPoint(320, 180), QSize(640, 360));
    bool foundPreview = false;
    for (const OverlayItem &item : overlay.scene().items()) {
        if (item.id == u"nexa-approval-preview"_s) {
            foundPreview = true;
            CHECK(item.label.contains(u"Click Delete"_s));
        }
    }
    CHECK(foundPreview);

    controller.answerApproval(901, false);
    CHECK_FALSE(decision);
    for (const OverlayItem &item : overlay.scene().items()) {
        CHECK(item.id != u"nexa-approval-preview"_s);
    }

    // Gemini Live setup message carries low-latency VAD configuration.
    LiveSessionConfig gemCfg;
    gemCfg.lowLatencyVad = true;
    const QJsonObject setup = GeminiLiveProtocol::buildSetupMessage(gemCfg).value(u"setup"_s).toObject();
    CHECK(setup.value(u"realtimeInputConfig"_s).toObject().value(u"activityHandling"_s).toString()
          == u"START_OF_ACTIVITY_INTERRUPTS"_s);
    CHECK(setup.value(u"realtimeInputConfig"_s)
              .toObject()
              .value(u"automaticActivityDetection"_s)
              .toObject()
              .value(u"silenceDurationMs"_s)
              .toInt()
          == 400);

    controller.exit();
}

TEST_CASE("screen_act supports op=zoom native-res crop, Visual diff verification, and LiveSafety catches multi_click targets",
          "[live][fast-action][safety]") {
    // 1. LiveSafety catches sensitive target labels inside screen_act multi_click!
    ToolSpec actSpec;
    actSpec.name = u"screen_act"_s;
    actSpec.mutating = true;
    actSpec.privileged = true;

    const QJsonObject riskyMultiClick{{u"actions"_s, QJsonArray{QJsonObject{
        {u"op"_s, u"multi_click"_s},
        {u"targets"_s,
         QJsonArray{
             QJsonObject{{u"x"_s, 100}, {u"y"_s, 100}, {u"label"_s, u"Select row"_s}},
             QJsonObject{{u"x"_s, 400}, {u"y"_s, 500}, {u"label"_s, u"Delete Account"_s}},
         }},
    }}}};
    const LiveSafetyAssessment gated = LiveSafety::classify(actSpec, riskyMultiClick);
    CHECK_FALSE(gated.allowedWithoutPrompt);
    CHECK(gated.sensitive);

    // LiveSafety must ALSO catch stringified JSON and single-quoted Python-style actions & targets!
    const QJsonObject stringifiedRisky{{
        u"actions"_s,
        uR"([{"op":"click","x":400,"y":500,"label":"Delete Account"}])"_s,
    }};
    CHECK_FALSE(LiveSafety::classify(actSpec, stringifiedRisky).allowedWithoutPrompt);
    const QJsonObject pythonStyleRisky{{
        u"actions"_s,
        u"[{'op':'multi_click','targets':[{'x':10,'y':20,'label':'Buy Now'}]}]"_s,
    }};
    CHECK_FALSE(LiveSafety::classify(actSpec, pythonStyleRisky).allowedWithoutPrompt);

    // 2. screen_act op="zoom" crops native 2560x1440 pixels without downscale blur and reports exact mapping.
    FakeStream stream;
    stream.running = true;
    stream.rawNative = makePatternImage(2560, 1440, QColor(0x10, 0x15, 0x20));
    stream.push(stream.rawNative.scaled(1280, 720), 0.5, 1000);

    StubInput input;
    qint64 measuredActionMs = -1;
    double measuredDiff = -1.0;
    ToolRegistry registry;
    registerFastActionTools(registry, FastActionDeps{
        .input = [&input] { return &input; },
        .screenStream = &stream,
        .allowed = [] { return true; },
        .onBatchMetrics = [&](qint64 actMs, qint64, double diff) {
            measuredActionMs = actMs;
            measuredDiff = diff;
        },
    });
    ITool *tool = registry.find(u"screen_act"_s);
    REQUIRE(tool != nullptr);

    // Invalid tiny zoom (< 16 px) rejected cleanly.
    CHECK_FALSE(parseActionBatch(QJsonObject{{u"actions"_s, QJsonArray{
        QJsonObject{{u"op"_s, u"zoom"_s}, {u"x"_s, 10}, {u"y"_s, 10}, {u"w"_s, 8}, {u"h"_s, 8}},
    }}}));

    Result<ToolResult> zoomRes = Error{ErrorCode::Unknown, {}};
    bool done = false;
    tool->invoke(QJsonObject{{u"actions"_s, QJsonArray{
        QJsonObject{{u"op"_s, u"zoom"_s}, {u"x"_s, 100}, {u"y"_s, 100}, {u"w"_s, 200}, {u"h"_s, 150}},
    }}}, [&](Result<ToolResult> r) {
        zoomRes = std::move(r);
        done = true;
    });
    REQUIRE(QTest::qWaitFor([&] { return done; }, 3000));
    REQUIRE(zoomRes);
    REQUIRE(zoomRes.value().image.has_value());
    CHECK(zoomRes.value().text.contains(u"Zoomed native-resolution crop attached"_s));
    QImage zoomedDecoded;
    REQUIRE(zoomedDecoded.loadFromData(zoomRes.value().image->data, "JPEG"));
    // 200x150 in 1280x720 image space = 400x300 native pixels from 2560x1440 screen!
    CHECK(zoomedDecoded.size() == QSize(400, 300));

    // Edge-clipped zoom in space="screen" must convert cleanly and compute post-clamp scale (not unclipped width).
    Result<ToolResult> edgeZoomRes = Error{ErrorCode::Unknown, {}};
    done = false;
    tool->invoke(
        QJsonObject{{u"space"_s, u"screen"_s},
                    {u"actions"_s, QJsonArray{
                        QJsonObject{{u"op"_s, u"zoom"_s}, {u"x"_s, 2360}, {u"y"_s, 1240}, {u"w"_s, 400}, {u"h"_s, 400}},
                    }}},
        [&](Result<ToolResult> r) {
            edgeZoomRes = std::move(r);
            done = true;
        });
    REQUIRE(QTest::qWaitFor([&] { return done; }, 3000));
    REQUIRE(edgeZoomRes);
    REQUIRE(edgeZoomRes.value().image.has_value());
    QImage edgeDecoded;
    REQUIRE(edgeDecoded.loadFromData(edgeZoomRes.value().image->data, "JPEG"));
    // Clamped to 2560-2360 = 200 x 1440-1240 = 200 native pixels (scale 1.000 in screen coords, 0.500 in image coords).
    CHECK(edgeDecoded.size() == QSize(200, 200));
    CHECK(edgeZoomRes.value().text.contains(u"screen (2360,1240 200x200)"_s));
    CHECK(edgeZoomRes.value().text.contains(u"sx=2360 + cx*1.000"_s));

    // Cancelling wait_stable mid-wait must disconnect frameReady cleanly without leaking or firing later.
    bool stableCancelled = false;
    tool->invoke(QJsonObject{{u"actions"_s, QJsonArray{
        QJsonObject{{u"op"_s, u"wait_stable"_s}, {u"ms"_s, 1500}},
    }}}, [&](Result<ToolResult> r) {
        stableCancelled = !r && r.error().code == ErrorCode::Cancelled;
    });
    tool->cancel();
    CHECK(stableCancelled);
    // Subsequent frame emissions must not invoke anything on the cancelled wait_stable.
    stream.push(stream.rawNative.scaled(1280, 720), 0.0, 2000);

    // [zoom, click] must return the post-click full frame rather than the stale pre-click zoom.
    Result<ToolResult> zoomThenClick = Error{ErrorCode::Unknown, {}};
    done = false;
    tool->invoke(QJsonObject{{u"actions"_s, QJsonArray{
        QJsonObject{{u"op"_s, u"zoom"_s}, {u"x"_s, 100}, {u"y"_s, 100}, {u"w"_s, 200}, {u"h"_s, 150}},
        QJsonObject{{u"op"_s, u"click"_s}, {u"x"_s, 150}, {u"y"_s, 150}},
    }}}, [&](Result<ToolResult> r) {
        zoomThenClick = std::move(r);
        done = true;
    });
    REQUIRE(QTest::qWaitFor([&] { return done; }, 3000));
    REQUIRE(zoomThenClick);
    CHECK(zoomThenClick.value().text.contains(u"Post-action frame attached"_s));
    CHECK_FALSE(zoomThenClick.value().text.contains(u"Zoomed native-resolution crop attached"_s));

    // 3. Visual diff verification on normal click reports 0.0% when screen didn't change.
    Result<ToolResult> clickRes = Error{ErrorCode::Unknown, {}};
    done = false;
    tool->invoke(QJsonObject{{u"actions"_s, QJsonArray{
        QJsonObject{{u"op"_s, u"click"_s}, {u"x"_s, 100}, {u"y"_s, 100}},
    }}}, [&](Result<ToolResult> r) {
        clickRes = std::move(r);
        done = true;
    });
    REQUIRE(QTest::qWaitFor([&] { return done; }, 3000));
    REQUIRE(clickRes);
    CHECK(clickRes.value().text.contains(u"Visual diff: 0.0%"_s));
    CHECK(measuredActionMs >= 0);
    CHECK(measuredDiff == Catch::Approx(0.0));
}

TEST_CASE("AppController::submitLive executes local C++ fast-path OS commands in <50ms with zero AI calls",
          "[live][fast-path][latency]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());

    ConfigStore store(dir.filePath(u"config.json"_s));
    HttpClient http;
    ProviderRegistry providers(&http);
    ToolRegistry tools;
    PolicyEngine policy;
    AuditLog audit(dir.filePath(u"audit.jsonl"_s));
    ToolExecutor executor(&tools, &policy, &audit);
    PanicController panic;

    IntentRouter router([&tools](const QString &t) { return tools.contains(t); });
    router.add(std::make_unique<AudioIntent>());
    router.add(std::make_unique<MediaIntent>());
    router.add(std::make_unique<ScreenIntent>());

    QList<QPointer<test::ScriptedProvider>> made;
    providers.registerKind(u"scripted"_s, [&](const ProviderConfig &, HttpClient *) {
        auto p = std::make_unique<test::ScriptedProvider>();
        p->script = {test::ScriptedProvider::Reply{u"I see your desktop."_s, {}, {}}};
        made.append(p.get());
        return std::unique_ptr<IAiProvider>(std::move(p));
    });

    int volumeCalls = 0;
    int lastLevel = -1;
    tools.add(FunctionTool::sync(ToolSpec{u"set_volume"_s, u"Volume"_s, {}}, [&](const QJsonObject &args) -> Result<ToolResult> {
        ++volumeCalls;
        lastLevel = args.value(u"level"_s).toInt(-1);
        return ToolResult{u"Volume set to %1%"_s.arg(lastLevel), std::nullopt};
    }));
    tools.add(FunctionTool::sync(ToolSpec{u"take_screenshot"_s, u"Shot"_s, {}}, [](const QJsonObject &) -> Result<ToolResult> {
        return ToolResult{u"Screenshot"_s, ImageAttachment{"JPG", u"image/jpeg"_s}};
    }));

    Config cfg;
    cfg.providers = {ProviderConfig{.id = u"scripted"_s, .kind = u"scripted"_s, .name = u"Scripted"_s, .requiresKey = false}};
    cfg.activeProvider = u"scripted"_s;
    cfg.live.lowLatencyMode = true;

    AppController controller(
        AppServices{.store = &store,
                    .providers = &providers,
                    .tools = &tools,
                    .executor = &executor,
                    .router = &router,
                    .panic = &panic,
                    .policy = &policy},
        cfg, u"live-fastpath-pc"_s);
    controller.start();
    REQUIRE(QTest::qWaitFor([&] { return !controller.currentModel().isEmpty() || made.size() >= 2; }, 2'000));
    controller.setLiveModeActive(true);
    controller.setScreenShared(true);

    bool finished = false;
    QObject::connect(&controller, &AppController::replyFinished, &controller, [&] { finished = true; });

    QElapsedTimer clock;
    clock.start();
    const quint64 id = controller.submitLive(u"set volume to 40"_s, u"live-voice"_s, {}, {});
    REQUIRE(id > 0);
    REQUIRE(QTest::qWaitFor([&] { return finished; }, 3000));
    const qint64 elapsed = clock.elapsed();

    CHECK(volumeCalls == 1);
    CHECK(lastLevel == 40);
    CHECK(elapsed < 50 * qint64(kBuildScale));
    for (const QPointer<test::ScriptedProvider> &p : made) {
        if (p) CHECK(p->requests.isEmpty()); // 0 AI round-trips!
    }

    // Guide mode strictly withholds desktop input tools and must NOT fire mutating fast-path actions directly.
    controller.withholdDesktopInputTools(true);
    finished = false;
    const quint64 guideId = controller.submitLive(u"set volume to 80"_s, u"live-voice"_s, {}, {});
    REQUIRE(guideId > 0);
    REQUIRE(QTest::qWaitFor([&] { return finished; }, 3000));
    CHECK(volumeCalls == 1); // unchanged — routed through AI agent instead of local fast-path mutation!
    controller.withholdDesktopInputTools(false);

    // LiveModeController Universal fast path must bypass fresh-frame stall and record fast-path ⚡ badge.
    FakeStream staleStream;
    LiveHudBar liveHud;
    liveHud.setCoreAnimated(false);
    LiveModeController liveCtrl(LiveModeDeps{
        .app = &controller,
        .screenStream = &staleStream,
        .hud = &liveHud,
    });
    liveCtrl.enter(LiveModeKind::Act);
    REQUIRE(liveCtrl.engine() == LiveEngineKind::Universal);
    // Screen blind must withhold screen sharing from AppController as well as stopping the stream.
    CHECK(controller.isScreenShared());
    liveCtrl.setScreenBlinded(true);
    CHECK_FALSE(controller.isScreenShared());
    liveCtrl.setScreenBlinded(false);
    CHECK(controller.isScreenShared());

    // Even with NO cached frame in staleStream, local fast-path executes immediately without waiting 600ms!
    finished = false;
    clock.restart();
    liveCtrl.submitUserText(u"set volume to 55"_s, u"live-voice"_s);
    REQUIRE(QTest::qWaitFor([&] { return finished; }, 3000));
    CHECK(clock.elapsed() < 150 * qint64(kBuildScale));
    CHECK(volumeCalls == 2);
    CHECK(lastLevel == 55);
    CHECK(liveCtrl.metrics().fastPathHits == 1);
    CHECK(liveCtrl.metrics().compactBadge().endsWith(u"⚡"_s));
    liveCtrl.exit();

    // New LiveConfig fields round-trip cleanly.
    Config rtCfg;
    rtCfg.live.engine = u"openai-realtime"_s;
    rtCfg.live.openaiRealtimeModel = u"gpt-4o-realtime-preview"_s;
    rtCfg.live.openaiRealtimeVoice = u"coral"_s;
    rtCfg.live.privacyShield = false;
    rtCfg.live.privacyBlockedApps = {u"Signal"_s, u"KeePass"_s};
    rtCfg.live.lowLatencyMode = false;
    const LiveConfig decoded = LiveConfig::fromJson(rtCfg.live.toJson());
    CHECK(decoded == rtCfg.live);
}

TEST_CASE("Guide Mode target auto-clear works across Gemini Live, OpenAI Realtime, and Universal engines",
          "[live][guide][regression]") {
    struct EngineRig {
        EngineRig(LiveEngineKind eng, QString pref) : expectedEngine(eng), enginePref(std::move(pref)) {}

        LiveEngineKind expectedEngine;
        QString enginePref;
        std::shared_ptr<MockLog> gemLog{std::make_shared<MockLog>(MockLog{u"Gemini"_s})};
        std::shared_ptr<MockLog> oaiLog{std::make_shared<MockLog>(MockLog{u"OpenAI"_s})};
        LiveHudBar hud;
        LiveOverlayWindow overlay;
        FakeStream stream;
        std::unique_ptr<LiveModeController> controller;

        void init() {
            hud.setCoreAnimated(false);
            hud.applyTheme(NexaThemes::resolve(u"hud-jarvis"_s));
            Config cfg;
            ProviderConfig gem;
            gem.id = u"gemini"_s;
            gem.kind = QString(kKindGemini);
            gem.name = u"Gemini"_s;
            gem.apiKey = u"AIza-guide-test-key"_s;
            ProviderConfig oai;
            oai.id = u"openai"_s;
            oai.kind = QString(kKindOpenAiCompatible);
            oai.name = u"OpenAI"_s;
            oai.baseUrl = u"https://api.openai.com/v1"_s;
            oai.apiKey = u"sk-proj-guide-test-key"_s;
            ProviderConfig uni;
            uni.id = u"claude-code"_s;
            uni.kind = QString(kKindClaudeCode);
            uni.name = u"Claude Code"_s;
            cfg.providers = {gem, oai, uni};
            cfg.activeProvider = uni.id;
            cfg.live.engine = enginePref;

            controller = std::make_unique<LiveModeController>(LiveModeDeps{
                .screenStream = &stream,
                .overlay = &overlay,
                .hud = &hud,
                .createLiveSession = [log = gemLog]() -> std::unique_ptr<ILiveSession> {
                    return std::make_unique<MockLiveSession>(u"Gemini Live"_s, log);
                },
                .createOpenAiRealtimeSession = [log = oaiLog]() -> std::unique_ptr<ILiveSession> {
                    return std::make_unique<MockLiveSession>(u"OpenAI Realtime"_s, log);
                },
            });
            controller->setConfigOverride(cfg);
            controller->enter(LiveModeKind::Guide);
            REQUIRE(controller->engine() == expectedEngine);

            OverlayAnnotationRequest ann;
            ann.id = u"guide-step-1"_s;
            ann.kind = u"box"_s;
            ann.x = 160;
            ann.y = 120;
            ann.w = 80;
            ann.h = 40;
            ann.label = u"Save"_s;
            ann.referenceSize = QSize(640, 360);
            overlay.addAnnotation(ann);
            controller->noteGuidedTarget(LastGuidedTarget{QPoint(200, 140), QSize(640, 360), u"Save"_s});
            REQUIRE(controller->phase() == LivePhase::Guiding);
            REQUIRE(controller->lastGuidedTarget().has_value());
            REQUIRE(overlay.scene().items().size() == 1);
        }

        MockLog *activeRealtimeLog() const {
            if (expectedEngine == LiveEngineKind::GeminiLive) return gemLog.get();
            if (expectedEngine == LiveEngineKind::OpenAiRealtime) return oaiLog.get();
            return nullptr;
        }
    };

    EngineRig geminiRig(LiveEngineKind::GeminiLive, u"gemini-live"_s);
    EngineRig openAiRig(LiveEngineKind::OpenAiRealtime, u"openai-realtime"_s);
    EngineRig universalRig(LiveEngineKind::Universal, u"active-provider"_s);
    EngineRig *rigs[] = {&geminiRig, &openAiRig, &universalRig};

    const QImage frameImg = makePatternImage(640, 360, QColor(0x16, 0x20, 0x30));
    for (EngineRig *rig : rigs) {
        rig->init();
        // Immediate change (< 700 ms debounce) must NOT auto-clear yet, while still streaming to realtime session.
        rig->stream.push(frameImg, 0.25, 1000, 5.0, false, QRect(180, 125, 40, 30));
        CHECK(rig->controller->lastGuidedTarget().has_value());
        CHECK(rig->overlay.scene().items().size() == 1);
        if (MockLog *log = rig->activeRealtimeLog()) {
            CHECK(log->frames.size() == 1);
        }
    }

    // Wait past the 700 ms debounce once for all three engines in parallel.
    QTest::qWait(750);

    for (EngineRig *rig : rigs) {
        // Low changeScore (< 0.06) must NOT clear the highlight.
        rig->stream.push(frameImg, 0.03, 2000, 2.0, false, QRect(180, 125, 40, 30));
        CHECK(rig->controller->lastGuidedTarget().has_value());
        CHECK(rig->overlay.scene().items().size() == 1);

        // Medium change (0.08) outside the target area must NOT clear the highlight.
        rig->stream.push(frameImg, 0.08, 2200, 2.0, false, QRect(520, 300, 40, 30));
        CHECK(rig->controller->lastGuidedTarget().has_value());
        CHECK(rig->overlay.scene().items().size() == 1);

        // While awaiting approval in Guide Mode, frame changes must NOT wipe the approval preview or guided target.
        bool approved = false;
        rig->controller->presentApproval(
            777, u"run_command"_s, u"Confirm action"_s, u"sensitive"_s, [&approved](bool ok) { approved = ok; },
            QPoint(200, 140), QSize(640, 360));
        REQUIRE(rig->controller->phase() == LivePhase::AwaitingApproval);
        rig->stream.push(frameImg, 0.20, 2300, 2.0, false, QRect(180, 125, 40, 30));
        CHECK(rig->controller->lastGuidedTarget().has_value());
        bool hasPreview = false;
        for (const OverlayItem &item : rig->overlay.scene().items()) {
            if (item.id == u"nexa-approval-preview"_s) hasPreview = true;
        }
        CHECK(hasPreview);
        rig->controller->answerApproval(777, false);
        CHECK_FALSE(approved);
        REQUIRE(rig->controller->phase() == LivePhase::Guiding);

        const qsizetype framesBeforeClick = rig->activeRealtimeLog() ? rig->activeRealtimeLog()->frames.size() : 0;

        // Change intersecting the guided target region MUST auto-clear on Gemini Live, OpenAI Realtime, AND Universal!
        rig->stream.push(frameImg, 0.08, 2500, 2.0, false, QRect(190, 130, 30, 20));
        CHECK_FALSE(rig->controller->lastGuidedTarget().has_value());
        CHECK(rig->overlay.scene().items().isEmpty());
        CHECK(rig->controller->phase() == LivePhase::Watching);
        CHECK(rig->hud.transcriptTicker().contains(u"Nice — step updated"_s));
        if (MockLog *log = rig->activeRealtimeLog()) {
            CHECK(log->frames.size() == framesBeforeClick + 1);
        }

        // Also verify scaled referenceSize (1920x1080 -> 640x360) auto-clear while phase is Listening
        // (outside LivePhase::Guiding) still emits stateChanged and clears overlay cleanly.
        OverlayAnnotationRequest scaledAnn;
        scaledAnn.id = u"guide-step-2"_s;
        scaledAnn.kind = u"box"_s;
        scaledAnn.x = 600;
        scaledAnn.y = 390;
        scaledAnn.w = 120;
        scaledAnn.h = 60;
        scaledAnn.label = u"Export"_s;
        scaledAnn.referenceSize = QSize(1920, 1080);
        rig->overlay.addAnnotation(scaledAnn);
        rig->controller->noteGuidedTarget(LastGuidedTarget{QPoint(660, 420), QSize(1920, 1080), u"Export"_s});
        REQUIRE(rig->controller->lastGuidedTarget().has_value());
        if (MockLog *log = rig->activeRealtimeLog()) {
            emit log->active->interrupted();
            REQUIRE(rig->controller->phase() == LivePhase::Listening);
        }
    }

    QTest::qWait(750);

    for (EngineRig *rig : rigs) {
        QSignalSpy stateSpy(rig->controller.get(), &LiveModeController::stateChanged);
        // (660, 420) in 1920x1080 maps to (220, 140) in 640x360.
        rig->stream.push(frameImg, 0.08, 3500, 2.0, false, QRect(210, 135, 25, 20));
        CHECK_FALSE(rig->controller->lastGuidedTarget().has_value());
        CHECK(rig->overlay.scene().items().isEmpty());
        CHECK(stateSpy.count() >= 1);
        rig->controller->exit();
    }

    // Verify overlay_clear tool call in Guide Mode resets lastGuidedTarget_ and returns phase to Watching.
    {
        QTemporaryDir dir;
        REQUIRE(dir.isValid());
        ToolRegistry tools;
        PolicyEngine policy;
        AuditLog audit(dir.filePath(u"audit.jsonl"_s));
        ToolExecutor executor(&tools, &policy, &audit);

        LiveHudBar hud;
        hud.setCoreAnimated(false);
        LiveOverlayWindow overlay;
        FakeStream stream;
        auto oaiLog = std::make_shared<MockLog>(MockLog{u"OpenAI"_s});
        tools.add(FunctionTool::sync(ToolSpec{u"overlay_clear"_s, u"Clear"_s, {}},
                                     [&overlay](const QJsonObject &) -> Result<ToolResult> {
                                         overlay.clearAnnotations();
                                         return ToolResult{u"Cleared"_s};
                                     }));

        Config cfg;
        ProviderConfig oai;
        oai.id = u"openai"_s;
        oai.kind = QString(kKindOpenAiCompatible);
        oai.name = u"OpenAI"_s;
        oai.baseUrl = u"https://api.openai.com/v1"_s;
        oai.apiKey = u"sk-proj-guide-clear-key"_s;
        cfg.providers = {oai};
        cfg.activeProvider = oai.id;
        cfg.live.engine = u"openai-realtime"_s;

        LiveModeController controller(LiveModeDeps{
            .screenStream = &stream,
            .overlay = &overlay,
            .hud = &hud,
            .createOpenAiRealtimeSession = [oaiLog]() -> std::unique_ptr<ILiveSession> {
                return std::make_unique<MockLiveSession>(u"OpenAI Realtime"_s, oaiLog);
            },
            .tools = &tools,
            .executor = &executor,
        });
        controller.setConfigOverride(cfg);
        controller.enter(LiveModeKind::Guide);
        REQUIRE(controller.engine() == LiveEngineKind::OpenAiRealtime);
        controller.noteGuidedTarget(LastGuidedTarget{QPoint(100, 100), QSize(640, 360), u"Next"_s});
        REQUIRE(controller.phase() == LivePhase::Guiding);

        emit oaiLog->active->toolCallRequested(LiveToolCall{u"call_clr"_s, u"overlay_clear"_s, {}});
        CHECK_FALSE(controller.lastGuidedTarget().has_value());
        CHECK(controller.phase() == LivePhase::Watching);
        controller.exit();
    }
}

TEST_CASE("Privacy Shield screen blind evicts active OpenAI Realtime item and blocks in-flight screen tool images",
          "[live][privacy][openai-realtime][regression]") {
    SECTION("LiveModeController::setScreenBlinded(true) evicts active nexa_scr_<N> item on real OpenAiRealtimeSession") {
        QWebSocketServer wsServer(u"mock-oai-blind"_s, QWebSocketServer::NonSecureMode);
        REQUIRE(wsServer.listen(QHostAddress::LocalHost, 0));
        QWebSocket *serverClient = nullptr;
        QList<QJsonObject> received;
        QObject::connect(&wsServer, &QWebSocketServer::newConnection, &wsServer, [&] {
            while (QWebSocket *raw = wsServer.nextPendingConnection()) {
                serverClient = raw;
                QObject::connect(raw, &QWebSocket::textMessageReceived, &wsServer, [&](const QString &msg) {
                    received.append(QJsonDocument::fromJson(msg.toUtf8()).object());
                });
                QObject::connect(raw, &QWebSocket::disconnected, &wsServer, [&, raw] {
                    if (serverClient == raw) serverClient = nullptr;
                    raw->deleteLater();
                });
            }
        });

        const QString endpoint = u"ws://127.0.0.1:%1/v1/realtime?model=gpt-realtime"_s.arg(wsServer.serverPort());
        Config cfg;
        ProviderConfig oai;
        oai.id = u"openai"_s;
        oai.kind = QString(kKindOpenAiCompatible);
        oai.name = u"OpenAI"_s;
        oai.baseUrl = u"https://api.openai.com/v1"_s;
        oai.apiKey = u"sk-proj-e2e-blind-key123456"_s;
        cfg.providers = {oai};
        cfg.activeProvider = oai.id;
        cfg.live.engine = u"openai-realtime"_s;

        class LocalEndpointOpenAiSession : public OpenAiRealtimeSession {
        public:
            explicit LocalEndpointOpenAiSession(QString ep) : ep_(std::move(ep)) {}
            void connectSession(const LiveSessionConfig &config) override {
                LiveSessionConfig copy = config;
                copy.endpointUrl = ep_;
                OpenAiRealtimeSession::connectSession(copy);
            }

        private:
            QString ep_;
        };

        LiveHudBar hud;
        hud.setCoreAnimated(false);
        LiveOverlayWindow overlay;
        FakeStream stream;
        LiveModeController controller(LiveModeDeps{
            .screenStream = &stream,
            .overlay = &overlay,
            .hud = &hud,
            .createOpenAiRealtimeSession = [endpoint]() -> std::unique_ptr<ILiveSession> {
                return std::make_unique<LocalEndpointOpenAiSession>(endpoint);
            },
        });
        controller.setConfigOverride(cfg);
        controller.enter(LiveModeKind::Act);
        REQUIRE(controller.engine() == LiveEngineKind::OpenAiRealtime);

        REQUIRE(QTest::qWaitFor([&] { return serverClient != nullptr && received.size() >= 1; }, 3000));
        serverClient->sendTextMessage(uR"({"type":"session.created"})"_s);
        REQUIRE(QTest::qWaitFor([&] { return controller.phase() == LivePhase::Watching; }, 3000));

        // Push a screen frame -> OpenAI Realtime receives nexa_scr_1.
        const QImage img = makePatternImage(640, 360, QColor(0x16, 0x20, 0x30));
        stream.push(img, 0.5, 1000);
        REQUIRE(QTest::qWaitFor([&] { return received.size() >= 2; }, 3000));
        CHECK(received.at(1).value(u"type"_s).toString() == u"conversation.item.create"_s);
        const QString sentItemId = received.at(1).value(u"item"_s).toObject().value(u"id"_s).toString();
        CHECK(sentItemId == u"nexa_scr_1"_s);

        // Toggle Privacy Shield screen blind ON -> server MUST immediately receive conversation.item.delete!
        controller.setScreenBlinded(true);
        CHECK_FALSE(stream.isRunning());
        CHECK_FALSE(stream.latestFrame().has_value());
        REQUIRE(QTest::qWaitFor([&] { return received.size() >= 3; }, 3000));
        CHECK(received.at(2).value(u"type"_s).toString() == u"conversation.item.delete"_s);
        CHECK(received.at(2).value(u"item_id"_s).toString() == sentItemId);

        // Unblind -> even a 0.0 changeScore frame immediately re-establishes fresh visual context (nexa_scr_2)
        // without re-sending a delete for the already-evicted nexa_scr_1.
        controller.setScreenBlinded(false);
        stream.push(img, 0.0, 2000);
        REQUIRE(QTest::qWaitFor([&] { return received.size() >= 4; }, 3000));
        CHECK(received.size() == 4);
        CHECK(received.at(3).value(u"type"_s).toString() == u"conversation.item.create"_s);
        CHECK(received.at(3).value(u"item"_s).toObject().value(u"id"_s).toString() == u"nexa_scr_2"_s);

        // Rapid second blind immediately evicts nexa_scr_2 as well.
        controller.setScreenBlinded(true);
        REQUIRE(QTest::qWaitFor([&] { return received.size() >= 5; }, 3000));
        CHECK(received.at(4).value(u"type"_s).toString() == u"conversation.item.delete"_s);
        CHECK(received.at(4).value(u"item_id"_s).toString() == u"nexa_scr_2"_s);

        controller.exit();
        if (serverClient) serverClient->abort();
        wsServer.close();
    }

    SECTION("Privacy Shield blocks screen tools both in-flight and on-entry while preserving camera and non-screen tools") {
        QTemporaryDir dir;
        REQUIRE(dir.isValid());
        ToolRegistry tools;
        PolicyEngine policy;
        AuditLog audit(dir.filePath(u"audit.jsonl"_s));
        ToolExecutor executor(&tools, &policy, &audit);

        std::function<void(Result<ToolResult>)> finishShot;
        std::function<void(Result<ToolResult>)> finishSnapshot;
        std::function<void(Result<ToolResult>)> finishCamera;
        std::function<void(Result<ToolResult>)> finishTime;
        int shotExecutions = 0;
        tools.add(std::make_unique<FunctionTool>(
            ToolSpec{u"take_screenshot"_s, u"Shot"_s, {}},
            [&](const QJsonObject &, ITool::Done done) {
                ++shotExecutions;
                finishShot = std::move(done);
            }));
        tools.add(std::make_unique<FunctionTool>(
            ToolSpec{u"screen_snapshot"_s, u"Snapshot"_s, {}},
            [&](const QJsonObject &, ITool::Done done) { finishSnapshot = std::move(done); }));
        tools.add(std::make_unique<FunctionTool>(
            ToolSpec{u"camera_snapshot"_s, u"Camera"_s, {}},
            [&](const QJsonObject &, ITool::Done done) { finishCamera = std::move(done); }));
        tools.add(std::make_unique<FunctionTool>(
            ToolSpec{u"get_time"_s, u"Time"_s, {}},
            [&](const QJsonObject &, ITool::Done done) { finishTime = std::move(done); }));

        Config cfg;
        ProviderConfig oai;
        oai.id = u"openai"_s;
        oai.kind = QString(kKindOpenAiCompatible);
        oai.name = u"OpenAI"_s;
        oai.baseUrl = u"https://api.openai.com/v1"_s;
        oai.apiKey = u"sk-proj-inflight-blind-key"_s;
        cfg.providers = {oai};
        cfg.activeProvider = oai.id;
        cfg.live.engine = u"openai-realtime"_s;

        auto oaiLog = std::make_shared<MockLog>(MockLog{u"OpenAI"_s});
        FakeStream stream;
        LiveModeController controller(LiveModeDeps{
            .screenStream = &stream,
            .createOpenAiRealtimeSession = [oaiLog]() -> std::unique_ptr<ILiveSession> {
                return std::make_unique<MockLiveSession>(u"OpenAI Realtime"_s, oaiLog);
            },
            .tools = &tools,
            .executor = &executor,
        });
        controller.setConfigOverride(cfg);
        controller.enter(LiveModeKind::Act);
        REQUIRE(oaiLog->active != nullptr);

        emit oaiLog->active->toolCallRequested(LiveToolCall{u"call_shot"_s, u"take_screenshot"_s, {}});
        emit oaiLog->active->toolCallRequested(LiveToolCall{u"call_snap"_s, u"screen_snapshot"_s, {}});
        emit oaiLog->active->toolCallRequested(LiveToolCall{u"call_cam"_s, u"camera_snapshot"_s, {}});
        emit oaiLog->active->toolCallRequested(LiveToolCall{u"call_time"_s, u"get_time"_s, {}});
        REQUIRE(finishShot != nullptr);
        REQUIRE(finishSnapshot != nullptr);
        REQUIRE(finishCamera != nullptr);
        REQUIRE(finishTime != nullptr);
        CHECK(shotExecutions == 1);

        // User enables Privacy Shield while all four tools are in flight.
        controller.setScreenBlinded(true);
        CHECK(oaiLog->clearScreenCalls == 1);

        // 1. In-flight take_screenshot -> blocked (ok=false, no image, no misleading "Screenshot captured").
        finishShot(ToolResult{u"Screenshot captured"_s, ImageAttachment{QByteArray("JPG"), u"image/jpeg"_s}});
        // 2. In-flight screen_snapshot -> blocked (ok=false, secret window text withheld!).
        finishSnapshot(ToolResult{u"1Password vault secret-token-999"_s});
        // 3. In-flight camera_snapshot -> preserved (ok=true, camera image intact).
        finishCamera(ToolResult{u"Camera frame"_s, ImageAttachment{QByteArray("CAM"), u"image/jpeg"_s}});
        // 4. In-flight non-screen tool -> preserved (ok=true, text intact).
        finishTime(ToolResult{u"12:34 UTC"_s});

        // 5. New take_screenshot invoked AFTER blinding -> hard-blocked without executing!
        emit oaiLog->active->toolCallRequested(LiveToolCall{u"call_shot_2"_s, u"take_screenshot"_s, {}});
        CHECK(shotExecutions == 1);

        REQUIRE(oaiLog->toolResponses.size() == 5);
        CHECK(oaiLog->toolResponses.at(0).callId == u"call_shot"_s);
        CHECK_FALSE(oaiLog->toolResponses.at(0).ok);
        CHECK_FALSE(oaiLog->toolResponses.at(0).hasImage);

        CHECK(oaiLog->toolResponses.at(1).callId == u"call_snap"_s);
        CHECK_FALSE(oaiLog->toolResponses.at(1).ok);
        CHECK_FALSE(oaiLog->toolResponses.at(1).resultText.contains(u"secret-token-999"_s));

        CHECK(oaiLog->toolResponses.at(2).callId == u"call_cam"_s);
        CHECK(oaiLog->toolResponses.at(2).ok);
        CHECK(oaiLog->toolResponses.at(2).hasImage);

        CHECK(oaiLog->toolResponses.at(3).callId == u"call_time"_s);
        CHECK(oaiLog->toolResponses.at(3).ok);
        CHECK(oaiLog->toolResponses.at(3).resultText == u"12:34 UTC"_s);

        CHECK(oaiLog->toolResponses.at(4).callId == u"call_shot_2"_s);
        CHECK_FALSE(oaiLog->toolResponses.at(4).ok);
        CHECK_FALSE(oaiLog->toolResponses.at(4).hasImage);

        controller.exit();
    }

    SECTION("Universal Mode in-flight requestFreshFrame attaches zero screen images if blinded before completion") {
        QTemporaryDir dir;
        REQUIRE(dir.isValid());
        ConfigStore store(dir.filePath(u"config.json"_s));
        HttpClient http;
        ProviderRegistry providers(&http);
        QList<QPointer<test::ScriptedProvider>> made;
        providers.registerKind(u"scripted"_s, [&](const ProviderConfig &, HttpClient *) {
            auto p = std::make_unique<test::ScriptedProvider>();
            p->repeat = test::ScriptedProvider::Reply{u"Understood without screen."_s, {}, {}};
            made.append(p.get());
            return std::unique_ptr<IAiProvider>(std::move(p));
        });

        ToolRegistry tools;
        PolicyEngine policy;
        AuditLog audit(dir.filePath(u"audit.jsonl"_s));
        ToolExecutor executor(&tools, &policy, &audit);
        IntentRouter router([&tools](const QString &name) { return tools.contains(name); });
        PanicController panic;

        Config cfg;
        ProviderConfig p;
        p.id = u"scripted"_s;
        p.kind = u"scripted"_s;
        p.name = u"Scripted"_s;
        p.requiresKey = false;
        cfg.providers = {p};
        cfg.activeProvider = p.id;
        cfg.live.engine = u"active-provider"_s;

        AppController app(
            AppServices{.store = &store,
                        .providers = &providers,
                        .tools = &tools,
                        .executor = &executor,
                        .router = &router,
                        .panic = &panic,
                        .policy = &policy,
                        .http = &http},
            cfg, u"Test OS"_s);
        app.start();
        REQUIRE(QTest::qWaitFor([&] { return !app.currentModel().isEmpty() || !made.isEmpty(); }, 2000));

        FakeStream stream;
        stream.deferFreshRequests = true;
        LiveModeController controller(LiveModeDeps{
            .app = &app,
            .screenStream = &stream,
        });
        controller.setConfigOverride(cfg);
        controller.enter(LiveModeKind::Act);
        REQUIRE(controller.engine() == LiveEngineKind::Universal);

        // Seed a stale cached frame (> 1500 ms old) so submitUserText enters requestFreshFrame().
        stream.push(makePatternImage(640, 360, QColor(0xaa, 0x11, 0x22)), 0.5, 1000);
        REQUIRE(stream.latestFrame().has_value());

        controller.submitUserText(u"Explain what I asked earlier"_s, u"live-text"_s);
        REQUIRE(stream.pendingFreshCallback != nullptr);

        // Toggling Privacy Shield ON synchronously cancels the pending fresh frame inside stop();
        // clearCachedFrame() must run BEFORE stop() and dispatchUniversal must attach ZERO images!
        controller.setScreenBlinded(true);
        const auto hasRequest = [&] {
            for (const QPointer<test::ScriptedProvider> &sp : made) {
                if (sp && !sp->requests.isEmpty()) return true;
            }
            return false;
        };
        REQUIRE(QTest::qWaitFor(hasRequest, 3000));
        bool anyImageSent = false;
        for (const QPointer<test::ScriptedProvider> &sp : made) {
            if (!sp) continue;
            for (const ChatRequest &req : sp->requests) {
                for (const ChatMessage &msg : req.messages) {
                    if (!msg.images.isEmpty()) anyImageSent = true;
                }
            }
        }
        CHECK_FALSE(anyImageSent);
        controller.exit();
    }
}

TEST_CASE("RemoteBridge mirrors openai-realtime, openAiRealtimeAvailable, and Privacy Shield screenBlinded accurately",
          "[live][remote][openai-realtime][regression]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    ConfigStore store(dir.filePath(u"config.json"_s));
    HttpClient http;
    ProviderRegistry providers(&http);
    ToolRegistry tools;
    PolicyEngine policy;
    AuditLog audit(dir.filePath(u"audit.jsonl"_s));
    ToolExecutor executor(&tools, &policy, &audit);
    IntentRouter router([&tools](const QString &name) { return tools.contains(name); });
    PanicController panic;

    Config cfg;
    ProviderConfig oai;
    oai.id = u"openai"_s;
    oai.kind = QString(kKindOpenAiCompatible);
    oai.name = u"OpenAI"_s;
    oai.baseUrl = u"https://api.openai.com/v1"_s;
    oai.apiKey = u"sk-proj-bridge-test-key"_s;
    ProviderConfig uni;
    uni.id = u"local"_s;
    uni.kind = QString(kKindOpenAiCompatible);
    uni.name = u"Local LLM"_s;
    uni.baseUrl = u"http://127.0.0.1:11434/v1"_s;
    cfg.providers = {oai, uni};
    cfg.activeProvider = uni.id;
    cfg.live.engine = u"openai-realtime"_s;

    AppController app(
        AppServices{.store = &store,
                    .providers = &providers,
                    .tools = &tools,
                    .executor = &executor,
                    .router = &router,
                    .panic = &panic,
                    .policy = &policy,
                    .http = &http},
        cfg, u"Test OS"_s);

    auto oaiLog = std::make_shared<MockLog>(MockLog{u"OpenAI"_s});
    FakeStream stream;
    LiveOverlayWindow overlay;
    LiveHudBar hud;
    hud.setCoreAnimated(false);
    LiveModeController controller(LiveModeDeps{
        .app = &app,
        .screenStream = &stream,
        .overlay = &overlay,
        .hud = &hud,
        .createOpenAiRealtimeSession = [oaiLog]() -> std::unique_ptr<ILiveSession> {
            return std::make_unique<MockLiveSession>(u"OpenAI Realtime"_s, oaiLog);
        },
    });
    controller.setConfigOverride(cfg);

    RemoteBridge bridge(&app, &http);
    bridge.setLiveCollaborators(&controller, &stream, &overlay);

    controller.enter(LiveModeKind::Act);
    stream.push(makePatternImage(640, 360, QColor(0x16, 0x20, 0x30)), 0.5, 1000);

    remote::LiveState st = bridge.liveState();
    CHECK(st.active);
    CHECK(st.engine == u"openai-realtime"_s);
    CHECK(st.engineLabel == u"OpenAI Realtime"_s);
    CHECK_FALSE(st.geminiAvailable);
    CHECK(st.openAiRealtimeAvailable);
    CHECK_FALSE(st.screenBlinded);
    CHECK_FALSE(bridge.liveFrameJpeg().isEmpty());

    // Privacy Shield ON -> RemoteBridge reflects screenBlinded=true and stops serving screen frames.
    controller.setScreenBlinded(true);
    st = bridge.liveState();
    CHECK(st.screenBlinded);
    CHECK(bridge.liveFrameJpeg().isEmpty());

    // Engine toggle from remote switches OpenAI Realtime -> Universal -> back to OpenAI Realtime.
    bridge.handleLiveAction(u"engine"_s, {}, 0, false);
    CHECK(bridge.liveState().engine == u"universal"_s);
    bridge.handleLiveAction(u"engine"_s, {}, 0, false);
    CHECK(bridge.liveState().engine == u"openai-realtime"_s);

    controller.exit();
}
