#pragma once

#include "core/ai/ILiveSession.h"
#include "core/live/LiveSessionState.h"

#include <QElapsedTimer>
#include <QImage>
#include <QObject>
#include <QString>
#include <QTimer>

#include <atomic>
#include <functional>
#include <memory>

class QCamera;
class QMediaCaptureSession;
class QVideoFrame;
class QVideoSink;

namespace nexa {

class AccountManager;
class IPhoneDeviceController;
class LiveAudioPlayer;
class Recorder;

enum class DirectLiveEngine { NexaAi, GeminiLive };

// On-device Direct Nexa Live controller for Android (and desktop phone preview).
// Supports two standalone engines:
//   - DirectLiveEngine::NexaAi: Nexa's managed AI relay (/api/assistant/v1) using the user's
//     verified Pro/Team Ed25519 licence token — zero third-party API keys needed (fail-closed).
//   - DirectLiveEngine::GeminiLive: direct Gemini Live WebSocket using the user's Gemini API key.
// Both share 16 kHz phone mic capture, 24 kHz LiveAudioPlayer output, optional 1 fps camera
// vision, and bilingual EN/Urdu LiveVoiceControl.
class PhoneLiveController : public QObject {
    Q_OBJECT
public:
    PhoneLiveController(Recorder *recorder, AccountManager *account = nullptr, QObject *parent = nullptr);
    ~PhoneLiveController() override;

    // Optional session factory overrides for deterministic unit testing.
    void setSessionFactory(std::function<std::unique_ptr<ILiveSession>()> factory);
    void setNexaAiSessionFactory(std::function<std::unique_ptr<ILiveSession>()> factory);
    // Optional Android device controller: enables Android device tools inside Nexa AI Live,
    // Android native TTS fallback, and automatic pause/resume of background NexaWakeService mic.
    void setDeviceController(IPhoneDeviceController *device);

    bool isActive() const { return state_.isActive(); }
    LivePhase phase() const { return state_.phase(); }
    DirectLiveEngine activeEngine() const { return activeEngine_; }
    QString engineKey() const;
    QString engineLabel() const;
    bool hasProEntitlement() const;
    bool isNexaAiReady() const;

    bool isMicMuted() const { return state_.isMicMuted(); }
    bool isMicHeld() const { return liveMicHeld_; }
    bool isPaused() const { return state_.phase() == LivePhase::PausedByUser; }
    bool isCameraEnabled() const { return cameraEnabled_; }
    bool isCapturingSpeech() const;
    QString pauseReason() const { return state_.pauseReason(); }
    QString ticker() const { return ticker_; }
    QString voiceName() const { return voiceName_; }

    // Start Direct Phone Live via Nexa AI (strictly requires verified Pro/Team `nexaAi` entitlement).
    void startNexaAi(const QString &model, const QString &voice);
    // Start Direct Phone Live via Gemini Live (requires user's Gemini API key).
    void start(const QString &apiKey, const QString &model, const QString &voice);
    void stop();
    void setMicMuted(bool muted);
    void setCameraEnabled(bool enabled);
    void toggleCamera();
    void pause(const QString &reason = {});
    void resume();
    void interrupt();
    void flushSpeech();
    void submitText(const QString &text);

signals:
    void stateChanged();
    void framePreviewReady(const QImage &frame);
    void levelChanged(double level);
    void errorOccurred(const QString &message);

private:
    void launchNexaAiSession();
    void teardownSession(const QString &preservedErrorTicker = {});
    void wireSessionSignals(ILiveSession *sess);
    void onAccountEntitlementUpdated();
    void onAccountValidationSettled();
    void startMic();
    void stopMic();
    void startCamera();
    void stopCamera();
    void onCameraFrame(const QVideoFrame &frame);
    void setTicker(const QString &text, bool immediate = true);
    void setPhase(LivePhase phase);

    Recorder *recorder_{nullptr};
    AccountManager *account_{nullptr};
    IPhoneDeviceController *device_{nullptr};
    bool liveMicHeld_{false};
    bool liveTtsSpeaking_{false};
    std::unique_ptr<LiveAudioPlayer> audioPlayer_;
    std::function<std::unique_ptr<ILiveSession>()> sessionFactory_;
    std::function<std::unique_ptr<ILiveSession>()> nexaAiSessionFactory_;
    std::unique_ptr<ILiveSession> session_;
    LiveSessionState state_;
    DirectLiveEngine activeEngine_{DirectLiveEngine::GeminiLive};

    std::unique_ptr<QMediaCaptureSession> captureSession_;
    std::unique_ptr<QCamera> camera_;
    std::unique_ptr<QVideoSink> videoSink_;
    QElapsedTimer lastFrameClock_;
    std::shared_ptr<std::atomic<bool>> frameEncodeInFlight_{std::make_shared<std::atomic<bool>>(false)};
    QTimer tickerTimer_;
    QTimer tokenWaitTimer_;
    bool tickerDirty_{false};
    bool waitingForToken_{false};

    QString pendingNexaModel_;
    QString pendingNexaVoice_;
    QString pendingSubmitText_;
    QString voiceName_{QStringLiteral("Aoede")};
    QString ticker_;
    QString transcript_;
    bool cameraEnabled_{false};
    bool tearingDown_{false};
};

} // namespace nexa
