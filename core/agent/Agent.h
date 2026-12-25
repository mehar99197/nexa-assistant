#pragma once

#include "core/Result.h"
#include "core/ai/ChatRequest.h"
#include "core/ai/ChatStream.h"
#include "core/live/SteeringQueue.h"
#include "core/tools/ITool.h"
#include "core/tools/TextToolParser.h"

#include <QElapsedTimer>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QSet>

#include <memory>
#include <optional>

namespace nexa {

class Conversation;
class IAiProvider;
class ToolExecutor;
class ToolRegistry;

// The model ↔ tools loop: stream a reply; when it asks for tools, run them in order through the
// ToolExecutor (so policy and audit apply), append the results and ask again, until the model
// answers without tool calls or the step limit is reached.
class Agent : public QObject {
    Q_OBJECT
public:
    Agent(ToolExecutor *executor, ToolRegistry *registry, QObject *parent = nullptr);

    // The conversation must already end with the user's message. It receives every assistant
    // message and tool result of the run, and must outlive it.
    void run(IAiProvider *provider, Conversation *conversation, const QString &model, const QString &source);
    // Stops the stream and the running tool; emits finished(FinishReason::Cancelled). The tool calls left open are
    // answered with `note` ("Cancelled by the user." when empty; a pause says "Paused by the user.").
    void cancel(const QString &note = {});
    bool isRunning() const { return running_; }
    // Live mid-run steering: queues a high-priority user note (plus optional fresh live frame).
    // If the model stream is currently in flight (before tools start), cancels the stale stream
    // and replans immediately; if mid-tool-batch, skips any remaining queued tool calls right
    // after the current call finishes so the agent pivots without delay.
    void steer(const QString &text, const QString &source = QStringLiteral("live-text"),
               const QList<ImageAttachment> &images = {});
    bool hasPendingSteering() const { return !steering_.isEmpty(); }
    void setMaxSteps(int steps) { maxSteps_ = steps; }
    void setAutoContinue(bool enabled) { autoContinue_ = enabled; }
    void setMaxContinuations(int count) { maxContinuations_ = count; }
    // The task on the mission board this agent works for: its tools run for it (ToolContext::task), and cancelling
    // stops only its tools. 0: none — cancelling then stops every tool.
    void setTask(quint64 task) { task_ = task; }
    quint64 task() const { return task_; }
    // Tools this agent does not offer the model (delegate_task in a sub-task); a call to one is answered with
    // `reason` and nothing runs.
    void setHiddenTools(const QSet<QString> &names, const QString &reason) {
        hidden_ = names;
        hiddenReason_ = reason;
        ++hiddenRev_;
    }
    // A model that refused a request because of the images in it (a text-only model): from then
    // on its requests go without images, with a note where each one was.
    bool cannotSeeImages(const QString &model) const { return blindModels_.contains(model); }

signals:
    // A request to the model is on its way: step 1, 2, … (a retry of the same step says the same number again).
    void stepStarted(int step);
    void textDelta(const QString &delta);
    void toolStarted(const QString &tool, const QJsonObject &arguments);
    void toolFinished(const QString &tool, bool ok, const QString &summary, qint64 elapsedMs);
    void finished(nexa::FinishReason reason);
    void failed(const nexa::Error &error);
    // Something the user should know that is not the end of the reply: the model cannot see
    // the screenshot, say.
    void notice(const QString &message);
    // The first-choice provider could not answer, so `route` did (ProviderChain).
    void rerouted(const QString &route, const QString &reason);
    // A live mid-run steering note was queued while the agent was active.
    void steered(const QString &text, const QString &source);

private:
    struct BatchSlot {
        ToolCall call;
        QJsonObject arguments;
        bool finished{false};
        QString resultText;
        std::optional<ImageAttachment> image;
    };

    void requestStep();
    void sendStep();                            // the request of the current step (again, after a refusal)
    QString takeSteeringMessage();
    void injectPendingSteering();
    void onStepFinished(ChatStream *stream, FinishReason reason);
    bool refusesImages(const Error &error) const;       // a 400-class error refusing image content
    static bool hasImages(const ChatRequest &request);
    static void stripImages(ChatRequest &request);      // images out, a note in their place
    bool hasToolInFlight() const { return currentCall_.has_value() || !activeBatch_.isEmpty(); }
    bool isParallelizableReadOnly(const ToolCall &call, QJsonObject *parsedOut) const;
    void recordCallOutcome(const ToolCall &call, const Result<ToolResult> &result, QString *outText,
                           std::optional<ImageAttachment> *outImage);
    void finishParallelBatch();
    void runNextTool();
    // Every tool call the model made needs a result, or the next request is rejected.
    void closeOpenCalls(const QString &text);
    void stop(std::optional<Error> error, FinishReason reason);
    void refreshOfferedCache() const;
    const QList<ToolSpec> &offeredTools() const;       // O(1) cached; the registry's, without the hidden ones
    const QSet<QString> &knownToolNames() const;
    QString textScreenHint() const;             // "…read as text with screen_snapshot" when that tool is offered

    ToolExecutor *executor_;
    ToolRegistry *registry_;
    IAiProvider *provider_{nullptr};
    Conversation *conversation_{nullptr};
    QString model_;
    QString source_;
    quint64 task_{0};
    QSet<QString> hidden_;
    QString hiddenReason_;
    quint64 hiddenRev_{1};
    mutable quint64 cachedRegistryRev_{0};
    mutable quint64 cachedHiddenRev_{0};
    mutable QList<ToolSpec> cachedOffered_;
    mutable QSet<QString> cachedKnownNames_;
    QString cancelNote_;
    std::shared_ptr<ChatStream> stream_;
    QList<ToolCall> pendingCalls_;
    std::optional<ToolCall> currentCall_;
    QList<BatchSlot> activeBatch_;
    int activeBatchRemaining_{0};
    bool batchLaunching_{false};
    QList<ImageAttachment> pendingImages_;
    QList<ImageAttachment> steeringImages_;
    SteeringQueue steering_;
    int step_{0};
    int maxSteps_{8};
    bool autoContinue_{true};
    int maxContinuations_{3};
    int consecutiveContinuations_{0};
    QString lastFailedSignature_;
    int sameFailureCount_{0};
    quint64 generation_{0};
    bool running_{false};
    // The provider cannot call tools natively: they are described in the prompt and read back out
    // of the reply, which streams through filter_ so the call markup never reaches the screen.
    bool textTools_{false};
    TextToolParser::StreamFilter filter_;
    bool filtering_{false};         // this step's words go through filter_ (text tools, or a fallback answered)
    QSet<QString> blindModels_;
    QSet<QString> sightlessNoticed_;    // providers without vision the user has been told about
    std::optional<QString> pendingBlind_;   // the model whose image-free retry is on its way ("" = the default)
    bool stepHadImages_{false};     // the request on its way carries images
};

} // namespace nexa
