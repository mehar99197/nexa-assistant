#include "voice/tts/SynthesizedSpeech.h"

#include "core/Logging.h"

#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QStringList>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr int kLookahead = 2;               // sentences synthesised ahead of playback
constexpr int kSkipFailedMs = 60'000;
constexpr int kSkipServerOutageMs = 300'000; // 5 min cooldown on HTTP 5xx (502/503/504) cloud outages
constexpr int kMaxSkipBackoffMs = 600'000;   // 10 min cap

struct CooldownEntry {
    QDeadlineTimer until;
    int consecutiveFailures{0};
};

QMutex &cooldownMutex() {
    static QMutex m;
    return m;
}

QHash<QString, CooldownEntry> &cooldownMap() {
    static QHash<QString, CooldownEntry> map;
    return map;
}

bool isServerOutageError(const Error &error) {
    if (error.code == ErrorCode::ConnectionRefused || error.code == ErrorCode::Timeout || error.code == ErrorCode::Network) {
        return true;
    }
    if (error.code == ErrorCode::Http) {
        return error.message.contains(u"HTTP 5"_s) || error.message.contains(u"502"_s)
               || error.message.contains(u"503"_s) || error.message.contains(u"504"_s);
    }
    return false;
}

} // namespace

bool SynthesizedSpeech::isSynthesizerCoolingDown(const QString &name) {
    if (name.isEmpty()) return false;
    const QMutexLocker lock(&cooldownMutex());
    const auto it = cooldownMap().constFind(name);
    return it != cooldownMap().cend() && !it.value().until.hasExpired();
}

void SynthesizedSpeech::noteSynthesizerFailure(const QString &name, const Error &error) {
    if (name.isEmpty() || error.code == ErrorCode::Cancelled) return;
    const QMutexLocker lock(&cooldownMutex());
    CooldownEntry &entry = cooldownMap()[name];
    ++entry.consecutiveFailures;
    const int baseMs = isServerOutageError(error) ? kSkipServerOutageMs : kSkipFailedMs;
    const int factor = 1 << std::min(entry.consecutiveFailures - 1, 3);
    const int backoffMs = std::min(kMaxSkipBackoffMs, baseMs * factor);
    entry.until = QDeadlineTimer(backoffMs);
}

void SynthesizedSpeech::noteSynthesizerSuccess(const QString &name) {
    if (name.isEmpty()) return;
    const QMutexLocker lock(&cooldownMutex());
    cooldownMap().remove(name);
}

void SynthesizedSpeech::clearCooldownsForTesting() {
    const QMutexLocker lock(&cooldownMutex());
    cooldownMap().clear();
}

SynthesizedSpeech::SynthesizedSpeech(std::vector<std::unique_ptr<ISpeechSynthesizer>> chain, QObject *parent)
    : ITextToSpeech(parent), chain_(std::move(chain)), skipUntil_(chain_.size()), linkVerified_(chain_.size(), false) {
    connect(&player_, &PcmPlayer::started, this, [this] {
        if (speaking_) emit started();
    });
    connect(&player_, &PcmPlayer::finished, this, &SynthesizedSpeech::checkDone);
    connect(&player_, &PcmPlayer::failed, this, [this](const Error &error) {
        stop();
        emit failed(error);
    });
}

bool SynthesizedSpeech::isUrduText(const QString &text) {
    for (const QChar ch : text) {
        const ushort u = ch.unicode();
        const bool inArabicBlock = (u >= 0x0600 && u <= 0x06FF) || (u >= 0x0750 && u <= 0x077F)
                                   || (u >= 0x08A0 && u <= 0x08FF) || (u >= 0xFB50 && u <= 0xFDFF)
                                   || (u >= 0xFE70 && u <= 0xFEFF);
        if (inArabicBlock && ch.isLetter()) return true;
    }
    return false;
}

void SynthesizedSpeech::setUrduSynthesizer(std::unique_ptr<ISpeechSynthesizer> synth) {
    if (urduSynth_) urduSynth_->cancel();
    urduSynth_ = std::move(synth);
    urduSkipUntil_ = QDeadlineTimer{};
}

SynthesizedSpeech::~SynthesizedSpeech() {
    ++generation_;
    for (const auto &link : chain_) link->cancel();
    if (urduSynth_) urduSynth_->cancel();
}

QString SynthesizedSpeech::name() const {
    QStringList names;
    for (const auto &link : chain_) names.append(link->name());
    QString joined = names.join(u" → "_s);
    if (urduSynth_) {
        if (!joined.isEmpty()) joined += u" + "_s;
        joined += urduSynth_->name();
    }
    return joined;
}

void SynthesizedSpeech::warmUp() {
    if (!chain_.empty()) chain_[firstUsableLink(0)]->warmUp();     // only the voice that will speak
}

void SynthesizedSpeech::speak(const QString &text) {
    if ((chain_.empty() && !urduSynth_) || text.trimmed().isEmpty()) return;
    sentences_.push_back(Sentence{.id = ++nextId_, .text = text});
    speaking_ = true;
    requestAhead();
}

void SynthesizedSpeech::stop() {
    ++generation_;
    sentences_.clear();
    speaking_ = false;
    for (const auto &link : chain_) link->cancel();
    if (urduSynth_) urduSynth_->cancel();
    player_.stop();
}

bool SynthesizedSpeech::shouldUseUrdu(const QString &text) const {
    return urduSynth_ && isUrduText(text) && urduSkipUntil_.hasExpired()
           && !isSynthesizerCoolingDown(urduSynth_->name());
}

void SynthesizedSpeech::requestAhead() {
    if (chain_.empty() && !urduSynth_) return;
    const size_t primaryLink = chain_.empty() ? 0 : firstUsableLink(0);
    // Until the chosen primary link succeeds once, probe with lookahead = 1 so a dead cloud TTS
    // server fails once and immediately shifts all remaining queued sentences to local Piper.
    const int maxLookahead = (chain_.size() > 1 && primaryLink == 0 && !linkVerified_[0]) ? 1 : kLookahead;

    // Mark first, request after: a synthesizer may answer synchronously and re-enter here.
    std::vector<std::pair<quint64, bool>> due;
    int ahead = 0;
    for (Sentence &sentence : sentences_) {
        if (ahead++ >= maxLookahead) break;
        if (sentence.requested) continue;
        sentence.requested = true;
        due.emplace_back(sentence.id, shouldUseUrdu(sentence.text));
    }
    for (const auto &[id, useUrdu] : due) {
        if (useUrdu) {
            requestUrdu(id);
        } else if (!chain_.empty()) {
            request(id, primaryLink);
        } else {
            requestUrdu(id);
        }
    }
}

void SynthesizedSpeech::request(quint64 id, size_t link) {
    if (link >= chain_.size()) return;
    const auto found = std::find_if(sentences_.begin(), sentences_.end(),
                                    [id](const Sentence &sentence) { return sentence.id == id; });
    if (found == sentences_.end()) return;
    const quint64 generation = generation_;
    const QString text = found->text;  // the sentence may be gone when a synthesizer answers at once
    chain_[link]->synthesize(text, [this, id, link, generation](Result<PcmAudio> clip) {
        if (generation == generation_) deliver(id, link, std::move(clip));
    });
}

void SynthesizedSpeech::requestUrdu(quint64 id) {
    if (!urduSynth_) return;
    const auto found = std::find_if(sentences_.begin(), sentences_.end(),
                                    [id](const Sentence &sentence) { return sentence.id == id; });
    if (found == sentences_.end()) return;
    const quint64 generation = generation_;
    const QString text = found->text;
    urduSynth_->synthesize(text, [this, id, generation](Result<PcmAudio> clip) {
        if (generation == generation_) deliverUrdu(id, std::move(clip));
    });
}

void SynthesizedSpeech::deliverUrdu(quint64 id, Result<PcmAudio> clip) {
    const auto found = std::find_if(sentences_.begin(), sentences_.end(),
                                    [id](const Sentence &sentence) { return sentence.id == id; });
    if (found == sentences_.end()) return;

    if (!clip && clip.error().code != ErrorCode::Cancelled) {
        const int skipMs = isServerOutageError(clip.error()) ? kSkipServerOutageMs : kSkipFailedMs;
        urduSkipUntil_ = QDeadlineTimer(skipMs);
        noteSynthesizerFailure(urduSynth_->name(), clip.error());
        if (!chain_.empty()) {
            const size_t fallback = firstUsableLink(0);
            qCInfo(lcVoice) << urduSynth_->name() << "failed (" << clip.error().message << ") — falling back to"
                            << chain_[fallback]->name();
            request(id, fallback);
            return;
        }
        emit failed(clip.error());
    } else if (clip) {
        noteSynthesizerSuccess(urduSynth_->name());
    }
    found->clip = std::move(clip);
    playReady();
}

void SynthesizedSpeech::deliver(quint64 id, size_t link, Result<PcmAudio> clip) {
    const auto found = std::find_if(sentences_.begin(), sentences_.end(),
                                    [id](const Sentence &sentence) { return sentence.id == id; });
    if (found == sentences_.end()) return;

    if (!clip && clip.error().code != ErrorCode::Cancelled) {
        linkVerified_[link] = false;
        const int skipMs = isServerOutageError(clip.error()) ? kSkipServerOutageMs : kSkipFailedMs;
        skipUntil_[link] = QDeadlineTimer(skipMs);
        noteSynthesizerFailure(chain_[link]->name(), clip.error());
        const size_t next = link + 1 < chain_.size() ? firstUsableLink(link + 1) : chain_.size();
        if (next < chain_.size()) {
            qCInfo(lcVoice) << chain_[link]->name() << "failed (" << clip.error().message << ") — using"
                            << chain_[next]->name();
            request(id, next);
            return;
        }
        emit failed(clip.error());
    } else if (clip) {
        linkVerified_[link] = true;
        noteSynthesizerSuccess(chain_[link]->name());
    }
    found->clip = std::move(clip);
    playReady();
}

void SynthesizedSpeech::playReady() {
    while (!sentences_.empty() && sentences_.front().clip) {
        Result<PcmAudio> clip = std::move(*sentences_.front().clip);
        sentences_.pop_front();
        if (clip) player_.enqueue(std::move(clip).value());
    }
    requestAhead();
    checkDone();
}

void SynthesizedSpeech::checkDone() {
    if (!speaking_ || !sentences_.empty() || player_.isPlaying()) return;
    speaking_ = false;
    emit finished();
}

size_t SynthesizedSpeech::firstUsableLink(size_t from) const {
    for (size_t link = from; link < chain_.size(); ++link) {
        if (skipUntil_[link].hasExpired() && !isSynthesizerCoolingDown(chain_[link]->name())) return link;
    }
    // Every remaining link failed recently: try the last (local fallback) link first if available, else `from`.
    return std::min(from, chain_.size() - 1);
}

} // namespace nexa
