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

class LiveAudioPlayer;
class Recorder;

// On-device Direct Nexa Live controller for Android (and desktop phone preview).
// Uses the exact same GeminiLiveSession + LiveAudioPlayer + LiveSessionState + LiveVoiceControl
// modules as Linux/Windows Nexa Live, streaming live 16 kHz phone mic PCM and optional 1 fps phone
// camera JPEG frames directly over WebSockets when the user wants standalone mobile Live Mode.
class PhoneLiveController : public QObject {
    Q_OBJECT
public:
    PhoneLiveController(Recorder *recorder, QObject *parent = nullptr);
    ~PhoneLiveController() override;

    // Optional session factory override for deterministic unit testing.
    void setSessionFactory(std::function<std::unique_ptr<ILiveSession>()> factory);

    bool isActive() const { return state_.isActive(); }
    LivePhase phase() const { return state_.phase(); }
    bool isMicMuted() const { return state_.isMicMuted(); }
    bool isPaused() const { return state_.phase() == LivePhase::PausedByUser; }
    bool isCameraEnabled() const { return cameraEnabled_; }
    QString pauseReason() const { return state_.pauseReason(); }
    QString ticker() const { return ticker_; }
    QString voiceName() const { return voiceName_; }

    void start(const QString &apiKey, const QString &model, const QString &voice);
    void stop();
    void setMicMuted(bool muted);
    void setCameraEnabled(bool enabled);
    void toggleCamera();
    void pause(const QString &reason = {});
    void resume();
    void interrupt();
    void submitText(const QString &text);

signals:
    void stateChanged();
    void framePreviewReady(const QImage &frame);
    void levelChanged(double level);
    void errorOccurred(const QString &message);

private:
    void startMic();
    void stopMic();
    void startCamera();
    void stopCamera();
    void onCameraFrame(const QVideoFrame &frame);
    void setTicker(const QString &text, bool immediate = true);
    void setPhase(LivePhase phase);

    Recorder *recorder_{nullptr};
    std::unique_ptr<LiveAudioPlayer> audioPlayer_;
    std::function<std::unique_ptr<ILiveSession>()> sessionFactory_;
    std::unique_ptr<ILiveSession> session_;
    LiveSessionState state_;

    std::unique_ptr<QMediaCaptureSession> captureSession_;
    std::unique_ptr<QCamera> camera_;
    std::unique_ptr<QVideoSink> videoSink_;
    QElapsedTimer lastFrameClock_;
    std::shared_ptr<std::atomic<bool>> frameEncodeInFlight_{std::make_shared<std::atomic<bool>>(false)};
    QTimer tickerTimer_;
    bool tickerDirty_{false};

    QString voiceName_{QStringLiteral("Aoede")};
    QString ticker_;
    QString transcript_;
    bool cameraEnabled_{false};
    bool tearingDown_{false};
};

} // namespace nexa
