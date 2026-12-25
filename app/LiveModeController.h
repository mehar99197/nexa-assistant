#pragma once

#include "core/Result.h"
#include "core/ai/ILiveSession.h"
#include "core/config/Config.h"
#include "core/live/LiveMetrics.h"
#include "core/live/LiveSessionState.h"
#include "system/a11y/OverlayTools.h"
#include "ui/NexaThemes.h"
#include "voice/tts/SentenceChunker.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QList>
#include <QObject>
#include <QPoint>
#include <QSet>
#include <QSize>
#include <QString>

#include <functional>
#include <memory>
#include <optional>

namespace nexa {

class AppController;
class IAudioInput;
class IScreenStream;
class LiveAudioPlayer;
class LiveHudBar;
class LiveOverlayWindow;
class MouseTakeoverGuard;
class ToolExecutor;
class ToolRegistry;
class VoicePipeline;
struct ScreenFrame;

// Constructor-injected collaborators for LiveModeController (Mediator). Every pointer and callback
// is optional-checked so unit tests can wire only the subsystems under test.
struct LiveModeDeps {
    AppController *app{nullptr};
    VoicePipeline *voice{nullptr};
    IScreenStream *screenStream{nullptr};
    MouseTakeoverGuard *takeoverGuard{nullptr};
    LiveOverlayWindow *overlay{nullptr};
    LiveHudBar *hud{nullptr};
    std::function<std::unique_ptr<ILiveSession>()> createLiveSession;
    std::function<std::unique_ptr<ILiveSession>()> createOpenAiRealtimeSession;
    LiveAudioPlayer *audioPlayer{nullptr};
    // true = collapse/hide MainWindow into the floating HUD; false = restore MainWindow.
    std::function<void(bool)> onMainWindowToggle;
    // true = withhold all desktop input tools in ToolRegistry (Guide mode); false = restore them.
    std::function<void(bool)> onGuideInputWithhold;
    // true = enable Smart Live Safeguards on PolicyEngine; false = disable them.
    std::function<void(bool)> onSmartSafeguardsChanged;
    // Injects a live mid-run steering instruction into the active Universal-engine task.
    std::function<void(const QString &)> onSteerUniversal;

    // Optional extras for Gemini Live tool execution and direct 16 kHz mic PCM streaming.
    ToolRegistry *tools{nullptr};
    ToolExecutor *executor{nullptr};
    IAudioInput *audioInput{nullptr};
};

// Mediator owning and coordinating the Nexa Live session lifecycle across the floating HUD bar,
// click-through visual overlay, continuous screen stream, mouse-takeover guard, dual AI engines
// (native Gemini Live WebSocket + Universal high-speed fallback), voice/audio I/O, and inline
// Smart Live Safeguards approvals.
class LiveModeController : public QObject {
    Q_OBJECT
public:
    explicit LiveModeController(LiveModeDeps deps, QObject *parent = nullptr);
    ~LiveModeController() override;

    const LiveSessionState &state() const { return state_; }
    bool isActive() const { return state_.isActive(); }
    LiveModeKind mode() const { return state_.mode(); }
    LiveEngineKind engine() const { return state_.engine(); }
    LivePhase phase() const { return state_.phase(); }

    // Pure engine-routing decision helper: selects GeminiLive or OpenAiRealtime when configured
    // and API key + factory exist; otherwise selects Universal.
    static LiveEngineKind resolveEngine(const Config &config, bool hasGeminiSessionFactory,
                                        bool hasOpenAiSessionFactory = false);
    static bool hasGeminiApiKey(const Config &config);
    static bool hasOpenAiApiKey(const Config &config);
    static bool isRealtimeEngine(LiveEngineKind engine);
    static bool isDesktopInputTool(const QString &toolName);
    static bool isScreenAccessTool(const QString &toolName);

    // Optional config override when running standalone without an AppController (e.g. unit tests).
    void setConfigOverride(const Config &config);

    // Theme synchronization for HUD bar and fullscreen visual overlay.
    void applyTheme(const ThemePack &pack);

    // Inline Smart Live Safeguards approval forwarding. `answerCallback` is guaranteed to be called
    // at most once (and denied cleanly if Live Mode exits before the user responds). Optional
    // `targetPoint` / `targetRefSize` highlights the exact on-screen target being confirmed.
    void presentApproval(quint64 actionId, const QString &tool, const QString &summary, const QString &risk,
                         std::function<void(bool)> answerCallback,
                         std::optional<QPoint> targetPoint = std::nullopt, QSize targetRefSize = {});
    void cancelApproval(quint64 actionId);
    void answerApproval(quint64 actionId, bool approved);
    bool hasPendingApproval() const { return !pendingApprovals_.isEmpty(); }

    struct ApprovalSnapshot {
        quint64 id{0};
        QString tool;
        QString summary;
        QString risk;
    };
    std::optional<ApprovalSnapshot> currentApproval() const;
    QString currentTicker() const;
    QString engineLabel() const;
    bool geminiAvailable() const;
    bool openAiRealtimeAvailable() const;
    LiveMetrics::Snapshot metrics() const { return metrics_.snapshot(); }
    void noteActionMetrics(qint64 actionMs, qint64 settleMs, double visualChangeScore);

    // Records the most recent Guide-mode visual annotation so "do it for me" knows where to act.
    void noteGuidedTarget(const LastGuidedTarget &target);
    std::optional<LastGuidedTarget> lastGuidedTarget() const { return lastGuidedTarget_; }

public slots:
    void enter();
    void enter(nexa::LiveModeKind mode);
    void exit();
    void toggle();
    void expandToMainWindow();

    void setMode(nexa::LiveModeKind mode);
    void toggleEngine();
    void setInputMode(nexa::LiveInputMode inputMode);
    void setMicMuted(bool muted);
    void setScreenBlinded(bool blinded);
    void toggleScreenBlinded();

    void pauseByUser(const QString &reason);
    void resumeFromPause();
    void stopActiveWork();
    void doItForMe();

    // User text submission or mid-task steering from the HUD text field, voice, or tests.
    void submitUserText(const QString &text, const QString &source = QStringLiteral("live-text"));
    // Handles a recognized spoken utterance (voice approval phrases, live mode controls, or prompt).
    // Returns true if Live Mode consumed the utterance.
    bool handleVoiceUtterance(const QString &text);
    // Streams 16 kHz mono Int16 PCM mic audio into an active Gemini Live session.
    void feedAudioPcm16k(const QByteArray &pcm16k);
    // Handles an Escape key press (from HUD or shortcut); double-Esc within 1000 ms stops active work.
    void handleEscapePress(qint64 nowMs = -1);

signals:
    void activeChanged(bool active);
    void stateChanged();
    void modeChanged(nexa::LiveModeKind mode);
    void engineChanged(nexa::LiveEngineKind engine);
    void phaseChanged(nexa::LivePhase phase);
    void expandedToMainWindow();
    void fallbackOccurred(const QString &reason);
    void liveReplyCompleted(const QString &text);

private:
    struct PendingApproval {
        quint64 actionId{0};
        QString tool;
        QString summary;
        QString risk;
        std::function<void(bool)> answer;
        std::optional<QPoint> targetPoint;
        QSize targetRefSize;
    };

    void connectDeps();
    Config currentConfig() const;
    const ProviderConfig *findGeminiProvider(const Config &config) const;
    const ProviderConfig *findOpenAiProvider(const Config &config) const;
    QString activeProviderLabel(const Config &config) const;
    QString watchBadgeText() const;
    QString buildLiveSystemInstruction(const Config &config) const;
    bool isHardcoreLocked() const;
    bool isUniversalTaskRunning() const;

    void startRealtimeSession(LiveEngineKind engine, const Config &config);
    void startGeminiLiveSession(const Config &config);
    void stopRealtimeSession();
    void fallbackToUniversal(const QString &reason);
    void onLiveToolCall(const LiveToolCall &call);
    void cancelActiveWorkForPreempt();
    void clearApprovalPreviewOverlay();

    void syncMicCapture();
    void stopMicCapture();
    void syncWatchBorder(const Config &config);
    void syncHud();
    void syncMetricsHud();
    void setPhaseAndSync(LivePhase phase);
    void applyConfigLive(const Config &config);

    bool tryHandleApprovalPhrase(const QString &normalizedLower);
    bool tryHandleControlPhrase(const QString &normalizedLower, const QString &rawText, const QString &source);
    void showCurrentApproval();
    void decideApproval(quint64 actionId, bool approved);
    void settleAllPendingApprovals(bool approved);

    LiveModeDeps deps_;
    LiveSessionState state_;
    LiveMetrics metrics_;
    std::optional<Config> configOverride_;

    std::unique_ptr<ILiveSession> liveSession_;
    QSet<QString> activeLiveToolCallIds_;
    QString currentOutputTranscript_;
    SentenceChunker outputChunker_;
    bool audioInputStartedByLive_{false};
    bool wasScreenSharedBeforeLive_{false};
    bool tearingDown_{false};
    bool realtimeStartedInGuide_{false};
    bool pendingUniversalDispatch_{false};
    bool sentInitialVideoFrame_{false};
    bool forceNextVideoFrame_{false};
    bool pendingGoAwayReconnect_{false};
    bool awaitingFirstResponse_{false};
    bool universalRouteFast_{false};
    qint64 lastVideoSentMs_{0};
    QElapsedTimer responseClock_;
    QString approvalPreviewColor_{QStringLiteral("#f43f5e")};
    quint64 dispatchGeneration_{0};
    qint64 guidedTargetNotedMs_{0};

    std::optional<quint64> universalTaskId_;
    std::optional<LastGuidedTarget> lastGuidedTarget_;
    QList<PendingApproval> pendingApprovals_;
};

} // namespace nexa
