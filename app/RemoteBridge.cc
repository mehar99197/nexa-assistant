#include "app/RemoteBridge.h"

#include "app/AppController.h"
#include "app/LiveModeController.h"
#include "app/LiveOverlayWindow.h"
#include "core/Logging.h"
#include "core/agent/Attachments.h"
#include "core/live/LiveSessionState.h"
#include "system/screen/IScreenStream.h"
#include "voice/VoiceBackends.h"
#include "voice/stt/ISpeechRecognizer.h"
#include "voice/stt/Transcript.h"
#include "voice/tts/ISpeechSynthesizer.h"
#include "voice/tts/TtsFileRenderer.h"

#include <QPointer>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace nexa {

RemoteBridge::RemoteBridge(AppController *controller, HttpClient *http, SherpaRuntime *sherpa, QObject *parent)
    : QObject(parent), controller_(controller), http_(http), sherpa_(sherpa), config_(controller->config()) {}

RemoteBridge::~RemoteBridge() = default;

void RemoteBridge::applyConfig(const Config &config) {
    config_ = config;
    built_ = false;
    recognizer_.reset();
    renderer_.reset();
    transcribing_ = false;
}

void RemoteBridge::setLiveCollaborators(LiveModeController *live, IScreenStream *screenStream,
                                        LiveOverlayWindow *overlay) {
    live_ = live;
    screenStream_ = screenStream;
    overlay_ = overlay;
}

void RemoteBridge::build() const {
    if (built_) return;
    built_ = true;
    Result<std::unique_ptr<ISpeechRecognizer>> recognizer = VoiceBackends::createRecognizer(config_, http_);
    if (recognizer) {
        recognizer_ = std::move(recognizer).value();
    } else {
        qCInfo(lcVoice).noquote() << "remote: no speech recognition for the phone:" << recognizer.error().message;
    }
    renderer_ = std::make_unique<TtsFileRenderer>(VoiceBackends::createSynthesizers(config_, http_, nullptr, sherpa_));
    if (std::unique_ptr<ISpeechSynthesizer> urdu = VoiceBackends::createUrduSynthesizer(config_.voice)) {
        renderer_->setUrduSynthesizer(std::move(urdu));
    }
}

bool RemoteBridge::isBusy() const {
    // Requests are never refused for another one running: each is a task, and waits for a slot on the board.
    return false;
}

void RemoteBridge::submit(const QString &text, const QString &source) {
    controller_->submit(text, source);
}

QString RemoteBridge::attachmentDir() const {
    return AttachmentLoader::defaultKeepDir();
}

void RemoteBridge::submitWithAttachments(const QString &text, const QString &source, const QStringList &savedPaths) {
    QList<Attachment> files;
    for (const QString &path : savedPaths) {
        if (files.size() >= attachments::kMaxFiles) break;
        const Result<Attachment> described = attachments::describe(path);
        if (described) {
            files.append(described.value());
        } else {
            qCInfo(lcApp).noquote() << "remote upload skipped" << path << ":" << described.error().message;
        }
    }
    if (files.isEmpty()) {
        controller_->submit(text, source);
        return;
    }
    const QPointer<RemoteBridge> self(this);
    loader_.prepare(files, [self, text, source](QList<PreparedAttachment> prepared) {
        if (self) self->controller_->submit(text, source, prepared);
    });
}

void RemoteBridge::cancel() {
    controller_->cancel();
}

bool RemoteBridge::canTranscribe() const {
    build();
    return recognizer_ != nullptr;
}

void RemoteBridge::transcribe(const QByteArray &pcm16k, std::function<void(Result<QString>)> done) {
    build();
    if (!recognizer_) {
        done(Error{ErrorCode::NotSupported, u"Speech recognition is not set up on the PC (Settings → Voice)."_s});
        return;
    }
    // One recording at a time: two phones speaking at once would otherwise share one recogniser.
    if (transcribing_) {
        done(Error{ErrorCode::Unknown, u"Another recording is being transcribed; try again in a moment."_s});
        return;
    }
    transcribing_ = true;
    const QPointer<RemoteBridge> self(this);
    recognizer_->transcribe(pcm16k, QString(), [self, done](Result<QString> text) {
        if (self) self->transcribing_ = false;
        if (!text) {
            done(text.error());
            return;
        }
        done(cleanTranscript(text.value()));
    });
}

void RemoteBridge::renderSpeech(const QString &text, std::function<void(Result<QByteArray>)> done) {
    build();
    if (!renderer_ || renderer_->isEmpty()) {
        done(Error{ErrorCode::NotSupported, u"No voice is set up on the PC (Settings → Voice)."_s});
        return;
    }
    renderer_->render(text, std::move(done));
}

bool RemoteBridge::isLocked() const {
    const HardcoreMode *hardcore = controller_->hardcore();
    if (!hardcore) return false;
    using State = HardcoreMode::State;
    return hardcore->state() == State::Counting || hardcore->holdsInput();
}

QString RemoteBridge::lockText() const {
    const HardcoreMode *hardcore = controller_->hardcore();
    return hardcore && isLocked() ? hardcore->banner() : QString();
}

void RemoteBridge::unlock() {
    controller_->unlockHardcore(u"phone"_s);
}

QList<RemoteApproval> RemoteBridge::approvals() const {
    QList<RemoteApproval> waiting;
    for (const Approval &approval : controller_->mission()->approvals()) {
        waiting.append(RemoteApproval{approval.actionId, approval.agentId, approval.tool, approval.question});
    }
    return waiting;
}

void RemoteBridge::answer(quint64 id, bool allow) {
    if (live_ && live_->isActive()) {
        if (const auto pending = live_->currentApproval(); pending && pending->id == id) {
            live_->answerApproval(id, allow);
            return;
        }
    }
    MissionControl *mission = controller_->mission();
    const QList<Approval> waiting = mission->approvals();
    const bool known = std::any_of(waiting.cbegin(), waiting.cend(), [id](const Approval &a) { return a.actionId == id; });
    if (!known) return;         // answered already, from the PC or another phone
    if (allow) {
        mission->approve(id);
    } else {
        mission->deny(id);
    }
}

namespace {

QString livePhaseKey(LivePhase phase) {
    switch (phase) {
    case LivePhase::Off: return u"off"_s;
    case LivePhase::Starting: return u"starting"_s;
    case LivePhase::Watching: return u"watching"_s;
    case LivePhase::Listening: return u"listening"_s;
    case LivePhase::Thinking: return u"thinking"_s;
    case LivePhase::Acting: return u"acting"_s;
    case LivePhase::Guiding: return u"guiding"_s;
    case LivePhase::AwaitingApproval: return u"approval"_s;
    case LivePhase::PausedByUser: return u"paused"_s;
    case LivePhase::Stopping: return u"stopping"_s;
    }
    return u"off"_s;
}

} // namespace

remote::LiveState RemoteBridge::liveState() const {
    remote::LiveState out;
    if (!live_) return out;
    const LiveSessionState &st = live_->state();
    out.active = st.isActive();
    out.phase = livePhaseKey(st.phase());
    out.mode = st.mode() == LiveModeKind::Guide ? u"guide"_s : u"act"_s;
    out.engine = st.engine() == LiveEngineKind::GeminiLive ? u"gemini-live"_s : u"universal"_s;
    out.engineLabel = live_->engineLabel();
    out.inputMode = st.inputMode() == LiveInputMode::Text ? u"text"_s : u"voice"_s;
    out.micMuted = st.isMicMuted();
    out.ticker = live_->currentTicker();
    out.paused = st.phase() == LivePhase::PausedByUser;
    out.pauseReason = st.pauseReason();
    if (const auto target = live_->lastGuidedTarget(); target && st.mode() == LiveModeKind::Guide) {
        out.guidedAvailable = true;
        out.guidedLabel = target->label;
    }
    out.geminiAvailable = live_->geminiAvailable();
    if (const auto approval = live_->currentApproval()) {
        out.approvalId = approval->id;
        out.approvalTool = approval->tool;
        out.approvalSummary = approval->summary;
        out.approvalRisk = approval->risk;
    }
    return out;
}

QByteArray RemoteBridge::liveFrameJpeg() const {
    if (!live_ || !live_->isActive() || !screenStream_) return {};
    if (const auto frame = screenStream_->latestFrame(); frame && !frame->jpeg.isEmpty()) {
        return frame->jpeg;
    }
    return {};
}

QString RemoteBridge::liveOverlayJson() const {
    if (!live_ || !live_->isActive() || !overlay_) return {};
    return overlay_->sceneJson();
}

void RemoteBridge::handleLiveAction(const QString &action, const QString &arg, quint64 id, bool allow) {
    if (!live_) return;
    if (action == u"enter"_s) {
        if (arg.compare(u"guide"_s, Qt::CaseInsensitive) == 0) {
            live_->enter(LiveModeKind::Guide);
        } else if (arg.compare(u"act"_s, Qt::CaseInsensitive) == 0) {
            live_->enter(LiveModeKind::Act);
        } else {
            live_->enter();
        }
    } else if (action == u"exit"_s) {
        live_->exit();
    } else if (action == u"mode"_s) {
        live_->setMode(arg.compare(u"guide"_s, Qt::CaseInsensitive) == 0 ? LiveModeKind::Guide : LiveModeKind::Act);
    } else if (action == u"engine"_s) {
        live_->toggleEngine();
    } else if (action == u"steer"_s) {
        if (!arg.isEmpty()) live_->submitUserText(arg, u"phone-live"_s);
    } else if (action == u"pause"_s) {
        live_->pauseByUser(arg.isEmpty() ? tr("Paused from phone") : arg);
    } else if (action == u"resume"_s) {
        live_->resumeFromPause();
    } else if (action == u"stop"_s) {
        live_->stopActiveWork();
    } else if (action == u"do_it"_s) {
        live_->doItForMe();
    } else if (action == u"answer"_s) {
        live_->answerApproval(id, allow);
    } else if (action == u"input_mode"_s) {
        live_->setInputMode(arg.compare(u"text"_s, Qt::CaseInsensitive) == 0 ? LiveInputMode::Text
                                                                             : LiveInputMode::Voice);
    } else if (action == u"mic_mute"_s) {
        live_->setMicMuted(allow);
    }
}

bool RemoteBridge::handleLiveVoice(const QString &transcript) {
    if (!live_ || !live_->isActive()) return false;
    return live_->handleVoiceUtterance(transcript);
}

} // namespace nexa
