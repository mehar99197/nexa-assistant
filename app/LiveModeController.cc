#include "app/LiveModeController.h"

#include "app/AppController.h"
#include "app/LiveHudBar.h"
#include "app/LiveOverlayWindow.h"
#include "core/Logging.h"
#include "core/live/LiveVoiceControl.h"
#include "core/mission/HardcoreMode.h"
#include "core/mission/MissionControl.h"
#include "core/tools/ToolExecutor.h"
#include "core/tools/ToolRegistry.h"
#include "system/input/MouseTakeoverGuard.h"
#include "system/screen/IScreenStream.h"
#include "voice/capture/IAudioInput.h"
#include "voice/pipeline/VoicePipeline.h"
#include "voice/tts/LiveAudioPlayer.h"

#include <QDateTime>
#include <QPointer>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <cmath>
#include <utility>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr double kVideoStreamChangeThreshold = 0.005;
constexpr qint64 kVideoKeyframeIntervalMs = 5'000;
const QString kApprovalPreviewOverlayId = QStringLiteral("nexa-approval-preview");

LiveModeKind modeFromSetting(const QString &setting) {
    return setting.trimmed().compare(u"guide"_s, Qt::CaseInsensitive) == 0 ? LiveModeKind::Guide : LiveModeKind::Act;
}

QString normalizePhrase(const QString &text) {
    QString out = text.trimmed().toLower();
    while (!out.isEmpty() && QStringView(u".,!?;:\"'").contains(out.back())) out.chop(1);
    while (!out.isEmpty() && QStringView(u".,!?;:\"'").contains(out.front())) out.remove(0, 1);
    return out.simplified();
}

} // namespace

LiveModeController::LiveModeController(LiveModeDeps deps, QObject *parent)
    : QObject(parent), deps_(std::move(deps)) {
    connectDeps();
}

LiveModeController::~LiveModeController() {
    tearingDown_ = true;
    if (state_.isActive() || liveSession_ || !pendingApprovals_.isEmpty()) {
        stopRealtimeSession();
        if (deps_.audioPlayer) deps_.audioPlayer->flush();
        stopMicCapture();
        if (deps_.voice) {
            deps_.voice->setSuspended(false);
            deps_.voice->setLiveHandsFree(false);
        }
        if (deps_.screenStream) deps_.screenStream->stop();
        if (deps_.takeoverGuard) deps_.takeoverGuard->stopWatching();
        if (deps_.overlay) deps_.overlay->clearAll();
        settleAllPendingApprovals(false);
        if (deps_.onGuideInputWithhold) deps_.onGuideInputWithhold(false);
        if (deps_.onSmartSafeguardsChanged) deps_.onSmartSafeguardsChanged(false);
    }
}

LiveEngineKind LiveModeController::resolveEngine(const Config &config, bool hasGeminiSessionFactory,
                                                 bool hasOpenAiSessionFactory) {
    const QString pref = config.live.engine.trimmed().toLower();
    if (pref == u"active-provider"_s) return LiveEngineKind::Universal;
    if (pref == u"gemini-live"_s) {
        return (hasGeminiSessionFactory && hasGeminiApiKey(config)) ? LiveEngineKind::GeminiLive
                                                                    : LiveEngineKind::Universal;
    }
    if (pref == u"openai-realtime"_s) {
        return (hasOpenAiSessionFactory && hasOpenAiApiKey(config)) ? LiveEngineKind::OpenAiRealtime
                                                                    : LiveEngineKind::Universal;
    }
    if (hasGeminiSessionFactory && hasGeminiApiKey(config)) return LiveEngineKind::GeminiLive;
    if (hasOpenAiSessionFactory && hasOpenAiApiKey(config)) return LiveEngineKind::OpenAiRealtime;
    return LiveEngineKind::Universal;
}

bool LiveModeController::hasGeminiApiKey(const Config &config) {
    for (const ProviderConfig &provider : config.providers) {
        if (provider.kind == kKindGemini && !provider.apiKey.trimmed().isEmpty()) return true;
    }
    return false;
}

bool LiveModeController::hasOpenAiApiKey(const Config &config) {
    for (const ProviderConfig &provider : config.providers) {
        if (provider.kind != kKindOpenAiCompatible || provider.apiKey.trimmed().isEmpty()) continue;
        if (provider.id == u"openai"_s) return true;
        if (QUrl(provider.baseUrl).host().compare(u"api.openai.com"_s, Qt::CaseInsensitive) == 0) return true;
    }
    return false;
}

bool LiveModeController::isRealtimeEngine(LiveEngineKind engine) {
    return engine == LiveEngineKind::GeminiLive || engine == LiveEngineKind::OpenAiRealtime;
}

bool LiveModeController::isDesktopInputTool(const QString &toolName) {
    static const QSet<QString> kInputTools{
        u"screen_act"_s,        u"screen_click"_s,      u"screen_type"_s,
        u"mouse_move"_s,        u"mouse_move_abs"_s,    u"mouse_click"_s,
        u"mouse_double_click"_s, u"mouse_right_click"_s, u"mouse_drag"_s,
        u"mouse_scroll"_s,      u"type_text"_s,         u"press_key"_s,
        u"press_keys"_s,        u"key_combo"_s,         u"send_keys"_s,
        u"click_at"_s,          u"scroll"_s,
    };
    return kInputTools.contains(toolName);
}

bool LiveModeController::isScreenAccessTool(const QString &toolName) {
    static const QSet<QString> kScreenAccessTools{
        u"take_screenshot"_s,        u"browser_take_screenshot"_s,
        u"screen_snapshot"_s,        u"screen_read"_s,
        u"screen_wait_for"_s,        u"screen_act"_s,
        u"screen_click"_s,           u"screen_type"_s,
        u"overlay_annotate"_s,       u"overlay_clear"_s,
    };
    return kScreenAccessTools.contains(toolName);
}

void LiveModeController::setConfigOverride(const Config &config) {
    configOverride_ = config;
    if (state_.isActive()) applyConfigLive(config);
}

void LiveModeController::applyTheme(const ThemePack &pack) {
    approvalPreviewColor_ = pack.tokens.error.name();
    if (deps_.hud) deps_.hud->applyTheme(pack);
    if (deps_.overlay) deps_.overlay->setTheme(pack.tokens);
}

void LiveModeController::presentApproval(quint64 actionId, const QString &tool, const QString &summary,
                                         const QString &risk, std::function<void(bool)> answerCallback,
                                         std::optional<QPoint> targetPoint, QSize targetRefSize) {
    if (!answerCallback) return;
    if (!state_.isActive()) {
        answerCallback(false);
        return;
    }
    pendingApprovals_.append(
        PendingApproval{actionId, tool, summary, risk, std::move(answerCallback), targetPoint, targetRefSize});
    if (pendingApprovals_.size() == 1) {
        showCurrentApproval();
    }
}

void LiveModeController::cancelApproval(quint64 actionId) {
    for (qsizetype i = 0; i < pendingApprovals_.size(); ++i) {
        if (pendingApprovals_[i].actionId != actionId) continue;
        const bool wasFront = (i == 0);
        pendingApprovals_.removeAt(i);
        if (wasFront) {
            clearApprovalPreviewOverlay();
            if (pendingApprovals_.isEmpty()) {
                if (deps_.hud) deps_.hud->clearApproval();
                if (state_.phase() == LivePhase::AwaitingApproval) {
                    setPhaseAndSync(state_.mode() == LiveModeKind::Guide ? LivePhase::Guiding : LivePhase::Watching);
                } else {
                    emit stateChanged();
                }
            } else {
                showCurrentApproval();
            }
        }
        return;
    }
}

void LiveModeController::answerApproval(quint64 actionId, bool approved) {
    decideApproval(actionId, approved);
}

std::optional<LiveModeController::ApprovalSnapshot> LiveModeController::currentApproval() const {
    if (pendingApprovals_.isEmpty()) return std::nullopt;
    const PendingApproval &front = pendingApprovals_.first();
    return ApprovalSnapshot{front.actionId, front.tool, front.summary, front.risk};
}

QString LiveModeController::currentTicker() const {
    return deps_.hud ? deps_.hud->transcriptTicker() : QString();
}

QString LiveModeController::engineLabel() const {
    if (state_.engine() == LiveEngineKind::GeminiLive) return tr("Gemini Live");
    if (state_.engine() == LiveEngineKind::OpenAiRealtime) return tr("OpenAI Realtime");
    return activeProviderLabel(currentConfig());
}

bool LiveModeController::geminiAvailable() const {
    return static_cast<bool>(deps_.createLiveSession) && hasGeminiApiKey(currentConfig());
}

bool LiveModeController::openAiRealtimeAvailable() const {
    return static_cast<bool>(deps_.createOpenAiRealtimeSession) && hasOpenAiApiKey(currentConfig());
}

void LiveModeController::noteActionMetrics(qint64 actionMs, qint64 settleMs, double visualChangeScore) {
    metrics_.recordActionLatency(actionMs, settleMs, visualChangeScore);
    syncMetricsHud();
}

void LiveModeController::noteGuidedTarget(const LastGuidedTarget &target) {
    lastGuidedTarget_ = target;
    guidedTargetNotedMs_ = QDateTime::currentMSecsSinceEpoch();
    if (!state_.isActive()) return;
    if (state_.mode() == LiveModeKind::Guide) {
        if (state_.phase() != LivePhase::PausedByUser && state_.phase() != LivePhase::AwaitingApproval) {
            setPhaseAndSync(LivePhase::Guiding);
        }
        if (deps_.hud) deps_.hud->setGuidedTargetAvailable(true, target.label);
        emit stateChanged();
    }
}

void LiveModeController::enter() {
    const Config cfg = currentConfig();
    enter(modeFromSetting(cfg.live.defaultMode));
}

void LiveModeController::enter(LiveModeKind mode) {
    const Config cfg = currentConfig();
    if (state_.isActive()) {
        setMode(mode);
        if (deps_.hud) deps_.hud->show();
        return;
    }

    const LiveEngineKind chosenEngine =
        resolveEngine(cfg, static_cast<bool>(deps_.createLiveSession),
                      static_cast<bool>(deps_.createOpenAiRealtimeSession));
    state_.enter(mode, chosenEngine);
    metrics_.reset();
    lastGuidedTarget_.reset();
    guidedTargetNotedMs_ = 0;
    universalTaskId_.reset();
    currentOutputTranscript_.clear();
    outputChunker_.reset();
    sentInitialVideoFrame_ = false;
    forceNextVideoFrame_ = true;
    pendingGoAwayReconnect_ = false;
    awaitingFirstResponse_ = false;
    universalRouteFast_ = false;
    lastVideoSentMs_ = 0;

    qCInfo(lcApp).noquote() << "live: entering mode=" << (mode == LiveModeKind::Guide ? "guide" : "act")
                            << "engine="
                            << (chosenEngine == LiveEngineKind::GeminiLive       ? "gemini-live"
                                : chosenEngine == LiveEngineKind::OpenAiRealtime ? "openai-realtime"
                                                                                 : "universal");

    // 1. Enforce Guide mode tool withholding and Smart Live Safeguards before anything runs.
    if (deps_.onGuideInputWithhold) deps_.onGuideInputWithhold(mode == LiveModeKind::Guide);
    if (deps_.onSmartSafeguardsChanged) deps_.onSmartSafeguardsChanged(cfg.live.smartSafeguards);
    if (deps_.voice) deps_.voice->setLiveLowLatency(cfg.live.lowLatencyMode);

    // 2. Session-scoped screen sharing consent + fresh Live sliding-window conversation.
    wasScreenSharedBeforeLive_ = deps_.app ? deps_.app->isScreenShared() : false;
    if (deps_.app) {
        deps_.app->resetLiveConversation();
        if (!wasScreenSharedBeforeLive_) deps_.app->setScreenShared(true);
    }

    // 3. Start continuous in-RAM screen stream + subtle watch border glow.
    if (deps_.screenStream) {
        deps_.screenStream->start(std::clamp(cfg.live.maxFps, 1, 5));
    }
    syncWatchBorder(cfg);

    // 4. Arm MouseTakeoverGuard (suppressed automatically when Hardcore Mode is locked).
    if (deps_.takeoverGuard) {
        deps_.takeoverGuard->setEnabled(cfg.live.mouseTakeover);
        deps_.takeoverGuard->setThresholdPx(cfg.live.mouseTakeoverPx);
        deps_.takeoverGuard->setHardcoreLocked(isHardcoreLocked());
        if (deps_.screenStream) {
            if (const auto frame = deps_.screenStream->latestFrame(); frame && frame->realSize.isValid()) {
                deps_.takeoverGuard->setPhysicalScreenSize(frame->realSize);
            }
        }
        deps_.takeoverGuard->startWatching();
    }

    // 5. Collapse MainWindow into the sleek floating HUD bar.
    if (deps_.onMainWindowToggle) deps_.onMainWindowToggle(true);
    if (deps_.hud) {
        deps_.hud->clearApproval();
        deps_.hud->clearPaused();
        deps_.hud->setTranscriptTicker({});
        deps_.hud->setGuidedTargetAvailable(false);
        deps_.hud->setScreenBlinded(false);
        deps_.hud->setLatencyMetrics({}, {});
        deps_.hud->setAudioLevel(0.0);
        syncHud();
        deps_.hud->anchorToTopCenter();
        deps_.hud->show();
    }

    // 6. Announce active state BEFORE starting the Live engine so AppController::liveModeActive_
    // and ToolExecutor::liveConfirmer are already wired before the first prompt or tool call runs.
    emit activeChanged(true);

    // 7. Start selected engine & ready voice/text input.
    if (isRealtimeEngine(chosenEngine)) {
        startRealtimeSession(chosenEngine, cfg);
    } else {
        setPhaseAndSync(LivePhase::Watching);
        if (cfg.live.engine.trimmed().compare(u"gemini-live"_s, Qt::CaseInsensitive) == 0 && !hasGeminiApiKey(cfg)) {
            if (deps_.hud) {
                deps_.hud->setTranscriptTicker(
                    tr("No Gemini API key configured — using %1").arg(activeProviderLabel(cfg)));
            }
        } else if (cfg.live.engine.trimmed().compare(u"openai-realtime"_s, Qt::CaseInsensitive) == 0
                   && !hasOpenAiApiKey(cfg)) {
            if (deps_.hud) {
                deps_.hud->setTranscriptTicker(
                    tr("No OpenAI API key configured — using %1").arg(activeProviderLabel(cfg)));
            }
        }
    }
    syncMicCapture();

    emit modeChanged(state_.mode());
    emit engineChanged(state_.engine());
    emit phaseChanged(state_.phase());
    emit stateChanged();
}

void LiveModeController::exit() {
    if (!state_.isActive() && state_.phase() == LivePhase::Off) return;

    qCInfo(lcApp).noquote() << "live: exiting";
    state_.setPhase(LivePhase::Stopping);
    emit phaseChanged(LivePhase::Stopping);

    // Cancel any pending fresh-frame dispatch, running Universal Live task, and active Gemini Live tools
    // so exiting Live Mode NEVER leaves an agent clicking or typing on the desktop.
    ++dispatchGeneration_;
    pendingUniversalDispatch_ = false;
    if (!activeLiveToolCallIds_.isEmpty() && deps_.executor) {
        deps_.executor->cancelAll();
    }
    if (deps_.app && deps_.app->mission() && universalTaskId_.has_value()) {
        deps_.app->mission()->stop(*universalTaskId_);
    }

    // Stop active AI / audio / voice / stream / overlay / guard strictly and completely.
    stopRealtimeSession();
    if (deps_.audioPlayer) deps_.audioPlayer->flush();
    stopMicCapture();
    if (deps_.voice) {
        deps_.voice->setSuspended(false);
        deps_.voice->setLiveHandsFree(false);
        deps_.voice->cancel();
    }
    if (deps_.screenStream) deps_.screenStream->stop();
    if (deps_.takeoverGuard) deps_.takeoverGuard->stopWatching();
    if (deps_.overlay) deps_.overlay->clearAll();

    // Never leave an approval callback hanging.
    settleAllPendingApprovals(false);

    // Restore Guide input tools, disable Smart Live Safeguards, and restore prior screen-share state.
    if (deps_.onGuideInputWithhold) deps_.onGuideInputWithhold(false);
    if (deps_.onSmartSafeguardsChanged) deps_.onSmartSafeguardsChanged(false);
    if (deps_.app) {
        deps_.app->setScreenShared(wasScreenSharedBeforeLive_);
    }
    wasScreenSharedBeforeLive_ = false;

    if (deps_.hud) {
        deps_.hud->clearApproval();
        deps_.hud->clearPaused();
        deps_.hud->setTranscriptTicker({});
        deps_.hud->setGuidedTargetAvailable(false);
        deps_.hud->setScreenBlinded(false);
        deps_.hud->setLatencyMetrics({}, {});
        deps_.hud->setAudioLevel(0.0);
        deps_.hud->hide();
    }
    if (deps_.onMainWindowToggle) deps_.onMainWindowToggle(false);

    lastGuidedTarget_.reset();
    guidedTargetNotedMs_ = 0;
    universalTaskId_.reset();
    currentOutputTranscript_.clear();
    outputChunker_.reset();
    state_.exit();

    emit activeChanged(false);
    emit phaseChanged(LivePhase::Off);
    emit stateChanged();
}

void LiveModeController::toggle() {
    if (state_.isActive()) {
        exit();
    } else {
        enter();
    }
}

void LiveModeController::expandToMainWindow() {
    if (state_.isActive()) {
        exit();
    } else if (deps_.onMainWindowToggle) {
        deps_.onMainWindowToggle(false);
    }
    emit expandedToMainWindow();
}

void LiveModeController::setMode(LiveModeKind mode) {
    if (state_.mode() == mode) return;
    state_.setMode(mode);

    if (state_.isActive()) {
        if (deps_.onGuideInputWithhold) deps_.onGuideInputWithhold(mode == LiveModeKind::Guide);
        if (mode == LiveModeKind::Guide) {
            if (state_.phase() == LivePhase::Acting) state_.setPhase(LivePhase::Guiding);
        } else {
            if (state_.phase() == LivePhase::Guiding) state_.setPhase(LivePhase::Watching);
            if (deps_.overlay) deps_.overlay->clearAnnotations();
            lastGuidedTarget_.reset();
            if (deps_.hud) deps_.hud->setGuidedTargetAvailable(false);
        }
        syncWatchBorder(currentConfig());
        syncHud();

        // If a realtime session started in Guide mode (without desktop input tool declarations in setup),
        // reconnect cleanly on Guide → Act so it receives the full Act tool declarations.
        if (isRealtimeEngine(state_.engine()) && liveSession_) {
            if (mode == LiveModeKind::Act && realtimeStartedInGuide_) {
                startRealtimeSession(state_.engine(), currentConfig());
            } else if (liveSession_->status() == LiveSessionStatus::Ready) {
                const QString notice =
                    mode == LiveModeKind::Guide
                        ? u"[Live Mode switched to GUIDE: visual overlay annotations and speech only. Do not call mouse or keyboard input tools.]"_s
                        : u"[Live Mode switched to ACT: you may use desktop input tools and visual overlays to help the user.]"_s;
                liveSession_->sendUserText(notice, false);
            }
        }
    }

    emit modeChanged(mode);
    emit phaseChanged(state_.phase());
    emit stateChanged();
}

void LiveModeController::toggleEngine() {
    if (!state_.isActive()) return;
    const Config cfg = currentConfig();
    const bool hasGemini = hasGeminiApiKey(cfg) && static_cast<bool>(deps_.createLiveSession);
    const bool hasOpenAi = hasOpenAiApiKey(cfg) && static_cast<bool>(deps_.createOpenAiRealtimeSession);

    QList<LiveEngineKind> cycle;
    if (hasGemini) cycle.append(LiveEngineKind::GeminiLive);
    if (hasOpenAi) cycle.append(LiveEngineKind::OpenAiRealtime);
    cycle.append(LiveEngineKind::Universal);

    if (cycle.size() <= 1) {
        if (deps_.hud) {
            deps_.hud->setTranscriptTicker(
                tr("Add a Gemini or OpenAI API key in Settings → Providers for native realtime"));
        }
        return;
    }

    const qsizetype currentIdx = cycle.indexOf(state_.engine());
    const LiveEngineKind next = cycle.at((currentIdx + 1) % cycle.size());
    if (next == state_.engine()) return;

    stopRealtimeSession();
    if (deps_.audioPlayer) deps_.audioPlayer->flush();

    state_.setEngine(next);
    if (isRealtimeEngine(next)) {
        startRealtimeSession(next, cfg);
    } else {
        if (state_.phase() == LivePhase::Starting) state_.setPhase(LivePhase::Watching);
        if (deps_.hud) {
            deps_.hud->setTranscriptTicker(tr("Switched to %1").arg(activeProviderLabel(cfg)));
        }
    }
    syncMicCapture();
    syncWatchBorder(cfg);
    syncHud();
    emit engineChanged(next);
    emit stateChanged();
}

void LiveModeController::setInputMode(LiveInputMode inputMode) {
    if (state_.inputMode() == inputMode) return;
    state_.setInputMode(inputMode);
    if (state_.isActive()) {
        syncMicCapture();
        syncHud();
    }
    emit stateChanged();
}

void LiveModeController::setMicMuted(bool muted) {
    if (state_.isMicMuted() == muted) return;
    state_.setMicMuted(muted);
    if (state_.isActive()) {
        syncMicCapture();
        syncHud();
    }
    emit stateChanged();
}

void LiveModeController::setScreenBlinded(bool blinded) {
    if (state_.isScreenBlinded() == blinded) return;
    state_.setScreenBlinded(blinded);
    if (!state_.isActive()) return;

    const Config cfg = currentConfig();
    if (blinded) {
        if (deps_.screenStream) {
            // Clear cached frames BEFORE stop() so synchronous waiter cancellation callbacks
            // inside stop() can never fall back to reading a stale unblinded frame.
            deps_.screenStream->clearCachedFrame();
            deps_.screenStream->stop();
        }
        if (liveSession_) liveSession_->clearScreenContext();
        sentInitialVideoFrame_ = false;
        forceNextVideoFrame_ = false;
        if (deps_.app) deps_.app->setScreenShared(false);
        if (deps_.overlay) deps_.overlay->setWatchBorder(false);
        if (deps_.hud) {
            deps_.hud->setScreenBlinded(true);
            deps_.hud->setTranscriptTicker(tr("Privacy Shield ON — screen hidden (voice & text still live)"));
        }
    } else {
        if (deps_.app) deps_.app->setScreenShared(true);
        if (state_.phase() != LivePhase::PausedByUser) {
            if (deps_.screenStream) deps_.screenStream->start(std::clamp(cfg.live.maxFps, 1, 5));
            forceNextVideoFrame_ = true;
        }
        syncWatchBorder(cfg);
        if (deps_.hud) {
            deps_.hud->setScreenBlinded(false);
            deps_.hud->setTranscriptTicker(tr("Screen watching resumed"));
        }
    }
    syncHud();
    emit stateChanged();
}

void LiveModeController::toggleScreenBlinded() {
    setScreenBlinded(!state_.isScreenBlinded());
}

void LiveModeController::pauseByUser(const QString &reason) {
    if (!state_.isActive() || state_.phase() == LivePhase::PausedByUser) return;

    const QString cleanReason = reason.trimmed().isEmpty() ? tr("Paused by user") : reason.trimmed();
    state_.pauseByUser(cleanReason);

    // Immediately pause active Universal task or interrupt Gemini Live speech + tools.
    ++dispatchGeneration_;
    pendingUniversalDispatch_ = false;
    if (deps_.app && deps_.app->mission() && universalTaskId_.has_value()) {
        deps_.app->mission()->pause(*universalTaskId_);
    }
    if (!activeLiveToolCallIds_.isEmpty() && deps_.executor) {
        deps_.executor->cancelAll();
        activeLiveToolCallIds_.clear();
    }
    if (liveSession_) liveSession_->interrupt();
    if (deps_.audioPlayer) deps_.audioPlayer->flush();

    // Privacy & takeover guarantee: stop screen watching, watch border, mic, and takeover polling now.
    if (deps_.screenStream) deps_.screenStream->stop();
    if (deps_.overlay) deps_.overlay->setWatchBorder(false);
    stopMicCapture();
    if (deps_.voice) {
        deps_.voice->setSuspended(false);
        deps_.voice->setLiveHandsFree(false);
        deps_.voice->stopListening();
    }
    if (deps_.takeoverGuard) deps_.takeoverGuard->stopWatching();

    if (deps_.hud) {
        deps_.hud->setAudioLevel(0.0);
        deps_.hud->showPaused(cleanReason);
        syncHud();
    }

    emit phaseChanged(LivePhase::PausedByUser);
    emit stateChanged();
}

void LiveModeController::resumeFromPause() {
    if (state_.phase() != LivePhase::PausedByUser) return;
    const Config cfg = currentConfig();

    state_.resumeFromPause();

    if (!state_.isScreenBlinded()) {
        if (deps_.screenStream) deps_.screenStream->start(std::clamp(cfg.live.maxFps, 1, 5));
        forceNextVideoFrame_ = true;
    }
    syncWatchBorder(cfg);
    if (deps_.takeoverGuard) {
        deps_.takeoverGuard->setEnabled(cfg.live.mouseTakeover);
        deps_.takeoverGuard->setThresholdPx(cfg.live.mouseTakeoverPx);
        deps_.takeoverGuard->setHardcoreLocked(isHardcoreLocked());
        if (deps_.screenStream) {
            if (const auto frame = deps_.screenStream->latestFrame(); frame && frame->realSize.isValid()) {
                deps_.takeoverGuard->setPhysicalScreenSize(frame->realSize);
            }
        }
        deps_.takeoverGuard->startWatching();
    }
    syncMicCapture();

    if (deps_.app && deps_.app->mission() && universalTaskId_.has_value()) {
        deps_.app->mission()->resume(*universalTaskId_);
    }
    if (deps_.hud) {
        deps_.hud->clearPaused();
        syncHud();
    }

    emit phaseChanged(state_.phase());
    emit stateChanged();
}

void LiveModeController::stopActiveWork() {
    if (!state_.isActive()) return;

    const bool ttsSpeaking = deps_.voice && deps_.voice->state() == VoiceState::Speaking;
    const bool hadWork = state_.phase() == LivePhase::Thinking || state_.phase() == LivePhase::Acting
                         || state_.phase() == LivePhase::AwaitingApproval || state_.phase() == LivePhase::PausedByUser
                         || !activeLiveToolCallIds_.isEmpty() || isUniversalTaskRunning() || pendingUniversalDispatch_
                         || ttsSpeaking || (deps_.audioPlayer && deps_.audioPlayer->isPlaying());

    ++dispatchGeneration_;
    pendingUniversalDispatch_ = false;
    if (liveSession_) liveSession_->interrupt();
    if (!activeLiveToolCallIds_.isEmpty() && deps_.executor) {
        deps_.executor->cancelAll();
    }
    activeLiveToolCallIds_.clear();
    if (deps_.audioPlayer) deps_.audioPlayer->flush();
    if (deps_.voice) deps_.voice->cancel();
    outputChunker_.reset();
    currentOutputTranscript_.clear();
    settleAllPendingApprovals(false);

    if (deps_.app) {
        if (deps_.app->mission() && universalTaskId_.has_value()) {
            deps_.app->mission()->stop(*universalTaskId_);
            universalTaskId_.reset();
        } else if (!universalTaskId_.has_value() && deps_.app->isReplying()) {
            deps_.app->cancel();
        }
    }

    if (deps_.overlay) deps_.overlay->clearAnnotations();
    if (lastGuidedTarget_.has_value()) {
        lastGuidedTarget_.reset();
        guidedTargetNotedMs_ = 0;
        if (deps_.hud) deps_.hud->setGuidedTargetAvailable(false);
    }

    if (state_.phase() == LivePhase::PausedByUser) {
        // Stopping a takeover-paused session exits cleanly back to the user.
        exit();
        return;
    }

    if (!hadWork) {
        // Already idle in Live Mode — pressing Stop exits Live Mode cleanly.
        exit();
        return;
    }

    if (deps_.hud) {
        deps_.hud->clearApproval();
        deps_.hud->clearPaused();
        deps_.hud->setTranscriptTicker(tr("Stopped"));
    }
    setPhaseAndSync(LivePhase::Watching);
}

void LiveModeController::cancelActiveWorkForPreempt() {
    ++dispatchGeneration_;
    pendingUniversalDispatch_ = false;
    if (liveSession_) liveSession_->interrupt();
    if (!activeLiveToolCallIds_.isEmpty() && deps_.executor) {
        deps_.executor->cancelAll();
    }
    activeLiveToolCallIds_.clear();
    if (deps_.audioPlayer) deps_.audioPlayer->flush();
    if (deps_.voice) deps_.voice->stopSpeaking();
    outputChunker_.reset();
    currentOutputTranscript_.clear();
    settleAllPendingApprovals(false);
    if (deps_.app && deps_.app->mission() && universalTaskId_.has_value()) {
        deps_.app->mission()->stop(*universalTaskId_);
        universalTaskId_.reset();
    }
    if (deps_.overlay) deps_.overlay->clearAnnotations();
    if (lastGuidedTarget_.has_value()) {
        lastGuidedTarget_.reset();
        guidedTargetNotedMs_ = 0;
        if (deps_.hud) deps_.hud->setGuidedTargetAvailable(false);
    }
    if (deps_.hud) {
        deps_.hud->clearApproval();
        deps_.hud->clearPaused();
    }
}

void LiveModeController::doItForMe() {
    if (!state_.isActive()) return;

    const std::optional<LastGuidedTarget> target = lastGuidedTarget_;
    lastGuidedTarget_.reset();
    if (deps_.hud) deps_.hud->setGuidedTargetAvailable(false);

    if (state_.mode() != LiveModeKind::Act) {
        setMode(LiveModeKind::Act);
    }

    QString prompt;
    if (target.has_value()) {
        const QString targetLabel =
            target->label.trimmed().isEmpty() ? tr("the highlighted target") : u"“%1”"_s.arg(target->label.trimmed());
        if (target->referenceSize.isValid() && !target->referenceSize.isEmpty()) {
            prompt = tr("Perform the highlighted action now on %1 at (%2, %3) in %4×%5 screen coordinates.")
                         .arg(targetLabel)
                         .arg(target->center.x())
                         .arg(target->center.y())
                         .arg(target->referenceSize.width())
                         .arg(target->referenceSize.height());
        } else {
            prompt = tr("Perform the highlighted action now on %1 at (%2, %3).")
                         .arg(targetLabel)
                         .arg(target->center.x())
                         .arg(target->center.y());
        }
    } else {
        prompt = tr("Perform the action you were just guiding me through.");
    }

    submitUserText(prompt, u"live-guide-handoff"_s);
}

void LiveModeController::submitUserText(const QString &text, const QString &source) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) return;

    const QString normalized = normalizePhrase(trimmed);
    if (tryHandleApprovalPhrase(normalized)) return;
    if (tryHandleControlPhrase(normalized, trimmed, source)) return;

    // Never wedge a brand-new user command behind a stale pending approval prompt.
    if (!pendingApprovals_.isEmpty()) {
        const QStringList words = normalized.split(u' ', Qt::SkipEmptyParts);
        if (words.size() <= 3) {
            if (deps_.hud) {
                deps_.hud->setTranscriptTicker(tr("Waiting for approval — say \"approve\" / \"haan\" or \"deny\" / \"nahi\""));
            }
            return;
        }
        settleAllPendingApprovals(false);
        if (deps_.app && deps_.app->mission() && universalTaskId_.has_value()) {
            deps_.app->mission()->stop(*universalTaskId_);
            universalTaskId_.reset();
        }
    }

    if (!state_.isActive()) {
        enter();
    }
    if (state_.phase() == LivePhase::PausedByUser) {
        resumeFromPause();
    }

    if (deps_.hud) {
        deps_.hud->setTranscriptTicker(tr("You: %1").arg(trimmed));
    }

    responseClock_.start();
    awaitingFirstResponse_ = true;

    if (isRealtimeEngine(state_.engine()) && liveSession_
        && liveSession_->status() == LiveSessionStatus::Ready) {
        if (deps_.audioPlayer) deps_.audioPlayer->flush();
        if (deps_.voice) deps_.voice->stopSpeaking();
        currentOutputTranscript_.clear();
        outputChunker_.reset();
        setPhaseAndSync(LivePhase::Thinking);
        liveSession_->sendUserText(trimmed, true);
        return;
    }

    // Universal engine: steer an active Live run immediately (with fresh live screen context),
    // or submit a fresh Live task when idle.
    const auto buildFramePayload = [](const std::optional<ScreenFrame> &frame, QList<ImageAttachment> &imagesOut,
                                      QString &contextOut) {
        if (frame && !frame->jpeg.isEmpty()) {
            imagesOut.append(ImageAttachment{frame->jpeg, u"image/jpeg"_s});
            contextOut =
                u"[Live screen attached: %1x%2 JPEG; 1 image pixel = %3 screen pixels (screen %4x%5). "
                "Use screen_act with these image coordinates to act directly on what you see.]"_s
                    .arg(frame->imageSize.width())
                    .arg(frame->imageSize.height())
                    .arg(frame->scale, 0, 'f', 2)
                    .arg(frame->realSize.width())
                    .arg(frame->realSize.height());
        }
    };

    if (isUniversalTaskRunning()) {
        if (deps_.voice) deps_.voice->stopSpeaking();
        if (deps_.app) {
            QList<ImageAttachment> images;
            QString frameContext;
            if (deps_.screenStream && state_.screenWatchActive()) {
                buildFramePayload(deps_.screenStream->latestFrame(), images, frameContext);
            }
            deps_.app->steerActiveTask(trimmed, source, images, frameContext);
        } else if (deps_.onSteerUniversal) {
            deps_.onSteerUniversal(trimmed);
        }
        if (deps_.hud) {
            deps_.hud->setTranscriptTicker(tr("Steering: %1").arg(trimmed));
        }
        return;
    }

    if (deps_.app) {
        // Supersede any in-flight fresh-frame wait so rapid utterances never double-submit.
        const quint64 gen = ++dispatchGeneration_;
        pendingUniversalDispatch_ = true;
        universalRouteFast_ = false;
        setPhaseAndSync(LivePhase::Thinking);
        const auto dispatchUniversal = [this, gen, trimmed, source, buildFramePayload](const std::optional<ScreenFrame> &frame) {
            if (gen != dispatchGeneration_ || !state_.isActive() || !deps_.app) return;
            pendingUniversalDispatch_ = false;
            QList<ImageAttachment> images;
            QString frameContext;
            if (state_.screenWatchActive()) {
                buildFramePayload(frame, images, frameContext);
            }
            const quint64 taskId = deps_.app->submitLive(trimmed, source, images, frameContext);
            if (taskId != 0) {
                universalTaskId_ = taskId;
            } else {
                setPhaseAndSync(LivePhase::Watching);
            }
        };

        // Zero-AI C++ fast path: never stall waiting for a fresh screenshot before executing
        // instant local commands (volume, media, open/close app, memory); attach cached frame if any
        // so any NotFound fallback still has vision context.
        if (deps_.app->canRunLiveFastPath(trimmed)) {
            const std::optional<ScreenFrame> cached =
                (deps_.screenStream && state_.screenWatchActive()) ? deps_.screenStream->latestFrame() : std::nullopt;
            dispatchUniversal(cached);
            return;
        }

        if (deps_.screenStream && deps_.screenStream->isRunning() && state_.screenWatchActive()) {
            const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
            if (const std::optional<ScreenFrame> cached = deps_.screenStream->latestFrame();
                cached && !cached->jpeg.isEmpty() && (nowMs - cached->timestampMs) <= 1500) {
                dispatchUniversal(cached);
                return;
            }
            // No fresh cached frame yet: grab one live frame (bounded to 600 ms in low-latency mode).
            auto dispatched = std::make_shared<bool>(false);
            const QPointer<LiveModeController> self(this);
            const int waitCapMs = currentConfig().live.lowLatencyMode ? 600 : 1200;
            QTimer::singleShot(waitCapMs, this, [self, dispatched, dispatchUniversal]() mutable {
                if (!self || *dispatched) return;
                *dispatched = true;
                const std::optional<ScreenFrame> fallback =
                    self->deps_.screenStream ? self->deps_.screenStream->latestFrame() : std::nullopt;
                dispatchUniversal(fallback);
            });
            deps_.screenStream->requestFreshFrame(
                [self, dispatched, dispatchUniversal](Result<ScreenFrame> fresh) mutable {
                    if (!self || *dispatched) return;
                    *dispatched = true;
                    if (fresh && !fresh.value().jpeg.isEmpty()) {
                        dispatchUniversal(fresh.value());
                    } else {
                        const std::optional<ScreenFrame> fallback =
                            self->deps_.screenStream ? self->deps_.screenStream->latestFrame() : std::nullopt;
                        dispatchUniversal(fallback);
                    }
                });
            return;
        }

        dispatchUniversal(std::nullopt);
    } else if (deps_.onSteerUniversal) {
        deps_.onSteerUniversal(trimmed);
    }
}

bool LiveModeController::handleVoiceUtterance(const QString &text) {
    if (!state_.isActive()) return false;
    const QString normalized = normalizePhrase(text);
    if (normalized.isEmpty()) return false;

    if (tryHandleApprovalPhrase(normalized)) return true;
    if (tryHandleControlPhrase(normalized, text, u"live-voice"_s)) return true;

    submitUserText(text, u"live-voice"_s);
    return true;
}

void LiveModeController::feedAudioPcm16k(const QByteArray &pcm16k) {
    if (!state_.micActive() || pcm16k.isEmpty()) return;

    const double level = LiveAudioPlayer::computeLevel(pcm16k);
    if (deps_.hud && (!deps_.audioPlayer || !deps_.audioPlayer->isPlaying())) {
        deps_.hud->setAudioLevel(level);
    }

    if (isRealtimeEngine(state_.engine()) && liveSession_
        && liveSession_->status() == LiveSessionStatus::Ready) {
        liveSession_->sendAudioPcm16k(pcm16k);
    }
}

void LiveModeController::handleEscapePress(qint64 nowMs) {
    if (!state_.isActive()) return;
    const qint64 ts = nowMs >= 0 ? nowMs : QDateTime::currentMSecsSinceEpoch();
    if (state_.recordEscapePress(ts, 1000)) {
        stopActiveWork();
    } else if (deps_.hud) {
        deps_.hud->setTranscriptTicker(tr("Press Esc again within 1 s to stop"));
    }
}

void LiveModeController::connectDeps() {
    if (deps_.hud) {
        connect(deps_.hud, &LiveHudBar::modeToggled, this, &LiveModeController::setMode);
        connect(deps_.hud, &LiveHudBar::engineToggleRequested, this, &LiveModeController::toggleEngine);
        connect(deps_.hud, &LiveHudBar::inputModeToggled, this, &LiveModeController::setInputMode);
        connect(deps_.hud, &LiveHudBar::textSubmitted, this, [this](const QString &text) {
            submitUserText(text, u"live-text"_s);
        });
        connect(deps_.hud, &LiveHudBar::approvalDecided, this, &LiveModeController::decideApproval);
        connect(deps_.hud, &LiveHudBar::resumeRequested, this, &LiveModeController::resumeFromPause);
        connect(deps_.hud, &LiveHudBar::stopRequested, this, &LiveModeController::stopActiveWork);
        connect(deps_.hud, &LiveHudBar::expandRequested, this, &LiveModeController::expandToMainWindow);
        connect(deps_.hud, &LiveHudBar::escapePressed, this, [this] { handleEscapePress(); });
        connect(deps_.hud, &LiveHudBar::doItForMeRequested, this, &LiveModeController::doItForMe);
        connect(deps_.hud, &LiveHudBar::screenBlindedToggled, this, &LiveModeController::setScreenBlinded);
    }

    if (deps_.screenStream) {
        connect(deps_.screenStream, &IScreenStream::frameReady, this, [this](const ScreenFrame &frame) {
            if (deps_.takeoverGuard && frame.realSize.isValid()) {
                deps_.takeoverGuard->setPhysicalScreenSize(frame.realSize);
            }
            metrics_.recordFrame(frame.encodeMs, frame.jpegReused, frame.jpeg.size(), frame.changeScore);
            if (frame.privacyRedacted) metrics_.recordPrivacyRedaction();
            syncMetricsHud();
            if (!state_.screenWatchActive()) return;
            if (isRealtimeEngine(state_.engine())) {
                if (liveSession_ && liveSession_->status() == LiveSessionStatus::Ready && !frame.jpeg.isEmpty()) {
                    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
                    const bool lowLatency = currentConfig().live.lowLatencyMode;
                    // OpenAI Realtime stores image frames as conversation items rather than ephemeral video
                    // packets, so avoid re-sending periodic identical keyframes while idle on OpenAI Realtime.
                    const bool periodicKeyframe =
                        (state_.engine() != LiveEngineKind::OpenAiRealtime)
                        && (nowMs - lastVideoSentMs_) >= kVideoKeyframeIntervalMs;
                    const bool shouldSend =
                        !lowLatency || !sentInitialVideoFrame_ || forceNextVideoFrame_
                        || frame.changeScore >= kVideoStreamChangeThreshold
                        || periodicKeyframe;
                    if (shouldSend) {
                        liveSession_->sendVideoFrameJpeg(frame.jpeg);
                        sentInitialVideoFrame_ = true;
                        forceNextVideoFrame_ = false;
                        lastVideoSentMs_ = nowMs;
                        metrics_.recordVideoFrameSent();
                    } else {
                        metrics_.recordVideoFrameSkipped(frame.jpeg.size());
                    }
                    syncMetricsHud();
                }
            }
            // Guide Mode natural auto-clear (all engines): once the user acts on the highlighted target
            // (UI changes around the guided region), clear the stale highlight cleanly like Skydive.
            if (state_.screenWatchActive() && state_.mode() == LiveModeKind::Guide
                && state_.phase() != LivePhase::AwaitingApproval && lastGuidedTarget_.has_value()
                && !frame.imageSize.isEmpty()) {
                const qint64 ageMs = QDateTime::currentMSecsSinceEpoch() - guidedTargetNotedMs_;
                if (ageMs >= 700 && frame.changeScore >= 0.06) {
                    const LastGuidedTarget &t = *lastGuidedTarget_;
                    const double sx = t.referenceSize.width() > 0
                                          ? double(frame.imageSize.width()) / double(t.referenceSize.width())
                                          : 1.0;
                    const double sy = t.referenceSize.height() > 0
                                          ? double(frame.imageSize.height()) / double(t.referenceSize.height())
                                          : 1.0;
                    const QPoint mappedCenter(int(std::lround(t.center.x() * sx)),
                                              int(std::lround(t.center.y() * sy)));
                    const QRect targetArea(mappedCenter.x() - 96, mappedCenter.y() - 96, 192, 192);
                    if (frame.dirtyRect.isEmpty() || frame.dirtyRect.intersects(targetArea) || frame.changeScore >= 0.14) {
                        lastGuidedTarget_.reset();
                        guidedTargetNotedMs_ = 0;
                        if (deps_.overlay) deps_.overlay->clearAnnotations();
                        if (deps_.hud) {
                            deps_.hud->setGuidedTargetAvailable(false);
                            deps_.hud->setTranscriptTicker(tr("Nice — step updated. Ask for the next step anytime."));
                        }
                        if (state_.phase() == LivePhase::Guiding) {
                            setPhaseAndSync(LivePhase::Watching);
                        } else {
                            emit stateChanged();
                        }
                    }
                }
            }
        });
        connect(deps_.screenStream, &IScreenStream::failed, this, [this](const Error &error) {
            if (!state_.isActive()) return;
            qCWarning(lcApp).noquote() << "live: screen stream error:" << error.message;
            if (deps_.hud) deps_.hud->setTranscriptTicker(tr("Screen stream: %1").arg(error.message));
        });
    }

    if (deps_.takeoverGuard) {
        connect(deps_.takeoverGuard, &MouseTakeoverGuard::userTookOver, this,
                [this](QPoint pos, double dist) {
                    if (!state_.isActive() || state_.phase() == LivePhase::PausedByUser) return;
                    if (isHardcoreLocked()) return;
                    // Only treat physical mouse motion as "taking over" when Nexa is actively driving
                    // the desktop (Acting or within 3 s of a synthetic pointer move) — never pause or
                    // tear down PipeWire while the user is simply browsing/hovering during idle watch!
                    const bool aiControllingDesktop =
                        state_.phase() == LivePhase::Acting || !activeLiveToolCallIds_.isEmpty()
                        || deps_.takeoverGuard->hasRecentSyntheticMove(3000);
                    if (!aiControllingDesktop) return;
                    qCInfo(lcApp).noquote() << "live: mouse takeover detected at" << pos
                                            << "distPx=" << int(dist) << "phase=" << int(state_.phase());
                    pauseByUser(tr("You took over the mouse"));
                });
    }

    if (deps_.audioPlayer) {
        connect(deps_.audioPlayer, &LiveAudioPlayer::levelChanged, this, [this](double level) {
            if (state_.isActive() && deps_.hud) deps_.hud->setAudioLevel(level);
        });
    }

    if (deps_.audioInput) {
        connect(deps_.audioInput, &IAudioInput::audio, this, &LiveModeController::feedAudioPcm16k);
    }

    if (deps_.voice) {
        connect(deps_.voice, &VoicePipeline::levelChanged, this, [this](double level) {
            if (state_.isActive() && state_.engine() == LiveEngineKind::Universal && deps_.hud) {
                deps_.hud->setAudioLevel(level);
            }
        });
        connect(deps_.voice, &VoicePipeline::stateChanged, this, [this](VoiceState voiceState) {
            if (!state_.isActive() || state_.engine() != LiveEngineKind::Universal) return;
            if (state_.phase() == LivePhase::PausedByUser || state_.phase() == LivePhase::AwaitingApproval) return;
            if (voiceState == VoiceState::Listening) {
                setPhaseAndSync(LivePhase::Listening);
            } else if (voiceState == VoiceState::Idle && state_.phase() == LivePhase::Listening) {
                setPhaseAndSync(LivePhase::Watching);
            }
        });
    }

    if (deps_.app) {
        connect(deps_.app, &AppController::configChanged, this, &LiveModeController::applyConfigLive);
        connect(deps_.app, &AppController::panicked, this, &LiveModeController::exit);
        connect(deps_.app, &AppController::replyRoute, this, [this](const QString &route) {
            if (!state_.isActive() || state_.engine() != LiveEngineKind::Universal) return;
            universalRouteFast_ = (route == u"fast"_s);
        });
        connect(deps_.app, &AppController::replyDelta, this, [this](const QString &delta) {
            if (!state_.isActive() || state_.engine() != LiveEngineKind::Universal) return;
            if (awaitingFirstResponse_) {
                awaitingFirstResponse_ = false;
                metrics_.recordResponseLatency(responseClock_.elapsed());
                syncMetricsHud();
            }
            currentOutputTranscript_ += delta;
            if (deps_.hud) deps_.hud->setTranscriptTicker(currentOutputTranscript_.right(220));
            emit stateChanged();
        });
        connect(deps_.app, &AppController::replyAction, this,
                [this](const QString &tool, bool, const QString &summary, qint64 elapsedMs) {
                    if (!state_.isActive() || state_.engine() != LiveEngineKind::Universal) return;
                    if (awaitingFirstResponse_) {
                        awaitingFirstResponse_ = false;
                        const qint64 respMs = responseClock_.isValid() ? responseClock_.elapsed() : elapsedMs;
                        if (universalRouteFast_) {
                            metrics_.recordFastPathHit(respMs);
                        } else {
                            metrics_.recordResponseLatency(respMs);
                        }
                        syncMetricsHud();
                    }
                    if (state_.phase() != LivePhase::PausedByUser && state_.phase() != LivePhase::AwaitingApproval) {
                        setPhaseAndSync(state_.mode() == LiveModeKind::Guide ? LivePhase::Guiding : LivePhase::Acting);
                    }
                    if (deps_.hud) {
                        const QString msg = summary.trimmed().isEmpty() ? tool : u"%1 · %2"_s.arg(tool, summary);
                        deps_.hud->setTranscriptTicker(msg);
                    }
                    emit stateChanged();
                });
        connect(deps_.app, &AppController::replyFinished, this, [this](FinishReason reason, bool) {
            if (!state_.isActive() || state_.engine() != LiveEngineKind::Universal) return;
            const QString finishedText = currentOutputTranscript_.trimmed();
            currentOutputTranscript_.clear();
            if (reason == FinishReason::Stop && !finishedText.isEmpty()) {
                emit liveReplyCompleted(finishedText);
            }
            if (state_.phase() != LivePhase::PausedByUser && state_.phase() != LivePhase::AwaitingApproval) {
                setPhaseAndSync(LivePhase::Watching);
            }
        });
        connect(deps_.app, &AppController::replyFailed, this, [this](const QString &message) {
            if (!state_.isActive() || state_.engine() != LiveEngineKind::Universal) return;
            currentOutputTranscript_.clear();
            if (deps_.hud) deps_.hud->setTranscriptTicker(message);
            if (state_.phase() != LivePhase::PausedByUser && state_.phase() != LivePhase::AwaitingApproval) {
                setPhaseAndSync(LivePhase::Watching);
            }
        });
        if (MissionControl *mission = deps_.app->mission()) {
            connect(mission, &MissionControl::taskReplyFinished, this, [this](quint64 id, FinishReason, bool) {
                if (universalTaskId_.has_value() && *universalTaskId_ == id) {
                    universalTaskId_.reset();
                }
            });
            connect(mission, &MissionControl::taskReplyFailed, this, [this](quint64 id, const Error &) {
                if (universalTaskId_.has_value() && *universalTaskId_ == id) {
                    universalTaskId_.reset();
                }
            });
        }
        connect(deps_.app, &AppController::replyNotice, this, [this](const QString &message) {
            if (!state_.isActive() || state_.engine() != LiveEngineKind::Universal) return;
            if (deps_.hud && !message.trimmed().isEmpty()) {
                deps_.hud->setTranscriptTicker(message.trimmed());
            }
        });

        if (HardcoreMode *hardcore = deps_.app->hardcore()) {
            connect(hardcore, &HardcoreMode::stateChanged, this, [this, hardcore](HardcoreMode::State) {
                if (deps_.takeoverGuard) deps_.takeoverGuard->setHardcoreLocked(hardcore->holdsInput());
            });
        }
    }
}

Config LiveModeController::currentConfig() const {
    if (configOverride_.has_value()) return *configOverride_;
    if (deps_.app) return deps_.app->runtimeConfig();
    return Config{};
}

const ProviderConfig *LiveModeController::findGeminiProvider(const Config &config) const {
    for (const ProviderConfig &provider : config.providers) {
        if (provider.kind == kKindGemini && !provider.apiKey.trimmed().isEmpty()) {
            return &provider;
        }
    }
    return nullptr;
}

const ProviderConfig *LiveModeController::findOpenAiProvider(const Config &config) const {
    for (const ProviderConfig &provider : config.providers) {
        if (provider.kind != kKindOpenAiCompatible || provider.apiKey.trimmed().isEmpty()) continue;
        if (provider.id == u"openai"_s
            || QUrl(provider.baseUrl).host().compare(u"api.openai.com"_s, Qt::CaseInsensitive) == 0) {
            return &provider;
        }
    }
    return nullptr;
}

QString LiveModeController::activeProviderLabel(const Config &config) const {
    if (const ProviderConfig *active = config.active(); active && !active->name.trimmed().isEmpty()) {
        return active->name.trimmed();
    }
    return tr("Universal");
}

QString LiveModeController::watchBadgeText() const {
    return state_.mode() == LiveModeKind::Guide ? tr("LIVE · GUIDE") : tr("LIVE");
}

QString LiveModeController::buildLiveSystemInstruction(const Config &config) const {
    QString instruction;
    if (deps_.app) {
        instruction = deps_.app->systemPrompt(u"live-voice"_s, AgentRole::Screen);
    } else {
        instruction = config.systemPrompt;
    }

    if (!instruction.contains(u"[Nexa Live"_s)) {
        instruction += u"\n\n[Nexa Live Mode]\n"_s;
        if (state_.mode() == LiveModeKind::Guide) {
            instruction += u"You are in GUIDE mode. You can see the user's screen and speak, and you may draw visual "
                           u"highlights using overlay_annotate / overlay_clear, but you MUST NOT click, type, or send "
                           u"mouse/keyboard input. Guide the user concisely step-by-step.\n"_s;
        } else {
            instruction += u"You are in ACT mode. You can see the user's live screen, speak concisely, annotate with "
                           u"overlay_annotate, and perform desktop actions via your tools. Prefer fast batched actions "
                           u"with screen_act when clicking/typing, and confirm before irreversible or sensitive actions.\n"_s;
        }
    }
    return instruction;
}

bool LiveModeController::isHardcoreLocked() const {
    if (!deps_.app) return false;
    const HardcoreMode *hardcore = deps_.app->hardcore();
    return hardcore && hardcore->holdsInput();
}

bool LiveModeController::isUniversalTaskRunning() const {
    if (!deps_.app) return false;
    if (MissionControl *mission = deps_.app->mission()) {
        if (!universalTaskId_.has_value()) return false;
        if (const Task *task = mission->task(*universalTaskId_)) {
            return task->state == TaskState::Running || task->state == TaskState::Queued
                   || task->state == TaskState::AwaitingYou || task->state == TaskState::Delegating;
        }
        return false;
    }
    return deps_.app->isReplying();
}

void LiveModeController::startGeminiLiveSession(const Config &config) {
    startRealtimeSession(LiveEngineKind::GeminiLive, config);
}

void LiveModeController::startRealtimeSession(LiveEngineKind engine, const Config &config) {
    stopRealtimeSession();

    const bool useOpenAi = (engine == LiveEngineKind::OpenAiRealtime);
    const ProviderConfig *provider = useOpenAi ? findOpenAiProvider(config) : findGeminiProvider(config);
    const auto &factory = useOpenAi ? deps_.createOpenAiRealtimeSession : deps_.createLiveSession;
    const QString label = useOpenAi ? tr("OpenAI Realtime") : tr("Gemini Live");
    if (!provider || !factory) {
        fallbackToUniversal(tr("%1 unavailable").arg(label));
        return;
    }

    liveSession_ = factory();
    if (!liveSession_) {
        fallbackToUniversal(tr("Could not create %1 session").arg(label));
        return;
    }

    sentInitialVideoFrame_ = false;
    forceNextVideoFrame_ = true;
    pendingGoAwayReconnect_ = false;
    setPhaseAndSync(LivePhase::Starting);
    if (deps_.hud) deps_.hud->setTranscriptTicker(tr("Connecting %1…").arg(label));

    ILiveSession *session = liveSession_.get();
    connect(session, &ILiveSession::connected, this, [this, engine, label] {
        if (!state_.isActive() || state_.engine() != engine) return;
        if (state_.phase() == LivePhase::Starting) {
            setPhaseAndSync(LivePhase::Watching);
        }
        if (deps_.hud) deps_.hud->setTranscriptTicker(tr("%1 connected").arg(label));
    });

    connect(session, &ILiveSession::audioDeltaPcm24k, this, [this](const QByteArray &pcm24k) {
        if (!state_.isActive() || state_.phase() == LivePhase::PausedByUser) return;
        if (awaitingFirstResponse_) {
            awaitingFirstResponse_ = false;
            metrics_.recordResponseLatency(responseClock_.elapsed());
            syncMetricsHud();
        }
        if (currentConfig().live.useNexaVoice) return;
        if (deps_.audioPlayer && !pcm24k.isEmpty()) {
            deps_.audioPlayer->pushPcm24k(pcm24k);
        }
    });

    connect(session, &ILiveSession::outputTranscriptDelta, this, [this](const QString &delta) {
        if (!state_.isActive()) return;
        if (awaitingFirstResponse_) {
            awaitingFirstResponse_ = false;
            metrics_.recordResponseLatency(responseClock_.elapsed());
            syncMetricsHud();
        }
        currentOutputTranscript_ += delta;
        if (deps_.hud) deps_.hud->setTranscriptTicker(currentOutputTranscript_.right(220));
        if (currentConfig().live.useNexaVoice && deps_.voice) {
            const QStringList sentences = outputChunker_.feed(delta);
            for (const QString &sentence : sentences) deps_.voice->speak(sentence);
        }
    });

    connect(session, &ILiveSession::inputTranscriptReceived, this, [this](const QString &text) {
        if (!state_.isActive()) return;
        const QString normalized = normalizePhrase(text);
        if (normalized.isEmpty()) return;
        if (tryHandleApprovalPhrase(normalized)) return;
        if (tryHandleControlPhrase(normalized, text, u"live-voice"_s)) return;
        responseClock_.start();
        awaitingFirstResponse_ = true;
        if (deps_.hud) deps_.hud->setTranscriptTicker(tr("You: %1").arg(text.trimmed()));
    });

    connect(session, &ILiveSession::toolCallRequested, this, &LiveModeController::onLiveToolCall);

    connect(session, &ILiveSession::toolCallCancelled, this, [this](const QStringList &callIds) {
        for (const QString &id : callIds) activeLiveToolCallIds_.remove(id);
    });

    connect(session, &ILiveSession::interrupted, this, [this] {
        if (!state_.isActive()) return;
        if (deps_.audioPlayer) deps_.audioPlayer->flush();
        if (deps_.voice) deps_.voice->stopSpeaking();
        currentOutputTranscript_.clear();
        outputChunker_.reset();
        if (state_.phase() != LivePhase::PausedByUser && state_.phase() != LivePhase::AwaitingApproval) {
            setPhaseAndSync(LivePhase::Listening);
        }
    });

    connect(session, &ILiveSession::turnComplete, this, [this, engine] {
        if (!state_.isActive()) return;
        if (currentConfig().live.useNexaVoice && deps_.voice) {
            const QStringList tail = outputChunker_.finish();
            for (const QString &sentence : tail) deps_.voice->speak(sentence);
        }
        const QString completed = currentOutputTranscript_.trimmed();
        currentOutputTranscript_.clear();
        if (!completed.isEmpty()) emit liveReplyCompleted(completed);
        if (state_.phase() == LivePhase::Thinking || state_.phase() == LivePhase::Listening) {
            setPhaseAndSync(LivePhase::Watching);
        }
        if (pendingGoAwayReconnect_ && state_.engine() == engine && activeLiveToolCallIds_.isEmpty()) {
            pendingGoAwayReconnect_ = false;
            startRealtimeSession(engine, currentConfig());
        }
    });

    connect(session, &ILiveSession::goAwayReceived, this, [this, engine](const QString &timeLeft) {
        if (!state_.isActive() || state_.engine() != engine) return;
        qCInfo(lcApp).noquote() << "live: server goAway received (timeLeft=" << timeLeft << "); scheduling handover";
        if (deps_.hud) deps_.hud->setTranscriptTicker(tr("Refreshing live connection…"));
        if (state_.phase() == LivePhase::Watching && activeLiveToolCallIds_.isEmpty()) {
            startRealtimeSession(engine, currentConfig());
        } else {
            pendingGoAwayReconnect_ = true;
        }
    });

    connect(session, &ILiveSession::failed, this, [this, engine, label](const Error &error) {
        if (!state_.isActive() || state_.engine() != engine) return;
        qCWarning(lcApp).noquote() << "live:" << label << "failed; falling back to Universal:" << error.message;
        fallbackToUniversal(error.message);
    });

    connect(session, &ILiveSession::disconnected, this, [this, session, engine, label] {
        if (tearingDown_ || liveSession_.get() != session) return;
        if (!state_.isActive() || state_.engine() != engine) return;
        fallbackToUniversal(tr("%1 disconnected").arg(label));
    });

    LiveSessionConfig liveCfg;
    liveCfg.apiKey = provider->apiKey.trimmed(); // Never logged.
    liveCfg.model = useOpenAi ? config.live.openaiRealtimeModel : config.live.geminiModel;
    liveCfg.voiceName = useOpenAi ? config.live.openaiRealtimeVoice : config.live.geminiVoice;
    liveCfg.systemInstruction = buildLiveSystemInstruction(config);
    liveCfg.requestAudioOutput = !config.live.useNexaVoice;
    liveCfg.lowLatencyVad = config.live.lowLatencyMode;
    realtimeStartedInGuide_ = (state_.mode() == LiveModeKind::Guide);
    if (deps_.tools) {
        liveCfg.tools = deps_.tools->specs();
    }

    session->connectSession(liveCfg);
}

void LiveModeController::stopRealtimeSession() {
    activeLiveToolCallIds_.clear();
    realtimeStartedInGuide_ = false;
    pendingGoAwayReconnect_ = false;
    if (!liveSession_) return;
    std::unique_ptr<ILiveSession> old = std::move(liveSession_);
    old->disconnect(this);
    old->disconnectSession();
    // Defer QObject deletion when invoked from inside old's own signals (failed / goAwayReceived /
    // turnComplete / disconnected) so unwinding frames never access a freed session object.
    if (!tearingDown_) {
        old.release()->deleteLater();
    }
}

void LiveModeController::fallbackToUniversal(const QString &reason) {
    const QString prevLabel = state_.engine() == LiveEngineKind::OpenAiRealtime ? tr("OpenAI Realtime") : tr("Gemini Live");
    stopRealtimeSession();
    if (deps_.audioPlayer) deps_.audioPlayer->flush();

    state_.setEngine(LiveEngineKind::Universal);
    if (state_.phase() == LivePhase::Starting) {
        state_.setPhase(LivePhase::Watching);
    }

    const Config cfg = currentConfig();
    syncMicCapture();
    syncWatchBorder(cfg);
    syncHud();
    if (deps_.hud) {
        deps_.hud->setTranscriptTicker(
            tr("%1 unavailable — switched to %2").arg(prevLabel, activeProviderLabel(cfg)));
    }

    emit engineChanged(LiveEngineKind::Universal);
    emit phaseChanged(state_.phase());
    emit fallbackOccurred(reason);
    emit stateChanged();
}

void LiveModeController::onLiveToolCall(const LiveToolCall &call) {
    if (!state_.isActive() || !liveSession_) return;

    // Hard Guide-mode enforcement: never run desktop input tools unless Act mode is active.
    if (!state_.inputToolsAllowed() && isDesktopInputTool(call.name)) {
        liveSession_->sendToolResponse(
            call.id, call.name,
            tr("Blocked: Live Mode is in Guide mode (visual annotations and speech only; input tools are disabled)."),
            false);
        return;
    }

    // Hard Privacy Shield enforcement: never run screen-access tools while screen blind is ON.
    if (state_.isScreenBlinded() && isScreenAccessTool(call.name)) {
        liveSession_->sendToolResponse(
            call.id, call.name,
            tr("Blocked: Privacy Shield is ON (screen is hidden from AI)."),
            false);
        return;
    }

    // Respect ToolRegistry withholding (e.g. camera_snapshot while Share camera is off, or desktop
    // input tools withheld during Guide Mode) so Gemini Live can never invoke withheld tools.
    if (deps_.tools && !deps_.tools->isOffered(call.name)) {
        const QString why = deps_.tools->withheldReason(call.name);
        liveSession_->sendToolResponse(
            call.id, call.name,
            why.isEmpty() ? tr("Blocked: %1 is currently withheld.").arg(call.name)
                          : tr("Blocked: %1 cannot be used now — %2").arg(call.name, why),
            false);
        return;
    }

    if (!deps_.executor) {
        liveSession_->sendToolResponse(call.id, call.name, tr("Tool execution is not wired in this session."), false);
        return;
    }

    const bool isOverlayTool = (call.name == u"overlay_annotate"_s || call.name == u"overlay_clear"_s);
    if (state_.phase() != LivePhase::PausedByUser && state_.phase() != LivePhase::AwaitingApproval) {
        setPhaseAndSync(isOverlayTool && state_.mode() == LiveModeKind::Guide ? LivePhase::Guiding : LivePhase::Acting);
    }
    if (deps_.hud) {
        deps_.hud->setTranscriptTicker(tr("Running %1…").arg(call.name));
    }

    activeLiveToolCallIds_.insert(call.id);
    const QString toolSource =
        state_.engine() == LiveEngineKind::OpenAiRealtime ? u"live-openai"_s : u"live-gemini"_s;
    QPointer<LiveModeController> self(this);
    deps_.executor->execute(
        call.name, call.arguments, ToolContext{toolSource, 0},
        [self, callId = call.id, toolName = call.name](Result<ToolResult> result) {
            if (!self || !self->state_.isActive() || !self->liveSession_) return;
            if (!self->activeLiveToolCallIds_.remove(callId)) return; // Cancelled or session restarted.

            if (result.isOk()) {
                const ToolResult &val = result.value();
                const bool screenBlinded = self->state_.isScreenBlinded();
                if (toolName == u"overlay_clear"_s) {
                    self->lastGuidedTarget_.reset();
                    self->guidedTargetNotedMs_ = 0;
                    if (self->deps_.hud) self->deps_.hud->setGuidedTargetAvailable(false);
                }
                if (screenBlinded && isScreenAccessTool(toolName)) {
                    self->liveSession_->sendToolResponse(
                        callId, toolName,
                        tr("Blocked: Privacy Shield was enabled while running %1 — screen content withheld.")
                            .arg(toolName),
                        false);
                } else {
                    if (!screenBlinded) self->forceNextVideoFrame_ = true;
                    const bool suppressScreenImage = screenBlinded && toolName != u"camera_snapshot"_s;
                    self->liveSession_->sendToolResponse(callId, toolName, val.text, true,
                                                         suppressScreenImage ? std::nullopt : val.image);
                }
            } else {
                self->liveSession_->sendToolResponse(callId, toolName, result.error().message, false);
            }

            if (self->activeLiveToolCallIds_.isEmpty() && self->state_.phase() != LivePhase::PausedByUser
                && self->state_.phase() != LivePhase::AwaitingApproval) {
                const bool keepGuiding =
                    self->state_.mode() == LiveModeKind::Guide && self->lastGuidedTarget_.has_value();
                self->setPhaseAndSync(keepGuiding ? LivePhase::Guiding : LivePhase::Watching);
            }
        });
}

void LiveModeController::syncMicCapture() {
    if (!state_.micActive()) {
        stopMicCapture();
        if (deps_.voice) {
            deps_.voice->setSuspended(false);
            deps_.voice->setLiveHandsFree(false);
            if (state_.engine() == LiveEngineKind::Universal) deps_.voice->stopListening();
        }
        return;
    }

    if (isRealtimeEngine(state_.engine())) {
        if (deps_.voice) {
            deps_.voice->setLiveHandsFree(false);
            deps_.voice->stopListening();
            deps_.voice->setSuspended(true); // release microphone to liveMic without altering user wake settings
        }
        if (deps_.audioInput && !deps_.audioInput->isActive()) {
            const Result<void> started = deps_.audioInput->start();
            if (started.isOk()) {
                audioInputStartedByLive_ = true;
            } else {
                qCWarning(lcApp).noquote() << "live: could not open microphone:" << started.error().message;
            }
        }
        return;
    }

    // Universal engine: open continuous hands-free listening via VoicePipeline while Live Mode is active.
    stopMicCapture();
    if (deps_.voice) {
        deps_.voice->setSuspended(false);
        deps_.voice->setLiveHandsFree(true);
    }
}

void LiveModeController::stopMicCapture() {
    if (audioInputStartedByLive_ && deps_.audioInput) {
        deps_.audioInput->stop();
    }
    audioInputStartedByLive_ = false;
}

void LiveModeController::syncWatchBorder(const Config &config) {
    if (!deps_.overlay) return;
    const bool showBorder = state_.screenWatchActive() && config.live.watchBorderGlow;
    deps_.overlay->setWatchBorder(showBorder, watchBadgeText());
}

void LiveModeController::syncHud() {
    if (!deps_.hud) return;
    const Config cfg = currentConfig();
    deps_.hud->setPhase(state_.phase());
    deps_.hud->setMode(state_.mode());
    deps_.hud->setEngine(state_.engine(), activeProviderLabel(cfg));
    deps_.hud->setInputMode(state_.inputMode());
    deps_.hud->setMicMuted(state_.isMicMuted());
    deps_.hud->setScreenBlinded(state_.isScreenBlinded());
}

void LiveModeController::syncMetricsHud() {
    if (!deps_.hud || !state_.isActive()) return;
    const LiveMetrics::Snapshot snap = metrics_.snapshot();
    deps_.hud->setLatencyMetrics(snap.compactBadge(), snap.detailedSummary());
}

void LiveModeController::setPhaseAndSync(LivePhase phase) {
    if (state_.phase() == phase) {
        syncHud();
        return;
    }
    state_.setPhase(phase);
    syncHud();
    emit phaseChanged(phase);
    emit stateChanged();
}

void LiveModeController::applyConfigLive(const Config &config) {
    if (!state_.isActive()) return;
    if (deps_.onSmartSafeguardsChanged) deps_.onSmartSafeguardsChanged(config.live.smartSafeguards);
    if (deps_.voice) deps_.voice->setLiveLowLatency(config.live.lowLatencyMode);
    if (deps_.takeoverGuard) {
        deps_.takeoverGuard->setEnabled(config.live.mouseTakeover);
        deps_.takeoverGuard->setThresholdPx(config.live.mouseTakeoverPx);
        deps_.takeoverGuard->setHardcoreLocked(isHardcoreLocked());
    }
    syncWatchBorder(config);
    syncHud();
}

bool LiveModeController::tryHandleApprovalPhrase(const QString &normalizedLower) {
    if (pendingApprovals_.isEmpty()) return false;
    static const QSet<QString> kApprove{
        u"approve"_s, u"approved"_s, u"aprovo"_s, u"approvo"_s, u"aprove"_s, u"aproved"_s,
        u"yes"_s,     u"yeah"_s,     u"yep"_s,    u"allow"_s,   u"confirm"_s, u"go ahead"_s,
        u"proceed"_s, u"ok"_s,       u"okay"_s,   u"sure"_s,    u"do it"_s,
        u"haan"_s,    u"han"_s,      u"ha"_s,     u"ji"_s,      u"jee"_s,     u"theek hai"_s,
        u"thik hai"_s, u"kar do"_s,  u"kardo"_s,  u"chalao"_s,  u"bilkul"_s,
        u"ہاں"_s,     u"جی"_s,       u"ٹھیک ہے"_s, u"منظور"_s,  u"کر دو"_s,
    };
    static const QSet<QString> kDeny{
        u"deny"_s,     u"denied"_s,   u"denai"_s,    u"dinai"_s,   u"no"_s,       u"nope"_s,
        u"reject"_s,   u"cancel"_s,   u"dont"_s,     u"don't"_s,   u"skip"_s,     u"stop"_s,
        u"nahi"_s,     u"nahin"_s,    u"na"_s,       u"mat karo"_s, u"mat"_s,     u"ruko"_s,
        u"rok do"_s,   u"band karo"_s, u"never mind"_s,
        u"نہیں"_s,     u"مت کرو"_s,   u"رکو"_s,      u"بند کرو"_s, u"رد"_s,
    };

    const quint64 actionId = pendingApprovals_.first().actionId;
    if (kDeny.contains(normalizedLower)) {
        decideApproval(actionId, false);
        return true;
    }
    if (kApprove.contains(normalizedLower)) {
        decideApproval(actionId, true);
        return true;
    }
    // Fuzzy / mixed-language short utterances (<= 3 words, e.g. "deny approved", "yes approve", "haan kar do"):
    // fail-safe deny wins if any deny token is present.
    const QStringList tokens = normalizedLower.split(u' ', Qt::SkipEmptyParts);
    if (tokens.size() <= 3) {
        for (const QString &tok : tokens) {
            if (tok.startsWith(u"den"_s) || tok == u"dinai"_s || tok == u"nahi"_s || tok == u"nahin"_s
                || tok == u"cancel"_s || tok == u"reject"_s || tok == u"nope"_s || tok == u"no"_s) {
                decideApproval(actionId, false);
                return true;
            }
        }
        for (const QString &tok : tokens) {
            if (tok.startsWith(u"approv"_s) || tok.startsWith(u"aprov"_s) || tok == u"allow"_s
                || tok == u"confirm"_s || tok == u"haan"_s || tok == u"yes"_s || tok == u"proceed"_s) {
                decideApproval(actionId, true);
                return true;
            }
        }
    }
    return false;
}

bool LiveModeController::tryHandleControlPhrase(const QString &normalizedLower, const QString &rawText,
                                                const QString &source) {
    if (normalizedLower == u"exit live mode"_s || normalizedLower == u"leave live mode"_s
        || normalizedLower == u"close live mode"_s || normalizedLower == u"stop live mode"_s
        || normalizedLower == u"live mode band karo"_s || normalizedLower == u"live mode off"_s) {
        exit();
        return true;
    }
    if (normalizedLower == u"guide mode"_s || normalizedLower == u"switch to guide mode"_s
        || normalizedLower == u"enter guide mode"_s || normalizedLower == u"guide mode mein jao"_s) {
        if (!state_.isActive()) {
            enter(LiveModeKind::Guide);
        } else {
            setMode(LiveModeKind::Guide);
        }
        return true;
    }
    if (normalizedLower == u"act mode"_s || normalizedLower == u"switch to act mode"_s
        || normalizedLower == u"enter act mode"_s || normalizedLower == u"act mode mein jao"_s) {
        if (!state_.isActive()) {
            enter(LiveModeKind::Act);
        } else {
            setMode(LiveModeKind::Act);
        }
        return true;
    }
    static const QRegularExpression doItRe(
        u"^(?:(?:please|pls|just|go\\s+ahead\\s+and|ok(?:ay)?,?)\\s+)*do\\s+(?:it|that)\\s+for\\s+me(?:\\s+(?:please|pls|now))?$"
        u"|^(?:khud\\s+kar\\s*do|tum\\s+kar\\s*do|mere\\s+liye\\s+kar\\s*do|aap\\s+kar\\s*do)$"_s);
    if (doItRe.match(normalizedLower).hasMatch()) {
        doItForMe();
        return true;
    }

    // Bilingual (English + Roman Urdu + Urdu Nastaliq) stop, silence, pause, resume, and compound preemption.
    const VoiceControlResult vc = LiveVoiceControl::parse(rawText);
    switch (vc.kind) {
    case VoiceControlKind::StopEverything:
        stopActiveWork();
        if (deps_.app) deps_.app->panic();
        return true;
    case VoiceControlKind::StopSpeaking:
        if (deps_.audioPlayer) deps_.audioPlayer->flush();
        if (deps_.voice) deps_.voice->stopSpeaking();
        if (deps_.hud) deps_.hud->setTranscriptTicker(tr("Silenced"));
        return true;
    case VoiceControlKind::StopTask:
        stopActiveWork();
        return true;
    case VoiceControlKind::Pause:
        if (state_.isActive() && state_.phase() != LivePhase::PausedByUser) {
            pauseByUser(tr("Paused by voice"));
            return true;
        }
        return false;
    case VoiceControlKind::Resume:
        if (state_.phase() == LivePhase::PausedByUser) {
            resumeFromPause();
            return true;
        }
        return false;
    case VoiceControlKind::HideScreen:
        if (state_.isActive()) {
            setScreenBlinded(true);
            return true;
        }
        return false;
    case VoiceControlKind::ShowScreen:
        if (state_.isActive()) {
            setScreenBlinded(false);
            return true;
        }
        return false;
    case VoiceControlKind::PreemptAndRun:
        if (!vc.newCommand.isEmpty()) {
            cancelActiveWorkForPreempt();
            if (deps_.hud) {
                deps_.hud->setTranscriptTicker(tr("Switching to: %1").arg(vc.newCommand));
            }
            submitUserText(vc.newCommand, source);
            return true;
        }
        return false;
    case VoiceControlKind::None:
        break;
    }
    return false;
}

void LiveModeController::clearApprovalPreviewOverlay() {
    if (!deps_.overlay) return;
    deps_.overlay->removeAnnotation(kApprovalPreviewOverlayId);
}

void LiveModeController::showCurrentApproval() {
    if (pendingApprovals_.isEmpty()) return;
    const PendingApproval &front = pendingApprovals_.first();
    setPhaseAndSync(LivePhase::AwaitingApproval);
    if (deps_.hud) {
        deps_.hud->showApproval(front.actionId, front.tool, front.summary, front.risk);
    }
    // Visual pre-action preview: highlight the exact target coordinates on screen before the user approves.
    if (deps_.overlay && front.targetPoint.has_value()) {
        OverlayAnnotationRequest preview;
        preview.id = kApprovalPreviewOverlayId;
        preview.kind = u"box"_s;
        preview.x = std::max(0, front.targetPoint->x() - 48);
        preview.y = std::max(0, front.targetPoint->y() - 24);
        preview.w = 96;
        preview.h = 48;
        preview.label = tr("Confirm: %1").arg(front.summary.isEmpty() ? front.tool : front.summary.left(40));
        preview.colorHex = approvalPreviewColor_;
        preview.referenceSize = front.targetRefSize;
        preview.ttlMs = 0;
        deps_.overlay->addAnnotation(preview);
    }
    emit stateChanged();
    if (deps_.voice && state_.engine() == LiveEngineKind::Universal && deps_.voice->state() != VoiceState::Speaking) {
        const QString spoken = front.risk.trimmed().isEmpty()
                                   ? tr("Approve %1?").arg(front.tool)
                                   : tr("Approve %1? It %2.").arg(front.tool, front.risk.trimmed());
        deps_.voice->speak(spoken);
    }
}

void LiveModeController::decideApproval(quint64 actionId, bool approved) {
    for (qsizetype i = 0; i < pendingApprovals_.size(); ++i) {
        if (pendingApprovals_[i].actionId != actionId) continue;
        PendingApproval item = std::move(pendingApprovals_[i]);
        const bool wasFront = (i == 0);
        pendingApprovals_.removeAt(i);

        if (wasFront) {
            clearApprovalPreviewOverlay();
            if (pendingApprovals_.isEmpty()) {
                if (deps_.hud) deps_.hud->clearApproval();
                if (state_.phase() == LivePhase::AwaitingApproval) {
                    setPhaseAndSync(state_.mode() == LiveModeKind::Guide ? LivePhase::Guiding : LivePhase::Watching);
                } else {
                    emit stateChanged();
                }
            } else {
                showCurrentApproval();
            }
        }

        if (item.answer) item.answer(approved);
        return;
    }
}

void LiveModeController::settleAllPendingApprovals(bool approved) {
    QList<PendingApproval> drained = std::move(pendingApprovals_);
    pendingApprovals_.clear();
    clearApprovalPreviewOverlay();
    if (deps_.hud) deps_.hud->clearApproval();
    for (PendingApproval &item : drained) {
        if (item.answer) item.answer(approved);
    }
}

} // namespace nexa
