#include "voice/tts/LiveAudioPlayer.h"

#include "core/Logging.h"

#include <QAudioDevice>
#include <QAudioFormat>
#include <QAudioSink>
#include <QMediaDevices>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <cstring>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

#ifdef Q_OS_ANDROID
constexpr int kPumpIntervalMs = 25;         // 40 Hz coarse wakeups keep Android UI thread responsive
constexpr int kBufferMs = 180;              // absorb AAudio / OpenSL jitter without underrun churn
constexpr int kDrainGraceMs = 180;          // absorb brief WebSocket jitter without flickering stopped()
#else
constexpr int kPumpIntervalMs = 8;
constexpr int kBufferMs = 40;               // ultra-low-latency push buffer for live speech + instant barge-in
constexpr int kDrainGraceMs = 140;          // absorb brief WebSocket jitter while finishing turns crisply
#endif
constexpr int kReleaseAfterMs = 3'000;      // keep output device warm briefly between consecutive turns
constexpr int kMaxQueuedMs = 30'000;        // safety cap on buffered audio

QAudioFormat audioFormat(const PcmAudio &clip) {
    QAudioFormat format;
    format.setSampleRate(clip.sampleRate);
    format.setChannelCount(clip.channels);
    format.setSampleFormat(QAudioFormat::Int16);
    return format;
}

double computeLevelFloat32(QByteArrayView pcmFloat32) {
    const qsizetype sampleCount = pcmFloat32.size() / 4;
    if (sampleCount <= 0) return 0.0;
    double energy = 0.0;
    const char *raw = pcmFloat32.data();
    for (qsizetype i = 0; i < sampleCount; ++i) {
        float sample = 0.0f;
        std::memcpy(&sample, raw + i * 4, sizeof(sample));
        energy += double(sample) * double(sample);
    }
    const double rms = std::sqrt(energy / double(sampleCount));
    if (rms <= 1e-5) return 0.0;
    const double db = 20.0 * std::log10(rms);
    constexpr double kMinDb = -54.0;
    constexpr double kMaxDb = -6.0;
    return std::clamp((db - kMinDb) / (kMaxDb - kMinDb), 0.0, 1.0);
}

} // namespace

LiveAudioPlayer::LiveAudioPlayer(QObject *parent) : QObject(parent) {
    pumpTimer_.setInterval(kPumpIntervalMs);
#ifdef Q_OS_ANDROID
    pumpTimer_.setTimerType(Qt::CoarseTimer);
#else
    pumpTimer_.setTimerType(Qt::PreciseTimer);
#endif
    connect(&pumpTimer_, &QTimer::timeout, this, &LiveAudioPlayer::pump);

    drainTimer_.setSingleShot(true);
    drainTimer_.setInterval(kDrainGraceMs);
    connect(&drainTimer_, &QTimer::timeout, this, &LiveAudioPlayer::finishPlayback);

    releaseTimer_.setSingleShot(true);
    releaseTimer_.setInterval(kReleaseAfterMs);
    connect(&releaseTimer_, &QTimer::timeout, this, [this] { closeSink(false); });
}

LiveAudioPlayer::~LiveAudioPlayer() {
    destroying_ = true;
    pumpTimer_.stop();
    drainTimer_.stop();
    releaseTimer_.stop();
    closeSink(true);
}

void LiveAudioPlayer::setSilentFallbackForced(bool forced) {
    if (silentFallbackForced_ == forced) return;
    silentFallbackForced_ = forced;
    if (forced) {
        closeSink();
        silentMode_ = true;
    } else if (silentMode_) {
        silentMode_ = false;
    }
}

double LiveAudioPlayer::computeLevel(QByteArrayView pcmInt16) {
    const qsizetype sampleCount = pcmInt16.size() / 2;
    if (sampleCount <= 0) return 0.0;

    double energy = 0.0;
    const char *raw = pcmInt16.data();
    for (qsizetype i = 0; i < sampleCount; ++i) {
        qint16 sample = 0;
        std::memcpy(&sample, raw + i * 2, sizeof(sample));
        const double value = double(qFromLittleEndian(sample));
        energy += value * value;
    }
    const double rms = std::sqrt(energy / double(sampleCount)) / 32768.0;
    if (rms <= 1e-5) return 0.0;

    const double db = 20.0 * std::log10(rms);
    // Map conversational loudness [-54 dBFS .. -6 dBFS] linearly to [0.0 .. 1.0].
    constexpr double kMinDb = -54.0;
    constexpr double kMaxDb = -6.0;
    return std::clamp((db - kMinDb) / (kMaxDb - kMinDb), 0.0, 1.0);
}

void LiveAudioPlayer::pushPcm24k(const QByteArray &pcm) {
    pushPcm(pcm, kDefaultSampleRate, kDefaultChannels);
}

void LiveAudioPlayer::pushPcm(const QByteArray &pcm, int sampleRate, int channels) {
    if (pcm.isEmpty() || sampleRate <= 0 || channels <= 0) return;

    const qsizetype frameBytes = qsizetype(2) * channels;
    const qsizetype alignedSize = pcm.size() - (pcm.size() % frameBytes);
    if (alignedSize <= 0) return;

    QByteArray aligned = (alignedSize == pcm.size()) ? pcm : pcm.left(alignedSize);
    drainTimer_.stop();
    releaseTimer_.stop();

    queuedBytes_ += aligned.size();
    queue_.push_back(PcmAudio{.samples = std::move(aligned), .sampleRate = sampleRate, .channels = channels});
    enforceQueueLimit(sampleRate, channels);

    if (!playing_) {
        playing_ = true;
        emit started();
    }
    if (!pumpTimer_.isActive()) pumpTimer_.start();
    pump();
}

void LiveAudioPlayer::flush() {
    pumpTimer_.stop();
    drainTimer_.stop();
    releaseTimer_.stop();

    queue_.clear();
    current_.clear();
    offset_ = 0;
    queuedBytes_ = 0;

    closeSink();
    silentMode_ = silentFallbackForced_;

    const bool wasPlaying = playing_;
    playing_ = false;
    setLevel(0.0);
    if (wasPlaying) emit stopped();
}

void LiveAudioPlayer::setVolume(double volume) {
    volume_ = std::clamp(volume, 0.0, 1.0);
    if (sink_) sink_->setVolume(volume_);
}

void LiveAudioPlayer::enforceQueueLimit(int sampleRate, int channels) {
    const qsizetype maxBytes = qsizetype(sampleRate) * channels * 2 * kMaxQueuedMs / 1000;
    if (maxBytes <= 0) return;
    while (queuedBytes_ > maxBytes && queue_.size() > 1) {
        queuedBytes_ -= queue_.front().samples.size();
        queue_.pop_front();
    }
}

void LiveAudioPlayer::pump() {
    if (silentFallbackForced_ || silentMode_) {
        pumpSilent();
        return;
    }

    for (;;) {
        if (offset_ >= current_.size()) {
            if (queue_.empty()) break;
            if (sink_ && !queue_.front().sameFormat(sinkFormat_)) {
                if (!drained()) return;
                closeSink();
            }
            if (!sink_ && !openSink(queue_.front())) {
                // Headless or audio-device fallback: drain cleanly via software timer.
                pumpSilent();
                return;
            }
            current_ = adaptForSink(queue_.front().samples, queue_.front().sampleRate, queue_.front().channels);
            queue_.pop_front();
            offset_ = 0;
        }

        const qsizetype sampleBytes = hwFloat32_ ? 4 : 2;
        const qsizetype frameBytes = sampleBytes * std::max(1, hwChannels_);
        qsizetype chunk = std::min<qsizetype>(sink_->bytesFree(), current_.size() - offset_);
        chunk -= chunk % frameBytes;
        if (chunk <= 0) return;

        const char *dataPtr = current_.constData() + offset_;
        const qint64 written = io_->write(dataPtr, chunk);
        if (written <= 0) return;

        const double rawLevel = hwFloat32_ ? computeLevelFloat32(QByteArrayView(dataPtr, qsizetype(written)))
                                           : computeLevel(QByteArrayView(dataPtr, qsizetype(written)));
        setLevel(0.65 * rawLevel + 0.35 * level_);

        offset_ += qsizetype(written);
        queuedBytes_ = std::max<qsizetype>(0, queuedBytes_ - qsizetype(written));
        writtenUs_ += written * 1'000'000 / (qint64(std::max(1, hwSampleRate_)) * frameBytes);
    }

    if (!drained()) return;

    current_.clear();
    offset_ = 0;
    setLevel(level_ * 0.4);
    if (playing_ && !drainTimer_.isActive()) {
        drainTimer_.start();
    }
}

void LiveAudioPlayer::pumpSilent() {
    if (!silentMode_) {
        silentMode_ = true;
        silentClock_.restart();
    }
    if (!silentClock_.isValid()) silentClock_.start();

    if (offset_ >= current_.size()) {
        if (queue_.empty()) {
            current_.clear();
            offset_ = 0;
            setLevel(level_ * 0.4);
            if (playing_ && !drainTimer_.isActive()) {
                drainTimer_.start();
            }
            return;
        }
        sinkFormat_ = PcmAudio{.sampleRate = queue_.front().sampleRate, .channels = queue_.front().channels};
        current_ = std::move(queue_.front().samples);
        queue_.pop_front();
        offset_ = 0;
    }

    const qsizetype frameBytes = std::max<qsizetype>(2, qsizetype(2) * sinkFormat_.channels);
    const qint64 elapsedMs = std::max<qint64>(kPumpIntervalMs, silentClock_.restart());
    qsizetype budget = qsizetype(sinkFormat_.sampleRate) * frameBytes * elapsedMs / 1000;
    budget = std::max(frameBytes, budget - (budget % frameBytes));

    qsizetype consumed = 0;
    double peakRaw = 0.0;
    while (budget > 0) {
        if (offset_ >= current_.size()) {
            if (queue_.empty()) break;
            sinkFormat_ = PcmAudio{.sampleRate = queue_.front().sampleRate, .channels = queue_.front().channels};
            current_ = std::move(queue_.front().samples);
            queue_.pop_front();
            offset_ = 0;
        }
        qsizetype step = std::min<qsizetype>(budget, current_.size() - offset_);
        step -= step % frameBytes;
        if (step <= 0) break;

        peakRaw = std::max(peakRaw, computeLevel(QByteArrayView(current_.constData() + offset_, step)));
        offset_ += step;
        consumed += step;
        queuedBytes_ = std::max<qsizetype>(0, queuedBytes_ - step);
        budget -= step;
    }

    if (consumed > 0) {
        setLevel(0.65 * peakRaw + 0.35 * level_);
    }

    if (offset_ >= current_.size() && queue_.empty()) {
        current_.clear();
        offset_ = 0;
        if (playing_ && !drainTimer_.isActive()) {
            drainTimer_.start();
        }
    }
}

bool LiveAudioPlayer::openSink(const PcmAudio &format) {
    if (silentFallbackForced_) {
        silentMode_ = true;
        silentClock_.restart();
        return false;
    }

    const QAudioDevice device = QMediaDevices::defaultAudioOutput();
    if (device.isNull()) {
        if (!loggedNoDevice_) {
            loggedNoDevice_ = true;
            qCDebug(lcVoice) << "live audio: no audio output device; running silent fallback";
        }
        silentMode_ = true;
        silentClock_.restart();
        return false;
    }

    QAudioFormat fmt = audioFormat(format);
    if (!device.isFormatSupported(fmt)) {
        // Many Android AAudio/OpenSL outputs require 48 kHz (and/or stereo or Float32) rather than
        // 24 kHz mono Int16. Adapt cleanly instead of opening an unsupported sink format.
        QAudioFormat fallback = device.preferredFormat();
        QAudioFormat int16Fallback = fallback;
        int16Fallback.setSampleFormat(QAudioFormat::Int16);
        if (device.isFormatSupported(int16Fallback)) {
            fmt = int16Fallback;
        } else if (fallback.sampleFormat() == QAudioFormat::Float || fallback.sampleFormat() == QAudioFormat::Int16) {
            fmt = fallback;
        }
    }
    hwSampleRate_ = std::max(8000, fmt.sampleRate());
    hwChannels_ = std::max(1, fmt.channelCount());
    hwFloat32_ = (fmt.sampleFormat() == QAudioFormat::Float);

    sink_ = std::make_unique<QAudioSink>(device, fmt);
    sink_->setBufferSize(fmt.bytesForDuration(qint64(kBufferMs) * 1000));
    sink_->setVolume(volume_);
    io_ = sink_->start();
    if (!io_ || sink_->error() != QAudio::NoError) {
        const QString desc = device.description();
        closeSink(false);
        silentMode_ = true;
        silentClock_.restart();
        qCWarning(lcVoice) << "live audio: cannot open output" << desc << "- using silent fallback";
        emit failed(Error{ErrorCode::Io, u"Cannot open the audio output (%1)."_s.arg(desc)});
        return false;
    }

    QAudioSink *rawSink = sink_.get();
    connect(rawSink, &QAudioSink::stateChanged, this, [this, rawSink](QAudio::State state) {
        if (state != QAudio::StoppedState || sink_.get() != rawSink || rawSink->error() == QAudio::NoError) return;
        qCWarning(lcVoice) << "live audio: output device stopped with error" << rawSink->error();
        // Never destroy QAudioSink synchronously while its own stateChanged signal is unwinding (crashes Android AAudio/JNI).
        closeSink(false);
        silentMode_ = true;
        silentClock_.restart();
        emit failed(Error{ErrorCode::Io, u"Audio output device interrupted."_s});
    });

    sinkFormat_ = PcmAudio{.sampleRate = format.sampleRate, .channels = format.channels};
    writtenUs_ = 0;
    silentMode_ = false;
    qCDebug(lcVoice) << "live audio output:" << device.description() << hwSampleRate_ << "Hz"
                     << hwChannels_ << "ch" << (hwFloat32_ ? "f32" : "i16");
    return true;
}

QByteArray LiveAudioPlayer::adaptForSink(const QByteArray &pcm, int srcRate, int srcChannels) const {
    if (pcm.isEmpty()) return {};
    if (srcRate == hwSampleRate_ && srcChannels == hwChannels_ && !hwFloat32_) return pcm;

    const int inCh = std::max(1, srcChannels);
    const qsizetype inFrames = pcm.size() / (qsizetype(2) * inCh);
    if (inFrames <= 0) return {};

    // Linearly resample from srcRate -> hwSampleRate_ and map mono/stereo -> hwChannels_.
    const double ratio = double(hwSampleRate_) / double(std::max(1, srcRate));
    const qsizetype outFrames = std::max<qsizetype>(1, qsizetype(std::llround(double(inFrames) * ratio)));
    const int outCh = std::max(1, hwChannels_);
    QByteArray out(outFrames * outCh * (hwFloat32_ ? 4 : 2), Qt::Uninitialized);
    const char *src = pcm.constData();
    char *dst = out.data();

    const auto readSample = [&](qsizetype frameIdx, int ch) -> double {
        const qsizetype clampedFrame = std::clamp<qsizetype>(frameIdx, 0, inFrames - 1);
        const int clampedCh = std::clamp(ch, 0, inCh - 1);
        qint16 s = 0;
        std::memcpy(&s, src + (clampedFrame * inCh + clampedCh) * 2, sizeof(s));
        return double(qFromLittleEndian(s)) / 32768.0;
    };

    for (qsizetype i = 0; i < outFrames; ++i) {
        const double srcPos = double(i) / ratio;
        const qsizetype f0 = qsizetype(srcPos);
        const qsizetype f1 = std::min(inFrames - 1, f0 + 1);
        const double frac = srcPos - double(f0);
        for (int c = 0; c < outCh; ++c) {
            const int srcC = (inCh == 1) ? 0 : std::min(c, inCh - 1);
            const double v = readSample(f0, srcC) * (1.0 - frac) + readSample(f1, srcC) * frac;
            if (hwFloat32_) {
                const float f = float(std::clamp(v, -1.0, 1.0));
                std::memcpy(dst, &f, sizeof(f));
                dst += 4;
            } else {
                const qint16 s = qToLittleEndian(qint16(std::clamp(std::llround(v * 32767.0), -32768LL, 32767LL)));
                std::memcpy(dst, &s, sizeof(s));
                dst += 2;
            }
        }
    }
    return out;
}

void LiveAudioPlayer::closeSink(bool immediate) {
    releaseTimer_.stop();
    if (!sink_) return;
    std::unique_ptr<QAudioSink> old = std::move(sink_);
    io_ = nullptr;
    writtenUs_ = 0;
    old->disconnect(this);
    old->stop();
    if (!immediate && !destroying_) {
        old.release()->deleteLater();
    }
}

bool LiveAudioPlayer::drained() const {
    if (!sink_) return true;
    return sink_->state() == QAudio::IdleState || sink_->processedUSecs() >= writtenUs_;
}

void LiveAudioPlayer::setLevel(double level) {
    const double clamped = std::clamp(level, 0.0, 1.0);
    if (std::abs(clamped - level_) < 1e-4 && !(clamped == 0.0 && level_ != 0.0)) return;
    level_ = clamped;
    emit levelChanged(level_);
}

void LiveAudioPlayer::finishPlayback() {
    if (!queue_.empty() || offset_ < current_.size()) return;
    pumpTimer_.stop();
    current_.clear();
    offset_ = 0;
    queuedBytes_ = 0;
    setLevel(0.0);
    if (playing_) {
        playing_ = false;
        if (sink_) releaseTimer_.start();
        emit stopped();
    }
}

} // namespace nexa
