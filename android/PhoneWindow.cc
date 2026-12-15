#include "PhoneWindow.h"

#include "CallPage.h"
#include "ChatPage.h"
#include "ConnectPage.h"
#include "PairPage.h"
#include "PhoneAssistant.h"
#include "PhoneDeviceBridge.h"
#include "PhoneSettings.h"
#include "Recorder.h"
#include "RingtonePlayer.h"
#include "SpeechPlayer.h"
#include "core/Logging.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QPermissions>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QShowEvent>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QUrl>
#ifdef Q_OS_ANDROID
#include <QJniEnvironment>
#include <QJniObject>
#endif

#include <cmath>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

CoreNodes nodesFromNames(const QStringList &names) {
    CoreNodes nodes = NoNode;
    for (const QString &name : names) {
        for (const CoreNode node : {VoiceNode, PcNode, ToolsNode, PhoneNode}) {
            if (coreNodeName(node).compare(name, Qt::CaseInsensitive) == 0) nodes |= node;
        }
    }
    return nodes;
}

} // namespace

PhoneWindow::PhoneWindow(PhoneSettings *settings, RemoteClient *client, Recorder *recorder, SpeechPlayer *player,
                         QWidget *parent)
    : QMainWindow(parent), settings_(settings), client_(client), recorder_(recorder), player_(player) {
    setWindowTitle(tr("Nexa"));
    pages_ = new QStackedWidget(this);
    pair_ = new PairPage(pages_);
    chat_ = new ChatPage(pages_);
    call_ = new CallPage(pages_);
    connect_ = new ConnectPage(pages_);
    ringtone_ = new RingtonePlayer(this);
    defaultBridge_ = std::make_unique<AndroidPhoneDeviceBridge>();
    deviceBridge_ = defaultBridge_.get();
    assistant_ = new PhoneAssistant(settings_, deviceBridge_, this);
    pages_->addWidget(pair_);
    pages_->addWidget(chat_);
    pages_->addWidget(call_);
    pages_->addWidget(connect_);
    setCentralWidget(pages_);

    connect(pair_, &PairPage::pairRequested, this, &PhoneWindow::onPairRequested);
    connect(pair_, &PairPage::trustAccepted, this, [this] {
        if (!pendingTrust_) return;
        const PendingTrust trusted = std::exchange(pendingTrust_, std::nullopt).value();
        client_->setPinnedFingerprint(trusted.fingerprint);
        pairNow(trusted.endpoint, trusted.code, trusted.name);
    });
    connect(pair_, &PairPage::trustCancelled, this, [this] {
        pendingTrust_.reset();
        showPairPage();
    });
    connect(pair_, &PairPage::standaloneRequested, this, &PhoneWindow::enterStandaloneMode);
    connect(chat_, &ChatPage::askRequested, this, &PhoneWindow::onAsk);
    connect(chat_, &ChatPage::askWithFilesRequested, this, &PhoneWindow::onAskWithFiles);
    connect(chat_, &ChatPage::cancelRequested, this, [this] {
        client_->cancel();
        if (assistant_) assistant_->cancel();
    });
    connect(chat_, &ChatPage::unlockRequested, client_, &RemoteClient::unlock);
    connect(chat_, &ChatPage::pcControlToggled, this, &PhoneWindow::onPcControlToggled);
    connect(chat_, &ChatPage::phoneCameraSnapRequested, this, [this] { onPhoneCameraSnap(); });
    connect(chat_, &ChatPage::approvalAnswered, client_, &RemoteClient::answer);
    connect(chat_, &ChatPage::talkPressed, this, &PhoneWindow::onTalkPressed);
    connect(chat_, &ChatPage::talkReleased, this, &PhoneWindow::onTalkReleased);
    connect(chat_, &ChatPage::forgetRequested, this, &PhoneWindow::forget);
    connect(chat_, &ChatPage::pairRequested, this, [this] { showPairPage(); });
    connect(chat_, &ChatPage::accessibilityRequested, this, [this] {
        if (deviceBridge_ && deviceBridge_->isAvailable()) {
            const PhoneActionResult r = deviceBridge_->openSettings(u"accessibility"_s);
            chat_->addMessage(r.ok ? ChatPage::Kind::Step : ChatPage::Kind::Error, r.message);
        } else {
            openConnectPage();
        }
    });
    connect(chat_, &ChatPage::defaultAssistantRequested, this, [this] {
        if (deviceBridge_ && deviceBridge_->isAvailable()) {
            const PhoneActionResult r = deviceBridge_->openSettings(u"assistant"_s);
            chat_->addMessage(r.ok ? ChatPage::Kind::Step : ChatPage::Kind::Error, r.message);
        } else {
            openConnectPage();
        }
    });
    connect(chat_, &ChatPage::callRequested, this, [this] {
        if (!client_->isOnline()) {
            openConnectPage();
            return;
        }
        client_->sendCallMode(settings_->callParallelWork(), settings_->callAutoSummary());
        client_->startCall();
    });
    connect(chat_, &ChatPage::pstnCallRequested, this, [this] {
        if (!client_->isOnline()) {
            chat_->addMessage(ChatPage::Kind::Error, tr("Connect to your PC first to request a Twilio phone call."));
            return;
        }
        client_->requestPstnCall(tr("Requested from Nexa Phone"));
    });
    connect(chat_, &ChatPage::connectRequested, this, &PhoneWindow::openConnectPage);
    connect(chat_, &ChatPage::summaryRequested, this, [this] {
        const QString last = settings_->lastCallSummary();
        if (!last.isEmpty()) {
            call_->showSummary(last);
            pages_->setCurrentWidget(call_);
        } else if (client_->isOnline()) {
            client_->requestCallSummary();
        } else {
            openConnectPage();
        }
    });

    connect(connect_, &ConnectPage::backClicked, this, [this] {
        pages_->setCurrentWidget(
            (settings_->isPaired() || settings_->standaloneMode()) ? static_cast<QWidget *>(chat_)
                                                                   : static_cast<QWidget *>(pair_));
    });
    connect(connect_, &ConnectPage::applyConnectionRequested, this,
            [this](const QString &preferred, const QString &ts, const QString &dom, const QString &ng,
                   const QString &num, bool continuous, bool parallel, bool autoSum) {
                const bool routeChanged = preferred != settings_->preferredRoute()
                                          || ts != settings_->customTailscaleUrl()
                                          || dom != settings_->customDomainUrl()
                                          || ng != settings_->customNgrokUrl();
                settings_->setPreferredRoute(preferred);
                settings_->setCustomTailscaleUrl(ts);
                settings_->setCustomDomainUrl(dom);
                settings_->setCustomNgrokUrl(ng);
                settings_->setCallPhoneNumber(num);
                settings_->setCallContinuousListen(continuous);
                settings_->setCallParallelWork(parallel);
                settings_->setCallAutoSummary(autoSum);
                useLearnedRoutes();
                if (client_->isOnline()) {
                    client_->sendCallMode(parallel, autoSum);
                }
                if (settings_->isPaired()) {
                    if (routeChanged || !client_->isOnline()) client_->connectToNexa();
                    pages_->setCurrentWidget(chat_);
                }
            });
    connect(connect_, &ConnectPage::startInAppCallRequested, this, [this] {
        if (!client_->isOnline()) {
            chat_->addMessage(ChatPage::Kind::Error, tr("Connect to your PC first to start a live voice call."));
            return;
        }
        client_->sendCallMode(settings_->callParallelWork(), settings_->callAutoSummary());
        client_->startCall();
    });
    connect(connect_, &ConnectPage::startPstnCallRequested, this, [this] {
        if (client_->isOnline()) client_->requestPstnCall(tr("Requested from Nexa Phone"));
    });
    connect(connect_, &ConnectPage::dialNumberRequested, this, [this](const QString &number) {
        if (number.isEmpty()) return;
        QString cleaned;
        for (const QChar ch : number) {
            if (ch.isDigit() || ch == u'+' || ch == u'*' || ch == u'#') cleaned.append(ch);
        }
        if (!cleaned.isEmpty()) QDesktopServices::openUrl(QUrl(u"tel:"_s + cleaned));
    });
    connect(connect_, &ConnectPage::summarizeNowRequested, this, [this] {
        if (client_->isOnline()) client_->requestCallSummary(activeCallId_);
    });
    connect(connect_, &ConnectPage::assistantConfigChanged, this,
            [this](const QString &preset, const QString &baseUrl, const QString &apiKey, const QString &model,
                   bool speakReplies) {
                settings_->setAiProviderPreset(preset);
                settings_->setAiBaseUrl(baseUrl);
                settings_->setAiApiKey(apiKey);
                settings_->setAiModel(model);
                settings_->setPhoneSpeakReplies(speakReplies);
                if (deviceBridge_) {
                    deviceBridge_->syncAssistantConfig(baseUrl, apiKey, model, speakReplies);
                }
                if (!client_->isOnline() && (settings_->standaloneMode() || !apiKey.isEmpty())) {
                    chat_->setStatus(apiKey.isEmpty() ? tr("On-Device Assistant · Ready")
                                                      : tr("On-Device AI · %1").arg(model),
                                     ChatPage::Status::Ok);
                }
                showCore();
            });
    connect(connect_, &ConnectPage::openAccessibilityRequested, this, [this] {
        if (deviceBridge_ && deviceBridge_->isAvailable()) {
            const PhoneActionResult r = deviceBridge_->openSettings(u"accessibility"_s);
            chat_->addMessage(r.ok ? ChatPage::Kind::Step : ChatPage::Kind::Error, r.message);
        }
    });
    connect(connect_, &ConnectPage::openDefaultAssistantRequested, this, [this] {
        if (deviceBridge_ && deviceBridge_->isAvailable()) {
            const PhoneActionResult r = deviceBridge_->openSettings(u"assistant"_s);
            chat_->addMessage(r.ok ? ChatPage::Kind::Step : ChatPage::Kind::Error, r.message);
        }
    });

    connect(assistant_, &PhoneAssistant::busyChanged, this, [this](bool busy) {
        chat_->setBusy(busy);
        setLocalMode(busy ? std::optional<CoreMode>(CoreMode::Thinking) : std::nullopt);
    });
    connect(assistant_, &PhoneAssistant::stepExecuted, this, [this](const QString &summary, bool ok) {
        chat_->addMessage(ok ? ChatPage::Kind::Step : ChatPage::Kind::StepFailed, summary);
    });
    connect(assistant_, &PhoneAssistant::replyFinished, this, [this](const QString &replyText, bool speakReply) {
        chat_->endReply();
        chat_->addMessage(ChatPage::Kind::Nexa, replyText);
        if (speakReply && settings_->phoneSpeakReplies() && deviceBridge_ && deviceBridge_->isAvailable()) {
            setLocalMode(CoreMode::Speaking);
            deviceBridge_->speak(replyText);
        }
    });
    connect(assistant_, &PhoneAssistant::replyFailed, this, [this](const QString &error) {
        chat_->endReply();
        chat_->addMessage(ChatPage::Kind::Error, error);
    });

    bridgePollTimer_.setInterval(200);
    connect(&bridgePollTimer_, &QTimer::timeout, this, &PhoneWindow::pollBridgeEvents);
#ifdef Q_OS_ANDROID
    bridgePollTimer_.start();
#endif

    connect(call_, &CallPage::answerClicked, this, [this] {
        ringtone_->stop();
        client_->sendCallMode(settings_->callParallelWork(), settings_->callAutoSummary());
        if (!activeCallId_.isEmpty()) client_->acceptCall(activeCallId_);
    });
    connect(call_, &CallPage::declineClicked, this, [this] {
        callResumeTimer_.stop();
        ringtone_->stop();
        callListening_ = false;
        const QString cid = std::exchange(activeCallId_, {});
        if (!cid.isEmpty()) client_->declineCall(cid);
        pages_->setCurrentWidget(chat_);
    });
    connect(call_, &CallPage::endClicked, this, [this] {
        callResumeTimer_.stop();
        ringtone_->stop();
        callListening_ = false;
        const QString cid = std::exchange(activeCallId_, {});
        recorder_->discard();
        player_->stop(false);
        if (!cid.isEmpty()) {
            client_->endCall(cid);
        }
        if (!pendingCallSummary_.isEmpty()) {
            call_->showSummary(std::exchange(pendingCallSummary_, {}), std::exchange(pendingCallDuration_, 0));
            pages_->setCurrentWidget(call_);
        } else if (cid.isEmpty()) {
            pages_->setCurrentWidget(chat_);
        }
    });
    connect(call_, &CallPage::muteToggled, this, [this](bool muted) {
        if (!activeCallId_.isEmpty()) client_->setCallMuted(activeCallId_, muted);
        if (muted) {
            callResumeTimer_.stop();
            callListening_ = false;
            recorder_->discard();
            call_->setCallState(tr("Muted"), CoreMode::Idle);
        } else if (!activeCallId_.isEmpty() && pages_->currentWidget() == call_) {
            startCallListening();
        }
    });
    connect(call_, &CallPage::speakClicked, this, [this] {
        if (activeCallId_.isEmpty()) return;
        callResumeTimer_.stop();
        if (recorder_->isRecording()) {
            recorder_->stop();
            call_->setCallState(tr("Transcribing…"), CoreMode::Transcribing);
            return;
        }
        player_->stop(false);
        if (call_->isMuted()) call_->setMuted(false);
        startCallListening();
    });
    connect(call_, &CallPage::summarizeClicked, this, [this] {
        if (!activeCallId_.isEmpty()) {
            callResumeTimer_.stop();
            callListening_ = false;
            recorder_->discard();
            call_->setCallState(tr("Summarizing call…"), CoreMode::Thinking);
            client_->requestCallSummary(activeCallId_);
        }
    });
    connect(call_, &CallPage::summaryDoneClicked, this, [this] {
        pages_->setCurrentWidget(chat_);
    });

    connect(client_, &RemoteClient::stateChanged, this, &PhoneWindow::onStateChanged);
    connect(client_, &RemoteClient::welcomed, this, &PhoneWindow::onWelcomed);
    connect(client_, &RemoteClient::themeChanged, this, [this](const remote::ThemeStyle &style) {
        chat_->applyRemoteTheme(style);
        if (call_) call_->setTokens(chat_->tokens());
        if (!style.avatarName.trimmed().isEmpty()) activePersonaName_ = style.avatarName.trimmed();
        if (call_) {
            if (!style.avatarLook.isEmpty()) call_->setAvatarLook(avatarLookFromId(style.avatarLook));
            if (!style.avatarShape.isEmpty()) call_->setAvatarShape(avatarShapeFromId(style.avatarShape));
            if (style.avatarLook != u"custom"_s) call_->setCustomAvatarPixmap({});
        }
        if (style.avatarLook == u"custom"_s && !style.avatarUrl.isEmpty()) {
            if (style.avatarUrl != syncedAvatarUrl_) {
                const QString requestedUrl = style.avatarUrl;
                syncedAvatarUrl_ = requestedUrl;
                QPointer<PhoneWindow> self(this);
                client_->fetch(requestedUrl, [self, requestedUrl](Result<QByteArray> bytes) {
                    if (!self || self->syncedAvatarUrl_ != requestedUrl) return;
                    if (!bytes) {
                        self->syncedAvatarUrl_.clear();
                        return;
                    }
                    QPixmap pix;
                    if (pix.loadFromData(bytes.value()) && !pix.isNull()) {
                        self->chat_->setCustomAvatarPixmap(pix);
                        if (self->call_) self->call_->setCustomAvatarPixmap(pix);
                    }
                });
            }
        } else {
            syncedAvatarUrl_.clear();
            chat_->setCustomAvatarPixmap({});
            if (call_) call_->setCustomAvatarPixmap({});
        }
    });
    connect(client_, &RemoteClient::received, this, &PhoneWindow::onReceived);
    connect(client_, &RemoteClient::unauthorized, this, &PhoneWindow::onUnauthorized);
    connect(client_, &RemoteClient::certificateRejected, this, &PhoneWindow::onCertificateRejected);
    connect(client_, &RemoteClient::routesLearned, this, &PhoneWindow::onRoutesLearned);
    connect(client_, &RemoteClient::connectedVia, this, [this](const QString &via) {
        activeVia_ = via;
        // At home (adb, the Wi-Fi) it is simply connected; away, it says how.
        const bool away = !via.isEmpty() && via != u"adb"_s && via != u"Wi-Fi"_s;
        chat_->setStatus(away ? tr("Your PC · connected · via %1").arg(via) : tr("Your PC · connected"), ChatPage::Status::Ok);
        if (call_) call_->setRouteLabel(via);
        if (connect_) connect_->setConnectionStatus(true, via);
    });

    callResumeTimer_.setSingleShot(true);
    callResumeTimer_.setInterval(350);
    connect(&callResumeTimer_, &QTimer::timeout, this, [this] {
        if (activeCallId_.isEmpty() || pages_->currentWidget() != call_ || call_->phase() != CallPage::Phase::Active) {
            return;
        }
        if (!call_->isMuted() && settings_->callContinuousListen() && !recorder_->isRecording()
            && !player_->isPlaying() && localMode_ != CoreMode::Transcribing && localMode_ != CoreMode::Speaking) {
            startCallListening();
        }
    });

    connect(recorder_, &Recorder::recorded, this, &PhoneWindow::onRecorded);
    connect(recorder_, &Recorder::stopped, this, &PhoneWindow::onRecordingStopped);
    connect(recorder_, &Recorder::level, this, [this](double lvl) {
        if (pages_->currentWidget() == call_ && call_) {
            call_->setLevel(lvl);
        } else {
            chat_->setLevel(lvl);
        }
    });
    connect(recorder_, &Recorder::failed, this, [this](const QString &reason) {
        callResumeTimer_.stop();
        tapRecording_ = false;
        callListening_ = false;
        chat_->setRecording(false);
        if (call_) call_->setRecording(false);
        setLocalMode(std::nullopt);
        chat_->addMessage(ChatPage::Kind::Error, reason);
    });
    connect(player_, &SpeechPlayer::started, this, [this] {
        callResumeTimer_.stop();
        setLocalMode(CoreMode::Speaking);
    });
    connect(player_, &SpeechPlayer::finished, this, [this] {
        if (localMode_ == CoreMode::Speaking) setLocalMode(std::nullopt);
        if (!activeCallId_.isEmpty() && pages_->currentWidget() == call_ && call_->phase() == CallPage::Phase::Active) {
            client_->sendCallAudioDone(activeCallId_);
            if (!call_->isMuted() && settings_->callContinuousListen()) {
                callResumeTimer_.start(250);
            } else {
                call_->setCallState(call_->isMuted() ? tr("Muted") : tr("Tap Speak to talk"), CoreMode::Idle);
            }
        }
    });
    connect(player_, &SpeechPlayer::failed, this, [this](const QString &reason) {
        if (localMode_ == CoreMode::Speaking) setLocalMode(std::nullopt);
        chat_->addMessage(ChatPage::Kind::Error, reason);
        if (!activeCallId_.isEmpty() && pages_->currentWidget() == call_ && call_->phase() == CallPage::Phase::Active) {
            client_->sendCallAudioDone(activeCallId_);
            if (!call_->isMuted() && settings_->callContinuousListen()) callResumeTimer_.start(350);
        }
    });
}

PhoneWindow::~PhoneWindow() = default;

void PhoneWindow::setScheme(ThemeScheme scheme) {
    chat_->setScheme(scheme);
    if (call_) call_->setTokens(chat_->tokens());
}

void PhoneWindow::showEvent(QShowEvent *event) {
    QMainWindow::showEvent(event);
    updateSafeAreaInsets();
}

void PhoneWindow::resizeEvent(QResizeEvent *event) {
    QMainWindow::resizeEvent(event);
    updateSafeAreaInsets();
}

void PhoneWindow::updateSafeAreaInsets() {
#ifdef Q_OS_ANDROID
    if (!pages_) return;
    QJniEnvironment env;
    const auto clearJniError = [&env]() {
        if (env.checkAndClearExceptions()) return true;
        return false;
    };
    const QJniObject activity = QNativeInterface::QAndroidApplication::context();
    if (!activity.isValid() || clearJniError()) return;
    const QJniObject win = activity.callObjectMethod("getWindow", "()Landroid/view/Window;");
    if (!win.isValid() || clearJniError()) return;
    const QJniObject decor = win.callObjectMethod("getDecorView", "()Landroid/view/View;");
    if (!decor.isValid() || clearJniError()) return;
    const int decorHeightPx = decor.callMethod<jint>("getHeight");
    if (clearJniError() || decorHeightPx <= 0) return;
    const QJniObject insets = decor.callObjectMethod("getRootWindowInsets", "()Landroid/view/WindowInsets;");
    if (!insets.isValid() || clearJniError()) return;

    int topPx = 0;
    int bottomPx = 0;
    int leftPx = 0;
    int rightPx = 0;
    const jint sdkInt = QJniObject::getStaticField<jint>("android/os/Build$VERSION", "SDK_INT");
    clearJniError();
    if (sdkInt >= 30) {
        const jint sysBars = QJniObject::callStaticMethod<jint>("android/view/WindowInsets$Type", "systemBars");
        const jint cutout = QJniObject::callStaticMethod<jint>("android/view/WindowInsets$Type", "displayCutout");
        if (!clearJniError()) {
            const QJniObject rect = insets.callObjectMethod("getInsets", "(I)Landroid/graphics/Insets;", sysBars | cutout);
            if (rect.isValid() && !clearJniError()) {
                topPx = rect.getField<jint>("top");
                bottomPx = rect.getField<jint>("bottom");
                leftPx = rect.getField<jint>("left");
                rightPx = rect.getField<jint>("right");
                clearJniError();
            }
        }
    } else {
        topPx = insets.callMethod<jint>("getSystemWindowInsetTop");
        bottomPx = insets.callMethod<jint>("getSystemWindowInsetBottom");
        leftPx = insets.callMethod<jint>("getSystemWindowInsetLeft");
        rightPx = insets.callMethod<jint>("getSystemWindowInsetRight");
        clearJniError();
    }

    const qreal dpr = std::max<qreal>(1.0, devicePixelRatioF());
    const int topDp = std::max(0, int(std::lround(topPx / dpr)));
    const int bottomDp = std::max(0, int(std::lround(bottomPx / dpr)));
    const int leftDp = std::max(0, int(std::lround(leftPx / dpr)));
    const int rightDp = std::max(0, int(std::lround(rightPx / dpr)));
    const int decorHeightDp = int(std::lround(decorHeightPx / dpr));

    // Only pad when Android 15+ (SDK 35) edge-to-edge mode draws Qt's surface behind system/cutout bars;
    // when fitsSystemWindows or IME adjustResize has already inset our window height, avoid double margins.
    if (height() > decorHeightDp - (topDp + bottomDp) + 8) {
        pages_->setContentsMargins(leftDp, topDp, rightDp, bottomDp);
    } else {
        pages_->setContentsMargins(leftDp, 0, rightDp, 0);
    }
#endif
}

void PhoneWindow::start() {
    if (deviceBridge_) {
        deviceBridge_->syncAssistantConfig(settings_->aiBaseUrl(), settings_->aiApiKey(),
                                           settings_->aiModel(), settings_->phoneSpeakReplies());
    }
    chat_->setProBadge(settings_->proEntitled(), settings_->proPlan());
    chat_->setPcControls(pcControls_, false);
    syncOverlayRelayState();
    pair_->setDeviceName(settings_->deviceName());
    const RemoteEndpoint endpoint = settings_->endpoint();
    if (endpoint.isValid()) {
        pair_->setAddress(endpoint.port == RemoteEndpoint::kDefaultPort ? endpoint.host
                                                                        : u"%1:%2"_s.arg(endpoint.host).arg(endpoint.port));
    }
    if (!settings_->isPaired()) {
        if (settings_->standaloneMode()) {
            enterStandaloneMode();
            return;
        }
        showPairPage();
        return;
    }
    client_->setEndpoint(endpoint);
    client_->setPinnedFingerprint(settings_->fingerprint());
    client_->setToken(settings_->token());
    useLearnedRoutes();
    pages_->setCurrentWidget(chat_);
#ifdef Q_OS_ANDROID
    chat_->setVoiceAvailable(true);
#endif
    client_->connectToNexa();
}

void PhoneWindow::setDeviceBridge(IPhoneDeviceBridge *bridge) {
    deviceBridge_ = bridge ? bridge : defaultBridge_.get();
    if (assistant_) assistant_->setDeviceBridge(deviceBridge_);
    if (deviceBridge_ && deviceBridge_->isAvailable() && !bridgePollTimer_.isActive()) {
        bridgePollTimer_.start();
    }
}

void PhoneWindow::enterStandaloneMode() {
    settings_->setStandaloneMode(true);
    pages_->setCurrentWidget(chat_);
    if (deviceBridge_ && (deviceBridge_->isAvailable() || deviceBridge_->isSpeechRecognitionAvailable())) {
        chat_->setVoiceAvailable(true);
    }
    chat_->setStatus(assistant_ && assistant_->hasAiConfigured()
                         ? tr("On-Device AI · %1").arg(settings_->aiModel())
                         : tr("On-Device Assistant · Ready"),
                     ChatPage::Status::Ok);
    showCore();
}

void PhoneWindow::triggerAssistant(const QString &query) {
    if (!settings_->isPaired()) {
        enterStandaloneMode();
    } else {
        pages_->setCurrentWidget(chat_);
        if (deviceBridge_ && (deviceBridge_->isAvailable() || deviceBridge_->isSpeechRecognitionAvailable())) {
            chat_->setVoiceAvailable(true);
        }
    }
    show();
    raise();
    activateWindow();
    const QString trimmed = query.trimmed();
    if (!trimmed.isEmpty()) {
        submitPrompt(trimmed, true);
        return;
    }
    if (deviceBridge_ && deviceBridge_->isSpeechRecognitionAvailable()) {
        startNativeVoiceRecognition();
    } else if (client_->isOnline()) {
        tapRecording_ = true;
        wantTalk_ = false;
        beginRecording();
    }
}

void PhoneWindow::useLearnedRoutes() {
    QList<RemoteEndpoint> ways;
    const auto addCustom = [&ways](const QString &raw, const QString &via, bool isTunnel) {
        if (raw.trimmed().isEmpty()) return;
        if (std::optional<RemoteEndpoint> ep = RemoteEndpoint::parse(raw)) {
            ep->via = via;
            ep->tunnel = isTunnel;
            ways.append(*ep);
        }
    };
    // User-saved custom route URLs on the phone work even before the PC broadcasts them.
    addCustom(settings_->customTailscaleUrl(), u"Tailscale"_s, false);
    addCustom(settings_->customDomainUrl(), u"Cloudflare"_s, true);
    addCustom(settings_->customNgrokUrl(), u"ngrok"_s, true);
    for (const RemoteRoute &route : settings_->routes()) {
        if (const std::optional<RemoteEndpoint> way = RemoteEndpoint::fromRoute(route)) ways.append(*way);
    }
    client_->setPreferredRoute(settings_->preferredRoute());
    client_->setAlternates(ways);
}

void PhoneWindow::syncConnectPage() {
    if (!connect_) return;
    ConnectPage::State st;
    st.preferredRoute = settings_->preferredRoute();
    st.activeVia = activeVia_;
    st.online = client_->isOnline();
    const RemoteEndpoint ep = settings_->endpoint();
    if (ep.isValid()) st.primaryAddress = ep.url();
    st.fingerprint = settings_->fingerprint();
    st.learnedRoutes = settings_->routes();
    st.customTailscale = settings_->customTailscaleUrl();
    st.customDomain = settings_->customDomainUrl();
    st.customNgrok = settings_->customNgrokUrl();
    st.callNumber = settings_->callPhoneNumber();
    st.continuousListen = settings_->callContinuousListen();
    st.parallelWork = settings_->callParallelWork();
    st.autoSummary = settings_->callAutoSummary();
    st.lastSummary = settings_->lastCallSummary();
    st.accessibilityEnabled = deviceBridge_ && deviceBridge_->isAccessibilityEnabled();
    st.aiPreset = settings_->aiProviderPreset();
    st.aiBaseUrl = settings_->aiBaseUrl();
    st.aiApiKey = settings_->aiApiKey();
    st.aiModel = settings_->aiModel();
    st.phoneSpeakReplies = settings_->phoneSpeakReplies();
    st.proEntitled = settings_->proEntitled();
    st.proPlan = settings_->proPlan();
    st.proEmail = settings_->proEmail();
    st.proBaseUrl = settings_->proBaseUrl();
    st.proLicenseToken = settings_->proLicenseToken();
    st.proModel = settings_->proModel();
    connect_->load(st);
}

void PhoneWindow::openConnectPage() {
    syncConnectPage();
    pages_->setCurrentWidget(connect_);
}

void PhoneWindow::onRoutesLearned(const QList<RemoteRoute> &routes, const QString &fingerprint) {
    if (!routes.isEmpty()) settings_->setRoutes(routes);
    // Nexa's own certificate, for the direct ways (Tailscale, the Wi-Fi): taken only while connected over adb — the
    // phone's own loopback, which no one on a network or at a tunnel stands in — and only if none is trusted yet.
    if (!fingerprint.isEmpty() && settings_->fingerprint().isEmpty() && !client_->endpointInUse().tls) {
        settings_->setFingerprint(fingerprint);
        client_->setPinnedFingerprint(fingerprint);
        qWarning().noquote() << "nexa routes: took the PC's certificate over adb";
    }
    useLearnedRoutes();
}

void PhoneWindow::pairWith(const QString &address, const QString &code, const QString &name) {
    showPairPage();
    pair_->setAddress(address);
    if (!name.isEmpty()) pair_->setDeviceName(name);
    onPairRequested(address, code, pair_->deviceName());
}

void PhoneWindow::showPairPage(const QString &reason) {
    if (!reason.isEmpty()) qWarning().noquote() << "nexa pairing:" << reason;
    pendingTrust_.reset();
    pair_->hideTrust();
    pair_->setBusy(false);
    pair_->setError(reason);
    pages_->setCurrentWidget(pair_);
}

void PhoneWindow::onPairRequested(const QString &address, const QString &code, const QString &name) {
    const std::optional<RemoteEndpoint> endpoint = RemoteEndpoint::parse(address);
    if (!endpoint) {
        pair_->setError(tr("That is not an address Nexa can be reached at."));
        return;
    }
    pendingTrust_.reset();
    pair_->setBusy(true);
    settings_->setDeviceName(name);
    client_->disconnectFromNexa();
    client_->setEndpoint(*endpoint);
    client_->setPinnedFingerprint(settings_->fingerprint());
    pairAfterTrust(*endpoint, code, name);
}

// Nexa's certificate is its own, so no authority vouches for it: the user does, once, by comparing
// the fingerprint with the one Settings → Remote shows. The same fingerprint again needs no asking.
void PhoneWindow::pairAfterTrust(const RemoteEndpoint &endpoint, const QString &code, const QString &name) {
    QPointer<PhoneWindow> self(this);
    client_->probe([self, endpoint, code, name](Result<RemoteClient::Certificate> probed) {
        if (!self) return;
        if (!probed) {
            self->showPairPage(tr("Nexa could not be reached at %1: %2").arg(endpoint.host, probed.error().message));
            return;
        }
        const RemoteClient::Certificate &certificate = probed.value();
        if (certificate.trusted || certificate.fingerprint == self->settings_->fingerprint()) {
            self->client_->setPinnedFingerprint(certificate.fingerprint);
            self->pairNow(endpoint, code, name);
            return;
        }
        // Inline non-blocking verification card on PairPage (never nested QMessageBox::exec() on Android).
        self->pendingTrust_ = PendingTrust{endpoint, code, name, certificate.fingerprint};
        self->pages_->setCurrentWidget(self->pair_);
        self->pair_->askTrust(endpoint.host, certificate.fingerprint);
    });
}

void PhoneWindow::pairNow(const RemoteEndpoint &endpoint, const QString &code, const QString &name) {
    qWarning().noquote() << "nexa pairing: asking" << endpoint.url(u"/api/pair"_s);
    QPointer<PhoneWindow> self(this);
    client_->pair(code, name, [self, endpoint](Result<QString> token) {
        if (!self) return;
        if (!token) {
            self->showPairPage(token.error().message);
            return;
        }
        qWarning().noquote() << "nexa pairing: paired with" << endpoint.host;
        self->settings_->save(endpoint, token.value(), self->client_->pinnedFingerprint());
        self->pair_->setBusy(false);
        self->pair_->setError({});
        self->chat_->clear();
        self->pages_->setCurrentWidget(self->chat_);
        self->client_->connectToNexa();
    });
}

void PhoneWindow::onStateChanged(RemoteClient::State state, const QString &detail) {
    const bool online = (state == RemoteClient::State::Online);
    switch (state) {
    case RemoteClient::State::Online:
        chat_->setStatus(tr("Your PC · connected"), ChatPage::Status::Ok);
        break;
    case RemoteClient::State::Connecting:
        chat_->setStatus(tr("connecting…"), ChatPage::Status::Plain);
        break;
    case RemoteClient::State::Waiting:
        chat_->setStatus(detail, ChatPage::Status::Warn);
        if (connect_) connect_->setConnectionStatus(false, activeVia_);
        break;
    case RemoteClient::State::Offline:
        chat_->setStatus(detail.isEmpty() ? tr("offline") : detail, ChatPage::Status::Warn);
        if (connect_) connect_->setConnectionStatus(false, activeVia_);
        break;
    }
    chat_->setPcControls(pcControls_, online);
    syncOverlayRelayState();
    if (!online && overlayPcPending_) {
        overlayPcPending_ = false;
        overlayPcAccum_.clear();
        if (deviceBridge_) deviceBridge_->pushOverlayPcReply(tr("PC offline"), tr("Connection to your PC was lost."), true);
    }
    showCore();
}

void PhoneWindow::onWelcomed(const QString &device, bool voice, bool busy, const QString &mode) {
    device_ = device;
    // The phone's own name (as it was paired) says nothing here; the pill keeps to what the phone is connected to.
    chat_->setStatus(tr("Your PC · connected"), ChatPage::Status::Ok);
    chat_->setVoiceAvailable(voice || (deviceBridge_ && deviceBridge_->isSpeechRecognitionAvailable()));
    // The PC sends its lock and what waits right after the welcome: whatever was shown before is out of date.
    chat_->setLocked(false, {});
    chat_->setPcControls(pcControls_, true);
    chat_->clearApprovals();
    chat_->setBusy(busy);
    pcMode_ = coreModeFromKey(mode).value_or(busy ? CoreMode::Thinking : CoreMode::Idle);
    pcNodes_ = NoNode;
    client_->sendCallMode(settings_->callParallelWork(), settings_->callAutoSummary());
    if (connect_) connect_->setConnectionStatus(true, activeVia_);
    syncOverlayRelayState();
    showCore();
}

void PhoneWindow::onReceived(const remote::ServerMessage &message) {
    using Type = remote::ServerMessage::Type;
    switch (message.type) {
    case Type::Accepted:
        chat_->endReply();
        chat_->addMessage(message.source == u"pc"_s ? ChatPage::Kind::FromPc : ChatPage::Kind::User,
                          message.text, message.attachments);
        break;
    case Type::Delta:
        chat_->appendReply(message.text);
        if (overlayPcPending_) {
            overlayPcAccum_ += message.text;
            if (deviceBridge_) deviceBridge_->pushOverlayPcReply(tr("PC replying…"), overlayPcAccum_, false);
        }
        break;
    case Type::Step:
        chat_->addMessage(message.ok ? ChatPage::Kind::Step : ChatPage::Kind::StepFailed, message.text);
        if (overlayPcPending_ && deviceBridge_) {
            deviceBridge_->pushOverlayPcReply(message.text, overlayPcAccum_, false);
        }
        break;
    case Type::Finished:
        chat_->endReply();
        if (localMode_ == CoreMode::Transcribing) setLocalMode(std::nullopt);
        if (overlayPcPending_) {
            overlayPcPending_ = false;
            const QString reply = overlayPcAccum_.trimmed().isEmpty() ? tr("Done on PC.") : overlayPcAccum_.trimmed();
            overlayPcAccum_.clear();
            if (deviceBridge_) deviceBridge_->pushOverlayPcReply(tr("Done"), reply, true);
        }
        break;
    case Type::Failed:
        chat_->endReply();
        chat_->addMessage(ChatPage::Kind::Error, message.text);
        if (localMode_ == CoreMode::Transcribing) setLocalMode(std::nullopt);
        if (overlayPcPending_) {
            overlayPcPending_ = false;
            overlayPcAccum_.clear();
            if (deviceBridge_) deviceBridge_->pushOverlayPcReply(tr("PC error"), message.text, true);
        }
        break;
    case Type::Transcript:
        chat_->addMessage(ChatPage::Kind::Heard, u"“%1”"_s.arg(message.text));
        if (localMode_ == CoreMode::Transcribing) setLocalMode(std::nullopt);
        break;
    case Type::Speech: {
        QPointer<PhoneWindow> self(this);
        client_->fetch(message.url, [self](Result<QByteArray> wav) {
            if (!self) return;
            if (wav) self->player_->play(wav.value());
        });
        break;
    }
    case Type::Busy:
        chat_->setBusy(message.busy);
        break;
    case Type::State:
        pcMode_ = coreModeFromKey(message.mode).value_or(CoreMode::Idle);
        pcNodes_ = nodesFromNames(message.nodes);
        showCore();
        break;
    case Type::Error:
        chat_->addMessage(ChatPage::Kind::Error, message.text);
        if (localMode_ == CoreMode::Transcribing) setLocalMode(std::nullopt);
        if (overlayPcPending_) {
            overlayPcPending_ = false;
            overlayPcAccum_.clear();
            if (deviceBridge_) deviceBridge_->pushOverlayPcReply(tr("PC error"), message.text, true);
        }
        break;
    case Type::Lock:
        chat_->setLocked(message.locked, message.text);
        pcControls_.hardcoreLocked = message.locked;
        chat_->setPcControls(pcControls_, client_->isOnline());
        break;
    case Type::Controls:
        pcControls_ = message.controls;
        chat_->setPcControls(pcControls_, client_->isOnline());
        break;
    case Type::Account:
        handleAccountSync(message.account);
        break;
    case Type::Approval:
        chat_->addApproval(message.id, message.agent, message.tool, message.text);
        break;
    case Type::Settled:
        chat_->settleApproval(message.id);
        break;
    case Type::CallIncoming:
        activeCallId_ = message.callId;
        call_->showIncoming(message.caller.isEmpty()
                                ? (activePersonaName_.isEmpty() ? tr("Nexa") : activePersonaName_)
                                : message.caller,
                            message.reason);
        pages_->setCurrentWidget(call_);
        ringtone_->start();
        break;
    case Type::CallAccepted:
        ringtone_->stop();
        activeCallId_ = message.callId;
        pendingCallSummary_.clear();
        pendingCallDuration_ = 0;
        call_->showActive(activePersonaName_.isEmpty() ? tr("Nexa") : activePersonaName_, activeVia_);
        pages_->setCurrentWidget(call_);
        if (!call_->isMuted() && settings_->callContinuousListen()) {
            startCallListening();
        } else {
            call_->setCallState(tr("Tap Speak to talk"), CoreMode::Idle);
        }
        break;
    case Type::CallEnded:
        callResumeTimer_.stop();
        ringtone_->stop();
        callListening_ = false;
        activeCallId_.clear();
        recorder_->discard();
        player_->stop(false);
        if (!pendingCallSummary_.isEmpty()) {
            call_->showSummary(std::exchange(pendingCallSummary_, {}), std::exchange(pendingCallDuration_, 0));
            pages_->setCurrentWidget(call_);
        } else {
            pages_->setCurrentWidget(chat_);
        }
        break;
    case Type::CallState:
        if (pages_->currentWidget() == call_ && call_->phase() == CallPage::Phase::Active) {
            const QString s = message.callState;
            const CoreMode m = s == u"speaking"_s  ? CoreMode::Speaking
                             : s == u"thinking"_s  ? CoreMode::Thinking
                             : s == u"listening"_s ? CoreMode::Listening
                                                   : CoreMode::Idle;
            call_->setCallState(s == u"listening"_s ? tr("Listening…")
                              : s == u"thinking"_s  ? tr("Thinking…")
                              : s == u"speaking"_s  ? tr("Speaking…")
                              : s.isEmpty()         ? tr("Connected")
                                                    : s,
                                m);
            if (s == u"listening"_s && !call_->isMuted() && settings_->callContinuousListen()
                && !recorder_->isRecording() && localMode_ != CoreMode::Speaking) {
                startCallListening();
            }
        }
        break;
    case Type::CallTranscript:
        if (call_) call_->setCaption(message.source, message.text);
        break;
    case Type::CallTask:
        if (call_) call_->upsertTask(message.id, message.title, message.status, message.text);
        break;
    case Type::CallSummary:
        if (!message.summary.trimmed().isEmpty()) {
            settings_->setLastCallSummary(message.summary);
            if (connect_) connect_->setLastSummary(message.summary);
            chat_->addMessage(ChatPage::Kind::Nexa, message.summary);
            if (!activeCallId_.isEmpty()) {
                pendingCallSummary_ = message.summary;
                pendingCallDuration_ = message.durationSec;
            } else if (pages_->currentWidget() == connect_ || pages_->currentWidget() == call_) {
                call_->showSummary(message.summary, message.durationSec);
                pages_->setCurrentWidget(call_);
            }
        }
        break;
    case Type::Welcome:
    case Type::Pong:
    case Type::Routes:      // the client says them (routesLearned)
    case Type::Theme:       // handled by RemoteClient::themeChanged
        break;
    }
}

void PhoneWindow::onUnauthorized(const QString &reason) {
    settings_->forgetToken();
    showPairPage(reason.isEmpty() ? tr("This phone is no longer paired. Pair it again.") : reason);
}

void PhoneWindow::onCertificateRejected(const QString &fingerprint) {
    chat_->addMessage(ChatPage::Kind::Error,
                      tr("Nexa's certificate is not the one you trusted (it shows %1). If Nexa was set up "
                         "again on the PC, forget this PC and pair once more; otherwise someone may be in "
                         "between.").arg(fingerprint));
}

void PhoneWindow::onAsk(const QString &text) {
    submitPrompt(text, false);
}

void PhoneWindow::submitPrompt(const QString &text, bool fromVoice) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) return;

    if (tryPcControlPrompt(trimmed, fromVoice)) return;

    if (assistant_) {
        const PhoneAssistant::LocalCommandOutcome local = assistant_->tryLocalCommand(trimmed, client_->isOnline());
        if (local.handled) {
            chat_->endReply();
            chat_->addMessage(fromVoice ? ChatPage::Kind::Heard : ChatPage::Kind::User,
                              fromVoice ? u"“%1”"_s.arg(trimmed) : trimmed);
            chat_->addMessage(local.ok ? ChatPage::Kind::Step : ChatPage::Kind::StepFailed, local.stepLabel);
            chat_->addMessage(local.ok ? ChatPage::Kind::Nexa : ChatPage::Kind::Error, local.reply);
            if (fromVoice && settings_->phoneSpeakReplies() && deviceBridge_ && deviceBridge_->isAvailable()) {
                setLocalMode(CoreMode::Speaking);
                deviceBridge_->speak(local.reply);
            }
            return;
        }
    }

    if (client_->isOnline()) {
        if (!client_->ask(trimmed)) chat_->addMessage(ChatPage::Kind::Error, tr("Not connected to Nexa."));
        return;
    }

    chat_->endReply();
    chat_->addMessage(fromVoice ? ChatPage::Kind::Heard : ChatPage::Kind::User,
                      fromVoice ? u"“%1”"_s.arg(trimmed) : trimmed);
    if (assistant_) {
        assistant_->askAi(trimmed, fromVoice && settings_->phoneSpeakReplies());
    } else {
        chat_->addMessage(ChatPage::Kind::Error, tr("Not connected to Nexa."));
    }
}

void PhoneWindow::onAskWithFiles(const QString &text, const QStringList &filePaths) {
    QPointer<PhoneWindow> self(this);
    client_->uploadAsk(text, filePaths, [self](Result<void> res) {
        if (self && !res) self->chat_->addMessage(ChatPage::Kind::Error, res.error().message);
    });
}

void PhoneWindow::syncOverlayRelayState() {
    if (deviceBridge_) {
        deviceBridge_->syncPcRelayState(client_->isOnline(), settings_->proEntitled(), settings_->proPlan());
    }
}

void PhoneWindow::handleAccountSync(const remote::AccountSync &account) {
    settings_->setProEntitled(account.proEntitled);
    settings_->setProPlan(account.plan);
    settings_->setProEmail(account.email);

    if (account.proEntitled && !account.nexaAiToken.trimmed().isEmpty()) {
        const QString baseUrl = account.nexaAiBaseUrl.trimmed().isEmpty()
                                    ? u"https://nexadownloadmanager.com/api/assistant/v1"_s
                                    : account.nexaAiBaseUrl.trimmed();
        const QString model = account.nexaAiModel.trimmed().isEmpty()
                                  ? u"nexa-fast"_s
                                  : account.nexaAiModel.trimmed();
        const QString token = account.nexaAiToken.trimmed();
        settings_->setProBaseUrl(baseUrl);
        settings_->setProLicenseToken(token);
        settings_->setProModel(model);
        settings_->setAiProviderPreset(u"nexa-ai"_s);
        settings_->setAiBaseUrl(baseUrl);
        settings_->setAiApiKey(token);
        settings_->setAiModel(model);
        if (deviceBridge_) {
            deviceBridge_->syncAssistantConfig(baseUrl, token, model, settings_->phoneSpeakReplies());
        }
        chat_->setProBadge(true, account.plan);
        if (!proNoticeShown_) {
            proNoticeShown_ = true;
            const QString tier = account.plan.trimmed().isEmpty() ? u"Pro"_s : account.plan.trimmed();
            chat_->addMessage(ChatPage::Kind::Step,
                              tr("✦ Nexa %1 detected — Nexa AI provider automatically configured on this phone.").arg(tier));
        }
    } else if (!account.proEntitled) {
        settings_->setProLicenseToken({});
        if (settings_->aiProviderPreset() == u"nexa-ai"_s) {
            settings_->setAiApiKey({});
            if (deviceBridge_) {
                deviceBridge_->syncAssistantConfig(settings_->aiBaseUrl(), {}, settings_->aiModel(),
                                                   settings_->phoneSpeakReplies());
            }
        }
        chat_->setProBadge(false, {});
    } else {
        chat_->setProBadge(true, account.plan);
    }

    syncOverlayRelayState();
    syncConnectPage();
    showCore();
}

void PhoneWindow::onPcControlToggled(const QString &control, bool enabled) {
    if (client_->isOnline()) {
        if (!client_->setPcControl(control, enabled)) {
            chat_->addMessage(ChatPage::Kind::Error, tr("Could not update PC control — check connection."));
            chat_->setPcControls(pcControls_, false);
            return;
        }
        if (control == u"screen"_s) {
            pcControls_.screenShared = enabled;
            chat_->addMessage(ChatPage::Kind::Step, enabled ? tr("PC Screen sharing turned ON.") : tr("PC Screen sharing turned OFF."));
        } else if (control == u"camera"_s) {
            pcControls_.cameraShared = enabled;
            chat_->addMessage(ChatPage::Kind::Step, enabled ? tr("PC Camera sharing turned ON.") : tr("PC Camera sharing turned OFF."));
        } else if (control == u"hardcore"_s) {
            pcControls_.hardcoreSwitch = enabled;
            chat_->addMessage(ChatPage::Kind::Step, enabled ? tr("PC Hardcore Lock mode enabled.") : tr("PC Hardcore Lock mode disabled."));
        }
        chat_->setPcControls(pcControls_, true);
        return;
    }

    chat_->setPcControls(pcControls_, false);
    if (control == u"camera"_s) {
        onPhoneCameraSnap();
    } else if (control == u"screen"_s && deviceBridge_ && deviceBridge_->isAvailable()) {
        const PhoneActionResult snap = deviceBridge_->uiSnapshot();
        chat_->addMessage(snap.ok ? ChatPage::Kind::Step : ChatPage::Kind::Error, snap.message);
    } else if (control == u"hardcore"_s) {
        chat_->addMessage(ChatPage::Kind::Error, tr("Connect to your PC first to toggle Hardcore Lock."));
    } else {
        chat_->addMessage(ChatPage::Kind::Error, tr("Connect to your PC first to toggle PC Screen sharing."));
    }
}

void PhoneWindow::onPhoneCameraSnap(const QString &prompt, const QString &facing) {
    if (!deviceBridge_ || !deviceBridge_->isAvailable()) {
        chat_->addMessage(ChatPage::Kind::Error, tr("Phone camera snapshot is only available on Android."));
        return;
    }
#if QT_CONFIG(permissions)
    QCameraPermission cameraPerm;
    switch (qApp->checkPermission(cameraPerm)) {
    case Qt::PermissionStatus::Undetermined:
        qApp->requestPermission(cameraPerm, this, [this, prompt, facing](const QPermission &permission) {
            if (permission.status() == Qt::PermissionStatus::Granted) onPhoneCameraSnap(prompt, facing);
            else chat_->addMessage(ChatPage::Kind::Error, tr("Allow camera permission for Nexa in Android Settings."));
        });
        return;
    case Qt::PermissionStatus::Denied:
        chat_->addMessage(ChatPage::Kind::Error, tr("Allow camera permission for Nexa in Android Settings."));
        return;
    case Qt::PermissionStatus::Granted:
        break;
    }
#endif
    const PhoneActionResult cap = deviceBridge_->captureCameraPhoto(facing.isEmpty() ? u"back"_s : facing);
    if (!cap.ok || cap.message.trimmed().isEmpty()) {
        chat_->addMessage(ChatPage::Kind::Error, cap.message.isEmpty() ? tr("Could not capture camera frame.") : cap.message);
        return;
    }
    const QString q = prompt.trimmed().isEmpty() ? tr("What do you see in this photo?") : prompt.trimmed();
    chat_->endReply();
    chat_->addMessage(ChatPage::Kind::Step, tr("📷 Captured phone camera snapshot."));
    chat_->addMessage(ChatPage::Kind::User, q);

    if (assistant_ && assistant_->hasAiConfigured()) {
        assistant_->askAiWithImage(q, cap.message, settings_->phoneSpeakReplies());
        return;
    }
    if (client_->isOnline()) {
        const QByteArray jpegBytes = QByteArray::fromBase64(cap.message.toLatin1());
        const QString cacheDir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
        QDir().mkpath(cacheDir);
        const QString filePath = cacheDir + u"/nexa_cam_%1.jpg"_s.arg(QDateTime::currentMSecsSinceEpoch());
        QFile f(filePath);
        if (f.open(QIODevice::WriteOnly)) {
            f.write(jpegBytes);
            f.close();
            onAskWithFiles(q, {filePath});
            return;
        }
    }
    chat_->addMessage(ChatPage::Kind::Error,
                      tr("Camera snapshot captured, but no AI provider is configured. Connect to your Nexa Pro PC "
                         "(syncs Nexa AI automatically) or set an API key in Connect & Assistant."));
}

bool PhoneWindow::tryPcControlPrompt(const QString &text, bool fromVoice) {
    const QString lower = text.trimmed().toLower();
    static const QRegularExpression unlockRx(u"^(?:please\\s+)?unlock\\s+(?:my\\s+|the\\s+)?pc\\b"_s);
    if (unlockRx.match(lower).hasMatch()) {
        if (!client_->isOnline()) return false;
        chat_->endReply();
        chat_->addMessage(fromVoice ? ChatPage::Kind::Heard : ChatPage::Kind::User,
                          fromVoice ? u"“%1”"_s.arg(text) : text);
        client_->unlock();
        chat_->addMessage(ChatPage::Kind::Step, tr("Unlocking your PC."));
        if (fromVoice && settings_->phoneSpeakReplies() && deviceBridge_ && deviceBridge_->isAvailable()) {
            setLocalMode(CoreMode::Speaking);
            deviceBridge_->speak(tr("Unlocking your PC."));
        }
        return true;
    }

    static const QRegularExpression ctrlRx(
        u"^(?:(?:hey|ok)\\s+nexa\\s*,?\\s+)?(?:please\\s+)?(turn\\s+on|enable|start|share|turn\\s+off|disable|stop|unshare)\\s+"
        "(?:the\\s+|my\\s+)?(?:pc\\s+)?(screen\\s+shar(?:e|ing)|pc\\s+screen|camera\\s+shar(?:e|ing)|pc\\s+camera|hardcore(?:\\s+(?:mode|lock))?)\\b"_s);
    if (const QRegularExpressionMatch m = ctrlRx.match(lower); m.hasMatch()) {
        const QString verb = m.captured(1);
        const QString target = m.captured(2);
        const bool on = verb.startsWith(u"turn on"_s) || verb == u"enable"_s || verb == u"start"_s || verb == u"share"_s;
        const QString ctrl = target.contains(u"screen"_s) ? u"screen"_s
                           : target.contains(u"camera"_s) ? u"camera"_s
                                                          : u"hardcore"_s;
        if (!client_->isOnline()) return false;
        chat_->endReply();
        chat_->addMessage(fromVoice ? ChatPage::Kind::Heard : ChatPage::Kind::User,
                          fromVoice ? u"“%1”"_s.arg(text) : text);
        onPcControlToggled(ctrl, on);
        const QString spoken = tr("PC %1 %2.").arg(ctrl, on ? tr("turned on") : tr("turned off"));
        if (fromVoice && settings_->phoneSpeakReplies() && deviceBridge_ && deviceBridge_->isAvailable()) {
            setLocalMode(CoreMode::Speaking);
            deviceBridge_->speak(spoken);
        }
        return true;
    }
    return false;
}

void PhoneWindow::onTalkPressed() {
    if (deviceBridge_ && deviceBridge_->isSpeechRecognitionAvailable()) {
        if (nativeSttActive_) {
            deviceBridge_->stopSpeechRecognition();
            nativeSttActive_ = false;
            chat_->setRecording(false);
            setLocalMode(std::nullopt);
            return;
        }
        startNativeVoiceRecognition();
        return;
    }
    // A tap while a tapped recording runs sends it.
    if (recorder_->isRecording() && tapRecording_) {
        recorder_->stop();
        pressClock_.invalidate();
        return;
    }
    pressClock_.start();
    wantTalk_ = true;
    tapRecording_ = false;
    if (recorder_->isRecording()) return;
#if QT_CONFIG(permissions)
    QMicrophonePermission microphone;
    switch (qApp->checkPermission(microphone)) {
    case Qt::PermissionStatus::Undetermined:
        qApp->requestPermission(microphone, this, [this](const QPermission &permission) {
            if (permission.status() == Qt::PermissionStatus::Granted) beginRecording();
            else chat_->addMessage(ChatPage::Kind::Error, tr("Without the microphone, Nexa cannot hear you."));
        });
        return;
    case Qt::PermissionStatus::Denied:
        chat_->addMessage(ChatPage::Kind::Error, tr("Allow the microphone for Nexa in the phone's settings."));
        return;
    case Qt::PermissionStatus::Granted:
        break;
    }
#endif
    beginRecording();
}

void PhoneWindow::startCallListening() {
    if (activeCallId_.isEmpty() || !call_ || call_->isMuted() || call_->phase() != CallPage::Phase::Active) return;
    if (recorder_->isRecording()) return;
    callListening_ = true;
#if QT_CONFIG(permissions)
    QMicrophonePermission microphone;
    switch (qApp->checkPermission(microphone)) {
    case Qt::PermissionStatus::Undetermined:
        qApp->requestPermission(microphone, this, [this](const QPermission &permission) {
            if (permission.status() == Qt::PermissionStatus::Granted) {
                beginRecording();
            } else {
                callListening_ = false;
                call_->setCallState(tr("Mic permission denied"), CoreMode::Offline);
            }
        });
        return;
    case Qt::PermissionStatus::Denied:
        callListening_ = false;
        call_->setCallState(tr("Allow microphone in Settings"), CoreMode::Offline);
        return;
    case Qt::PermissionStatus::Granted:
        break;
    }
#endif
    beginRecording();
}

void PhoneWindow::beginRecording() {
    // The button was let go while the permission was being asked for — unless that was a tap or an active call.
    if (!wantTalk_ && !tapRecording_ && !callListening_) return;
    callResumeTimer_.stop();
    callSentAudio_ = false;
    player_->stop(false);   // cut reply silently without re-entering startCallListening()
    recorder_->start();
    if (!recorder_->isRecording()) {
        callListening_ = false;
        return;
    }
    if (tapRecording_ || callListening_) recorder_->setStopOnSilence(true);
    chat_->setRecording(true);
    if (call_ && callListening_) {
        call_->setRecording(true);
        call_->setCallState(tr("Listening…"), CoreMode::Listening);
    }
    chat_->setStatus(tr("listening…"), ChatPage::Status::Recording);
    setLocalMode(CoreMode::Listening);
}

void PhoneWindow::startNativeVoiceRecognition() {
    if (!deviceBridge_ || !deviceBridge_->isSpeechRecognitionAvailable()) return;
    if (deviceBridge_->isSpeaking()) deviceBridge_->stopSpeaking();
#if QT_CONFIG(permissions)
    QMicrophonePermission microphone;
    switch (qApp->checkPermission(microphone)) {
    case Qt::PermissionStatus::Undetermined:
        qApp->requestPermission(microphone, this, [this](const QPermission &permission) {
            if (permission.status() == Qt::PermissionStatus::Granted) startNativeVoiceRecognition();
            else chat_->addMessage(ChatPage::Kind::Error, tr("Without the microphone, Nexa cannot hear you."));
        });
        return;
    case Qt::PermissionStatus::Denied:
        chat_->addMessage(ChatPage::Kind::Error, tr("Allow the microphone for Nexa in the phone's settings."));
        return;
    case Qt::PermissionStatus::Granted:
        break;
    }
#endif
    const PhoneActionResult res = deviceBridge_->startSpeechRecognition();
    if (!res.ok) {
        chat_->addMessage(ChatPage::Kind::Error, res.message);
        return;
    }
    nativeSttActive_ = true;
    chat_->setRecording(true);
    chat_->setStatus(tr("listening on phone…"), ChatPage::Status::Recording);
    setLocalMode(CoreMode::Listening);
    if (!bridgePollTimer_.isActive()) bridgePollTimer_.start();
}

void PhoneWindow::pollBridgeEvents() {
    if (!deviceBridge_) return;
    const QList<PhoneBridgeEvent> events = deviceBridge_->pollEvents();
    for (const PhoneBridgeEvent &ev : events) {
        if (ev.type == u"assist"_s) {
            triggerAssistant(ev.text);
        } else if (ev.type == u"pair"_s && !ev.address.isEmpty() && !ev.code.isEmpty()) {
            pairWith(ev.address, ev.code, ev.name);
        } else if (ev.type == u"stt_ready"_s) {
            nativeSttActive_ = true;
            chat_->setRecording(true);
            setLocalMode(CoreMode::Listening);
        } else if (ev.type == u"stt_partial"_s && !ev.text.isEmpty()) {
            chat_->setCore(CoreMode::Listening, VoiceNode, u"“%1”"_s.arg(ev.text));
        } else if (ev.type == u"stt_rms"_s) {
            chat_->setLevel(ev.level);
        } else if (ev.type == u"stt_final"_s) {
            nativeSttActive_ = false;
            chat_->setRecording(false);
            setLocalMode(std::nullopt);
            if (!client_->isOnline() && settings_->standaloneMode()) {
                chat_->setStatus(assistant_ && assistant_->hasAiConfigured()
                                     ? tr("On-Device AI · %1").arg(settings_->aiModel())
                                     : tr("On-Device Assistant · Ready"),
                                 ChatPage::Status::Ok);
            } else {
                onStateChanged(client_->state(), device_);
            }
            if (!ev.text.trimmed().isEmpty()) submitPrompt(ev.text.trimmed(), true);
        } else if (ev.type == u"stt_error"_s) {
            nativeSttActive_ = false;
            chat_->setRecording(false);
            setLocalMode(std::nullopt);
            if (!client_->isOnline() && settings_->standaloneMode()) {
                chat_->setStatus(assistant_ && assistant_->hasAiConfigured()
                                     ? tr("On-Device AI · %1").arg(settings_->aiModel())
                                     : tr("On-Device Assistant · Ready"),
                                 ChatPage::Status::Ok);
            } else {
                onStateChanged(client_->state(), device_);
            }
        } else if (ev.type == u"tts_done"_s) {
            if (localMode_ == CoreMode::Speaking) setLocalMode(std::nullopt);
        } else if (ev.type == u"pc_overlay_ask"_s) {
            const QString q = ev.text.trimmed();
            if (q.isEmpty()) continue;
            if (!client_->isOnline()) {
                if (deviceBridge_) {
                    deviceBridge_->pushOverlayPcReply(tr("PC offline"), tr("Connect your phone to your PC first."), true);
                }
                continue;
            }
            overlayPcPending_ = true;
            overlayPcAccum_.clear();
            if (deviceBridge_) deviceBridge_->pushOverlayPcReply(tr("Sending to PC…"), {}, false);
            if (!client_->ask(q)) {
                overlayPcPending_ = false;
                if (deviceBridge_) {
                    deviceBridge_->pushOverlayPcReply(tr("PC offline"), tr("Could not reach your PC."), true);
                }
            }
        } else if (ev.type == u"pc_overlay_image"_s) {
            const QString q = ev.text.trimmed().isEmpty() ? tr("Describe what you see.") : ev.text.trimmed();
            const QString filePath = ev.address.trimmed();
            if (!client_->isOnline() || filePath.isEmpty()) {
                if (deviceBridge_) {
                    deviceBridge_->pushOverlayPcReply(tr("PC offline"), tr("Connect your phone to your PC first."), true);
                }
                continue;
            }
            overlayPcPending_ = true;
            overlayPcAccum_.clear();
            if (deviceBridge_) deviceBridge_->pushOverlayPcReply(tr("Uploading image to PC…"), {}, false);
            QPointer<PhoneWindow> self(this);
            client_->uploadAsk(q, {filePath}, [self](Result<void> res) {
                if (!self) return;
                if (!res && self->overlayPcPending_) {
                    self->overlayPcPending_ = false;
                    if (self->deviceBridge_) {
                        self->deviceBridge_->pushOverlayPcReply(tr("PC error"), res.error().message, true);
                    }
                }
            });
        } else if (ev.type == u"pc_overlay_control"_s) {
            const QStringList parts = ev.text.split(u':');
            if (parts.size() == 2) {
                const QString ctrl = parts.at(0).trimmed();
                const bool on = (parts.at(1).trimmed() == u"1"_s || parts.at(1).trimmed() == u"true"_s);
                if (ctrl == u"unlock"_s) {
                    if (client_->isOnline()) client_->unlock();
                } else {
                    onPcControlToggled(ctrl, on);
                }
            }
        }
    }
}

void PhoneWindow::onTalkReleased() {
    if (nativeSttActive_) return;
    wantTalk_ = false;
    if (!pressClock_.isValid()) return;
    const bool tap = pressClock_.elapsed() < kHoldMs;
    pressClock_.invalidate();
    if (tap) {
        // Keep listening until the pause after the request.
        tapRecording_ = true;
        if (recorder_->isRecording()) recorder_->setStopOnSilence(true);
        showCore();
        return;
    }
    if (recorder_->isRecording()) recorder_->stop();
}

void PhoneWindow::onRecorded(const QByteArray &pcm) {
    callSentAudio_ = !activeCallId_.isEmpty();
    if (!client_->askAloud(pcm)) {
        callSentAudio_ = false;
        chat_->addMessage(ChatPage::Kind::Error, tr("Not connected to Nexa."));
        return;
    }
    setLocalMode(CoreMode::Transcribing);
}

void PhoneWindow::onRecordingStopped() {
    const bool wasCall = callListening_;
    const bool sent = std::exchange(callSentAudio_, false);
    tapRecording_ = false;
    callListening_ = false;
    chat_->setRecording(false);
    if (call_) call_->setRecording(false);
    if (localMode_ == CoreMode::Listening) setLocalMode(std::nullopt);
    onStateChanged(client_->state(), device_);
    // Silent timeout during a live hands-free call: gently re-arm mic without tight looping.
    if (wasCall && !sent && !activeCallId_.isEmpty() && pages_->currentWidget() == call_
        && call_->phase() == CallPage::Phase::Active && !call_->isMuted() && settings_->callContinuousListen()
        && !player_->isPlaying()) {
        callResumeTimer_.start(450);
    }
}

void PhoneWindow::forget() {
    client_->disconnectFromNexa();
    client_->setToken({});
    settings_->forgetToken();
    settings_->setStandaloneMode(false);
    pcControls_ = {};
    proNoticeShown_ = false;
    overlayPcPending_ = false;
    overlayPcAccum_.clear();
    if (assistant_) {
        assistant_->cancel();
        assistant_->clearHistory();
    }
    chat_->setPcControls({}, false);
    chat_->clear();
    syncOverlayRelayState();
    showPairPage();
}

void PhoneWindow::setLocalMode(std::optional<CoreMode> mode) {
    localMode_ = mode;
    showCore();
}

void PhoneWindow::showCore() {
    const bool online = client_->isOnline();
    const bool onDeviceReady = settings_->standaloneMode() || (assistant_ && assistant_->hasAiConfigured())
                               || (deviceBridge_ && deviceBridge_->isAvailable());
    const CoreMode mode = (!online && !onDeviceReady) ? CoreMode::Offline
                        : !online                     ? localMode_.value_or(CoreMode::Idle)
                                                      : localMode_.value_or(pcMode_);
    const CoreNodes nodes = online && !localMode_ ? pcNodes_ : NoNode;
    // The phone's own listening, recognising and reading aloud say what to do here; the PC's say it is the PC.
    const bool mine = localMode_.has_value() || (!online && onDeviceReady);
    QString hint;
    switch (mode) {
    case CoreMode::Idle:
        hint = (!online && onDeviceReady) ? tr("On-device Assistant ready — tap Talk or type a request.")
                                          : tr("Say a request, or type one.");
        break;
    case CoreMode::WakeWord: hint = tr("The PC is listening for its name."); break;
    case CoreMode::Listening:
        hint = !mine ? tr("The PC is listening.") : tapRecording_ ? tr("Tap again, or pause, to send.") : tr("Let go to send.");
        break;
    case CoreMode::Transcribing: hint = mine ? tr("Recognising what you said…") : tr("The PC is recognising what it heard…"); break;
    case CoreMode::Thinking: hint = tr("Nexa is writing a reply…"); break;
    case CoreMode::Acting: hint = tr("Running tools on the PC…"); break;
    case CoreMode::Speaking: hint = mine ? tr("Reading the reply aloud.") : tr("The PC is reading the reply aloud."); break;
    case CoreMode::FastPath: hint = tr("Done directly, without the model."); break;
    case CoreMode::Offline: hint = online ? tr("The PC cannot reach its AI provider.") : tr("Not connected to the PC."); break;
    }
    chat_->setCore(mode, nodes, hint);
}

} // namespace nexa
