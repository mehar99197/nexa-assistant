#include "PhoneLiveController.h"

#include "IPhoneDeviceController.h"
#include "NexaAiLiveSession.h"
#include "Recorder.h"
#include "core/account/AccountManager.h"
#include "core/ai/GeminiLiveSession.h"
#include "core/live/LiveVoiceControl.h"
#include "voice/tts/LiveAudioPlayer.h"

#include <QBuffer>
#include <QCamera>
#include <QCameraDevice>
#include <QCameraFormat>
#include <QCoreApplication>
#include <QMediaCaptureSession>
#include <QMediaDevices>
#include <QMetaObject>
#include <QPermissions>
#include <QPointer>
#include <QScopeGuard>
#include <QThreadPool>
#include <QVideoFrame>
#include <QVideoSink>

#include <algorithm>
#include <limits>
#include <utility>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr int kCameraFrameIntervalMs = 1'000;
constexpr int kMaxCameraSide = 640;
constexpr int kCameraJpegQuality = 68;
constexpr int kTickerCoalesceMs = 80;
constexpr int kTokenRefreshWaitMs = 10'000;

QImage downscaleCameraImage(const QImage &image) {
    if (image.isNull()) return {};
    if (image.width() <= kMaxCameraSide && image.height() <= kMaxCameraSide) {
        return image.convertToFormat(QImage::Format_RGB888);
    }
    return image.scaled(kMaxCameraSide, kMaxCameraSide, Qt::KeepAspectRatio, Qt::FastTransformation)
        .convertToFormat(QImage::Format_RGB888);
}

QByteArray encodeCameraJpeg(const QImage &scaledRgb) {
    if (scaledRgb.isNull()) return {};
    QByteArray jpeg;
    QBuffer buf(&jpeg);
    buf.open(QIODevice::WriteOnly);
    scaledRgb.save(&buf, "JPEG", kCameraJpegQuality);
    return jpeg;
}

QCameraFormat pickEfficientCameraFormat(const QCameraDevice &device) {
    const QList<QCameraFormat> formats = device.videoFormats();
    QCameraFormat best;
    int bestPixels = std::numeric_limits<int>::max();
    for (const QCameraFormat &fmt : formats) {
        const QSize res = fmt.resolution();
        if (res.width() < 480 || res.height() < 360) continue;
        const int px = res.width() * res.height();
        if (px < bestPixels) {
            bestPixels = px;
            best = fmt;
        }
    }
    return best;
}

} // namespace

PhoneLiveController::PhoneLiveController(Recorder *recorder, AccountManager *account, QObject *parent)
    : QObject(parent),
      recorder_(recorder),
      account_(account),
      audioPlayer_(std::make_unique<LiveAudioPlayer>(this)),
      sessionFactory_([]() -> std::unique_ptr<ILiveSession> { return std::make_unique<GeminiLiveSession>(); }),
      nexaAiSessionFactory_([account]() -> std::unique_ptr<ILiveSession> {
          return std::make_unique<NexaAiLiveSession>(account);
      }) {
    tickerTimer_.setSingleShot(true);
    tickerTimer_.setInterval(kTickerCoalesceMs);
    connect(&tickerTimer_, &QTimer::timeout, this, [this] {
        if (!tickerDirty_) return;
        tickerDirty_ = false;
        emit stateChanged();
    });

    tokenWaitTimer_.setSingleShot(true);
    tokenWaitTimer_.setInterval(kTokenRefreshWaitMs);
    connect(&tokenWaitTimer_, &QTimer::timeout, this, [this] {
        if (!waitingForToken_ || !state_.isActive() || activeEngine_ != DirectLiveEngine::NexaAi) return;
        waitingForToken_ = false;
        const QString msg = tr("Could not refresh your Nexa AI licence token — check your connection and try again.");
        emit errorOccurred(msg);
        teardownSession(msg);
    });

    connect(audioPlayer_.get(), &LiveAudioPlayer::levelChanged, this, [this](double lvl) {
        if (state_.isActive()) emit levelChanged(lvl);
    });
    connect(audioPlayer_.get(), &LiveAudioPlayer::started, this, [this] {
        if (auto *nexa = qobject_cast<NexaAiLiveSession *>(session_.get())) nexa->setPlaybackActive(true);
        if (device_ && !liveTtsSpeaking_) {
            liveTtsSpeaking_ = true;
            device_->setTtsSpeaking(true);
        }
    });
    connect(audioPlayer_.get(), &LiveAudioPlayer::stopped, this, [this] {
        if (auto *nexa = qobject_cast<NexaAiLiveSession *>(session_.get())) nexa->setPlaybackActive(false);
        if (device_ && liveTtsSpeaking_) {
            liveTtsSpeaking_ = false;
            device_->setTtsSpeaking(false);
        }
    });

    if (account_) {
        connect(account_, &AccountManager::featuresChanged, this, &PhoneLiveController::onAccountEntitlementUpdated);
        connect(account_, &AccountManager::entitlementChanged, this, &PhoneLiveController::onAccountEntitlementUpdated);
        connect(account_, &AccountManager::tokenRefreshed, this, &PhoneLiveController::onAccountValidationSettled);
        connect(account_, &AccountManager::activationFinished, this, &PhoneLiveController::onAccountValidationSettled);
        connect(account_, &AccountManager::statusChanged, this, &PhoneLiveController::onAccountValidationSettled);
    }

    if (recorder_) {
        connect(recorder_, &Recorder::audioChunk, this, [this](const QByteArray &pcm16k) {
            if (!state_.isActive() || !state_.micActive() || !session_) return;
            if (session_->status() == LiveSessionStatus::Ready) {
                session_->sendAudioPcm16k(pcm16k);
            }
        });
        connect(recorder_, &Recorder::level, this, [this](double lvl) {
            if (state_.isActive() && (!audioPlayer_ || !audioPlayer_->isPlaying())) {
                emit levelChanged(lvl);
            }
        });
    }
}

PhoneLiveController::~PhoneLiveController() {
    tearingDown_ = true;
    stop();
}

void PhoneLiveController::setSessionFactory(std::function<std::unique_ptr<ILiveSession>()> factory) {
    if (factory) sessionFactory_ = std::move(factory);
}

void PhoneLiveController::setNexaAiSessionFactory(std::function<std::unique_ptr<ILiveSession>()> factory) {
    if (factory) nexaAiSessionFactory_ = std::move(factory);
}

void PhoneLiveController::setDeviceController(IPhoneDeviceController *device) {
    device_ = device;
    if (auto *nexa = qobject_cast<NexaAiLiveSession *>(session_.get())) {
        nexa->setDeviceController(device_);
    }
}

QString PhoneLiveController::engineKey() const {
    return activeEngine_ == DirectLiveEngine::NexaAi ? u"nexa-ai"_s : u"gemini-live"_s;
}

QString PhoneLiveController::engineLabel() const {
    return activeEngine_ == DirectLiveEngine::NexaAi ? tr("Nexa AI") : tr("Gemini Live");
}

bool PhoneLiveController::hasProEntitlement() const {
    return account_ != nullptr && account_->verifiedFeatures().nexaAi;
}

bool PhoneLiveController::isNexaAiReady() const {
    return hasProEntitlement() && account_->hasFreshLicenseToken();
}

bool PhoneLiveController::isCapturingSpeech() const {
    if (const auto *nexa = qobject_cast<const NexaAiLiveSession *>(session_.get())) {
        return nexa->isCapturingSpeech();
    }
    return false;
}

void PhoneLiveController::startNexaAi(const QString &model, const QString &voice) {
    // Strictly fail-closed: only verified Pro/Team accounts with `nexaAi` entitlement may start Nexa AI Live.
    if (!hasProEntitlement()) {
        emit errorOccurred(
            tr("Nexa AI Live requires a Pro or Team plan. Sign in or activate a Pro licence in Live Setup."));
        return;
    }

    stop();

    activeEngine_ = DirectLiveEngine::NexaAi;
    pendingNexaModel_ = model.trimmed().isEmpty() ? u"nexa-fast"_s : model.trimmed();
    pendingNexaVoice_ = voice.trimmed().isEmpty() ? u"troy"_s : voice.trimmed();
    voiceName_ = pendingNexaVoice_;
    transcript_.clear();
    state_.enter(LiveModeKind::Act, LiveEngineKind::Universal);
    setPhase(LivePhase::Starting);

    if (!account_->hasFreshLicenseToken()) {
        // Offline-grace Pro entitlement is verified or the 15-minute relay JWT expired (e.g. after
        // Android sleep); refresh cleanly before launching without aborting an in-flight validation.
        waitingForToken_ = true;
        setTicker(tr("Refreshing Nexa AI session…"));
        tokenWaitTimer_.start();
        if (!account_->isValidating()) account_->refresh();
        if (!account_->isValidating() && waitingForToken_) {
            onAccountValidationSettled();
            return;
        }
        emit stateChanged();
        return;
    }

    launchNexaAiSession();
    emit stateChanged();
}

void PhoneLiveController::launchNexaAiSession() {
    if (!isNexaAiReady()) {
        const QString msg = tr("Nexa AI Live requires an active Pro or Team plan.");
        emit errorOccurred(msg);
        teardownSession(msg);
        return;
    }

    waitingForToken_ = false;
    tokenWaitTimer_.stop();
    setTicker(tr("Connecting Nexa AI Live…"));

    session_ = nexaAiSessionFactory_ ? nexaAiSessionFactory_() : std::make_unique<NexaAiLiveSession>(account_);
    if (auto *nexa = qobject_cast<NexaAiLiveSession *>(session_.get())) {
        nexa->setDeviceController(device_);
    }
    ILiveSession *sess = session_.get();
    wireSessionSignals(sess);

    LiveSessionConfig cfg;
    cfg.model = pendingNexaModel_;
    cfg.voiceName = pendingNexaVoice_;
    cfg.requestAudioOutput = true;
    cfg.systemInstruction =
        u"You are Nexa Live running directly on the user's Android phone via Nexa AI. "
        "You can answer questions, see phone camera frames, AND control the entire Android device using your "
        "android_* tools (launch apps, read screen snapshots, tap/swipe/type, adjust volume/media/flashlight, "
        "set alarms/timers, open settings, dial/message). "
        "Be concise, natural, helpful, and responsive in short spoken sentences."_s;

    sess->connectSession(cfg);
}

void PhoneLiveController::start(const QString &apiKey, const QString &model, const QString &voice) {
    const QString key = apiKey.trimmed();
    if (key.isEmpty()) {
        emit errorOccurred(tr("Add your Gemini API key to start Gemini Live, or sign in with Pro for Nexa AI."));
        return;
    }

    stop();

    activeEngine_ = DirectLiveEngine::GeminiLive;
    voiceName_ = voice.trimmed().isEmpty() ? u"Aoede"_s : voice.trimmed();
    transcript_.clear();
    state_.enter(LiveModeKind::Act, LiveEngineKind::GeminiLive);
    setPhase(LivePhase::Starting);
    setTicker(tr("Connecting Gemini Live…"));

    session_ = sessionFactory_ ? sessionFactory_() : std::make_unique<GeminiLiveSession>();
    ILiveSession *sess = session_.get();
    wireSessionSignals(sess);

    LiveSessionConfig cfg;
    cfg.apiKey = key;
    cfg.model = model.trimmed();
    cfg.voiceName = voiceName_;
    cfg.requestAudioOutput = true;
    cfg.systemInstruction =
        u"You are Nexa Live running directly on the user's Android phone. Be concise, natural, helpful, and responsive. "
        "When camera frames are shared, answer directly based on what you see."_s;

    sess->connectSession(cfg);
    emit stateChanged();
}

void PhoneLiveController::wireSessionSignals(ILiveSession *sess) {
    if (!sess) return;

    connect(sess, &ILiveSession::connected, this, [this] {
        if (!state_.isActive()) return;
        setPhase(LivePhase::Watching);
        setTicker(activeEngine_ == DirectLiveEngine::NexaAi
                      ? tr("Nexa AI Live ready — speak or type anytime")
                      : tr("Connected — speak or type anytime"));
        startMic();
        if (!pendingSubmitText_.isEmpty()) {
            const QString queued = std::exchange(pendingSubmitText_, {});
            submitText(queued);
        }
    });
    connect(sess, &ILiveSession::audioDeltaPcm24k, this, [this](const QByteArray &pcm24k) {
        if (!state_.isActive() || state_.phase() == LivePhase::PausedByUser) return;
        if (audioPlayer_ && !pcm24k.isEmpty()) audioPlayer_->pushPcm24k(pcm24k);
    });
    connect(sess, &ILiveSession::outputTranscriptDelta, this, [this](const QString &delta) {
        if (!state_.isActive()) return;
        transcript_ += delta;
        setTicker(transcript_.right(220), false); // coalesce streamed token UI updates to <= 12.5 Hz
    });
    connect(sess, &ILiveSession::inputTranscriptReceived, this, [this](const QString &text) {
        if (!state_.isActive()) return;
        const VoiceControlResult vc = LiveVoiceControl::parse(text);
        if (vc.kind == VoiceControlKind::StopSpeaking) {
            if (audioPlayer_) audioPlayer_->flush();
            setTicker(tr("Silenced"));
            return;
        }
        if (vc.kind == VoiceControlKind::StopEverything || vc.kind == VoiceControlKind::StopTask) {
            interrupt();
            return;
        }
        if (vc.kind == VoiceControlKind::Pause) {
            pause(tr("Paused by voice"));
            return;
        }
        if (vc.kind == VoiceControlKind::Resume) {
            resume();
            return;
        }
        setTicker(tr("You: %1").arg(text.trimmed()));
        if (activeEngine_ == DirectLiveEngine::NexaAi && state_.phase() != LivePhase::PausedByUser) {
            setPhase(LivePhase::Thinking);
        }
    });
    connect(sess, &ILiveSession::interrupted, this, [this] {
        if (!state_.isActive()) return;
        if (audioPlayer_) audioPlayer_->flush();
        transcript_.clear();
        if (state_.phase() != LivePhase::PausedByUser) setPhase(LivePhase::Listening);
    });
    connect(sess, &ILiveSession::turnComplete, this, [this] {
        if (!state_.isActive()) return;
        transcript_.clear();
        if (state_.phase() == LivePhase::Thinking || state_.phase() == LivePhase::Listening) {
            setPhase(LivePhase::Watching);
        }
    });
    connect(sess, &ILiveSession::failed, this, [this, sess](const Error &err) {
        if (tearingDown_ || session_.get() != sess || !state_.isActive()) return;
        const QString msg = err.message;
        setTicker(msg);
        emit errorOccurred(msg);
        // Defer teardown out of ILiveSession::failed so QWebSocket / QNetworkReply unwinds safely on Android,
        // while preserving the error ticker so LivePage visibly explains why the session ended.
        QMetaObject::invokeMethod(this, [this, sess, msg] {
            if (!tearingDown_ && session_.get() == sess) teardownSession(msg);
        }, Qt::QueuedConnection);
    });
    connect(sess, &ILiveSession::disconnected, this, [this, sess] {
        if (tearingDown_ || session_.get() != sess || !state_.isActive()) return;
        const QString msg = tr("Disconnected");
        setTicker(msg);
        QMetaObject::invokeMethod(this, [this, sess, msg] {
            if (!tearingDown_ && session_.get() == sess) teardownSession(msg);
        }, Qt::QueuedConnection);
    });

    if (auto *nexa = qobject_cast<NexaAiLiveSession *>(sess)) {
        connect(nexa, &NexaAiLiveSession::statusNotice, this, [this](const QString &msg) {
            if (!state_.isActive() || msg.trimmed().isEmpty()) return;
            setTicker(msg.trimmed());
        });
    }
}

void PhoneLiveController::onAccountEntitlementUpdated() {
    if (tearingDown_ || !state_.isActive() || activeEngine_ != DirectLiveEngine::NexaAi) return;
    if (!hasProEntitlement()) {
        const QString msg = tr("Nexa AI Live stopped — an active Pro or Team plan is required.");
        emit errorOccurred(msg);
        teardownSession(msg);
    }
}

void PhoneLiveController::onAccountValidationSettled() {
    if (tearingDown_ || !waitingForToken_ || !state_.isActive() || activeEngine_ != DirectLiveEngine::NexaAi) return;
    if (isNexaAiReady()) {
        launchNexaAiSession();
        emit stateChanged();
        return;
    }
    if (account_ && !account_->isValidating()) {
        waitingForToken_ = false;
        tokenWaitTimer_.stop();
        const QString msg = !hasProEntitlement()
            ? tr("Nexa AI Live requires an active Pro or Team plan.")
            : tr("Could not refresh your Nexa AI licence token — check your connection and try again.");
        emit errorOccurred(msg);
        teardownSession(msg);
    }
}

void PhoneLiveController::stop() {
    teardownSession({});
}

void PhoneLiveController::teardownSession(const QString &preservedErrorTicker) {
    tickerTimer_.stop();
    tokenWaitTimer_.stop();
    waitingForToken_ = false;
    pendingSubmitText_.clear();
    stopMic();
    stopCamera();
    if (audioPlayer_) audioPlayer_->flush();
    if (device_ && liveTtsSpeaking_) {
        liveTtsSpeaking_ = false;
        device_->setTtsSpeaking(false);
    }
    if (session_) {
        std::unique_ptr<ILiveSession> old = std::move(session_);
        old->disconnect(this);
        old->disconnectSession();
        if (auto *nexa = qobject_cast<NexaAiLiveSession *>(old.get())) {
            nexa->setDeviceController(nullptr);
        }
        if (!tearingDown_) old.release()->deleteLater();
    }
    transcript_.clear();
    const bool wasActive = state_.isActive();
    const bool tickerChanged = (ticker_ != preservedErrorTicker);
    state_.exit();
    if (wasActive || tickerChanged) {
        ticker_ = preservedErrorTicker;
        if (wasActive) emit levelChanged(0.0);
        emit stateChanged();
    }
}

void PhoneLiveController::setMicMuted(bool muted) {
    if (state_.isMicMuted() == muted) return;
    state_.setMicMuted(muted);
    if (state_.isActive()) {
        if (muted || state_.phase() == LivePhase::PausedByUser) {
            stopMic();
        } else {
            startMic();
        }
    }
    emit stateChanged();
}

void PhoneLiveController::setCameraEnabled(bool enabled) {
    if (cameraEnabled_ == enabled) return;
    cameraEnabled_ = enabled;
    if (cameraEnabled_) {
        startCamera();
    } else {
        stopCamera();
        if (session_) session_->clearScreenContext();
    }
    emit stateChanged();
}

void PhoneLiveController::toggleCamera() {
    setCameraEnabled(!cameraEnabled_);
}

void PhoneLiveController::pause(const QString &reason) {
    if (!state_.isActive() || state_.phase() == LivePhase::PausedByUser) return;
    state_.pauseByUser(reason.trimmed().isEmpty() ? tr("Paused") : reason.trimmed());
    stopMic();
    if (audioPlayer_) audioPlayer_->flush();
    if (session_) session_->interrupt();
    emit stateChanged();
}

void PhoneLiveController::resume() {
    if (state_.phase() != LivePhase::PausedByUser) return;
    state_.resumeFromPause();
    if (!state_.isMicMuted()) startMic();
    emit stateChanged();
}

void PhoneLiveController::interrupt() {
    if (!state_.isActive()) return;
    pendingSubmitText_.clear();
    if (audioPlayer_) audioPlayer_->flush();
    if (session_) session_->interrupt();
    transcript_.clear();
    if (state_.phase() == LivePhase::PausedByUser) {
        stop();
        return;
    }
    setTicker(tr("Interrupted"));
    setPhase(LivePhase::Watching);
}

void PhoneLiveController::flushSpeech() {
    if (!state_.isActive()) return;
    if (auto *nexa = qobject_cast<NexaAiLiveSession *>(session_.get())) {
        nexa->flushSpeech();
    }
}

void PhoneLiveController::submitText(const QString &text) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty() || !state_.isActive()) return;

    const VoiceControlResult vc = LiveVoiceControl::parse(trimmed);
    if (vc.kind == VoiceControlKind::StopSpeaking) {
        if (audioPlayer_) audioPlayer_->flush();
        setTicker(tr("Silenced"));
        return;
    }
    if (vc.kind == VoiceControlKind::StopTask || vc.kind == VoiceControlKind::StopEverything) {
        interrupt();
        return;
    }
    if (vc.kind == VoiceControlKind::Pause) {
        pause(tr("Paused"));
        return;
    }
    if (vc.kind == VoiceControlKind::Resume) {
        resume();
        return;
    }
    if (state_.phase() == LivePhase::PausedByUser) resume();

    if (waitingForToken_ || !session_ || session_->status() != LiveSessionStatus::Ready) {
        pendingSubmitText_ = trimmed;
        setTicker(tr("You: %1").arg(trimmed));
        return;
    }

    if (audioPlayer_) audioPlayer_->flush();
    transcript_.clear();
    setTicker(tr("You: %1").arg(trimmed));
    setPhase(LivePhase::Thinking);
    session_->sendUserText(trimmed, true);
}

void PhoneLiveController::startMic() {
    if (!recorder_ || !state_.isActive() || !state_.micActive()) return;
    if (recorder_->isStreaming()) return;
    if (device_ && !liveMicHeld_) {
        liveMicHeld_ = true;
        device_->setForegroundMicBusy(true);
    }
#if QT_CONFIG(permissions)
    QMicrophonePermission mic;
    switch (qApp->checkPermission(mic)) {
    case Qt::PermissionStatus::Undetermined:
        qApp->requestPermission(mic, this, [this](const QPermission &p) {
            if (p.status() == Qt::PermissionStatus::Granted && state_.isActive() && state_.micActive()) {
                recorder_->startStreaming();
            } else {
                if (device_ && liveMicHeld_) {
                    liveMicHeld_ = false;
                    device_->setForegroundMicBusy(false);
                }
                if (p.status() != Qt::PermissionStatus::Granted) {
                    emit errorOccurred(tr("Microphone permission is needed for live voice."));
                }
            }
        });
        return;
    case Qt::PermissionStatus::Denied:
        if (device_ && liveMicHeld_) {
            liveMicHeld_ = false;
            device_->setForegroundMicBusy(false);
        }
        emit errorOccurred(tr("Allow microphone permission in Android settings for live voice."));
        return;
    case Qt::PermissionStatus::Granted:
        break;
    }
#endif
    recorder_->startStreaming();
}

void PhoneLiveController::stopMic() {
    if (recorder_ && recorder_->isStreaming()) {
        recorder_->discard();
    }
    if (device_ && liveMicHeld_) {
        liveMicHeld_ = false;
        device_->setForegroundMicBusy(false);
    }
}

void PhoneLiveController::startCamera() {
    if (camera_) return;
#if QT_CONFIG(permissions)
    QCameraPermission camPerm;
    switch (qApp->checkPermission(camPerm)) {
    case Qt::PermissionStatus::Undetermined:
        qApp->requestPermission(camPerm, this, [this](const QPermission &p) {
            if (p.status() == Qt::PermissionStatus::Granted && cameraEnabled_) {
                startCamera();
            } else {
                cameraEnabled_ = false;
                emit errorOccurred(tr("Camera permission is needed to share live video."));
                emit stateChanged();
            }
        });
        return;
    case Qt::PermissionStatus::Denied:
        cameraEnabled_ = false;
        emit errorOccurred(tr("Allow camera permission in Android settings to share live video."));
        emit stateChanged();
        return;
    case Qt::PermissionStatus::Granted:
        break;
    }
#endif
    const QList<QCameraDevice> inputs = QMediaDevices::videoInputs();
    if (inputs.isEmpty()) {
        cameraEnabled_ = false;
        emit errorOccurred(tr("No camera available on this device."));
        emit stateChanged();
        return;
    }
    QCameraDevice chosen = QMediaDevices::defaultVideoInput();
    if (chosen.isNull()) chosen = inputs.first();

    captureSession_ = std::make_unique<QMediaCaptureSession>();
    camera_ = std::make_unique<QCamera>(chosen);
    if (const QCameraFormat efficient = pickEfficientCameraFormat(chosen); !efficient.isNull()) {
        camera_->setCameraFormat(efficient);
    }
    videoSink_ = std::make_unique<QVideoSink>();
    captureSession_->setCamera(camera_.get());
    captureSession_->setVideoSink(videoSink_.get());
    lastFrameClock_.invalidate();

    QCamera *rawCamera = camera_.get();
    connect(videoSink_.get(), &QVideoSink::videoFrameChanged, this, &PhoneLiveController::onCameraFrame);
    connect(rawCamera, &QCamera::errorOccurred, this, [this, rawCamera](QCamera::Error err, const QString &msg) {
        if (err == QCamera::NoError || camera_.get() != rawCamera) return;
        cameraEnabled_ = false;
        const QString text = msg.isEmpty() ? tr("Camera could not be opened.") : msg;
        QMetaObject::invokeMethod(this, [this, text] {
            stopCamera();
            emit errorOccurred(text);
            emit stateChanged();
        }, Qt::QueuedConnection);
    });
    camera_->start();
}

void PhoneLiveController::stopCamera() {
    if (videoSink_) videoSink_->disconnect(this);
    if (camera_) {
        camera_->disconnect(this);
        camera_->stop();
    }
    if (captureSession_) {
        captureSession_->setVideoSink(nullptr);
        captureSession_->setCamera(nullptr);
    }
    if (tearingDown_) {
        videoSink_.reset();
        camera_.reset();
        captureSession_.reset();
    } else {
        if (videoSink_) videoSink_.release()->deleteLater();
        if (camera_) camera_.release()->deleteLater();
        if (captureSession_) captureSession_.release()->deleteLater();
    }
}

void PhoneLiveController::onCameraFrame(const QVideoFrame &frame) {
    if (!cameraEnabled_ || !frame.isValid()) return;
    if (lastFrameClock_.isValid() && lastFrameClock_.elapsed() < kCameraFrameIntervalMs) return;
    // Drop frames while a worker encode is already in flight so Android UI thread & RAM never back up.
    if (frameEncodeInFlight_->exchange(true)) return;

    // Convert GPU/SurfaceTexture-backed QVideoFrame to CPU QImage on the GUI thread where Qt's
    // Android EGL/RHI context is valid (pickEfficientCameraFormat keeps this small ~640x480),
    // then offload RGB conversion, scaling, and libjpeg encoding to QThreadPool.
    const QImage raw = frame.toImage();
    if (raw.isNull()) {
        frameEncodeInFlight_->store(false);
        return;
    }
    lastFrameClock_.restart();

    const QPointer<PhoneLiveController> self(this);
    const std::shared_ptr<std::atomic<bool>> inFlight = frameEncodeInFlight_;
    const bool wantJpeg = state_.isActive() && state_.screenWatchActive() && session_
                          && session_->status() == LiveSessionStatus::Ready;

    QThreadPool::globalInstance()->start([self, inFlight, raw, wantJpeg] {
        const auto resetFlag = qScopeGuard([inFlight] { inFlight->store(false); });
        const QImage scaled = downscaleCameraImage(raw);
        if (scaled.isNull()) return;
        const QByteArray jpeg = wantJpeg ? encodeCameraJpeg(scaled) : QByteArray();
        if (!self) return;
        PhoneLiveController *ctrl = self.data();
        QMetaObject::invokeMethod(
            ctrl,
            [ctrl, scaled, jpeg] {
                if (!ctrl->cameraEnabled_) return;
                emit ctrl->framePreviewReady(scaled);
                if (!jpeg.isEmpty() && ctrl->state_.isActive() && ctrl->state_.screenWatchActive() && ctrl->session_
                    && ctrl->session_->status() == LiveSessionStatus::Ready) {
                    ctrl->session_->sendVideoFrameJpeg(jpeg);
                }
            },
            Qt::QueuedConnection);
    });
}

void PhoneLiveController::setTicker(const QString &text, bool immediate) {
    ticker_ = text;
    if (immediate) {
        tickerTimer_.stop();
        tickerDirty_ = false;
        emit stateChanged();
        return;
    }
    if (!tickerTimer_.isActive()) {
        // Leading-edge immediate update for zero first-token latency, then 80 ms coalesce window.
        tickerDirty_ = false;
        tickerTimer_.start();
        emit stateChanged();
    } else {
        tickerDirty_ = true;
    }
}

void PhoneLiveController::setPhase(LivePhase phase) {
    if (state_.phase() == phase) return;
    tickerTimer_.stop();
    tickerDirty_ = false;
    state_.setPhase(phase);
    emit stateChanged();
}

} // namespace nexa
