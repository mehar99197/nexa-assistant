#include "SpeechPlayer.h"

#include "voice/Wav.h"

#include <QAudioDevice>
#include <QAudioFormat>
#include <QAudioSink>
#include <QMediaDevices>

#include <algorithm>
#include <cmath>
#include <cstring>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

// Converts decoded 16-bit signed PCM to `target` sample rate, channel count, and sample format so
// 22.05 kHz / 24 kHz TTS replies still play smoothly on Android outputs that require 44.1 / 48 kHz.
QByteArray adaptPcm16(const QByteArray &src, int srcRate, int srcChannels, const QAudioFormat &target) {
    if (srcRate <= 0 || srcChannels <= 0 || target.sampleRate() <= 0 || target.channelCount() <= 0) return {};
    const qsizetype srcFrames = src.size() / (2 * srcChannels);
    if (srcFrames <= 0) return {};
    const int dstRate = target.sampleRate();
    const int dstCh = target.channelCount();
    const qsizetype dstFrames = std::max<qsizetype>(1, qsizetype(std::llround(double(srcFrames) * dstRate / srcRate)));
    const double step = double(srcRate) / double(dstRate);

    const auto sampleAt = [&](qsizetype frame, int ch) -> float {
        const qsizetype f = std::clamp(frame, qsizetype(0), srcFrames - 1);
        const int sc = ch < srcChannels ? ch : 0;
        qint16 v = 0;
        std::memcpy(&v, src.constData() + (f * srcChannels + sc) * 2, sizeof(v));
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
        for (int ch = 0; ch < dstCh; ++ch) {
            const float s = sampleAt(f0, ch) * (1.0f - frac) + sampleAt(f1, ch) * frac;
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

SpeechPlayer::SpeechPlayer(QObject *parent) : QObject(parent) {}

SpeechPlayer::~SpeechPlayer() {
    if (sink_) {
        sink_->disconnect(this);
        sink_->stop();
        sink_.reset();
    }
    if (buffer_) {
        buffer_->close();
        buffer_.reset();
    }
}

void SpeechPlayer::play(const QByteArray &wav) {
    stop(false);
    Result<PcmAudio> audio = wav::decode(wav);
    if (!audio) {
        emit failed(audio.error().message);
        return;
    }
    const QAudioDevice output = QMediaDevices::defaultAudioOutput();
    if (output.isNull()) {
        emit failed(tr("This phone has no speaker Nexa can use."));
        return;
    }
    QAudioFormat format;
    format.setSampleRate(audio.value().sampleRate);
    format.setChannelCount(audio.value().channels);
    format.setSampleFormat(QAudioFormat::Int16);

    QByteArray samples = std::move(audio).value().samples;
    if (!output.isFormatSupported(format)) {
        QAudioFormat preferred = output.preferredFormat();
        if (preferred.sampleFormat() != QAudioFormat::Int16 && preferred.sampleFormat() != QAudioFormat::Float) {
            preferred.setSampleFormat(QAudioFormat::Int16);
        }
        if (!output.isFormatSupported(preferred)) {
            emit failed(tr("This phone cannot play the reply."));
            return;
        }
        samples = adaptPcm16(samples, format.sampleRate(), format.channelCount(), preferred);
        if (samples.isEmpty()) {
            emit failed(tr("This phone cannot play the reply."));
            return;
        }
        format = preferred;
    }

    buffer_ = std::make_unique<QBuffer>();
    buffer_->setData(std::move(samples));
    buffer_->open(QIODevice::ReadOnly);
    sink_ = std::make_unique<QAudioSink>(output, format);
    QAudioSink *rawSink = sink_.get();
    // QueuedConnection avoids destroying QAudioSink inside its own Android AAudio/OpenSLES callback.
    connect(rawSink, &QAudioSink::stateChanged, this, [this, rawSink](QAudio::State state) {
        if (sink_.get() != rawSink) return;
        if (state == QAudio::IdleState || state == QAudio::StoppedState) stop(true);
    }, Qt::QueuedConnection);
    sink_->start(buffer_.get());
    emit started();
}

void SpeechPlayer::stop(bool emitFinished) {
    if (!sink_) return;
    std::unique_ptr<QAudioSink> sink = std::move(sink_);
    std::unique_ptr<QBuffer> buf = std::move(buffer_);
    sink->disconnect(this);
    sink->stop();
    sink.release()->deleteLater();
    if (buf) {
        buf->close();
        buf.release()->deleteLater();
    }
    if (emitFinished) emit finished();
}

} // namespace nexa
