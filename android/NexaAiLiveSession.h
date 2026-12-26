#pragma once

#include "core/ai/ChatRequest.h"
#include "core/ai/ILiveSession.h"
#include "core/audit/AuditLog.h"
#include "core/net/HttpClient.h"
#include "core/policy/PolicyEngine.h"
#include "core/tools/ToolExecutor.h"
#include "core/tools/ToolRegistry.h"
#include "voice/Wav.h"
#include "voice/tts/SentenceChunker.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QList>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <memory>
#include <optional>

namespace nexa {

class AccountManager;
class ChatStream;
class CloudRecognizer;
class CloudSynthesizer;
class IPhoneDeviceController;
class OpenAiProvider;

// On-device Nexa Live session backed by Nexa's managed AI relay (/api/assistant/v1) using the
// user's signed Ed25519 licence token — zero third-party API keys needed (Strategy implementing
// ILiveSession). Strictly fail-closed: every connect and every STT/chat/TTS request re-verifies
// AccountManager::verifiedFeatures().nexaAi (Pro / Team entitlement) and reacts immediately to
// mid-session revocations or downgrades.
class NexaAiLiveSession : public ILiveSession {
    Q_OBJECT
public:
    explicit NexaAiLiveSession(AccountManager *account, QObject *parent = nullptr);
    ~NexaAiLiveSession() override;

    void connectSession(const LiveSessionConfig &config) override;
    void disconnectSession() override;
    LiveSessionStatus status() const override { return status_; }
    QString providerName() const override { return QStringLiteral("Nexa AI"); }

    void sendAudioPcm16k(const QByteArray &pcm16kMono) override;
    void sendVideoFrameJpeg(const QByteArray &jpegBytes) override;
    void clearScreenContext() override;
    void sendUserText(const QString &text, bool endOfTurn = true) override;
    void sendToolResponse(const QString &callId, const QString &toolName,
                          const QString &resultText, bool ok = true,
                          const std::optional<ImageAttachment> &image = std::nullopt) override;
    void interrupt() override;

    // Optional Android device controller: enables instant Android fast-path commands, agentic
    // Android device-control tools inside Live Mode, and native Android TTS fallback when cloud TTS is 404.
    void setDeviceController(IPhoneDeviceController *device);

    // Echo guard: while PhoneLiveController is playing TTS out of the phone speaker, ignore raw
    // microphone frames so Nexa does not transcribe its own voice.
    void setPlaybackActive(bool active);
    // True while VAD is actively capturing a user utterance.
    [[nodiscard]] bool isCapturingSpeech() const { return vadInSpeech_; }
    // Flush any buffered spoken utterance immediately (e.g. when the user taps Talk to finish).
    void flushSpeech();

    // Strictly fail-closed Pro/Team entitlement check.
    [[nodiscard]] bool isEntitled(QString *reasonOut = nullptr) const;
    [[nodiscard]] bool isTtsDisabled() const { return ttsDisabledForSession_; }
    [[nodiscard]] bool isSttDisabled() const { return sttDisabledForSession_; }
    [[nodiscard]] bool isModelBlind() const { return modelBlind_; }

    // Pure resampler converting decoded TTS PCM to 24 kHz mono Int16 for ILiveSession::audioDeltaPcm24k.
    [[nodiscard]] static QByteArray resampleTo24kMono(const PcmAudio &audio);

signals:
    void statusNotice(const QString &message);

private:
    struct PendingAuthRetry {
        QString userText;
        bool includeCameraFrame{false};
        bool retriedWithoutImage{false};
        bool isToolContinuation{false};
        QString originalError;
    };

    void setStatus(LiveSessionStatus next);
    void failSession(ErrorCode code, const QString &message);
    void checkLiveEntitlement();
    void onAccountRefreshSettled();
    void resetVad();
    void cancelTurnWork();
    void transcribeUtterance(const QByteArray &pcm16k);
    void dispatchChat(const QString &userText, bool includeCameraFrame, bool retriedWithoutImage,
                      bool retriedAfterAuthRefresh = false, bool isToolContinuation = false);
    void runLiveToolCalls(QList<ToolCall> calls, quint64 sGen, quint64 tGen);
    void pumpTts();

    AccountManager *account_{nullptr};
    IPhoneDeviceController *device_{nullptr};
    AuditLog audit_;
    PolicyEngine policy_{PolicyMode::Autonomous};
    std::unique_ptr<ToolRegistry> deviceTools_;
    std::unique_ptr<ToolExecutor> deviceExecutor_;
    int liveToolStep_{0};
    bool liveToolsRunning_{false};
    QList<ImageAttachment> pendingToolImages_;
    // Heap-allocated and deferred-deleted after pending SseChatStream/QNetworkReply deleteLater()
    // events so QNetworkAccessManager never dies while a reparented QNetworkReply is still queued.
    HttpClient *http_{nullptr};
    LiveSessionConfig config_;
    LiveSessionStatus status_{LiveSessionStatus::Disconnected};

    quint64 sessionGen_{0};
    quint64 turnGen_{0};
    bool playbackActive_{false};
    QElapsedTimer playbackStoppedClock_;
    bool sttInFlight_{false};
    bool ttsInFlight_{false};
    bool sttDisabledForSession_{false};
    bool ttsDisabledForSession_{false};
    bool modelBlind_{false};
    bool pendingBlind_{false};
    bool tearingDown_{false};

    std::optional<PendingAuthRetry> pendingAuthRetry_;
    QTimer authRetryTimer_;

    QList<ChatMessage> history_;
    QString currentReply_;
    QByteArray latestFrameJpeg_;
    QElapsedTimer latestFrameClock_;

    // Lightweight energy VAD state over 16 kHz mono Int16 mic PCM.
    QByteArray vadPreRoll_;
    QByteArray vadUtterance_;
    bool vadInSpeech_{false};
    qint64 vadSpeechMs_{0};
    qint64 vadSilenceMs_{0};

    SentenceChunker chunker_{true};
    QStringList ttsQueue_;

    std::unique_ptr<OpenAiProvider> provider_;
    std::shared_ptr<ChatStream> chatStream_;
    std::unique_ptr<CloudRecognizer> recognizer_;
    std::unique_ptr<CloudSynthesizer> synthesizer_;
};

} // namespace nexa
