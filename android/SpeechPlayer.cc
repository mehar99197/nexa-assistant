#include "SpeechPlayer.h"

#include "voice/Wav.h"

#include <QAudioDevice>
#include <QAudioFormat>
#include <QAudioSink>
#include <QMediaDevices>
#include <QMetaObject>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <cstring>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

QByteArray adaptWavPcm(const PcmAudio &src, const QAudioFormat &dstFmt) {
    const int srcRate = std::max(1, src.sampleRate);
    const int srcCh = std::max(1, src.channels);
    const int dstRate = std::max(1, dstFmt.sampleRate());
    const int dstCh = std::max(1, dstFmt.channelCount());
    const bool dstFloat = (dstFmt.sampleFormat() == QAudioFormat::Float);
    if (srcRate == dstRate && srcCh == dstCh && !dstFloat) return src.samples;

    const qsizetype inFrames = src.samples.size() / (qsizetype(2) * srcCh);
    if (inFrames <= 0) return {};

    const double ratio = double(dstRate) / double(srcRate);
    const qsizetype outFrames = std::max<qsizetype>(1, qsizetype(std::llround(double(inFrames) * ratio)));
    QByteArray out(outFrames * dstCh * (dstFloat ? 4 : 2), Qt::Uninitialized);
    const char *raw = src.samples.constData();
    char *dst = out.data();

    const auto sampleAt = [&](qsizetype f, int ch) -> double {
        const qsizetype cf = std::clamp<qsizetype>(f, 0, inFrames - 1);
        const int cc = std::clamp(ch, 0, srcCh - 1);
        qint16 s = 0;
        std::memcpy(&s, raw + (cf * srcCh + cc) * 2, sizeof(s));
        return double(qFromLittleEndian(s)) / 32768.0;
    };

    for (qsizetype i = 0; i < outFrames; ++i) {
        const double pos = double(i) / ratio;
        const qsizetype f0 = qsizetype(pos);
        const qsizetype f1 = std::min(inFrames - 1, f0 + 1);
        const double frac = pos - double(f0);
        for (int c = 0; c < dstCh; ++c) {
            const int sc = (srcCh == 1) ? 0 : std::min(c, srcCh - 1);
            const double v = sampleAt(f0, sc) * (1.0 - frac) + sampleAt(f1, sc) * frac;
            if (dstFloat) {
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

} // namespace

SpeechPlayer::SpeechPlayer(QObject *parent) : QObject(parent) {}

SpeechPlayer::~SpeechPlayer() {
    destroying_ = true;
    stopInternal(true);
}

void SpeechPlayer::play(const QByteArray &wav) {
    stopInternal(false);
    Result<PcmAudio> audio = wav::decode(wav);
    if (!audio) {
        emit failed(audio.error().message);
        return;
    }
    QAudioFormat format;
    format.setSampleRate(audio.value().sampleRate);
    format.setChannelCount(audio.value().channels);
    format.setSampleFormat(QAudioFormat::Int16);
    const QAudioDevice output = QMediaDevices::defaultAudioOutput();
    if (output.isNull()) {
        emit failed(tr("This phone cannot play the reply."));
        return;
    }
    if (!output.isFormatSupported(format)) {
        QAudioFormat fallback = output.preferredFormat();
        QAudioFormat int16Fallback = fallback;
        int16Fallback.setSampleFormat(QAudioFormat::Int16);
        if (output.isFormatSupported(int16Fallback)) {
            format = int16Fallback;
        } else if (fallback.sampleFormat() == QAudioFormat::Float || fallback.sampleFormat() == QAudioFormat::Int16) {
            format = fallback;
        } else {
            emit failed(tr("This phone cannot play the reply."));
            return;
        }
    }
    buffer_.setData(adaptWavPcm(audio.value(), format));
    buffer_.open(QIODevice::ReadOnly);
    sink_ = std::make_unique<QAudioSink>(output, format);
    QAudioSink *rawSink = sink_.get();
    connect(rawSink, &QAudioSink::stateChanged, this, [this, rawSink](QAudio::State state) {
        if (sink_.get() != rawSink) return;
        if (state == QAudio::IdleState || state == QAudio::StoppedState) {
            // Defer stop out of QAudioSink::stateChanged so Android AAudio/JNI never unwinds into a freed sink.
            QMetaObject::invokeMethod(this, [this, rawSink] {
                if (sink_.get() == rawSink) stopInternal(false);
            }, Qt::QueuedConnection);
        }
    });
    sink_->start(&buffer_);
    emit started();
}

void SpeechPlayer::stop() {
    stopInternal(false);
}

void SpeechPlayer::stopInternal(bool immediate) {
    if (!sink_) return;
    std::unique_ptr<QAudioSink> sink = std::move(sink_);
    sink->disconnect(this);
    sink->stop();
    if (!immediate && !destroying_) {
        sink.release()->deleteLater();
    }
    buffer_.close();
    emit finished();
}

} // namespace nexa
