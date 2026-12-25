#include "voice/tts/TtsFileRenderer.h"

#include "voice/Wav.h"
#include "voice/tts/SentenceChunker.h"
#include "voice/tts/SynthesizedSpeech.h"

using namespace Qt::StringLiterals;

namespace nexa {

TtsFileRenderer::TtsFileRenderer(std::vector<std::unique_ptr<ISpeechSynthesizer>> chain, QObject *parent)
    : QObject(parent), chain_(std::move(chain)) {}

TtsFileRenderer::~TtsFileRenderer() {
    cancel();
}

QString TtsFileRenderer::speakable(const QString &markdown, qsizetype maxCharacters) {
    SentenceChunker chunker(/*eagerFirstClause=*/false);
    QStringList sentences = chunker.feed(markdown);
    sentences += chunker.finish();
    QString text;
    for (const QString &sentence : std::as_const(sentences)) {
        const QString words = sentence.simplified();
        if (words.isEmpty()) continue;
        if (!text.isEmpty() && text.size() + 1 + words.size() > maxCharacters) break;
        if (!text.isEmpty()) text += u' ';
        text += words;
    }
    // One sentence longer than everything allowed: cut it at a word.
    if (text.size() > maxCharacters) {
        text.truncate(maxCharacters);
        if (const qsizetype space = text.lastIndexOf(u' '); space > maxCharacters / 2) text.truncate(space);
        text += u'…';
    }
    return text;
}

void TtsFileRenderer::setUrduSynthesizer(std::unique_ptr<ISpeechSynthesizer> synth) {
    if (urduSynth_) urduSynth_->cancel();
    urduSynth_ = std::move(synth);
}

void TtsFileRenderer::render(const QString &text, Done done) {
    const QString words = speakable(text);
    if (words.isEmpty()) {
        done(Error{ErrorCode::InvalidArgument, u"There is nothing in the reply to read out."_s});
        return;
    }
    if (chain_.empty() && !urduSynth_) {
        done(Error{ErrorCode::NotSupported, u"No voice is set up (Settings → Voice)."_s});
        return;
    }
    if (urduSynth_ && SynthesizedSpeech::isUrduText(words)
        && !SynthesizedSpeech::isSynthesizerCoolingDown(urduSynth_->name())) {
        const QString synthName = urduSynth_->name();
        urduSynth_->synthesize(words, [this, synthName, words, done = std::move(done)](Result<PcmAudio> clip) mutable {
            if (clip) {
                SynthesizedSpeech::noteSynthesizerSuccess(synthName);
                done(wav::encode(clip.value()));
                return;
            }
            if (clip.error().code == ErrorCode::Cancelled || chain_.empty()) {
                done(clip.error());
                return;
            }
            SynthesizedSpeech::noteSynthesizerFailure(synthName, clip.error());
            size_t startLink = 0;
            while (startLink + 1 < chain_.size()
                   && SynthesizedSpeech::isSynthesizerCoolingDown(chain_[startLink]->name())) {
                ++startLink;
            }
            tryLink(startLink, words, std::move(done), {u"%1: %2"_s.arg(synthName, clip.error().message)});
        });
        return;
    }
    size_t startLink = 0;
    while (startLink + 1 < chain_.size()
           && SynthesizedSpeech::isSynthesizerCoolingDown(chain_[startLink]->name())) {
        ++startLink;
    }
    tryLink(startLink, words, std::move(done), {});
}

void TtsFileRenderer::tryLink(size_t link, const QString &text, Done done, QStringList problems) {
    if (link >= chain_.size()) {
        done(Error{ErrorCode::Unknown, problems.join(u"; "_s)});
        return;
    }
    ISpeechSynthesizer *synthesizer = chain_[link].get();
    const QString synthName = synthesizer->name();
    synthesizer->synthesize(text, [this, link, synthName, text, done, problems](Result<PcmAudio> clip) mutable {
        if (clip) {
            SynthesizedSpeech::noteSynthesizerSuccess(synthName);
            done(wav::encode(clip.value()));
            return;
        }
        if (clip.error().code == ErrorCode::Cancelled) {
            done(clip.error());
            return;
        }
        SynthesizedSpeech::noteSynthesizerFailure(synthName, clip.error());
        problems.append(u"%1: %2"_s.arg(synthName, clip.error().message));
        tryLink(link + 1, text, done, problems);
    });
}

void TtsFileRenderer::cancel() {
    for (const std::unique_ptr<ISpeechSynthesizer> &synthesizer : chain_) synthesizer->cancel();
    if (urduSynth_) urduSynth_->cancel();
}

} // namespace nexa
