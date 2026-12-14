#pragma once

#include "core/Result.h"
#include "system/screen/ScreenCapture.h"

#include <QList>
#include <QObject>
#include <QString>
#include <QThreadPool>
#include <QTimer>

#include <functional>
#include <memory>

class QCamera;
class QImageCapture;
class QMediaCaptureSession;

namespace nexa {

struct CameraInfo {
    QString id;
    QString description;
    QString position;       // "front" | "back" | ""
    bool isDefault{false};
};

// Strategy / Port for enumerating and snapping one frame from a camera (CameraCapture is the real
// Qt Multimedia backend on Linux & Windows; tests supply a deterministic fake).
class ICameraSource {
public:
    using Shot = ScreenCapture::Shot;
    struct Frame {
        Shot shot;
        QString cameraName;
    };
    using Done = std::function<void(Result<Frame>)>;

    virtual ~ICameraSource() = default;
    virtual QList<CameraInfo> cameras() const = 0;
    virtual void capture(const QString &deviceQuery, Done done) = 0;
    virtual void cancel() = 0;
};

// Facade over Qt6 Multimedia (QMediaDevices + QCamera + QMediaCaptureSession + QImageCapture) for
// on-demand, single-frame camera snapshots on Linux and Windows. Privacy-first: the camera is opened
// only for the duration of a user-permitted snapshot and closed immediately after the frame arrives.
class CameraCapture : public QObject, public ICameraSource {
    Q_OBJECT
public:
    explicit CameraCapture(QObject *parent = nullptr);
    ~CameraCapture() override;

    QList<CameraInfo> cameras() const override;
    void capture(const QString &deviceQuery, Done done) override;
    void cancel() override;

private:
    void teardownSession(bool immediate = false);
    void finish(Result<Frame> result);

    Done pending_;
    QString activeName_;
    std::unique_ptr<QMediaCaptureSession> session_;
    std::unique_ptr<QCamera> camera_;
    std::unique_ptr<QImageCapture> imageCapture_;
    QTimer timeout_;
    QTimer warmup_;
    QThreadPool pool_;
    bool shotTriggered_{false};
};

} // namespace nexa
