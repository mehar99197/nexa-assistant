#include "core/ai/OpenAiRealtimeSession.h"

#include "core/Logging.h"
#include "core/ai/OpenAiRealtimeProtocol.h"

#include <QNetworkRequest>
#include <QPointer>
#include <QSslError>
#include <QSslSocket>
#include <QUrl>
#include <QWebSocket>
#include <QWebSocketProtocol>

#include <algorithm>
#include <utility>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

ErrorCode mapSocketError(QAbstractSocket::SocketError error, QWebSocketProtocol::CloseCode closeCode,
                         const QString &message) {
    if (closeCode == QWebSocketProtocol::CloseCodePolicyViolated
        || message.contains(u"API key"_s, Qt::CaseInsensitive)
        || message.contains(u"unauthorized"_s, Qt::CaseInsensitive)
        || message.contains(u"401"_s)
        || message.contains(u"403"_s)) {
        return ErrorCode::Unauthorized;
    }
    switch (error) {
    case QAbstractSocket::ConnectionRefusedError:
        return ErrorCode::ConnectionRefused;
    case QAbstractSocket::SocketTimeoutError:
        return ErrorCode::Timeout;
    case QAbstractSocket::HostNotFoundError:
    case QAbstractSocket::NetworkError:
    case QAbstractSocket::RemoteHostClosedError:
    case QAbstractSocket::SslHandshakeFailedError:
    case QAbstractSocket::SslInternalError:
    case QAbstractSocket::SslInvalidUserDataError:
    default:
        return ErrorCode::Network;
    }
}

struct SocketCallbackGuard {
    QPointer<OpenAiRealtimeSession> obj;
    int *depth{nullptr};
    SocketCallbackGuard(OpenAiRealtimeSession *o, int *d) : obj(o), depth(d) { ++(*depth); }
    ~SocketCallbackGuard() {
        if (obj) --(*depth);
    }
};

} // namespace

OpenAiRealtimeSession::OpenAiRealtimeSession(QObject *parent) : ILiveSession(parent) {
    setupTimer_.setSingleShot(true);
    connect(&setupTimer_, &QTimer::timeout, this, &OpenAiRealtimeSession::onSetupTimeout);
}

OpenAiRealtimeSession::~OpenAiRealtimeSession() {
    closingIntentional_ = true;
    setupTimer_.stop();
    tearDownSocket();
}

void OpenAiRealtimeSession::setSetupTimeoutMs(int timeoutMs) {
    setupTimeoutMs_ = std::max(100, timeoutMs);
}

void OpenAiRealtimeSession::setMaxVideoBacklogBytes(qint64 bytes) {
    maxVideoBacklogBytes_ = std::max<qint64>(0, bytes);
}

void OpenAiRealtimeSession::connectSession(const LiveSessionConfig &config) {
    setupTimer_.stop();
    tearDownSocket();
    clearPendingQueues();

    config_ = config;
    closingIntentional_ = false;
    failedEmitted_ = false;
    sessionUpdateSent_ = false;
    responseActive_ = false;
    imageInputSupported_ = true;
    droppedVideoFrames_ = 0;
    pendingToolCallIds_.clear();
    audioResampler_.reset();
    lastScreenItemId_.clear();
    screenItemSeq_ = 0;

    if (config_.endpointUrl.trimmed().isEmpty() && config_.apiKey.trimmed().isEmpty()) {
        failSession(ErrorCode::Unauthorized, u"An OpenAI API key is required for OpenAI Realtime."_s);
        return;
    }

    const QNetworkRequest request = OpenAiRealtimeProtocol::buildConnectRequest(config_);
    const QUrl url = request.url();
    redactedEndpoint_ = OpenAiRealtimeProtocol::redactedEndpoint(url);

    const QString scheme = url.scheme().toLower();
    if (!url.isValid() || (scheme != u"ws"_s && scheme != u"wss"_s) || url.host().isEmpty()) {
        failSession(ErrorCode::InvalidArgument,
                    u"Invalid OpenAI Realtime WebSocket endpoint (%1)."_s.arg(redactedEndpoint_));
        return;
    }
    if (scheme == u"wss"_s && !QSslSocket::supportsSsl()) {
        failSession(ErrorCode::NotSupported,
                    u"TLS (OpenSSL) is not available for secure OpenAI Realtime connections."_s);
        return;
    }

    socket_ = std::make_unique<QWebSocket>(QString(), QWebSocketProtocol::VersionLatest);
    connect(socket_.get(), &QWebSocket::connected, this, &OpenAiRealtimeSession::onSocketConnected);
    connect(socket_.get(), &QWebSocket::disconnected, this, &OpenAiRealtimeSession::onSocketDisconnected);
    connect(socket_.get(), &QWebSocket::textMessageReceived, this, &OpenAiRealtimeSession::onTextMessage);
    connect(socket_.get(), &QWebSocket::binaryMessageReceived, this, &OpenAiRealtimeSession::onBinaryMessage);
    connect(socket_.get(), &QWebSocket::errorOccurred, this, &OpenAiRealtimeSession::onSocketError);
    connect(socket_.get(), &QWebSocket::sslErrors, this, &OpenAiRealtimeSession::onSslErrors);
    connect(socket_.get(), &QWebSocket::bytesWritten, this, &OpenAiRealtimeSession::onBytesWritten);

    setStatus(LiveSessionStatus::Connecting);
    setupTimer_.start(setupTimeoutMs_);

    const QString model =
        config_.model.trimmed().isEmpty() ? OpenAiRealtimeProtocol::defaultModel() : config_.model.trimmed();
    qCDebug(lcAi) << "openai-realtime: connecting to" << redactedEndpoint_ << "model" << model;
    socket_->open(request);
}

void OpenAiRealtimeSession::disconnectSession() {
    setupTimer_.stop();
    clearPendingQueues();
    lastScreenItemId_.clear();

    if (status_ == LiveSessionStatus::Disconnected) {
        tearDownSocket();
        return;
    }

    closingIntentional_ = true;
    setStatus(LiveSessionStatus::Closing);

    if (socket_ && socket_->state() != QAbstractSocket::UnconnectedState) {
        socket_->close();
        if (status_ != LiveSessionStatus::Disconnected && socket_
            && socket_->state() == QAbstractSocket::UnconnectedState) {
            closingIntentional_ = false;
            tearDownSocket();
            setStatus(LiveSessionStatus::Disconnected);
            emit disconnected();
        }
        return;
    }

    closingIntentional_ = false;
    tearDownSocket();
    setStatus(LiveSessionStatus::Disconnected);
    emit disconnected();
}

void OpenAiRealtimeSession::sendAudioPcm16k(const QByteArray &pcm16kMono) {
    if (pcm16kMono.isEmpty()) return;

    if (status_ == LiveSessionStatus::Connecting) {
        pendingAudio_.push_back(pcm16kMono);
        pendingAudioBytes_ += pcm16kMono.size();
        while (pendingAudioBytes_ > kMaxPreReadyAudioBytes && pendingAudio_.size() > 1) {
            pendingAudioBytes_ -= pendingAudio_.front().size();
            pendingAudio_.pop_front();
        }
        return;
    }

    if (status_ != LiveSessionStatus::Ready || !socket_) return;
    const QByteArray pcm24k = OpenAiRealtimeProtocol::resamplePcm16kTo24k(pcm16kMono, audioResampler_);
    if (!pcm24k.isEmpty()) {
        sendJson(OpenAiRealtimeProtocol::buildAudioAppendMessage(pcm24k));
    }
}

void OpenAiRealtimeSession::sendVideoFrameJpeg(const QByteArray &jpegBytes) {
    if (jpegBytes.isEmpty() || !imageInputSupported_) return;

    if (status_ == LiveSessionStatus::Connecting) {
        if (!pendingVideoFrame_.isEmpty()) ++droppedVideoFrames_;
        pendingVideoFrame_ = jpegBytes;
        return;
    }

    if (status_ != LiveSessionStatus::Ready || !socket_) return;

    if (socket_->bytesToWrite() > maxVideoBacklogBytes_) {
        if (!pendingVideoFrame_.isEmpty()) ++droppedVideoFrames_;
        pendingVideoFrame_ = jpegBytes;
        return;
    }

    sendImageFrame(jpegBytes);
}

void OpenAiRealtimeSession::clearScreenContext() {
    pendingVideoFrame_.clear();
    if (lastScreenItemId_.isEmpty()) return;
    if (status_ == LiveSessionStatus::Ready && socket_) {
        sendJson(OpenAiRealtimeProtocol::buildItemDeleteMessage(lastScreenItemId_));
    }
    lastScreenItemId_.clear();
}

void OpenAiRealtimeSession::sendUserText(const QString &text, bool endOfTurn) {
    if (text.isEmpty()) return;

    if (status_ == LiveSessionStatus::Connecting) {
        if (qsizetype(pendingText_.size()) >= kMaxPreReadyTexts) {
            pendingText_.pop_front();
        }
        pendingText_.push_back(PendingText{.text = text, .endOfTurn = endOfTurn});
        return;
    }

    if (status_ != LiveSessionStatus::Ready || !socket_) return;
    sendJson(OpenAiRealtimeProtocol::buildUserTextItemMessage(text));
    if (endOfTurn) {
        responseActive_ = true;
        sendJson(OpenAiRealtimeProtocol::buildResponseCreateMessage());
    }
}

void OpenAiRealtimeSession::sendToolResponse(const QString &callId, const QString &toolName,
                                             const QString &resultText, bool ok,
                                             const std::optional<ImageAttachment> &image) {
    Q_UNUSED(toolName);
    if (status_ != LiveSessionStatus::Ready || !socket_) {
        qCDebug(lcAi) << "openai-realtime: dropping tool output while session is not Ready";
        return;
    }
    sendJson(OpenAiRealtimeProtocol::buildToolOutputItemMessage(callId, resultText, ok));
    if (image.has_value() && !image->data.isEmpty() && imageInputSupported_) {
        sendImageFrame(image->data, image->mimeType);
    }
    pendingToolCallIds_.remove(callId);
    // For multi-tool responses, wait until all tool outputs in the turn are submitted before requesting
    // the model's next response so OpenAI does not reject response.create for unresolved calls.
    if (pendingToolCallIds_.isEmpty()) {
        responseActive_ = true;
        sendJson(OpenAiRealtimeProtocol::buildResponseCreateMessage());
    }
}

void OpenAiRealtimeSession::interrupt() {
    pendingVideoFrame_.clear();
    if (status_ != LiveSessionStatus::Ready || !socket_) return;

    // Over WebSocket, audio playback is buffered locally (LiveAudioPlayer::flush), NOT in a WebRTC
    // server output_audio_buffer. Only cancel when a response is actively in flight to avoid
    // response_cancel_not_active errors.
    if (responseActive_) {
        responseActive_ = false;
        sendJson(OpenAiRealtimeProtocol::buildResponseCancelMessage());
    }
    emit interrupted();
}

void OpenAiRealtimeSession::setStatus(LiveSessionStatus status) {
    if (status_ == status) return;
    status_ = status;
    emit statusChanged(status_);
}

void OpenAiRealtimeSession::tearDownSocket() {
    if (!socket_) return;
    socket_->disconnect(this);
    socket_->abort();
    // Never delete QWebSocket synchronously while unwinding inside one of its own signals
    // (causes QWebSocketPrivate UAF / SIGSEGV when a slot destroys or reconnects the session).
    if (socketCallbackDepth_ > 0) {
        socket_.release()->deleteLater();
    } else {
        socket_.reset();
    }
}

void OpenAiRealtimeSession::clearPendingQueues() {
    pendingAudio_.clear();
    pendingAudioBytes_ = 0;
    pendingText_.clear();
    pendingVideoFrame_.clear();
}

void OpenAiRealtimeSession::sendJson(const QJsonObject &message) {
    if (!socket_) return;
    const QByteArray payload = OpenAiRealtimeProtocol::serializeMessage(message);
    socket_->sendTextMessage(QString::fromUtf8(payload));
}

void OpenAiRealtimeSession::sendImageFrame(const QByteArray &jpegBytes, const QString &mimeType) {
    if (!socket_ || jpegBytes.isEmpty() || !imageInputSupported_) return;
    // Discard any older backlogged frame so a subsequent bytesWritten flush never overwrites
    // this newer screen/tool image.
    pendingVideoFrame_.clear();
    // Evict the previous live screen frame from OpenAI's conversation history so continuous video
    // watching stays O(1) in context size and token cost instead of overflowing the context window.
    if (!lastScreenItemId_.isEmpty()) {
        sendJson(OpenAiRealtimeProtocol::buildItemDeleteMessage(lastScreenItemId_));
    }
    const QString nextId = u"nexa_scr_%1"_s.arg(++screenItemSeq_);
    sendJson(OpenAiRealtimeProtocol::buildImageFrameItemMessage(jpegBytes, mimeType, nextId));
    lastScreenItemId_ = nextId;
}

void OpenAiRealtimeSession::flushPendingQueues() {
    if (status_ != LiveSessionStatus::Ready || !socket_) return;

    while (!pendingAudio_.empty()) {
        const QByteArray chunk = std::move(pendingAudio_.front());
        pendingAudio_.pop_front();
        pendingAudioBytes_ -= chunk.size();
        const QByteArray pcm24k = OpenAiRealtimeProtocol::resamplePcm16kTo24k(chunk, audioResampler_);
        if (!pcm24k.isEmpty()) {
            sendJson(OpenAiRealtimeProtocol::buildAudioAppendMessage(pcm24k));
        }
    }
    pendingAudioBytes_ = 0;

    flushPendingVideoFrame();

    while (!pendingText_.empty()) {
        const PendingText item = std::move(pendingText_.front());
        pendingText_.pop_front();
        sendJson(OpenAiRealtimeProtocol::buildUserTextItemMessage(item.text));
        if (item.endOfTurn) {
            responseActive_ = true;
            sendJson(OpenAiRealtimeProtocol::buildResponseCreateMessage());
        }
    }
}

void OpenAiRealtimeSession::flushPendingVideoFrame() {
    if (status_ != LiveSessionStatus::Ready || !socket_ || pendingVideoFrame_.isEmpty() || !imageInputSupported_) {
        return;
    }
    if (socket_->bytesToWrite() > maxVideoBacklogBytes_) return;

    const QByteArray frame = std::exchange(pendingVideoFrame_, {});
    sendImageFrame(frame);
}

void OpenAiRealtimeSession::failSession(ErrorCode code, const QString &rawMessage) {
    setupTimer_.stop();
    clearPendingQueues();
    if (failedEmitted_) return;
    failedEmitted_ = true;
    const QString safeMessage = OpenAiRealtimeProtocol::redactSecrets(rawMessage, config_.apiKey);
    if (redactedEndpoint_.isEmpty()) {
        qCWarning(lcAi).noquote() << "openai-realtime: failed:" << safeMessage;
    } else {
        qCWarning(lcAi).noquote() << "openai-realtime: failed (" << redactedEndpoint_ << "):" << safeMessage;
    }
    setStatus(LiveSessionStatus::Error);
    emit failed(Error{code, safeMessage});
}

void OpenAiRealtimeSession::onSocketConnected() {
    SocketCallbackGuard cbGuard(this, &socketCallbackDepth_);
    if (closingIntentional_ || !socket_) return;
    qCDebug(lcAi) << "openai-realtime: WebSocket connected; sending session.update to" << redactedEndpoint_;
    sessionUpdateSent_ = true;
    sendJson(OpenAiRealtimeProtocol::buildSessionUpdateMessage(config_));
}

void OpenAiRealtimeSession::onSocketDisconnected() {
    SocketCallbackGuard cbGuard(this, &socketCallbackDepth_);
    setupTimer_.stop();
    clearPendingQueues();
    pendingToolCallIds_.clear();
    audioResampler_.reset();
    lastScreenItemId_.clear();
    responseActive_ = false;

    const QPointer<OpenAiRealtimeSession> guard(this);
    const bool intentional = closingIntentional_;
    closingIntentional_ = false;

    const QWebSocketProtocol::CloseCode closeCode =
        socket_ ? socket_->closeCode() : QWebSocketProtocol::CloseCodeNormal;
    const QString closeReason = socket_ ? socket_->closeReason() : QString();

    if (intentional) {
        setStatus(LiveSessionStatus::Disconnected);
        emit disconnected();
        return;
    }

    const bool abnormalClose =
        (closeCode != QWebSocketProtocol::CloseCodeNormal && closeCode != 0)
        || status_ == LiveSessionStatus::Connecting;

    if (abnormalClose && !failedEmitted_) {
        const QAbstractSocket::SocketError sockErr =
            socket_ ? socket_->error() : QAbstractSocket::UnknownSocketError;
        if (sockErr != QAbstractSocket::UnknownSocketError && sockErr != QAbstractSocket::RemoteHostClosedError) {
            const QString detail = socket_->errorString();
            failSession(mapSocketError(sockErr, closeCode, detail), detail);
        } else {
            QString detail = closeReason.trimmed();
            if (detail.isEmpty()) {
                detail = (status_ == LiveSessionStatus::Connecting)
                             ? u"OpenAI Realtime closed before setup completed (code %1)."_s.arg(int(closeCode))
                             : u"OpenAI Realtime connection closed unexpectedly (code %1)."_s.arg(int(closeCode));
            }
            failSession(mapSocketError(QAbstractSocket::RemoteHostClosedError, closeCode, detail), detail);
        }
    } else if (status_ != LiveSessionStatus::Error) {
        setStatus(LiveSessionStatus::Disconnected);
    }

    if (guard) emit disconnected();
}

void OpenAiRealtimeSession::onTextMessage(const QString &message) {
    SocketCallbackGuard cbGuard(this, &socketCallbackDepth_);
    handleServerPayload(message.toUtf8());
}

void OpenAiRealtimeSession::onBinaryMessage(const QByteArray &message) {
    SocketCallbackGuard cbGuard(this, &socketCallbackDepth_);
    handleServerPayload(message);
}

void OpenAiRealtimeSession::handleServerPayload(const QByteArray &payload) {
    if (closingIntentional_) return;

    const QPointer<OpenAiRealtimeSession> guard(this);
    const Result<OpenAiRealtimeEvent> parsed = OpenAiRealtimeProtocol::parseServerMessage(payload);
    if (!parsed) {
        if (parsed.error().code == ErrorCode::Parse) {
            qCWarning(lcAi).noquote() << "openai-realtime: ignoring unreadable server frame";
            return;
        }
        failSession(parsed.error().code, parsed.error().message);
        if (guard && socket_ && socket_->state() != QAbstractSocket::UnconnectedState) {
            closingIntentional_ = true;
            socket_->close();
        }
        return;
    }

    const OpenAiRealtimeEvent &event = parsed.value();
    switch (event.kind) {
    case OpenAiRealtimeEvent::Kind::SessionReady:
        if (!sessionUpdateSent_ && socket_) {
            sessionUpdateSent_ = true;
            sendJson(OpenAiRealtimeProtocol::buildSessionUpdateMessage(config_));
        }
        if (status_ == LiveSessionStatus::Connecting) {
            setupTimer_.stop();
            setStatus(LiveSessionStatus::Ready);
            qCDebug(lcAi) << "openai-realtime: session ready";
            emit connected();
            if (guard && status_ == LiveSessionStatus::Ready) {
                flushPendingQueues();
            }
        }
        break;

    case OpenAiRealtimeEvent::Kind::ResponseCreated:
        responseActive_ = true;
        break;

    case OpenAiRealtimeEvent::Kind::ModelAudio:
        responseActive_ = true;
        emit audioDeltaPcm24k(event.audioPcm24k);
        break;

    case OpenAiRealtimeEvent::Kind::OutputTranscript:
        responseActive_ = true;
        emit outputTranscriptDelta(event.text);
        break;

    case OpenAiRealtimeEvent::Kind::InputTranscript:
        emit inputTranscriptReceived(event.text);
        break;

    case OpenAiRealtimeEvent::Kind::ToolCall:
        if (!event.toolCall.id.isEmpty()) pendingToolCallIds_.insert(event.toolCall.id);
        emit toolCallRequested(event.toolCall);
        break;

    case OpenAiRealtimeEvent::Kind::Interrupted:
        responseActive_ = false;
        emit interrupted();
        break;

    case OpenAiRealtimeEvent::Kind::TurnComplete:
        responseActive_ = false;
        emit turnComplete();
        break;

    case OpenAiRealtimeEvent::Kind::RecoverableError:
        if (OpenAiRealtimeProtocol::isImageUnsupportedError(event.errorCode, event.text)) {
            if (imageInputSupported_) {
                imageInputSupported_ = false;
                pendingVideoFrame_.clear();
                lastScreenItemId_.clear();
                qCWarning(lcAi).noquote()
                    << "openai-realtime: model does not support input_image; continuing with audio/text/tools ("
                    << OpenAiRealtimeProtocol::redactSecrets(event.text, config_.apiKey) << ")";
            }
        } else {
            if (event.errorCode == u"response_cancel_not_active"_s) responseActive_ = false;
            qCDebug(lcAi).noquote() << "openai-realtime: ignoring non-fatal server error" << event.errorCode << ":"
                                    << OpenAiRealtimeProtocol::redactSecrets(event.text, config_.apiKey);
        }
        break;

    case OpenAiRealtimeEvent::Kind::Unknown:
        break;
    }
}

void OpenAiRealtimeSession::onSocketError(QAbstractSocket::SocketError error) {
    SocketCallbackGuard cbGuard(this, &socketCallbackDepth_);
    if (closingIntentional_) return;

    const QWebSocketProtocol::CloseCode closeCode =
        socket_ ? socket_->closeCode() : QWebSocketProtocol::CloseCodeNormal;
    if (error == QAbstractSocket::RemoteHostClosedError
        && closeCode == QWebSocketProtocol::CloseCodeNormal
        && status_ == LiveSessionStatus::Ready) {
        return;
    }

    QString detail = socket_ ? socket_->errorString() : u"WebSocket error."_s;
    if (socket_ && !socket_->closeReason().trimmed().isEmpty()) {
        detail += u" ("_s + socket_->closeReason().trimmed() + u")"_s;
    }
    failSession(mapSocketError(error, closeCode, detail), detail);
}

void OpenAiRealtimeSession::onSslErrors(const QList<QSslError> &errors) {
    SocketCallbackGuard cbGuard(this, &socketCallbackDepth_);
    if (closingIntentional_) return;
    QStringList reasons;
    reasons.reserve(errors.size());
    for (const QSslError &err : errors) reasons.append(err.errorString());
    const QString detail = reasons.isEmpty()
                               ? u"TLS handshake failed."_s
                               : u"TLS handshake failed: %1"_s.arg(reasons.join(u"; "_s));
    const QPointer<OpenAiRealtimeSession> guard(this);
    failSession(ErrorCode::Network, detail);
    if (guard && socket_) {
        closingIntentional_ = true;
        socket_->abort();
    }
}

void OpenAiRealtimeSession::onBytesWritten(qint64) {
    SocketCallbackGuard cbGuard(this, &socketCallbackDepth_);
    if (status_ == LiveSessionStatus::Ready) {
        flushPendingVideoFrame();
    }
}

void OpenAiRealtimeSession::onSetupTimeout() {
    if (status_ != LiveSessionStatus::Connecting) return;
    const QPointer<OpenAiRealtimeSession> guard(this);
    failSession(ErrorCode::Timeout, u"OpenAI Realtime setup handshake timed out."_s);
    if (guard && socket_) {
        closingIntentional_ = true;
        socket_->abort();
        closingIntentional_ = false;
    }
}

} // namespace nexa
