#include "core/ai/GeminiLiveSession.h"

#include "core/Logging.h"
#include "core/ai/GeminiLiveProtocol.h"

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
    QPointer<GeminiLiveSession> obj;
    int *depth{nullptr};
    SocketCallbackGuard(GeminiLiveSession *o, int *d) : obj(o), depth(d) { ++(*depth); }
    ~SocketCallbackGuard() {
        if (obj) --(*depth);
    }
};

} // namespace

GeminiLiveSession::GeminiLiveSession(QObject *parent) : ILiveSession(parent) {
    setupTimer_.setSingleShot(true);
    connect(&setupTimer_, &QTimer::timeout, this, &GeminiLiveSession::onSetupTimeout);
}

GeminiLiveSession::~GeminiLiveSession() {
    closingIntentional_ = true;
    setupTimer_.stop();
    tearDownSocket();
}

void GeminiLiveSession::setSetupTimeoutMs(int timeoutMs) {
    setupTimeoutMs_ = std::max(100, timeoutMs);
}

void GeminiLiveSession::setMaxVideoBacklogBytes(qint64 bytes) {
    maxVideoBacklogBytes_ = std::max<qint64>(0, bytes);
}

void GeminiLiveSession::connectSession(const LiveSessionConfig &config) {
    setupTimer_.stop();
    tearDownSocket();
    clearPendingQueues();

    config_ = config;
    closingIntentional_ = false;
    failedEmitted_ = false;
    localInterruptPending_ = false;
    droppedVideoFrames_ = 0;

    if (config_.endpointUrl.trimmed().isEmpty() && config_.apiKey.trimmed().isEmpty()) {
        failSession(ErrorCode::Unauthorized, u"A Gemini API key is required for Gemini Live."_s);
        return;
    }

    const QNetworkRequest request = GeminiLiveProtocol::buildConnectRequest(config_);
    const QUrl url = request.url();
    redactedEndpoint_ = GeminiLiveProtocol::redactedEndpoint(url);

    const QString scheme = url.scheme().toLower();
    if (!url.isValid() || (scheme != u"ws"_s && scheme != u"wss"_s) || url.host().isEmpty()) {
        failSession(ErrorCode::InvalidArgument,
                    u"Invalid Gemini Live WebSocket endpoint (%1)."_s.arg(redactedEndpoint_));
        return;
    }
    if (scheme == u"wss"_s && !QSslSocket::supportsSsl()) {
        failSession(ErrorCode::NotSupported,
                    u"TLS (OpenSSL) is not available for secure Gemini Live connections."_s);
        return;
    }

    socket_ = std::make_unique<QWebSocket>(QString(), QWebSocketProtocol::VersionLatest);
    connect(socket_.get(), &QWebSocket::connected, this, &GeminiLiveSession::onSocketConnected);
    connect(socket_.get(), &QWebSocket::disconnected, this, &GeminiLiveSession::onSocketDisconnected);
    connect(socket_.get(), &QWebSocket::textMessageReceived, this, &GeminiLiveSession::onTextMessage);
    connect(socket_.get(), &QWebSocket::binaryMessageReceived, this, &GeminiLiveSession::onBinaryMessage);
    connect(socket_.get(), &QWebSocket::errorOccurred, this, &GeminiLiveSession::onSocketError);
    connect(socket_.get(), &QWebSocket::sslErrors, this, &GeminiLiveSession::onSslErrors);
    connect(socket_.get(), &QWebSocket::bytesWritten, this, &GeminiLiveSession::onBytesWritten);

    setStatus(LiveSessionStatus::Connecting);
    setupTimer_.start(setupTimeoutMs_);

    const QString model = config_.model.trimmed().isEmpty() ? GeminiLiveProtocol::defaultModel() : config_.model.trimmed();
    qCDebug(lcAi) << "gemini-live: connecting to" << redactedEndpoint_ << "model" << model;
    socket_->open(request);
}

void GeminiLiveSession::disconnectSession() {
    setupTimer_.stop();
    clearPendingQueues();
    localInterruptPending_ = false;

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

void GeminiLiveSession::sendAudioPcm16k(const QByteArray &pcm16kMono) {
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
    localInterruptPending_ = false;
    sendJson(GeminiLiveProtocol::buildAudioChunkMessage(pcm16kMono));
}

void GeminiLiveSession::sendVideoFrameJpeg(const QByteArray &jpegBytes) {
    if (jpegBytes.isEmpty()) return;

    if (status_ == LiveSessionStatus::Connecting) {
        if (!pendingVideoFrame_.isEmpty()) ++droppedVideoFrames_;
        pendingVideoFrame_ = jpegBytes;
        return;
    }

    if (status_ != LiveSessionStatus::Ready || !socket_) return;

    // Adaptive backpressure: if the socket still has queued bytes above our threshold, hold only
    // the newest frame and drop any older un-sent frame so visual context never lags behind reality.
    if (socket_->bytesToWrite() > maxVideoBacklogBytes_) {
        if (!pendingVideoFrame_.isEmpty()) ++droppedVideoFrames_;
        pendingVideoFrame_ = jpegBytes;
        return;
    }

    sendJson(GeminiLiveProtocol::buildVideoFrameMessage(jpegBytes));
}

void GeminiLiveSession::clearScreenContext() {
    pendingVideoFrame_.clear();
}

void GeminiLiveSession::sendUserText(const QString &text, bool endOfTurn) {
    if (text.isEmpty()) return;

    if (status_ == LiveSessionStatus::Connecting) {
        if (qsizetype(pendingText_.size()) >= kMaxPreReadyTexts) {
            pendingText_.pop_front();
        }
        pendingText_.push_back(PendingText{.text = text, .endOfTurn = endOfTurn});
        return;
    }

    if (status_ != LiveSessionStatus::Ready || !socket_) return;
    localInterruptPending_ = false;
    sendJson(GeminiLiveProtocol::buildUserTextMessage(text, endOfTurn));
}

void GeminiLiveSession::sendToolResponse(const QString &callId, const QString &toolName,
                                         const QString &resultText, bool ok,
                                         const std::optional<ImageAttachment> &image) {
    if (status_ != LiveSessionStatus::Ready || !socket_) {
        qCDebug(lcAi) << "gemini-live: dropping toolResponse while session is not Ready";
        return;
    }
    localInterruptPending_ = false;
    sendJson(GeminiLiveProtocol::buildToolResponseMessage(callId, toolName, resultText, ok));

    if (image.has_value() && !image->data.isEmpty()) {
        sendJson(GeminiLiveProtocol::buildVideoFrameMessage(image->data, image->mimeType));
    }
}

void GeminiLiveSession::interrupt() {
    pendingVideoFrame_.clear();
    if (status_ != LiveSessionStatus::Ready || !socket_) return;

    sendJson(GeminiLiveProtocol::buildInterruptMessage());
    if (!localInterruptPending_) {
        localInterruptPending_ = true;
        emit interrupted();
    }
}

void GeminiLiveSession::setStatus(LiveSessionStatus status) {
    if (status_ == status) return;
    status_ = status;
    emit statusChanged(status_);
}

void GeminiLiveSession::tearDownSocket() {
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

void GeminiLiveSession::clearPendingQueues() {
    pendingAudio_.clear();
    pendingAudioBytes_ = 0;
    pendingText_.clear();
    pendingVideoFrame_.clear();
}

void GeminiLiveSession::sendJson(const QJsonObject &message) {
    if (!socket_) return;
    const QByteArray payload = GeminiLiveProtocol::serializeMessage(message);
    socket_->sendTextMessage(QString::fromUtf8(payload));
}

void GeminiLiveSession::flushPendingQueues() {
    if (status_ != LiveSessionStatus::Ready || !socket_) return;

    while (!pendingAudio_.empty()) {
        const QByteArray chunk = std::move(pendingAudio_.front());
        pendingAudio_.pop_front();
        pendingAudioBytes_ -= chunk.size();
        sendJson(GeminiLiveProtocol::buildAudioChunkMessage(chunk));
    }
    pendingAudioBytes_ = 0;

    flushPendingVideoFrame();

    while (!pendingText_.empty()) {
        const PendingText item = std::move(pendingText_.front());
        pendingText_.pop_front();
        sendJson(GeminiLiveProtocol::buildUserTextMessage(item.text, item.endOfTurn));
    }
}

void GeminiLiveSession::flushPendingVideoFrame() {
    if (status_ != LiveSessionStatus::Ready || !socket_ || pendingVideoFrame_.isEmpty()) return;
    if (socket_->bytesToWrite() > maxVideoBacklogBytes_) return;

    const QByteArray frame = std::exchange(pendingVideoFrame_, {});
    sendJson(GeminiLiveProtocol::buildVideoFrameMessage(frame));
}

void GeminiLiveSession::failSession(ErrorCode code, const QString &rawMessage) {
    setupTimer_.stop();
    clearPendingQueues();
    if (failedEmitted_) return;
    failedEmitted_ = true;
    const QString safeMessage = GeminiLiveProtocol::redactSecrets(rawMessage, config_.apiKey);
    if (redactedEndpoint_.isEmpty()) {
        qCWarning(lcAi).noquote() << "gemini-live: failed:" << safeMessage;
    } else {
        qCWarning(lcAi).noquote() << "gemini-live: failed (" << redactedEndpoint_ << "):" << safeMessage;
    }
    setStatus(LiveSessionStatus::Error);
    emit failed(Error{code, safeMessage});
}

void GeminiLiveSession::onSocketConnected() {
    SocketCallbackGuard cbGuard(this, &socketCallbackDepth_);
    if (closingIntentional_ || !socket_) return;
    qCDebug(lcAi) << "gemini-live: WebSocket connected; sending setup to" << redactedEndpoint_;
    sendJson(GeminiLiveProtocol::buildSetupMessage(config_));
}

void GeminiLiveSession::onSocketDisconnected() {
    SocketCallbackGuard cbGuard(this, &socketCallbackDepth_);
    setupTimer_.stop();
    clearPendingQueues();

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

    const QPointer<GeminiLiveSession> guard(this);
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
                             ? u"Gemini Live closed before setup completed (code %1)."_s.arg(int(closeCode))
                             : u"Gemini Live connection closed unexpectedly (code %1)."_s.arg(int(closeCode));
            }
            failSession(mapSocketError(QAbstractSocket::RemoteHostClosedError, closeCode, detail), detail);
        }
    } else if (status_ != LiveSessionStatus::Error) {
        setStatus(LiveSessionStatus::Disconnected);
    }

    if (guard) emit disconnected();
}

void GeminiLiveSession::onTextMessage(const QString &message) {
    SocketCallbackGuard cbGuard(this, &socketCallbackDepth_);
    handleServerPayload(message.toUtf8());
}

void GeminiLiveSession::onBinaryMessage(const QByteArray &message) {
    SocketCallbackGuard cbGuard(this, &socketCallbackDepth_);
    // Google's Gemini Live endpoint delivers UTF-8 JSON payloads in WebSocket binary frames.
    handleServerPayload(message);
}

void GeminiLiveSession::handleServerPayload(const QByteArray &payload) {
    if (closingIntentional_) return;

    const QPointer<GeminiLiveSession> guard(this);
    const Result<QList<GeminiLiveEvent>> parsed = GeminiLiveProtocol::parseServerEvents(payload);
    if (!parsed) {
        if (parsed.error().code == ErrorCode::Parse) {
            qCWarning(lcAi).noquote() << "gemini-live: ignoring unreadable server frame";
            return;
        }
        failSession(parsed.error().code, parsed.error().message);
        if (guard && socket_ && socket_->state() != QAbstractSocket::UnconnectedState) {
            closingIntentional_ = true;
            socket_->close();
        }
        return;
    }

    for (const GeminiLiveEvent &event : parsed.value()) {
        if (!guard || closingIntentional_) return;

        switch (event.kind) {
        case GeminiLiveEvent::Kind::SetupComplete:
            if (status_ == LiveSessionStatus::Connecting) {
                setupTimer_.stop();
                setStatus(LiveSessionStatus::Ready);
                qCDebug(lcAi) << "gemini-live: session ready";
                emit connected();
                if (guard && status_ == LiveSessionStatus::Ready) {
                    flushPendingQueues();
                }
            }
            break;

        case GeminiLiveEvent::Kind::ModelAudio:
            localInterruptPending_ = false;
            emit audioDeltaPcm24k(event.audioPcm24k);
            break;

        case GeminiLiveEvent::Kind::ModelText:
        case GeminiLiveEvent::Kind::OutputTranscript:
            localInterruptPending_ = false;
            emit outputTranscriptDelta(event.text);
            break;

        case GeminiLiveEvent::Kind::InputTranscript:
            emit inputTranscriptReceived(event.text);
            break;

        case GeminiLiveEvent::Kind::ToolCall:
            localInterruptPending_ = false;
            for (const LiveToolCall &call : event.toolCalls) {
                if (!guard || closingIntentional_) return;
                emit toolCallRequested(call);
            }
            break;

        case GeminiLiveEvent::Kind::ToolCallCancellation:
            if (!event.cancelledIds.isEmpty()) {
                emit toolCallCancelled(event.cancelledIds);
            }
            break;

        case GeminiLiveEvent::Kind::Interrupted:
            if (localInterruptPending_) {
                localInterruptPending_ = false;
            } else {
                emit interrupted();
            }
            break;

        case GeminiLiveEvent::Kind::TurnComplete:
            localInterruptPending_ = false;
            emit turnComplete();
            break;

        case GeminiLiveEvent::Kind::GoAway:
            qCWarning(lcAi) << "gemini-live: server goAway, timeLeft =" << event.timeLeft;
            emit goAwayReceived(event.timeLeft);
            break;

        case GeminiLiveEvent::Kind::Unknown:
            break;
        }
    }
}

void GeminiLiveSession::onSocketError(QAbstractSocket::SocketError error) {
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

void GeminiLiveSession::onSslErrors(const QList<QSslError> &errors) {
    SocketCallbackGuard cbGuard(this, &socketCallbackDepth_);
    if (closingIntentional_) return;
    QStringList reasons;
    reasons.reserve(errors.size());
    for (const QSslError &err : errors) {
        reasons.append(err.errorString());
    }
    const QString detail = reasons.isEmpty()
                               ? u"TLS handshake failed."_s
                               : u"TLS handshake failed: %1"_s.arg(reasons.join(u"; "_s));
    const QPointer<GeminiLiveSession> guard(this);
    failSession(ErrorCode::Network, detail);
    if (guard && socket_) {
        closingIntentional_ = true;
        socket_->abort();
    }
}

void GeminiLiveSession::onBytesWritten(qint64) {
    SocketCallbackGuard cbGuard(this, &socketCallbackDepth_);
    if (status_ == LiveSessionStatus::Ready) {
        flushPendingVideoFrame();
    }
}

void GeminiLiveSession::onSetupTimeout() {
    if (status_ != LiveSessionStatus::Connecting) return;
    const QPointer<GeminiLiveSession> guard(this);
    failSession(ErrorCode::Timeout, u"Gemini Live setup handshake timed out."_s);
    if (guard && socket_) {
        closingIntentional_ = true;
        socket_->abort();
        closingIntentional_ = false;
    }
}

} // namespace nexa
