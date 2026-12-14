#pragma once

#include <QByteArray>
#include <QObject>
#include <QTimer>

#include <memory>

class QAudioSink;
class QBuffer;

namespace nexa {

// Synthesizes a clean futuristic dual-tone incoming call ringtone using QAudioSink so no external
// sound file is needed on Android or desktop builds.
class RingtonePlayer : public QObject {
    Q_OBJECT
public:
    explicit RingtonePlayer(QObject *parent = nullptr);
    ~RingtonePlayer() override;

    void start();
    void stop();
    bool isRinging() const { return ringing_; }

private:
    bool ensureSink();
    void playPulse();

    std::unique_ptr<QAudioSink> sink_;
    std::unique_ptr<QBuffer> buffer_;
    QByteArray chimePcm_;
    QByteArray adaptedPcm_;
    QByteArray sinkDeviceId_;
    QTimer repeat_;
    bool ringing_{false};
};

} // namespace nexa
