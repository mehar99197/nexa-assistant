#pragma once

#include "core/Result.h"
#include "core/ai/ChatRequest.h"
#include "core/tools/ToolSpec.h"

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

#include <optional>

namespace nexa {

enum class LiveSessionStatus { Disconnected, Connecting, Ready, Closing, Error };

struct LiveSessionConfig {
    QString apiKey;                 // NEVER logged or exposed in error strings
    QString endpointUrl;            // optional override (for tests/proxies)
    QString model;                  // e.g. gemini-2.5-flash-native-audio-preview-12-2025
    QString voiceName;              // e.g. Aoede
    QString systemInstruction;
    QList<ToolSpec> tools;
    bool requestAudioOutput{true};  // false when using Nexa's own ZipVoice/Piper TTS
    bool lowLatencyVad{true};       // snappy server VAD + immediate barge-in interruption
};

struct LiveToolCall {
    QString id;
    QString name;
    QJsonObject arguments;

    bool operator==(const LiveToolCall &) const = default;
};

// Strategy interface for a bidirectional, real-time multimodal live session (16 kHz PCM audio in,
// JPEG screen frames in, user text/tool results in, 24 kHz PCM audio + transcripts + tool calls out).
// Provider-agnostic so Gemini Live API and future engines (e.g. OpenAI Realtime API) share one contract.
class ILiveSession : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    ~ILiveSession() override = default;

    virtual void connectSession(const LiveSessionConfig &config) = 0;
    virtual void disconnectSession() = 0;
    virtual LiveSessionStatus status() const = 0;
    virtual QString providerName() const = 0;

    virtual void sendAudioPcm16k(const QByteArray &pcm16kMono) = 0;
    virtual void sendVideoFrameJpeg(const QByteArray &jpegBytes) = 0;
    // Clears any queued video frames and, for providers that keep screen frames in server-side
    // conversation history (e.g. OpenAI Realtime), evicts the active screen item immediately.
    virtual void clearScreenContext() {}
    virtual void sendUserText(const QString &text, bool endOfTurn = true) = 0;
    virtual void sendToolResponse(const QString &callId, const QString &toolName,
                                  const QString &resultText, bool ok = true,
                                  const std::optional<ImageAttachment> &image = std::nullopt) = 0;
    virtual void interrupt() = 0;

signals:
    void statusChanged(nexa::LiveSessionStatus status);
    void connected();
    void disconnected();
    void audioDeltaPcm24k(const QByteArray &pcm24kMono);
    void outputTranscriptDelta(const QString &text);
    void inputTranscriptReceived(const QString &text);
    void toolCallRequested(const nexa::LiveToolCall &call);
    void toolCallCancelled(const QStringList &callIds);
    void turnComplete();
    void interrupted();
    void goAwayReceived(const QString &timeLeft);
    void failed(const nexa::Error &error);
};

} // namespace nexa
