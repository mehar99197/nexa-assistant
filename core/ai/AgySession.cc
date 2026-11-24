#include "core/ai/AgySession.h"

#include "core/Logging.h"
#include "core/ProcessUtils.h"
#include "core/ai/AgyEvents.h"
#include "core/ai/ProgramLookup.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QSaveFile>

#include <utility>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr int kIdleStopMs = 10 * 60 * 1000;
constexpr int kCloseGraceMs = 300;
constexpr qsizetype kStderrKept = 4'096;
constexpr qsizetype kLineLimit = 16 * 1024 * 1024;

void killGroup(qint64 pid) {
    process::killTree(pid);
}

// The group alone, for a leader that has already exited: its language server may still be alive.
void killGroupOnly(qint64 pgid) {
    process::killTree(pgid, true, false);
}

constexpr QFileDevice::Permissions kOwnerOnly = QFileDevice::ReadOwner | QFileDevice::WriteOwner;

void makePrivateDir(const QString &path) {
    QDir().mkpath(path);
    QFile::setPermissions(path, kOwnerOnly | QFileDevice::ExeOwner);
}

} // namespace

const QStringList &AgySession::deniedTools() {
    // agy's permission categories, matched with "(*)": "(**)" does not match a path.
    static const QStringList rules{u"read_file(*)"_s, u"write_file(*)"_s, u"command(*)"_s, u"read_url(*)"_s,
                                   u"execute_url(*)"_s, u"mcp(*)"_s, u"unsandboxed(*)"_s};
    return rules;
}

QString AgySession::workspace(const QString &dir) {
    return dir + u"/work"_s;
}

QProcessEnvironment AgySession::prepare(const QString &dir, const QString &program) {
    const QString home = dir + u"/home"_s;
    const QString settingsDir = home + u"/.gemini/antigravity-cli"_s;
    makePrivateDir(dir);
    makePrivateDir(home);
    makePrivateDir(home + u"/.gemini"_s);
    makePrivateDir(settingsDir);
    makePrivateDir(workspace(dir));

    const QString path = settingsDir + u"/settings.json"_s;
    QJsonObject settings;
    if (QFile existing(path); existing.open(QIODevice::ReadOnly)) {
        settings = QJsonDocument::fromJson(existing.readAll()).object();
    }
    QJsonObject permissions = settings.value(u"permissions"_s).toObject();
    permissions.remove(u"allow"_s);
    permissions.remove(u"ask"_s);
    permissions.insert(u"deny"_s, QJsonArray::fromStringList(deniedTools()));
    settings.insert(u"permissions"_s, permissions);
    QSaveFile file(path);
    if (file.open(QIODevice::WriteOnly)) {
        file.setPermissions(kOwnerOnly);
        file.write(QJsonDocument(settings).toJson());
        if (!file.commit()) qCWarning(lcAi) << "cannot write agy's settings" << path;
    }

    QProcessEnvironment environment =
        program.isEmpty() ? QProcessEnvironment::systemEnvironment() : environmentFor(program);
    environment.insert(u"HOME"_s, home);
    return environment;
}

AgySession::AgySession(QString program, QString model, QString workingDir, QObject *parent)
    : QObject(parent), program_(std::move(program)), model_(std::move(model)), workingDir_(std::move(workingDir)) {
    idle_.setSingleShot(true);
    idle_.setInterval(kIdleStopMs);
    connect(&idle_, &QTimer::timeout, this, &AgySession::stop);

    cancelTimer_.setSingleShot(true);
    connect(&cancelTimer_, &QTimer::timeout, this, [this] {
        if (!cancelling_) return;
        qCInfo(lcAi) << "agy did not cancel the turn in time — ending the process";
        killedForCancel_ = true;
        if (process_.state() != QProcess::NotRunning) {
            killGroup(process_.processId());
        } else {
            ended(Error{ErrorCode::Timeout, u"agy did not stop when asked, so it was ended"_s});
        }
    });

    closeTimer_.setSingleShot(true);
    closeTimer_.setInterval(kCloseGraceMs);
    connect(&closeTimer_, &QTimer::timeout, this, &AgySession::finishStop);

    process_.setProcessChannelMode(QProcess::SeparateChannels);
    connect(&process_, &QProcess::readyReadStandardOutput, this, &AgySession::readOutput);
    connect(&process_, &QProcess::readyReadStandardError, this, [this] {
        stderrTail_ += QString::fromUtf8(process_.readAllStandardError());
        if (stderrTail_.size() > kStderrKept) stderrTail_ = stderrTail_.right(kStderrKept);
    });
    connect(&process_, &QProcess::finished, this, [this](int exitCode, QProcess::ExitStatus) {
        readOutput();
        if (state_ == State::Closing) {
            finishStop();
            return;
        }
        if (state_ == State::Broken) {
            killGroupOnly(std::exchange(groupId_, 0));
            return;
        }
        stderrTail_ += QString::fromUtf8(process_.readAllStandardError());
        if (killedForCancel_) {
            ended(Error{ErrorCode::Timeout, u"agy did not stop when asked, so it was ended"_s});
        } else if (!sawValid_ && garbageLines_ > 0 && stderrTail_.trimmed().isEmpty()) {
            ended(Error{ErrorCode::Parse, u"agy printed something Nexa does not understand"_s});
        } else {
            ended(AgyEvents::exitError(exitCode, stderrTail_));
        }
    });
    connect(&process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart) return;
        ended(Error{ErrorCode::NotFound, u"Cannot start agy (%1): %2"_s.arg(program_, process_.errorString())});
    });
}

AgySession::~AgySession() {
    idle_.stop();
    cancelTimer_.stop();
    closeTimer_.stop();
    disconnect(&process_, nullptr, this, nullptr);
    if (process_.state() != QProcess::NotRunning) {
        if (!sessionId_.isEmpty() && !busy_ && !cancelling_ && state_ != State::Closing) {
            process_.write(AgyAcp::closeSessionRequest(nextId_++, sessionId_));
            process_.closeWriteChannel();
        }
        killGroup(process_.processId());
        process_.waitForFinished(1'000);
    }
    killGroupOnly(groupId_);
}

void AgySession::start() {
    if (state_ != State::Idle) return;
    state_ = State::Initializing;
    process_.setProcessEnvironment(prepare(workingDir_, program_));
    process_.setProgram(program_);
    process_.setArguments({u"acp"_s});
    process_.setWorkingDirectory(workspace(workingDir_));
    process::configureChild(process_);
    qCInfo(lcAi) << "starting agy acp" << (model_.isEmpty() ? u"(its own model)"_s : model_);
    process_.start();
    groupId_ = process_.processId();
    if (state_ == State::Broken) return;
    setupId_ = nextId_++;
    qCDebug(lcAi) << "agy acp: sending initialize";
    process_.write(AgyAcp::initializeRequest(setupId_));
}

void AgySession::send(const QString &text, const QList<ImageAttachment> &images) {
    busy_ = true;           // before start(): a program that cannot start fails this turn
    idle_.stop();
    reply_.clear();
    deniedActions_.clear();
    refusedPermissions_.clear();
    toolNames_.clear();
    queuedPrompt_ = PendingPrompt{text, images};
    start();
    if (state_ == State::Broken || state_ == State::Closing) {
        if (busy_) ended(Error{ErrorCode::ConnectionRefused, u"agy is no longer running"_s});
        return;
    }
    renewIfIdle();
    if (state_ == State::Ready && !cancelling_) {
        sendQueuedPrompt();
    }
}

void AgySession::renew() {
    if (state_ == State::Broken || state_ == State::Closing) return;
    turns_ = 0;
    renewPending_ = true;
    renewIfIdle();
}

void AgySession::renewIfIdle() {
    if (!renewPending_ || state_ != State::Ready || cancelling_ || promptId_ >= 0) return;
    renewPending_ = false;
    if (!sessionId_.isEmpty()) {
        qCDebug(lcAi) << "agy acp: closing the session for a new conversation";
        process_.write(AgyAcp::closeSessionRequest(nextId_++, std::exchange(sessionId_, {})));
    }
    state_ = State::OpeningSession;
    setupId_ = nextId_++;
    qCDebug(lcAi) << "agy acp: sending session/new";
    process_.write(AgyAcp::newSessionRequest(setupId_, workspace(workingDir_)));
}

void AgySession::cancel() {
    if (!busy_) return;
    busy_ = false;
    queuedPrompt_.reset();
    if (promptId_ < 0) {
        // Prompt was never written to stdin (still starting or waiting behind an earlier cancel).
        if (!cancelling_) {
            if (state_ == State::Ready) idle_.start();
            emit settled();
        }
        return;
    }
    cancelling_ = true;
    cancelPromptId_ = std::exchange(promptId_, -1);
    if (!sessionId_.isEmpty() && process_.state() != QProcess::NotRunning) {
        qCDebug(lcAi) << "agy acp: sending session/cancel";
        process_.write(AgyAcp::cancelNotification(sessionId_));
    }
    cancelTimer_.start(cancelGraceMs_);
}

void AgySession::stop() {
    if (state_ == State::Broken || state_ == State::Closing) return;
    idle_.stop();
    cancelTimer_.stop();
    const bool canClose = !sessionId_.isEmpty() && !busy_ && !cancelling_ && process_.state() == QProcess::Running;
    busy_ = false;
    cancelling_ = false;
    queuedPrompt_.reset();
    if (canClose) {
        state_ = State::Closing;
        closeId_ = nextId_++;
        const QString id = std::exchange(sessionId_, {});
        qCDebug(lcAi) << "agy acp: sending session/close";
        process_.write(AgyAcp::closeSessionRequest(closeId_, id));
        closeTimer_.start();
        return;
    }
    finishStop();
}

void AgySession::killNow() {
    idle_.stop();
    cancelTimer_.stop();
    closeTimer_.stop();
    busy_ = false;
    cancelling_ = false;
    queuedPrompt_.reset();
    state_ = State::Broken;
    if (process_.state() != QProcess::NotRunning) {
        killGroup(process_.processId());
    }
    killGroupOnly(std::exchange(groupId_, 0));
}

void AgySession::finishStop() {
    closeTimer_.stop();
    if (state_ == State::Broken) return;
    state_ = State::Broken;
    if (process_.state() != QProcess::NotRunning) {
        killGroup(process_.processId());
    }
    killGroupOnly(std::exchange(groupId_, 0));
    emit stopped();
}

void AgySession::readOutput() {
    buffer_ += process_.readAllStandardOutput();
    QPointer<AgySession> self(this);
    qsizetype newline = 0;
    while (self && (newline = buffer_.indexOf('\n')) >= 0) {
        const QByteArray line = buffer_.left(newline);
        buffer_.remove(0, newline + 1);
        if (line.trimmed().isEmpty()) continue;
        const AcpMessage message = AgyAcp::decode(line);
        if (!message.valid) {
            ++garbageLines_;        // counted, never logged: it could be anything
            continue;
        }
        sawValid_ = true;
        handle(message);
    }
    if (self && buffer_.size() > kLineLimit) {
        failSetup(Error{ErrorCode::Parse, u"agy sent something Nexa cannot read: is this a newer agy?"_s});
    }
}

void AgySession::handle(const AcpMessage &message) {
    if (message.isRequest()) {
        if (message.method == u"session/request_permission"_s) {
            const QString tool = AgyAcp::permissionToolName(message.params);
            const QString callId = AgyAcp::permissionToolCallId(message.params);
            if (!callId.isEmpty() && !tool.isEmpty()) toolNames_.insert(callId, tool);
            if (!tool.isEmpty() && !refusedPermissions_.contains(tool)) refusedPermissions_.append(tool);
            qCInfo(lcAi) << "agy asked permission for its own tool" << tool << "— refusing";
            if (busy_ && promptId_ >= 0) emit activity();
            if (process_.state() != QProcess::NotRunning) {
                process_.write(AgyAcp::permissionReply(message.rawId, message.params));
            }
            return;
        }
        qCDebug(lcAi) << "agy acp: request from agy refused:" << message.method;
        if (process_.state() != QProcess::NotRunning) {
            process_.write(AgyAcp::errorReply(message.rawId, AgyAcp::kMethodNotFoundCode,
                                              u"Nexa does not serve "_s + message.method));
        }
        return;
    }

    if (message.isNotification()) {
        if (promptId_ < 0 || !busy_) return;
        const AcpUpdate update = AgyAcp::decodeUpdate(message);
        if (!update.sessionId.isEmpty() && !sessionId_.isEmpty() && update.sessionId != sessionId_) return;
        switch (update.kind) {
        case AcpUpdate::Kind::Text:
            emit activity();
            if (!update.text.isEmpty()) {
                reply_ += update.text;
                emit text(update.text);
            }
            break;
        case AcpUpdate::Kind::Thought:
            emit activity();
            break;
        case AcpUpdate::Kind::ToolCall: {
            emit activity();
            QString name = update.toolName;
            if (!update.toolCallId.isEmpty()) {
                if (!name.isEmpty()) {
                    toolNames_.insert(update.toolCallId, name);
                } else {
                    name = toolNames_.value(update.toolCallId);
                }
            }
            if (name.isEmpty()) name = u"tool"_s;
            if (update.failed) {
                qCInfo(lcAi) << "agy was refused its own tool" << name;
                if (!deniedActions_.contains(name)) deniedActions_.append(name);
                emit toolStep(name, false);
            } else if (update.status == u"completed"_s) {
                emit toolStep(name, true);
            }
            break;
        }
        case AcpUpdate::Kind::Ignored:
            break;
        }
        return;
    }

    if (!message.isResponse()) return;

    if (state_ == State::Closing && message.id == closeId_) {
        closeId_ = -1;
        finishStop();
        return;
    }
    if (cancelling_ && message.id == cancelPromptId_) {
        cancelPromptId_ = -1;
        cancelling_ = false;
        cancelTimer_.stop();
        qCDebug(lcAi) << "agy acp: cancelled prompt settled";
        renewIfIdle();
        if (queuedPrompt_ && busy_ && state_ == State::Ready) {
            sendQueuedPrompt();
        } else if (!busy_ && state_ == State::Ready) {
            idle_.start();
        }
        emit settled();
        return;
    }
    if (message.id == setupId_) {
        setupId_ = -1;
        switch (state_) {
        case State::Initializing: onInitialized(message); break;
        case State::OpeningSession: onSession(message); break;
        case State::SettingModel: onSetModel(message); break;
        default: break;
        }
        return;
    }
    if (message.id == promptId_ && busy_) {
        onPromptResponse(message);
    }
}

void AgySession::onInitialized(const AcpMessage &message) {
    if (message.isError) {
        failSetup(Error{ErrorCode::Unknown, u"agy would not start talking to Nexa (error code %1)"_s.arg(message.code)});
        return;
    }
    if (!AgyAcp::parseInitialize(message.result)) {
        failSetup(Error{ErrorCode::Parse, u"agy's greeting is not what Nexa expects: is this a newer agy?"_s});
        return;
    }
    if (busy_) emit activity();
    state_ = State::OpeningSession;
    setupId_ = nextId_++;
    qCDebug(lcAi) << "agy acp: sending session/new";
    process_.write(AgyAcp::newSessionRequest(setupId_, workspace(workingDir_)));
}

void AgySession::onSession(const AcpMessage &message) {
    if (message.isError) {
        if (AgyAcp::isAuthRequired(message)) {
            failSetup(AgyEvents::notSignedInError());
            return;
        }
        const QString text = message.message.isEmpty() ? u"error code %1"_s.arg(message.code) : message.message;
        failSetup(AgyEvents::resultError(text));
        return;
    }
    const std::optional<AcpSession> session = AgyAcp::parseSession(message.result);
    if (!session) {
        failSetup(Error{ErrorCode::Parse, u"agy's answer about its session is not what Nexa expects: is this a newer agy?"_s});
        return;
    }
    sessionId_ = session->sessionId;
    availableModels_ = session->availableModels;
    if (busy_) emit activity();
    if (!model_.isEmpty()) {
        state_ = State::SettingModel;
        setupId_ = nextId_++;
        qCDebug(lcAi) << "agy acp: sending session/set_model" << model_;
        process_.write(AgyAcp::setModelRequest(setupId_, sessionId_, model_));
        return;
    }
    becomeReady();
}

void AgySession::onSetModel(const AcpMessage &message) {
    if (message.isError) {
        if (AgyAcp::isAuthRequired(message)) {
            failSetup(AgyEvents::notSignedInError());
            return;
        }
        Error error = AgyEvents::resultError(message.message, availableModels_);
        if (error.code != ErrorCode::NotFound && message.code == AgyAcp::kInvalidParamsCode) {
            error = AgyEvents::unknownModelError(model_, availableModels_);
        }
        failSetup(error);
        return;
    }
    if (busy_) emit activity();
    becomeReady();
}

void AgySession::onPromptResponse(const AcpMessage &message) {
    promptId_ = -1;
    busy_ = false;
    idle_.start();
    if (message.isError) {
        if (AgyAcp::isAuthRequired(message)) {
            const Error error = AgyEvents::notSignedInError();
            killNow();
            emit turnFailed(error);
            return;
        }
        const QString text = message.message.isEmpty() ? u"error code %1"_s.arg(message.code) : message.message;
        emit turnFailed(AgyEvents::resultError(text, availableModels_));
        return;
    }
    const QString reason = AgyAcp::stopReason(message.result);
    if (reason == u"cancelled"_s) {
        emit turnFailed(Error{ErrorCode::Unknown, u"agy cancelled the turn before it answered"_s});
        return;
    }
    const QStringList denied = deniedActions_.isEmpty() ? refusedPermissions_ : deniedActions_;
    emit turnFinished(AgyTurnResult{reply_, reason, denied});
}

void AgySession::becomeReady() {
    state_ = State::Ready;
    if (queuedPrompt_ && busy_) {
        sendQueuedPrompt();
    } else {
        idle_.start();
    }
}

void AgySession::sendQueuedPrompt() {
    const PendingPrompt prompt = std::move(*queuedPrompt_);
    queuedPrompt_.reset();
    reply_.clear();
    deniedActions_.clear();
    refusedPermissions_.clear();
    toolNames_.clear();
    promptId_ = nextId_++;
    ++turns_;
    qCDebug(lcAi) << "agy acp: sending session/prompt with" << prompt.images.size() << "image(s)";
    process_.write(AgyAcp::promptRequest(promptId_, sessionId_, prompt.text, prompt.images));
}

void AgySession::failSetup(const Error &error) {
    const bool wasBusy = std::exchange(busy_, false);
    queuedPrompt_.reset();
    killNow();
    if (wasBusy) emit turnFailed(error);
}

void AgySession::ended(const Error &error) {
    const bool wasBusy = std::exchange(busy_, false);
    const bool wasCancelling = std::exchange(cancelling_, false);
    killedForCancel_ = false;
    queuedPrompt_.reset();
    promptId_ = -1;
    cancelPromptId_ = -1;
    setupId_ = -1;
    state_ = State::Broken;
    idle_.stop();
    cancelTimer_.stop();
    closeTimer_.stop();
    killGroupOnly(std::exchange(groupId_, 0));
    if (wasCancelling && !wasBusy) {
        emit settled();
        return;
    }
    if (wasBusy) emit turnFailed(error);
}

} // namespace nexa
