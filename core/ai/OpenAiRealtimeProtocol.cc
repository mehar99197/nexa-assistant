#include "core/ai/OpenAiRealtimeProtocol.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>
#include <QRegularExpression>
#include <QSet>
#include <QUrlQuery>
#include <QtEndian>

#include <algorithm>
#include <cstring>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr QLatin1StringView kDefaultRealtimeEndpoint{"wss://api.openai.com/v1/realtime"};
constexpr QLatin1StringView kDefaultRealtimeModel{"gpt-realtime"};
constexpr QLatin1StringView kDefaultRealtimeVoice{"alloy"};

bool isSensitiveQueryKey(const QString &key) {
    static const QSet<QString> sensitive{
        u"key"_s,
        u"api_key"_s,
        u"apikey"_s,
        u"token"_s,
        u"access_token"_s,
        u"auth"_s,
        u"secret"_s,
    };
    return sensitive.contains(key.toLower());
}

QJsonObject normalizeToolParameters(const QJsonObject &params) {
    if (params.isEmpty()) {
        return QJsonObject{{u"type"_s, u"object"_s}, {u"properties"_s, QJsonObject{}}};
    }
    return params;
}

int div3Round(int sum) {
    return sum >= 0 ? (sum + 1) / 3 : (sum - 1) / 3;
}

bool isNonFatalProtocolError(const QString &codeLower, const QString &msg) {
    static const QSet<QString> kRecoverableCodes{
        u"response_cancel_not_active"_s,
        u"conversation_already_has_active_response"_s,
        u"item_delete_invalid_item_id"_s,
        u"conversation_item_not_found"_s,
        u"invalid_item_id"_s,
    };
    if (kRecoverableCodes.contains(codeLower)) return true;
    if (OpenAiRealtimeProtocol::isImageUnsupportedError(codeLower, msg)) return true;
    if (msg.contains(u"no active response"_s, Qt::CaseInsensitive)
        || msg.contains(u"output_audio_buffer"_s, Qt::CaseInsensitive)
        || msg.contains(u"already has an active response"_s, Qt::CaseInsensitive)
        || msg.contains(u"error deleting item"_s, Qt::CaseInsensitive)) {
        return true;
    }
    return false;
}

ErrorCode classifyRealtimeErrorCode(const QString &codeLower, const QString &msg) {
    if (codeLower.contains(u"invalid_api_key"_s) || codeLower.contains(u"auth"_s)
        || msg.contains(u"API key"_s, Qt::CaseInsensitive) || msg.contains(u"unauthorized"_s, Qt::CaseInsensitive)) {
        return ErrorCode::Unauthorized;
    }
    return ErrorCode::Http;
}

} // namespace

QString OpenAiRealtimeProtocol::defaultModel() {
    return QString(kDefaultRealtimeModel);
}

QString OpenAiRealtimeProtocol::defaultVoice() {
    return QString(kDefaultRealtimeVoice);
}

QUrl OpenAiRealtimeProtocol::defaultEndpointUrl(const QString &model) {
    QUrl url(QString::fromLatin1(kDefaultRealtimeEndpoint));
    const QString effectiveModel = model.trimmed().isEmpty() ? defaultModel() : model.trimmed();
    QUrlQuery query;
    query.addQueryItem(u"model"_s, effectiveModel);
    url.setQuery(query);
    return url;
}

QNetworkRequest OpenAiRealtimeProtocol::buildConnectRequest(const LiveSessionConfig &config) {
    const QString customUrl = config.endpointUrl.trimmed();
    const QUrl url = customUrl.isEmpty() ? defaultEndpointUrl(config.model) : QUrl(customUrl);
    QNetworkRequest request(url);
    const QString key = config.apiKey.trimmed();
    if (!key.isEmpty()) {
        request.setRawHeader("Authorization", QByteArray("Bearer ") + key.toUtf8());
    }
    request.setRawHeader("OpenAI-Beta", "realtime=v1");
    return request;
}

QString OpenAiRealtimeProtocol::redactedEndpoint(const QUrl &url) {
    if (!url.isValid()) return u"<invalid-url>"_s;
    QUrl safe = url;
    safe.setUserInfo(QString());
    safe.setFragment(QString());
    if (safe.hasQuery()) {
        const QUrlQuery original(safe);
        QUrlQuery masked;
        for (const auto &[key, value] : original.queryItems(QUrl::FullyDecoded)) {
            masked.addQueryItem(key, isSensitiveQueryKey(key) ? u"REDACTED"_s : value);
        }
        safe.setQuery(masked);
    }
    return safe.toString(QUrl::RemoveUserInfo);
}

QString OpenAiRealtimeProtocol::redactSecrets(QString text, const QString &apiKey) {
    const QString key = apiKey.trimmed();
    if (!key.isEmpty()) {
        text.replace(key, u"[REDACTED]"_s);
        const QString encoded = QString::fromLatin1(QUrl::toPercentEncoding(key));
        if (!encoded.isEmpty() && encoded != key) {
            text.replace(encoded, u"[REDACTED]"_s);
        }
    }
    static const QRegularExpression querySecret(
        u"([?&](?:key|api_key|apikey|token|access_token|auth|secret)=)([^&\\s\"'<>]+)"_s,
        QRegularExpression::CaseInsensitiveOption);
    text.replace(querySecret, u"\\1REDACTED"_s);

    static const QRegularExpression bearerSecret(
        u"(Bearer\\s+)([A-Za-z0-9._\\-]{8,})"_s, QRegularExpression::CaseInsensitiveOption);
    text.replace(bearerSecret, u"\\1[REDACTED]"_s);

    static const QRegularExpression openAiKeyPattern(u"\\bsk-(?:proj-|live-|svcacct-)?[A-Za-z0-9_\\-]{10,}"_s);
    text.replace(openAiKeyPattern, u"[REDACTED]"_s);
    return text;
}

bool OpenAiRealtimeProtocol::isImageUnsupportedError(const QString &code, const QString &message) {
    const QString c = code.trimmed().toLower();
    const QString m = message.trimmed().toLower();
    if (m.contains(u"input_image"_s) || m.contains(u"image_url"_s)) return true;
    if ((c.contains(u"invalid_value"_s) || c.contains(u"unsupported"_s) || c.contains(u"invalid_request"_s))
        && m.contains(u"image"_s)) {
        return true;
    }
    return false;
}

QByteArray OpenAiRealtimeProtocol::resamplePcm16kTo24k(QByteArrayView pcm16kMono) {
    const qsizetype inSamples = pcm16kMono.size() / 2;
    if (inSamples <= 0) return {};

    // Exact 2:3 ratio (16 kHz -> 24 kHz): for each pair (s0, s1) with next sample s2:
    //   out[0] = s0
    //   out[1] = round((s0 + 2*s1) / 3)      (at t = 2/3)
    //   out[2] = round((2*s1 + s2) / 3)      (at t = 4/3)
    const qsizetype outSamples = (inSamples * 3) / 2 + ((inSamples % 2) != 0 ? 1 : 0);
    QByteArray out(outSamples * 2, Qt::Uninitialized);
    const char *src = pcm16kMono.data();
    char *dst = out.data();

    const auto readSample = [src, inSamples](qsizetype idx) -> int {
        const qsizetype clamped = std::clamp<qsizetype>(idx, 0, inSamples - 1);
        qint16 s = 0;
        std::memcpy(&s, src + clamped * 2, sizeof(s));
        return int(qFromLittleEndian(s));
    };
    const auto writeSample = [&dst](int value) {
        const qint16 clamped = qToLittleEndian(qint16(std::clamp(value, -32768, 32767)));
        std::memcpy(dst, &clamped, sizeof(clamped));
        dst += 2;
    };

    qsizetype i = 0;
    for (; i + 1 < inSamples; i += 2) {
        const int s0 = readSample(i);
        const int s1 = readSample(i + 1);
        const int s2 = readSample(i + 2);
        writeSample(s0);
        writeSample(div3Round(s0 + 2 * s1));
        writeSample(div3Round(2 * s1 + s2));
    }
    if (i < inSamples) {
        const int last = readSample(i);
        writeSample(last);
        writeSample(last);
    }
    return out;
}

QByteArray OpenAiRealtimeProtocol::resamplePcm16kTo24k(QByteArrayView pcm16kMono, ResamplerState &state) {
    const qsizetype chunkSamples = pcm16kMono.size() / 2;
    if (chunkSamples <= 0) return {};

    const qsizetype totalSamples = chunkSamples + (state.hasCarry ? 1 : 0);
    if (totalSamples < 2) {
        qint16 s = 0;
        std::memcpy(&s, pcm16kMono.data(), sizeof(s));
        state.carrySample = qFromLittleEndian(s);
        state.hasCarry = true;
        return {};
    }

    const qsizetype pairs = totalSamples / 2;
    const bool trailingOdd = (totalSamples % 2) != 0;
    QByteArray out(pairs * 3 * 2, Qt::Uninitialized);
    const char *src = pcm16kMono.data();
    char *dst = out.data();

    const auto readSample = [src, chunkSamples, hasCarry = state.hasCarry,
                             carry = state.carrySample](qsizetype idx) -> int {
        if (hasCarry) {
            if (idx == 0) return int(carry);
            idx -= 1;
        }
        const qsizetype clamped = std::clamp<qsizetype>(idx, 0, chunkSamples - 1);
        qint16 s = 0;
        std::memcpy(&s, src + clamped * 2, sizeof(s));
        return int(qFromLittleEndian(s));
    };
    const auto writeSample = [&dst](int value) {
        const qint16 clamped = qToLittleEndian(qint16(std::clamp(value, -32768, 32767)));
        std::memcpy(dst, &clamped, sizeof(clamped));
        dst += 2;
    };

    for (qsizetype p = 0; p < pairs; ++p) {
        const qsizetype i = p * 2;
        const int s0 = readSample(i);
        const int s1 = readSample(i + 1);
        const int s2 = readSample(i + 2);
        writeSample(s0);
        writeSample(div3Round(s0 + 2 * s1));
        writeSample(div3Round(2 * s1 + s2));
    }

    if (trailingOdd) {
        state.carrySample = qint16(readSample(totalSamples - 1));
        state.hasCarry = true;
    } else {
        state.hasCarry = false;
        state.carrySample = 0;
    }
    return out;
}

QJsonObject OpenAiRealtimeProtocol::buildSessionUpdateMessage(const LiveSessionConfig &config) {
    QJsonObject session;
    session.insert(u"modalities"_s,
                   config.requestAudioOutput ? QJsonArray{u"audio"_s, u"text"_s} : QJsonArray{u"text"_s});
    const QString voice = config.voiceName.trimmed().isEmpty() ? defaultVoice() : config.voiceName.trimmed();
    if (config.requestAudioOutput) {
        session.insert(u"voice"_s, voice);
    }
    if (!config.systemInstruction.trimmed().isEmpty()) {
        session.insert(u"instructions"_s, config.systemInstruction);
    }
    session.insert(u"input_audio_format"_s, u"pcm16"_s);
    session.insert(u"output_audio_format"_s, u"pcm16"_s);
    session.insert(u"input_audio_transcription"_s, QJsonObject{{u"model"_s, u"gpt-4o-mini-transcribe"_s}});
    session.insert(
        u"turn_detection"_s,
        QJsonObject{
            {u"type"_s, u"server_vad"_s},
            {u"threshold"_s, 0.5},
            {u"prefix_padding_ms"_s, config.lowLatencyVad ? 150 : 300},
            {u"silence_duration_ms"_s, config.lowLatencyVad ? 380 : 650},
            {u"create_response"_s, true},
            {u"interrupt_response"_s, true},
        });

    if (!config.tools.isEmpty()) {
        QJsonArray tools;
        for (const ToolSpec &tool : config.tools) {
            if (tool.name.trimmed().isEmpty()) continue;
            tools.append(QJsonObject{
                {u"type"_s, u"function"_s},
                {u"name"_s, tool.name},
                {u"description"_s, tool.description},
                {u"parameters"_s, normalizeToolParameters(tool.parameters)},
            });
        }
        if (!tools.isEmpty()) {
            session.insert(u"tools"_s, tools);
            session.insert(u"tool_choice"_s, u"auto"_s);
        }
    }

    return QJsonObject{
        {u"type"_s, u"session.update"_s},
        {u"session"_s, session},
    };
}

QJsonObject OpenAiRealtimeProtocol::buildAudioAppendMessage(const QByteArray &pcm24kMono) {
    return QJsonObject{
        {u"type"_s, u"input_audio_buffer.append"_s},
        {u"audio"_s, QString::fromLatin1(pcm24kMono.toBase64())},
    };
}

QJsonObject OpenAiRealtimeProtocol::buildUserTextItemMessage(const QString &text) {
    return QJsonObject{
        {u"type"_s, u"conversation.item.create"_s},
        {u"item"_s,
         QJsonObject{
             {u"type"_s, u"message"_s},
             {u"role"_s, u"user"_s},
             {u"content"_s, QJsonArray{QJsonObject{{u"type"_s, u"input_text"_s}, {u"text"_s, text}}}},
         }},
    };
}

QJsonObject OpenAiRealtimeProtocol::buildImageFrameItemMessage(const QByteArray &jpegBytes, const QString &mimeType,
                                                               const QString &itemId) {
    const QString mime = mimeType.trimmed().isEmpty() ? u"image/jpeg"_s : mimeType.trimmed();
    const QString dataUrl = u"data:%1;base64,%2"_s.arg(mime, QString::fromLatin1(jpegBytes.toBase64()));
    QJsonObject item{
        {u"type"_s, u"message"_s},
        {u"role"_s, u"user"_s},
        {u"content"_s, QJsonArray{QJsonObject{{u"type"_s, u"input_image"_s}, {u"image_url"_s, dataUrl}}}},
    };
    const QString cleanId = itemId.trimmed();
    if (!cleanId.isEmpty()) {
        item.insert(u"id"_s, cleanId.left(32));
    }
    return QJsonObject{
        {u"type"_s, u"conversation.item.create"_s},
        {u"item"_s, item},
    };
}

QJsonObject OpenAiRealtimeProtocol::buildItemDeleteMessage(const QString &itemId) {
    return QJsonObject{
        {u"type"_s, u"conversation.item.delete"_s},
        {u"item_id"_s, itemId.trimmed().left(32)},
    };
}

QJsonObject OpenAiRealtimeProtocol::buildToolOutputItemMessage(const QString &callId, const QString &resultText,
                                                               bool ok) {
    const QJsonObject payload = ok ? QJsonObject{{u"ok"_s, true}, {u"result"_s, resultText}}
                                   : QJsonObject{{u"ok"_s, false}, {u"error"_s, resultText}};
    return QJsonObject{
        {u"type"_s, u"conversation.item.create"_s},
        {u"item"_s,
         QJsonObject{
             {u"type"_s, u"function_call_output"_s},
             {u"call_id"_s, callId},
             {u"output"_s, QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Compact))},
         }},
    };
}

QJsonObject OpenAiRealtimeProtocol::buildResponseCreateMessage() {
    return QJsonObject{{u"type"_s, u"response.create"_s}};
}

QJsonObject OpenAiRealtimeProtocol::buildResponseCancelMessage() {
    return QJsonObject{{u"type"_s, u"response.cancel"_s}};
}

QJsonObject OpenAiRealtimeProtocol::buildClearAudioBufferMessage() {
    return QJsonObject{{u"type"_s, u"output_audio_buffer.clear"_s}};
}

QByteArray OpenAiRealtimeProtocol::serializeMessage(const QJsonObject &message) {
    return QJsonDocument(message).toJson(QJsonDocument::Compact);
}

Result<OpenAiRealtimeEvent> OpenAiRealtimeProtocol::parseServerMessage(const QByteArray &rawJson) {
    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(rawJson, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        return Error{ErrorCode::Parse, u"Malformed OpenAI Realtime server message."_s};
    }

    const QJsonObject root = doc.object();
    const QString type = root.value(u"type"_s).toString();

    if (type == u"error"_s) {
        const QJsonObject errObj = root.value(u"error"_s).toObject();
        QString msg = errObj.value(u"message"_s).toString().trimmed();
        const QString codeStr = errObj.value(u"code"_s).toString().trimmed().toLower();
        if (msg.isEmpty()) msg = u"OpenAI Realtime server reported an error."_s;
        if (isNonFatalProtocolError(codeStr, msg)) {
            return OpenAiRealtimeEvent{
                .kind = OpenAiRealtimeEvent::Kind::RecoverableError,
                .text = msg,
                .errorCode = codeStr,
            };
        }
        return Error{classifyRealtimeErrorCode(codeStr, msg), msg};
    }

    if (type == u"session.created"_s || type == u"session.updated"_s) {
        return OpenAiRealtimeEvent{.kind = OpenAiRealtimeEvent::Kind::SessionReady};
    }

    if (type == u"response.created"_s) {
        return OpenAiRealtimeEvent{.kind = OpenAiRealtimeEvent::Kind::ResponseCreated};
    }

    if (type == u"response.audio.delta"_s || type == u"response.output_audio.delta"_s) {
        const QByteArray pcm = QByteArray::fromBase64(root.value(u"delta"_s).toString().toLatin1());
        if (pcm.isEmpty()) return OpenAiRealtimeEvent{.kind = OpenAiRealtimeEvent::Kind::Unknown};
        return OpenAiRealtimeEvent{.kind = OpenAiRealtimeEvent::Kind::ModelAudio, .audioPcm24k = pcm};
    }

    if (type == u"response.audio_transcript.delta"_s || type == u"response.output_audio_transcript.delta"_s
        || type == u"response.text.delta"_s || type == u"response.output_text.delta"_s) {
        const QString delta = root.value(u"delta"_s).toString();
        if (delta.isEmpty()) return OpenAiRealtimeEvent{.kind = OpenAiRealtimeEvent::Kind::Unknown};
        return OpenAiRealtimeEvent{.kind = OpenAiRealtimeEvent::Kind::OutputTranscript, .text = delta};
    }

    if (type == u"conversation.item.input_audio_transcription.completed"_s) {
        const QString tx = root.value(u"transcript"_s).toString();
        if (tx.isEmpty()) return OpenAiRealtimeEvent{.kind = OpenAiRealtimeEvent::Kind::Unknown};
        return OpenAiRealtimeEvent{.kind = OpenAiRealtimeEvent::Kind::InputTranscript, .text = tx};
    }

    if (type == u"response.function_call_arguments.done"_s) {
        const QString name = root.value(u"name"_s).toString().trimmed();
        if (name.isEmpty()) return OpenAiRealtimeEvent{.kind = OpenAiRealtimeEvent::Kind::Unknown};
        QJsonObject args;
        const QJsonValue rawArgs = root.value(u"arguments"_s);
        if (rawArgs.isObject()) {
            args = rawArgs.toObject();
        } else if (rawArgs.isString()) {
            const QJsonDocument parsed = QJsonDocument::fromJson(rawArgs.toString().toUtf8());
            if (parsed.isObject()) args = parsed.object();
        }
        return OpenAiRealtimeEvent{
            .kind = OpenAiRealtimeEvent::Kind::ToolCall,
            .toolCall = LiveToolCall{
                .id = root.value(u"call_id"_s).toString(),
                .name = name,
                .arguments = std::move(args),
            },
        };
    }

    if (type == u"input_audio_buffer.speech_started"_s) {
        return OpenAiRealtimeEvent{.kind = OpenAiRealtimeEvent::Kind::Interrupted};
    }

    if (type == u"response.done"_s) {
        const QJsonObject response = root.value(u"response"_s).toObject();
        if (response.value(u"status"_s).toString().compare(u"failed"_s, Qt::CaseInsensitive) == 0) {
            const QJsonObject errObj = response.value(u"status_details"_s).toObject().value(u"error"_s).toObject();
            QString msg = errObj.value(u"message"_s).toString().trimmed();
            const QString codeStr = errObj.value(u"code"_s).toString().trimmed().toLower();
            if (msg.isEmpty()) msg = u"OpenAI Realtime response failed."_s;
            return Error{classifyRealtimeErrorCode(codeStr, msg), msg};
        }
        return OpenAiRealtimeEvent{.kind = OpenAiRealtimeEvent::Kind::TurnComplete};
    }

    return OpenAiRealtimeEvent{.kind = OpenAiRealtimeEvent::Kind::Unknown};
}

} // namespace nexa
