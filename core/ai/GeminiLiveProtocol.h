#pragma once

#include "core/Result.h"
#include "core/ai/ILiveSession.h"

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QNetworkRequest>
#include <QString>
#include <QStringList>
#include <QUrl>

namespace nexa {

// One decoded event from a Gemini Live API (BidiGenerateContent) server frame.
struct GeminiLiveEvent {
    enum class Kind {
        SetupComplete,
        ModelAudio,
        ModelText,
        InputTranscript,
        OutputTranscript,
        ToolCall,
        ToolCallCancellation,
        Interrupted,
        TurnComplete,
        GoAway,
        Unknown,
    };

    Kind kind{Kind::Unknown};
    QByteArray audioPcm24k;         // Kind::ModelAudio (24 kHz 16-bit mono PCM)
    QString text;                   // Kind::ModelText, InputTranscript, OutputTranscript
    QList<LiveToolCall> toolCalls;  // Kind::ToolCall
    QStringList cancelledIds;       // Kind::ToolCallCancellation
    QString timeLeft;               // Kind::GoAway (duration string, e.g. "30s")

    bool operator==(const GeminiLiveEvent &) const = default;
};

// Pure wire-format codec (Adapter / Serializer) for Google's Gemini Live API
// (v1beta.GenerativeService.BidiGenerateContent over WebSocket).
// Zero network I/O; safe to unit test in isolation.
class GeminiLiveProtocol {
public:
    static constexpr int kInputSampleRateHz = 16'000;
    static constexpr int kOutputSampleRateHz = 24'000;

    static QString defaultModel();

    // Builds wss://generativelanguage.googleapis.com/ws/google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent
    // with optional ?key=<apiKey>. NEVER log the returned URL directly; pass through redactedEndpoint().
    static QUrl defaultEndpointUrl(const QString &apiKey = {});

    // Builds the WebSocket upgrade QNetworkRequest: passes the API key in the x-goog-api-key header
    // rather than the URL whenever using the default endpoint so keys never appear in socket error URLs.
    static QNetworkRequest buildConnectRequest(const LiveSessionConfig &config);

    // Returns a log-safe string representation of `url` with userinfo and sensitive query keys masked.
    static QString redactedEndpoint(const QUrl &url);

    // Scrubs `apiKey` (raw and percent-encoded) plus query-parameter keys/tokens from any error or log text.
    static QString redactSecrets(QString text, const QString &apiKey = {});

    // Reduces a JSON Schema object to the OpenAPI subset Gemini accepts; empty for argument-free objects.
    static QJsonObject sanitizeSchema(const QJsonObject &jsonSchema);

    // Outbound client → server messages.
    static QJsonObject buildSetupMessage(const LiveSessionConfig &config);
    static QJsonObject buildAudioChunkMessage(const QByteArray &pcm16kMono,
                                              int sampleRate = kInputSampleRateHz);
    static QJsonObject buildMediaChunkMessage(const QString &mimeType, const QByteArray &data);
    static QJsonObject buildVideoFrameMessage(const QByteArray &jpegBytes,
                                              const QString &mimeType = QStringLiteral("image/jpeg"));
    static QJsonObject buildUserTextMessage(const QString &text, bool endOfTurn = true);
    static QJsonObject buildToolResponseMessage(const QString &callId, const QString &toolName,
                                                const QString &resultText, bool ok = true);
    static QJsonObject buildInterruptMessage();
    static QByteArray serializeMessage(const QJsonObject &message);

    // Inbound server → client decoders.
    // parseServerEvents() preserves every event when a single serverContent frame carries multiple
    // facets (e.g. audio + outputTranscription + turnComplete); parseServerMessage() returns the first.
    static Result<QList<GeminiLiveEvent>> parseServerEvents(const QByteArray &rawJson);
    static Result<GeminiLiveEvent> parseServerMessage(const QByteArray &rawJson);
};

} // namespace nexa
