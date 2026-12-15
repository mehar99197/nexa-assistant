#include "app/RemoteBridge.h"

#include "app/AppController.h"
#include "core/Logging.h"
#include "core/agent/Attachments.h"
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

void RemoteBridge::build() const {
    if (built_) return;
    built_ = true;
    // Always pull runtimeConfig() so signed-in Nexa AI cloud voice carries its live license token.
    const Config effective = controller_ ? controller_->runtimeConfig() : config_;
    Result<std::unique_ptr<ISpeechRecognizer>> recognizer = VoiceBackends::createRecognizer(effective, http_);
    if (recognizer) {
        recognizer_ = std::move(recognizer).value();
    } else {
        qCInfo(lcVoice).noquote() << "remote: no speech recognition for the phone:" << recognizer.error().message;
    }
    renderer_ = std::make_unique<TtsFileRenderer>(VoiceBackends::createSynthesizers(effective, http_, nullptr, sherpa_));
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

remote::PcControls RemoteBridge::pcControls() const {
    remote::PcControls c;
    if (!controller_) return c;
    c.screenShared = controller_->isScreenShared();
    c.cameraShared = controller_->isCameraShared();
    const HardcoreMode *hardcore = controller_->hardcore();
    c.hardcoreAvailable = hardcore != nullptr;
    c.hardcoreSwitch = hardcore && hardcore->isSwitchOn();
    c.hardcoreLocked = isLocked();
    return c;
}

void RemoteBridge::setPcControl(const QString &control, bool enabled) {
    if (!controller_) return;
    if (control == u"screen") {
        controller_->setScreenShared(enabled);
        return;
    }
    if (control == u"camera") {
        controller_->setCameraShared(enabled);
        return;
    }
    if (control == u"hardcore") {
        if (!enabled && isLocked()) {
            controller_->unlockHardcore(u"phone"_s);
        }
        if (hardcoreSetter_) {
            hardcoreSetter_(enabled);
        } else if (HardcoreMode *hardcore = controller_->hardcore()) {
            if (enabled) {
                QString why;
                if (!controller_->canUseHardcore(&why)) {
                    controller_->report(why, true);
                    return;
                }
            }
            hardcore->setSwitch(enabled);
        } else if (enabled) {
            controller_->report(tr("Hardcore mode needs the root helper on this PC."), true);
        }
    }
}

remote::AccountSync RemoteBridge::accountSync() const {
    return accountProvider_ ? accountProvider_() : remote::AccountSync{};
}

QList<RemoteApproval> RemoteBridge::approvals() const {
    QList<RemoteApproval> waiting;
    for (const Approval &approval : controller_->mission()->approvals()) {
        waiting.append(RemoteApproval{approval.actionId, approval.agentId, approval.tool, approval.question});
    }
    return waiting;
}

void RemoteBridge::answer(quint64 id, bool allow) {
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

quint64 RemoteBridge::submitBackgroundTask(const QString &text, const QString &source) {
    if (!controller_) return 0;
    const QList<quint64> ids = controller_->addTasks({text}, std::nullopt, source);
    return ids.isEmpty() ? 0 : ids.first();
}

void RemoteBridge::requestPstnCall(const QString &reason, std::function<void(Result<QString>)> done) {
    if (!pstnCaller_) {
        done(Error{ErrorCode::NotSupported,
                   tr("Direct phone call (Twilio) is not configured on this PC (Settings → Remote).")});
        return;
    }
    pstnCaller_(reason, std::move(done));
}

void RemoteBridge::onCallSummaryReady(const QString &title, const QString &summary, const QString &transcript) {
    if (summaryHandler_) summaryHandler_(title, summary, transcript);
}

} // namespace nexa
