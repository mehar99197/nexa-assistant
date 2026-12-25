#include "core/mission/TaskRunner.h"

#include "core/Logging.h"
#include "core/ai/IAiProvider.h"
#include "core/tools/ToolExecutor.h"
#include "core/tools/ToolRegistry.h"

#include <QPointer>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr qsizetype kMaxShownOutput = 6'000;
constexpr qint64 kMetricsEveryMs = 250;

} // namespace

TaskRunner::TaskRunner(TaskId id, QString source, ToolExecutor *executor, ToolRegistry *registry, QObject *parent)
    : QObject(parent), id_(id), source_(std::move(source)), executor_(executor), registry_(registry), agent_(executor, registry) {
    agent_.setTask(id_);
    connect(&agent_, &Agent::stepStarted, this, [this](int step) {
        stepClock_.start();
        awaitingFirstWord_ = true;
        stepChars_ = 0;
        metrics_.steps = step;
        emit stepStarted(step);
        emit metricsChanged();
    });
    connect(&agent_, &Agent::textDelta, this, [this](const QString &delta) {
        hasContent_ = true;
        noteWords(delta);
        emit textDelta(delta);
    });
    connect(&agent_, &Agent::toolStarted, this, &TaskRunner::toolStarted);
    connect(&agent_, &Agent::toolFinished, this, [this](const QString &tool, bool ok, const QString &summary, qint64 ms) {
        hasContent_ = true;
        emit toolFinished(tool, ok, summary, ms);
    });
    connect(&agent_, &Agent::notice, this, &TaskRunner::notice);
    connect(&agent_, &Agent::rerouted, this, &TaskRunner::rerouted);
    connect(&agent_, &Agent::finished, this, [this](FinishReason reason) { end(reason); });
    connect(&agent_, &Agent::failed, this, [this](const Error &error) {
        running_ = false;
        emit failed(error);
    });
}

TaskRunner::~TaskRunner() {
    agent_.disconnect(this);
    agent_.cancel();
}

void TaskRunner::setProvider(std::shared_ptr<IAiProvider> provider, const QString &model) {
    provider_ = std::move(provider);
    model_ = model;
}

std::shared_ptr<IAiProvider> TaskRunner::releaseProvider() {
    if (running_) return nullptr;
    return std::exchange(provider_, nullptr);
}

void TaskRunner::start(const QString &systemPrompt, const QString &text, const QList<ImageAttachment> &images) {
    conversation_.addUser(markedForModel(text, source_), images);
    runAgent(systemPrompt);
}

void TaskRunner::runAgent(const QString &systemPrompt) {
    if (!provider_) {
        running_ = false;
        emit failed(Error{ErrorCode::NotFound, u"No AI provider is configured — open Settings."_s});
        return;
    }
    conversation_.setSystemPrompt(systemPrompt);
    running_ = true;
    fastPath_ = false;
    hasContent_ = false;
    emit route(u"agent"_s);
    agent_.run(provider_.get(), &conversation_, model_, source_);
}

void TaskRunner::startFastPath(const QString &systemPrompt, const QString &text, const IntentMatch &match,
                               const QList<ImageAttachment> &fallbackImages) {
    startFastPath([systemPrompt] { return systemPrompt; }, text, match, fallbackImages);
}

void TaskRunner::startFastPath(PromptProvider systemPrompt, const QString &text, const IntentMatch &match,
                               const QList<ImageAttachment> &fallbackImages) {
    running_ = true;
    fastPath_ = true;
    hasContent_ = false;
    emit route(u"fast"_s);
    if (match.forwardToAgent && provider_) provider_->warmUp();
    const quint64 generation = ++generation_;
    QElapsedTimer timer;
    timer.start();
    // A picture for a model that takes none is wasted: the match may name a tool that says the same in words
    // (screen_snapshot for take_screenshot), taken when the provider says this model cannot see.
    const bool blind = provider_ && !provider_->takesImages(model_).value_or(provider_->capabilities().vision);
    const QString toolName = blind && !match.textToolName.isEmpty() && registry_ && registry_->contains(match.textToolName)
                                 ? match.textToolName
                                 : match.toolName;
    qCDebug(lcApp) << "fast path:" << toolName << match.arguments;
    const QPointer<TaskRunner> self(this);
    executor_->execute(toolName, match.arguments, ToolContext{source_, id_},
                       [self, generation, timer, systemPrompt = std::move(systemPrompt), text, match, toolName,
                        fallbackImages](
                           Result<ToolResult> result) {
        if (!self || generation != self->generation_) return;     // paused or stopped meanwhile
        TaskRunner *runner = self.data();
        const qint64 elapsed = timer.elapsed();
        if (!result && result.error().code == ErrorCode::Cancelled) {
            runner->end(FinishReason::Cancelled);
            return;
        }
        // The fast path could not resolve it (an app name it does not know, say): the model tries
        // (preserving any live screen frame attached by Live Mode so the agent never runs blind).
        if (!result && result.error().code == ErrorCode::NotFound && !match.forwardToAgent && runner->hasProvider()) {
            qCDebug(lcApp) << "fast path missed, asking the model:" << result.error().message;
            runner->conversation_.addUser(markedForModel(text, runner->source_), fallbackImages);
            runner->runAgent(systemPrompt ? systemPrompt() : QString());
            return;
        }

        const QString summary = result ? summarize(result.value().text) : summarize(result.error().message);
        runner->hasContent_ = true;
        emit runner->toolFinished(toolName, result.isOk(), summary, elapsed);
        if (!result) {
            runner->running_ = false;
            emit runner->failed(result.error());
            return;
        }
        if (match.forwardToAgent) {
            if (!runner->hasProvider()) {
                runner->end(FinishReason::Stop);
                return;
            }
            QList<ImageAttachment> images;
            if (result.value().image) images.append(*result.value().image);
            const QString question = match.agentPrompt.isEmpty() ? text : match.agentPrompt;
            runner->conversation_.addUser(
                u"%1\n\n(%2)"_s.arg(markedForModel(question, runner->source_), result.value().text), images);
            runner->runAgent(systemPrompt ? systemPrompt() : QString());
            return;
        }
        // Multi-line results (command output, …) are shown in full under the step line.
        const QString details = result.value().text.section(u'\n', 1).trimmed();
        if (!details.isEmpty()) {
            emit runner->textDelta(u"```text\n"_s
                                   + (details.size() > kMaxShownOutput ? details.left(kMaxShownOutput) + u"\n…"_s : details)
                                   + u"\n```"_s);
        }
        // The model's view of the conversation stays complete for later questions. The result stands as the reply, in
        // plain words: a bracketed note would be copied back by some models ("Done directly with …").
        runner->conversation_.addUser(markedForModel(text, runner->source_));
        runner->conversation_.addAssistant(result.value().text);
        runner->end(FinishReason::Stop);
    });
}

void TaskRunner::startPipeline(PromptProvider systemPrompt, const QString &text, QList<PipelineStep> steps,
                               const QString &agentTail) {
    if (steps.isEmpty()) {
        start(systemPrompt ? systemPrompt() : QString(), text);
        return;
    }
    running_ = true;
    fastPath_ = agentTail.isEmpty();
    hasContent_ = false;
    emit route(u"fast"_s);
    // Warm up the AI provider concurrently while pre-steps run (e.g. Chrome launch / Playwright permission).
    if (!agentTail.isEmpty() && provider_) provider_->warmUp();

    struct PipelineState {
        PromptProvider systemPrompt;
        QString text;
        QList<PipelineStep> steps;
        QString agentTail;
        quint64 generation{0};
        QStringList outputs;
        QList<ImageAttachment> images;
        QList<TaskStepItem> checklist;
    };

    auto state = std::make_shared<PipelineState>();
    state->systemPrompt = std::move(systemPrompt);
    state->text = text;
    state->steps = std::move(steps);
    state->agentTail = agentTail;
    state->generation = ++generation_;
    if (state->steps.size() >= 2 || !state->agentTail.isEmpty()) {
        for (const PipelineStep &s : std::as_const(state->steps)) {
            QString label = s.primary.toolName;
            for (const QString &k : {u"name"_s, u"url"_s, u"command"_s, u"action"_s, u"level"_s}) {
                if (s.primary.arguments.contains(k)) {
                    const QJsonValue v = s.primary.arguments.value(k);
                    const QString val = v.isDouble() ? QString::number(v.toInt()) : v.toString().simplified();
                    if (!val.isEmpty()) {
                        label += u" ("_s + (val.size() > 32 ? val.left(31) + u"…"_s : val) + u")"_s;
                        break;
                    }
                }
            }
            state->checklist.append(TaskStepItem{.title = label, .status = u"pending"_s});
        }
        if (!state->agentTail.isEmpty()) {
            state->checklist.append(
                TaskStepItem{.title = titleFor(state->agentTail), .status = u"pending"_s});
        }
        emit checklistUpdated(state->checklist);
    }

    // Self-passing lambda (no shared_ptr stored inside PipelineState) so cancelling mid-step cannot leak.
    auto runStep = std::make_shared<std::function<void(qsizetype, bool)>>();
    const QPointer<TaskRunner> self(this);
    const std::weak_ptr<std::function<void(qsizetype, bool)>> weakRun(runStep);
    *runStep = [self, state, weakRun](qsizetype index, bool useFallback) {
        if (!self || state->generation != self->generation_) return;
        TaskRunner *runner = self.data();
        if (index >= state->steps.size()) {
            const QString combined = state->outputs.join(u"\n"_s);
            if (state->agentTail.isEmpty()) {
                runner->conversation_.addUser(markedForModel(state->text, runner->source_));
                runner->conversation_.addAssistant(combined);
                runner->end(FinishReason::Stop);
                return;
            }
            if (!runner->hasProvider()) {
                runner->end(FinishReason::Stop);
                return;
            }
            if (!state->checklist.isEmpty()) {
                state->checklist.last().status = u"in_progress"_s;
                emit runner->checklistUpdated(state->checklist);
            }
            // Evaluate systemPrompt AFTER pre-steps finish so AppContext and browserTarget reflect them.
            const QString sys = state->systemPrompt ? state->systemPrompt() : QString();
            const QString handoff = u"%1\n\n[Completed immediately before this agent turn:\n%2\n"
                                    "Proceed directly with the remaining task without repeating completed steps: %3]"_s
                                        .arg(markedForModel(state->text, runner->source_), combined, state->agentTail);
            runner->conversation_.addUser(handoff, state->images);
            runner->runAgent(sys);
            return;
        }

        const PipelineStep &step = state->steps.at(index);
        const IntentMatch &chosen = (useFallback && step.fallback) ? *step.fallback : step.primary;
        const bool blind = runner->provider_
                           && !runner->provider_->takesImages(runner->model_).value_or(runner->provider_->capabilities().vision);
        const QString toolName = blind && !chosen.textToolName.isEmpty() && runner->registry_
                                     && runner->registry_->contains(chosen.textToolName)
                                     ? chosen.textToolName
                                     : chosen.toolName;

        QElapsedTimer timer;
        timer.start();
        qCDebug(lcApp) << "pipeline step" << index << (useFallback ? "(fallback):" : ":") << toolName << chosen.arguments;
        if (index < state->checklist.size()) {
            state->checklist[index].status = u"in_progress"_s;
            emit runner->checklistUpdated(state->checklist);
        }
        if (!state->agentTail.isEmpty()) emit runner->toolStarted(toolName, chosen.arguments);
        auto keepRun = weakRun.lock();
        runner->executor_->execute(toolName, chosen.arguments, ToolContext{runner->source_, runner->id_},
                                   [self, state, keepRun = std::move(keepRun), index, useFallback, toolName, timer](
                                       Result<ToolResult> result) {
            if (!self || state->generation != self->generation_) return;
            TaskRunner *r = self.data();
            const qint64 elapsed = timer.elapsed();
            if (!result && result.error().code == ErrorCode::Cancelled) {
                r->end(FinishReason::Cancelled);
                return;
            }
            const PipelineStep &cur = state->steps.at(index);
            const bool isLiveBrowserPageError =
                cur.primary.toolName.startsWith(u"browser_"_s) && !result
                && (result.error().message.contains(u"net::ERR_"_s)
                    || result.error().message.contains(u"TimeoutError: browserBackend"_s));
            if (!result && !useFallback && cur.fallback && !isLiveBrowserPageError) {
                qCDebug(lcApp) << "pipeline primary failed, running fallback:" << toolName << result.error().message;
                state->outputs.append(u"- %1 (failed: %2)"_s.arg(toolName, summarize(result.error().message)));
                if (keepRun && *keepRun) (*keepRun)(index, true);
                return;
            }
            if (index < state->checklist.size()) {
                state->checklist[index].status = result ? u"done"_s : u"skipped"_s;
                emit r->checklistUpdated(state->checklist);
            }
            const QString summary = result ? summarize(result.value().text) : summarize(result.error().message);
            r->hasContent_ = true;
            emit r->toolFinished(toolName, result.isOk(), summary, elapsed);
            if (!result) {
                if (state->agentTail.isEmpty()) {
                    r->running_ = false;
                    emit r->failed(result.error());
                    return;
                }
                state->outputs.append(u"- %1 (error: %2)"_s.arg(toolName, result.error().message));
                if (keepRun && *keepRun) (*keepRun)(index + 1, false);
                return;
            }
            state->outputs.append(u"- %1 (%2 ms): %3"_s.arg(toolName).arg(elapsed).arg(result.value().text));
            if (result.value().image) state->images.append(*result.value().image);
            if (keepRun && *keepRun) (*keepRun)(index + 1, false);
        });
    };
    (*runStep)(0, false);
}

void TaskRunner::answer(const QString &text, const QString &reply) {
    running_ = true;
    fastPath_ = true;
    hasContent_ = true;
    emit route(u"fast"_s);
    emit textDelta(reply);
    conversation_.addUser(markedForModel(text, source_));
    conversation_.addAssistant(reply);
    end(FinishReason::Stop);
}

void TaskRunner::pause() {
    halt(u"Paused by the user."_s);
}

void TaskRunner::resume(const QString &systemPrompt) {
    conversation_.addUser(u"Continue from where you paused."_s);
    runAgent(systemPrompt);
}

void TaskRunner::stop() {
    halt({});
}

bool TaskRunner::steer(const QString &text, const QString &source, const QList<ImageAttachment> &images) {
    if (!running_ || !agent_.isRunning() || text.trimmed().isEmpty()) return false;
    agent_.steer(text, source, images);
    return true;
}

void TaskRunner::halt(const QString &note) {
    if (!running_) return;
    if (agent_.isRunning()) {
        agent_.cancel(note);        // finished(Cancelled) → end()
        return;
    }
    // The fast path's tool: its result is dropped, the tool told to stop.
    ++generation_;
    executor_->cancelTask(id_);
    end(FinishReason::Cancelled);
}

void TaskRunner::end(FinishReason reason) {
    if (!running_) return;
    running_ = false;
    emit finished(reason, !hasContent_);
}

void TaskRunner::noteWords(const QString &delta) {
    if (awaitingFirstWord_ && stepClock_.isValid()) {
        awaitingFirstWord_ = false;
        metrics_.firstTokenMs = stepClock_.elapsed();
        wordsClock_.start();
    }
    stepChars_ += delta.size();
    if (wordsClock_.isValid()) {
        const double seconds = std::max(0.25, double(wordsClock_.elapsed()) / 1000.0);
        metrics_.tokensPerSecond = double(stepChars_) / 4.0 / seconds;
    }
    if (!metricsClock_.isValid() || metricsClock_.elapsed() >= kMetricsEveryMs) {
        metricsClock_.start();
        emit metricsChanged();
    }
}

} // namespace nexa
