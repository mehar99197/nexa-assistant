#pragma once

#include "core/ai/ILiveSession.h"
#include "core/ai/OpenAiRealtimeProtocol.h"

#include <QAbstractSocket>
#include <QByteArray>
#include <QList>
#include <QSet>
#include <QTimer>

#include <deque>
#include <memory>

class QSslError;
class QWebSocket;

namespace nexa {

// Concrete Strategy implementing ILiveSession over QWebSocket for OpenAI's Realtime API
// (wss://api.openai.com/v1/realtime). Resamples 16 kHz mic PCM -> 24 kHz PCM16, streams adaptive
// screen frames with backlog drop, routes native 24 kHz audio + transcripts + function calls, and
// strictly redacts API keys across all logs and error signals.
class OpenAiRealtimeSession : public ILiveSession {
    Q_OBJECT
public:
    static constexpr int kDefaultSetupTimeoutMs = 15'000;
    static constexpr qint64 kDefaultMaxVideoBacklogBytes = 64 * 1024;
    static constexpr qsizetype kMaxPreReadyAudioBytes = 32'000;
    static constexpr qsizetype kMaxPreReadyTexts = 16;

    explicit OpenAiRealtimeSession(QObject *parent = nullptr);
    ~OpenAiRealtimeSession() override;

    void connectSession(const LiveSessionConfig &config) override;
    void disconnectSession() override;
    LiveSessionStatus status() const override { return status_; }
    QString providerName() const override { return QStringLiteral("OpenAI Realtime"); }

    void sendAudioPcm16k(const QByteArray &pcm16kMono) override;
    void sendVideoFrameJpeg(const QByteArray &jpegBytes) override;
    void clearScreenContext() override;
    void sendUserText(const QString &text, bool endOfTurn = true) override;
    void sendToolResponse(const QString &callId, const QString &toolName,
                          const QString &resultText, bool ok = true,
                          const std::optional<ImageAttachment> &image = std::nullopt) override;
    void interrupt() override;

    void setSetupTimeoutMs(int timeoutMs);
    void setMaxVideoBacklogBytes(qint64 bytes);
    quint64 droppedVideoFrames() const { return droppedVideoFrames_; }
    bool imageInputSupported() const { return imageInputSupported_; }

private:
    struct PendingText {
        QString text;
        bool endOfTurn{true};
    };

    void setStatus(LiveSessionStatus status);
    void tearDownSocket();
    void clearPendingQueues();
    void sendJson(const QJsonObject &message);
    void sendImageFrame(const QByteArray &jpegBytes, const QString &mimeType = QStringLiteral("image/jpeg"));
    void flushPendingQueues();
    void flushPendingVideoFrame();
    void failSession(ErrorCode code, const QString &rawMessage);

    void onSocketConnected();
    void onSocketDisconnected();
    void onTextMessage(const QString &message);
    void onBinaryMessage(const QByteArray &message);
    void handleServerPayload(const QByteArray &payload);
    void onSocketError(QAbstractSocket::SocketError error);
    void onSslErrors(const QList<QSslError> &errors);
    void onBytesWritten(qint64 bytes);
    void onSetupTimeout();

    LiveSessionConfig config_;
    QString redactedEndpoint_;
    std::unique_ptr<QWebSocket> socket_;
    QTimer setupTimer_;
    LiveSessionStatus status_{LiveSessionStatus::Disconnected};
    int setupTimeoutMs_{kDefaultSetupTimeoutMs};
    qint64 maxVideoBacklogBytes_{kDefaultMaxVideoBacklogBytes};
    quint64 droppedVideoFrames_{0};

    std::deque<QByteArray> pendingAudio_;
    qsizetype pendingAudioBytes_{0};
    std::deque<PendingText> pendingText_;
    QByteArray pendingVideoFrame_;
    QSet<QString> pendingToolCallIds_;
    OpenAiRealtimeProtocol::ResamplerState audioResampler_;
    QString lastScreenItemId_;
    quint64 screenItemSeq_{0};

    bool closingIntentional_{false};
    bool failedEmitted_{false};
    bool sessionUpdateSent_{false};
    bool responseActive_{false};
    bool imageInputSupported_{true};
    int socketCallbackDepth_{0};
};

} // namespace nexa
