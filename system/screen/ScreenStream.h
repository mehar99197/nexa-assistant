#pragma once

#include "core/live/PrivacyShield.h"
#include "system/screen/IScreenStream.h"

#include <QElapsedTimer>
#include <QList>
#include <QThreadPool>
#include <QTimer>

#include <memory>
#include <optional>

class QMediaCaptureSession;
class QScreenCapture;
class QVideoFrame;
class QVideoSink;

namespace nexa {

class RemoteDesktopSession;
class ScreenCapture;

// Continuous in-RAM desktop screen stream (Facade over PipeWire/GStreamer on Wayland, Qt6::Multimedia
// QScreenCapture on Windows/X11, and graceful fallback to QScreen::grabWindow(0) or on-demand
// ScreenCapture portal). Performs adaptive FPS throttling (1..5 FPS), fast FrameDiff change detection,
// and off-thread JPEG downscale encoding.
class ScreenStream : public IScreenStream {
    Q_OBJECT
public:
    explicit ScreenStream(QObject *parent = nullptr);
    ~ScreenStream() override;

    bool start(int maxFps = 2) override;
    void stop() override;
    bool isRunning() const override { return running_; }
    std::optional<ScreenFrame> latestFrame() const override { return latestFrame_; }
    void requestFreshFrame(std::function<void(Result<ScreenFrame>)> done) override;
    QString backendName() const override;
    void clearCachedFrame() override;
    std::optional<ScreenFrame> cropRegion(const QRect &imageRect, int maxSide = 960, int quality = 85) const override;

    // Optional tuning, Privacy Shield, & fallback injection (safe to call before or after start).
    void setPortalFallback(ScreenCapture *fallback);
    void setRemoteDesktopSession(RemoteDesktopSession *session);
    void setMaxSide(int maxSide);
    void setJpegQuality(int quality);
    void setFastScaling(bool enabled);
    void setPrivacyMasks(QList<PrivacyMask> masks);
    void setPrivacyRedacted(bool redacted, QString reason = {});

    // Pure in-RAM pixel redaction helper (exposed for unit tests).
    static bool applyPrivacyRedaction(QImage &image, bool fullRedaction, const QString &reason,
                                      const QList<PrivacyMask> &masks);

    // Pure encoding + diff-first zero-encode helper executed on the background thread (exposed for unit tests).
    static ScreenFrame encodeFrame(const QImage &rawImage, const QImage &previousEncoded,
                                   quint64 sequence, qint64 timestampMs,
                                   int maxSide = 1280, int quality = 75);
    static ScreenFrame encodeFrame(const QImage &rawImage, const QImage &previousEncoded,
                                   const QByteArray &previousJpeg, quint64 sequence, qint64 timestampMs,
                                   int maxSide = 1280, int quality = 75, bool fastScale = true,
                                   bool fullRedaction = false, const QString &redactionReason = {},
                                   const QList<PrivacyMask> &privacyMasks = {});

private:
    enum class Backend { None, PipeWire, QtMultimedia, GrabWindow, Portal };
    struct PipeWirePump;

    int activeIntervalMs() const;
    int currentIntervalMs() const;
    void startPipeWireBackend();
    void teardownPipeWire();
    void pollPipeWireFrame();
    void startMultimediaBackend();
    void startFallbackBackend(const QString &reason);
    void teardownMultimedia(bool immediate);
    void onVideoFrame(const QVideoFrame &frame);
    void pollGrabWindow();
    void pollPortalFrame();
    void submitImageForEncoding(const QImage &rawImage);
    void onFrameEncoded(quint64 generation, ScreenFrame frame, QImage rawImage = {});
    void redactLatestFrameInPlace();
    void applyPrivacyToPortalFrame(ScreenFrame &frame) const;
    void resolveFreshWaiters(const Result<ScreenFrame> &result);
    void failFreshWaiters(const Error &error);
    void nudgeFreshRequest();
    ScreenCapture *ensurePortalFallback();

    Backend backend_{Backend::None};
    bool running_{false};
    int maxFps_{2};
    int maxSide_{1280};
    int jpegQuality_{75};
    int lastEncodedQuality_{-1};
    bool fastScaling_{true};
    bool privacyRedacted_{false};
    QString privacyReason_;
    QList<PrivacyMask> privacyMasks_;
    int staticStreak_{0};
    quint64 sequence_{0};
    quint64 generation_{0};
    bool encodingInFlight_{false};
    bool portalInFlight_{false};
    bool bypassThrottleOnce_{false};
    bool pendingFreshTrigger_{false};

    QElapsedTimer sinceLastSubmit_;
    std::optional<ScreenFrame> latestFrame_;
    QImage latestRawImage_;
    QList<std::function<void(Result<ScreenFrame>)>> freshWaiters_;

    std::unique_ptr<QMediaCaptureSession> session_;
    std::unique_ptr<QScreenCapture> screenCapture_;
    std::unique_ptr<QVideoSink> videoSink_;

    RemoteDesktopSession *remoteDesktop_{nullptr};
    std::unique_ptr<PipeWirePump> pipeWire_;
    QTimer pipeWireTimer_;

    ScreenCapture *externalPortalFallback_{nullptr};
    std::unique_ptr<ScreenCapture> ownedPortalFallback_;

    QTimer fallbackTimer_;
    QTimer startupWatchdog_;
    QTimer freshTimeoutTimer_;
    QTimer nudgeTimer_;
    QThreadPool pool_;
};

} // namespace nexa
