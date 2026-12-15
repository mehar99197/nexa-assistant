#pragma once

#include "core/config/Config.h"
#include "remote/IRemoteHost.h"
#include "system/files/AttachmentLoader.h"

#include <QObject>

#include <memory>

namespace nexa {

class AppController;
class HttpClient;
class SherpaRuntime;
class ISpeechRecognizer;
class TtsFileRenderer;

// Adapter: the web remote's view of Nexa (IRemoteHost) over AppController and the voice backends.
// It keeps a recogniser and a voice of its own, built from the same Settings → Voice, so a phone's
// request never touches the PC's microphone or speakers. They are built the first time a phone
// needs them, so a web remote that is switched off costs nothing.
class RemoteBridge : public QObject, public IRemoteHost {
    Q_OBJECT
public:
    // `sherpa`: so the phone hears the owner's own voice too, when "Speak in my voice" is on.
    RemoteBridge(AppController *controller, HttpClient *http, SherpaRuntime *sherpa = nullptr, QObject *parent = nullptr);
    ~RemoteBridge() override;

    // Settings changed: the next phone request builds its voice backends afresh.
    void applyConfig(const Config &config);

    bool isBusy() const override;
    void submit(const QString &text, const QString &source) override;
    void submitWithAttachments(const QString &text, const QString &source, const QStringList &savedPaths) override;
    QString attachmentDir() const override;
    void cancel() override;
    void transcribe(const QByteArray &pcm16k, std::function<void(Result<QString>)> done) override;
    bool canTranscribe() const override;
    void renderSpeech(const QString &text, std::function<void(Result<QByteArray>)> done) override;
    bool isLocked() const override;         // hardcore mode counts down to the lock, or holds it
    QString lockText() const override;
    void unlock() override;
    remote::PcControls pcControls() const override;
    void setPcControl(const QString &control, bool enabled) override;
    remote::AccountSync accountSync() const override;
    QList<RemoteApproval> approvals() const override;
    void answer(quint64 id, bool allow) override;
    quint64 submitBackgroundTask(const QString &text, const QString &source) override;
    void requestPstnCall(const QString &reason, std::function<void(Result<QString>)> done) override;
    void onCallSummaryReady(const QString &title, const QString &summary, const QString &transcript) override;

    using PstnCaller = std::function<void(const QString &reason, std::function<void(Result<QString>)>)>;
    using SummaryHandler = std::function<void(const QString &title, const QString &summary, const QString &transcript)>;
    using HardcoreSetter = std::function<void(bool on)>;
    using AccountProvider = std::function<remote::AccountSync()>;
    void setPstnCaller(PstnCaller fn) { pstnCaller_ = std::move(fn); }
    void setCallSummaryHandler(SummaryHandler fn) { summaryHandler_ = std::move(fn); }
    void setHardcoreSetter(HardcoreSetter fn) { hardcoreSetter_ = std::move(fn); }
    void setAccountProvider(AccountProvider fn) { accountProvider_ = std::move(fn); }

private:
    void build() const;

    AppController *controller_;
    HttpClient *http_;
    SherpaRuntime *sherpa_;
    Config config_;
    mutable bool built_{false};
    mutable std::unique_ptr<ISpeechRecognizer> recognizer_;
    mutable std::unique_ptr<TtsFileRenderer> renderer_;
    bool transcribing_{false};
    AttachmentLoader loader_;
    PstnCaller pstnCaller_;
    SummaryHandler summaryHandler_;
    HardcoreSetter hardcoreSetter_;
    AccountProvider accountProvider_;
};

} // namespace nexa
