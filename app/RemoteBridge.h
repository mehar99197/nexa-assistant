#pragma once

#include "core/config/Config.h"
#include "remote/IRemoteHost.h"
#include "system/files/AttachmentLoader.h"

#include <QObject>

#include <memory>

namespace nexa {

struct ProactiveAlert;
class AppController;
class HttpClient;
class IScreenStream;
class LiveModeController;
class LiveOverlayWindow;
class RemoteServer;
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
    // Attach Nexa Live collaborators so paired phones mirror and control Live Mode 1:1.
    void setLiveCollaborators(LiveModeController *live, IScreenStream *screenStream, LiveOverlayWindow *overlay);
    // Wire PC SessionStore, MissionControl, and ProactiveEngine signals to RemoteServer for real-time sync.
    void connectContinuity(RemoteServer *server);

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
    QList<RemoteApproval> approvals() const override;
    void answer(quint64 id, bool allow) override;

    remote::LiveState liveState() const override;
    QByteArray liveFrameJpeg() const override;
    QString liveOverlayJson() const override;
    void handleLiveAction(const QString &action, const QString &arg, quint64 id, bool allow) override;
    bool handleLiveVoice(const QString &transcript) override;

    bool supportsContinuitySync() const override { return true; }
    remote::SessionsSnapshot sessionsSnapshot(bool includeTurns = true) const override;
    void handleSessionAction(const QString &action, const QString &target, const QString &arg, bool allow) override;
    remote::MissionSnapshot missionSnapshot() const override;
    void handleMissionAction(const QString &action, quint64 id, const QString &arg) override;
    QList<remote::RemoteProactiveItem> proactiveItems() const override;
    void handleProactiveAction(const QString &action, const QString &target, const QString &arg, bool allow) override;

    static remote::RemoteProactiveAlert toRemoteAlert(const ProactiveAlert &alert);

private:
    void build() const;

    AppController *controller_;
    HttpClient *http_;
    SherpaRuntime *sherpa_;
    LiveModeController *live_{nullptr};
    IScreenStream *screenStream_{nullptr};
    LiveOverlayWindow *overlay_{nullptr};
    Config config_;
    mutable bool built_{false};
    mutable std::unique_ptr<ISpeechRecognizer> recognizer_;
    mutable std::unique_ptr<TtsFileRenderer> renderer_;
    bool transcribing_{false};
    AttachmentLoader loader_;
};

} // namespace nexa
