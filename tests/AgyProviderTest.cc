// core/ai/AgyProvider + AgySession against tests/fake-agy/agy (`agy acp`), a stand-in for Google's agy CLI.
// No real agy is ever started here.

#include "core/ProcessUtils.h"
#include "core/ai/AgyProvider.h"
#include "core/ai/ChatStream.h"
#include "core/ai/ProviderChain.h"
#include "core/ai/ProviderRegistry.h"

#include "QtStringMakers.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

#include <catch2/catch_test_macros.hpp>

#ifdef Q_OS_UNIX
#include <signal.h>
#endif

#include <optional>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

constexpr int kWaitMs = 10'000;

// A scratch folder, the fake's script, keyring and log in it, and the environment that points the fake there.
struct AgyRig {
    explicit AgyRig(const QJsonArray &script, const QString &signedInAs = u"Fake AI Pro"_s) {
        QFile file(dir.filePath(u"script.json"_s));
        REQUIRE(file.open(QIODevice::WriteOnly));
        file.write(QJsonDocument(script).toJson());
        qputenv("FAKE_AGY_SCRIPT", file.fileName().toUtf8());
        qputenv("FAKE_AGY_KEYRING", dir.filePath(u"keyring"_s).toUtf8());
        qputenv("FAKE_AGY_LOG", dir.filePath(u"log.jsonl"_s).toUtf8());
        if (!signedInAs.isEmpty()) {
            QFile keyring(dir.filePath(u"keyring"_s));
            REQUIRE(keyring.open(QIODevice::WriteOnly));
            keyring.write(signedInAs.toUtf8());
        }
    }
    ~AgyRig() {
        qunsetenv("FAKE_AGY_SCRIPT");
        qunsetenv("FAKE_AGY_KEYRING");
        qunsetenv("FAKE_AGY_LOG");
    }

    QList<QJsonObject> log(const QString &key) const {
        QList<QJsonObject> entries;
        QFile file(dir.filePath(u"log.jsonl"_s));
        if (!file.open(QIODevice::ReadOnly)) return entries;
        for (const QByteArray &line : file.readAll().split('\n')) {
            const QJsonObject entry = QJsonDocument::fromJson(line).object();
            if (entry.contains(key)) entries.append(entry);
        }
        return entries;
    }
    QStringList turns() const {
        QStringList result;
        for (const QJsonObject &entry : log(u"turn"_s)) result.append(entry.value(u"turn"_s).toString());
        return result;
    }
    QList<QJsonObject> acpCalls(const QString &method) const {
        QList<QJsonObject> result;
        for (const QJsonObject &entry : log(u"acp"_s)) {
            if (entry.value(u"acp"_s).toString() == method) result.append(entry);
        }
        return result;
    }
    qint64 pid(int start = 0) const {
        const QList<QJsonObject> starts = log(u"argv"_s);
        return start < starts.size() ? qint64(starts.at(start).value(u"pid"_s).toInteger()) : 0;
    }

#ifdef Q_OS_WIN
    static inline const QString kDefaultAgy = QStringLiteral(NEXA_TESTS_DIR "/fake-agy/agy.cmd");
#else
    static inline const QString kDefaultAgy = QStringLiteral(NEXA_TESTS_DIR "/fake-agy/agy");
#endif
    ProviderConfig config(const QString &program = kDefaultAgy, const QString &model = u"fake-fast"_s) const {
        return ProviderConfig{.id = u"agy"_s, .kind = kKindAgy, .name = u"agy"_s, .baseUrl = program,
                              .defaultModel = model, .requiresKey = false};
    }
    QString workingDir() const { return dir.filePath(u"work"_s); }

    QTemporaryDir dir;
};

struct Outcome {
    QString text;
    std::optional<FinishReason> finish;
    std::optional<Error> error;
};

ChatRequest ask(const QList<ChatMessage> &history) {
    QList<ChatMessage> messages{{.role = Role::System, .text = u"You are Nexa."_s}};
    messages += history;
    return ChatRequest{.messages = messages};
}
ChatMessage u(const QString &text) { return {.role = Role::User, .text = text}; }
ChatMessage a(const QString &text) { return {.role = Role::Assistant, .text = text}; }

Outcome run(AgyProvider &provider, const ChatRequest &request) {
    Outcome outcome;
    std::shared_ptr<ChatStream> stream = provider.chat(request);
    QObject::connect(stream.get(), &ChatStream::textDelta, [&](const QString &delta) { outcome.text += delta; });
    QObject::connect(stream.get(), &ChatStream::finished, [&](FinishReason reason) { outcome.finish = reason; });
    QObject::connect(stream.get(), &ChatStream::failed, [&](const Error &error) { outcome.error = error; });
    REQUIRE(QTest::qWaitFor([&] { return outcome.finish || outcome.error; }, kWaitMs));
    return outcome;
}

bool alive(qint64 pid) { return process::isAlive(pid); }

} // namespace

TEST_CASE("AgyProvider lists the models agy prints", "[agy]") {
    AgyRig rig({});
    AgyProvider provider(rig.config(), rig.workingDir());
    std::optional<Result<QStringList>> models;
    provider.listModels([&](Result<QStringList> result) { models = std::move(result); });
    REQUIRE(QTest::qWaitFor([&] { return models.has_value(); }, kWaitMs));
    REQUIRE(models->isOk());
    CHECK(models->value() == QStringList{u"fake-fast"_s, u"fake-smart"_s});
}

TEST_CASE("A first request starts agy acp with Nexa's instructions and streams the reply", "[agy]") {
    AgyRig rig({QJsonObject{{u"text"_s, u"Hello from agy"_s}}});
    AgyProvider provider(rig.config(), rig.workingDir());
    CHECK(provider.capabilities().streaming);
    CHECK_FALSE(provider.capabilities().nativeTools);
    CHECK(provider.capabilities().vision);

    const Outcome outcome = run(provider, ask({u(u"hello"_s)}));
    REQUIRE_FALSE(outcome.error);
    CHECK(outcome.finish == FinishReason::Stop);
    CHECK(outcome.text == u"Hello from agy"_s);

    const QList<QJsonObject> starts = rig.log(u"argv"_s);
    REQUIRE(starts.size() == 1);
    const QJsonArray argv = starts.first().value(u"argv"_s).toArray();
    REQUIRE(argv.size() == 1);
    CHECK(argv.first().toString() == u"acp"_s);
    CHECK(rig.acpCalls(u"initialize"_s).size() == 1);
    CHECK(rig.acpCalls(u"session/new"_s).size() == 1);
    const QList<QJsonObject> setModels = rig.acpCalls(u"session/set_model"_s);
    REQUIRE(setModels.size() == 1);
    CHECK(setModels.first().value(u"params"_s).toObject().value(u"modelId"_s).toString() == u"fake-fast"_s);

    REQUIRE(rig.turns().size() == 1);
    CHECK(rig.turns().first().startsWith(u"[Instructions from Nexa"_s));
    CHECK(rig.turns().first().contains(u"You are Nexa."_s));
    CHECK(rig.turns().first().endsWith(u"hello"_s));
}

TEST_CASE("The next request reuses the warm process and sends only the new turn", "[agy]") {
    AgyRig rig({QJsonObject{{u"text"_s, u"one"_s}}, QJsonObject{{u"text"_s, u"two"_s}}});
    AgyProvider provider(rig.config(), rig.workingDir());
    REQUIRE(run(provider, ask({u(u"first"_s)})).text == u"one"_s);
    const Outcome second = run(provider, ask({u(u"first"_s), a(u"one"_s), u(u"second"_s)}));
    CHECK(second.text == u"two"_s);
    CHECK(rig.log(u"argv"_s).size() == 1);
    CHECK(rig.acpCalls(u"session/new"_s).size() == 1);
    REQUIRE(rig.turns().size() == 2);
    CHECK(rig.turns().at(1) == u"second"_s);
}

TEST_CASE("A changed model closes the old session and starts a fresh one", "[agy]") {
    AgyRig rig({QJsonObject{{u"text"_s, u"one"_s}}, QJsonObject{{u"text"_s, u"two"_s}}});
    AgyProvider provider(rig.config(), rig.workingDir());
    REQUIRE(run(provider, ask({u(u"first"_s)})).text == u"one"_s);
    const qint64 firstPid = rig.pid(0);

    ChatRequest next = ask({u(u"first"_s), a(u"one"_s), u(u"second"_s)});
    next.model = u"fake-smart"_s;
    const Outcome second = run(provider, next);
    REQUIRE_FALSE(second.error);
    CHECK(second.text == u"two"_s);
    CHECK(rig.log(u"argv"_s).size() == 2);
    CHECK(QTest::qWaitFor([&] { return !alive(firstPid); }, kWaitMs));
    CHECK(rig.acpCalls(u"session/close"_s).size() == 1);
    const QList<QJsonObject> setModels = rig.acpCalls(u"session/set_model"_s);
    REQUIRE(setModels.size() == 2);
    CHECK(setModels.at(1).value(u"params"_s).toObject().value(u"modelId"_s).toString() == u"fake-smart"_s);
}

TEST_CASE("An empty model skips session/set_model and uses agy's own default", "[agy]") {
    AgyRig rig({QJsonObject{{u"text"_s, u"default ok"_s}}});
    AgyProvider provider(rig.config(AgyRig::kDefaultAgy, QString()), rig.workingDir());
    const Outcome outcome = run(provider, ask({u(u"hello"_s)}));
    REQUIRE_FALSE(outcome.error);
    CHECK(outcome.text == u"default ok"_s);
    CHECK(rig.acpCalls(u"session/set_model"_s).isEmpty());
}

TEST_CASE("agy takes images and sends the new turn's image as a base64 ACP image block", "[agy]") {
    AgyRig rig({QJsonObject{{u"text"_s, u"The square is green and the text is ZEBRA 7"_s}}});
    AgyProvider provider(rig.config(), rig.workingDir());
    CHECK(provider.capabilities().vision);
    CHECK(provider.takesImages(u"gemini-3.8-flash-high"_s) == std::optional<bool>(true));
    CHECK(provider.takesImages(QString()) == std::optional<bool>(true));

    const QByteArray jpegBytes = QByteArrayLiteral("\xff\xd8\xff\xe0" "fake-jpeg-data");
    ChatMessage userWithImage = u(u"What colour is the square?"_s);
    userWithImage.images = {ImageAttachment{jpegBytes, u"image/jpeg"_s}};
    const Outcome outcome = run(provider, ask({userWithImage}));
    REQUIRE_FALSE(outcome.error);
    CHECK(outcome.text == u"The square is green and the text is ZEBRA 7"_s);

    const QList<QJsonObject> loggedTurns = rig.log(u"turn"_s);
    REQUIRE(loggedTurns.size() == 1);
    CHECK(loggedTurns.first().value(u"images"_s).toInt() == 1);
    CHECK(loggedTurns.first().value(u"mimeTypes"_s).toArray() == QJsonArray{u"image/jpeg"_s});

    const QList<QJsonObject> prompts = rig.acpCalls(u"session/prompt"_s);
    REQUIRE(prompts.size() == 1);
    const QJsonArray blocks = prompts.first().value(u"params"_s).toObject().value(u"prompt"_s).toArray();
    REQUIRE(blocks.size() == 2);
    CHECK(blocks.at(0).toObject().value(u"type"_s).toString() == u"text"_s);
    CHECK(blocks.at(1).toObject().value(u"type"_s).toString() == u"image"_s);
    CHECK(blocks.at(1).toObject().value(u"mimeType"_s).toString() == u"image/jpeg"_s);
    CHECK(blocks.at(1).toObject().value(u"data"_s).toString() == QString::fromLatin1(jpegBytes.toBase64()));
}

TEST_CASE("agy reaching for its own tool is refused permission, gets one reminder, then fails naming the tool", "[agy]") {
    AgyRig rig({QJsonObject{{u"deny"_s, u"read_file"_s}}, QJsonObject{{u"deny"_s, u"read_file"_s}}});
    AgyProvider provider(rig.config(), rig.workingDir());
    const Outcome outcome = run(provider, ask({u(u"list my files"_s)}));
    REQUIRE(outcome.error);
    CHECK(outcome.error->code == ErrorCode::NotSupported);
    CHECK(outcome.error->message.contains(u"read_file"_s));
    REQUIRE(rig.turns().size() == 2);
    CHECK(rig.turns().at(1).startsWith(u"Use only Nexa's tools"_s));

    const QList<QJsonObject> choices = rig.log(u"permissionChoice"_s);
    REQUIRE(choices.size() == 2);
    for (const QJsonObject &entry : choices) {
        const QJsonObject choice = entry.value(u"permissionChoice"_s).toObject();
        CHECK(choice.value(u"outcome"_s).toString() == u"selected"_s);
        CHECK(choice.value(u"optionId"_s).toString() == u"deny"_s);
    }
}

TEST_CASE("A reminded agy that then answers is a normal reply", "[agy]") {
    AgyRig rig({QJsonObject{{u"deny"_s, u"read_file"_s}}, QJsonObject{{u"text"_s, u"Done properly"_s}}});
    AgyProvider provider(rig.config(), rig.workingDir());
    const Outcome outcome = run(provider, ask({u(u"list my files"_s)}));
    REQUIRE_FALSE(outcome.error);
    CHECK(outcome.text == u"Done properly"_s);
}

TEST_CASE("Other requests from agy during a prompt are refused with Method not found", "[agy]") {
    AgyRig rig({QJsonObject{{u"agentRequest"_s, true}, {u"text"_s, u"still answered"_s}}});
    AgyProvider provider(rig.config(), rig.workingDir());
    const Outcome outcome = run(provider, ask({u(u"hello"_s)}));
    REQUIRE_FALSE(outcome.error);
    CHECK(outcome.text == u"still answered"_s);
    const QList<QJsonObject> replies = rig.log(u"clientReply"_s);
    REQUIRE(replies.size() == 1);
    const QJsonObject reply = replies.first().value(u"clientReply"_s).toObject();
    CHECK(reply.value(u"id"_s).toInt() == 98);
    CHECK(reply.value(u"error"_s).toObject().value(u"code"_s).toInt() == -32601);
}

TEST_CASE("Thinking notifications keep the turn timer alive without appearing in the reply", "[agy]") {
    AgyRig rig({QJsonObject{{u"think"_s, 4}, {u"delay"_s, 0.2}, {u"text"_s, u"final answer"_s}}});
    AgyProvider provider(rig.config(), rig.workingDir());
    provider.setTurnTimeoutMs(600);     // shorter than total thinking, longer than each gap
    const Outcome outcome = run(provider, ask({u(u"think hard"_s)}));
    REQUIRE_FALSE(outcome.error);
    CHECK(outcome.text == u"final answer"_s);
}

TEST_CASE("An unknown model fails with NotFound naming the model and available models", "[agy]") {
    AgyRig rig({QJsonObject{{u"text"_s, u"never reached"_s}}});
    AgyProvider provider(rig.config(AgyRig::kDefaultAgy, u"no-such-model"_s), rig.workingDir());
    const Outcome outcome = run(provider, ask({u(u"hello"_s)}));
    REQUIRE(outcome.error);
    CHECK(outcome.error->code == ErrorCode::NotFound);
    CHECK(outcome.error->message.contains(u"agy has no model \"no-such-model\""_s));
    CHECK(outcome.error->message.contains(u"choose one in the toolbar"_s));
    CHECK(outcome.error->message.contains(u"fake-fast"_s));
    CHECK(ProviderChain::meansUnavailable(*outcome.error));
}

TEST_CASE("Not signed in fails with Unauthorized so Nexa asks for a sign-in", "[agy]") {
    AgyRig rig({QJsonObject{{u"text"_s, u"never reached"_s}}}, QString());
    AgyProvider provider(rig.config(), rig.workingDir());
    const Outcome outcome = run(provider, ask({u(u"hello"_s)}));
    REQUIRE(outcome.error);
    CHECK(outcome.error->code == ErrorCode::Unauthorized);
    CHECK(ProviderRegistry::meansNotSignedIn(*outcome.error));
    CHECK(ProviderChain::meansUnavailable(*outcome.error));
    CHECK(outcome.error->message.contains(u"run agy once"_s));
}

TEST_CASE("A quota error from session/prompt maps to HTTP 429 so the chain moves on", "[agy]") {
    AgyRig rig({QJsonObject{{u"error"_s, u"RESOURCE_EXHAUSTED: quota exceeded"_s}}});
    AgyProvider provider(rig.config(), rig.workingDir());
    const Outcome outcome = run(provider, ask({u(u"hello"_s)}));
    REQUIRE(outcome.error);
    CHECK(outcome.error->code == ErrorCode::Http);
    CHECK(outcome.error->message.startsWith(u"HTTP 429: agy: "_s));
    CHECK(ProviderChain::meansUnavailable(*outcome.error));
}

TEST_CASE("A process that dies before answering reports why", "[agy]") {
    AgyRig rig({QJsonObject{{u"die"_s, u"Print mode: not authenticated, trying silent auth"_s}},
                QJsonObject{{u"die"_s, u"segmentation fault"_s}}});
    AgyProvider provider(rig.config(), rig.workingDir());
    const Outcome auth = run(provider, ask({u(u"hello"_s)}));
    REQUIRE(auth.error);
    CHECK(auth.error->code == ErrorCode::Unauthorized);
    CHECK(auth.error->message.contains(u"run agy once"_s));

    const Outcome crashed = run(provider, ask({u(u"hello"_s)}));
    REQUIRE(crashed.error);
    CHECK(crashed.error->code == ErrorCode::ConnectionRefused);
    CHECK(crashed.error->message.contains(u"segmentation fault"_s));
}

TEST_CASE("A missing program is NotFound", "[agy]") {
    AgyRig rig({});
    AgyProvider provider(rig.config(u"/nonexistent/agy"_s), rig.workingDir());
    const Outcome outcome = run(provider, ask({u(u"hello"_s)}));
    REQUIRE(outcome.error);
    CHECK(outcome.error->code == ErrorCode::NotFound);
    CHECK(outcome.error->message.contains(u"agy is not installed"_s));
}

TEST_CASE("Cancel sends session/cancel and the next request starts a new conversation in the same process", "[agy]") {
    AgyRig rig({QJsonObject{{u"hang"_s, true}}, QJsonObject{{u"text"_s, u"after"_s}}});
    AgyProvider provider(rig.config(), rig.workingDir());
    std::shared_ptr<ChatStream> stream = provider.chat(ask({u(u"first"_s)}));
    REQUIRE(QTest::qWaitFor([&] { return rig.turns().size() == 1; }, kWaitMs));
    const qint64 firstPid = rig.pid(0);
    stream->cancel();
    REQUIRE(QTest::qWaitFor([&] { return rig.acpCalls(u"session/cancel"_s).size() == 1; }, kWaitMs));

    const Outcome next = run(provider, ask({u(u"first"_s), a(QString()), u(u"second"_s)}));
    REQUIRE_FALSE(next.error);
    CHECK(next.text == u"after"_s);
    CHECK(rig.log(u"argv"_s).size() == 1);      // the warm process is kept…
    CHECK(alive(firstPid));
    REQUIRE(rig.turns().size() == 2);
    CHECK(rig.turns().at(1).startsWith(u"[Instructions from Nexa"_s));
    // …but the whole conversation is sent again, so it goes to a new session: the old one holds the
    // cancelled turn, and would hear everything twice.
    const QList<QJsonObject> opened = rig.acpCalls(u"session/new"_s);
    REQUIRE(opened.size() == 2);
    const QList<QJsonObject> prompts = rig.acpCalls(u"session/prompt"_s);
    REQUIRE(prompts.size() == 2);
    const QString firstSession = prompts.at(0).value(u"params"_s).toObject().value(u"sessionId"_s).toString();
    const QString secondSession = prompts.at(1).value(u"params"_s).toObject().value(u"sessionId"_s).toString();
    CHECK_FALSE(firstSession.isEmpty());
    CHECK(secondSession != firstSession);
    const QList<QJsonObject> closed = rig.acpCalls(u"session/close"_s);
    REQUIRE(closed.size() == 1);
    CHECK(closed.at(0).value(u"params"_s).toObject().value(u"sessionId"_s).toString() == firstSession);
}

TEST_CASE("A cancel before agy saw the prompt keeps the session", "[agy]") {
    AgyRig rig({QJsonObject{{u"text"_s, u"after"_s}}});
    AgyProvider provider(rig.config(), rig.workingDir());
    std::shared_ptr<ChatStream> stream = provider.chat(ask({u(u"first"_s)}));
    stream->cancel();                           // before the prompt left Nexa
    const Outcome next = run(provider, ask({u(u"second"_s)}));
    REQUIRE_FALSE(next.error);
    CHECK(next.text == u"after"_s);
    CHECK(rig.log(u"argv"_s).size() == 1);
    CHECK(rig.acpCalls(u"session/new"_s).size() == 1);
    CHECK(rig.acpCalls(u"session/close"_s).isEmpty());
}

TEST_CASE("A cancelled prompt that never answers is killed after the cancel grace period", "[agy]") {
    AgyRig rig({QJsonObject{{u"hang"_s, true}, {u"ignoreCancel"_s, true}}});
    AgyProvider provider(rig.config(), rig.workingDir());
    provider.setCancelGraceMs(500);
    std::shared_ptr<ChatStream> stream = provider.chat(ask({u(u"first"_s)}));
    REQUIRE(QTest::qWaitFor([&] { return rig.turns().size() == 1; }, kWaitMs));
    const qint64 firstPid = rig.pid(0);
    stream->cancel();
    REQUIRE(QTest::qWaitFor([&] { return rig.acpCalls(u"session/cancel"_s).size() == 1; }, kWaitMs));
    CHECK(QTest::qWaitFor([&] { return !alive(firstPid); }, kWaitMs));
}

TEST_CASE("agy runs in Nexa's own home, whose settings deny agy's own tools", "[agy]") {
    AgyRig rig({QJsonObject{{u"text"_s, u"ok"_s}}});
    AgyProvider provider(rig.config(), rig.workingDir());
    REQUIRE_FALSE(run(provider, ask({u(u"hello"_s)})).error);

    const QJsonObject start = rig.log(u"argv"_s).first();
    CHECK(start.value(u"home"_s).toString().startsWith(rig.workingDir()));
    CHECK(start.value(u"cwd"_s).toString().startsWith(rig.workingDir()));
    CHECK(start.value(u"home"_s).toString() != start.value(u"cwd"_s).toString());
    const QJsonArray deny =
        start.value(u"settings"_s).toObject().value(u"permissions"_s).toObject().value(u"deny"_s).toArray();
    for (const QString &rule : {u"read_file(*)"_s, u"write_file(*)"_s, u"command(*)"_s, u"read_url(*)"_s,
                                u"execute_url(*)"_s, u"mcp(*)"_s, u"unsandboxed(*)"_s}) {
        CHECK(deny.contains(rule));
    }
}

TEST_CASE("Nexa's agy settings keep what agy itself wrote there", "[agy]") {
    AgyRig rig({QJsonObject{{u"text"_s, u"ok"_s}}});
    const QString settings = rig.workingDir() + u"/home/.gemini/antigravity-cli/settings.json"_s;
    REQUIRE(QDir().mkpath(QFileInfo(settings).path()));
    QFile file(settings);
    REQUIRE(file.open(QIODevice::WriteOnly));
    file.write(R"json({"model":"Gemini 3.8 Flash (High)","permissions":{"deny":["read_file(*)"],"allow":["command(ls)"]}})json");
    file.close();

    AgyProvider provider(rig.config(), rig.workingDir());
    REQUIRE_FALSE(run(provider, ask({u(u"hello"_s)})).error);
    const QJsonObject written = rig.log(u"argv"_s).first().value(u"settings"_s).toObject();
    CHECK(written.value(u"model"_s).toString() == u"Gemini 3.8 Flash (High)"_s);
    // Nothing may be allowed that the deny list exists to stop, and no rule appears twice.
    CHECK(written.value(u"permissions"_s).toObject().value(u"allow"_s).toArray().isEmpty());
    const QJsonArray deny = written.value(u"permissions"_s).toObject().value(u"deny"_s).toArray();
    CHECK(deny.count() == 7);
}

TEST_CASE("agy dies with Nexa, even when Nexa crashes", "[agy]") {
    AgyRig rig({QJsonObject{{u"text"_s, u"ok"_s}}});
    AgyProvider provider(rig.config(), rig.workingDir());
    REQUIRE_FALSE(run(provider, ask({u(u"hello"_s)})).error);
#ifdef Q_OS_UNIX
    CHECK(rig.log(u"argv"_s).first().value(u"pdeathsig"_s).toInt() == SIGKILL);
#endif
}

TEST_CASE("agy saying nothing for too long fails the turn, so another provider can answer", "[agy]") {
    AgyRig rig({QJsonObject{{u"hang"_s, true}}});
    AgyProvider provider(rig.config(), rig.workingDir());
    provider.setTurnTimeoutMs(700);
    const Outcome outcome = run(provider, ask({u(u"hello"_s)}));
    REQUIRE(outcome.error);
    CHECK(outcome.error->code == ErrorCode::Timeout);
    CHECK(ProviderChain::meansUnavailable(*outcome.error));
    const qint64 pid = rig.pid(0);
    CHECK(QTest::qWaitFor([&] { return !alive(pid); }, kWaitMs));
}
