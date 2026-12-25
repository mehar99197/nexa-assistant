#pragma once

#include "core/ai/ILiveSession.h"

#include <QAbstractSocket>
#include <QByteArray>
#include <QList>
#include <QTimer>

#include <deque>
#include <memory>

class QSslError;
class QWebSocket;

namespace nexa {

// Concrete Strategy implementing ILiveSession over QWebSocket for Google's Gemini Live API
// (BidiGenerateContent, v1beta). Handles asynchronous setup handshake, pre-ready buffering,
// adaptive video frame backpressure, binary & text server frames, clean disconnect, and
// strict API-key redaction across all logs and error signals.
class GeminiLiveSession : public ILiveSession {
    Q_OBJECT
public:
    static constexpr int kDefaultSetupTimeoutMs = 15'000;
    static constexpr qint64 kDefaultMaxVideoBacklogBytes = 64 * 1024;
    static constexpr qsizetype kMaxPreReadyAudioBytes = 32'000;     // ~1 s of 16 kHz mono Int16 PCM
    static constexpr qsizetype kMaxPreReadyTexts = 16;

    explicit GeminiLiveSession(QObject *parent = nullptr);
    ~GeminiLiveSession() override;

    void connectSession(const LiveSessionConfig &config) override;
    void disconnectSession() override;
    LiveSessionStatus status() const override { return status_; }
    QString providerName() const override { return QStringLiteral("Gemini Live"); }

    void sendAudioPcm16k(const QByteArray &pcm16kMono) override;
    void sendVideoFrameJpeg(const QByteArray &jpegBytes) override;
    void clearScreenContext() override;
    void sendUserText(const QString &text, bool endOfTurn = true) override;
    void sendToolResponse(const QString &callId, const QString &toolName,
                          const QString &resultText, bool ok = true,
                          const std::optional<ImageAttachment> &image = std::nullopt) override;
    void interrupt() override;

    // Tuning & diagnostics (useful for adaptive streaming control and unit tests).
    void setSetupTimeoutMs(int timeoutMs);
    void setMaxVideoBacklogBytes(qint64 bytes);
    quint64 droppedVideoFrames() const { return droppedVideoFrames_; }

private:
    struct PendingText {
        QString text;
        bool endOfTurn{true};
    };

    void setStatus(LiveSessionStatus status);
    void tearDownSocket();
    void clearPendingQueues();
    void sendJson(const QJsonObject &message);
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

    bool closingIntentional_{false};
    bool failedEmitted_{false};
    bool localInterruptPending_{false};
    int socketCallbackDepth_{0};
};

} // namespace nexa
