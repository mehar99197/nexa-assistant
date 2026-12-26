#include "NexaAiLiveSession.h"

#include "IPhoneDeviceController.h"
#include "PhoneDeviceTools.h"
#include "WakeWordParser.h"
#include "core/Logging.h"
#include "core/account/AccountManager.h"
#include "core/ai/ChatStream.h"
#include "core/ai/OpenAiProvider.h"
#include "core/config/Config.h"
#include "core/live/LiveVoiceControl.h"
#include "voice/stt/CloudRecognizer.h"
#include "voice/tts/CloudSynthesizer.h"
#include "voice/tts/LiveAudioPlayer.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QPointer>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr int kTargetAudioRate = LiveAudioPlayer::kDefaultSampleRate; // 24 kHz mono Int16
constexpr int kMicBytesPerSecond = 16'000 * 2;
constexpr qsizetype kPreRollMaxBytes = kMicBytesPerSecond * 300 / 1000;      // 300 ms
constexpr qsizetype kMinUtteranceBytes = kMicBytesPerSecond * 300 / 1000;    // 300 ms
constexpr qsizetype kMaxUtteranceBytes = kMicBytesPerSecond * 20;            // 20 s
constexpr qint64 kMinSpeechMs = 250;
constexpr qint64 kSpeechEndSilenceMs = 1'100;
constexpr double kSpeechStartLevel = 0.30;                                   // ~ -39.6 dBFS
constexpr double kSpeechKeepLevel = 0.22;                                    // ~ -43.4 dBFS
constexpr qint64 kCameraFrameFreshMs = 15'000;
constexpr qint64 kEchoTailCooldownMs = 300;
constexpr int kAuthRefreshTimeoutMs = 8'000;
constexpr qsizetype kMaxHistoryMessages = 16;
constexpr int kMaxLiveToolSteps = 8;

constexpr auto kDefaultModel = "nexa-fast";
constexpr auto kDefaultSttModel = "nexa-transcribe";
constexpr auto kDefaultTtsModel = "nexa-tts";
constexpr auto kDefaultTtsVoice = "troy";

bool isEndpointUnsupported(const Error &error) {
    return error.code == ErrorCode::Http
           && (error.message.startsWith(u"HTTP 404"_s) || error.message.startsWith(u"HTTP 405"_s)
               || error.message.startsWith(u"HTTP 501"_s) || error.message.startsWith(u"HTTP 503"_s));
}

bool isHttp401(const Error &error) {
    return error.code == ErrorCode::Unauthorized && error.message.startsWith(u"HTTP 401"_s);
}

bool isHttp403(const Error &error) {
    return error.code == ErrorCode::Unauthorized && error.message.startsWith(u"HTTP 403"_s);
}

bool looksLikeVisionRejection(const Error &error) {
    if (error.code != ErrorCode::Http) return false;
    const QString msg = error.message.toLower();
    if (msg.startsWith(u"http 400"_s) || msg.startsWith(u"http 415"_s) || msg.startsWith(u"http 422"_s)) {
        return msg.contains(u"image"_s) || msg.contains(u"vision"_s) || msg.contains(u"multimodal"_s)
               || msg.contains(u"modality"_s);
    }
    // Nexa AI relay returns 502 "model provider refused the request" when an upstream text-only model rejects image_url.
    return msg.startsWith(u"http 502"_s) && msg.contains(u"refused the request"_s);
}

QString defaultSystemInstruction() {
    return u"You are Nexa Live running directly on the user's Android phone via Nexa AI. "
           "Reply concisely in short, natural spoken sentences without heavy Markdown formatting. "
           "Match the user's language (English, Urdu, or Roman Urdu). "
           "When a phone camera frame is attached, answer directly based on what you see."_s;
}

} // namespace

NexaAiLiveSession::NexaAiLiveSession(AccountManager *account, QObject *parent)
    : ILiveSession(parent), account_(account), http_(new HttpClient(QCoreApplication::instance())) {
    authRetryTimer_.setSingleShot(true);
    authRetryTimer_.setInterval(kAuthRefreshTimeoutMs);
    connect(&authRetryTimer_, &QTimer::timeout, this, [this] {
        if (tearingDown_ || status_ != LiveSessionStatus::Ready || !pendingAuthRetry_) return;
        const PendingAuthRetry retry = std::exchange(pendingAuthRetry_, std::nullopt).value();
        failSession(ErrorCode::Unauthorized,
                    tr("Could not refresh your Nexa AI session (%1).").arg(retry.originalError));
    });

    if (account_) {
        connect(http_, &HttpClient::nexaRemaining, account_, &AccountManager::noteUsageRemaining);
        connect(account_, &AccountManager::featuresChanged, this, &NexaAiLiveSession::checkLiveEntitlement);
        connect(account_, &AccountManager::entitlementChanged, this, &NexaAiLiveSession::checkLiveEntitlement);
        connect(account_, &AccountManager::tokenRefreshed, this, &NexaAiLiveSession::onAccountRefreshSettled);
        connect(account_, &AccountManager::activationFinished, this, &NexaAiLiveSession::onAccountRefreshSettled);
        connect(account_, &AccountManager::statusChanged, this, &NexaAiLiveSession::onAccountRefreshSettled);
    }
}

NexaAiLiveSession::~NexaAiLiveSession() {
    tearingDown_ = true;
    ++sessionGen_;
    cancelTurnWork();
    provider_.reset();
    if (http_) {
        HttpClient *client = std::exchange(http_, nullptr);
        client->disconnect();
        if (QCoreApplication::instance() && !QCoreApplication::closingDown()) {
            // Defer deletion one queued turn so any SseChatStream::deleteLater() and its reparented
            // QNetworkReply are destroyed strictly before QNetworkAccessManager tears down.
            QMetaObject::invokeMethod(client, &QObject::deleteLater, Qt::QueuedConnection);
        } else {
            delete client;
        }
    }
}

void NexaAiLiveSession::setDeviceController(IPhoneDeviceController *device) {
    if (deviceExecutor_) deviceExecutor_->cancelAll();
    liveToolsRunning_ = false;
    device_ = device;
    deviceExecutor_.reset();
    deviceTools_.reset();
    if (device_) {
        deviceTools_ = std::make_unique<ToolRegistry>();
        registerPhoneDeviceTools(deviceTools_.get(), device_);
        deviceExecutor_ = std::make_unique<ToolExecutor>(deviceTools_.get(), &policy_, &audit_, this);
    }
}

bool NexaAiLiveSession::isEntitled(QString *reasonOut) const {
    if (!account_) {
        if (reasonOut) *reasonOut = tr("Nexa AI requires a Pro or Team plan.");
        return false;
    }
    if (!account_->verifiedFeatures().nexaAi) {
        if (reasonOut) {
            *reasonOut = tr("Nexa AI requires a Pro or Team plan. Sign in or activate a Pro licence in Live Setup.");
        }
        return false;
    }
    if (account_->licenseToken().trimmed().isEmpty()) {
        if (reasonOut) {
            *reasonOut = tr("Nexa AI licence token is not ready yet. Check your internet connection and try again.");
        }
        return false;
    }
    return true;
}

QByteArray NexaAiLiveSession::resampleTo24kMono(const PcmAudio &audio) {
    if (audio.samples.isEmpty() || audio.sampleRate <= 0 || audio.channels <= 0) return {};
    if (audio.sampleRate == kTargetAudioRate && audio.channels == 1) return audio.samples;

    const int srcCh = std::max(1, audio.channels);
    const qsizetype inFrames = audio.samples.size() / (qsizetype(2) * srcCh);
    if (inFrames <= 0) return {};

    const double ratio = double(kTargetAudioRate) / double(audio.sampleRate);
    const qsizetype outFrames = std::max<qsizetype>(1, qsizetype(std::llround(double(inFrames) * ratio)));
    QByteArray out(outFrames * 2, Qt::Uninitialized);
    const char *raw = audio.samples.constData();
    char *dst = out.data();

    const auto monoSampleAt = [&](qsizetype frameIdx) -> double {
        const qsizetype cf = std::clamp<qsizetype>(frameIdx, 0, inFrames - 1);
        double acc = 0.0;
        for (int c = 0; c < srcCh; ++c) {
            qint16 s = 0;
            std::memcpy(&s, raw + (cf * srcCh + c) * 2, sizeof(s));
            acc += double(qFromLittleEndian(s)) / 32768.0;
        }
        return acc / double(srcCh);
    };

    for (qsizetype i = 0; i < outFrames; ++i) {
        const double pos = double(i) / ratio;
        const qsizetype f0 = qsizetype(pos);
        const qsizetype f1 = std::min(inFrames - 1, f0 + 1);
        const double frac = pos - double(f0);
        const double v = monoSampleAt(f0) * (1.0 - frac) + monoSampleAt(f1) * frac;
        const qint16 s = qToLittleEndian(qint16(std::clamp(std::llround(v * 32767.0), -32768LL, 32767LL)));
        std::memcpy(dst + i * 2, &s, sizeof(s));
    }
    return out;
}

void NexaAiLiveSession::connectSession(const LiveSessionConfig &config) {
    ++sessionGen_;
    cancelTurnWork();
    resetVad();

    config_ = config;
    if (config_.model.trimmed().isEmpty()) config_.model = QString::fromLatin1(kDefaultModel);
    if (config_.voiceName.trimmed().isEmpty()) config_.voiceName = QString::fromLatin1(kDefaultTtsVoice);
    if (config_.systemInstruction.trimmed().isEmpty()) config_.systemInstruction = defaultSystemInstruction();

    history_.clear();
    latestFrameJpeg_.clear();
    latestFrameClock_.invalidate();
    sttDisabledForSession_ = false;
    ttsDisabledForSession_ = false;
    modelBlind_ = false;
    pendingBlind_ = false;
    playbackStoppedClock_.invalidate();

    QString why;
    if (!isEntitled(&why)) {
        failSession(ErrorCode::Unauthorized, why);
        return;
    }

    setStatus(LiveSessionStatus::Ready);
    emit connected();
}

void NexaAiLiveSession::disconnectSession() {
    ++sessionGen_;
    cancelTurnWork();
    resetVad();
    history_.clear();
    latestFrameJpeg_.clear();
    latestFrameClock_.invalidate();
    const bool wasConnected = status_ != LiveSessionStatus::Disconnected;
    setStatus(LiveSessionStatus::Disconnected);
    if (wasConnected && !tearingDown_) emit disconnected();
}

void NexaAiLiveSession::setPlaybackActive(bool active) {
    if (playbackActive_ == active) return;
    playbackActive_ = active;
    if (active) {
        playbackStoppedClock_.invalidate();
        resetVad();
    } else {
        playbackStoppedClock_.restart();
    }
}

void NexaAiLiveSession::sendAudioPcm16k(const QByteArray &pcm16kMono) {
    if (status_ != LiveSessionStatus::Ready || pcm16kMono.isEmpty() || sttDisabledForSession_) return;
    // Ignore mic input while an answer, tool call, STT call, token refresh, or TTS playback (plus short speaker
    // echo tail) is in flight so phone speakers cannot echo back into Nexa AI speech recognition.
    const bool inEchoTail =
        playbackStoppedClock_.isValid() && playbackStoppedClock_.elapsed() < kEchoTailCooldownMs;
    if (chatStream_ || liveToolsRunning_ || pendingAuthRetry_.has_value() || sttInFlight_ || ttsInFlight_
        || playbackActive_ || inEchoTail) {
        resetVad();
        return;
    }

    const qint64 chunkMs = std::max<qint64>(1, (qint64(pcm16kMono.size()) * 1000) / kMicBytesPerSecond);
    const double level = LiveAudioPlayer::computeLevel(pcm16kMono);

    if (!vadInSpeech_) {
        vadPreRoll_.append(pcm16kMono);
        if (vadPreRoll_.size() > kPreRollMaxBytes) {
            vadPreRoll_.remove(0, vadPreRoll_.size() - kPreRollMaxBytes);
        }
        if (level >= kSpeechStartLevel) {
            vadInSpeech_ = true;
            vadUtterance_ = std::exchange(vadPreRoll_, {});
            vadSpeechMs_ = chunkMs;
            vadSilenceMs_ = 0;
            emit statusNotice(tr("Listening…"));
        }
        return;
    }

    vadUtterance_.append(pcm16kMono);
    if (level >= kSpeechKeepLevel) {
        vadSpeechMs_ += chunkMs;
        vadSilenceMs_ = 0;
    } else {
        vadSilenceMs_ += chunkMs;
    }

    if (vadSilenceMs_ >= kSpeechEndSilenceMs || vadUtterance_.size() >= kMaxUtteranceBytes) {
        flushSpeech();
    }
}

void NexaAiLiveSession::flushSpeech() {
    if (status_ != LiveSessionStatus::Ready || !vadInSpeech_) {
        resetVad();
        return;
    }
    const QByteArray pcm = std::exchange(vadUtterance_, {});
    const qint64 speechMs = vadSpeechMs_;
    resetVad();
    if (pcm.size() >= kMinUtteranceBytes && speechMs >= kMinSpeechMs) {
        transcribeUtterance(pcm);
    }
}

void NexaAiLiveSession::sendVideoFrameJpeg(const QByteArray &jpegBytes) {
    if (status_ != LiveSessionStatus::Ready || jpegBytes.isEmpty()) return;
    latestFrameJpeg_ = jpegBytes;
    latestFrameClock_.restart();
}

void NexaAiLiveSession::clearScreenContext() {
    latestFrameJpeg_.clear();
    latestFrameClock_.invalidate();
}

void NexaAiLiveSession::sendUserText(const QString &text, bool endOfTurn) {
    Q_UNUSED(endOfTurn)
    QString trimmed = text.trimmed();
    if (trimmed.isEmpty() || status_ != LiveSessionStatus::Ready) return;

    QString why;
    if (!isEntitled(&why)) {
        failSession(ErrorCode::Unauthorized, why);
        return;
    }

    cancelTurnWork();
    resetVad();

    // Strip optional leading wake phrase ("Hey Nexa flashlight on" -> "flashlight on").
    QString fastCandidate = trimmed;
    if (const WakeParseResult wake = WakeWordParser::parse(trimmed); wake.matched && wake.hasCommand) {
        fastCandidate = wake.command;
    }

    // Instant zero-AI local fast path for direct Android control commands during Live Mode.
    if (device_ && device_->isDeviceControlAvailable() && deviceExecutor_) {
        if (const std::optional<FastAndroidCommand> fast = matchFastAndroidCommand(fastCandidate)) {
            liveToolsRunning_ = true;
            const quint64 sGen = sessionGen_;
            const quint64 tGen = turnGen_;
            const QString toolName = fast->tool;
            const QString ack = fast->spokenAck;
            emit statusNotice(ack);
            const QPointer<NexaAiLiveSession> self(this);
            deviceExecutor_->execute(
                toolName, fast->arguments, u"live-phone-fast"_s,
                [self, sGen, tGen, trimmed, toolName, ack](Result<ToolResult> res) {
                    if (!self || self->tearingDown_ || self->sessionGen_ != sGen || self->turnGen_ != tGen
                        || self->status_ != LiveSessionStatus::Ready) {
                        return;
                    }
                    self->liveToolsRunning_ = false;
                    if (!res && toolName == u"android_open_app"_s) {
                        // Fall back seamlessly to Pro Nexa AI agentic loop if no installed app matched.
                        self->liveToolStep_ = 0;
                        const bool attachFrame =
                            !self->modelBlind_ && !self->latestFrameJpeg_.isEmpty()
                            && (!self->latestFrameClock_.isValid()
                                || self->latestFrameClock_.elapsed() <= kCameraFrameFreshMs);
                        self->dispatchChat(trimmed, attachFrame, false);
                        return;
                    }
                    const QString rawText = res ? res.value().text.trimmed() : res.error().message;
                    QString reply = rawText.isEmpty() ? ack : rawText;
                    if (res && toolName == u"android_device_info"_s) {
                        reply = formatAndroidDeviceInfoReply(rawText);
                    }
                    self->history_.append(ChatMessage{Role::User, trimmed});
                    self->history_.append(ChatMessage{Role::Assistant, reply});
                    while (self->history_.size() > kMaxHistoryMessages) self->history_.removeFirst();
                    emit self->outputTranscriptDelta(reply);
                    if (self->config_.requestAudioOutput) {
                        if (self->device_) self->device_->speak(reply);
                    }
                    emit self->turnComplete();
                });
            return;
        }
    }

    liveToolStep_ = 0;
    const bool attachFrame = !modelBlind_ && !latestFrameJpeg_.isEmpty()
                             && (!latestFrameClock_.isValid() || latestFrameClock_.elapsed() <= kCameraFrameFreshMs);
    dispatchChat(trimmed, attachFrame, false);
}

void NexaAiLiveSession::sendToolResponse(const QString &, const QString &, const QString &, bool,
                                         const std::optional<ImageAttachment> &) {}

void NexaAiLiveSession::interrupt() {
    if (status_ != LiveSessionStatus::Ready) return;
    cancelTurnWork();
    resetVad();
    emit interrupted();
}

void NexaAiLiveSession::setStatus(LiveSessionStatus next) {
    if (status_ == next) return;
    status_ = next;
    if (!tearingDown_) emit statusChanged(next);
}

void NexaAiLiveSession::failSession(ErrorCode code, const QString &message) {
    ++sessionGen_;
    cancelTurnWork();
    resetVad();
    setStatus(LiveSessionStatus::Error);
    if (!tearingDown_) emit failed(Error{code, message});
}

void NexaAiLiveSession::checkLiveEntitlement() {
    if (tearingDown_ || status_ != LiveSessionStatus::Ready) return;
    QString why;
    if (!isEntitled(&why)) {
        failSession(ErrorCode::Unauthorized, why);
    }
}

void NexaAiLiveSession::onAccountRefreshSettled() {
    if (tearingDown_ || status_ != LiveSessionStatus::Ready || !pendingAuthRetry_ || !account_
        || account_->isValidating()) {
        return;
    }
    const PendingAuthRetry retry = std::exchange(pendingAuthRetry_, std::nullopt).value();
    authRetryTimer_.stop();
    if (account_->verifiedFeatures().nexaAi && account_->hasFreshLicenseToken()) {
        dispatchChat(retry.userText, retry.includeCameraFrame, retry.retriedWithoutImage, true,
                     retry.isToolContinuation);
        return;
    }
    failSession(ErrorCode::Unauthorized,
                tr("Nexa AI requires an active Pro or Team plan (%1).").arg(retry.originalError));
}

void NexaAiLiveSession::resetVad() {
    vadPreRoll_.clear();
    vadUtterance_.clear();
    vadInSpeech_ = false;
    vadSpeechMs_ = 0;
    vadSilenceMs_ = 0;
}

void NexaAiLiveSession::cancelTurnWork() {
    ++turnGen_;
    authRetryTimer_.stop();
    pendingAuthRetry_.reset();
    pendingBlind_ = false;
    liveToolStep_ = 0;
    liveToolsRunning_ = false;
    pendingToolImages_.clear();
    if (deviceExecutor_) deviceExecutor_->cancelAll();
    if (!tearingDown_ && device_) device_->stopSpeaking();
    if (chatStream_) {
        std::shared_ptr<ChatStream> old = std::move(chatStream_);
        old->disconnect(this);
        old->cancel();
    }
    if (recognizer_) {
        std::unique_ptr<CloudRecognizer> old = std::move(recognizer_);
        old->disconnect(this);
        old->cancel();
        if (!tearingDown_) old.release()->deleteLater();
    }
    if (synthesizer_) {
        std::unique_ptr<CloudSynthesizer> old = std::move(synthesizer_);
        old->disconnect(this);
        old->cancel();
        if (!tearingDown_) old.release()->deleteLater();
    }
    sttInFlight_ = false;
    ttsInFlight_ = false;
    ttsQueue_.clear();
    currentReply_.clear();
    chunker_.reset();
}

void NexaAiLiveSession::transcribeUtterance(const QByteArray &pcm16k) {
    if (status_ != LiveSessionStatus::Ready || sttInFlight_ || sttDisabledForSession_) return;
    QString why;
    if (!isEntitled(&why)) {
        failSession(ErrorCode::Unauthorized, why);
        return;
    }

    CloudRecognizer::Settings stt;
    stt.providerName = u"Nexa AI"_s;
    stt.baseUrl = account_->nexaAiBaseUrl();
    stt.apiKey = account_->licenseToken(); // Never logged.
    stt.model = QString::fromLatin1(kDefaultSttModel);
    stt.language = u"auto"_s;

    recognizer_ = std::make_unique<CloudRecognizer>(http_, std::move(stt), this);
    sttInFlight_ = true;
    emit statusNotice(tr("Transcribing…"));

    const quint64 sGen = sessionGen_;
    const quint64 tGen = turnGen_;
    const QPointer<NexaAiLiveSession> self(this);
    recognizer_->transcribe(pcm16k, {}, [self, sGen, tGen](Result<QString> result) {
        if (!self || self->tearingDown_ || self->sessionGen_ != sGen || self->turnGen_ != tGen
            || self->status_ != LiveSessionStatus::Ready) {
            return;
        }
        self->sttInFlight_ = false;
        if (std::unique_ptr<CloudRecognizer> old = std::move(self->recognizer_)) {
            old->disconnect(self.data());
            old.release()->deleteLater();
        }

        if (!result) {
            const Error &err = result.error();
            if (err.code == ErrorCode::Cancelled) return;
            if (err.code == ErrorCode::Unauthorized) {
                if (self->account_ && !self->account_->isValidating()) self->account_->refresh();
                self->failSession(ErrorCode::Unauthorized,
                                  tr("Nexa AI requires an active Pro or Team plan (%1).").arg(err.message));
                return;
            }
            if (isEndpointUnsupported(err)) {
                self->sttDisabledForSession_ = true;
                emit self->statusNotice(tr("Voice transcription unavailable — type below to chat live with Nexa AI"));
                return;
            }
            qCDebug(lcVoice) << "nexa ai live stt error:" << err.message;
            emit self->statusNotice(tr("Could not transcribe — speak again or type below"));
            return;
        }

        const QString transcript = result.value().trimmed();
        if (transcript.isEmpty()) return;

        emit self->inputTranscriptReceived(transcript);
        if (self->status_ != LiveSessionStatus::Ready || self->sessionGen_ != sGen) return;

        const VoiceControlResult vc = LiveVoiceControl::parse(transcript);
        switch (vc.kind) {
        case VoiceControlKind::StopSpeaking:
        case VoiceControlKind::StopTask:
        case VoiceControlKind::StopEverything:
        case VoiceControlKind::Pause:
        case VoiceControlKind::Resume:
            return;
        case VoiceControlKind::PreemptAndRun:
            if (!vc.newCommand.isEmpty()) {
                self->sendUserText(vc.newCommand, true);
                return;
            }
            break;
        case VoiceControlKind::HideScreen:
        case VoiceControlKind::ShowScreen:
        case VoiceControlKind::None:
            break;
        }

        self->sendUserText(transcript, true);
    });
}

void NexaAiLiveSession::dispatchChat(const QString &userText, bool includeCameraFrame, bool retriedWithoutImage,
                                     bool retriedAfterAuthRefresh, bool isToolContinuation) {
    QString why;
    if (!isEntitled(&why)) {
        failSession(ErrorCode::Unauthorized, why);
        return;
    }

    // Proactively refresh an expired 15-minute JWT (e.g. after Android Doze / background sleep)
    // before sending a doomed HTTP 401 request, while still enforcing verified Pro entitlement.
    if (!retriedAfterAuthRefresh && !account_->hasFreshLicenseToken(5)) {
        pendingAuthRetry_ = PendingAuthRetry{
            .userText = userText,
            .includeCameraFrame = includeCameraFrame,
            .retriedWithoutImage = retriedWithoutImage,
            .isToolContinuation = isToolContinuation,
            .originalError = tr("session token expired"),
        };
        emit statusNotice(tr("Refreshing Nexa AI session…"));
        authRetryTimer_.start();
        if (!account_->isValidating()) account_->refresh();
        if (!account_->isValidating() && pendingAuthRetry_) onAccountRefreshSettled();
        return;
    }

    ProviderConfig cfg;
    cfg.id = u"nexa-ai"_s;
    cfg.kind = QString(kKindOpenAiCompatible);
    cfg.name = u"Nexa AI"_s;
    cfg.baseUrl = account_->nexaAiBaseUrl();
    cfg.apiKey = account_->licenseToken(); // Fresh Ed25519 JWT; never logged.
    cfg.defaultModel = config_.model.trimmed().isEmpty() ? QString::fromLatin1(kDefaultModel) : config_.model.trimmed();
    cfg.requiresKey = false;
    provider_ = std::make_unique<OpenAiProvider>(std::move(cfg), http_, this);

    ChatRequest req;
    req.model = config_.model.trimmed().isEmpty() ? QString::fromLatin1(kDefaultModel) : config_.model.trimmed();
    req.messages.append(ChatMessage{Role::System, config_.systemInstruction});
    for (const ChatMessage &msg : history_) req.messages.append(msg);

    bool sentToolImages = false;
    if (!isToolContinuation) {
        const QString wireText = retriedWithoutImage
            ? (userText + u"\n[Camera frame omitted: this model does not accept images.]"_s)
            : userText;
        ChatMessage userMsg{Role::User, wireText};
        if (includeCameraFrame && !latestFrameJpeg_.isEmpty()) {
            userMsg.images.append(ImageAttachment{latestFrameJpeg_, u"image/jpeg"_s});
        }
        req.messages.append(userMsg);
    } else if (!pendingToolImages_.isEmpty()) {
        if (!modelBlind_ && !retriedWithoutImage) {
            ChatMessage imgMsg{Role::User, u"Here is the screenshot captured by the tool."_s};
            imgMsg.images = pendingToolImages_;
            req.messages.append(imgMsg);
            sentToolImages = true;
        } else {
            req.messages.append(ChatMessage{
                Role::User,
                u"[Screenshot omitted: this model does not accept images. Use android_screen_snapshot instead.]"_s});
        }
    }
    if (device_ && device_->isDeviceControlAvailable() && deviceTools_) {
        req.tools = deviceTools_->specs();
    }

    currentReply_.clear();
    chunker_.reset();
    const quint64 sGen = sessionGen_;
    const quint64 tGen = turnGen_;
    chatStream_ = provider_->chat(req);
    ChatStream *rawStream = chatStream_.get();
    const QPointer<NexaAiLiveSession> self(this);

    connect(rawStream, &ChatStream::textDelta, this, [self, sGen, tGen](const QString &delta) {
        if (!self || self->tearingDown_ || self->sessionGen_ != sGen || self->turnGen_ != tGen
            || self->status_ != LiveSessionStatus::Ready || delta.isEmpty()) {
            return;
        }
        self->currentReply_ += delta;
        emit self->outputTranscriptDelta(delta);
        if (self->config_.requestAudioOutput && !self->ttsDisabledForSession_) {
            const QStringList chunks = self->chunker_.feed(delta);
            if (!chunks.isEmpty()) {
                self->ttsQueue_.append(chunks);
                self->pumpTts();
            }
        }
    });

    connect(rawStream, &ChatStream::finished, this,
            [self, sGen, tGen, userText, isToolContinuation](FinishReason reason) {
        if (!self || self->tearingDown_ || self->sessionGen_ != sGen || self->turnGen_ != tGen
            || self->status_ != LiveSessionStatus::Ready) {
            return;
        }
        const QList<ToolCall> calls = self->chatStream_ ? self->chatStream_->toolCalls() : QList<ToolCall>{};
        self->chatStream_.reset();
        if (reason == FinishReason::Cancelled) {
            self->pendingBlind_ = false;
            self->currentReply_.clear();
            self->chunker_.reset();
            return;
        }
        if (self->pendingBlind_) {
            self->modelBlind_ = true;
            self->pendingBlind_ = false;
        }
        if (isToolContinuation) {
            self->pendingToolImages_.clear();
        }

        const QString reply = std::exchange(self->currentReply_, {}).trimmed();
        if (!isToolContinuation) {
            self->history_.append(ChatMessage{Role::User, userText});
        }
        if (!calls.isEmpty() && self->deviceExecutor_ && self->liveToolStep_ < kMaxLiveToolSteps) {
            ChatMessage assistantMsg{Role::Assistant, reply};
            assistantMsg.toolCalls = calls;
            self->history_.append(assistantMsg);
            self->chunker_.reset();
            self->runLiveToolCalls(calls, sGen, tGen);
            return;
        }

        if (!reply.isEmpty()) self->history_.append(ChatMessage{Role::Assistant, reply});
        while (self->history_.size() > kMaxHistoryMessages) {
            self->history_.removeFirst();
        }
        while (!self->history_.isEmpty() && self->history_.first().role != Role::User) {
            self->history_.removeFirst();
        }

        if (self->config_.requestAudioOutput && !self->ttsDisabledForSession_) {
            const QStringList tail = self->chunker_.finish();
            if (!tail.isEmpty()) {
                self->ttsQueue_.append(tail);
                self->pumpTts();
            }
        } else {
            if (self->config_.requestAudioOutput && self->ttsDisabledForSession_ && self->device_ && !reply.isEmpty()) {
                self->device_->speak(reply);
            }
            self->chunker_.reset();
        }
        emit self->turnComplete();
    });

    connect(rawStream, &ChatStream::failed, this,
            [self, sGen, tGen, userText, includeCameraFrame, sentToolImages, retriedWithoutImage,
             retriedAfterAuthRefresh, isToolContinuation](const Error &err) {
                if (!self || self->tearingDown_ || self->sessionGen_ != sGen || self->turnGen_ != tGen
                    || self->status_ != LiveSessionStatus::Ready) {
                    return;
                }
                self->chatStream_.reset();
                self->currentReply_.clear();
                self->chunker_.reset();
                if (err.code == ErrorCode::Cancelled) {
                    self->pendingBlind_ = false;
                    return;
                }

                if ((includeCameraFrame || sentToolImages) && !retriedWithoutImage && looksLikeVisionRejection(err)) {
                    self->pendingBlind_ = true;
                    emit self->statusNotice(tr("Model does not accept images — answering text only"));
                    self->dispatchChat(userText, false, true, retriedAfterAuthRefresh, isToolContinuation);
                    return;
                }
                self->pendingBlind_ = false;

                if (err.code == ErrorCode::Unauthorized) {
                    // HTTP 401 with a still-entitled Pro account indicates an expired 15-minute JWT;
                    // refresh once and retry. HTTP 403 (AI_NOT_ENTITLED) always fails closed immediately.
                    if (isHttp401(err) && !retriedAfterAuthRefresh && self->account_
                        && self->account_->verifiedFeatures().nexaAi) {
                        self->pendingAuthRetry_ = PendingAuthRetry{
                            .userText = userText,
                            .includeCameraFrame = includeCameraFrame,
                            .retriedWithoutImage = retriedWithoutImage,
                            .isToolContinuation = isToolContinuation,
                            .originalError = err.message,
                        };
                        emit self->statusNotice(tr("Refreshing Nexa AI session…"));
                        self->authRetryTimer_.start();
                        if (!self->account_->isValidating()) self->account_->refresh();
                        if (!self->account_->isValidating() && self->pendingAuthRetry_) {
                            self->onAccountRefreshSettled();
                        }
                        return;
                    }
                    if (self->account_ && !self->account_->isValidating()) self->account_->refresh();
                    self->failSession(ErrorCode::Unauthorized,
                                      tr("Nexa AI requires an active Pro or Team plan (%1).").arg(err.message));
                    return;
                }

                self->failSession(err.code, err.message);
            });
}

void NexaAiLiveSession::runLiveToolCalls(QList<ToolCall> calls, quint64 sGen, quint64 tGen) {
    if (tearingDown_ || sessionGen_ != sGen || turnGen_ != tGen || status_ != LiveSessionStatus::Ready
        || !deviceExecutor_) {
        return;
    }
    if (calls.isEmpty()) {
        liveToolsRunning_ = false;
        ++liveToolStep_;
        dispatchChat({}, false, false, false, true);
        return;
    }

    liveToolsRunning_ = true;
    const ToolCall call = calls.takeFirst();
    emit statusNotice(tr("Running %1…").arg(call.name));
    const QJsonDocument argsDoc = QJsonDocument::fromJson(call.argumentsJson.toUtf8());
    const QJsonObject args = argsDoc.isObject() ? argsDoc.object() : QJsonObject{};

    const QPointer<NexaAiLiveSession> self(this);
    deviceExecutor_->execute(
        call.name, args, u"live-phone"_s,
        [self, sGen, tGen, call, remaining = std::move(calls)](Result<ToolResult> res) mutable {
            if (!self || self->tearingDown_ || self->sessionGen_ != sGen || self->turnGen_ != tGen
                || self->status_ != LiveSessionStatus::Ready) {
                return;
            }
            ChatMessage toolMsg{Role::Tool, res ? res.value().text : (u"Error: "_s + res.error().message)};
            toolMsg.toolCallId = call.id;
            toolMsg.toolName = call.name;
            self->history_.append(toolMsg);
            if (res && res.value().image) self->pendingToolImages_.append(*res.value().image);
            self->runLiveToolCalls(std::move(remaining), sGen, tGen);
        });
}

void NexaAiLiveSession::pumpTts() {
    if (tearingDown_ || status_ != LiveSessionStatus::Ready || ttsInFlight_ || ttsDisabledForSession_
        || !config_.requestAudioOutput || ttsQueue_.isEmpty()) {
        return;
    }
    if (!isEntitled()) {
        ttsQueue_.clear();
        return;
    }

    const QString sentence = ttsQueue_.takeFirst().trimmed();
    if (sentence.isEmpty()) {
        pumpTts();
        return;
    }

    CloudSynthesizer::Settings tts;
    tts.providerName = u"Nexa AI"_s;
    tts.baseUrl = account_->nexaAiBaseUrl();
    tts.apiKey = account_->licenseToken(); // Never logged.
    tts.model = QString::fromLatin1(kDefaultTtsModel);
    tts.voice = config_.voiceName.trimmed().isEmpty() ? QString::fromLatin1(kDefaultTtsVoice)
                                                      : config_.voiceName.trimmed();

    synthesizer_ = std::make_unique<CloudSynthesizer>(http_, std::move(tts), this);
    ttsInFlight_ = true;

    const quint64 sGen = sessionGen_;
    const quint64 tGen = turnGen_;
    const QPointer<NexaAiLiveSession> self(this);
    synthesizer_->synthesize(sentence, [self, sGen, tGen, sentence](Result<PcmAudio> result) {
        if (!self || self->tearingDown_ || self->sessionGen_ != sGen || self->turnGen_ != tGen
            || self->status_ != LiveSessionStatus::Ready) {
            return;
        }
        self->ttsInFlight_ = false;
        if (std::unique_ptr<CloudSynthesizer> old = std::move(self->synthesizer_)) {
            old->disconnect(self.data());
            old.release()->deleteLater();
        }

        if (result && !result.value().samples.isEmpty()) {
            const QByteArray pcm24k = resampleTo24kMono(result.value());
            if (!pcm24k.isEmpty()) emit self->audioDeltaPcm24k(pcm24k);
        } else if (!result && result.error().code != ErrorCode::Cancelled) {
            qCDebug(lcVoice) << "nexa ai live tts unavailable:" << result.error().message;
            if (result.error().code == ErrorCode::Unauthorized) {
                self->ttsQueue_.clear();
                if (isHttp403(result.error())) {
                    if (self->account_ && !self->account_->isValidating()) self->account_->refresh();
                    self->failSession(
                        ErrorCode::Unauthorized,
                        tr("Nexa AI requires an active Pro or Team plan (%1).").arg(result.error().message));
                } else if (self->account_ && !self->account_->isValidating()) {
                    self->account_->refresh();
                }
                return;
            }
            if (isEndpointUnsupported(result.error())) {
                self->ttsDisabledForSession_ = true;
                const QStringList pending = std::exchange(self->ttsQueue_, {});
                if (self->device_) {
                    self->device_->speak(sentence);
                    for (const QString &rest : pending) self->device_->speak(rest);
                }
                return;
            }
            if (self->device_) self->device_->speak(sentence);
        }
        self->pumpTts();
    });
}

} // namespace nexa
