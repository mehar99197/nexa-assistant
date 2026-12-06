#include "RingtonePlayer.h"

#include <QAudioDevice>
#include <QAudioFormat>
#include <QAudioSink>
#include <QBuffer>
#include <QMediaDevices>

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
}

void RingtonePlayer::playPulse() {
    if (!ringing_) return;
    const QAudioDevice device = QMediaDevices::defaultAudioOutput();
    if (device.isNull()) return;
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
    if (!device.isFormatSupported(fmt)) return;
    sink_ = std::make_unique<QAudioSink>(device, fmt);
    buffer_ = std::make_unique<QBuffer>();
    buffer_->setData(chimePcm_);
    buffer_->open(QIODevice::ReadOnly);
    sink_->start(buffer_.get());
}

} // namespace nexa
