#include "RingtonePlayer.h"

#include <QAudioDevice>
#include <QAudioFormat>
#include <QAudioSink>
#include <QBuffer>
#include <QMediaDevices>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace nexa {

namespace {

constexpr int kSampleRate = 16'000;

QByteArray generateChimePcm() {
    // 0.85 s dual sci-fi chime (523.25 Hz C5 + 659.25 Hz E5 → 783.99 Hz G5) with smooth fade.
    const int samples = int(kSampleRate * 0.85);
    QByteArray out(samples * 2, Qt::Uninitialized);
    constexpr double kTwoPi = 6.283185307179586;
    for (int i = 0; i < samples; ++i) {
        const double t = double(i) / kSampleRate;
        const double env = std::sin(3.14159265 * t / 0.85) * std::exp(-t * 1.4);
        const double f1 = t < 0.35 ? 523.25 : 659.25;
        const double f2 = t < 0.35 ? 659.25 : 783.99;
        const double s = 0.25 * env * (std::sin(kTwoPi * f1 * t) + 0.65 * std::sin(kTwoPi * f2 * t));
        const qint16 pcm = qint16(std::clamp(s, -1.0, 1.0) * 28000.0);
        std::memcpy(out.data() + i * 2, &pcm, 2);
    }
    return out;
}

QByteArray adaptMonoPcm16(const QByteArray &src, int srcRate, const QAudioFormat &target) {
    if (srcRate <= 0 || target.sampleRate() <= 0 || target.channelCount() <= 0) return {};
    const qsizetype srcFrames = src.size() / 2;
    if (srcFrames <= 0) return {};
    const int dstRate = target.sampleRate();
    const int dstCh = target.channelCount();
    const qsizetype dstFrames = std::max<qsizetype>(1, qsizetype(std::llround(double(srcFrames) * dstRate / srcRate)));
    const double step = double(srcRate) / double(dstRate);

    const auto sampleAt = [&](qsizetype frame) -> float {
        const qsizetype f = std::clamp(frame, qsizetype(0), srcFrames - 1);
        qint16 v = 0;
        std::memcpy(&v, src.constData() + f * 2, sizeof(v));
        return float(v) / 32768.0f;
    };

    const bool wantFloat = target.sampleFormat() == QAudioFormat::Float;
    const int bytesPerSample = wantFloat ? 4 : 2;
    QByteArray out(dstFrames * dstCh * bytesPerSample, Qt::Uninitialized);
    char *dst = out.data();
    for (qsizetype i = 0; i < dstFrames; ++i) {
        const double pos = double(i) * step;
        const qsizetype f0 = qsizetype(pos);
        const qsizetype f1 = std::min(f0 + 1, srcFrames - 1);
        const float frac = float(pos - double(f0));
        const float s = sampleAt(f0) * (1.0f - frac) + sampleAt(f1) * frac;
        for (int ch = 0; ch < dstCh; ++ch) {
            if (wantFloat) {
                std::memcpy(dst, &s, sizeof(float));
                dst += 4;
            } else {
                const qint16 pcm = qint16(std::clamp(s, -1.0f, 1.0f) * 32767.0f);
                std::memcpy(dst, &pcm, sizeof(qint16));
                dst += 2;
            }
        }
    }
    return out;
}

} // namespace

RingtonePlayer::RingtonePlayer(QObject *parent) : QObject(parent), chimePcm_(generateChimePcm()) {
    repeat_.setInterval(2'200);
    connect(&repeat_, &QTimer::timeout, this, &RingtonePlayer::playPulse);
}

RingtonePlayer::~RingtonePlayer() {
    ringing_ = false;
    repeat_.stop();
    if (sink_) {
        sink_->stop();
        sink_.reset();
    }
    buffer_.reset();
}

void RingtonePlayer::start() {
    if (ringing_) return;
    ringing_ = true;
    playPulse();
    repeat_.start();
}

void RingtonePlayer::stop() {
    ringing_ = false;
    repeat_.stop();
    if (sink_) {
        std::unique_ptr<QAudioSink> oldSink = std::move(sink_);
        oldSink->stop();
        oldSink.release()->deleteLater();
    }
    if (buffer_) {
        std::unique_ptr<QBuffer> oldBuf = std::move(buffer_);
        oldBuf->close();
        oldBuf.release()->deleteLater();
    }
    sinkDeviceId_.clear();
}

bool RingtonePlayer::ensureSink() {
    const QAudioDevice device = QMediaDevices::defaultAudioOutput();
    if (device.isNull()) return false;
    if (sink_ && buffer_ && sinkDeviceId_ == device.id()) return true;

    if (sink_) {
        std::unique_ptr<QAudioSink> oldSink = std::move(sink_);
        oldSink->stop();
        oldSink.release()->deleteLater();
    }
    if (buffer_) {
        std::unique_ptr<QBuffer> oldBuf = std::move(buffer_);
        oldBuf->close();
        oldBuf.release()->deleteLater();
    }

    QAudioFormat fmt;
    fmt.setSampleRate(kSampleRate);
    fmt.setChannelCount(1);
    fmt.setSampleFormat(QAudioFormat::Int16);
    if (device.isFormatSupported(fmt)) {
        adaptedPcm_ = chimePcm_;
    } else {
        QAudioFormat preferred = device.preferredFormat();
        if (preferred.sampleFormat() != QAudioFormat::Int16 && preferred.sampleFormat() != QAudioFormat::Float) {
            preferred.setSampleFormat(QAudioFormat::Int16);
        }
        if (!device.isFormatSupported(preferred)) return false;
        adaptedPcm_ = adaptMonoPcm16(chimePcm_, kSampleRate, preferred);
        if (adaptedPcm_.isEmpty()) return false;
        fmt = preferred;
    }

    sinkDeviceId_ = device.id();
    sink_ = std::make_unique<QAudioSink>(device, fmt);
    buffer_ = std::make_unique<QBuffer>();
    buffer_->setData(adaptedPcm_);
    buffer_->open(QIODevice::ReadOnly);
    return true;
}

void RingtonePlayer::playPulse() {
    if (!ringing_ || !ensureSink()) return;
    sink_->stop();
    buffer_->seek(0);
    sink_->start(buffer_.get());
}

} // namespace nexa
