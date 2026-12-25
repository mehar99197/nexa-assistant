#pragma once

#include "core/Result.h"
#include "core/ai/ILiveSession.h"

#include <QByteArray>
#include <QByteArrayView>
#include <QJsonObject>
#include <QList>
#include <QNetworkRequest>
#include <QString>
#include <QUrl>

namespace nexa {

// One decoded event from an OpenAI Realtime API WebSocket server frame.
struct OpenAiRealtimeEvent {
    enum class Kind {
        SessionReady,
        ResponseCreated,
        ModelAudio,
        OutputTranscript,
        InputTranscript,
        ToolCall,
        Interrupted,
        TurnComplete,
        RecoverableError,
        Unknown,
    };

    Kind kind{Kind::Unknown};
    QByteArray audioPcm24k;         // Kind::ModelAudio (24 kHz 16-bit mono PCM)
    QString text;                   // Kind::OutputTranscript, InputTranscript, RecoverableError
    QString errorCode;              // Kind::RecoverableError (OpenAI error.code)
    LiveToolCall toolCall;          // Kind::ToolCall

    bool operator==(const OpenAiRealtimeEvent &) const = default;
};

// Pure wire-format codec (Adapter / Serializer) for OpenAI's Realtime API over WebSocket
// (wss://api.openai.com/v1/realtime?model=...). Zero network I/O; safe to unit test in isolation.
class OpenAiRealtimeProtocol {
public:
    static constexpr int kInputSampleRateHz = 16'000;
    static constexpr int kRealtimeSampleRateHz = 24'000;

    // Tiny carry state for click-free streaming 16 kHz -> 24 kHz PCM16 upsampling across arbitrary
    // chunk sizes (including odd-sample microphone buffers).
    struct ResamplerState {
        bool hasCarry{false};
        qint16 carrySample{0};
        void reset() {
            hasCarry = false;
            carrySample = 0;
        }
    };

    static QString defaultModel();
    static QString defaultVoice();

    // Builds wss://api.openai.com/v1/realtime?model=<model>. API keys are NEVER placed in the URL.
    static QUrl defaultEndpointUrl(const QString &model = {});

    // Builds the WebSocket upgrade request with Authorization: Bearer <key> and OpenAI-Beta: realtime=v1.
    static QNetworkRequest buildConnectRequest(const LiveSessionConfig &config);

    // Log-safe endpoint representation masking userinfo and sensitive query parameters.
    static QString redactedEndpoint(const QUrl &url);

    // Scrubs `apiKey` (raw and percent-encoded), OpenAI sk-* key patterns, and sensitive query params.
    static QString redactSecrets(QString text, const QString &apiKey = {});

    // True when a server error indicates the chosen Realtime model does not accept input_image items.
    static bool isImageUnsupportedError(const QString &code, const QString &message);

    // Fast integer 2:3 linear upsampler converting 16 kHz mono Int16 PCM -> 24 kHz mono Int16 PCM
    // with symmetric rounding and zero floating-point division in the inner loop.
    static QByteArray resamplePcm16kTo24k(QByteArrayView pcm16kMono);
    static QByteArray resamplePcm16kTo24k(QByteArrayView pcm16kMono, ResamplerState &state);

    // Outbound client -> server messages.
    static QJsonObject buildSessionUpdateMessage(const LiveSessionConfig &config);
    static QJsonObject buildAudioAppendMessage(const QByteArray &pcm24kMono);
    static QJsonObject buildUserTextItemMessage(const QString &text);
    static QJsonObject buildImageFrameItemMessage(const QByteArray &jpegBytes,
                                                  const QString &mimeType = QStringLiteral("image/jpeg"),
                                                  const QString &itemId = {});
    static QJsonObject buildItemDeleteMessage(const QString &itemId);
    static QJsonObject buildToolOutputItemMessage(const QString &callId, const QString &resultText, bool ok = true);
    static QJsonObject buildResponseCreateMessage();
    static QJsonObject buildResponseCancelMessage();
    static QJsonObject buildClearAudioBufferMessage();
    static QByteArray serializeMessage(const QJsonObject &message);

    // Inbound server -> client decoder.
    static Result<OpenAiRealtimeEvent> parseServerMessage(const QByteArray &rawJson);
};

} // namespace nexa
