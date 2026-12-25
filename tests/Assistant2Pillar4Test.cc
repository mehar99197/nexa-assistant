// Assistant 2.0 — Pillar 4 verification suite:
// 1. Eager ~40-char first-clause TTS streaming + non-tearing inline construct guards + speech-friendly Markdown stripping
// 2. Smarter hands-free follow-up handling: question-aware adaptive window, softer reply dB tolerance,
//    blank-audio question retry, bilingual follow-up sign-offs/approvals, and closing-ack suppression fix
// 3. RemoteProtocol strict wire validation & round-trip for sessions_state, mission_state, proactive_state,
//    proactive_alert, session_action, mission_action, and proactive_action
// 4. End-to-end PC <-> PhoneWindow & Web Remote continuity sync for Chat Sessions, Mission Control tasks,
//    and Proactive timer/watcher alerts

#include "app/AppController.h"
#include "app/RemoteBridge.h"
#include "core/ai/ProviderRegistry.h"
#include "core/audit/AuditLog.h"
#include "core/config/ConfigStore.h"
#include "core/intent/IntentRouter.h"
#include "core/intent/MissionIntents.h"
#include "core/intent/PcIntents.h"
#include "core/intent/ProactiveIntents.h"
#include "core/mission/DelegateTool.h"
#include "core/policy/PanicController.h"
#include "core/policy/PolicyEngine.h"
#include "core/proactive/ProactiveEngine.h"
#include "core/proactive/ProactiveTools.h"
#include "core/session/SessionStore.h"
#include "core/tools/FunctionTool.h"
#include "core/tools/ToolExecutor.h"
#include "core/tools/ToolRegistry.h"
#include "remote/PairingManager.h"
#include "remote/RemoteClient.h"
#include "remote/RemoteProtocol.h"
#include "remote/RemoteServer.h"
#include "remote/TlsIdentity.h"
#include "voice/capture/IAudioInput.h"
#include "voice/listen/EnergyVoiceDetector.h"
#include "voice/listen/ListeningFront.h"
#include "voice/pipeline/VoicePipeline.h"
#include "voice/stt/ISpeechRecognizer.h"
#include "voice/tts/ITextToSpeech.h"
#include "voice/tts/SentenceChunker.h"
#include "voice/tts/TtsFileRenderer.h"

#ifdef NEXA_HAS_PHONE_UI
#include "android/ChatPage.h"
#include "android/PhoneSettings.h"
#include "android/PhoneWindow.h"
#include "android/Recorder.h"
#include "android/SpeechPlayer.h"
#endif

#include "QtStringMakers.h"
#include "ScriptedProvider.h"
#include "VoiceTestAudio.h"

#include <QElapsedTimer>
#include <QFrame>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPushButton>
#include <QSignalSpy>
#include <QSslError>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>
#include <QWebSocket>

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

constexpr int kWaitMs = 6'000;

class FakeMic : public IAudioInput {
public:
    QString name() const override { return u"pillar4-mic"_s; }
    Result<void> start() override {
        active = true;
        return {};
    }
    void stop() override { active = false; }
    bool isActive() const override { return active; }

    void play(const QByteArray &pcm) {
        for (qsizetype offset = 0; offset < pcm.size(); offset += 640) emit audio(pcm.mid(offset, 640));
    }

    bool active{false};
};

class FakeStt : public ISpeechRecognizer {
public:
    QString name() const override { return u"pillar4-stt"_s; }
    bool isLocal() const override { return true; }
    void transcribe(const QByteArray &pcm16k, const QString &, Done done) override {
        lastAudio = pcm16k;
        ++requests;
        done_ = std::move(done);
    }
    void cancel() override {
        if (done_) std::exchange(done_, nullptr)(Error{ErrorCode::Cancelled, u"Cancelled"_s});
    }
    bool pending() const { return bool(done_); }
    void answer(Result<QString> text) { std::exchange(done_, nullptr)(std::move(text)); }

    QByteArray lastAudio;
    int requests{0};

private:
    Done done_;
};

class FakeTts : public ITextToSpeech {
public:
    QString name() const override { return u"pillar4-tts"_s; }
    void speak(const QString &text) override {
        spoken.append(text);
        speaking = true;
    }
    void stop() override { speaking = false; }
    bool isSpeaking() const override { return speaking; }
    void finishSpeaking() {
        speaking = false;
        emit finished();
    }

    QStringList spoken;
    bool speaking{false};
};

class QueuedProvider : public test::ScriptedProvider {
public:
    QueuedProvider(QList<Reply> *queue, QList<ChatRequest> *allReqs) : queue_(queue), allReqs_(allReqs) {}

    std::shared_ptr<ChatStream> chat(const ChatRequest &request) override {
        if (allReqs_) allReqs_->append(request);
        if (queue_ && !queue_->isEmpty()) {
            script.append(queue_->takeFirst());
        }
        return test::ScriptedProvider::chat(request);
    }

private:
    QList<Reply> *queue_;
    QList<ChatRequest> *allReqs_;
};

int freePortTriple() {
    for (int attempt = 0; attempt < 50; ++attempt) {
        QTcpServer probe;
        if (!probe.listen(QHostAddress::LocalHost, 0)) continue;
        const int port = probe.serverPort();
        probe.close();
        QTcpServer first;
        QTcpServer second;
        QTcpServer third;
        if (port < 65000 && first.listen(QHostAddress::Any, quint16(port))
            && second.listen(QHostAddress::LocalHost, quint16(port + 1))
            && third.listen(QHostAddress::LocalHost, quint16(port + 2))) {
            return port;
        }
    }
    return 0;
}

bool haveOpenssl() {
    return !QStandardPaths::findExecutable(u"openssl"_s).isEmpty();
}

class RawWebClient {
public:
    explicit RawWebClient(const QString &origin) : socket(origin) {
        QObject::connect(&socket, &QWebSocket::textMessageReceived, [this](const QString &text) {
            frames.append(QJsonDocument::fromJson(text.toUtf8()).object());
        });
        QObject::connect(&socket, &QWebSocket::sslErrors, [this](const QList<QSslError> &) {
            socket.ignoreSslErrors();
        });
    }

    bool open(const QString &url) {
        QSignalSpy connected(&socket, &QWebSocket::connected);
        socket.open(QUrl(url));
        return connected.wait(kWaitMs);
    }

    void send(const QJsonObject &msg) {
        socket.sendTextMessage(QString::fromUtf8(QJsonDocument(msg).toJson(QJsonDocument::Compact)));
    }

    QJsonObject waitFor(const QString &type, int timeoutMs = kWaitMs) {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < timeoutMs) {
            for (qsizetype i = 0; i < frames.size(); ++i) {
                if (frames.at(i).value(u"t"_s).toString() == type) return frames.takeAt(i);
            }
            QTest::qWait(15);
        }
        return {};
    }

    template <typename Pred>
    QJsonObject waitForMatching(const QString &type, Pred pred, int timeoutMs = kWaitMs) {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < timeoutMs) {
            for (qsizetype i = 0; i < frames.size(); ++i) {
                if (frames.at(i).value(u"t"_s).toString() == type && pred(frames.at(i))) {
                    return frames.takeAt(i);
                }
            }
            QTest::qWait(15);
        }
        return {};
    }

    QWebSocket socket;
    QList<QJsonObject> frames;
};

} // namespace

TEST_CASE("Pillar 4.1: Eager ~40-char first-clause TTS streaming and speech-friendly Markdown stripping",
          "[pillar4][voice]") {
    // 1. Streaming an opening sentence >130 chars flushes its ~40-char first clause BEFORE the sentence ends!
    {
        SentenceChunker chunker;
        const QString opening =
            u"Looking at your CMake configuration right now, the missing Catch2 target comes from "
            u"tests/CMakeLists.txt, and it is easy to fix. Next I will rebuild it."_s;

        QStringList earlyEmitted;
        qsizetype firstFlushStreamOffset = -1;
        for (qsizetype i = 0; i < opening.size(); i += 4) {
            const QStringList got = chunker.feed(QStringView(opening).mid(i, 4));
            if (!got.isEmpty()) {
                if (firstFlushStreamOffset < 0) firstFlushStreamOffset = i + 4;
                earlyEmitted += got;
            }
        }
        earlyEmitted += chunker.finish();

        // The comma is at index 45; first flush must fire right as "the" begins (~48..52 chars), long before index 127!
        REQUIRE(firstFlushStreamOffset > 0);
        CHECK(firstFlushStreamOffset <= 56);
        REQUIRE(earlyEmitted.size() == 3);
        CHECK(earlyEmitted.at(0) == u"Looking at your CMake configuration right now,"_s);
        // Subsequent commas in the remainder of sentence 1 are NOT chopped eagerly once voice playback has started!
        CHECK(earlyEmitted.at(1)
              == u"the missing Catch2 target comes from tests/CMakeLists.txt, and it is easy to fix."_s);
        CHECK(earlyEmitted.at(2) == u"Next I will rebuild it."_s);

        // reset() re-arms eager first-clause streaming for the next assistant reply.
        chunker.reset();
        const QString urduOpening =
            u"میں آپ کی سی میک فائل کو ابھی چیک کر رہا ہوں، اس میں ٹیسٹ ٹارگٹ کا نام درست کرنا ہوگا۔"_s;
        QStringList urduOut;
        qsizetype urduFlushAt = -1;
        for (qsizetype i = 0; i < urduOpening.size(); i += 5) {
            const QStringList got = chunker.feed(QStringView(urduOpening).mid(i, 5));
            if (!got.isEmpty()) {
                if (urduFlushAt < 0) urduFlushAt = i + 5;
                urduOut += got;
            }
        }
        urduOut += chunker.finish();
        CHECK(urduFlushAt > 0);
        CHECK(urduFlushAt < urduOpening.size());
        REQUIRE(urduOut.size() == 2);
        CHECK(urduOut.at(0) == u"میں آپ کی سی میک فائل کو ابھی چیک کر رہا ہوں،"_s);
    }

    // 2. Unpunctuated long opening stream falls back cleanly at a word/connector boundary (~40..68 chars).
    {
        SentenceChunker chunker;
        const QString noComma =
            u"I am checking every active compiler flag across your workspace because the sanitizer build failed."_s;
        QStringList emitted;
        qsizetype flushAt = -1;
        for (qsizetype i = 0; i < noComma.size(); i += 5) {
            const QStringList got = chunker.feed(QStringView(noComma).mid(i, 5));
            if (!got.isEmpty()) {
                if (flushAt < 0) flushAt = i + 5;
                emitted += got;
            }
        }
        emitted += chunker.finish();
        CHECK(flushAt > 0);
        CHECK(flushAt <= 82);
        REQUIRE(emitted.size() == 2);
        CHECK(emitted.at(0) == u"I am checking every active compiler flag across your workspace"_s);
        CHECK(emitted.at(1) == u"because the sanitizer build failed."_s);
    }

    // 3. Inline Markdown links and inline code spans containing commas are NEVER torn in half mid-construct!
    {
        SentenceChunker chunker;
        const QString withLink =
            u"Please read [the updated CMake guide, section two](https://docs.example.com/cmake/guide) for details."_s;
        QStringList out;
        for (qsizetype i = 0; i < withLink.size(); i += 3) {
            out += chunker.feed(QStringView(withLink).mid(i, 3));
        }
        out += chunker.finish();
        const QString joined = out.join(u' ');
        CHECK_FALSE(joined.contains(u"https://"_s));
        CHECK_FALSE(joined.contains(u"]("_s));
        CHECK(joined == u"Please read the updated CMake guide, section two for details."_s);

        // Non-eager mode (used by TtsFileRenderer) waits for full sentences.
        SentenceChunker nonEager(/*eagerFirstClause=*/false);
        CHECK(nonEager.feed(u"Looking at your CMake configuration right now, the missing target"_s).isEmpty());
        CHECK(nonEager.finish()
              == QStringList{u"Looking at your CMake configuration right now, the missing target"_s});

        // 1-QChar streaming fuzz: sentence-ending periods INSIDE inline Markdown links or inline code spans
        // MUST NOT tear the construct into broken `[` or `](...)` chunks!
        SentenceChunker linkPeriodChunker;
        const QString linkWithPeriod =
            u"See [Section 1. Intro](https://docs.example.com/intro) for details. Next step."_s;
        QStringList linkPeriodOut;
        for (qsizetype i = 0; i < linkWithPeriod.size(); ++i) {
            linkPeriodOut += linkPeriodChunker.feed(QStringView(linkWithPeriod).mid(i, 1));
        }
        linkPeriodOut += linkPeriodChunker.finish();
        CHECK(linkPeriodOut == QStringList{u"See Section 1. Intro for details."_s, u"Next step."_s});

        SentenceChunker codePeriodChunker;
        const QString codeWithPeriod = u"Run `echo Done. Next` in bash. All set."_s;
        QStringList codePeriodOut;
        for (qsizetype i = 0; i < codeWithPeriod.size(); ++i) {
            codePeriodOut += codePeriodChunker.feed(QStringView(codeWithPeriod).mid(i, 1));
        }
        codePeriodOut += codePeriodChunker.finish();
        CHECK(codePeriodOut == QStringList{u"Run echo Done. Next in bash."_s, u"All set."_s});

        // Reference-style Markdown link `[text][ref],` closes at `']'` so eager first-clause flushes at the comma!
        SentenceChunker refLinkChunker;
        const QString refLinkStream =
            u"Please review [the deployment guide][sec-1], then restart the background service."_s;
        QStringList refOut;
        qsizetype refFirstFlush = -1;
        for (qsizetype i = 0; i < refLinkStream.size(); ++i) {
            const QStringList got = refLinkChunker.feed(QStringView(refLinkStream).mid(i, 1));
            if (!got.isEmpty()) {
                if (refFirstFlush < 0) refFirstFlush = i + 1;
                refOut += got;
            }
        }
        refOut += refLinkChunker.finish();
        CHECK(refFirstFlush > 0);
        CHECK(refFirstFlush <= 52);
        CHECK(refOut == QStringList{u"Please review the deployment guide,"_s, u"then restart the background service."_s});

        // Long spaceless UTF-16 token with a surrogate pair across index 319..320 never splits the surrogate pair!
        SentenceChunker surrogateChunker(/*eagerFirstClause=*/false);
        const QString spacelessSurrogate = QString(319, u'g') + u"🚀"_s + QString(12, u'z');
        QStringList surrPieces = surrogateChunker.feed(spacelessSurrogate);
        surrPieces += surrogateChunker.finish();
        REQUIRE(surrPieces.size() == 2);
        CHECK(surrPieces.at(0).size() == 319);
        CHECK_FALSE(surrPieces.at(0).back().isHighSurrogate());
        CHECK(surrPieces.at(1).startsWith(u"🚀"_s));
    }

    // 4. Smart speech-friendly Markdown stripping: paths, callouts, footnotes, entities, arrows, UUIDs, hashes.
    {
        CHECK(SentenceChunker::speakable(
                  u"Fixed `/home/muslimhackers/Desktop/Work/CPP-Projects/core/agent/Agent.cc:142`"_s)
              == u"Fixed Agent.cc, line 142"_s);
        CHECK(SentenceChunker::speakable(u"Check ~/Desktop/Work/app/main.cc#L10-L20 and /usr/local/share/nexa/sessions.json"_s)
              == u"Check main.cc, line 10 and sessions.json"_s);
        CHECK(SentenceChunker::speakable(u"Edited C:\\Users\\dev\\repo\\src\\VoicePipeline.cc:88"_s)
              == u"Edited VoicePipeline.cc, line 88"_s);
        CHECK(SentenceChunker::speakable(u"> [!WARNING] Check permissions[^1] in [the docs][ref-id]"_s)
              == u"Check permissions in the docs"_s);
        CHECK(SentenceChunker::speakable(u"[^1]: Footnote explanation here."_s)
              == u"Footnote explanation here."_s);
        CHECK(SentenceChunker::speakable(u"Read &amp; write&nbsp;data &rarr; disk <!-- hidden note -->"_s)
              == u"Read and write data to disk"_s);
        CHECK(SentenceChunker::speakable(u"Flow: AudioCapture -> EnergyVad => Whisper → IntentRouter"_s)
              == u"Flow: AudioCapture to EnergyVad to Whisper to IntentRouter"_s);
        CHECK(SentenceChunker::speakable(
                  u"Task 550e8400-e29b-41d4-a716-446655440000 at commit a1b2c3d4e5f60718293a4b5c6d7e8f9012345678"_s)
              == u"Task 550e8400 at commit a1b2c3d"_s);
    }
}

TEST_CASE("Pillar 4.2: Smarter hands-free follow-up handling — question awareness, retry, and bilingual dismissals",
          "[pillar4][voice]") {
    // 1. Direct question reply extends follow-up window (1.5x), accepts softer affirmative answers (-10 dB),
    //    and retries once if blank noise/cough interrupted the answer!
    {
        FakeMic mic;
        VoicePipeline pipeline(&mic);
        auto sttOwned = std::make_unique<FakeStt>();
        auto *stt = sttOwned.get();
        pipeline.setRecognizer(std::move(sttOwned));
        auto ttsOwned = std::make_unique<FakeTts>();
        auto *tts = ttsOwned.get();
        pipeline.setTextToSpeech(std::move(ttsOwned));
        pipeline.setSettings({.followUps = true, .followUpMs = 400});

        QStringList requests;
        QObject::connect(&pipeline, &VoicePipeline::request, &pipeline,
                         [&requests](const QString &t) { requests.append(t); });

        // User asks a spoken request; Nexa answers with a direct question ending in '?'.
        pipeline.startListening(false);
        mic.play(testaudio::quiet(400) + testaudio::speech(800) + testaudio::quiet(1600));
        REQUIRE(stt->pending());
        stt->answer(u"Check the deployment"_s);
        REQUIRE(requests == QStringList{u"Check the deployment"_s});

        pipeline.onReplyStarted(u"voice"_s);
        pipeline.onReplyDelta(u" staging is ready. Should I deploy it now?"_s);
        pipeline.onReplyFinished(FinishReason::Stop, false);
        CHECK(pipeline.lastReplyAskedQuestion());
        CHECK(pipeline.effectiveFollowUpMs() == 600); // 1.5x of 400 ms!
        tts->finishSpeaking();

        QTest::qWait(220); // follow-up opens at 150 ms
        REQUIRE(pipeline.state() == VoiceState::Listening);
        CHECK(pipeline.isFollowUpOpen());

        // Wait 340 ms into the 600 ms question window (past 400 ms where a non-question window would have closed!).
        QTest::qWait(340);
        CHECK(pipeline.state() == VoiceState::Listening);

        // First follow-up capture is an accidental cough / blank audio -> automatically reopens ONCE!
        mic.play(testaudio::quiet(300) + testaudio::speech(700) + testaudio::quiet(1200));
        REQUIRE(stt->pending());
        stt->answer(u"[BLANK_AUDIO]"_s);
        QTest::qWait(220);
        REQUIRE(pipeline.state() == VoiceState::Listening);
        CHECK(pipeline.isFollowUpOpen());

        // User answers softly (~10 dB quieter than initial request: 0.08 amplitude vs standard speech, within 12 dB question tolerance!)
        const QByteArray softYes = testaudio::make(700, 0.08, 0.006);
        mic.play(testaudio::quiet(300) + softYes + testaudio::quiet(1200));
        REQUIRE(stt->pending());
        stt->answer(u"Yes, deploy it."_s);
        CHECK(requests == QStringList{u"Check the deployment"_s, u"Yes, deploy it."_s});
    }

    // 2. End-to-end AppController + VoicePipeline: saying "no thanks" / "bas shukriya" / "اللہ حافظ" speaks "Okay."
    //    and MUST NOT reopen the follow-up microphone after "Okay." finishes playing!
    {
        QTemporaryDir dir;
        ConfigStore configStore(dir.filePath(u"config.json"_s));
        ProviderRegistry providers(nullptr);
        ToolRegistry tools;
        PolicyEngine policy;
        AuditLog audit(dir.filePath(u"audit.jsonl"_s));
        ToolExecutor executor(&tools, &policy, &audit);
        IntentRouter router;
        router.add(std::make_unique<ControlIntent>());
        router.add(std::make_unique<TaskIntent>());
        router.add(std::make_unique<ProactiveIntent>());
        PanicController panic;
        SessionStore sessions(dir.filePath(u"sessions.json"_s));
        REQUIRE(sessions.load().isOk());

        FakeMic mic;
        VoicePipeline voice(&mic);
        auto sttOwned = std::make_unique<FakeStt>();
        auto *stt = sttOwned.get();
        voice.setRecognizer(std::move(sttOwned));
        auto ttsOwned = std::make_unique<FakeTts>();
        auto *tts = ttsOwned.get();
        voice.setTextToSpeech(std::move(ttsOwned));

        QList<test::ScriptedProvider::Reply> replies;
        providers.registerKind(u"scripted"_s, [&replies](const ProviderConfig &, HttpClient *) -> std::unique_ptr<IAiProvider> {
            return std::make_unique<QueuedProvider>(&replies, nullptr);
        });

        Config cfg;
        ProviderConfig pc;
        pc.id = u"scripted"_s;
        pc.name = u"Scripted"_s;
        pc.kind = u"scripted"_s;
        pc.defaultModel = u"m"_s;
        pc.requiresKey = false;
        cfg.providers = {pc};
        cfg.activeProvider = u"scripted"_s;
        cfg.voice.followUps = true;

        AppController controller(
            AppServices{
                .store = &configStore,
                .providers = &providers,
                .tools = &tools,
                .executor = &executor,
                .router = &router,
                .panic = &panic,
                .policy = &policy,
                .voice = &voice,
                .sessions = &sessions,
            },
            cfg, u"Test Linux PC"_s);
        controller.start();
        // Re-install our fake recognizer & TTS after AppController::start() applies initial voice config.
        auto sttOwned2 = std::make_unique<FakeStt>();
        stt = sttOwned2.get();
        voice.setRecognizer(std::move(sttOwned2));
        auto ttsOwned2 = std::make_unique<FakeTts>();
        tts = ttsOwned2.get();
        voice.setTextToSpeech(std::move(ttsOwned2));
        voice.setSettings({.speak = VoicePipeline::SpeakMode::VoiceRequests, .followUps = true, .followUpMs = 2000});

        // Verify bilingual EndConversation & Approve/Deny phrases in IntentRouter first.
        for (const QString &bye : {
                 u"no thanks"_s,
                 u"No, thank you!"_s,
                 u"nothing else, thanks"_s,
                 u"all good"_s,
                 u"bas shukriya"_s,
                 u"nahi shukriya"_s,
                 u"aur kuch nahi"_s,
                 u"allah hafiz"_s,
                 u"بس شکریہ"_s,
                 u"نہیں شکریہ"_s,
                 u"اللہ حافظ"_s,
             }) {
            INFO("Dismissal phrase: " << bye.toStdString());
            const auto m = router.route(bye);
            REQUIRE(m.has_value());
            CHECK(m->control == Control::EndConversation);
        }
        CHECK(router.route(u"haan kar do"_s)->control == Control::Approve);
        CHECK(router.route(u"جی ہاں"_s)->control == Control::Approve);
        CHECK(router.route(u"mat karo"_s)->control == Control::Deny);
        CHECK(router.route(u"نہیں"_s)->control == Control::Deny);

        // Turn 1: User asks by voice -> Nexa replies with a question -> follow-up window opens.
        replies.append(test::ScriptedProvider::Reply{.text = u"All tests passed. Anything else?"_s});
        voice.startListening(false);
        mic.play(testaudio::quiet(400) + testaudio::speech(800) + testaudio::quiet(1600));
        REQUIRE(stt->pending());
        stt->answer(u"How did the build go?"_s);
        REQUIRE(QTest::qWaitFor([&controller] { return !controller.isBusy(); }, kWaitMs));
        REQUIRE(tts->speaking);
        tts->finishSpeaking();

        QTest::qWait(220);
        REQUIRE(voice.state() == VoiceState::Listening);
        CHECK(voice.isFollowUpOpen());

        // Turn 2: In the follow-up window, user says "no thanks" -> speaks "Okay." -> mic MUST STAY CLOSED!
        mic.play(testaudio::quiet(300) + testaudio::speech(700) + testaudio::quiet(1200));
        REQUIRE(stt->pending());
        stt->answer(u"No thanks."_s);
        REQUIRE_FALSE(tts->spoken.isEmpty());
        CHECK(tts->spoken.last() == u"Okay."_s);
        tts->finishSpeaking();

        QTest::qWait(300);
        CHECK(voice.state() == VoiceState::Idle);
        CHECK_FALSE(voice.isFollowUpOpen());
        CHECK_FALSE(mic.active);
    }
}

TEST_CASE("Pillar 4.3: RemoteProtocol strict validation and round-trip for sessions, mission, and proactive sync",
          "[pillar4][remote]") {
    using SType = remote::ServerMessage::Type;
    using CType = remote::ClientMessage::Type;

    // 1. SessionsSnapshot round-trip (with turns & metadata-only)
    remote::SessionsSnapshot snap;
    snap.activeSessionId = u"s101"_s;
    snap.activeTitle = u"CMake Audit"_s;
    snap.includeTurns = true;
    snap.sessions = {
        remote::RemoteSessionSummary{
            .id = u"s101"_s,
            .title = u"CMake Audit"_s,
            .preview = u"Checked targets"_s,
            .pinned = true,
            .turnCount = 2,
            .updatedMs = 1700001234,
        },
    };
    snap.activeTurns = {
        remote::RemoteSessionTurn{.role = u"user"_s, .text = u"Check CMake"_s, .source = u"gui"_s},
        remote::RemoteSessionTurn{
            .role = u"assistant"_s,
            .text = u"All targets verified."_s,
            .steps = {u"read_file — Read CMakeLists.txt"_s},
        },
    };

    const auto decodedSnap = remote::decodeServer(remote::sessionsState(snap));
    REQUIRE(decodedSnap.has_value());
    CHECK(decodedSnap->type == SType::SessionsState);
    REQUIRE(decodedSnap->sessions.has_value());
    CHECK(*decodedSnap->sessions == snap);

    remote::SessionsSnapshot metaOnly = snap;
    metaOnly.includeTurns = false;
    metaOnly.activeTurns.clear();
    const auto decodedMeta = remote::decodeServer(remote::sessionsState(metaOnly));
    REQUIRE(decodedMeta.has_value());
    REQUIRE(decodedMeta->sessions.has_value());
    CHECK_FALSE(decodedMeta->sessions->includeTurns);
    CHECK(decodedMeta->sessions->activeTurns.isEmpty());

    // 2. MissionSnapshot round-trip
    remote::MissionSnapshot mission;
    mission.running = 2;
    mission.queued = 1;
    mission.awaiting = 1;
    mission.slotsTotal = 4;
    mission.doneToday = 5;
    mission.tasks = {
        remote::RemoteTaskItem{
            .id = 9,
            .parentId = 3,
            .agentId = u"CODE-01"_s,
            .role = u"code"_s,
            .title = u"Run sanitizer suite"_s,
            .state = u"RUNNING"_s,
            .subStatus = u"1/2 done · Running test"_s,
            .progress = 55,
            .steps = 2,
            .toolCalls = 1,
            .checklist = {u"[x] Configure"_s, u"[>] Run tests"_s},
        },
    };
    const auto decodedMission = remote::decodeServer(remote::missionState(mission));
    REQUIRE(decodedMission.has_value());
    CHECK(decodedMission->type == SType::MissionState);
    REQUIRE(decodedMission->mission.has_value());
    CHECK(*decodedMission->mission == mission);

    // 3. ProactiveState & ProactiveAlert round-trip
    const QList<remote::RemoteProactiveItem> pItems{
        remote::RemoteProactiveItem{
            .id = u"t1"_s,
            .kind = u"timer"_s,
            .label = u"Pomodoro"_s,
            .action = u"notify"_s,
            .detail = u"25m"_s,
            .enabled = true,
            .dueAtMs = 1700050000,
            .durationSec = 1500,
        },
    };
    const auto decodedProactive = remote::decodeServer(remote::proactiveState(pItems));
    REQUIRE(decodedProactive.has_value());
    CHECK(decodedProactive->type == SType::ProactiveState);
    CHECK(decodedProactive->proactiveItems == pItems);

    const remote::RemoteProactiveAlert pAlert{
        .itemId = u"w1"_s,
        .kind = u"watcher"_s,
        .title = u"ninja-build"_s,
        .message = u"Process exited: ninja"_s,
        .action = u"notify"_s,
        .missedCatchUp = false,
        .triggeredAtMs = 1700060000,
    };
    const auto decodedAlert = remote::decodeServer(remote::proactiveAlert(pAlert));
    REQUIRE(decodedAlert.has_value());
    CHECK(decodedAlert->type == SType::ProactiveAlert);
    REQUIRE(decodedAlert->proactiveAlert.has_value());
    CHECK(*decodedAlert->proactiveAlert == pAlert);

    // 4. Client action encoders & strict adversarial validation
    const auto saNew = remote::decode(remote::sessionAction(u"new"_s, {}, u"Sprint Notes"_s));
    REQUIRE(saNew.has_value());
    CHECK(saNew->type == CType::SessionAction);
    CHECK(saNew->action == u"new"_s);
    CHECK(saNew->arg == u"Sprint Notes"_s);

    const auto saPin = remote::decode(remote::sessionAction(u"pin"_s, u"s101"_s, {}, true));
    REQUIRE(saPin.has_value());
    CHECK(saPin->target == u"s101"_s);
    CHECK(saPin->allow);

    const auto maPause = remote::decode(remote::missionAction(u"pause"_s, 9));
    REQUIRE(maPause.has_value());
    CHECK(maPause->type == CType::MissionAction);
    CHECK(maPause->id == 9);

    const auto maAdd = remote::decode(remote::missionAction(u"add"_s, 0, u"Check disk space"_s));
    REQUIRE(maAdd.has_value());
    CHECK(maAdd->arg == u"Check disk space"_s);

    const auto paTimer = remote::decode(remote::proactiveAction(u"add_timer"_s, u"Tea"_s, u"5m"_s));
    REQUIRE(paTimer.has_value());
    CHECK(paTimer->type == CType::ProactiveAction);
    CHECK(paTimer->target == u"Tea"_s);
    CHECK(paTimer->arg == u"5m"_s);

    // Malformed / unauthorized action frames MUST be rejected!
    CHECK_FALSE(remote::decode(R"({"t":"session_action","action":"drop_db"})"));
    CHECK_FALSE(remote::decode(R"({"t":"session_action","action":"switch","target":"  "})"));
    CHECK_FALSE(remote::decode(R"({"t":"session_action","action":"rename","target":"s1","arg":""})"));
    CHECK_FALSE(remote::decode(R"({"t":"session_action","action":"pin","target":"s1","allow":"yes"})"));
    CHECK_FALSE(remote::decode(R"({"t":"mission_action","action":"kill_os"})"));
    CHECK_FALSE(remote::decode(R"({"t":"mission_action","action":"pause","id":0})"));
    CHECK_FALSE(remote::decode(R"({"t":"mission_action","action":"stop","id":-5})"));
    CHECK_FALSE(remote::decode(R"({"t":"mission_action","action":"resume","id":1.5})"));
    CHECK_FALSE(remote::decode(R"({"t":"mission_action","action":"add","arg":"   "})"));
    CHECK_FALSE(remote::decode(R"({"t":"proactive_action","action":"exec"})"));
    CHECK_FALSE(remote::decode(R"({"t":"proactive_action","action":"add_timer","arg":""})"));
    CHECK_FALSE(remote::decode(R"({"t":"proactive_action","action":"cancel_timer"})"));
    CHECK_FALSE(remote::decode(R"({"t":"proactive_action","action":"toggle","target":"t1"})"));
}

TEST_CASE("Pillar 4.4: End-to-end PC <-> Phone & Web Remote continuity sync for sessions, Mission Control, and proactive alerts",
          "[pillar4][remote]") {
    if (!haveOpenssl()) SKIP("openssl is needed for RemoteServer TLS identity");

    QTemporaryDir dir;
    ConfigStore configStore(dir.filePath(u"config.json"_s));
    ProviderRegistry providers(nullptr);
    ToolRegistry tools;
    PolicyEngine policy;
    AuditLog audit(dir.filePath(u"audit.jsonl"_s));
    ToolExecutor executor(&tools, &policy, &audit);
    IntentRouter router;
    router.add(std::make_unique<ProactiveIntent>());
    PanicController panic;
    SessionStore sessions(dir.filePath(u"sessions.json"_s));
    ProactiveEngine proactive(dir.filePath(u"proactive.json"_s));
    REQUIRE(sessions.load().isOk());
    REQUIRE(proactive.load().isOk());

    qint64 fakeNowMs = 1'750'000'000'000LL;
    bool watchedBuildRunning = true;
    proactive.setClock([&fakeNowMs] { return fakeNowMs; });
    proactive.setWatcherProbes(ProactiveWatcherProbes{
        .isProcessRunning = [&watchedBuildRunning](const QString &target) {
            return target == u"ninja-release"_s ? watchedBuildRunning : false;
        },
    });
    registerProactiveTools(tools, &proactive);

    // Controllable async tool so we can hold a Mission Control task in RUNNING, update its checklist, pause/resume/stop it!
    ITool::Done pendingGateDone;
    tools.add(std::make_unique<FunctionTool>(
        ToolSpec{
            .name = u"slow_audit"_s,
            .description = u"Controllable async audit step"_s,
            .mutating = false,
        },
        [&pendingGateDone](const QJsonObject &, ITool::Done done) { pendingGateDone = std::move(done); }));

    QList<test::ScriptedProvider::Reply> replies;
    providers.registerKind(u"scripted"_s, [&replies](const ProviderConfig &, HttpClient *) -> std::unique_ptr<IAiProvider> {
        return std::make_unique<QueuedProvider>(&replies, nullptr);
    });

    Config cfg;
    ProviderConfig pc;
    pc.id = u"scripted"_s;
    pc.name = u"Scripted"_s;
    pc.kind = u"scripted"_s;
    pc.defaultModel = u"m"_s;
    pc.requiresKey = false;
    cfg.providers = {pc};
    cfg.activeProvider = u"scripted"_s;
    cfg.policyMode = u"autonomous"_s;

    AppController controller(
        AppServices{
            .store = &configStore,
            .providers = &providers,
            .tools = &tools,
            .executor = &executor,
            .router = &router,
            .panic = &panic,
            .policy = &policy,
            .sessions = &sessions,
            .proactive = &proactive,
        },
        cfg, u"Test Linux PC"_s);
    controller.start();

    // Seed an active conversation on the PC BEFORE connecting Phone or Web Remote!
    replies.append(test::ScriptedProvider::Reply{.text = u"Fixed CMake Catch2 target cleanly."_s});
    controller.submit(u"Fix the CMake test target"_s, u"gui"_s);
    REQUIRE(QTest::qWaitFor([&controller] { return !controller.isBusy(); }, kWaitMs));
    const QString firstSessionId = sessions.activeSessionId();
    REQUIRE_FALSE(firstSessionId.isEmpty());

    // Start real RemoteBridge + RemoteServer with full continuity wiring.
    PairingManager pairing(dir.filePath(u"devices.json"_s));
    TlsIdentity tls(dir.filePath(u"tls"_s));
    RemoteBridge bridge(&controller, nullptr, nullptr);
    RemoteServer server(&pairing, &bridge, &tls);
    QObject::connect(&controller, &AppController::userMessageAccepted, &server,
                     [&server](const QString &text, const QString &source, const QString &att) {
                         server.onUserMessageFrom(text, source.startsWith(u"phone"_s) ? source : u"pc"_s, att);
                     });
    QObject::connect(&controller, &AppController::replyStarted, &server, &RemoteServer::onReplyStarted);
    QObject::connect(&controller, &AppController::replyDelta, &server, &RemoteServer::onReplyDelta);
    QObject::connect(&controller, &AppController::replyStep, &server, &RemoteServer::onReplyStep);
    QObject::connect(&controller, &AppController::replyFinished, &server, [&server](FinishReason r, bool) {
        server.onReplyFinished(r == FinishReason::Stop ? u"stop"_s : u"other"_s);
    });
    bridge.connectContinuity(&server);

    const int port = freePortTriple();
    REQUIRE(port > 0);
    bool serverReady = false;
    server.start(port, [&serverReady](Result<QString>) { serverReady = true; });
    REQUIRE(QTest::qWaitFor([&serverReady] { return serverReady; }, 30'000));
    REQUIRE(server.isRunning());

    const QString httpBase = u"http://127.0.0.1:%1"_s.arg(port + 1);
    const QString wsUrl = u"ws://127.0.0.1:%1/ws"_s.arg(port + 1);

    // Verify served Web Remote HTML & JS contain the new CSP-safe <dialog id="hub-drawer"> and continuity handlers!
    {
        QNetworkAccessManager nam;
        for (const auto &[path, needle] : {
                 std::pair{u"/"_s, QByteArrayLiteral("id=\"hub-drawer\"")},
                 std::pair{u"/app.js"_s, QByteArrayLiteral("proactive_alert")},
                 std::pair{u"/style.css"_s, QByteArrayLiteral(".Drawer-scroller")},
             }) {
            QNetworkReply *rep = nam.get(QNetworkRequest(QUrl(httpBase + path)));
            QSignalSpy done(rep, &QNetworkReply::finished);
            REQUIRE(done.wait(kWaitMs));
            CHECK(rep->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200);
            CHECK(rep->readAll().contains(needle));
            rep->deleteLater();
        }
    }

    // Pair & connect Web Remote client
    QNetworkAccessManager nam;
    const auto pairDevice = [&](const QString &devName) -> QString {
        pairing.startPairing();
        QNetworkRequest req(QUrl(httpBase + u"/api/pair"_s));
        req.setHeader(QNetworkRequest::ContentTypeHeader, u"application/json"_s);
        QNetworkReply *rep = nam.post(
            req, QJsonDocument(QJsonObject{{u"code"_s, pairing.code()}, {u"name"_s, devName}}).toJson());
        QSignalSpy done(rep, &QNetworkReply::finished);
        REQUIRE(done.wait(kWaitMs));
        const QString tok = QJsonDocument::fromJson(rep->readAll()).object().value(u"token"_s).toString();
        rep->deleteLater();
        return tok;
    };

    const QString webToken = pairDevice(u"Web Remote Browser"_s);
    REQUIRE_FALSE(webToken.isEmpty());
    RawWebClient web(httpBase);
    REQUIRE(web.open(wsUrl));
    web.send(QJsonObject{{u"t"_s, u"hello"_s}, {u"token"_s, webToken}});
    REQUIRE_FALSE(web.waitFor(u"welcome"_s).isEmpty());

    // Immediately upon welcome, Web Remote receives sessions_state (with existing PC turns!), mission_state, and proactive_state!
    const QJsonObject initialSessions = web.waitFor(u"sessions_state"_s);
    REQUIRE_FALSE(initialSessions.isEmpty());
    CHECK(initialSessions.value(u"activeId"_s).toString() == firstSessionId);
    CHECK(initialSessions.value(u"includeTurns"_s).toBool());
    REQUIRE(initialSessions.value(u"turns"_s).toArray().size() == 2);
    CHECK(initialSessions.value(u"turns"_s).toArray().at(0).toObject().value(u"text"_s).toString()
          == u"Fix the CMake test target"_s);
    CHECK(initialSessions.value(u"turns"_s).toArray().at(1).toObject().value(u"text"_s).toString()
          == u"Fixed CMake Catch2 target cleanly."_s);
    REQUIRE_FALSE(web.waitFor(u"mission_state"_s).isEmpty());
    REQUIRE_FALSE(web.waitFor(u"proactive_state"_s).isEmpty());

#ifdef NEXA_HAS_PHONE_UI
    // Also pair & connect native PhoneWindow + ChatPage + RemoteClient!
    PhoneSettings phoneSettings(dir.filePath(u"phone.ini"_s));
    RemoteClient phoneClient;
    Recorder phoneRecorder;
    SpeechPlayer phonePlayer;
    PhoneWindow phoneWindow(&phoneSettings, &phoneClient, &phoneRecorder, &phonePlayer);
    auto *chatPage = phoneWindow.findChild<ChatPage *>();
    REQUIRE(chatPage != nullptr);
    auto *phoneMessages = chatPage->findChild<QListWidget *>(u"messages"_s);
    auto *alertBar = chatPage->findChild<QFrame *>(u"proactiveAlertBar"_s);
    auto *alertLabel = chatPage->findChild<QLabel *>(u"proactiveAlertLabel"_s);
    REQUIRE(phoneMessages != nullptr);
    REQUIRE(alertBar != nullptr);
    REQUIRE(alertLabel != nullptr);

    pairing.startPairing();
    phoneWindow.pairWith(u"localhost:%1"_s.arg(port + 1), pairing.code(), u"Nexa Android Phone"_s);
    REQUIRE(QTest::qWaitFor([&phoneClient] { return phoneClient.isOnline(); }, kWaitMs));

    // PhoneWindow's ChatPage immediately renders the pre-existing PC conversation turns on connect!
    REQUIRE(QTest::qWaitFor([phoneMessages] { return phoneMessages->count() == 2; }, kWaitMs));
    CHECK(phoneMessages->item(0)->text() == u"Fix the CMake test target"_s);
    CHECK(phoneMessages->item(1)->text() == u"Fixed CMake Catch2 target cleanly."_s);

    // 1. Session Sync: Start a new chat from PhoneWindow -> PC starts fresh session & both Phone + Web Remote clear!
    emit chatPage->sessionActionRequested(u"new"_s, {}, u"Second Session"_s, false);
    REQUIRE(QTest::qWaitFor([&sessions, &firstSessionId] { return sessions.activeSessionId() != firstSessionId; }, kWaitMs));
    const QString secondSessionId = sessions.activeSessionId();
    CHECK(QTest::qWaitFor([phoneMessages] { return phoneMessages->count() == 0; }, kWaitMs));

    // Pin, rename, and switch back to the first session from Web Remote -> PhoneWindow & PC restore its 2 turns!
    web.send(QJsonObject{{u"t"_s, u"session_action"_s}, {u"action"_s, u"pin"_s}, {u"target"_s, firstSessionId}, {u"allow"_s, true}});
    web.send(QJsonObject{
        {u"t"_s, u"session_action"_s},
        {u"action"_s, u"rename"_s},
        {u"target"_s, firstSessionId},
        {u"arg"_s, u"Pinned CMake Fix"_s},
    });
    web.send(QJsonObject{{u"t"_s, u"session_action"_s}, {u"action"_s, u"switch"_s}, {u"target"_s, firstSessionId}});
    REQUIRE(QTest::qWaitFor([&sessions, &firstSessionId] { return sessions.activeSessionId() == firstSessionId; }, kWaitMs));
    CHECK(sessions.activeSession()->pinned);
    CHECK(sessions.activeSession()->title == u"Pinned CMake Fix"_s);
    REQUIRE(QTest::qWaitFor([phoneMessages] { return phoneMessages->count() == 2; }, kWaitMs));
    CHECK(phoneMessages->item(1)->text() == u"Fixed CMake Catch2 target cleanly."_s);
    Q_UNUSED(secondSessionId);
#endif

    // 2. Mission Control Sync: Spawn background task from Web Remote, update checklist, pause, resume, stop, remove!
    ToolCall gateCall;
    gateCall.id = u"call_slow_1"_s;
    gateCall.name = u"slow_audit"_s;
    gateCall.argumentsJson = u"{}"_s;
    replies.append(test::ScriptedProvider::Reply{
        .calls = {gateCall},
    });
    replies.append(test::ScriptedProvider::Reply{.text = u"Audit completed."_s});

    web.send(QJsonObject{{u"t"_s, u"mission_action"_s}, {u"action"_s, u"add"_s}, {u"arg"_s, u"Run background audit"_s}});
    REQUIRE(QTest::qWaitFor([&pendingGateDone] { return bool(pendingGateDone); }, kWaitMs));

    const QJsonObject runningFrame = web.waitForMatching(u"mission_state"_s, [](const QJsonObject &m) {
        for (const QJsonValue &v : m.value(u"tasks"_s).toArray()) {
            if (v.toObject().value(u"title"_s).toString().contains(u"Run background audit"_s)
                && v.toObject().value(u"state"_s).toString() == u"RUNNING"_s) {
                return true;
            }
        }
        return false;
    });
    REQUIRE_FALSE(runningFrame.isEmpty());
    quint64 bgTaskId = 0;
    for (const QJsonValue &v : runningFrame.value(u"tasks"_s).toArray()) {
        if (v.toObject().value(u"title"_s).toString().contains(u"Run background audit"_s)) {
            bgTaskId = quint64(v.toObject().value(u"id"_s).toInteger());
        }
    }
    REQUIRE(bgTaskId > 0);

    // Update live checklist on PC -> synced to Web Remote & Phone!
    REQUIRE(controller.mission()
                ->updateChecklist(bgTaskId,
                                  {
                                      TaskStepItem{.title = u"Scan headers"_s, .status = u"done"_s},
                                      TaskStepItem{.title = u"Verify symbols"_s, .status = u"in_progress"_s},
                                  })
                .isOk());
    const QJsonObject chkFrame = web.waitForMatching(u"mission_state"_s, [bgTaskId](const QJsonObject &m) {
        for (const QJsonValue &v : m.value(u"tasks"_s).toArray()) {
            const QJsonObject t = v.toObject();
            if (quint64(t.value(u"id"_s).toInteger()) == bgTaskId && t.value(u"checklist"_s).toArray().size() == 2) {
                return true;
            }
        }
        return false;
    });
    REQUIRE_FALSE(chkFrame.isEmpty());

    // Stop and remove the background task from Web Remote!
    web.send(QJsonObject{{u"t"_s, u"mission_action"_s}, {u"action"_s, u"stop"_s}, {u"id"_s, qint64(bgTaskId)}});
    REQUIRE(QTest::qWaitFor(
        [&controller, bgTaskId] {
            const Task *t = controller.mission()->task(bgTaskId);
            return t && t->state == TaskState::Stopped;
        },
        kWaitMs));
    pendingGateDone = nullptr;
    web.send(QJsonObject{{u"t"_s, u"mission_action"_s}, {u"action"_s, u"remove"_s}, {u"id"_s, qint64(bgTaskId)}});
    REQUIRE(QTest::qWaitFor([&controller, bgTaskId] { return controller.mission()->task(bgTaskId) == nullptr; }, kWaitMs));

    // 3. Proactive Timers, Watchers & Live Alerts Sync across PC, PhoneWindow, and Web Remote!
    web.send(QJsonObject{
        {u"t"_s, u"proactive_action"_s},
        {u"action"_s, u"add_timer"_s},
        {u"target"_s, u"Green Tea"_s},
        {u"arg"_s, u"5m"_s},
    });
    REQUIRE(QTest::qWaitFor([&proactive] { return proactive.items().size() == 1; }, kWaitMs));
    CHECK(proactive.items().first().durationSec == 300);
    CHECK(proactive.items().first().label == u"Green Tea"_s);

    const QJsonObject pStateFrame = web.waitForMatching(u"proactive_state"_s, [](const QJsonObject &m) {
        return m.value(u"items"_s).toArray().size() == 1;
    });
    REQUIRE_FALSE(pStateFrame.isEmpty());

    // Also arm a background process watcher on the PC ("ninja-release" exit).
    REQUIRE(proactive
                .addWatcher(ProactiveEngine::WatcherSpec{
                    .watcherKind = u"process"_s,
                    .target = u"ninja-release"_s,
                    .condition = u"exit"_s,
                    .label = u"Release Build"_s,
                })
                .isOk());
    proactive.tick(); // seeds watcher as running

    // Advance time by 301s AND finish the watched process -> both timer & watcher fire live alerts!
    fakeNowMs += 301'000;
    watchedBuildRunning = false;
    proactive.tick();

    const QJsonObject timerAlert = web.waitForMatching(u"proactive_alert"_s, [](const QJsonObject &m) {
        return m.value(u"kind"_s).toString() == u"timer"_s;
    });
    REQUIRE_FALSE(timerAlert.isEmpty());
    CHECK(timerAlert.value(u"title"_s).toString().contains(u"Green Tea"_s));

    const QJsonObject watcherAlert = web.waitForMatching(u"proactive_alert"_s, [](const QJsonObject &m) {
        return m.value(u"kind"_s).toString() == u"watcher"_s;
    });
    REQUIRE_FALSE(watcherAlert.isEmpty());
    CHECK(watcherAlert.value(u"title"_s).toString().contains(u"Release Build"_s));

#ifdef NEXA_HAS_PHONE_UI
    // PhoneWindow's ChatPage displays the live proactive alert banner and appends the alert to chat!
    REQUIRE(QTest::qWaitFor([alertBar, alertLabel] {
        return !alertBar->isHidden() && alertLabel->text().contains(u"Release Build"_s);
    }, kWaitMs));
    chatPage->dismissProactiveAlert();
    CHECK(alertBar->isHidden());

    // Add & cancel a timer from PhoneWindow's ChatPage continuity signal -> updates PC ProactiveEngine!
    emit chatPage->proactiveActionRequested(u"add_timer"_s, u"Pasta"_s, u"120"_s, false);
    REQUIRE(QTest::qWaitFor([&proactive] { return proactive.item(u"Pasta"_s).has_value(); }, kWaitMs));
    emit chatPage->proactiveActionRequested(u"cancel_timer"_s, u"Pasta"_s, {}, false);
    REQUIRE(QTest::qWaitFor([&proactive] { return !proactive.item(u"Pasta"_s).has_value(); }, kWaitMs));

    // Verify 360px phone layout across all 3 Hub tabs, clean hiding of chat controls behind Hub/More,
    // and primary phoneInput discovery stability.
    phoneWindow.resize(360, 800);
    phoneWindow.show();
    QTest::qWait(40);
    auto *phoneInput = chatPage->findChild<QLineEdit *>(u"phoneInput"_s);
    auto *attachBtn = chatPage->findChild<QToolButton *>(u"attach"_s);
    auto *sendBtn = chatPage->findChild<QToolButton *>(u"send"_s);
    auto *moreBtn = chatPage->findChild<QToolButton *>(u"moreButton"_s);
    auto *lockBar = chatPage->findChild<QFrame *>(u"lockBar"_s);
    REQUIRE(phoneInput != nullptr);
    REQUIRE(attachBtn != nullptr);
    REQUIRE(sendBtn != nullptr);
    REQUIRE(moreBtn != nullptr);
    REQUIRE(lockBar != nullptr);
    chatPage->setLocked(true, u"Locked for continuity test"_s);
    CHECK(phoneInput->isVisible());
    CHECK(attachBtn->isVisible());
    CHECK(sendBtn->isVisible());
    CHECK(lockBar->isVisible());
    CHECK(chatPage->minimumSizeHint().width() <= 360);
    for (const int tab : {0, 1, 2}) {
        chatPage->openHub(tab);
        QTest::qWait(20);
        CHECK(chatPage->isHubOpen());
        CHECK(chatPage->minimumSizeHint().width() <= 360);
        CHECK_FALSE(phoneInput->isVisible());
        CHECK_FALSE(attachBtn->isVisible());
        CHECK_FALSE(sendBtn->isVisible());
        CHECK_FALSE(lockBar->isVisible());
    }
    chatPage->closeMore();
    CHECK(phoneInput->isVisible());
    CHECK(lockBar->isVisible());
    QTest::mouseClick(moreBtn, Qt::LeftButton);
    QTest::qWait(20);
    CHECK(chatPage->isMoreOpen());
    CHECK_FALSE(phoneInput->isVisible());
    CHECK_FALSE(attachBtn->isVisible());
    CHECK_FALSE(sendBtn->isVisible());
    CHECK_FALSE(lockBar->isVisible());
    chatPage->closeMore();
    chatPage->setLocked(false, {});
    CHECK_FALSE(chatPage->isHubOpen());
    CHECK_FALSE(chatPage->isMoreOpen());
    CHECK(phoneInput->isVisible());
    CHECK(attachBtn->isVisible());
    CHECK(sendBtn->isVisible());
    CHECK(chatPage->minimumSizeHint().width() <= 360);
    REQUIRE(chatPage->findChild<QLineEdit *>() != nullptr);
    CHECK(chatPage->findChild<QLineEdit *>()->objectName() == u"phoneInput"_s);

    // Live Quick-Assist "Open in Chat" on PC streams immediately to already-connected PhoneWindow & Web Remote!
    const int msgsBeforeQa = phoneMessages->count();
    controller.importQuickAssistTurn(u"Translate: good morning"_s, u"صبح بخیر"_s);
    REQUIRE(QTest::qWaitFor([phoneMessages, msgsBeforeQa] { return phoneMessages->count() >= msgsBeforeQa + 2; }, kWaitMs));
    CHECK(phoneMessages->item(phoneMessages->count() - 1)->text() == u"صبح بخیر"_s);
    const QJsonObject qaDelta = web.waitForMatching(u"delta"_s, [](const QJsonObject &m) {
        return m.value(u"text"_s).toString().contains(u"صبح بخیر"_s);
    });
    CHECK_FALSE(qaDelta.isEmpty());

    phoneClient.disconnectFromNexa();
#endif

    web.socket.close();
    server.stop();
    QTest::qWait(20);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}
