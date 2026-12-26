#pragma once

#include "PhoneLiveController.h"
#include "PhoneSettings.h"
#include "remote/RemoteClient.h"
#include "ui/NexaCoreSpec.h"
#include "ui/NexaTheme.h"

#include <QElapsedTimer>
#include <QMainWindow>
#include <QString>
#include <QTimer>

#include <memory>
#include <optional>

class QButtonGroup;
class QKeyEvent;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QStackedWidget;

namespace nexa {

class AccountManager;
class ChatPage;
class IPhoneDeviceController;
class LivePage;
class PairPage;
class PhoneAssistantEngine;
class PhoneDeviceBridge;
class Recorder;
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
                AccountManager *account = nullptr, QWidget *parent = nullptr);
    ~PhoneWindow() override;

    void setScheme(ThemeScheme scheme);
    // Paired: connect. Otherwise the pairing page.
    void start();
    // The PC handed over where it is and the code (over adb): pair as if they had been typed.
    void pairWith(const QString &address, const QString &code, const QString &name);
    PhoneLiveController *phoneLiveController() const { return phoneLive_.get(); }
    PhoneAssistantEngine *phoneAssistantEngine() const { return assistant_.get(); }
    PhoneDeviceBridge *deviceBridge() const { return ownedDeviceBridge_.get(); }
    // Optional override for deterministic Catch2 unit/integration tests.
    void setDeviceController(IPhoneDeviceController *controller);
    // Summoned by Android Digital Assistant (long-press power/home), Quick Settings tile, or "Hey Nexa".
    void handleAssistantWake(const QString &mode = {}, bool autoListen = true);
    void handleVoiceCommand(const QString &command, bool fromBackground = false);

protected:
    void keyPressEvent(QKeyEvent *event) override;

private:
    struct PendingTrust {
        RemoteEndpoint endpoint;
        QString code;
        QString name;
        QString fingerprint;
    };

    QWidget *buildTrustPage();
    QWidget *buildSetupPage();
    void showPairPage(const QString &reason = {});
    void openPcLive(const QString &initialMode = {});
    void openPhoneLive(bool autoStart = true);
    void showPhoneLiveSetup(const QString &notice = {});
    DirectLiveEngine resolvePhoneLiveEngine() const;
    bool startPhoneLiveForEngine(DirectLiveEngine engine, bool openSetupOnMissing);
    void refreshAccountSetupUi();
    void refreshAssistantSetupUi();
    void updateSetupProviderVisibility();
    void wireAssistantSignals();
    void syncPhoneLiveView();
    void fetchPcLiveFrameNow();
    void applyLiveThemeFromRemote(const remote::ThemeStyle &style);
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
    void onAskWithFiles(const QString &text, const QStringList &filePaths);
    void onTalkPressed();
    void onTalkReleased();
    void startHandsFreeFollowUp();
    void beginRecording();
    void onRecorded(const QByteArray &pcm);
    void onRecordingStopped();
    void forget();
    void setLocalMode(std::optional<CoreMode> mode);
    void showCore();

    PhoneSettings *settings_;
    RemoteClient *client_;
    Recorder *recorder_;
    SpeechPlayer *player_;
    AccountManager *account_{nullptr};
    QStackedWidget *pages_{nullptr};
    PairPage *pair_{nullptr};
    ChatPage *chat_{nullptr};
    LivePage *live_{nullptr};
    QWidget *trustPage_{nullptr};
    QLabel *trustHostLabel_{nullptr};
    QPlainTextEdit *trustFingerprintEdit_{nullptr};
    std::optional<PendingTrust> pendingTrust_;
    QWidget *setupPage_{nullptr};
    QWidget *setupReturnPage_{nullptr};
    QButtonGroup *setupProviderGroup_{nullptr};
    PhoneLiveProvider selectedProvider_{PhoneLiveProvider::Auto};
    QWidget *setupNexaSection_{nullptr};
    QLabel *setupAccountPlanLabel_{nullptr};
    QLabel *setupAccountUsageLabel_{nullptr};
    QLabel *setupSignInCodeLabel_{nullptr};
    QLabel *setupAccountFeedbackLabel_{nullptr};
    QPushButton *setupSignInButton_{nullptr};
    QPushButton *setupOpenBrowserButton_{nullptr};
    QPushButton *setupCancelSignInButton_{nullptr};
    QPushButton *setupSignOutButton_{nullptr};
    QPushButton *setupRefreshAccountButton_{nullptr};
    QLineEdit *setupLicenseKeyEdit_{nullptr};
    QPushButton *setupActivateKeyButton_{nullptr};
    QPushButton *setupDeactivateKeyButton_{nullptr};
    QLineEdit *setupNexaModelEdit_{nullptr};
    QButtonGroup *setupNexaVoiceGroup_{nullptr};
    QString selectedNexaVoice_;
    QWidget *setupGeminiSection_{nullptr};
    QLineEdit *setupKeyEdit_{nullptr};
    QLineEdit *setupModelEdit_{nullptr};
    QButtonGroup *setupVoiceGroup_{nullptr};
    QString selectedVoice_;
    QWidget *setupAssistantSection_{nullptr};
    QPushButton *setupWakeToggleButton_{nullptr};
    QLabel *setupWakeStatusLabel_{nullptr};
    QPushButton *setupBootToggleButton_{nullptr};
    QLabel *setupAccessibilityStatusLabel_{nullptr};
    QPushButton *setupAccessibilityButton_{nullptr};
    QLabel *setupDefaultAssistStatusLabel_{nullptr};
    QPushButton *setupDefaultAssistButton_{nullptr};
    QPushButton *setupBatteryOptButton_{nullptr};
    std::unique_ptr<PhoneDeviceBridge> ownedDeviceBridge_;
    IPhoneDeviceController *deviceController_{nullptr};
    std::unique_ptr<PhoneAssistantEngine> assistant_;
    std::unique_ptr<PhoneLiveController> phoneLive_;
    remote::LiveState pcLiveState_;
    QString lastOverlayJson_;
    bool frameFetchInFlight_{false};
    bool frameFetchPending_{false};
    QElapsedTimer lastFrameFetchClock_;
    QTimer frameFetchTimer_;
    QString device_;
    bool wantTalk_{false};
    bool tapRecording_{false};          // a tap started it: it ends at the pause, or at the next tap
    bool voiceAvailable_{false};
    QElapsedTimer pressClock_;
    CoreMode pcMode_{CoreMode::Idle};
    CoreNodes pcNodes_{NoNode};
    std::optional<CoreMode> localMode_;
};

} // namespace nexa
