#pragma once

#include "core/Result.h"
#include "core/agent/Agent.h"
#include "core/agent/Conversation.h"
#include "core/audit/AuditLog.h"
#include "core/net/HttpClient.h"
#include "core/policy/PolicyEngine.h"
#include "core/tools/ToolExecutor.h"
#include "core/tools/ToolRegistry.h"
#include "voice/tts/SentenceChunker.h"

#include <QByteArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <memory>
#include <optional>

namespace nexa {

class AccountManager;
class CloudSynthesizer;
class IPhoneDeviceController;
class LiveAudioPlayer;
class OpenAiProvider;

// Standalone Pro-only Nexa AI on-device Android Agentic Assistant Engine.
// Works completely without a paired PC and without any third-party API keys (zero Gemini/OpenAI key):
//   - Strictly fail-closed on AccountManager::verifiedFeatures().nexaAi (Pro / Team only).
//   - Instant (< 20 ms) zero-AI fast path for bilingual EN / Roman-Urdu Android commands.
//   - Full multi-step agentic tool loop (Agent + Conversation + ToolRegistry + ToolExecutor +
//     PolicyEngine + OpenAiProvider -> AccountManager::nexaAiBaseUrl()) equipped with all 19
//     Android device-control tools, single HTTP 401 refresh-and-retry, and strict HTTP 403 fail-closed.
//   - Spoken replies via Nexa AI CloudSynthesizer with seamless automatic fallback to Android
//     native TextToSpeech (IPhoneDeviceController::speak) whenever cloud TTS is unavailable.
class PhoneAssistantEngine : public QObject {
    Q_OBJECT
public:
    PhoneAssistantEngine(AccountManager *account, IPhoneDeviceController *device, QObject *parent = nullptr);
    ~PhoneAssistantEngine() override;

    void setModel(const QString &model);
    void setVoice(const QString &voice);
    void setSpeakReplies(bool enabled) { speakReplies_ = enabled; }
    void setLocalAudioOutputEnabled(bool enabled) { localAudioOutput_ = enabled; }

    [[nodiscard]] bool hasProEntitlement(QString *reasonOut = nullptr) const;
    [[nodiscard]] bool isEntitled(QString *reasonOut = nullptr) const;
    [[nodiscard]] bool isBusy() const { return agent_.isRunning() || pendingAuthRetry_.has_value() || fastPathInFlight_; }
    [[nodiscard]] bool isTtsDisabled() const { return ttsDisabledForSession_; }
    [[nodiscard]] QString lastReply() const { return lastReply_; }

    // Runs a user command (with or without leading "Hey Nexa") either from foreground or background.
    void handleCommand(const QString &rawCommand, bool fromBackground = false);
    void cancel();
    void resetConversation();
    void stopSpeaking();

signals:
    void commandAccepted(const QString &command, bool fromBackground);
    void statusNotice(const QString &message);
    void toolStarted(const QString &tool, const QJsonObject &arguments);
    void toolFinished(const QString &tool, bool ok, const QString &summary);
    void replyDelta(const QString &delta);
    void replyFinished(const QString &fullReply, bool fastPath);
    void audioDeltaPcm24k(const QByteArray &pcm24k);
    void spokeViaNativeTts(const QString &text);
    void failed(const nexa::Error &error);

private:
    struct PendingAuthRetry {
        QString command;
        bool fromBackground{false};
        QString originalError;
    };

    void checkLiveEntitlement();
    void onAccountRefreshSettled();
    void dispatchAgentTurn(const QString &command, bool fromBackground, bool retriedAfterAuthRefresh);
    void dispatchOrRefreshForAgent(const QString &command, bool fromBackground);
    void setCloudTtsSpeaking(bool speaking);
    void cancelTurnWork(bool stopAudio);
    void enqueueSpokenText(const QString &text);
    void pumpTts();
    void speakNativeFallback(const QString &text);
    void failAuthClosed(const QString &message);

    AccountManager *account_{nullptr};
    IPhoneDeviceController *device_{nullptr};
    HttpClient *http_{nullptr};
    AuditLog audit_;
    PolicyEngine policy_{PolicyMode::Autonomous};
    ToolRegistry registry_;
    ToolExecutor executor_;
    Conversation conversation_;
    Agent agent_;

    std::unique_ptr<OpenAiProvider> provider_;
    std::unique_ptr<CloudSynthesizer> synthesizer_;
    std::unique_ptr<LiveAudioPlayer> audioPlayer_;

    QString model_{QStringLiteral("nexa-fast")};
    QString voice_{QStringLiteral("troy")};
    bool speakReplies_{true};
    bool localAudioOutput_{true};
    bool ttsInFlight_{false};
    bool ttsDisabledForSession_{false};
    bool cloudTtsSpeaking_{false};
    bool fastPathInFlight_{false};
    bool tearingDown_{false};

    quint64 turnGen_{0};
    QList<ChatMessage> preTurnMessages_;
    QString activeCommand_;
    bool activeFromBackground_{false};
    bool activeRetriedAfterAuth_{false};
    QString currentReply_;
    QString lastReply_;
    SentenceChunker chunker_{true};
    QStringList ttsQueue_;

    std::optional<PendingAuthRetry> pendingAuthRetry_;
    QTimer authRetryTimer_;
};

} // namespace nexa
