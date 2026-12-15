#pragma once

#include "core/Result.h"
#include "remote/RemoteProtocol.h"

#include <QByteArray>
#include <QList>
#include <QString>

#include <functional>

namespace nexa {

// A question a task waits on, as a phone shows it.
struct RemoteApproval {
    quint64 id{0};
    QString agent;
    QString tool;
    QString question;
};

// What the web remote needs from the rest of Nexa. app/ implements it over AppController and the
// voice backends, so remote/ depends on neither (dependencies point downward).
class IRemoteHost {
public:
    virtual ~IRemoteHost() = default;

    virtual bool isBusy() const = 0;
    // A request from the phone, handled exactly as one typed on the PC: fast path or agent,
    // policy and audit alike. `source` is "phone", or "phone-voice" when it was spoken.
    virtual void submit(const QString &text, const QString &source) = 0;
    // Submit a request accompanied by already-saved local attachment paths (uploaded over /api/upload).
    virtual void submitWithAttachments(const QString &text, const QString &source, const QStringList &savedPaths) {
        (void)savedPaths;
        submit(text, source);
    }
    virtual QString attachmentDir() const { return {}; }
    virtual void cancel() = 0;
    // A spoken request recorded on the phone: 16 kHz mono 16-bit PCM in, the words out.
    virtual void transcribe(const QByteArray &pcm16k, std::function<void(Result<QString>)> done) = 0;
    virtual bool canTranscribe() const = 0;
    // A reply read aloud, as the bytes of a WAV file for the phone to play.
    virtual void renderSpeech(const QString &text, std::function<void(Result<QByteArray>)> done) = 0;

    // Hardcore mode: the PC's keyboard and mouse are locked (and until when, in a sentence); Unlock PC ends it.
    virtual bool isLocked() const { return false; }
    virtual QString lockText() const { return {}; }
    virtual void unlock() {}
    // Bidirectional desktop controls (Screen Share, Camera Share, Hardcore) & Pro account sync.
    virtual remote::PcControls pcControls() const { return {}; }
    virtual void setPcControl(const QString &control, bool enabled) {
        (void)control;
        (void)enabled;
    }
    virtual remote::AccountSync accountSync() const { return {}; }
    // The questions tasks wait on, and the phone's answer to one.
    virtual QList<RemoteApproval> approvals() const { return {}; }
    virtual void answer(quint64 id, bool allow) { (void)id, (void)allow; }

    // Live voice call side-by-side work: spawns a concurrent background task on MissionControl without
    // hijacking or blocking the active voice call conversation. Returns the new task ID (0 if unavailable).
    virtual quint64 submitBackgroundTask(const QString &text, const QString &source) {
        submit(text, source);
        return 0;
    }
    // Mobile app requested a real Twilio PSTN callback to the owner's configured phone number.
    virtual void requestPstnCall(const QString &reason, std::function<void(Result<QString>)> done) {
        (void)reason;
        done(Error{ErrorCode::NotSupported,
                   QStringLiteral("Direct phone call (Twilio) is not configured on this PC (Settings → Remote).")});
    }
    // Persists a call summary into the desktop's history/notes and notifies the chat.
    virtual void onCallSummaryReady(const QString &title, const QString &summary, const QString &transcript) {
        (void)title;
        (void)summary;
        (void)transcript;
    }
};

} // namespace nexa
