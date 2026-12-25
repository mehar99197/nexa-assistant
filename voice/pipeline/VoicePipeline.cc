#include "voice/pipeline/VoicePipeline.h"

#include "core/Logging.h"
#include "voice/capture/EnergyVad.h"
#include "voice/capture/IAudioInput.h"
#include "voice/listen/EnergyVoiceDetector.h"
#include "voice/listen/ISpeakerGate.h"
#include "voice/listen/ListeningFront.h"
#include "voice/pipeline/WakeWordDetector.h"
#include "voice/stt/ISpeechRecognizer.h"
#include "voice/stt/Transcript.h"
#include "voice/tts/ITextToSpeech.h"
#include "voice/wake/WakePhrases.h"

#include <QRegularExpression>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr int kNoSpeechTimeoutMs = 8'000;       // toggle mode: give up when nothing is said
constexpr int kMaxListenMs = 60'000;
constexpr int kTapMs = 350;                     // pressed shorter than this: a tap, not a hold
constexpr qsizetype kMinUtteranceBytes = 16'000 * 2 * 3 / 10;     // 300 ms
constexpr int kWakePauseMs = 700;               // between sentences checked for the name
constexpr int kWakeUtteranceMs = 8'000;         // longer room speech is checked in pieces
constexpr int kWakeRequestMaxMs = 15'000;       // a request after the name: a TV can keep the room from going quiet
constexpr int kCutBeforeWordMs = 200;           // the request starts this long before the name's first word
constexpr qint64 kCutBeforePhrase = 16'000 * 3 / 10;    // …and 0.3 s before the spotter's phrase
constexpr qint64 kBareNameWindow = 16'000 / 2;  // the bare name must open what is being said: within 0.5 s of it
constexpr int kSelfGuardMs = 3'000;             // after Nexa said its own name
constexpr qint64 kLiveEchoGuardSamples = 16'000 * 650 / 1000;       // 650 ms post-TTS reverb guard at 16 kHz
constexpr qsizetype kMinLiveUtteranceBytes = 16'000 * 2 * 24 / 100; // 240 ms minimum speech in Live Mode (allows "stop"/"yes"/"haan" while dropping clicks)
constexpr int kLiveEndPauseCapMs = 550;                             // snappy end-of-utterance detection in Live Mode (saves ~850 ms vs 1.4 s default)
constexpr double kMinLiveLevelDb = -42.0;       // drop faint room clicks / speaker bleed in Live Mode
constexpr int kFollowUpDelayMs = 150;           // the follow-up window opens this long after the speech
constexpr double kFollowUpQuieterDb = 8.0;      // a follow-up quieter than the request by more is someone else
constexpr double kFollowUpQuestionQuieterDb = 12.0; // softer affirmative/short answers ("yes", "haan") after a direct question
constexpr int kQuestionFollowUpPauseCapMs = 1'000;  // snappier end-of-speech pause when answering a direct question

bool endsWithQuestionMark(QStringView text) {
    qsizetype i = text.size();
    while (i > 0 && (text[i - 1].isSpace() || QStringView(u"\"'”’)]}*_`»").contains(text[i - 1]))) {
        --i;
    }
    if (i <= 0) return false;
    const QChar last = text[i - 1];
    return last == u'?' || last == u'\u061F' || last == u'\uFF1F';
}

EnergyVad::Settings vadSettings() {
    EnergyVad::Settings settings;
    settings.hangoverMs = 900;      // a pause this long ends an utterance
    return settings;
}

} // namespace

VoicePipeline::VoicePipeline(IAudioInput *input, QObject *parent)
    : QObject(parent), input_(input) {
    ListeningFront::Parts parts;
    parts.detector = std::make_unique<EnergyVoiceDetector>();
    setListeningFront(std::make_unique<ListeningFront>(std::move(parts), ListeningFront::Threading::Inline));
    connect(input_, &IAudioInput::audio, this, &VoicePipeline::onAudio);
    connect(input_, &IAudioInput::failed, this, [this](const Error &error) {
        emit notice(error.message, true);
        // What was heard so far is cut off: no utterance of it may end later.
        resetHearing();
        capturing_ = false;
        conversing_ = false;        // reopening a failed microphone every moment helps nobody
        if (state_ == VoiceState::Listening) {
            recording_.clear();
            setState(VoiceState::Idle);
        }
    });

    listenTimer_.setInterval(250);
    connect(&listenTimer_, &QTimer::timeout, this, [this] {
        if (state_ != VoiceState::Listening) {
            listenTimer_.stop();
            return;
        }
        const qint64 elapsed = listenClock_.elapsed();
        if (capturing_) {
            if (elapsed >= kWakeRequestMaxMs) finishCapture(ring_.end());
            return;
        }
        const bool silent = !hold_ && !fromVad_ && !heardSpeech_ && elapsed >= kNoSpeechTimeoutMs;
        if (elapsed >= kMaxListenMs || silent) finishListening();
    });
    followUpOpener_.setSingleShot(true);
    followUpOpener_.setInterval(kFollowUpDelayMs);
    connect(&followUpOpener_, &QTimer::timeout, this, &VoicePipeline::openFollowUp);
    followUpWindow_.setSingleShot(true);
    connect(&followUpWindow_, &QTimer::timeout, this, [this] {
        if (followUp_ && !followUpCounting_) closeFollowUp();      // speech begun in time is heard to its end
    });
    commandTimer_.setSingleShot(true);
    connect(&commandTimer_, &QTimer::timeout, this, [this] {
        awaitingCommand_ = false;
        if (state_ == VoiceState::Listening && fromVad_) {
            fromVad_ = false;
            setState(VoiceState::Idle);
        }
    });
}

VoicePipeline::~VoicePipeline() {
    // Callbacks the backends deliver while shutting down are dropped by the generation check.
    ++generation_;
    speech_.reset();
    recognizer_.reset();
    wakeRecognizer_.reset();
    input_->disconnect(this);
    input_->stop();
}

void VoicePipeline::setRecognizer(std::unique_ptr<ISpeechRecognizer> recognizer) {
    ++generation_;
    if (recognizer_) recognizer_->cancel();
    recognizer_ = std::move(recognizer);
    if (state_ == VoiceState::Transcribing) setState(VoiceState::Idle);
}

void VoicePipeline::setWakeRecognizer(std::unique_ptr<ISpeechRecognizer> recognizer) {
    ++generation_;
    if (wakeRecognizer_) wakeRecognizer_->cancel();
    wakeBusy_ = false;
    awaitingCommand_ = false;
    wakeRecognizer_ = recognizer && recognizer->isLocal() ? std::move(recognizer) : nullptr;
    if (wakeWordActive() && wakeRecognizer_) wakeRecognizer_->warmUp();
    updateMicrophone();
}

void VoicePipeline::setListeningFront(std::unique_ptr<ListeningFront> front) {
    if (!front) return;
    front_ = std::move(front);      // the old front goes, with whatever it had not reported yet
    connect(front_.get(), &ListeningFront::speechStarted, this, &VoicePipeline::onSpeechStarted);
    connect(front_.get(), &ListeningFront::speechEnded, this, &VoicePipeline::onSpeechEnded);
    connect(front_.get(), &ListeningFront::wakeHeard, this, &VoicePipeline::onWakeHeard);
    applyPauses();
    ring_.reset();                  // the ring and the front count positions from the same sample
    lastSpeechStart_ = -1;
    capturing_ = false;
    updateMicrophone();             // a front with a spotter can switch the wake word on by itself
}

void VoicePipeline::setTextToSpeech(std::unique_ptr<ITextToSpeech> speech) {
    if (speech_) speech_->stop();
    speech_ = std::move(speech);
    if (state_ == VoiceState::Speaking) setState(VoiceState::Idle);
    if (!speech_) return;
    connect(speech_.get(), &ITextToSpeech::finished, this, &VoicePipeline::onSpeechFinished);
    connect(speech_.get(), &ITextToSpeech::failed, this, [this](const Error &error) {
        emit notice(tr("Speech output failed: %1").arg(error.message), true);
        if (!speech_->isSpeaking()) onSpeechFinished();
    });
}

void VoicePipeline::setSettings(Settings settings) {
    settings_ = settings;
    wake_ = WakeWordDetector(settings_.wakeName);
    applyPauses();
    awaitingCommand_ = false;
    if (!settings_.conversation) conversing_ = false;
    if (wakeWordActive() && wakeRecognizer_) wakeRecognizer_->warmUp();
    updateMicrophone();
    emit settingsChanged();
}

void VoicePipeline::setLiveHandsFree(bool active) {
    if (liveHandsFree_ == active) return;
    liveHandsFree_ = active;
    liveMuteUntilSample_ = (liveHandsFree_ && state_ == VoiceState::Speaking) ? ring_.end() + kLiveEchoGuardSamples : 0;
    if (!liveHandsFree_) {
        pendingLiveUtterance_.clear();
        followUpOpener_.stop();
        if (followUp_) closeFollowUp();
    }
    applyPauses();
    updateMicrophone();
}

void VoicePipeline::setLiveLowLatency(bool enabled) {
    if (liveLowLatency_ == enabled) return;
    liveLowLatency_ = enabled;
    applyPauses();
}

void VoicePipeline::setSuspended(bool suspended) {
    if (suspended_ == suspended) return;
    suspended_ = suspended;
    if (suspended_) {
        pendingLiveUtterance_.clear();
        followUpOpener_.stop();
        if (followUp_) closeFollowUp();
    }
    updateMicrophone();
}

bool VoicePipeline::wakeWordActive() const {
    // Either net hears the name on this machine: the spotter alone is enough (no local recogniser loaded — the
    // request itself may then go to a cloud recogniser, which confirms the name).
    if (!settings_.wakeWord) return false;
    return (wakeRecognizer_ && wakeRecognizer_->isLocal()) || (front_ && front_->hasSpotter());
}

QString VoicePipeline::recognizerName() const {
    return recognizer_ ? recognizer_->name() : QString();
}

QString VoicePipeline::speechName() const {
    return speech_ ? speech_->name() : QString();
}

VoicePipeline::SpeakMode VoicePipeline::speakModeFromString(const QString &mode) {
    if (mode == u"always"_s) return SpeakMode::Always;
    if (mode == u"never"_s) return SpeakMode::Never;
    return SpeakMode::VoiceRequests;
}

VoicePipeline::BargeIn VoicePipeline::bargeInFromString(const QString &mode) {
    if (mode == u"speech"_s) return BargeIn::Speech;
    if (mode == u"off"_s) return BargeIn::Off;
    return BargeIn::Name;
}

QString VoicePipeline::requestPrompt(const QString &wakeName) {
    // Keep the STT hint strictly free of executable command sentences so Whisper never hallucinates
    // phantom commands (like "Ammi ko call karo") on faint room noise or silence.
    const QString name = wakeName.trimmed();
    return name.isEmpty() ? QString() : u"Hey %1."_s.arg(name);
}

void VoicePipeline::measureLevels(int ms, std::function<void(MicrophoneCheck::Stats)> done) {
    recordFor(ms, [done = std::move(done)](const QByteArray &pcm) { done(MicrophoneCheck::measure(pcm)); });
}

void VoicePipeline::recordFor(int ms, std::function<void(QByteArray pcm16k)> done) {
    measuring_ = true;
    measured_.clear();
    updateMicrophone();
    QTimer::singleShot(ms, this, [this, done = std::move(done)] {
        measuring_ = false;
        QByteArray pcm = std::exchange(measured_, {});
        updateMicrophone();
        done(std::move(pcm));
    });
}

void VoicePipeline::toggleListening() {
    if (state_ != VoiceState::Listening) {
        startListening(false);
    } else if (fromVad_) {
        cancel();
    } else {
        stopListening();
    }
}

int VoicePipeline::effectiveFollowUpMs() const {
    return replyAskedQuestion_ ? (settings_.followUpMs + settings_.followUpMs / 2) : settings_.followUpMs;
}

void VoicePipeline::startListening(bool hold) {
    ownerHeard_ = false;            // a key press: nobody asks whose voice it is
    fromRecording_ = false;
    suppressNextFollowUp_ = false;
    transcribingFollowUp_ = false;
    if (!recognizer_) {
        emit notice(tr("Speech recognition is not set up — see Settings → Voice."), true);
        return;
    }
    if (state_ == VoiceState::Listening && !fromVad_) {
        hold_ = hold_ || hold;
        return;
    }
    ++generation_;
    recognizer_->cancel();          // a transcription in progress is replaced
    recognizer_->warmUp();          // load a local model while the user speaks
    if (speech_) {
        speech_->stop();            // pressing the key cuts the speech
        speech_->warmUp();          // and the voice gets ready for the reply
    }
    chunker_.reset();
    speakReply_ = false;
    awaitingCommand_ = false;
    commandTimer_.stop();
    recording_.clear();
    hold_ = hold;
    fromVad_ = false;
    capturing_ = false;             // the key wins over a request the name had started
    followUp_ = false;              // …and over the follow-up window
    followUpOpener_.stop();
    followUpWindow_.stop();
    resetHearing();
    heardSpeech_ = false;
    listenClock_.restart();
    setState(VoiceState::Listening);
    if (state_ != VoiceState::Listening) return;    // the microphone could not be opened
    listenTimer_.start();
    if (replyActive_) emit interruptRequested();    // the new request replaces the running one
}

void VoicePipeline::releaseHold() {
    if (state_ != VoiceState::Listening || fromVad_) return;
    if (listenClock_.elapsed() < kTapMs) {
        hold_ = false;      // tapped, not held: hands-free
        return;
    }
    finishListening();
}

void VoicePipeline::stopListening() {
    if (state_ == VoiceState::Listening && !fromVad_) finishListening();
}

void VoicePipeline::cancel() {
    ++generation_;
    conversing_ = false;            // cancelling ends the conversation too
    listenTimer_.stop();
    commandTimer_.stop();
    recording_.clear();
    hold_ = false;
    fromVad_ = false;
    capturing_ = false;
    followUp_ = false;
    followUpOpener_.stop();
    followUpWindow_.stop();
    awaitingCommand_ = false;
    wakeBusy_ = false;
    replySaysName_ = false;
    replyAskedQuestion_ = false;
    questionFollowUpRetried_ = false;
    transcribingFollowUp_ = false;
    suppressNextFollowUp_ = false;
    pendingLiveUtterance_.clear();
    if (recognizer_) recognizer_->cancel();
    if (wakeRecognizer_) wakeRecognizer_->cancel();
    if (speech_) speech_->stop();
    if (liveHandsFree_ && state_ == VoiceState::Speaking) {
        liveMuteUntilSample_ = std::max(liveMuteUntilSample_, ring_.end() + kLiveEchoGuardSamples);
    }
    chunker_.reset();
    speakReply_ = false;
    setState(VoiceState::Idle);
}

void VoicePipeline::stopSpeaking() {
    if (speech_) speech_->stop();
    if (liveHandsFree_ && state_ == VoiceState::Speaking) {
        liveMuteUntilSample_ = std::max(liveMuteUntilSample_, ring_.end() + kLiveEchoGuardSamples);
    }
    chunker_.reset();
    speakReply_ = false;
    replySaysName_ = false;
    if (state_ == VoiceState::Speaking) setState(replyActive_ ? VoiceState::Thinking : VoiceState::Idle);
}

void VoicePipeline::endConversation() {
    conversing_ = false;
    suppressNextFollowUp_ = true;   // also suppresses follow-up after a closing acknowledgement ("Okay.")
    replyAskedQuestion_ = false;
    questionFollowUpRetried_ = false;
    transcribingFollowUp_ = false;
    followUpOpener_.stop();
    if (followUp_) closeFollowUp();
    if (std::exchange(awaitingCommand_, false) && state_ == VoiceState::Listening && fromVad_) {
        fromVad_ = false;
        setState(VoiceState::Idle);
    }
    commandTimer_.stop();
    replyFromVoice_ = false;    // the reply now running opens no follow-up when it ends
}

void VoicePipeline::speak(const QString &text) {
    if (!speech_) return;
    SentenceChunker chunker;
    QStringList sentences = chunker.feed(text);
    sentences += chunker.finish();
    for (const QString &sentence : sentences) say(sentence);
}

void VoicePipeline::submitRecording(const QByteArray &pcm16k) {
    cancel();
    ownerHeard_ = false;
    fromRecording_ = true;          // recorded elsewhere (the phone, a file): it opens no conversation here
    if (!recognizer_) {
        emit notice(tr("Speech recognition is not set up — see Settings → Voice."), true);
        return;
    }
    transcribe(pcm16k);
}

void VoicePipeline::onAudio(const QByteArray &pcm) {
    const double level = EnergyVad::rmsDb(reinterpret_cast<const qint16 *>(pcm.constData()), pcm.size() / 2);
    emit levelChanged(std::clamp((level + 60.0) / 50.0, 0.0, 1.0));
    micSamples_ += pcm.size() / 2;
    if (state_ == VoiceState::Listening || wakeWordActive()) {
        micCheck_.feed(pcm, micSamples_ / 16);
        if (const std::optional<QString> trouble = micCheck_.notice(micSamples_ / 16)) {
            emit microphoneOverloaded(*trouble);
        }
    }
    if (measuring_) measured_.append(pcm);
    ring_.append(pcm);
    if (liveHandsFree_ && state_ == VoiceState::Speaking) {
        liveMuteUntilSample_ = std::max(liveMuteUntilSample_, ring_.end() + kLiveEchoGuardSamples);
    }
    if (state_ == VoiceState::Listening && !fromVad_) recording_.append(pcm);
    front_->feed(pcm);      // speech and the name come back through onSpeechStarted/onSpeechEnded
}

void VoicePipeline::onSpeechStarted(qint64 start) {
    lastSpeechStart_ = start;
    heardSpeech_ = true;
    inSpeech_ = true;
    if (followUp_ && !followUpIgnoring_) followUpCounting_ = true;
    if (awaitingCommand_) commandTimer_.stop();     // the request has begun: it ends at the pause
    if (state_ != VoiceState::Speaking || settings_.bargeIn != BargeIn::Speech) return;
    // Talking over the reply: stop speaking and take what is said as the next request.
    if (speech_) speech_->stop();
    chunker_.reset();
    speakReply_ = false;
    liveMuteUntilSample_ = 0; // user intentionally barged in over speech — do not drop their words
    fromVad_ = true;
    hold_ = false;
    listenClock_.restart();
    setState(VoiceState::Listening);
    listenTimer_.start();
    if (replyActive_ && !liveHandsFree_) emit interruptRequested();
}

void VoicePipeline::onSpeechEnded(qint64 start, qint64 end) {
    inSpeech_ = false;
    if (capturing_) {
        finishCapture(end);                 // the request after the name ends at the owner's pause
        return;
    }
    if (followUp_) {
        if (std::exchange(followUpIgnoring_, false) || !std::exchange(followUpCounting_, false)) return;
        // Someone across the room — a TV — is quieter than the owner at the laptop.
        // Direct questions tolerate slightly softer replies ("yes", "haan").
        const double maxQuieterDb = replyAskedQuestion_ ? kFollowUpQuestionQuieterDb : kFollowUpQuieterDb;
        if (ring_.levelDb(start, end) < lastRequestLevelDb_ - maxQuieterDb) {
            if (!conversing_ && !followUpWindow_.isActive()) closeFollowUp();     // a conversation listens on
            return;
        }
        followUp_ = false;
        followUpWindow_.stop();
        fromVad_ = false;
        transcribingFollowUp_ = true;
        const QByteArray followUp = ring_.slice(start, end);
        setState(VoiceState::Transcribing);
        fromOwner(followUp, [this, followUp] { transcribeRequest(followUp, QString()); },
                  [this] {
                      transcribingFollowUp_ = false;
                      if (state_ == VoiceState::Transcribing || state_ == VoiceState::Listening) {
                          setState(VoiceState::Idle);
                      }
                  });     // said to Nexa, no name
        return;
    }
    if (state_ == VoiceState::Listening && !fromVad_) {
        if (!hold_) finishListening();      // toggle mode: the pause ends the request
        return;
    }
    const QByteArray utterance = ring_.slice(start, end);
    if (state_ == VoiceState::Listening && fromVad_) {
        if (awaitingCommand_) {
            // The request after the name alone: said to Nexa, so it goes to the request recogniser.
            awaitingCommand_ = false;
            commandTimer_.stop();
            fromVad_ = false;
            setState(VoiceState::Transcribing);
            fromOwner(utterance, [this, utterance] { transcribeRequest(utterance, QString()); });
        } else {
            // Talking over the reply (barge-in by speech): the owner's only.
            setState(VoiceState::Transcribing);
            fromOwner(utterance, [this, utterance] {
                setState(VoiceState::Listening);
                recording_ = utterance;
                finishListening();
            });
        }
        return;
    }
    // Live Mode hands-free listening: transcribe speech directly without requiring the wake word,
    // even while an agent task is running (for live mid-task steering/preemption), while staying
    // quiet during and right after Nexa's own speech playback so speaker reverb never triggers ghost turns.
    if (liveHandsFree_ && state_ != VoiceState::Listening && state_ != VoiceState::Speaking) {
        if (end <= liveMuteUntilSample_) return;
        const qint64 cleanStart = std::max(start, liveMuteUntilSample_);
        const QByteArray clean = cleanStart > start ? ring_.slice(cleanStart, end) : utterance;
        if (clean.size() >= kMinLiveUtteranceBytes && ring_.levelDb(cleanStart, end) >= kMinLiveLevelDb) {
            if (state_ == VoiceState::Transcribing) {
                // Keep latest utterance queued instead of silently dropping mid-STT speech (e.g. "ruko" / "stop").
                pendingLiveUtterance_ = clean;
                return;
            }
            fromOwner(clean, [this, clean] { transcribeRequest(clean, QString()); });
        }
        return;
    }
    // While Nexa speaks, what the microphone hears is mostly Nexa: the spotter listens for the name, the second net
    // waits for the quiet.
    if (wakeWordActive() && state_ != VoiceState::Listening && state_ != VoiceState::Transcribing
        && state_ != VoiceState::Speaking) {
        checkWakeWord(utterance);
    }
}

void VoicePipeline::onWakeHeard(const QString &label, qint64 phraseStart, qint64 heardAt) {
    const auto ignored = [&](const char *why) {
        qCDebug(lcVoice).nospace() << "spotter heard " << label << " at " << phraseStart / 16 << " ms: ignored, " << why;
    };
    if (!wakeWordActive() || state_ == VoiceState::Listening || state_ == VoiceState::Transcribing) {
        ignored("busy");
        return;
    }
    // In hands-free Live Mode, direct VAD already transcribes every utterance without a wake word.
    // Ignore wake-spotter hits unless Nexa is actively speaking (where saying the name cleanly cuts TTS).
    if (liveHandsFree_) {
        if (state_ != VoiceState::Speaking) {
            ignored("hands-free Live Mode active");
            return;
        }
        if (settings_.bargeIn == BargeIn::Off) {
            ignored("Nexa is speaking and its speech is not to be interrupted");
            return;
        }
        if (replySaysName_ || (selfGuard_.isValid() && selfGuard_.elapsed() < kSelfGuardMs)) {
            ignored("Nexa's own voice");
            return;
        }
        qCDebug(lcVoice).nospace() << "spotter barge-in during Live Mode TTS: silencing speech";
        if (speech_) speech_->stop();
        chunker_.reset();
        speakReply_ = false;
        liveMuteUntilSample_ = 0; // immediately accept the user's interrupting command
        setState(replyActive_ ? VoiceState::Thinking : VoiceState::Idle);
        return;
    }
    if (state_ == VoiceState::Speaking && settings_.bargeIn == BargeIn::Off) {
        ignored("Nexa is speaking and its speech is not to be interrupted");
        return;
    }
    // Nexa hearing itself say its name.
    if ((state_ == VoiceState::Speaking && replySaysName_) || (selfGuard_.isValid() && selfGuard_.elapsed() < kSelfGuardMs)) {
        ignored("Nexa's own voice");
        return;
    }
    // The bare name counts where it opens what is being said ("Nexa, …"), not inside a sentence ("I love Nexa").
    if (!WakePhrases::isGreeted(label) && (lastSpeechStart_ < 0 || std::abs(phraseStart - lastSpeechStart_) > kBareNameWindow)) {
        ignored("the bare name inside a sentence");
        return;
    }
    fromRecording_ = false;
    suppressNextFollowUp_ = false;
    transcribingFollowUp_ = false;
    qCDebug(lcVoice).nospace() << "spotter heard " << label << " at " << phraseStart / 16 << " ms (noticed at "
                               << heardAt / 16 << " ms): listening for the request";
    // The second net may be checking the same sentence: this hit is first.
    ++generation_;
    if (wakeRecognizer_) wakeRecognizer_->cancel();
    pendingUtterance_.clear();
    if (speech_) speech_->stop();
    chunker_.reset();
    speakReply_ = false;
    awaitingCommand_ = false;
    commandTimer_.stop();
    // The request: from just before the name — where the spotter is precise — to the pause after it. Nothing
    // said before the name goes with it.
    capturing_ = true;
    captureStart_ = std::max(ring_.begin(), phraseStart - kCutBeforePhrase);
    fromVad_ = true;
    hold_ = false;
    listenClock_.restart();
    setState(VoiceState::Listening);
    applyPauses();
    listenTimer_.start();
    // The reply is not interrupted yet: the words must confirm the name first (transcribeRequest).
}

void VoicePipeline::finishCapture(qint64 end) {
    capturing_ = false;
    fromVad_ = false;
    listenTimer_.stop();
    const QByteArray request = ring_.slice(captureStart_, end);
    setState(VoiceState::Transcribing);
    fromOwner(request, [this, request] { transcribeRequest(request, QString(), true); });
}

void VoicePipeline::fromOwner(const QByteArray &pcm, std::function<void()> then, std::function<void()> otherwise) {
    if (!gate_ || !gate_->active()) {
        then();
        return;
    }
    const quint64 generation = generation_;
    gate_->check(pcm, [this, generation, then = std::move(then), otherwise = std::move(otherwise)](bool owner, double score) {
        if (generation != generation_) {            // cancelled meanwhile: only what must be undone is
            if (otherwise) otherwise();
            return;
        }
        if (owner) {
            ownerHeard_ = true;
            then();
            return;
        }
        qCDebug(lcVoice) << "not the owner's voice, ignored; score" << score;
        emit strangerIgnored(score);
        if (!strangerNoticeClock_.isValid() || strangerNoticeClock_.elapsed() >= settings_.strangerNoticeCooldownMs) {
            strangerNoticeClock_.restart();
            emit notice(tr("I heard a request, but it did not sound like your enrolled voice. Enrol again in "
                           "Settings → Voice → My voice, or set “Listen to” to anyone."),
                        true);
        }
        if (otherwise) {
            otherwise();
        } else if (state_ == VoiceState::Transcribing || state_ == VoiceState::Listening) {
            setState(VoiceState::Idle);
        }
    });
}

void VoicePipeline::resetHearing() {
    ring_.reset();
    front_->reset();
    lastSpeechStart_ = -1;
    inSpeech_ = false;
    liveMuteUntilSample_ = 0;
}

void VoicePipeline::maybeOpenFollowUp() {
    if (state_ != VoiceState::Idle || liveHandsFree_) return;
    if (std::exchange(suppressNextFollowUp_, false)) return;
    if (conversing_ || (settings_.followUps && replyFromVoice_ && spokeReply_)) followUpOpener_.start();
}

void VoicePipeline::openFollowUp() {
    if (state_ != VoiceState::Idle || suppressNextFollowUp_) return;
    followUp_ = true;
    followUpCounting_ = false;
    fromVad_ = true;
    hold_ = false;
    listenClock_.restart();
    setState(VoiceState::Listening);        // opens the microphone if the wake word had not
    applyPauses();                          // apply snappier question follow-up pause if replyAskedQuestion_
    followUpIgnoring_ = inSpeech_;          // speech already going on is not a follow-up
    if (!conversing_) followUpWindow_.start(effectiveFollowUpMs());     // a conversation has no time limit
}

void VoicePipeline::closeFollowUp() {
    followUp_ = false;
    followUpCounting_ = false;
    followUpIgnoring_ = false;
    followUpWindow_.stop();
    fromVad_ = false;
    if (state_ == VoiceState::Listening) setState(VoiceState::Idle);
}

void VoicePipeline::finishListening() {
    if (state_ != VoiceState::Listening) return;
    listenTimer_.stop();
    const QByteArray audio = std::exchange(recording_, {});
    const bool heard = fromVad_ || EnergyVad::containsSpeech(audio, vadSettings());
    hold_ = false;
    fromVad_ = false;
    if (!heard || audio.size() < kMinUtteranceBytes) {
        setState(VoiceState::Idle);
        if (!micCheck_.silent()) emit notice(tr("I didn't hear anything."), false);
        return;
    }
    transcribe(EnergyVad::trimSilence(audio, vadSettings()));
}

void VoicePipeline::transcribe(const QByteArray &pcm) {
    transcribeRequest(pcm, QString());
}

void VoicePipeline::transcribeRequest(const QByteArray &pcm, const QString &fallback, bool needsName) {
    if (!recognizer_) {
        if (!fallback.isEmpty()) submit(fallback);
        return;
    }
    setState(VoiceState::Transcribing);
    lastRequestLevelDb_ = EnergyVad::rmsDb(reinterpret_cast<const qint16 *>(pcm.constData()), pcm.size() / 2);
    const quint64 generation = ++generation_;
    const QString sttPrompt = (liveHandsFree_ && !needsName) ? QString() : requestPrompt(settings_.wakeName);
    recognizer_->transcribe(pcm, sttPrompt, [this, generation, fallback, needsName](Result<QString> text) {
        if (generation != generation_) return;
        if (!text) {
            transcribingFollowUp_ = false;
            if (text.error().code != ErrorCode::Cancelled && !fallback.isEmpty()) {
                submit(fallback);       // the offline recogniser understood it already
                drainPendingLiveUtterance();
                return;
            }
            setState(VoiceState::Idle);
            if (text.error().code != ErrorCode::Cancelled) {
                emit notice(tr("Speech recognition failed: %1").arg(text.error().message), true);
            }
            drainPendingLiveUtterance();
            return;
        }
        const QString heard = cleanTranscript(text.value());
        // The spotter's hit, confirmed by the words: the name near the start ("Hey Nexa, …", "OK, Nexa …"), or at least
        // a greeting there when the recogniser spelled the name some other way. Otherwise it was not the name — a TV,
        // a word like it — and nothing is asked.
        if (needsName && !heard.isEmpty()) {
            const auto name = wake_.find(heard);
            static const QRegularExpression greeted(u"^\\W*(?:hey|hi|hello|ok|okay|yo)\\b"_s,
                                                    QRegularExpression::CaseInsensitiveOption);
            if (!(name && name->firstWord <= 2) && !greeted.match(heard).hasMatch()) {
                qCDebug(lcVoice) << "the spotter's hit was not the name; heard:" << heard;
                setState(VoiceState::Idle);
                drainPendingLiveUtterance();
                return;
            }
        }
        // Only the name ("Hey Nexa."): the request is still to come.
        if (const auto name = wake_.find(heard); name && name->firstWord == 0 && name->command.isEmpty()) {
            if (fallback.isEmpty()) {
                awaitRequest();
            } else {
                submit(fallback);
            }
            drainPendingLiveUtterance();
            return;
        }
        // "Hey Nexa, open Firefox": the name is not part of the request.
        const bool wasFollowUp = std::exchange(transcribingFollowUp_, false);
        const QString command = wake_.commandOf(heard);
        if (command.isEmpty()) {
            if (!fallback.isEmpty()) {
                submit(fallback);
                drainPendingLiveUtterance();
                return;
            }
            setState(VoiceState::Idle);
            emit notice(tr("I didn't catch that."), false);
            // If Nexa just asked a direct question and a brief cough/blank clip interrupted the follow-up,
            // reopen the follow-up window once so the user can still answer hands-free without the wake word.
            if (wasFollowUp && replyAskedQuestion_ && !questionFollowUpRetried_ && settings_.followUps && !conversing_) {
                questionFollowUpRetried_ = true;
                maybeOpenFollowUp();
            }
            drainPendingLiveUtterance();
            return;
        }
        submit(command);
        drainPendingLiveUtterance();
    });
}

void VoicePipeline::drainPendingLiveUtterance() {
    if (!liveHandsFree_ || suspended_ || pendingLiveUtterance_.isEmpty()) return;
    if (state_ == VoiceState::Listening || state_ == VoiceState::Transcribing || state_ == VoiceState::Speaking) return;
    const QByteArray next = std::exchange(pendingLiveUtterance_, {});
    fromOwner(next, [this, next] { transcribeRequest(next, QString()); });
}

void VoicePipeline::checkWakeWord(const QByteArray &utterance) {
    if (!wakeRecognizer_ || utterance.size() < kMinUtteranceBytes) return;
    if (wakeBusy_) {
        pendingUtterance_ = utterance;      // checked next; an older one waiting is stale by now
        return;
    }
    wakeBusy_ = true;
    // A voice not the owner's — a TV, someone else — is not even transcribed.
    fromOwner(utterance, [this, utterance] { transcribeRoom(utterance); }, [this] {
        wakeBusy_ = false;
        if (!pendingUtterance_.isEmpty() && wakeWordActive() && state_ != VoiceState::Listening
            && state_ != VoiceState::Transcribing) {
            checkWakeWord(std::exchange(pendingUtterance_, {}));
        }
    });
}

void VoicePipeline::transcribeRoom(const QByteArray &utterance) {
    if (!wakeRecognizer_) {
        wakeBusy_ = false;
        return;
    }
    const quint64 generation = generation_;
    wakeRecognizer_->transcribeWords(utterance, wake_.recognizerPrompt(),
                                     [this, generation, utterance](Result<TimedTranscript> transcript) {
        wakeBusy_ = false;
        if (generation != generation_) {
            pendingUtterance_.clear();
            return;
        }
        // Utterances without the name are dropped unlogged: they were not meant for Nexa.
        if (transcript) handleWakeTranscript(utterance, transcript.value());
        if (!pendingUtterance_.isEmpty() && wakeWordActive() && state_ != VoiceState::Listening
            && state_ != VoiceState::Transcribing) {
            checkWakeWord(std::exchange(pendingUtterance_, {}));
        }
    });
}

void VoicePipeline::handleWakeTranscript(const QByteArray &utterance, const TimedTranscript &transcript) {
    const QString heard = cleanTranscript(transcript.text);
    const std::optional<WakeWordDetector::Match> wake = wake_.find(heard);
    if (!wake) return;
    // The echo of Nexa's own name, just said: not the owner.
    if (selfGuard_.isValid() && selfGuard_.elapsed() < kSelfGuardMs) {
        qCDebug(lcVoice) << "second net: the name in Nexa's own echo, ignored:" << heard;
        return;
    }
    qCDebug(lcVoice) << "second net heard the name in" << heard;
    fromRecording_ = false;
    pendingUtterance_.clear();
    if (speech_) speech_->stop();
    if (wake->command.isEmpty()) {
        awaitRequest();
        return;
    }
    // The request goes to the request recogniser, cut from just before the name — nothing said earlier goes
    // with it. Without word times (or when they do not line up with the words), the offline text is used.
    const QList<TimedWord> &words = transcript.words;
    const qsizetype wordCount = heard.split(u' ', Qt::SkipEmptyParts).size();
    if (words.size() == wordCount && wake->firstWord < words.size()) {
        const int cutMs = std::max(0, words[wake->firstWord].startMs - kCutBeforeWordMs);
        transcribeRequest(utterance.mid(qsizetype(cutMs) * 32), wake->command);
        return;
    }
    submit(wake->command);
}

void VoicePipeline::awaitRequest() {
    if (speech_) speech_->stop();
    suppressNextFollowUp_ = false;
    transcribingFollowUp_ = false;
    if (settings_.conversation) conversing_ = true;
    awaitingCommand_ = true;
    fromVad_ = true;
    hold_ = false;
    heardSpeech_ = false;
    listenClock_.restart();
    setState(VoiceState::Listening);
    applyPauses();          // fromVad_ may have changed while the state did not
    if (!conversing_) commandTimer_.start(settings_.commandTimeoutMs);
}

void VoicePipeline::submit(const QString &text) {
    qCDebug(lcVoice) << "request:" << text;
    suppressNextFollowUp_ = false;
    transcribingFollowUp_ = false;
    // In Live Mode hands-free listening, speaking mid-task steers the running agent instead of cancelling it.
    if (replyActive_ && !liveHandsFree_) emit interruptRequested();
    setState(VoiceState::Thinking);
    lastFromOwner_ = std::exchange(ownerHeard_, false);
    // Before the request leaves: "that's all" ends the conversation from inside request().
    if (settings_.conversation && !liveHandsFree_ && !std::exchange(fromRecording_, false)) conversing_ = true;
    emit request(text);
    // Not accepted (no model, a panic word, …) or already over without anything to say.
    if (state_ == VoiceState::Thinking && !replyActive_) setState(VoiceState::Idle);
}

void VoicePipeline::onReplyStarted(const QString &source) {
    replyActive_ = true;
    chunker_.reset();
    spokeReply_ = false;
    replyAskedQuestion_ = false;
    questionFollowUpRetried_ = false;
    const bool fromVoice = source == u"voice"_s || source == u"live-voice"_s || source == u"live-guide-handoff"_s;
    replyFromVoice_ = fromVoice;
    speakReply_ = speech_ && (settings_.speak == SpeakMode::Always
                              || (settings_.speak == SpeakMode::VoiceRequests && fromVoice));
}

void VoicePipeline::onReplyDelta(const QString &delta) {
    if (!speakReply_) return;
    for (const QString &sentence : chunker_.feed(delta)) say(sentence);
}

void VoicePipeline::onReplyFinished(FinishReason reason, bool empty) {
    replyActive_ = false;
    if (!std::exchange(speakReply_, false)) {
        suppressNextFollowUp_ = false;
        if (state_ == VoiceState::Thinking) setState(VoiceState::Idle);
        return;
    }
    if (reason == FinishReason::Cancelled) {
        chunker_.reset();
        if (speech_) speech_->stop();
        if (liveHandsFree_ && state_ == VoiceState::Speaking) {
            liveMuteUntilSample_ = std::max(liveMuteUntilSample_, ring_.end() + kLiveEchoGuardSamples);
        }
        if (state_ == VoiceState::Thinking || state_ == VoiceState::Speaking) setState(VoiceState::Idle);
        return;
    }
    for (const QString &sentence : chunker_.finish()) say(sentence);
    // A direct action (no text, or only command output) still gets a spoken confirmation.
    if (!spokeReply_) say(empty ? tr("I got an empty reply.") : tr("Done."));
    // Everything was said already: the reply is over.
    if (state_ == VoiceState::Thinking) {
        setState(VoiceState::Idle);
        maybeOpenFollowUp();
    }
}

void VoicePipeline::onReplyFailed(const QString &message) {
    Q_UNUSED(message)   // shown in the chat; spoken, it would be long and technical
    replyActive_ = false;
    if (!std::exchange(speakReply_, false)) {
        if (state_ == VoiceState::Thinking) setState(VoiceState::Idle);
        return;
    }
    chunker_.reset();
    say(tr("Sorry, that didn't work. The details are in the chat."));
}

void VoicePipeline::say(const QString &sentence) {
    if (!speech_ || sentence.trimmed().isEmpty()) return;
    if (wake_.mentions(sentence)) replySaysName_ = true;    // the spotter will hear it: not the owner
    replyAskedQuestion_ = endsWithQuestionMark(sentence);
    if (liveHandsFree_) liveMuteUntilSample_ = std::max(liveMuteUntilSample_, ring_.end() + kLiveEchoGuardSamples);
    speech_->speak(sentence);
    spokeReply_ = true;
    setState(VoiceState::Speaking);
}

void VoicePipeline::onSpeechFinished() {
    if (state_ != VoiceState::Speaking) return;
    if (std::exchange(replySaysName_, false)) selfGuard_.restart();     // its echo may still be heard
    if (liveHandsFree_) liveMuteUntilSample_ = std::max(liveMuteUntilSample_, ring_.end() + kLiveEchoGuardSamples);
    // More of the reply may still come: wait for it (thinking), else done — and listen for a follow-up.
    const bool more = replyActive_ && speakReply_;
    setState(more ? VoiceState::Thinking : VoiceState::Idle);
    if (!more) maybeOpenFollowUp();
}

void VoicePipeline::setState(VoiceState state) {
    if (state_ == state) return;
    state_ = state;
    applyPauses();
    updateMicrophone();
    emit stateChanged(state_);
    // In a conversation every way back to idle — a reply said, a sentence not caught, a stranger turned away — is
    // followed by listening again.
    if (state_ == VoiceState::Idle && conversing_) followUpOpener_.start();
}

void VoicePipeline::applyPauses() {
    // A request ends at the owner's pause (push-to-talk is capped by its own timer); room speech is cut into
    // sentences for the name. In Live Mode hands-free listening with low-latency enabled, cap the
    // end-of-speech pause at 550 ms so commands dispatch nearly 1 second faster while remaining natural.
    // During a hands-free follow-up to a direct question, cap at 1000 ms for snappier conversational turns.
    const bool request = state_ == VoiceState::Listening || liveHandsFree_;
    int endPause = (liveHandsFree_ && liveLowLatency_ && state_ != VoiceState::Listening)
                       ? std::min(settings_.endPauseMs, kLiveEndPauseCapMs)
                       : (request ? settings_.endPauseMs : kWakePauseMs);
    if (followUp_ && replyAskedQuestion_ && state_ == VoiceState::Listening) {
        endPause = std::min(endPause, kQuestionFollowUpPauseCapMs);
    }
    front_->setEndPauseMs(endPause);
    front_->setMaxUtteranceMs(!request ? kWakeUtteranceMs : (fromVad_ || liveHandsFree_) ? kWakeRequestMaxMs : kMaxListenMs);
}

void VoicePipeline::updateMicrophone() {
    const bool wanted = !suspended_
                        && (state_ == VoiceState::Listening || wakeWordActive() || liveHandsFree_ || measuring_
                            || (settings_.bargeIn == BargeIn::Speech && state_ == VoiceState::Speaking));
    if (wanted == input_->isActive()) return;
    if (!wanted) {
        input_->stop();
        emit levelChanged(0.0);
        return;
    }
    resetHearing();
    if (const Result<void> started = input_->start(); !started) {
        emit notice(started.error().message, true);
        if (state_ == VoiceState::Listening) {
            recording_.clear();
            state_ = VoiceState::Idle;      // directly: setState() would come back here
            emit stateChanged(state_);
        }
        return;
    }
    micCheck_.beginSession(input_->name());
}

} // namespace nexa
