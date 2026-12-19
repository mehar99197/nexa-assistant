// core/ai/GeminiLiveProtocol: outbound wire-format builders, Gemini JSON Schema sanitization,
// inbound BidiGenerateContent server event parsing (single & compound frames), and secret redaction.

#include "core/ai/GeminiLiveProtocol.h"

#include "QtStringMakers.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrlQuery>

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

QJsonObject jsonObj(const char *raw) {
    return QJsonDocument::fromJson(raw).object();
}

} // namespace

TEST_CASE("GeminiLiveProtocol: endpoint URL, connect request header, and secret redaction") {
    const QString secret = u"AIzaSyD9TestSecretKey1234567890"_s;

    const QUrl bare = GeminiLiveProtocol::defaultEndpointUrl();
    CHECK(bare.scheme() == u"wss"_s);
    CHECK(bare.host() == u"generativelanguage.googleapis.com"_s);
    CHECK(bare.path().contains(u"v1beta.GenerativeService.BidiGenerateContent"_s));
    CHECK_FALSE(bare.hasQuery());

    const QUrl withKey = GeminiLiveProtocol::defaultEndpointUrl(secret);
    CHECK(QUrlQuery(withKey).queryItemValue(u"key"_s) == secret);

    // redactedEndpoint masks query secrets and userinfo while preserving host/path & safe params.
    const QString redacted = GeminiLiveProtocol::redactedEndpoint(withKey);
    CHECK_FALSE(redacted.contains(secret));
    CHECK(redacted.contains(u"generativelanguage.googleapis.com"_s));
    CHECK(redacted.contains(u"key=REDACTED"_s));

    const QUrl mixed(u"wss://user:pass@proxy.example/live?token=topsecret&alt=json&api_key=abc123#frag"_s);
    const QString redactedMixed = GeminiLiveProtocol::redactedEndpoint(mixed);
    CHECK_FALSE(redactedMixed.contains(u"pass"_s));
    CHECK_FALSE(redactedMixed.contains(u"topsecret"_s));
    CHECK_FALSE(redactedMixed.contains(u"abc123"_s));
    CHECK_FALSE(redactedMixed.contains(u"frag"_s));
    CHECK(redactedMixed.contains(u"alt=json"_s));
    CHECK(redactedMixed.contains(u"token=REDACTED"_s));
    CHECK(redactedMixed.contains(u"api_key=REDACTED"_s));

    // buildConnectRequest keeps the key in x-goog-api-key header, NEVER in the URL.
    LiveSessionConfig cfg;
    cfg.apiKey = secret;
    const QNetworkRequest req = GeminiLiveProtocol::buildConnectRequest(cfg);
    CHECK(req.url().toString() == bare.toString());
    CHECK_FALSE(req.url().toString().contains(secret));
    CHECK(req.rawHeader("x-goog-api-key") == secret.toUtf8());

    // redactSecrets scrubs raw key, URL-encoded key, query params, and Google key patterns.
    const QString trickySecret = u"AIzaSySpecial+Key/1234567890"_s;
    const QString encoded = QString::fromLatin1(QUrl::toPercentEncoding(trickySecret));
    const QString leaked = u"Socket error connecting to wss://host/ws?key=%1 raw=%2 extra=AIzaSyAnotherKey999999"_s
                               .arg(encoded, trickySecret);
    const QString scrubbed = GeminiLiveProtocol::redactSecrets(leaked, trickySecret);
    CHECK_FALSE(scrubbed.contains(trickySecret));
    CHECK_FALSE(scrubbed.contains(encoded));
    CHECK_FALSE(scrubbed.contains(u"AIzaSyAnotherKey999999"_s));
    CHECK(scrubbed.contains(u"[REDACTED]"_s));
}

TEST_CASE("GeminiLiveProtocol: buildSetupMessage for AUDIO modality with voice, system, and tools") {
    LiveSessionConfig cfg;
    cfg.model = u"gemini-2.5-flash-native-audio-preview-12-2025"_s;
    cfg.voiceName = u"Aoede"_s;
    cfg.systemInstruction = u"You are Nexa Live, concise and helpful."_s;
    cfg.requestAudioOutput = true;
    cfg.tools = {
        ToolSpec{
            .name = u"screen_act"_s,
            .description = u"Run GUI actions"_s,
            .parameters = jsonObj(R"({
                "type": "object",
                "$schema": "http://json-schema.org/draft-07/schema#",
                "additionalProperties": false,
                "properties": {
                    "x": {"type": "integer", "minimum": 0, "maximum": 3840, "default": 10},
                    "label": {"type": "string", "examples": ["OK"]}
                },
                "required": ["x"]
            })"),
        },
        ToolSpec{
            .name = u"overlay_clear"_s,
            .description = u"Clear all annotations"_s,
            .parameters = schema::object(),
        },
    };

    const QJsonObject msg = GeminiLiveProtocol::buildSetupMessage(cfg);
    REQUIRE(msg.contains(u"setup"_s));
    const QJsonObject setup = msg.value(u"setup"_s).toObject();

    CHECK(setup.value(u"model"_s).toString() == u"models/gemini-2.5-flash-native-audio-preview-12-2025"_s);

    const QJsonObject gen = setup.value(u"generationConfig"_s).toObject();
    CHECK(gen.value(u"responseModalities"_s).toArray() == QJsonArray{u"AUDIO"_s});
    CHECK(gen.value(u"speechConfig"_s)
              .toObject()
              .value(u"voiceConfig"_s)
              .toObject()
              .value(u"prebuiltVoiceConfig"_s)
              .toObject()
              .value(u"voiceName"_s)
              .toString()
          == u"Aoede"_s);

    CHECK(setup.value(u"systemInstruction"_s)
              .toObject()
              .value(u"parts"_s)
              .toArray()[0]
              .toObject()
              .value(u"text"_s)
              .toString()
          == u"You are Nexa Live, concise and helpful."_s);

    CHECK(setup.contains(u"inputAudioTranscription"_s));
    CHECK(setup.contains(u"outputAudioTranscription"_s));

    const QJsonArray tools = setup.value(u"tools"_s).toArray();
    REQUIRE(tools.size() == 1);
    const QJsonArray decls = tools[0].toObject().value(u"functionDeclarations"_s).toArray();
    REQUIRE(decls.size() == 2);

    const QJsonObject actDecl = decls[0].toObject();
    CHECK(actDecl.value(u"name"_s).toString() == u"screen_act"_s);
    const QJsonObject actParams = actDecl.value(u"parameters"_s).toObject();
    CHECK_FALSE(actParams.contains(u"$schema"_s));
    CHECK_FALSE(actParams.contains(u"additionalProperties"_s));
    CHECK_FALSE(actParams.value(u"properties"_s).toObject().value(u"x"_s).toObject().contains(u"default"_s));
    CHECK_FALSE(actParams.value(u"properties"_s).toObject().value(u"label"_s).toObject().contains(u"examples"_s));
    CHECK(actParams.value(u"required"_s).toArray() == QJsonArray{u"x"_s});

    // Empty-argument tool must omit "parameters" for Gemini compatibility.
    const QJsonObject clearDecl = decls[1].toObject();
    CHECK(clearDecl.value(u"name"_s).toString() == u"overlay_clear"_s);
    CHECK_FALSE(clearDecl.contains(u"parameters"_s));
}

TEST_CASE("GeminiLiveProtocol: buildSetupMessage for TEXT modality and model prefix handling") {
    LiveSessionConfig cfg;
    cfg.model = u"models/gemini-2.5-flash"_s;
    cfg.voiceName = u"Puck"_s;
    cfg.requestAudioOutput = false;

    const QJsonObject setup = GeminiLiveProtocol::buildSetupMessage(cfg).value(u"setup"_s).toObject();
    CHECK(setup.value(u"model"_s).toString() == u"models/gemini-2.5-flash"_s);
    const QJsonObject gen = setup.value(u"generationConfig"_s).toObject();
    CHECK(gen.value(u"responseModalities"_s).toArray() == QJsonArray{u"TEXT"_s});
    CHECK_FALSE(gen.contains(u"speechConfig"_s));
    CHECK(setup.contains(u"inputAudioTranscription"_s));
    CHECK_FALSE(setup.contains(u"outputAudioTranscription"_s));
    CHECK_FALSE(setup.contains(u"systemInstruction"_s));
    CHECK_FALSE(setup.contains(u"tools"_s));

    // Empty model falls back to default model with models/ prefix.
    LiveSessionConfig emptyModelCfg;
    const QJsonObject fallbackSetup =
        GeminiLiveProtocol::buildSetupMessage(emptyModelCfg).value(u"setup"_s).toObject();
    CHECK(fallbackSetup.value(u"model"_s).toString() == u"models/"_s + GeminiLiveProtocol::defaultModel());
}

TEST_CASE("GeminiLiveProtocol: audio, mediaChunks, video, user text, tool response, and interrupt builders") {
    const QByteArray pcm("\x01\x02\x03\x04", 4);
    const QJsonObject audioMsg = GeminiLiveProtocol::buildAudioChunkMessage(pcm);
    const QJsonObject audioObj = audioMsg.value(u"realtimeInput"_s).toObject().value(u"audio"_s).toObject();
    CHECK(audioObj.value(u"mimeType"_s).toString() == u"audio/pcm;rate=16000"_s);
    CHECK(QByteArray::fromBase64(audioObj.value(u"data"_s).toString().toLatin1()) == pcm);

    // Legacy mediaChunks format is also supported cleanly.
    const QJsonObject mediaMsg = GeminiLiveProtocol::buildMediaChunkMessage(u"audio/pcm;rate=16000"_s, pcm);
    const QJsonArray chunks = mediaMsg.value(u"realtimeInput"_s).toObject().value(u"mediaChunks"_s).toArray();
    REQUIRE(chunks.size() == 1);
    CHECK(chunks[0].toObject().value(u"mimeType"_s).toString() == u"audio/pcm;rate=16000"_s);
    CHECK(QByteArray::fromBase64(chunks[0].toObject().value(u"data"_s).toString().toLatin1()) == pcm);

    const QByteArray jpeg("\xFF\xD8\xFF\xE0", 4);
    const QJsonObject videoMsg = GeminiLiveProtocol::buildVideoFrameMessage(jpeg);
    const QJsonObject videoObj = videoMsg.value(u"realtimeInput"_s).toObject().value(u"video"_s).toObject();
    CHECK(videoObj.value(u"mimeType"_s).toString() == u"image/jpeg"_s);
    CHECK(QByteArray::fromBase64(videoObj.value(u"data"_s).toString().toLatin1()) == jpeg);

    const QJsonObject textMsg = GeminiLiveProtocol::buildUserTextMessage(u"Click the blue button"_s, true);
    const QJsonObject clientContent = textMsg.value(u"clientContent"_s).toObject();
    CHECK(clientContent.value(u"turnComplete"_s).toBool() == true);
    const QJsonArray turns = clientContent.value(u"turns"_s).toArray();
    REQUIRE(turns.size() == 1);
    CHECK(turns[0].toObject().value(u"role"_s).toString() == u"user"_s);
    CHECK(turns[0].toObject().value(u"parts"_s).toArray()[0].toObject().value(u"text"_s).toString()
          == u"Click the blue button"_s);

    const QJsonObject partialText = GeminiLiveProtocol::buildUserTextMessage(u"Wait..."_s, false);
    CHECK(partialText.value(u"clientContent"_s).toObject().value(u"turnComplete"_s).toBool() == false);

    const QJsonObject okTool =
        GeminiLiveProtocol::buildToolResponseMessage(u"call-7"_s, u"screen_act"_s, u"Clicked OK"_s, true);
    const QJsonArray okResps = okTool.value(u"toolResponse"_s).toObject().value(u"functionResponses"_s).toArray();
    REQUIRE(okResps.size() == 1);
    CHECK(okResps[0].toObject().value(u"id"_s).toString() == u"call-7"_s);
    CHECK(okResps[0].toObject().value(u"name"_s).toString() == u"screen_act"_s);
    CHECK(okResps[0].toObject().value(u"response"_s).toObject().value(u"ok"_s).toBool() == true);
    CHECK(okResps[0].toObject().value(u"response"_s).toObject().value(u"result"_s).toString() == u"Clicked OK"_s);

    const QJsonObject errTool =
        GeminiLiveProtocol::buildToolResponseMessage(QString(), u"run_shell"_s, u"Denied by user"_s, false);
    const QJsonObject errResp =
        errTool.value(u"toolResponse"_s).toObject().value(u"functionResponses"_s).toArray()[0].toObject();
    CHECK_FALSE(errResp.contains(u"id"_s));
    CHECK(errResp.value(u"response"_s).toObject().value(u"ok"_s).toBool() == false);
    CHECK(errResp.value(u"response"_s).toObject().value(u"error"_s).toString() == u"Denied by user"_s);

    const QJsonObject interruptMsg = GeminiLiveProtocol::buildInterruptMessage();
    CHECK(interruptMsg.value(u"clientContent"_s).toObject().value(u"turnComplete"_s).toBool() == true);
}

TEST_CASE("GeminiLiveProtocol: parseServerMessage decodes every Gemini Live server event variant") {
    SECTION("SetupComplete") {
        const auto res = GeminiLiveProtocol::parseServerMessage(R"({"setupComplete":{}})");
        REQUIRE(res);
        CHECK(res.value().kind == GeminiLiveEvent::Kind::SetupComplete);
    }

    SECTION("ModelAudio decodes 24kHz PCM inlineData and concatenates parts") {
        const QByteArray partA("\x10\x20\x30\x40", 4);
        const QByteArray partB("\x50\x60", 2);
        const QByteArray json = QString(
            uR"({"serverContent":{"modelTurn":{"parts":[
                {"inlineData":{"mimeType":"audio/pcm;rate=24000","data":"%1"}},
                {"inlineData":{"mimeType":"image/png","data":"AAAA"}},
                {"inlineData":{"mimeType":"audio/pcm;rate=24000","data":"%2"}}
            ]}}})"_s)
                                    .arg(QString::fromLatin1(partA.toBase64()),
                                         QString::fromLatin1(partB.toBase64()))
                                    .toUtf8();
        const auto res = GeminiLiveProtocol::parseServerMessage(json);
        REQUIRE(res);
        CHECK(res.value().kind == GeminiLiveEvent::Kind::ModelAudio);
        CHECK(res.value().audioPcm24k == (partA + partB));
    }

    SECTION("ModelText skips thought summaries") {
        const auto res = GeminiLiveProtocol::parseServerMessage(
            R"({"serverContent":{"modelTurn":{"parts":[
                {"text":"internal reasoning","thought":true},
                {"text":"Hello "},
                {"text":"world!"}
            ]}}})");
        REQUIRE(res);
        CHECK(res.value().kind == GeminiLiveEvent::Kind::ModelText);
        CHECK(res.value().text == u"Hello world!"_s);
    }

    SECTION("InputTranscript and OutputTranscript") {
        const auto inRes = GeminiLiveProtocol::parseServerMessage(
            R"({"serverContent":{"inputTranscription":{"text":"open chrome"}}})");
        REQUIRE(inRes);
        CHECK(inRes.value().kind == GeminiLiveEvent::Kind::InputTranscript);
        CHECK(inRes.value().text == u"open chrome"_s);

        const auto outRes = GeminiLiveProtocol::parseServerMessage(
            R"({"serverContent":{"outputTranscription":{"text":"Opening Chrome now."}}})");
        REQUIRE(outRes);
        CHECK(outRes.value().kind == GeminiLiveEvent::Kind::OutputTranscript);
        CHECK(outRes.value().text == u"Opening Chrome now."_s);
    }

    SECTION("ToolCall and ToolCallCancellation") {
        const auto callRes = GeminiLiveProtocol::parseServerMessage(
            R"({"toolCall":{"functionCalls":[
                {"id":"fn-1","name":"overlay_annotate","args":{"kind":"box","x":100,"y":200}},
                {"id":"fn-2","name":"overlay_clear","args":{}}
            ]}})");
        REQUIRE(callRes);
        CHECK(callRes.value().kind == GeminiLiveEvent::Kind::ToolCall);
        REQUIRE(callRes.value().toolCalls.size() == 2);
        CHECK(callRes.value().toolCalls[0].id == u"fn-1"_s);
        CHECK(callRes.value().toolCalls[0].name == u"overlay_annotate"_s);
        CHECK(callRes.value().toolCalls[0].arguments.value(u"x"_s).toInt() == 100);
        CHECK(callRes.value().toolCalls[1].name == u"overlay_clear"_s);

        const auto cancelRes = GeminiLiveProtocol::parseServerMessage(
            R"({"toolCallCancellation":{"ids":["fn-1","fn-2"]}})");
        REQUIRE(cancelRes);
        CHECK(cancelRes.value().kind == GeminiLiveEvent::Kind::ToolCallCancellation);
        CHECK(cancelRes.value().cancelledIds == QStringList{u"fn-1"_s, u"fn-2"_s});
    }

    SECTION("Interrupted, TurnComplete, GoAway, Unknown") {
        const auto interrupted = GeminiLiveProtocol::parseServerMessage(
            R"({"serverContent":{"interrupted":true}})");
        REQUIRE(interrupted);
        CHECK(interrupted.value().kind == GeminiLiveEvent::Kind::Interrupted);

        const auto done = GeminiLiveProtocol::parseServerMessage(
            R"({"serverContent":{"turnComplete":true}})");
        REQUIRE(done);
        CHECK(done.value().kind == GeminiLiveEvent::Kind::TurnComplete);

        const auto goAway = GeminiLiveProtocol::parseServerMessage(
            R"({"goAway":{"timeLeft":"45s"}})");
        REQUIRE(goAway);
        CHECK(goAway.value().kind == GeminiLiveEvent::Kind::GoAway);
        CHECK(goAway.value().timeLeft == u"45s"_s);

        const auto unknown = GeminiLiveProtocol::parseServerMessage(
            R"({"usageMetadata":{"totalTokenCount":42}})");
        REQUIRE(unknown);
        CHECK(unknown.value().kind == GeminiLiveEvent::Kind::Unknown);
    }

    SECTION("Compound serverContent emits all events in order via parseServerEvents") {
        const QByteArray pcm("\x11\x22\x33\x44", 4);
        const QByteArray compound = QString(
            uR"({"serverContent":{
                "modelTurn":{"parts":[{"inlineData":{"mimeType":"audio/pcm;rate=24000","data":"%1"}}]},
                "outputTranscription":{"text":"All done."},
                "turnComplete":true
            }})"_s)
                                        .arg(QString::fromLatin1(pcm.toBase64()))
                                        .toUtf8();
        const auto events = GeminiLiveProtocol::parseServerEvents(compound);
        REQUIRE(events);
        REQUIRE(events.value().size() == 3);
        CHECK(events.value()[0].kind == GeminiLiveEvent::Kind::ModelAudio);
        CHECK(events.value()[0].audioPcm24k == pcm);
        CHECK(events.value()[1].kind == GeminiLiveEvent::Kind::OutputTranscript);
        CHECK(events.value()[1].text == u"All done."_s);
        CHECK(events.value()[2].kind == GeminiLiveEvent::Kind::TurnComplete);
    }

    SECTION("Server errors and malformed JSON") {
        const auto unauth = GeminiLiveProtocol::parseServerMessage(
            R"({"error":{"code":401,"message":"API key not valid."}})");
        REQUIRE_FALSE(unauth);
        CHECK(unauth.error().code == ErrorCode::Unauthorized);
        CHECK(unauth.error().message == u"API key not valid."_s);

        const auto badReq = GeminiLiveProtocol::parseServerMessage(
            R"({"error":{"code":400,"message":"Unsupported modality"}})");
        REQUIRE_FALSE(badReq);
        CHECK(badReq.error().code == ErrorCode::Http);

        const auto malformed = GeminiLiveProtocol::parseServerMessage("{broken json");
        REQUIRE_FALSE(malformed);
        CHECK(malformed.error().code == ErrorCode::Parse);

        const auto nonObject = GeminiLiveProtocol::parseServerMessage("[1, 2, 3]");
        REQUIRE_FALSE(nonObject);
        CHECK(nonObject.error().code == ErrorCode::Parse);
    }
}
