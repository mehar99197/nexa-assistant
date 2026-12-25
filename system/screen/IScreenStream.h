#pragma once

#include "core/Result.h"

#include <QByteArray>
#include <QImage>
#include <QObject>
#include <QRect>
#include <QSize>
#include <QString>

#include <functional>
#include <optional>

namespace nexa {

// One frame captured by a live screen stream, downscaled and JPEG-encoded in memory.
struct ScreenFrame {
    QByteArray jpeg;
    QImage image;
    QSize imageSize;
    QSize realSize;
    double scale{1.0};
    qint64 timestampMs{0};
    double changeScore{0.0};        // 0.0 (identical) .. 1.0 (completely changed)
    QRect dirtyRect;                // bounding rect of changed region in image coordinates
    quint64 sequence{0};
    double encodeMs{0.0};           // wall-clock diff + scale + JPEG encode time on worker thread
    bool jpegReused{false};         // true when diff == 0.0 skipped redundant JPEG re-encoding
    bool privacyRedacted{false};    // true when Privacy Shield masked regions or whole frame in RAM
    QString privacyReason;
    QRect cropScreenRect;           // screen-space rect covered by cropRegion() output (empty for full frames)
};

// Strategy interface for continuous in-RAM desktop screen capture (ScreenStream in production,
// fake streams in tests). Every signal and callback is delivered on the object's thread.
class IScreenStream : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    ~IScreenStream() override = default;

    virtual bool start(int maxFps = 2) = 0;
    virtual void stop() = 0;
    virtual bool isRunning() const = 0;
    virtual std::optional<ScreenFrame> latestFrame() const = 0;
    virtual void requestFreshFrame(std::function<void(Result<ScreenFrame>)> done) = 0;
    virtual QString backendName() const = 0;
    // Clears any cached in-RAM frames immediately (e.g. when Privacy Shield blinds the screen).
    virtual void clearCachedFrame() {}
    // Crops a region (in latest frame image coordinates) at native full-screen resolution when
    // supported by the backend, enabling pixel-perfect zoom inspection on 4K/dense UIs.
    virtual std::optional<ScreenFrame> cropRegion(const QRect &imageRect, int maxSide = 960, int quality = 85) const {
        Q_UNUSED(imageRect);
        Q_UNUSED(maxSide);
        Q_UNUSED(quality);
        return std::nullopt;
    }

signals:
    void frameReady(const nexa::ScreenFrame &frame);
    void failed(const nexa::Error &error);
    void runningChanged(bool running);
};

} // namespace nexa
