#pragma once

#include "remote/RemoteClient.h"
#include "ui/NexaCoreSpec.h"
#include "ui/NexaTheme.h"

#include <QElapsedTimer>
#include <QMainWindow>
#include <QString>
#include <QTimer>

#include <memory>
#include <optional>

class QStackedWidget;

namespace nexa {

class AndroidPhoneDeviceBridge;
class CallPage;
class ChatPage;
class ConnectPage;
class IPhoneDeviceBridge;
class PairPage;
class PhoneAssistant;
class PhoneSettings;
class Recorder;
class RingtonePlayer;
class SpeechPlayer;

// The app's one window (Mediator): it decides which page shows, turns what the client receives
// into lines of the conversation and into the state of the core, and what the user does into
// requests. Trust on first use lives here, because only the user can compare the certificate's
// fingerprint with the PC's. The core shows the PC's state, except while this phone itself is
// listening, waiting for its words to be recognised, or reading a reply aloud.
class PhoneWindow : public QMainWindow {
    Q_OBJECT
public:
    static constexpr int kHoldMs = 300;     // a press this long is push-to-talk; shorter is a tap

    PhoneWindow(PhoneSettings *settings, RemoteClient *client, Recorder *recorder, SpeechPlayer *player,
                QWidget *parent = nullptr);
    ~PhoneWindow() override;

    void setScheme(ThemeScheme scheme);
    // Paired: connect. Otherwise the pairing page.
    void start();
    // The PC handed over where it is and the code (over adb): pair as if they had been typed.
    void pairWith(const QString &address, const QString &code, const QString &name);
    // Standalone Gemini-like on-device Android Assistant mode (works with or without a PC).
    void enterStandaloneMode();
    void triggerAssistant(const QString &query = {});
    void setDeviceBridge(IPhoneDeviceBridge *bridge);
    PhoneAssistant *assistant() const { return assistant_; }

protected:
    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    struct PendingTrust {
        RemoteEndpoint endpoint;
        QString code;
        QString name;
        QString fingerprint;
    };

    void updateSafeAreaInsets();
    void showPairPage(const QString &reason = {});
    void onPairRequested(const QString &address, const QString &code, const QString &name);
    void pairAfterTrust(const RemoteEndpoint &endpoint, const QString &code, const QString &name);
    void pairNow(const RemoteEndpoint &endpoint, const QString &code, const QString &name);
    void onStateChanged(RemoteClient::State state, const QString &detail);
    void onWelcomed(const QString &device, bool voice, bool busy, const QString &mode);
    void onReceived(const remote::ServerMessage &message);
    void onUnauthorized(const QString &reason);
    void onCertificateRejected(const QString &fingerprint);
    // What the PC said of the ways to it: kept, tried in turn; its certificate taken while connected over adb.
    void onRoutesLearned(const QList<nexa::RemoteRoute> &routes, const QString &fingerprint);
    void useLearnedRoutes();
    void onAsk(const QString &text);
    void submitPrompt(const QString &text, bool fromVoice);
    void onAskWithFiles(const QString &text, const QStringList &filePaths);
    void onPcControlToggled(const QString &control, bool enabled);
    void onPhoneCameraSnap(const QString &prompt = {}, const QString &facing = {});
    bool tryPcControlPrompt(const QString &text, bool fromVoice);
    void handleAccountSync(const remote::AccountSync &account);
    void syncOverlayRelayState();
    void onTalkPressed();
    void onTalkReleased();
    void startNativeVoiceRecognition();
    void pollBridgeEvents();
    void beginRecording();
    void startCallListening();
    void openConnectPage();
    void syncConnectPage();
    void onRecorded(const QByteArray &pcm);
    void onRecordingStopped();
    void forget();
    void setLocalMode(std::optional<CoreMode> mode);
    void showCore();

    PhoneSettings *settings_;
    RemoteClient *client_;
    Recorder *recorder_;
    SpeechPlayer *player_;
    QStackedWidget *pages_{nullptr};
    PairPage *pair_{nullptr};
    ChatPage *chat_{nullptr};
    CallPage *call_{nullptr};
    ConnectPage *connect_{nullptr};
    RingtonePlayer *ringtone_{nullptr};
    std::unique_ptr<AndroidPhoneDeviceBridge> defaultBridge_;
    IPhoneDeviceBridge *deviceBridge_{nullptr};
    PhoneAssistant *assistant_{nullptr};
    QTimer bridgePollTimer_;
    bool nativeSttActive_{false};
    QString activeCallId_;
    QString activeVia_;
    QString activePersonaName_;
    QString syncedAvatarUrl_;
    QString pendingCallSummary_;
    int pendingCallDuration_{0};
    QString device_;
    bool wantTalk_{false};
    bool tapRecording_{false};          // a tap started it: it ends at the pause, or at the next tap
    bool callListening_{false};         // continuous hands-free capture while on a live voice call
    bool callSentAudio_{false};         // distinguishes submitted speech from silent timeout inside a call
    QTimer callResumeTimer_;
    QElapsedTimer pressClock_;
    CoreMode pcMode_{CoreMode::Idle};
    CoreNodes pcNodes_{NoNode};
    remote::PcControls pcControls_;
    bool proNoticeShown_{false};
    bool overlayPcPending_{false};
    QString overlayPcAccum_;
    std::optional<CoreMode> localMode_;
    std::optional<PendingTrust> pendingTrust_;
};

} // namespace nexa
