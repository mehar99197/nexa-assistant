#include "system/screen/ScreenStream.h"

#include "core/Logging.h"
#include "system/input/RemoteDesktopSession.h"
#include "system/screen/FrameDiff.h"
#include "system/screen/ScreenCapture.h"

#include <QDateTime>
#include <QGuiApplication>
#include <QLibrary>
#include <QMediaCaptureSession>
#include <QMetaObject>
#include <QPixmap>
#include <QPointer>
#include <QScreen>
#include <QScreenCapture>
#include <QVideoFrame>
#include <QVideoSink>

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr double kIdleChangeThreshold = 0.005;
constexpr int kIdleStaticStreak = 3;
constexpr int kIdleFloorIntervalMs = 1000;
constexpr int kIdleCapIntervalMs = 1500;
constexpr int kStartupWatchdogMs = 3000;
constexpr int kFreshTimeoutMs = 5000;
constexpr int kPortalFreshTimeoutMs = 15000;
constexpr int kDamageNudgeMs = 400;

bool isOffscreenPlatform() {
    const QString platform = QGuiApplication::platformName().toLower();
    return platform.contains(u"offscreen"_s) || platform.contains(u"minimal"_s);
}

bool isWaylandPlatform() {
    return QGuiApplication::platformName().toLower().contains(u"wayland"_s);
}

QImage grabPrimaryScreenImage() {
    QScreen *screen = QGuiApplication::primaryScreen();
    if (!screen) return {};
    const QPixmap pixmap = screen->grabWindow(0);
    return pixmap.isNull() ? QImage{} : pixmap.toImage();
}

#ifdef Q_OS_UNIX
// Runtime-loaded minimal GStreamer 1.0 + gstapp C ABI (frozen since GStreamer 1.0) so Nexa reads
// live frames straight out of RemoteDesktopSession's PipeWire ScreenCast node without extra build
// dependencies or flashing portal screenshots.
struct GstApi {
    struct MapInfo {
        void *memory{nullptr};
        int flags{0};
        std::uint8_t *data{nullptr};
        std::size_t size{0};
        std::size_t maxsize{0};
        void *userData[4]{};
        void *reserved[4]{};
    };

    static constexpr int kStateNull = 1;
    static constexpr int kStatePlaying = 4;
    static constexpr int kMapRead = 1;

    using InitCheckFn = int (*)(int *, char ***, void **);
    using ParseLaunchFn = void *(*)(const char *, void **);
    using BinGetByNameFn = void *(*)(void *, const char *);
    using ElementSetStateFn = int (*)(void *, int);
    using ObjectUnrefFn = void (*)(void *);
    using MiniObjectUnrefFn = void (*)(void *);
    using SampleGetBufferFn = void *(*)(void *);
    using SampleGetCapsFn = void *(*)(void *);
    using CapsGetStructureFn = void *(*)(void *, unsigned int);
    using StructureGetIntFn = int (*)(void *, const char *, int *);
    using BufferMapFn = int (*)(void *, MapInfo *, int);
    using BufferUnmapFn = void (*)(void *, MapInfo *);
    using ErrorFreeFn = void (*)(void *);
    using TryPullSampleFn = void *(*)(void *, std::uint64_t);

    QLibrary gstLib{u"libgstreamer-1.0.so.0"_s};
    QLibrary appLib{u"libgstapp-1.0.so.0"_s};
    InitCheckFn initCheck{nullptr};
    ParseLaunchFn parseLaunch{nullptr};
    BinGetByNameFn binGetByName{nullptr};
    ElementSetStateFn elementSetState{nullptr};
    ObjectUnrefFn objectUnref{nullptr};
    MiniObjectUnrefFn miniObjectUnref{nullptr};
    SampleGetBufferFn sampleGetBuffer{nullptr};
    SampleGetCapsFn sampleGetCaps{nullptr};
    CapsGetStructureFn capsGetStructure{nullptr};
    StructureGetIntFn structureGetInt{nullptr};
    BufferMapFn bufferMap{nullptr};
    BufferUnmapFn bufferUnmap{nullptr};
    ErrorFreeFn errorFree{nullptr};
    TryPullSampleFn tryPullSample{nullptr};
    bool ready{false};

    static GstApi &instance() {
        static GstApi api;
        return api;
    }

    bool load() {
        if (ready) return true;
        if (!gstLib.load() || !appLib.load()) return false;
        initCheck = reinterpret_cast<InitCheckFn>(gstLib.resolve("gst_init_check"));
        parseLaunch = reinterpret_cast<ParseLaunchFn>(gstLib.resolve("gst_parse_launch"));
        binGetByName = reinterpret_cast<BinGetByNameFn>(gstLib.resolve("gst_bin_get_by_name"));
        elementSetState = reinterpret_cast<ElementSetStateFn>(gstLib.resolve("gst_element_set_state"));
        objectUnref = reinterpret_cast<ObjectUnrefFn>(gstLib.resolve("gst_object_unref"));
        miniObjectUnref = reinterpret_cast<MiniObjectUnrefFn>(gstLib.resolve("gst_mini_object_unref"));
        sampleGetBuffer = reinterpret_cast<SampleGetBufferFn>(gstLib.resolve("gst_sample_get_buffer"));
        sampleGetCaps = reinterpret_cast<SampleGetCapsFn>(gstLib.resolve("gst_sample_get_caps"));
        capsGetStructure = reinterpret_cast<CapsGetStructureFn>(gstLib.resolve("gst_caps_get_structure"));
        structureGetInt = reinterpret_cast<StructureGetIntFn>(gstLib.resolve("gst_structure_get_int"));
        bufferMap = reinterpret_cast<BufferMapFn>(gstLib.resolve("gst_buffer_map"));
        bufferUnmap = reinterpret_cast<BufferUnmapFn>(gstLib.resolve("gst_buffer_unmap"));
        errorFree = reinterpret_cast<ErrorFreeFn>(gstLib.resolve("g_error_free"));
        tryPullSample = reinterpret_cast<TryPullSampleFn>(appLib.resolve("gst_app_sink_try_pull_sample"));
        if (!initCheck || !parseLaunch || !binGetByName || !elementSetState || !objectUnref || !miniObjectUnref
            || !sampleGetBuffer || !sampleGetCaps || !capsGetStructure || !structureGetInt || !bufferMap
            || !bufferUnmap || !errorFree || !tryPullSample) {
            return false;
        }
        void *err = nullptr;
        const int ok = initCheck(nullptr, nullptr, &err);
        if (err) errorFree(err);
        ready = (ok != 0);
        return ready;
    }
};
#endif

} // namespace

struct ScreenStream::PipeWirePump {
#ifdef Q_OS_UNIX
    void *pipeline{nullptr};
    void *sink{nullptr};
    int fd{-1};

    ~PipeWirePump() { stop(); }

    bool start(int pipeWireFd, uint nodeId, int maxFps, QString *errorOut) {
        stop();
        GstApi &gst = GstApi::instance();
        if (!gst.load()) {
            if (errorOut) *errorOut = u"libgstreamer-1.0 / libgstapp-1.0 unavailable"_s;
            return false;
        }
        // Keep our own dup'd fd closed on teardown; pipewiresrc takes its own dup internally.
        fd = pipeWireFd;
        const QByteArray desc =
            u"pipewiresrc fd=%1 path=%2 do-timestamp=true always-copy=true "
            "! videorate ! video/x-raw,max-framerate=%3/1 "
            "! videoconvert ! video/x-raw,format=BGRA "
            "! appsink name=sink max-buffers=1 drop=true sync=false"_s
                .arg(fd)
                .arg(nodeId)
                .arg(qBound(1, maxFps, 10))
                .toUtf8();
        void *err = nullptr;
        pipeline = gst.parseLaunch(desc.constData(), &err);
        if (!pipeline || err) {
            if (err) gst.errorFree(err);
            if (errorOut) *errorOut = u"Could not construct PipeWire GStreamer pipeline"_s;
            stop();
            return false;
        }
        sink = gst.binGetByName(pipeline, "sink");
        if (!sink) {
            if (errorOut) *errorOut = u"PipeWire pipeline missing appsink"_s;
            stop();
            return false;
        }
        const int stateRet = gst.elementSetState(pipeline, GstApi::kStatePlaying);
        if (stateRet == 0) { // GST_STATE_CHANGE_FAILURE
            if (errorOut) *errorOut = u"PipeWire pipeline refused PLAYING state"_s;
            stop();
            return false;
        }
        return true;
    }

    QImage tryPullImage() {
        if (!sink) return {};
        GstApi &gst = GstApi::instance();
        if (!gst.ready) return {};
        void *sample = gst.tryPullSample(sink, 0);
        if (!sample) return {};

        QImage image;
        void *buffer = gst.sampleGetBuffer(sample);
        void *caps = gst.sampleGetCaps(sample);
        if (buffer && caps) {
            void *structure = gst.capsGetStructure(caps, 0);
            int width = 0;
            int height = 0;
            if (structure && gst.structureGetInt(structure, "width", &width)
                && gst.structureGetInt(structure, "height", &height) && width > 0 && height > 0) {
                GstApi::MapInfo info{};
                if (gst.bufferMap(buffer, &info, GstApi::kMapRead)) {
                    const std::size_t rowBytes = static_cast<std::size_t>(width) * 4u;
                    const std::size_t needed = rowBytes * static_cast<std::size_t>(height);
                    if (info.data && info.size >= needed) {
                        image = QImage(width, height, QImage::Format_ARGB32);
                        const std::size_t stride =
                            height > 0 ? std::max(rowBytes, info.size / static_cast<std::size_t>(height)) : rowBytes;
                        for (int y = 0; y < height; ++y) {
                            std::memcpy(image.scanLine(y), info.data + static_cast<std::size_t>(y) * stride, rowBytes);
                        }
                    }
                    gst.bufferUnmap(buffer, &info);
                }
            }
        }
        gst.miniObjectUnref(sample);
        return image;
    }

    void stop() {
        GstApi &gst = GstApi::instance();
        if (pipeline && gst.ready) {
            gst.elementSetState(pipeline, GstApi::kStateNull);
        }
        if (sink && gst.ready) {
            gst.objectUnref(sink);
            sink = nullptr;
        }
        if (pipeline && gst.ready) {
            gst.objectUnref(pipeline);
            pipeline = nullptr;
        }
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
        }
    }
#endif
};

ScreenStream::ScreenStream(QObject *parent) : IScreenStream(parent) {
    pool_.setMaxThreadCount(1);

    connect(&fallbackTimer_, &QTimer::timeout, this, [this] {
        if (!running_) return;
        if (backend_ == Backend::GrabWindow) {
            pollGrabWindow();
        } else if (backend_ == Backend::Portal) {
            pollPortalFrame();
        }
    });

    startupWatchdog_.setSingleShot(true);
    startupWatchdog_.setInterval(kStartupWatchdogMs);
    connect(&startupWatchdog_, &QTimer::timeout, this, [this] {
        if (!running_ || sequence_ > 0) return;
        if (backend_ == Backend::PipeWire) {
            qCDebug(lcApp) << "ScreenStream: PipeWire produced no initial frame; falling back";
            teardownPipeWire();
            startMultimediaBackend();
            return;
        }
        if (backend_ == Backend::QtMultimedia) {
            qCDebug(lcApp) << "ScreenStream: QScreenCapture produced no frame within startup window; switching to fallback";
            startFallbackBackend(u"no initial frame from QScreenCapture"_s);
        }
    });

    pipeWireTimer_.setInterval(100);
    connect(&pipeWireTimer_, &QTimer::timeout, this, &ScreenStream::pollPipeWireFrame);

    freshTimeoutTimer_.setSingleShot(true);
    connect(&freshTimeoutTimer_, &QTimer::timeout, this, [this] {
        if (freshWaiters_.isEmpty()) return;
        if (latestFrame_) {
            ScreenFrame cached = *latestFrame_;
            cached.timestampMs = QDateTime::currentMSecsSinceEpoch();
            cached.changeScore = 0.0;
            cached.dirtyRect = {};
            resolveFreshWaiters(cached);
            return;
        }
        failFreshWaiters(Error{ErrorCode::Timeout, u"Timed out waiting for a fresh screen frame."_s});
    });

    nudgeTimer_.setSingleShot(true);
    nudgeTimer_.setInterval(kDamageNudgeMs);
    connect(&nudgeTimer_, &QTimer::timeout, this, &ScreenStream::nudgeFreshRequest);
}

ScreenStream::~ScreenStream() {
    ++generation_;
    running_ = false;
    fallbackTimer_.stop();
    pipeWireTimer_.stop();
    startupWatchdog_.stop();
    freshTimeoutTimer_.stop();
    nudgeTimer_.stop();
    freshWaiters_.clear();
    teardownPipeWire();
    teardownMultimedia(true);
    if (remoteDesktop_) remoteDesktop_->setKeepAlive(false);
    if (ownedPortalFallback_) ownedPortalFallback_->cancel();
    pool_.waitForDone();
}

void ScreenStream::setPortalFallback(ScreenCapture *fallback) {
    externalPortalFallback_ = fallback;
}

void ScreenStream::setRemoteDesktopSession(RemoteDesktopSession *session) {
    if (remoteDesktop_ == session) return;
    if (remoteDesktop_) {
        remoteDesktop_->disconnect(this);
        if (running_) remoteDesktop_->setKeepAlive(false);
    }
    remoteDesktop_ = session;
    if (remoteDesktop_) {
        connect(remoteDesktop_, &RemoteDesktopSession::sessionClosed, this, [this] {
            if (running_ && backend_ == Backend::PipeWire) {
                qCInfo(lcApp) << "ScreenStream: RemoteDesktop portal closed; tearing down PipeWire stream";
                teardownPipeWire();
                startFallbackBackend(u"portal session closed"_s);
            }
        });
    }
}

void ScreenStream::setMaxSide(int maxSide) {
    maxSide_ = qBound(320, maxSide, 3840);
}

void ScreenStream::setJpegQuality(int quality) {
    jpegQuality_ = qBound(30, quality, 95);
}

ScreenFrame ScreenStream::encodeFrame(const QImage &rawImage, const QImage &previousEncoded,
                                      quint64 sequence, qint64 timestampMs,
                                      int maxSide, int quality) {
    ScreenCapture::Shot shot = ScreenCapture::encode(rawImage, maxSide, quality);
    const FrameDiff diff = computeFrameDiff(previousEncoded, shot.image);
    ScreenFrame frame;
    frame.jpeg = std::move(shot.jpeg);
    frame.image = std::move(shot.image);
    frame.imageSize = shot.imageSize;
    frame.realSize = shot.realSize;
    frame.scale = shot.scale;
    frame.timestampMs = timestampMs;
    frame.changeScore = diff.changeScore;
    frame.dirtyRect = diff.dirtyRect;
    frame.sequence = sequence;
    return frame;
}

int ScreenStream::activeIntervalMs() const {
    return std::max(200, 1000 / qBound(1, maxFps_, 5));
}

int ScreenStream::currentIntervalMs() const {
    const int base = activeIntervalMs();
    if (staticStreak_ >= kIdleStaticStreak) {
        return std::min(kIdleCapIntervalMs, std::max(base, maxFps_ <= 1 ? kIdleCapIntervalMs : kIdleFloorIntervalMs));
    }
    return base;
}

bool ScreenStream::start(int maxFps) {
    maxFps_ = qBound(1, maxFps, 5);
    if (running_) {
        if (fallbackTimer_.isActive()) fallbackTimer_.setInterval(currentIntervalMs());
        return true;
    }

    if (!QGuiApplication::primaryScreen()) {
        emit failed(Error{ErrorCode::NotSupported, u"No primary display is available for live screen capture."_s});
        return false;
    }

    ++generation_;
    running_ = true;
    staticStreak_ = 0;
    encodingInFlight_ = false;
    portalInFlight_ = false;
    bypassThrottleOnce_ = true;
    pendingFreshTrigger_ = false;
    sinceLastSubmit_.invalidate();

    emit runningChanged(true);

    if (isOffscreenPlatform()) {
        startFallbackBackend(u"offscreen platform"_s);
    } else if (isWaylandPlatform() && remoteDesktop_) {
        startPipeWireBackend();
    } else {
        startMultimediaBackend();
    }
    return running_;
}

void ScreenStream::stop() {
    if (!running_) return;
    ++generation_;
    running_ = false;
    encodingInFlight_ = false;
    portalInFlight_ = false;
    bypassThrottleOnce_ = false;
    pendingFreshTrigger_ = false;
    fallbackTimer_.stop();
    pipeWireTimer_.stop();
    startupWatchdog_.stop();
    freshTimeoutTimer_.stop();
    nudgeTimer_.stop();
    teardownPipeWire();
    teardownMultimedia(false);
    if (remoteDesktop_) remoteDesktop_->setKeepAlive(false);
    if (ownedPortalFallback_) ownedPortalFallback_->cancel();
    backend_ = Backend::None;
    failFreshWaiters(Error{ErrorCode::Cancelled, u"Live screen stream stopped."_s});
    emit runningChanged(false);
}

QString ScreenStream::backendName() const {
    switch (backend_) {
    case Backend::PipeWire: return u"PipeWire (GStreamer)"_s;
    case Backend::QtMultimedia: return u"QtMultimedia (QScreenCapture)"_s;
    case Backend::GrabWindow: return u"QScreen::grabWindow"_s;
    case Backend::Portal: return u"Portal ScreenCapture (on-demand)"_s;
    case Backend::None: return u"Idle"_s;
    }
    return u"Idle"_s;
}

void ScreenStream::startPipeWireBackend() {
#ifdef Q_OS_UNIX
    if (!running_ || !remoteDesktop_) {
        startMultimediaBackend();
        return;
    }
    backend_ = Backend::PipeWire;
    remoteDesktop_->setKeepAlive(true);
    const quint64 gen = generation_;
    const QPointer<ScreenStream> self(this);
    remoteDesktop_->openPipeWireStream([self, gen](Result<RemoteDesktopSession::PipeWireTarget> target) {
        if (!self || !self->running_ || self->generation_ != gen) {
            if (target && target.value().fd >= 0) ::close(target.value().fd);
            return;
        }
        if (!target) {
            qCInfo(lcApp).noquote() << "ScreenStream: PipeWire portal unavailable:" << target.error().message;
            self->remoteDesktop_->setKeepAlive(false);
            self->startMultimediaBackend();
            return;
        }
        auto pump = std::make_unique<PipeWirePump>();
        QString err;
        if (!pump->start(target.value().fd, target.value().nodeId, self->maxFps_, &err)) {
            qCInfo(lcApp).noquote() << "ScreenStream: PipeWire GStreamer start failed:" << err;
            self->remoteDesktop_->setKeepAlive(false);
            self->startMultimediaBackend();
            return;
        }
        self->pipeWire_ = std::move(pump);
        self->pipeWireTimer_.start();
        self->startupWatchdog_.start(5000);
        qCInfo(lcApp) << "ScreenStream started via" << self->backendName()
                      << "node=" << target.value().nodeId << "maxFps=" << self->maxFps_;
    });
#else
    startMultimediaBackend();
#endif
}

void ScreenStream::teardownPipeWire() {
    pipeWireTimer_.stop();
    pipeWire_.reset();
}

void ScreenStream::pollPipeWireFrame() {
#ifdef Q_OS_UNIX
    if (!running_ || backend_ != Backend::PipeWire || !pipeWire_) return;
    if (encodingInFlight_) {
        if (!freshWaiters_.isEmpty()) pendingFreshTrigger_ = true;
        return;
    }
    const bool forceNow = bypassThrottleOnce_ || !freshWaiters_.isEmpty();
    if (!forceNow && sinceLastSubmit_.isValid() && sinceLastSubmit_.elapsed() < currentIntervalMs()) {
        return;
    }
    const QImage image = pipeWire_->tryPullImage();
    if (image.isNull()) return;
    startupWatchdog_.stop();
    bypassThrottleOnce_ = false;
    nudgeTimer_.stop();
    submitImageForEncoding(image);
#endif
}

void ScreenStream::startMultimediaBackend() {
    QScreen *screen = QGuiApplication::primaryScreen();
    if (!screen) {
        startFallbackBackend(u"no primary screen"_s);
        return;
    }

    session_ = std::make_unique<QMediaCaptureSession>();
    screenCapture_ = std::make_unique<QScreenCapture>();
    videoSink_ = std::make_unique<QVideoSink>();

    screenCapture_->setScreen(screen);
    session_->setScreenCapture(screenCapture_.get());
    session_->setVideoSink(videoSink_.get());

    connect(videoSink_.get(), &QVideoSink::videoFrameChanged, this, &ScreenStream::onVideoFrame, Qt::QueuedConnection);
    connect(
        screenCapture_.get(), &QScreenCapture::errorOccurred, this,
        [this](QScreenCapture::Error error, const QString &errorString) {
            if (!running_ || backend_ != Backend::QtMultimedia || error == QScreenCapture::NoError) return;
            qCDebug(lcApp) << "ScreenStream: QScreenCapture error" << int(error) << errorString;
            startFallbackBackend(errorString.isEmpty() ? u"QScreenCapture unavailable"_s : errorString);
        },
        Qt::QueuedConnection);

    backend_ = Backend::QtMultimedia;
    screenCapture_->start();

    if (!screenCapture_->isActive() || screenCapture_->error() != QScreenCapture::NoError) {
        const QString err = screenCapture_->errorString();
        startFallbackBackend(err.isEmpty() ? u"QScreenCapture could not activate"_s : err);
        return;
    }

    // On Wayland, QScreenCapture may wait for the user to approve the ScreenCast portal dialog, so do
    // not prematurely tear it down with a short watchdog unless it emits an explicit error.
    if (!isWaylandPlatform()) {
        startupWatchdog_.start();
    }
    qCDebug(lcApp) << "ScreenStream started via" << backendName() << "maxFps=" << maxFps_;
}

void ScreenStream::startFallbackBackend(const QString &reason) {
    if (!running_) return;
    startupWatchdog_.stop();
    teardownMultimedia(false);
    qCDebug(lcApp) << "ScreenStream switching to fallback:" << reason;

#ifdef Q_OS_WIN
    backend_ = Backend::GrabWindow;
    fallbackTimer_.start(currentIntervalMs());
    pollGrabWindow();
#else
    if (isOffscreenPlatform()) {
        backend_ = Backend::GrabWindow;
        fallbackTimer_.start(currentIntervalMs());
        pollGrabWindow();
        return;
    }
    const QImage probe = grabPrimaryScreenImage();
    if (!probe.isNull()) {
        backend_ = Backend::GrabWindow;
        fallbackTimer_.start(currentIntervalMs());
        submitImageForEncoding(probe);
        return;
    }
    // On Wayland where grabWindow(0) returns a null pixmap and PipeWire is unavailable, keep the
    // Screenshot portal strictly ON-DEMAND (never poll every second — polling spams the portal and
    // causes take_screenshot collisions). Capture one initial frame so Live Mode sees the screen now.
    backend_ = Backend::Portal;
    fallbackTimer_.stop();
    if (!latestFrame_) pollPortalFrame();
#endif
}

void ScreenStream::teardownMultimedia(bool immediate) {
    QVideoSink *sink = videoSink_.release();
    QScreenCapture *cap = screenCapture_.release();
    QMediaCaptureSession *sess = session_.release();
    if (sink) sink->disconnect(this);
    if (cap) {
        cap->disconnect(this);
        cap->stop();
    }
    if (sess) {
        sess->setVideoSink(nullptr);
        sess->setScreenCapture(nullptr);
    }
    if (immediate) {
        delete sink;
        delete cap;
        delete sess;
    } else {
        if (sink) sink->deleteLater();
        if (cap) cap->deleteLater();
        if (sess) sess->deleteLater();
    }
}

void ScreenStream::onVideoFrame(const QVideoFrame &frame) {
    if (!running_ || backend_ != Backend::QtMultimedia || !frame.isValid()) return;
    startupWatchdog_.stop();

    if (encodingInFlight_) {
        if (!freshWaiters_.isEmpty()) pendingFreshTrigger_ = true;
        return;
    }

    const bool forceNow = bypassThrottleOnce_ || !freshWaiters_.isEmpty();
    if (!forceNow && sinceLastSubmit_.isValid() && sinceLastSubmit_.elapsed() < currentIntervalMs()) {
        return;
    }

    const QImage image = frame.toImage();
    if (image.isNull()) return;
    bypassThrottleOnce_ = false;
    nudgeTimer_.stop();
    submitImageForEncoding(image);
}

void ScreenStream::pollGrabWindow() {
    if (!running_ || backend_ != Backend::GrabWindow) return;
    if (encodingInFlight_) {
        if (!freshWaiters_.isEmpty()) pendingFreshTrigger_ = true;
        return;
    }
    const QImage image = grabPrimaryScreenImage();
    if (image.isNull()) {
        // Offscreen/minimal platforms may not expose a grab-able framebuffer; keep running quietly.
        return;
    }
    submitImageForEncoding(image);
}

void ScreenStream::pollPortalFrame() {
#ifdef Q_OS_UNIX
    if (!running_ || backend_ != Backend::Portal || portalInFlight_ || encodingInFlight_) return;
    ScreenCapture *portal = ensurePortalFallback();
    if (!portal) return;

    portalInFlight_ = true;
    const quint64 gen = generation_;
    const QPointer<ScreenStream> self(this);
    portal->capture([self, gen](Result<ScreenCapture::Shot> result) {
        if (!self || self->generation_ != gen) return;
        self->portalInFlight_ = false;
        if (!result) {
            if (!self->freshWaiters_.isEmpty()) {
                self->failFreshWaiters(result.error());
            }
            if (result.error().code == ErrorCode::PermissionDenied) {
                emit self->failed(result.error());
                self->stop();
            }
            return;
        }
        const ScreenCapture::Shot &shot = result.value();
        const QImage prev = self->latestFrame_ ? self->latestFrame_->image : QImage{};
        const FrameDiff diff = computeFrameDiff(prev, shot.image);
        ScreenFrame frame;
        frame.jpeg = shot.jpeg;
        frame.image = shot.image;
        frame.imageSize = shot.imageSize;
        frame.realSize = shot.realSize;
        frame.scale = shot.scale;
        frame.timestampMs = QDateTime::currentMSecsSinceEpoch();
        frame.changeScore = diff.changeScore;
        frame.dirtyRect = diff.dirtyRect;
        frame.sequence = ++self->sequence_;
        self->onFrameEncoded(gen, std::move(frame));
    });
#endif
}

void ScreenStream::submitImageForEncoding(const QImage &rawImage) {
    if (rawImage.isNull()) return;
    encodingInFlight_ = true;
    sinceLastSubmit_.restart();

    const quint64 gen = generation_;
    const quint64 nextSeq = ++sequence_;
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const QImage previous = latestFrame_ ? latestFrame_->image : QImage{};
    const int maxSide = maxSide_;
    const int quality = jpegQuality_;
    const QPointer<ScreenStream> self(this);

    pool_.start([self, gen, nextSeq, nowMs, rawImage, previous, maxSide, quality] {
        ScreenFrame encoded = encodeFrame(rawImage, previous, nextSeq, nowMs, maxSide, quality);
        if (!self) return;
        QMetaObject::invokeMethod(
            self.data(),
            [self, gen, encoded = std::move(encoded)]() mutable {
                if (self) self->onFrameEncoded(gen, std::move(encoded));
            },
            Qt::QueuedConnection);
    });
}

void ScreenStream::onFrameEncoded(quint64 generation, ScreenFrame frame) {
    if (generation != generation_) return;
    encodingInFlight_ = false;

    if (frame.jpeg.isEmpty()) {
        if (!freshWaiters_.isEmpty()) {
            failFreshWaiters(Error{ErrorCode::Io, u"Failed to JPEG-encode screen frame."_s});
        }
        return;
    }

    if (frame.changeScore < kIdleChangeThreshold) {
        ++staticStreak_;
    } else {
        staticStreak_ = 0;
    }

    latestFrame_ = frame;

    if (running_ && fallbackTimer_.isActive()) {
        const int target = backend_ == Backend::Portal ? std::max(currentIntervalMs(), 1000) : currentIntervalMs();
        if (fallbackTimer_.interval() != target) fallbackTimer_.setInterval(target);
    }

    nudgeTimer_.stop();
    freshTimeoutTimer_.stop();
    resolveFreshWaiters(frame);
    emit frameReady(frame);

    if (running_ && pendingFreshTrigger_) {
        pendingFreshTrigger_ = false;
        bypassThrottleOnce_ = true;
        if (backend_ == Backend::PipeWire) {
            pollPipeWireFrame();
        } else if (backend_ == Backend::GrabWindow) {
            pollGrabWindow();
        } else if (backend_ == Backend::Portal) {
            pollPortalFrame();
        }
    }
}

void ScreenStream::requestFreshFrame(std::function<void(Result<ScreenFrame>)> done) {
    if (!done) return;

    if (!running_) {
        // One-shot capture when stream is stopped.
        const QImage image = grabPrimaryScreenImage();
        if (!image.isNull()) {
            freshWaiters_.append(std::move(done));
            freshTimeoutTimer_.start(kFreshTimeoutMs);
            submitImageForEncoding(image);
            return;
        }
#ifdef Q_OS_UNIX
        if (!isOffscreenPlatform()) {
            if (ScreenCapture *portal = ensurePortalFallback()) {
                const QPointer<ScreenStream> self(this);
                portal->capture([self, done = std::move(done)](Result<ScreenCapture::Shot> result) {
                    if (!result) {
                        done(result.error());
                        return;
                    }
                    const ScreenCapture::Shot &shot = result.value();
                    const QImage prev = (self && self->latestFrame_) ? self->latestFrame_->image : QImage{};
                    const FrameDiff diff = computeFrameDiff(prev, shot.image);
                    ScreenFrame frame;
                    frame.jpeg = shot.jpeg;
                    frame.image = shot.image;
                    frame.imageSize = shot.imageSize;
                    frame.realSize = shot.realSize;
                    frame.scale = shot.scale;
                    frame.timestampMs = QDateTime::currentMSecsSinceEpoch();
                    frame.changeScore = diff.changeScore;
                    frame.dirtyRect = diff.dirtyRect;
                    frame.sequence = self ? ++self->sequence_ : 1;
                    if (self) self->latestFrame_ = frame;
                    done(std::move(frame));
                });
                return;
            }
        }
#endif
        done(Error{ErrorCode::NotSupported, u"Live screen capture is not available on this display."_s});
        return;
    }

    freshWaiters_.append(std::move(done));
    bypassThrottleOnce_ = true;
    staticStreak_ = 0;
    freshTimeoutTimer_.start(backend_ == Backend::Portal ? kPortalFreshTimeoutMs : kFreshTimeoutMs);

    if (backend_ == Backend::PipeWire || backend_ == Backend::QtMultimedia) {
        // Damage-driven backends (PipeWire / DXGI) emit no new frame when the screen didn't change.
        if (backend_ == Backend::PipeWire) pollPipeWireFrame();
        if (!freshWaiters_.isEmpty() && !nudgeTimer_.isActive()) nudgeTimer_.start();
    } else if (backend_ == Backend::GrabWindow) {
        if (encodingInFlight_) {
            pendingFreshTrigger_ = true;
        } else {
            const QImage image = grabPrimaryScreenImage();
            if (!image.isNull()) {
                submitImageForEncoding(image);
            } else if (latestFrame_) {
                ScreenFrame cached = *latestFrame_;
                cached.timestampMs = QDateTime::currentMSecsSinceEpoch();
                cached.changeScore = 0.0;
                cached.dirtyRect = {};
                freshTimeoutTimer_.stop();
                resolveFreshWaiters(cached);
            } else {
                freshTimeoutTimer_.stop();
                failFreshWaiters(Error{ErrorCode::NotSupported, u"Display framebuffer cannot be grabbed."_s});
            }
        }
    } else if (backend_ == Backend::Portal) {
        pollPortalFrame();
    }
}

void ScreenStream::nudgeFreshRequest() {
    if (!running_ || freshWaiters_.isEmpty() || encodingInFlight_) return;

    const QImage grabbed = grabPrimaryScreenImage();
    if (!grabbed.isNull()) {
        submitImageForEncoding(grabbed);
        return;
    }
    // On Wayland PipeWire, silence for kDamageNudgeMs means zero screen damage occurred since
    // latestFrame_ — return the current in-RAM frame with changeScore = 0 while preserving its
    // real capture timestamp so callers can judge true frame freshness honestly.
    if (latestFrame_) {
        ScreenFrame cached = *latestFrame_;
        cached.changeScore = 0.0;
        cached.dirtyRect = {};
        freshTimeoutTimer_.stop();
        resolveFreshWaiters(cached);
    }
}

void ScreenStream::resolveFreshWaiters(const Result<ScreenFrame> &result) {
    if (freshWaiters_.isEmpty()) return;
    QList<std::function<void(Result<ScreenFrame>)>> waiters;
    waiters.swap(freshWaiters_);
    for (const auto &waiter : waiters) {
        if (waiter) waiter(result);
    }
}

void ScreenStream::failFreshWaiters(const Error &error) {
    resolveFreshWaiters(Result<ScreenFrame>(error));
}

ScreenCapture *ScreenStream::ensurePortalFallback() {
    if (externalPortalFallback_) return externalPortalFallback_;
    if (!ownedPortalFallback_) {
        ownedPortalFallback_ = std::make_unique<ScreenCapture>(this);
    }
    return ownedPortalFallback_.get();
}

} // namespace nexa
