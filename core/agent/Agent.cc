#include "core/agent/Agent.h"

#include "core/Logging.h"
#include "core/agent/CompletionGuard.h"
#include "core/agent/Conversation.h"
#include "core/ai/IAiProvider.h"
#include "core/tools/TextToolParser.h"
#include "core/tools/ToolExecutor.h"
#include "core/tools/ToolRegistry.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QRegularExpression>

#include <utility>

using namespace Qt::StringLiterals;

namespace nexa {

Agent::Agent(ToolExecutor *executor, ToolRegistry *registry, QObject *parent)
    : QObject(parent), executor_(executor), registry_(registry) {}

void Agent::run(IAiProvider *provider, Conversation *conversation, const QString &model, const QString &source) {
    if (running_) cancel();
    provider_ = provider;
    conversation_ = conversation;
    model_ = model;
    source_ = source;
    step_ = 0;
    consecutiveContinuations_ = 0;
    lastFailedSignature_.clear();
    sameFailureCount_ = 0;
    pendingCalls_.clear();
    currentCall_.reset();
    pendingImages_.clear();
    steeringImages_.clear();
    steering_.clear();
    pendingBlind_.reset();
    ++generation_;
    running_ = true;
    requestStep();
}

void Agent::steer(const QString &text, const QString &source, const QList<ImageAttachment> &images) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty() || !running_) return;
    const QString resolvedSource = source.isEmpty() ? u"live-text"_s : source;
    steering_.push(trimmed, resolvedSource, QDateTime::currentMSecsSinceEpoch());
    if (!images.isEmpty()) steeringImages_ = images;
    emit steered(trimmed, resolvedSource);

    // If we are currently waiting on an in-flight model stream (no tool running yet), cancel the
    // stale response immediately and replan with the user's new instruction right away.
    if (stream_ && !currentCall_.has_value()) {
        std::shared_ptr<ChatStream> stale = std::move(stream_);
        stale->disconnect(this);
        stale->cancel();
        pendingBlind_.reset();
        consecutiveContinuations_ = 0;
        if (step_ > 0) --step_;
        requestStep();
    }
}

QString Agent::takeSteeringMessage() {
    if (steering_.isEmpty()) return {};
    return SteeringQueue::formatForAgent(steering_.drain());
}

void Agent::injectPendingSteering() {
    const QString message = takeSteeringMessage();
    const QList<ImageAttachment> images = std::exchange(steeringImages_, {});
    if (!message.isEmpty() && conversation_) {
        if (!images.isEmpty()) {
            conversation_->addUser(message, images);
        } else {
            conversation_->addUser(message);
        }
    }
}

void Agent::cancel(const QString &note) {
    if (!running_) return;
    const bool toolRunning = currentCall_.has_value();
    if (stream_) {
        stream_->disconnect(this);
        stream_->cancel();
    }
    cancelNote_ = note;
    stop(std::nullopt, FinishReason::Cancelled);
    cancelNote_.clear();
    // After stop(): the generation has moved on, so a tool that reports synchronously from
    // cancel() is ignored instead of starting another round. An agent working for a task stops
    // that task's tools only; the others' go on.
    if (toolRunning) {
        if (task_ != 0) {
            executor_->cancelTask(task_);
        } else {
            executor_->cancelAll();
        }
    }
}

// When the screen can be read as text, a blind model is not stuck: the notice says so.
QString Agent::textScreenHint() const {
    if (knownToolNames().contains(u"screen_snapshot"_s)) {
        return u" The screen can still be read as text with screen_snapshot."_s;
    }
    return {};
}

void Agent::refreshOfferedCache() const {
    const quint64 regRev = registry_->revision();
    if (cachedRegistryRev_ == regRev && cachedHiddenRev_ == hiddenRev_) return;
    cachedRegistryRev_ = regRev;
    cachedHiddenRev_ = hiddenRev_;
    if (hidden_.isEmpty()) {
        cachedOffered_ = registry_->specs();
        cachedKnownNames_ = registry_->offeredNames();
        return;
    }
    cachedOffered_ = registry_->specs();
    cachedOffered_.removeIf([this](const ToolSpec &spec) { return hidden_.contains(spec.name); });
    cachedKnownNames_.clear();
    cachedKnownNames_.reserve(cachedOffered_.size());
    for (const ToolSpec &spec : cachedOffered_) cachedKnownNames_.insert(spec.name);
}

const QList<ToolSpec> &Agent::offeredTools() const {
    refreshOfferedCache();
    return cachedOffered_;
}

const QSet<QString> &Agent::knownToolNames() const {
    refreshOfferedCache();
    return cachedKnownNames_;
}

void Agent::requestStep() {
    if (step_ >= maxSteps_) {
        stop(Error{ErrorCode::Unknown,
                   u"Stopped after %1 tool rounds without a final answer (agent.maxToolRounds in config.json "
                   "allows more)."_s.arg(maxSteps_)},
             FinishReason::Other);
        return;
    }
    ++step_;
    injectPendingSteering();
    sendStep();
}

void Agent::sendStep() {
    emit stepStarted(step_);
    const QList<ToolSpec> tools = offeredTools();
    textTools_ = !provider_->capabilities().nativeTools;
    ChatRequest request = conversation_->buildRequest(model_, tools);
    if (textTools_) request = TextToolParser::asTextRequest(request);
    // A model known to refuse images, or a provider that takes none (Codex), gets the words alone and a
    // note where each image was; the user hears about a provider once.
    stepHadImages_ = hasImages(request);
    // What the provider knows about this model wins (a chain can take the picture to one that sees);
    // otherwise its capabilities say.
    const std::optional<bool> seesImages = provider_->takesImages(model_);
    const bool sightless = seesImages ? !*seesImages : !provider_->capabilities().vision;
    if (stepHadImages_ && (sightless || blindModels_.contains(model_) || pendingBlind_ == model_)) {
        if (sightless && !sightlessNoticed_.contains(provider_->displayName())) {
            sightlessNoticed_.insert(provider_->displayName());
            emit notice(u"%1 cannot see images, so the picture was left out of the request. A vision-capable "
                        "provider is needed to look at the screen.%2"_s.arg(provider_->displayName(), textScreenHint()));
        }
        stripImages(request);
        stepHadImages_ = false;
    }
    stream_ = provider_->chat(request);
    ChatStream *stream = stream_.get();
    filter_ = {};
    filtering_ = textTools_;
    connect(stream, &ChatStream::textDelta, this, [this](const QString &delta) {
        if (!filtering_) {
            emit textDelta(delta);
        } else if (const QString shown = filter_.feed(delta); !shown.isEmpty()) {
            emit textDelta(shown);
        }
    });
    // A fallback answers before it has said anything, and may write its calls as text whatever the
    // first choice could do: from then on the step's words go through the filter too.
    connect(stream, &ChatStream::rerouted, this, [this](const QString &route, const QString &reason) {
        filtering_ = true;
        emit rerouted(route, reason);
    });
    connect(stream, &ChatStream::finished, this, [this, stream](FinishReason reason) { onStepFinished(stream, reason); });
    connect(stream, &ChatStream::failed, this, [this, stream](const Error &error) {
        if (stream != stream_.get()) return;
        // The model refused the images (a text-only model): the same step once more without
        // them, and the user told — otherwise every request after the screenshot would fail. The
        // model is remembered as blind only once the retry gets through: a retry that fails too
        // has taught nothing about images.
        if (stepHadImages_ && !pendingBlind_ && refusesImages(error)) {
            pendingBlind_ = model_;
            qCInfo(lcAi) << model_ << "cannot see images:" << error.message;
            emit notice(u"%1 cannot see images, so the screenshot was left out of the request. A vision-capable "
                        "model is needed to look at the screen.%2"_s.arg(model_, textScreenHint()));
            stream_.reset();
            stepHadImages_ = false;
            sendStep();
            return;
        }
        pendingBlind_.reset();
        if (!stream->text().isEmpty()) conversation_->addAssistant(stream->text());
        stop(error, FinishReason::Other);
    });
}

bool Agent::refusesImages(const Error &error) const {
    if (error.code != ErrorCode::Http) return false;
    // A rejected request body is a 400-class answer ("HTTP 400: …", or a gateway's "[400]: …"
    // inside the stream); a rate limit or an outage that happens to mention images is not.
    static const QRegularExpression status(u"^\\[?(?:HTTP )?(\\d{3})\\]?"_s);
    if (const QRegularExpressionMatch m = status.match(error.message); m.hasMatch()) {
        const int code = m.captured(1).toInt();
        if (code != 400 && code != 415 && code != 422) return false;
    }
    // The model's own name may say "vision"; it is not the complaint. Whole names only: the
    // letters of a short id must not be cut out of other words.
    QString text = error.message;
    if (!model_.isEmpty()) {
        text.remove(QRegularExpression(u"(?<![A-Za-z0-9])%1(?![A-Za-z0-9])"_s.arg(QRegularExpression::escape(model_)),
                                       QRegularExpression::CaseInsensitiveOption));
    }
    // "content[1].type has unsupported value \"image_url\"", "does not support image input",
    // "Image input modality is not enabled": a refusal, and the word, within one clause.
    static const QRegularExpression about(
        u"(unsupported|not support|does not accept|not enabled|not allowed|not available|invalid|cannot|can't|only)"
        "[^.;]{0,60}(image|vision|visual|multimodal|modality)"
        "|(image|vision|visual|multimodal|modality)[^.;]{0,60}(unsupported|not support|not enabled|not allowed|not available|invalid)"_s,
        QRegularExpression::CaseInsensitiveOption);
    return about.match(text).hasMatch();
}

bool Agent::hasImages(const ChatRequest &request) {
    for (const ChatMessage &message : request.messages) {
        if (!message.images.isEmpty()) return true;
    }
    return false;
}

void Agent::stripImages(ChatRequest &request) {
    for (ChatMessage &message : request.messages) {
        if (message.images.isEmpty()) continue;
        message.images.clear();
        message.text += u"\n[An image was attached here — a screenshot — but this model cannot see images, so it was "
                        "left out. If the user asked about it, say that a vision-capable model is needed to look at "
                        "the screen.]"_s;
    }
}

void Agent::onStepFinished(ChatStream *stream, FinishReason reason) {
    if (stream != stream_.get()) return;
    if (pendingBlind_) {
        blindModels_.insert(*pendingBlind_);    // the retry without images got through: it was the images
        pendingBlind_.reset();
    }
    QString text = stream->text();
    QList<ToolCall> calls = stream->toolCalls();
    stream_.reset();

    // Calls written as text: the convention for providers without tools, and a habit of some
    // models even with them.
    if (calls.isEmpty()) {
        TextToolParser::Parsed parsed = TextToolParser::parse(text, knownToolNames());
        if (!parsed.calls.isEmpty()) {
            for (qsizetype i = 0; i < parsed.calls.size(); ++i) parsed.calls[i].id = u"text_%1_%2"_s.arg(step_).arg(i + 1);
            text = parsed.text;
            calls = parsed.calls;
        }
    }

    const auto flushFiltered = [this](const QString &visible) {
        if (!filtering_) return;
        const QString shown = filter_.shown();
        qsizetype start = 0;    // the filter never shows leading whitespace
        while (start < visible.size() && visible.at(start).isSpace()) ++start;
        qsizetype common = 0;
        while (common < shown.size() && start + common < visible.size() && shown.at(common) == visible.at(start + common)) {
            ++common;
        }
        if (const QString rest = visible.mid(start + common); !rest.trimmed().isEmpty()) emit textDelta(rest);
    };

    if (calls.isEmpty() && !steering_.isEmpty()) {
        flushFiltered(text);
        if (!text.trimmed().isEmpty() && !text.endsWith(u'\n')) emit textDelta(u"\n"_s);
        if (!text.isEmpty()) conversation_->addAssistant(text);
        injectPendingSteering();
        consecutiveContinuations_ = 0;
        requestStep();
        return;
    }

    if (calls.isEmpty() && autoContinue_ && step_ < maxSteps_) {
        const CompletionGuard::Decision decision =
            CompletionGuard::evaluate(reason, text, knownToolNames(), consecutiveContinuations_, maxContinuations_);
        if (decision.trigger != CompletionGuard::Trigger::None) {
            const bool hideBrokenMarkup = decision.trigger == CompletionGuard::Trigger::MalformedToolCall;
            const QString visible = hideBrokenMarkup ? CompletionGuard::cleanVisibleText(text) : text;
            flushFiltered(visible);
            if (!visible.trimmed().isEmpty() && !visible.endsWith(u'\n')) emit textDelta(u"\n"_s);
            if (!text.isEmpty()) conversation_->addAssistant(text);
            conversation_->addUser(decision.prompt);
            ++consecutiveContinuations_;
            qCDebug(lcAi) << "Agent auto-continuing after mid-task stop (trigger" << int(decision.trigger)
                          << "round" << consecutiveContinuations_ << "of" << maxContinuations_ << ")";
            requestStep();
            return;
        }
    }

    // What the filter held back while the reply streamed: everything after the words already shown.
    flushFiltered(text);

    if (calls.isEmpty()) {
        if (!text.isEmpty()) conversation_->addAssistant(text);
        stop(std::nullopt, reason);
        return;
    }
    consecutiveContinuations_ = 0;
    conversation_->addAssistant(text, calls);
    pendingCalls_ = calls;
    runNextTool();
}

void Agent::runNextTool() {
    // If the user interrupted/steered mid-batch, skip any unexecuted remaining tool calls right now
    // (recording paired tool results so the API conversation stays valid) and replan immediately.
    if (!pendingCalls_.isEmpty() && !steering_.isEmpty()) {
        for (const ToolCall &skipped : std::as_const(pendingCalls_)) {
            conversation_->addToolResult(skipped.id, skipped.name,
                                         u"Skipped: user interrupted with a new live instruction."_s);
        }
        pendingCalls_.clear();
    }
    if (pendingCalls_.isEmpty()) {
        // Tool messages carry text only; images (screenshots) and live steering notes go back as a user message.
        const QString steeringText = takeSteeringMessage();
        const QList<ImageAttachment> steerImgs = std::exchange(steeringImages_, {});
        if (!steerImgs.isEmpty()) {
            pendingImages_ = steerImgs; // fresher live screen supersedes older tool frame
        }
        if (!pendingImages_.isEmpty() && !steeringText.isEmpty()) {
            conversation_->addUser(u"[Image returned by the tool call above]\n\n"_s + steeringText, pendingImages_);
            pendingImages_.clear();
        } else if (!pendingImages_.isEmpty()) {
            conversation_->addUser(u"[Image returned by the tool call above]"_s, pendingImages_);
            pendingImages_.clear();
        } else if (!steeringText.isEmpty()) {
            conversation_->addUser(steeringText);
        }
        requestStep();
        return;
    }

    const ToolCall call = pendingCalls_.takeFirst();
    currentCall_ = call;
    QJsonParseError parseError;
    const QJsonDocument arguments = QJsonDocument::fromJson(call.argumentsJson.toUtf8(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !arguments.isObject()) {
        const QString message = u"Error: the arguments were not a valid JSON object (%1)."_s.arg(parseError.errorString());
        const QString forModel = message
            + u" Re-issue the tool call with a valid JSON object of arguments and continue completing the request."_s;
        conversation_->addToolResult(call.id, call.name, forModel);
        currentCall_.reset();
        emit toolFinished(call.name, false, message, 0);
        runNextTool();
        return;
    }

    // Withheld for now (the screen while it is not shared), or hidden from this agent: the model learns why,
    // nothing runs.
    QString reason = hidden_.contains(call.name) ? hiddenReason_ : registry_->withheldReason(call.name);
    if (hidden_.contains(call.name) && reason.isEmpty()) reason = u"it is not available here"_s;
    if (!reason.isEmpty()) {
        const QString message = u"Error: %1 cannot be used now — %2"_s.arg(call.name, reason);
        conversation_->addToolResult(call.id, call.name, message);
        currentCall_.reset();
        emit toolFinished(call.name, false, message, 0);
        runNextTool();
        return;
    }

    emit toolStarted(call.name, arguments.object());
    QElapsedTimer timer;
    timer.start();
    const quint64 generation = generation_;
    executor_->execute(call.name, arguments.object(), ToolContext{source_, task_},
                       [this, generation, call, timer](Result<ToolResult> result) {
        if (generation != generation_) return;  // cancelled meanwhile
        currentCall_.reset();
        QString text = result ? result.value().text : u"Error: "_s + result.error().message;
        if (result) {
            lastFailedSignature_.clear();
            sameFailureCount_ = 0;
        } else {
            const QString sig = call.name + u':' + call.argumentsJson.trimmed();
            if (sig == lastFailedSignature_) {
                ++sameFailureCount_;
            } else {
                lastFailedSignature_ = sig;
                sameFailureCount_ = 1;
            }
            if (sameFailureCount_ >= 2) {
                text += u"\n[Note: This exact tool call failed %1 times in a row. Do not repeat identical arguments — "
                        "inspect current state first or switch to an alternative tool to finish the user's request.]"_s
                            .arg(sameFailureCount_);
            }
        }
        conversation_->addToolResult(call.id, call.name, text);
        if (result && result.value().image) pendingImages_.append(*result.value().image);
        const QString summary = result ? summarize(result.value().text)
                                       : summarize(u"Error: "_s + firstSummaryLine(result.error().message));
        emit toolFinished(call.name, result.isOk(), summary, timer.elapsed());
        runNextTool();
    });
}

void Agent::closeOpenCalls(const QString &text) {
    if (currentCall_) conversation_->addToolResult(currentCall_->id, currentCall_->name, text);
    for (const ToolCall &call : std::as_const(pendingCalls_)) conversation_->addToolResult(call.id, call.name, text);
    currentCall_.reset();
    pendingCalls_.clear();
    pendingImages_.clear();
    steeringImages_.clear();
}

void Agent::stop(std::optional<Error> error, FinishReason reason) {
    if (!running_) return;
    const QString cancelled = cancelNote_.isEmpty() ? u"Cancelled by the user."_s : cancelNote_;
    closeOpenCalls(reason == FinishReason::Cancelled ? cancelled : u"Not run."_s);
    steering_.clear();
    steeringImages_.clear();
    ++generation_;
    running_ = false;
    stream_.reset();
    if (error) {
        qCDebug(lcAi) << "Agent failed:" << error->message;
        emit failed(*error);
    } else {
        emit finished(reason);
    }
}

} // namespace nexa
