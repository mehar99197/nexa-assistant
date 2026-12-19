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

signals:
    void frameReady(const nexa::ScreenFrame &frame);
    void failed(const nexa::Error &error);
    void runningChanged(bool running);
};

} // namespace nexa
