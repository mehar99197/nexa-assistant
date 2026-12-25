#include "core/ai/GeminiLiveProtocol.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>
#include <QRegularExpression>
#include <QSet>
#include <QUrlQuery>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr QLatin1StringView kDefaultLiveEndpoint{
    "wss://generativelanguage.googleapis.com/ws/"
    "google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent"};

constexpr QLatin1StringView kDefaultLiveModel{"gemini-2.5-flash-native-audio-preview-12-2025"};

QJsonValue field(const QJsonObject &object, QStringView camel, QStringView snake) {
    if (const auto it = object.constFind(camel); it != object.constEnd()) return *it;
    if (const auto it = object.constFind(snake); it != object.constEnd()) return *it;
    return QJsonValue::Undefined;
}

bool hasField(const QJsonObject &object, QStringView camel, QStringView snake) {
    return object.contains(camel) || object.contains(snake);
}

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

QString normalizeModelName(QString model) {
    model = model.trimmed();
    if (model.isEmpty()) model = QString(kDefaultLiveModel);
    if (!model.startsWith(u"models/"_s)) model.prepend(u"models/"_s);
    return model;
}

QList<LiveToolCall> parseFunctionCalls(const QJsonArray &calls) {
    QList<LiveToolCall> parsed;
    parsed.reserve(calls.size());
    for (const QJsonValue &entry : calls) {
        if (!entry.isObject()) continue;
        const QJsonObject obj = entry.toObject();
        const QString name = obj.value(u"name"_s).toString().trimmed();
        if (name.isEmpty()) continue;
        QJsonObject args;
        const QJsonValue argsVal = obj.value(u"args"_s);
        if (argsVal.isObject()) {
            args = argsVal.toObject();
        } else if (argsVal.isString()) {
            const QJsonDocument doc = QJsonDocument::fromJson(argsVal.toString().toUtf8());
            if (doc.isObject()) args = doc.object();
        }
        parsed.append(LiveToolCall{
            .id = obj.value(u"id"_s).toString(),
            .name = name,
            .arguments = std::move(args),
        });
    }
    return parsed;
}

} // namespace

QString GeminiLiveProtocol::defaultModel() {
    return QString(kDefaultLiveModel);
}

QUrl GeminiLiveProtocol::defaultEndpointUrl(const QString &apiKey) {
    QUrl url(QString::fromLatin1(kDefaultLiveEndpoint));
    const QString trimmed = apiKey.trimmed();
    if (!trimmed.isEmpty()) {
        QUrlQuery query;
        query.addQueryItem(u"key"_s, trimmed);
        url.setQuery(query);
    }
    return url;
}

QNetworkRequest GeminiLiveProtocol::buildConnectRequest(const LiveSessionConfig &config) {
    const QString customUrl = config.endpointUrl.trimmed();
    const QUrl url = customUrl.isEmpty() ? defaultEndpointUrl() : QUrl(customUrl);
    QNetworkRequest request(url);
    const QString key = config.apiKey.trimmed();
    if (!key.isEmpty()) {
        request.setRawHeader("x-goog-api-key", key.toUtf8());
    }
    return request;
}

QString GeminiLiveProtocol::redactedEndpoint(const QUrl &url) {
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

QString GeminiLiveProtocol::redactSecrets(QString text, const QString &apiKey) {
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

    static const QRegularExpression googleKeyPattern(u"\\bAIza[0-9A-Za-z_\\-]{10,}"_s);
    text.replace(googleKeyPattern, u"[REDACTED]"_s);
    return text;
}

QJsonObject GeminiLiveProtocol::sanitizeSchema(const QJsonObject &jsonSchema) {
    static const QSet<QString> kept{
        u"type"_s,      u"format"_s,   u"description"_s, u"nullable"_s,
        u"enum"_s,      u"required"_s, u"minimum"_s,     u"maximum"_s,
        u"minItems"_s,  u"maxItems"_s, u"minLength"_s,   u"maxLength"_s,
    };
    QJsonObject cleaned;
    for (auto it = jsonSchema.constBegin(); it != jsonSchema.constEnd(); ++it) {
        if (kept.contains(it.key())) cleaned.insert(it.key(), it.value());
    }
    const QJsonObject properties = jsonSchema.value(u"properties"_s).toObject();
    if (!properties.isEmpty()) {
        QJsonObject children;
        for (auto it = properties.constBegin(); it != properties.constEnd(); ++it) {
            const QJsonObject child = sanitizeSchema(it.value().toObject());
            if (!child.isEmpty()) children.insert(it.key(), child);
        }
        if (!children.isEmpty()) cleaned.insert(u"properties"_s, children);
    }
    if (jsonSchema.value(u"items"_s).isObject()) {
        const QJsonObject items = sanitizeSchema(jsonSchema.value(u"items"_s).toObject());
        if (!items.isEmpty()) cleaned.insert(u"items"_s, items);
    }
    // Gemini refuses an object schema with no properties; omit "parameters" on the caller side instead.
    if (cleaned.value(u"type"_s).toString() == u"object"_s && !cleaned.contains(u"properties"_s)) return {};
    return cleaned;
}

QJsonObject GeminiLiveProtocol::buildSetupMessage(const LiveSessionConfig &config) {
    QJsonObject setup;
    setup.insert(u"model"_s, normalizeModelName(config.model));

    QJsonObject generationConfig;
    generationConfig.insert(u"responseModalities"_s,
                            QJsonArray{config.requestAudioOutput ? u"AUDIO"_s : u"TEXT"_s});
    const QString voice = config.voiceName.trimmed();
    if (config.requestAudioOutput && !voice.isEmpty()) {
        generationConfig.insert(
            u"speechConfig"_s,
            QJsonObject{{u"voiceConfig"_s,
                         QJsonObject{{u"prebuiltVoiceConfig"_s, QJsonObject{{u"voiceName"_s, voice}}}}}});
    }
    setup.insert(u"generationConfig"_s, generationConfig);

    if (!config.systemInstruction.trimmed().isEmpty()) {
        setup.insert(u"systemInstruction"_s,
                     QJsonObject{{u"parts"_s, QJsonArray{QJsonObject{{u"text"_s, config.systemInstruction}}}}});
    }

    if (!config.tools.isEmpty()) {
        QJsonArray declarations;
        for (const ToolSpec &tool : config.tools) {
            if (tool.name.trimmed().isEmpty()) continue;
            QJsonObject declaration{{u"name"_s, tool.name}, {u"description"_s, tool.description}};
            if (const QJsonObject params = sanitizeSchema(tool.parameters); !params.isEmpty()) {
                declaration.insert(u"parameters"_s, params);
            }
            declarations.append(declaration);
        }
        if (!declarations.isEmpty()) {
            setup.insert(u"tools"_s, QJsonArray{QJsonObject{{u"functionDeclarations"_s, declarations}}});
        }
    }

    setup.insert(u"inputAudioTranscription"_s, QJsonObject{});
    if (config.requestAudioOutput) {
        setup.insert(u"outputAudioTranscription"_s, QJsonObject{});
    }
    if (config.lowLatencyVad) {
        setup.insert(
            u"realtimeInputConfig"_s,
            QJsonObject{
                {u"automaticActivityDetection"_s,
                 QJsonObject{
                     {u"disabled"_s, false},
                     {u"startOfSpeechSensitivity"_s, u"START_SENSITIVITY_HIGH"_s},
                     {u"endOfSpeechSensitivity"_s, u"END_SENSITIVITY_HIGH"_s},
                     {u"prefixPaddingMs"_s, 100},
                     {u"silenceDurationMs"_s, 400},
                 }},
                {u"activityHandling"_s, u"START_OF_ACTIVITY_INTERRUPTS"_s},
            });
    }

    return QJsonObject{{u"setup"_s, setup}};
}

QJsonObject GeminiLiveProtocol::buildAudioChunkMessage(const QByteArray &pcm16kMono, int sampleRate) {
    const int rate = sampleRate > 0 ? sampleRate : kInputSampleRateHz;
    return QJsonObject{
        {u"realtimeInput"_s,
         QJsonObject{{u"audio"_s,
                      QJsonObject{{u"mimeType"_s, u"audio/pcm;rate=%1"_s.arg(rate)},
                                  {u"data"_s, QString::fromLatin1(pcm16kMono.toBase64())}}}}}};
}

QJsonObject GeminiLiveProtocol::buildMediaChunkMessage(const QString &mimeType, const QByteArray &data) {
    return QJsonObject{
        {u"realtimeInput"_s,
         QJsonObject{{u"mediaChunks"_s,
                      QJsonArray{QJsonObject{{u"mimeType"_s, mimeType},
                                             {u"data"_s, QString::fromLatin1(data.toBase64())}}}}}}};
}

QJsonObject GeminiLiveProtocol::buildVideoFrameMessage(const QByteArray &jpegBytes, const QString &mimeType) {
    const QString mime = mimeType.trimmed().isEmpty() ? u"image/jpeg"_s : mimeType.trimmed();
    return QJsonObject{
        {u"realtimeInput"_s,
         QJsonObject{{u"video"_s,
                      QJsonObject{{u"mimeType"_s, mime},
                                  {u"data"_s, QString::fromLatin1(jpegBytes.toBase64())}}}}}};
}

QJsonObject GeminiLiveProtocol::buildUserTextMessage(const QString &text, bool endOfTurn) {
    const QJsonObject turn{
        {u"role"_s, u"user"_s},
        {u"parts"_s, QJsonArray{QJsonObject{{u"text"_s, text}}}},
    };
    return QJsonObject{{u"clientContent"_s,
                        QJsonObject{{u"turns"_s, QJsonArray{turn}},
                                    {u"turnComplete"_s, endOfTurn}}}};
}

QJsonObject GeminiLiveProtocol::buildToolResponseMessage(const QString &callId, const QString &toolName,
                                                         const QString &resultText, bool ok) {
    QJsonObject responseBody;
    responseBody.insert(u"ok"_s, ok);
    responseBody.insert(ok ? u"result"_s : u"error"_s, resultText);

    QJsonObject functionResponse{
        {u"name"_s, toolName},
        {u"response"_s, responseBody},
    };
    if (!callId.isEmpty()) {
        functionResponse.insert(u"id"_s, callId);
    }

    return QJsonObject{
        {u"toolResponse"_s, QJsonObject{{u"functionResponses"_s, QJsonArray{functionResponse}}}}};
}

QJsonObject GeminiLiveProtocol::buildInterruptMessage() {
    return QJsonObject{{u"clientContent"_s, QJsonObject{{u"turnComplete"_s, true}}}};
}

QByteArray GeminiLiveProtocol::serializeMessage(const QJsonObject &message) {
    return QJsonDocument(message).toJson(QJsonDocument::Compact);
}

Result<QList<GeminiLiveEvent>> GeminiLiveProtocol::parseServerEvents(const QByteArray &rawJson) {
    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(rawJson, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        return Error{ErrorCode::Parse, u"Malformed Gemini Live server message."_s};
    }

    const QJsonObject root = doc.object();

    if (root.contains(u"error"_s)) {
        const QJsonValue errVal = root.value(u"error"_s);
        QString msg;
        int code = 0;
        if (errVal.isObject()) {
            const QJsonObject errObj = errVal.toObject();
            msg = errObj.value(u"message"_s).toString().trimmed();
            code = errObj.value(u"code"_s).toInt();
        } else if (errVal.isString()) {
            msg = errVal.toString().trimmed();
        }
        if (msg.isEmpty()) msg = u"Gemini Live server reported an error."_s;
        const ErrorCode errCode = (code == 401 || code == 403) ? ErrorCode::Unauthorized : ErrorCode::Http;
        return Error{errCode, msg};
    }

    QList<GeminiLiveEvent> events;

    if (hasField(root, u"setupComplete", u"setup_complete")) {
        events.append(GeminiLiveEvent{.kind = GeminiLiveEvent::Kind::SetupComplete});
    }

    const QJsonValue serverContentVal = field(root, u"serverContent", u"server_content");
    if (serverContentVal.isObject()) {
        const QJsonObject content = serverContentVal.toObject();

        const QJsonValue inputTxVal = field(content, u"inputTranscription", u"input_transcription");
        if (inputTxVal.isObject()) {
            const QString tx = inputTxVal.toObject().value(u"text"_s).toString();
            if (!tx.isEmpty()) {
                events.append(GeminiLiveEvent{.kind = GeminiLiveEvent::Kind::InputTranscript, .text = tx});
            }
        }

        const QJsonValue modelTurnVal = field(content, u"modelTurn", u"model_turn");
        if (modelTurnVal.isObject()) {
            const QJsonArray parts = modelTurnVal.toObject().value(u"parts"_s).toArray();
            QByteArray audioBytes;
            QString textDelta;
            QJsonArray inlineCalls;
            for (const QJsonValue &partVal : parts) {
                if (!partVal.isObject()) continue;
                const QJsonObject part = partVal.toObject();
                if (part.value(u"thought"_s).toBool()) continue;

                const QJsonValue inlineDataVal = field(part, u"inlineData", u"inline_data");
                if (inlineDataVal.isObject()) {
                    const QJsonObject inlineData = inlineDataVal.toObject();
                    const QString mime = field(inlineData, u"mimeType", u"mime_type").toString();
                    if (mime.startsWith(u"audio/pcm"_s, Qt::CaseInsensitive)) {
                        const QByteArray decoded =
                            QByteArray::fromBase64(inlineData.value(u"data"_s).toString().toLatin1());
                        if (!decoded.isEmpty()) audioBytes.append(decoded);
                    }
                }
                if (part.contains(u"text"_s) && part.value(u"text"_s).isString()) {
                    textDelta.append(part.value(u"text"_s).toString());
                }
                const QJsonValue fnCall = field(part, u"functionCall", u"function_call");
                if (fnCall.isObject()) {
                    inlineCalls.append(fnCall);
                }
            }
            if (!audioBytes.isEmpty()) {
                events.append(GeminiLiveEvent{.kind = GeminiLiveEvent::Kind::ModelAudio,
                                              .audioPcm24k = std::move(audioBytes)});
            }
            if (!textDelta.isEmpty()) {
                events.append(GeminiLiveEvent{.kind = GeminiLiveEvent::Kind::ModelText,
                                              .text = std::move(textDelta)});
            }
            if (!inlineCalls.isEmpty()) {
                QList<LiveToolCall> parsedCalls = parseFunctionCalls(inlineCalls);
                if (!parsedCalls.isEmpty()) {
                    events.append(GeminiLiveEvent{.kind = GeminiLiveEvent::Kind::ToolCall,
                                                  .toolCalls = std::move(parsedCalls)});
                }
            }
        }

        const QJsonValue outputTxVal = field(content, u"outputTranscription", u"output_transcription");
        if (outputTxVal.isObject()) {
            const QString tx = outputTxVal.toObject().value(u"text"_s).toString();
            if (!tx.isEmpty()) {
                events.append(GeminiLiveEvent{.kind = GeminiLiveEvent::Kind::OutputTranscript, .text = tx});
            }
        }

        if (content.value(u"interrupted"_s).toBool()) {
            events.append(GeminiLiveEvent{.kind = GeminiLiveEvent::Kind::Interrupted});
        }

        if (field(content, u"turnComplete", u"turn_complete").toBool()) {
            events.append(GeminiLiveEvent{.kind = GeminiLiveEvent::Kind::TurnComplete});
        }
    }

    const QJsonValue toolCallVal = field(root, u"toolCall", u"tool_call");
    if (toolCallVal.isObject()) {
        const QJsonArray fnCalls =
            field(toolCallVal.toObject(), u"functionCalls", u"function_calls").toArray();
        QList<LiveToolCall> parsedCalls = parseFunctionCalls(fnCalls);
        if (!parsedCalls.isEmpty()) {
            events.append(GeminiLiveEvent{.kind = GeminiLiveEvent::Kind::ToolCall,
                                          .toolCalls = std::move(parsedCalls)});
        }
    }

    const QJsonValue cancelVal = field(root, u"toolCallCancellation", u"tool_call_cancellation");
    if (cancelVal.isObject()) {
        const QJsonArray idsArr = cancelVal.toObject().value(u"ids"_s).toArray();
        QStringList ids;
        ids.reserve(idsArr.size());
        for (const QJsonValue &idVal : idsArr) {
            const QString id = idVal.toString();
            if (!id.isEmpty()) ids.append(id);
        }
        events.append(GeminiLiveEvent{.kind = GeminiLiveEvent::Kind::ToolCallCancellation,
                                      .cancelledIds = std::move(ids)});
    }

    const QJsonValue goAwayVal = field(root, u"goAway", u"go_away");
    if (goAwayVal.isObject()) {
        const QString timeLeft = field(goAwayVal.toObject(), u"timeLeft", u"time_left").toString();
        events.append(GeminiLiveEvent{.kind = GeminiLiveEvent::Kind::GoAway, .timeLeft = timeLeft});
    }

    if (events.isEmpty()) {
        events.append(GeminiLiveEvent{.kind = GeminiLiveEvent::Kind::Unknown});
    }

    return events;
}

Result<GeminiLiveEvent> GeminiLiveProtocol::parseServerMessage(const QByteArray &rawJson) {
    Result<QList<GeminiLiveEvent>> parsed = parseServerEvents(rawJson);
    if (!parsed) return parsed.error();
    return parsed.value().first();
}

} // namespace nexa
