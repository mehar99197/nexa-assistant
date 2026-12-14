#include "system/camera/CameraCapture.h"

#include <QCamera>
#include <QCameraDevice>
#include <QImageCapture>
#include <QMediaCaptureSession>
#include <QMediaDevices>
#include <QMetaObject>
#include <QPointer>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr int kCaptureTimeoutMs = 7'000;
constexpr int kExposureWarmupMs = 220;

QString positionName(QCameraDevice::Position pos) {
    switch (pos) {
    case QCameraDevice::FrontFace: return u"front"_s;
    case QCameraDevice::BackFace: return u"back"_s;
    case QCameraDevice::UnspecifiedPosition: return {};
    }
    return {};
}

std::optional<QCameraDevice> selectDevice(const QString &query) {
    const QList<QCameraDevice> devices = QMediaDevices::videoInputs();
    if (devices.isEmpty()) return std::nullopt;
    const QString cleaned = query.trimmed().toLower();
    if (cleaned.isEmpty() || cleaned == u"default"_s) {
        const QCameraDevice def = QMediaDevices::defaultVideoInput();
        return def.isNull() ? devices.first() : def;
    }
    for (const QCameraDevice &dev : devices) {
        const QString id = QString::fromUtf8(dev.id()).toLower();
        const QString desc = dev.description().toLower();
        const QString pos = positionName(dev.position());
        if (id == cleaned || desc == cleaned || (!pos.isEmpty() && pos == cleaned)) return dev;
    }
    for (const QCameraDevice &dev : devices) {
        const QString id = QString::fromUtf8(dev.id()).toLower();
        const QString desc = dev.description().toLower();
        if (desc.contains(cleaned) || id.contains(cleaned)) return dev;
    }
    return std::nullopt;
}

} // namespace

CameraCapture::CameraCapture(QObject *parent) : QObject(parent) {
    pool_.setMaxThreadCount(1);
    timeout_.setSingleShot(true);
    timeout_.setInterval(kCaptureTimeoutMs);
    connect(&timeout_, &QTimer::timeout, this, [this] {
        finish(Error{ErrorCode::Timeout, u"Timed out waiting for a frame from the camera."_s});
    });
    warmup_.setSingleShot(true);
    warmup_.setInterval(kExposureWarmupMs);
    connect(&warmup_, &QTimer::timeout, this, [this] {
        if (!pending_ || shotTriggered_ || !imageCapture_) return;
        if (imageCapture_->isReadyForCapture()) {
            shotTriggered_ = true;
            imageCapture_->capture();
        }
    });
}

CameraCapture::~CameraCapture() {
    pending_ = nullptr;
    teardownSession(true);
    pool_.waitForDone();
}

QList<CameraInfo> CameraCapture::cameras() const {
    const QList<QCameraDevice> devices = QMediaDevices::videoInputs();
    const QByteArray defaultId = QMediaDevices::defaultVideoInput().id();
    QList<CameraInfo> list;
    list.reserve(devices.size());
    for (const QCameraDevice &dev : devices) {
        list.append(CameraInfo{
            .id = QString::fromUtf8(dev.id()),
            .description = dev.description(),
            .position = positionName(dev.position()),
            .isDefault = !defaultId.isEmpty() && dev.id() == defaultId,
        });
    }
    return list;
}

void CameraCapture::capture(const QString &deviceQuery, Done done) {
    if (pending_) {
        done(Error{ErrorCode::Unknown, u"A camera snapshot is already in progress."_s});
        return;
    }
    const QList<QCameraDevice> all = QMediaDevices::videoInputs();
    if (all.isEmpty()) {
        done(Error{ErrorCode::NotFound, u"No camera is connected to this computer."_s});
        return;
    }
    const std::optional<QCameraDevice> chosen = selectDevice(deviceQuery);
    if (!chosen) {
        QStringList names;
        for (const QCameraDevice &dev : all) names.append(dev.description());
        done(Error{ErrorCode::NotFound,
                   u"No camera matches \"%1\". Available: %2"_s.arg(deviceQuery, names.join(u", "_s))});
        return;
    }

    pending_ = std::move(done);
    activeName_ = chosen->description().isEmpty() ? u"Camera"_s : chosen->description();
    shotTriggered_ = false;

    session_ = std::make_unique<QMediaCaptureSession>();
    camera_ = std::make_unique<QCamera>(*chosen);
    imageCapture_ = std::make_unique<QImageCapture>();
    imageCapture_->setFileFormat(QImageCapture::JPEG);
    imageCapture_->setQuality(QImageCapture::NormalQuality);
    session_->setCamera(camera_.get());
    session_->setImageCapture(imageCapture_.get());

    connect(
        camera_.get(), &QCamera::errorOccurred, this,
        [this](QCamera::Error err, const QString &msg) {
            if (err == QCamera::NoError || !pending_) return;
            finish(Error{ErrorCode::Io,
                         u"Camera error (%1): %2"_s.arg(activeName_,
                                                        msg.isEmpty() ? u"device could not be opened"_s : msg)});
        },
        Qt::QueuedConnection);
    connect(
        imageCapture_.get(), &QImageCapture::errorOccurred, this,
        [this](int, QImageCapture::Error err, const QString &msg) {
            if (err == QImageCapture::NoError || !pending_) return;
            finish(Error{ErrorCode::Io,
                         u"Could not capture a camera frame (%1): %2"_s.arg(
                             activeName_, msg.isEmpty() ? u"capture failed"_s : msg)});
        },
        Qt::QueuedConnection);
    connect(
        imageCapture_.get(), &QImageCapture::readyForCaptureChanged, this,
        [this](bool ready) {
            if (!ready || !pending_ || shotTriggered_ || !imageCapture_) return;
            if (!warmup_.isActive()) {
                shotTriggered_ = true;
                imageCapture_->capture();
            }
        },
        Qt::QueuedConnection);
    connect(
        imageCapture_.get(), &QImageCapture::imageCaptured, this,
        [this](int, const QImage &preview) {
            if (!pending_) return;
            const QString cameraName = activeName_;
            const QImage copy = preview.copy();
            // Release the hardware camera via deleteLater() so Qt Multimedia's FFmpeg backend finishes
            // unwinding its frame callback cleanly while the camera LED turns off right away.
            teardownSession(false);
            if (copy.isNull()) {
                finish(Error{ErrorCode::Io, u"The camera returned an empty image."_s});
                return;
            }
            const QPointer<CameraCapture> guard(this);
            pool_.start([guard, copy, cameraName] {
                Shot encoded = ScreenCapture::encode(copy);
                if (!guard) return;
                QMetaObject::invokeMethod(
                    guard.data(),
                    [guard, encoded = std::move(encoded), cameraName]() mutable {
                        // cppcheck-suppress identicalConditionAfterEarlyExit
                        if (!guard) return;
                        if (encoded.jpeg.isEmpty()) {
                            guard->finish(Error{ErrorCode::Io, u"Failed to encode the camera frame."_s});
                        } else {
                            guard->finish(Frame{std::move(encoded), cameraName});
                        }
                    },
                    Qt::QueuedConnection);
            });
        },
        Qt::QueuedConnection);

    timeout_.start();
    warmup_.start();
    camera_->start();
}

void CameraCapture::cancel() {
    if (!pending_) return;
    finish(Error{ErrorCode::Cancelled, u"Camera snapshot cancelled."_s});
}

void CameraCapture::teardownSession(bool immediate) {
    timeout_.stop();
    warmup_.stop();
    shotTriggered_ = false;
    QImageCapture *ic = imageCapture_.release();
    QCamera *cam = camera_.release();
    QMediaCaptureSession *sess = session_.release();
    if (ic) ic->disconnect(this);
    if (cam) {
        cam->disconnect(this);
        cam->stop();
    }
    if (sess) {
        sess->setImageCapture(nullptr);
        sess->setCamera(nullptr);
    }
    if (immediate) {
        delete ic;
        delete cam;
        delete sess;
    } else {
        if (ic) ic->deleteLater();
        if (cam) cam->deleteLater();
        if (sess) sess->deleteLater();
    }
}

void CameraCapture::finish(Result<Frame> result) {
    teardownSession(false);
    if (Done done = std::exchange(pending_, nullptr)) done(std::move(result));
}

} // namespace nexa
