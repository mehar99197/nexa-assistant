#pragma once

#include "core/Result.h"
#include "voice/Wav.h"

#include <QByteArray>
#include <QByteArrayView>
#include <QElapsedTimer>
#include <QObject>
#include <QTimer>

#include <deque>
#include <memory>

class QAudioSink;
class QIODevice;

namespace nexa {

// Ultra-low-latency streaming PCM output player (Facade over QAudioSink in push mode) designed
// for Gemini Live's 24 kHz 16-bit mono PCM chunks. Supports instant mid-syllable barge-in via
// flush(), emits normalized audio levels (0..1) for live HUD waveform animation, and degrades
// cleanly to software-paced silent drain in headless/offscreen environments without an audio device.
class LiveAudioPlayer : public QObject {
    Q_OBJECT
public:
    static constexpr int kDefaultSampleRate = 24'000;
    static constexpr int kDefaultChannels = 1;

    explicit LiveAudioPlayer(QObject *parent = nullptr);
    ~LiveAudioPlayer() override;

    void pushPcm24k(const QByteArray &pcm);
    void pushPcm(const QByteArray &pcm, int sampleRate, int channels = kDefaultChannels);
    // Silences immediately and drops all buffered audio (mid-syllable barge-in).
    void flush();

    void setVolume(double volume);          // 0.0 .. 1.0
    double volume() const { return volume_; }
    bool isPlaying() const { return playing_; }
    double currentLevel() const { return level_; }
    qsizetype queuedBytes() const { return queuedBytes_; }

    // Forces silent software-paced drain without opening OS audio hardware (for deterministic tests).
    void setSilentFallbackForced(bool forced);

    // Pure normalized loudness estimator (0.0 for silence .. 1.0 for loud speech) over Int16 LE PCM.
    static double computeLevel(QByteArrayView pcmInt16);

signals:
    void started();
    void stopped();
    void levelChanged(double level);        // 0.0 .. 1.0
    void failed(const nexa::Error &error);

private:
    void pump();
    void pumpSilent();
    bool openSink(const PcmAudio &format);
    void closeSink(bool immediate = false);
    QByteArray adaptForSink(const QByteArray &pcm, int srcRate, int srcChannels) const;
    bool drained() const;
    void setLevel(double level);
    void finishPlayback();
    void enforceQueueLimit(int sampleRate, int channels);

    std::unique_ptr<QAudioSink> sink_;
    QIODevice *io_{nullptr};
    PcmAudio sinkFormat_;                   // logical source format (or silent drain)
    int hwSampleRate_{kDefaultSampleRate};
    int hwChannels_{kDefaultChannels};
    bool hwFloat32_{false};
    std::deque<PcmAudio> queue_;
    QByteArray current_;
    qsizetype offset_{0};
    qsizetype queuedBytes_{0};
    qint64 writtenUs_{0};

    QTimer pumpTimer_;
    QTimer drainTimer_;
    QTimer releaseTimer_;
    QElapsedTimer silentClock_;

    double volume_{1.0};
    double level_{0.0};
    bool playing_{false};
    bool silentMode_{false};
    bool silentFallbackForced_{false};
    bool loggedNoDevice_{false};
    bool destroying_{false};
};

} // namespace nexa
