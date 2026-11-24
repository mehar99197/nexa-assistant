#pragma once

#include "core/Result.h"
#include "core/ai/AgyAcp.h"
#include "core/ai/ChatRequest.h"

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <optional>

namespace nexa {

// What one ACP prompt turn came to.
struct AgyTurnResult {
    QString response;           // everything streamed during the turn
    QString stopReason;         // end_turn | max_tokens | refusal | …
    QStringList deniedActions;  // agy's own tools refused during the turn
};

// Facade over one warm `agy acp` process (Agent Client Protocol, JSON-RPC 2.0 on stdio), which keeps
// the conversation and prompt cache between turns and accepts text and image blocks. Lifecycle:
// `start()` → `initialize` → `session/new` → (`session/set_model` when a model is named) → ready;
// `send(text, images)` queues until ready (or until a cancelled prompt settles), one prompt at a time.
//
// agy's own tools are always refused: Nexa answers every `session/request_permission` request with a
// reject option (and refuses any other server request with -32601). agy also runs in a home folder of
// Nexa's own (`<dir>/home`) whose settings deny agy's own tools (defence in depth, and `agy models`
// uses the same home) and in an empty workspace (`<dir>/work`). The sign-in is in the system keyring,
// so it carries over; the user's own agy and its settings are left alone. The process lives in its own
// process group with parent-death signal, cancels via `session/cancel` (killing the group if agy does
// not settle within ~3 s), sends `session/close` best-effort before stopping, and goes after ten idle
// minutes.
class AgySession : public QObject {
    Q_OBJECT
public:
    AgySession(QString program, QString model, QString workingDir, QObject *parent = nullptr);
    ~AgySession() override;

    void start();                       // idempotent: starts `agy acp`, initialize, session/new, (set_model)
    void send(const QString &text, const QList<ImageAttachment> &images = {});  // one turn; queues until ready
    void cancel();                      // `session/cancel` notification; kills group if unsettled within grace
    // A new conversation in the same process (ACP holds several): the next prompt goes to a new session,
    // the old one is closed — ~40 ms, against 2–5 s for a new agy. Waits for a cancelled prompt to settle.
    void renew();
    void stop();                        // best-effort `session/close`, then kills process group
    void killNow();                     // immediate process-group kill (turn timeout)
    bool isUsable() const { return state_ != State::Broken && state_ != State::Closing; }
    bool isBusy() const { return busy_; }
    bool isCancelling() const { return cancelling_; }
    int turnsTaken() const { return turns_; }   // prompts the current session has heard
    const QString &model() const { return model_; }
    void setCancelGraceMs(int ms) { cancelGraceMs_ = ms; }

    // Prepares `dir` for agy — `dir/home` with the deny rules (keeping whatever agy wrote there
    // itself), `dir/work` as the empty workspace — and returns the environment agy runs in.
    static QProcessEnvironment prepare(const QString &dir, const QString &program = {});
    static QString workspace(const QString &dir);
    static const QStringList &deniedTools();

signals:
    void activity();                    // agy did something during a turn (thinking and tool calls count)
    void text(const QString &delta);
    void toolStep(const QString &tool, bool allowed);
    void turnFinished(const nexa::AgyTurnResult &result);
    void turnFailed(const nexa::Error &error);
    void settled();                     // a cancelled prompt finished (or the process ended doing it)
    void stopped();                     // stop() completed and the process group was ended

private:
    enum class State { Idle, Initializing, OpeningSession, SettingModel, Ready, Closing, Broken };

    struct PendingPrompt {
        QString text;
        QList<ImageAttachment> images;
    };

    void readOutput();
    void handle(const AcpMessage &message);
    void onInitialized(const AcpMessage &message);
    void onSession(const AcpMessage &message);
    void onSetModel(const AcpMessage &message);
    void onPromptResponse(const AcpMessage &message);
    void becomeReady();
    void renewIfIdle();
    void sendQueuedPrompt();
    void failSetup(const Error &error);
    void finishStop();
    void ended(const Error &error);

    QString program_;
    QString model_;
    QString workingDir_;
    QProcess process_;
    qint64 groupId_{0};
    QTimer idle_;
    QTimer cancelTimer_;
    QTimer closeTimer_;
    int cancelGraceMs_{3'000};
    QByteArray buffer_;
    QString stderrTail_;
    State state_{State::Idle};
    QString sessionId_;
    QStringList availableModels_;
    int nextId_{1};
    int setupId_{-1};
    int promptId_{-1};
    int cancelPromptId_{-1};
    int closeId_{-1};
    std::optional<PendingPrompt> queuedPrompt_;
    QString reply_;
    QStringList deniedActions_;
    QStringList refusedPermissions_;
    QHash<QString, QString> toolNames_;
    bool busy_{false};
    bool cancelling_{false};
    bool killedForCancel_{false};
    bool renewPending_{false};
    bool sawValid_{false};
    int garbageLines_{0};
    int turns_{0};
};

} // namespace nexa
