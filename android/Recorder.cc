#include "Recorder.h"

#include "voice/capture/AudioConverter.h"

#include <QAudioDevice>
#include <QAudioFormat>
#include <QAudioSource>
#include <QIODevice>
#include <QMediaDevices>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr qsizetype kMaxBytes = Recorder::kMaxSeconds * AudioConverter::kOutputRate * 2;
constexpr qsizetype kStreamChunkBytes = AudioConverter::kOutputRate * 2 / 10; // 100 ms (3200 B) -> 10 WS frames/s
constexpr qint64 kLevelThrottleMs = 65;                                       // <= 15 Hz UI level updates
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
    destroying_ = true;
    finish(false, true);
}

void Recorder::start() {
    startInternal(false);
}

void Recorder::startStreaming() {
    startInternal(true);
}

void Recorder::startInternal(bool stream) {
    if (source_) return;
    emit micBusyChanged(true);
    const QAudioDevice input = QMediaDevices::defaultAudioInput();
    if (input.isNull()) {
        emit micBusyChanged(false);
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
    streamBuf_.clear();
    streaming_ = stream;
    stopOnSilence_ = false;
    heardSpeech_ = false;
    lastSpeechMs_ = 0;
    clock_.start();
    levelClock_.invalidate();
    device_ = source_->start();
    if (!device_ || source_->error() != QAudio::NoError) {
        source_.reset();
        converter_.reset();
        streaming_ = false;
        emit micBusyChanged(false);
        emit failed(tr("The microphone could not be opened."));
        return;
    }
    connect(device_, &QIODevice::readyRead, this, &Recorder::readMore);
}

void Recorder::stop() {
    finish(true, false);
}

void Recorder::discard() {
    finish(false, false);
}

void Recorder::setStopOnSilence(bool stop) {
    stopOnSilence_ = stop;
}

void Recorder::readMore() {
    if (!device_ || !source_) return;
    const QByteArray chunk = converter_->convert(device_->readAll());
    if (chunk.isEmpty()) return;
    const double rms = rmsOf(chunk);
    if (!levelClock_.isValid() || levelClock_.elapsed() >= kLevelThrottleMs) {
        levelClock_.restart();
        emit level(std::min(1.0, rms * 6));
    }
    if (streaming_) {
        streamBuf_.append(chunk);
        while (streamBuf_.size() >= kStreamChunkBytes) {
            const QByteArray packet = streamBuf_.left(kStreamChunkBytes);
            streamBuf_.remove(0, kStreamChunkBytes);
            emit audioChunk(packet);
        }
        return;
    }
    pcm_.append(chunk);
    if (rms > kSpeechRms) {
        heardSpeech_ = true;
        lastSpeechMs_ = clock_.elapsed();
    }
    if (pcm_.size() >= kMaxBytes) {
        pcm_.truncate(kMaxBytes);
        finish(true, false);
        return;
    }
    if (!stopOnSilence_) return;
    if (heardSpeech_ && clock_.elapsed() - lastSpeechMs_ > kSilenceMs) {
        finish(true, false);
    } else if (!heardSpeech_ && clock_.elapsed() > kNoSpeechMs) {
        finish(false, false);
    }
}

void Recorder::finish(bool keep, bool immediate) {
    if (!source_) return;
    const bool wasStreaming = streaming_;
    streaming_ = false;
    std::unique_ptr<QAudioSource> oldSource = std::move(source_);
    std::unique_ptr<AudioConverter> oldConv = std::move(converter_);
    QIODevice *oldDevice = std::exchange(device_, nullptr);
    if (oldDevice) {
        disconnect(oldDevice, nullptr, this, nullptr);
        if (!wasStreaming && oldConv) pcm_.append(oldConv->convert(oldDevice->readAll()));
    }
    oldSource->stop();
    if (!immediate && !destroying_) {
        // Never destroy QAudioSource synchronously while QIODevice::readyRead is unwinding on Android.
        oldSource.release()->deleteLater();
    }
    streamBuf_.clear();
    QByteArray pcm;
    pcm.swap(pcm_);
    if (pcm.size() > kMaxBytes) pcm.truncate(kMaxBytes);
    const bool speech = !wasStreaming && pcm.size() >= kMinMs * AudioConverter::kOutputRate * 2 / 1000;
    emit level(0.0);
    emit micBusyChanged(false);
    if (keep && speech) emit recorded(pcm);
    emit stopped();
}

} // namespace nexa
