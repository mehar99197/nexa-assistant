#include "Recorder.h"

#include "voice/capture/AudioConverter.h"

#include <QAudioDevice>
#include <QAudioFormat>
#include <QAudioSource>
#include <QIODevice>
#include <QMediaDevices>
#include <QPointer>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <cstring>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr qsizetype kMaxBytes = Recorder::kMaxSeconds * AudioConverter::kOutputRate * 2;
constexpr double kSpeechRms = 0.015;    // of full scale: quiet speech, above room noise

// The loudness of a chunk of 16-bit samples, 0 … 1.
double rmsOf(const QByteArray &pcm) {
    const qsizetype count = pcm.size() / 2;
    if (count == 0) return 0.0;
    double sum = 0.0;
    for (qsizetype i = 0; i < count; ++i) {
        qint16 sample = 0;
        std::memcpy(&sample, pcm.constData() + 2 * i, sizeof sample);
        const double value = sample / 32768.0;
        sum += value * value;
    }
    return std::sqrt(sum / double(count));
}

} // namespace

Recorder::Recorder(QObject *parent) : QObject(parent) {}

Recorder::~Recorder() {
    if (device_) {
        disconnect(device_, nullptr, this, nullptr);
        device_ = nullptr;
    }
    if (source_) {
        source_->disconnect(this);
        source_->stop();
        source_.reset();
    }
    converter_.reset();
}

void Recorder::start() {
    if (source_) return;
    const QAudioDevice input = QMediaDevices::defaultAudioInput();
    if (input.isNull()) {
        emit failed(tr("This phone has no microphone Nexa can use."));
        return;
    }
    QAudioFormat format;
    format.setSampleRate(AudioConverter::kOutputRate);
    format.setChannelCount(1);
    format.setSampleFormat(QAudioFormat::Int16);
    if (!input.isFormatSupported(format)) format = input.preferredFormat();
    converter_ = std::make_unique<AudioConverter>(format);
    source_ = std::make_unique<QAudioSource>(input, format);
    pcm_.clear();
    pcm_.reserve(256 * 1024);
    stopOnSilence_ = false;
    heardSpeech_ = false;
    finishing_ = false;
    lastSpeechMs_ = 0;
    lastLevelEmitMs_ = -100;
    clock_.start();
    device_ = source_->start();
    if (!device_ || source_->error() != QAudio::NoError) {
        if (source_) {
            source_->stop();
            source_.release()->deleteLater();
        }
        converter_.reset();
        device_ = nullptr;
        emit failed(tr("The microphone could not be opened."));
        return;
    }
    connect(device_, &QIODevice::readyRead, this, &Recorder::readMore);
}

void Recorder::stop() {
    finish(true);
}

void Recorder::discard() {
    finish(false);
}

void Recorder::setStopOnSilence(bool stop) {
    stopOnSilence_ = stop;
}

void Recorder::readMore() {
    if (!device_ || !converter_ || finishing_) return;
    const QByteArray raw = device_->readAll();
    if (raw.isEmpty()) return;
    const QByteArray chunk = converter_->convert(raw);
    if (chunk.isEmpty()) return;
    pcm_.append(chunk);
    const qint64 elapsed = clock_.elapsed();
    const double rms = rmsOf(chunk);
    // Throttle UI meter updates to ~20 Hz so mobile software rendering stays smooth.
    if (elapsed - lastLevelEmitMs_ >= 50) {
        lastLevelEmitMs_ = elapsed;
        emit level(std::min(1.0, rms * 6.0));
    }
    if (rms > kSpeechRms) {
        heardSpeech_ = true;
        lastSpeechMs_ = elapsed;
    }
    if (pcm_.size() >= kMaxBytes) {
        pcm_.truncate(kMaxBytes);
        scheduleFinish(true);
        return;
    }
    if (!stopOnSilence_) return;
    if (heardSpeech_ && elapsed - lastSpeechMs_ > kSilenceMs) {
        scheduleFinish(true);
    } else if (!heardSpeech_ && elapsed > kNoSpeechMs) {
        scheduleFinish(false);
    }
}

void Recorder::scheduleFinish(bool keep) {
    if (finishing_ || !source_) return;
    finishing_ = true;
    if (device_) disconnect(device_, nullptr, this, nullptr);
    // Defer stopping/destroying QAudioSource until readyRead returns (prevents SIGSEGV on Android AAudio/OpenSLES).
    QPointer<Recorder> self(this);
    QTimer::singleShot(0, this, [self, keep] {
        if (self) self->finish(keep);
    });
}

void Recorder::finish(bool keep) {
    if (!source_) {
        finishing_ = false;
        return;
    }
    finishing_ = true;
    // Drain & disconnect BEFORE stopping QAudioSource: Android invalidates the internal QIODevice inside stop().
    if (device_) {
        disconnect(device_, nullptr, this, nullptr);
        if (keep && converter_ && pcm_.size() < kMaxBytes) {
            const QByteArray tail = device_->readAll();
            if (!tail.isEmpty()) pcm_.append(converter_->convert(tail));
        }
        device_ = nullptr;
    }
    std::unique_ptr<QAudioSource> oldSource = std::move(source_);
    converter_.reset();
    oldSource->disconnect(this);
    oldSource->stop();
    oldSource.release()->deleteLater();

    QByteArray pcm;
    pcm.swap(pcm_);
    finishing_ = false;
    if (pcm.size() > kMaxBytes) pcm.truncate(kMaxBytes);
    const bool speech = pcm.size() >= kMinMs * AudioConverter::kOutputRate * 2 / 1000;
    emit level(0.0);
    if (keep && speech) emit recorded(pcm);
    emit stopped();
}

} // namespace nexa
