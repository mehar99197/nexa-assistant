#pragma once

#include "remote/RemoteProtocol.h"
#include "ui/NexaCoreSpec.h"
#include "ui/NexaTheme.h"

#include <QImage>
#include <QString>
#include <QWidget>

#include <optional>

class QFrame;
class QLabel;
class QLineEdit;
class QPushButton;
class QToolButton;

namespace nexa {

class NexaCoreButton;
class NexaCoreWidget;

namespace detail {
class LivePreviewCanvas;
} // namespace detail

// Touch-first Android Nexa Live screen mirroring desktop LiveHudBar + LiveOverlayWindow.
// Operates in two targets:
//   - PcLive: controls and mirrors the paired PC's Nexa Live session 1:1 (Act/Guide, Engine switch,
//     live PC screen + Guide overlays & AI cursors, mid-task voice/text steering, inline Smart Live
//     Safeguards Approve/Deny, mouse-takeover Paused Resume/Stop, Do it for me, Stop & Exit).
//   - PhoneLive: runs directly on Android via Nexa AI (Pro/Team managed relay, zero third-party
//     API keys) or optional Gemini Live (user's own key), with live phone mic 16 kHz PCM, 24 kHz
//     audio playback, optional live phone camera vision, text steering, and bilingual voice controls.
class LivePage : public QWidget {
    Q_OBJECT
public:
    enum class Target { PcLive, PhoneLive };

    explicit LivePage(QWidget *parent = nullptr);
    ~LivePage() override;

    void setTarget(Target target);
    Target target() const { return target_; }

    void setScheme(ThemeScheme scheme);
    void applyThemeTokens(const ThemeTokens &tokens);

    void setPairedAvailable(bool paired);
    void applyPcLiveState(const remote::LiveState &state);
    void setPhoneLiveState(bool active, const QString &phaseKey, const QString &ticker,
                           bool paused, const QString &pauseReason, bool micMuted,
                           bool cameraOn, const QString &voiceLabel,
                           const QString &engineKey = QStringLiteral("gemini-live"),
                           const QString &engineLabel = {});

    void setPreviewFrame(const QImage &frame);
    void setOverlaySceneJson(const QString &json);
    void clearPreview();
    bool isPreviewEnabled() const { return previewEnabled_; }

    void setVoiceAvailable(bool available);
    void setRecording(bool recording);
    void setAudioLevel(double level);
    void setStatusNote(const QString &text);

    QString phaseKey() const { return phaseKey_; }
    QString engine() const { return engine_; }
    bool isScreenBlinded() const { return screenBlinded_; }
    bool hasPreviewFrame() const;
    QString tickerText() const { return tickerText_; }
    bool isApprovalVisible() const;
    bool isPausedVisible() const;
    bool isDoItVisible() const;

signals:
    void backToChatRequested();
    void targetSwitchRequested(nexa::LivePage::Target target);
    void setupRequested();

    void enterRequested(const QString &mode);
    void exitRequested();
    void modeChanged(const QString &mode);          // "act" | "guide"
    void engineToggleRequested();
    void cameraToggleRequested();
    void inputModeToggled(const QString &mode);     // "voice" | "text"
    void micMuteToggled(bool muted);
    void previewToggled(bool enabled);

    void steerSubmitted(const QString &text);
    void approvalDecided(quint64 id, bool allow);
    void resumeRequested();
    void stopRequested();
    void doItForMeRequested();

    void talkPressed();
    void talkReleased();

private:
    void buildUi();
    void applyStyles();
    void syncControls();
    void submitSteer();
    QColor phaseAccent() const;
    CoreMode coreModeForPhase(const QString &phase) const;
    QString phaseDisplayText(const QString &phase) const;

    Target target_{Target::PcLive};
    ThemeTokens tokens_;
    bool pairedAvailable_{false};
    bool liveActive_{false};
    bool voiceAvailable_{true};
    bool recording_{false};
    bool previewEnabled_{true};
    bool cameraOn_{false};

    QString phaseKey_{QStringLiteral("off")};
    QColor lastPhaseColor_;
    QString mode_{QStringLiteral("act")};
    QString engine_{QStringLiteral("universal")};
    QString engineLabel_;
    QString inputMode_{QStringLiteral("voice")};
    bool micMuted_{false};
    bool screenBlinded_{false};
    QString tickerText_;
    bool paused_{false};
    QString pauseReason_;
    bool guidedAvailable_{false};
    QString guidedLabel_;
    std::optional<quint64> approvalId_;
    QString approvalTool_;
    QString approvalSummary_;
    QString approvalRisk_;

    // Header
    QToolButton *backButton_{nullptr};
    NexaCoreWidget *phaseCore_{nullptr};
    QLabel *phaseLabel_{nullptr};
    QPushButton *targetButton_{nullptr};
    QToolButton *setupButton_{nullptr};
    QPushButton *exitButton_{nullptr};

    // Live screen / camera stage
    QFrame *previewFrame_{nullptr};
    detail::LivePreviewCanvas *previewCanvas_{nullptr};

    // Control pills
    QFrame *modePill_{nullptr};
    QPushButton *actButton_{nullptr};
    QPushButton *guideButton_{nullptr};
    QPushButton *engineButton_{nullptr};
    QPushButton *cameraButton_{nullptr};
    QToolButton *previewToggle_{nullptr};
    QToolButton *muteButton_{nullptr};

    // Contextual strips
    QFrame *tickerStrip_{nullptr};
    QLabel *tickerLabel_{nullptr};

    QFrame *approvalStrip_{nullptr};
    QLabel *approvalTitle_{nullptr};
    QLabel *approvalDetail_{nullptr};
    QPushButton *approveButton_{nullptr};
    QPushButton *denyButton_{nullptr};

    QFrame *pausedStrip_{nullptr};
    QLabel *pausedLabel_{nullptr};
    QPushButton *resumeButton_{nullptr};
    QPushButton *pausedStopButton_{nullptr};

    QPushButton *doItButton_{nullptr};

    // Input & voice dock
    QLineEdit *steerInput_{nullptr};
    QToolButton *steerSend_{nullptr};
    NexaCoreButton *talkButton_{nullptr};
    QLabel *talkHint_{nullptr};
    QPushButton *stopButton_{nullptr};
};

} // namespace nexa
