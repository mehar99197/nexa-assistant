#include "PhoneWindow.h"

#include "ChatPage.h"
#include "IPhoneDeviceController.h"
#include "LivePage.h"
#include "PairPage.h"
#include "PhoneAssistantEngine.h"
#include "PhoneDeviceBridge.h"
#include "PhoneLiveController.h"
#include "PhoneSettings.h"
#include "Recorder.h"
#include "SpeechPlayer.h"
#include "core/Logging.h"
#include "core/account/AccountManager.h"

#include <QApplication>
#include <QButtonGroup>
#include <QDesktopServices>
#include <QFontDatabase>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMetaObject>
#include <QPermissions>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScroller>
#include <QScrollerProperties>
#include <QStackedWidget>
#include <QTextOption>
#include <QThreadPool>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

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

QString phaseKeyFromEnum(LivePhase phase) {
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

PhoneWindow::PhoneWindow(PhoneSettings *settings, RemoteClient *client, Recorder *recorder, SpeechPlayer *player,
                         AccountManager *account, QWidget *parent)
    : QMainWindow(parent),
      settings_(settings),
      client_(client),
      recorder_(recorder),
      player_(player),
      account_(account),
      ownedDeviceBridge_(std::make_unique<PhoneDeviceBridge>(this)),
      deviceController_(ownedDeviceBridge_.get()),
      assistant_(std::make_unique<PhoneAssistantEngine>(account, deviceController_, this)),
      phoneLive_(std::make_unique<PhoneLiveController>(recorder, account, this)) {
    phoneLive_->setDeviceController(deviceController_);
    wireAssistantSignals();
    setWindowTitle(tr("Nexa"));
    pages_ = new QStackedWidget(this);
    pair_ = new PairPage(pages_);
    chat_ = new ChatPage(pages_);
    live_ = new LivePage(pages_);
    trustPage_ = buildTrustPage();
    setupPage_ = buildSetupPage();
    pages_->addWidget(pair_);
    pages_->addWidget(chat_);
    pages_->addWidget(live_);
    pages_->addWidget(trustPage_);
    pages_->addWidget(setupPage_);
    setCentralWidget(pages_);

    connect(pair_, &PairPage::pairRequested, this, &PhoneWindow::onPairRequested);
    connect(pair_, &PairPage::directLiveRequested, this, [this] { openPhoneLive(true); });
    connect(pair_, &PairPage::phoneAssistantRequested, this, [this] {
        if (phoneLive_->hasProEntitlement()) {
            live_->setPairedAvailable(settings_->isPaired());
            live_->setTarget(LivePage::Target::PhoneLive);
            pages_->setCurrentWidget(live_);
            startPhoneLiveForEngine(DirectLiveEngine::NexaAi, true);
            syncPhoneLiveView();
        } else {
            showPhoneLiveSetup(
                tr("Sign in or activate a Pro licence below to use Nexa as your full Android Assistant — "
                   "no third-party API key needed."));
        }
    });
    connect(chat_, &ChatPage::askRequested, this, &PhoneWindow::onAsk);
    connect(chat_, &ChatPage::askWithFilesRequested, this, &PhoneWindow::onAskWithFiles);
    connect(chat_, &ChatPage::cancelRequested, client_, &RemoteClient::cancel);
    connect(chat_, &ChatPage::unlockRequested, client_, &RemoteClient::unlock);
    connect(chat_, &ChatPage::approvalAnswered, client_, &RemoteClient::answer);
    connect(chat_, &ChatPage::talkPressed, this, &PhoneWindow::onTalkPressed);
    connect(chat_, &ChatPage::talkReleased, this, &PhoneWindow::onTalkReleased);
    connect(chat_, &ChatPage::forgetRequested, this, &PhoneWindow::forget);
    connect(chat_, &ChatPage::liveRequested, this, [this] { openPcLive({}); });
    connect(chat_, &ChatPage::liveGuideRequested, this, [this] { openPcLive(u"guide"_s); });
    connect(chat_, &ChatPage::directLiveRequested, this, [this] { openPhoneLive(true); });
    connect(chat_, &ChatPage::phoneLiveSetupRequested, this, [this] { showPhoneLiveSetup(); });
    connect(chat_, &ChatPage::sessionActionRequested, this,
            [this](const QString &action, const QString &target, const QString &arg, bool allow) {
                if (!client_->sendSessionAction(action, target, arg, allow)) {
                    chat_->addMessage(ChatPage::Kind::Error, tr("Not connected to Nexa."));
                }
            });
    connect(chat_, &ChatPage::missionActionRequested, this,
            [this](const QString &action, quint64 id, const QString &arg) {
                if (!client_->sendMissionAction(action, id, arg)) {
                    chat_->addMessage(ChatPage::Kind::Error, tr("Not connected to Nexa."));
                }
            });
    connect(chat_, &ChatPage::proactiveActionRequested, this,
            [this](const QString &action, const QString &target, const QString &arg, bool allow) {
                if (!client_->sendProactiveAction(action, target, arg, allow)) {
                    chat_->addMessage(ChatPage::Kind::Error, tr("Not connected to Nexa."));
                }
            });

    // Nexa Live page wiring (handles both Paired PC Live and Direct Phone Gemini Live).
    connect(live_, &LivePage::backToChatRequested, this, [this] {
        if (settings_->isPaired()) {
            pages_->setCurrentWidget(chat_);
        } else {
            showPairPage();
        }
    });
    connect(live_, &LivePage::targetSwitchRequested, this, [this](LivePage::Target target) {
        if (target == LivePage::Target::PcLive) {
            if (!settings_->isPaired()) {
                showPairPage(tr("Pair with your PC first to use PC Nexa Live."));
                return;
            }
            openPcLive({});
        } else {
            openPhoneLive(true);
        }
    });
    connect(live_, &LivePage::setupRequested, this, [this] { showPhoneLiveSetup(); });
    connect(live_, &LivePage::exitRequested, this, [this] {
        if (live_->target() == LivePage::Target::PcLive) {
            if (pcLiveState_.active) {
                client_->sendLiveAction(u"exit"_s);
                pages_->setCurrentWidget(chat_);
            } else {
                client_->sendLiveAction(u"enter"_s);
            }
        } else {
            if (phoneLive_->isActive()) {
                phoneLive_->stop();
                if (settings_->isPaired()) pages_->setCurrentWidget(chat_);
                else showPairPage();
            } else {
                openPhoneLive(true);
            }
        }
    });
    connect(live_, &LivePage::modeChanged, this, [this](const QString &mode) {
        if (live_->target() == LivePage::Target::PcLive) {
            client_->sendLiveAction(u"mode"_s, mode);
        }
    });
    connect(live_, &LivePage::engineToggleRequested, this, [this] {
        if (live_->target() == LivePage::Target::PcLive) {
            client_->sendLiveAction(u"engine"_s);
            return;
        }
        const DirectLiveEngine current =
            phoneLive_->isActive() ? phoneLive_->activeEngine() : resolvePhoneLiveEngine();
        const DirectLiveEngine next =
            (current == DirectLiveEngine::NexaAi) ? DirectLiveEngine::GeminiLive : DirectLiveEngine::NexaAi;
        if (next == DirectLiveEngine::NexaAi) {
            if (!phoneLive_->hasProEntitlement()) {
                live_->setStatusNote(
                    tr("Nexa AI requires a Pro or Team plan — tap ⚙ to sign in or activate a Pro licence."));
                return;
            }
            settings_->setLiveProvider(PhoneLiveProvider::NexaAi);
            phoneLive_->startNexaAi(settings_->nexaAiModel(), settings_->nexaAiVoice());
        } else {
            if (settings_->geminiApiKey().isEmpty()) {
                live_->setStatusNote(tr("Add a Gemini API key in ⚙ Setup to switch to Gemini Live."));
                return;
            }
            settings_->setLiveProvider(PhoneLiveProvider::GeminiLive);
            phoneLive_->start(settings_->geminiApiKey(), settings_->geminiModel(), settings_->geminiVoice());
        }
        syncPhoneLiveView();
    });
    connect(live_, &LivePage::cameraToggleRequested, this, [this] {
        if (live_->target() == LivePage::Target::PhoneLive) {
            phoneLive_->toggleCamera();
        }
    });
    connect(live_, &LivePage::previewToggled, this, [this](bool on) {
        if (on && live_->target() == LivePage::Target::PcLive && pcLiveState_.active && !pcLiveState_.screenBlinded) {
            fetchPcLiveFrameNow();
        }
    });
    connect(live_, &LivePage::micMuteToggled, this, [this](bool muted) {
        if (live_->target() == LivePage::Target::PcLive) {
            client_->sendLiveAction(u"mic_mute"_s, {}, 0, muted);
        } else {
            phoneLive_->setMicMuted(muted);
        }
    });
    connect(live_, &LivePage::steerSubmitted, this, [this](const QString &text) {
        if (live_->target() == LivePage::Target::PcLive) {
            if (!pcLiveState_.active) client_->sendLiveAction(u"enter"_s);
            client_->sendLiveAction(u"steer"_s, text);
        } else {
            if (!phoneLive_->isActive()) openPhoneLive(true);
            phoneLive_->submitText(text);
        }
    });
    connect(live_, &LivePage::approvalDecided, this, [this](quint64 id, bool allow) {
        if (live_->target() == LivePage::Target::PcLive) {
            client_->sendLiveAction(u"answer"_s, {}, id, allow);
        }
    });
    connect(live_, &LivePage::resumeRequested, this, [this] {
        if (live_->target() == LivePage::Target::PcLive) {
            client_->sendLiveAction(u"resume"_s);
        } else {
            phoneLive_->resume();
        }
    });
    connect(live_, &LivePage::stopRequested, this, [this] {
        if (live_->target() == LivePage::Target::PcLive) {
            client_->sendLiveAction(u"stop"_s);
        } else {
            phoneLive_->interrupt();
        }
    });
    connect(live_, &LivePage::doItForMeRequested, this, [this] {
        if (live_->target() == LivePage::Target::PcLive) {
            client_->sendLiveAction(u"do_it"_s);
        }
    });
    connect(live_, &LivePage::talkPressed, this, [this] {
        if (live_->target() == LivePage::Target::PcLive) {
            onTalkPressed();
        } else {
            if (!phoneLive_->isActive()) {
                openPhoneLive(true);
            } else if (phoneLive_->isMicMuted()) {
                phoneLive_->setMicMuted(false);
            } else if (phoneLive_->isCapturingSpeech()) {
                phoneLive_->flushSpeech();
            } else {
                phoneLive_->interrupt();
            }
        }
    });
    connect(live_, &LivePage::talkReleased, this, [this] {
        if (live_->target() == LivePage::Target::PcLive) onTalkReleased();
    });

    connect(phoneLive_.get(), &PhoneLiveController::stateChanged, this, &PhoneWindow::syncPhoneLiveView);
    connect(phoneLive_.get(), &PhoneLiveController::framePreviewReady, this, [this](const QImage &frame) {
        if (live_->target() == LivePage::Target::PhoneLive) live_->setPreviewFrame(frame);
    });
    connect(phoneLive_.get(), &PhoneLiveController::levelChanged, this, [this](double level) {
        if (live_->target() == LivePage::Target::PhoneLive) live_->setAudioLevel(level);
    });
    connect(phoneLive_.get(), &PhoneLiveController::errorOccurred, this, [this](const QString &msg) {
        if (live_->target() == LivePage::Target::PhoneLive) live_->setStatusNote(msg);
    });

    if (account_) {
        connect(account_, &AccountManager::entitlementChanged, this, [this] {
            refreshAccountSetupUi();
            if (live_->target() == LivePage::Target::PhoneLive) syncPhoneLiveView();
        });
        connect(account_, &AccountManager::statusChanged, this, &PhoneWindow::refreshAccountSetupUi);
        connect(account_, &AccountManager::accountChanged, this, &PhoneWindow::refreshAccountSetupUi);
        connect(account_, &AccountManager::featuresChanged, this, [this] {
            refreshAccountSetupUi();
            if (live_->target() == LivePage::Target::PhoneLive) syncPhoneLiveView();
        });
        connect(account_, &AccountManager::usageChanged, this, &PhoneWindow::refreshAccountSetupUi);
        connect(account_, &AccountManager::signInCodeReady, this,
                [this](const QString &code, const QString &url) {
                    if (setupSignInCodeLabel_) {
                        setupSignInCodeLabel_->setText(
                            tr("Code: %1\nOpen %2 to approve sign-in.").arg(code, url));
                        setupSignInCodeLabel_->show();
                    }
                    refreshAccountSetupUi();
                });
        connect(account_, &AccountManager::signInFinished, this, [this](bool ok, const QString &msg) {
            if (!ok && setupSignInCodeLabel_) setupSignInCodeLabel_->hide();
            if (setupAccountFeedbackLabel_) {
                setupAccountFeedbackLabel_->setText(msg);
                setupAccountFeedbackLabel_->setStyleSheet(ok ? u"color: #2bb3a0;"_s : u"color: #e5534b;"_s);
                setupAccountFeedbackLabel_->show();
            }
            refreshAccountSetupUi();
        });
        connect(account_, &AccountManager::activationFinished, this, [this](bool ok, const QString &msg) {
            if (setupAccountFeedbackLabel_) {
                setupAccountFeedbackLabel_->setText(msg);
                setupAccountFeedbackLabel_->setStyleSheet(ok ? u"color: #2bb3a0;"_s : u"color: #e5534b;"_s);
                setupAccountFeedbackLabel_->show();
            }
            refreshAccountSetupUi();
        });
    }

    connect(client_, &RemoteClient::stateChanged, this, &PhoneWindow::onStateChanged);
    connect(client_, &RemoteClient::welcomed, this, &PhoneWindow::onWelcomed);
    connect(client_, &RemoteClient::themeChanged, this, [this](const remote::ThemeStyle &style) {
        chat_->applyRemoteTheme(style);
        applyLiveThemeFromRemote(style);
    });
    connect(client_, &RemoteClient::liveStateChanged, this, [this](const remote::LiveState &state) {
        const bool becameActive = state.active && !pcLiveState_.active;
        const bool unblinded = pcLiveState_.screenBlinded && !state.screenBlinded;
        pcLiveState_ = state;
        chat_->setLiveActive(state.active);
        live_->setPairedAvailable(settings_->isPaired());
        live_->applyPcLiveState(state);
        if (!state.active) {
            lastOverlayJson_.clear();
            if (live_->target() == LivePage::Target::PcLive) live_->clearPreview();
        } else if (state.screenBlinded) {
            frameFetchPending_ = false;
            frameFetchTimer_.stop();
            if (live_->target() == LivePage::Target::PcLive) live_->clearPreview();
        } else if ((becameActive || unblinded) && pages_->currentWidget() == live_
                   && live_->target() == LivePage::Target::PcLive && live_->isPreviewEnabled()) {
            fetchPcLiveFrameNow();
        }
    });
    connect(client_, &RemoteClient::liveFrameAvailable, this, [this](quint64, int, int, int, int) {
        if (pages_->currentWidget() == live_ && live_->target() == LivePage::Target::PcLive
            && live_->isPreviewEnabled() && pcLiveState_.active && !pcLiveState_.screenBlinded) {
            fetchPcLiveFrameNow();
        }
    });
    connect(client_, &RemoteClient::liveOverlayChanged, this, [this](const QString &json) {
        lastOverlayJson_ = json;
        if (live_->target() == LivePage::Target::PcLive) {
            live_->setOverlaySceneJson(json);
        }
    });
    connect(client_, &RemoteClient::sessionsStateChanged, chat_, &ChatPage::setSessionsSnapshot);
    connect(client_, &RemoteClient::missionStateChanged, chat_, &ChatPage::setMissionSnapshot);
    connect(client_, &RemoteClient::proactiveStateChanged, chat_, &ChatPage::setProactiveItems);
    connect(client_, &RemoteClient::proactiveAlertReceived, chat_, &ChatPage::showProactiveAlert);
    connect(client_, &RemoteClient::received, this, &PhoneWindow::onReceived);
    connect(client_, &RemoteClient::unauthorized, this, &PhoneWindow::onUnauthorized);
    connect(client_, &RemoteClient::certificateRejected, this, &PhoneWindow::onCertificateRejected);
    connect(client_, &RemoteClient::routesLearned, this, &PhoneWindow::onRoutesLearned);
    connect(client_, &RemoteClient::connectedVia, this, [this](const QString &via) {
        // At home (adb, the Wi-Fi) it is simply connected; away, it says how.
        const bool away = !via.isEmpty() && via != u"adb"_s && via != u"Wi-Fi"_s;
        chat_->setStatus(away ? tr("Your PC · connected · via %1").arg(via) : tr("Your PC · connected"), ChatPage::Status::Ok);
    });

    connect(recorder_, &Recorder::recorded, this, &PhoneWindow::onRecorded);
    connect(recorder_, &Recorder::stopped, this, &PhoneWindow::onRecordingStopped);
    connect(recorder_, &Recorder::micBusyChanged, this, [this](bool busy) {
        // When PhoneLiveController owns the live mic session, it manages foreground mic busy
        // transitions directly so a transient Recorder error never releases the lock early.
        if (phoneLive_ && phoneLive_->isMicHeld()) return;
        if (deviceController_) deviceController_->setForegroundMicBusy(busy);
    });
    connect(ownedDeviceBridge_.get(), &PhoneDeviceBridge::voiceCommandReceived, this,
            &PhoneWindow::handleVoiceCommand);
    connect(ownedDeviceBridge_.get(), &PhoneDeviceBridge::assistWakeReceived, this,
            &PhoneWindow::handleAssistantWake);
    connect(ownedDeviceBridge_.get(), &PhoneDeviceBridge::assistantStatusChanged, this,
            &PhoneWindow::refreshAssistantSetupUi);
    connect(recorder_, &Recorder::level, this, [this](double lvl) {
        chat_->setLevel(lvl);
        if (live_->target() == LivePage::Target::PcLive) live_->setAudioLevel(lvl);
    });
    connect(recorder_, &Recorder::failed, this, [this](const QString &reason) {
        tapRecording_ = false;
        chat_->setRecording(false);
        live_->setRecording(false);
        setLocalMode(std::nullopt);
        chat_->addMessage(ChatPage::Kind::Error, reason);
        if (pages_->currentWidget() == live_) live_->setStatusNote(reason);
    });
    connect(player_, &SpeechPlayer::started, this, [this] {
        setLocalMode(CoreMode::Speaking);
        if (deviceController_) deviceController_->setTtsSpeaking(true);
    });
    connect(player_, &SpeechPlayer::finished, this, [this] {
        if (deviceController_) deviceController_->setTtsSpeaking(false);
        if (localMode_ == CoreMode::Speaking) setLocalMode(std::nullopt);
        const bool onPcLiveVoice = (pages_->currentWidget() == live_ && live_->target() == LivePage::Target::PcLive
                                    && pcLiveState_.active && pcLiveState_.inputMode != u"text"_s
                                    && !pcLiveState_.micMuted);
        if ((chat_->isHandsFree() || onPcLiveVoice) && voiceAvailable_ && client_->isOnline()
            && !recorder_->isRecording()) {
            QTimer::singleShot(250, this, &PhoneWindow::startHandsFreeFollowUp);
        }
    });
    connect(player_, &SpeechPlayer::failed, this, [this](const QString &reason) {
        chat_->addMessage(ChatPage::Kind::Error, reason);
    });
    frameFetchTimer_.setSingleShot(true);
    connect(&frameFetchTimer_, &QTimer::timeout, this, [this] {
        if (pages_->currentWidget() == live_ && live_->target() == LivePage::Target::PcLive
            && live_->isPreviewEnabled() && pcLiveState_.active && !pcLiveState_.screenBlinded) {
            fetchPcLiveFrameNow();
        }
    });
#ifdef Q_OS_ANDROID
    if (qGuiApp) {
        connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
            if (state != Qt::ApplicationActive && phoneLive_ && phoneLive_->isCameraEnabled()) {
                phoneLive_->setCameraEnabled(false);
            } else if (state == Qt::ApplicationActive) {
                refreshAssistantSetupUi();
                if (account_ && (account_->isSignedIn() || account_->hasLicenseKey())
                    && !account_->isValidating() && !account_->hasFreshLicenseToken(120)) {
                    account_->refresh();
                }
            }
        });
    }
#endif
}

PhoneWindow::~PhoneWindow() = default;

void PhoneWindow::setDeviceController(IPhoneDeviceController *controller) {
    deviceController_ = controller ? controller : ownedDeviceBridge_.get();
    phoneLive_->setDeviceController(deviceController_);
    assistant_ = std::make_unique<PhoneAssistantEngine>(account_, deviceController_, this);
    wireAssistantSignals();
    refreshAssistantSetupUi();
}

void PhoneWindow::wireAssistantSignals() {
    if (!assistant_) return;
    connect(assistant_.get(), &PhoneAssistantEngine::statusNotice, this, [this](const QString &msg) {
        if (live_->target() == LivePage::Target::PhoneLive) live_->setStatusNote(msg);
    });
    connect(assistant_.get(), &PhoneAssistantEngine::toolStarted, this,
            [this](const QString &tool, const QJsonObject &) {
                if (live_->target() == LivePage::Target::PhoneLive) {
                    live_->setStatusNote(tr("Android: %1…").arg(tool));
                }
            });
    connect(assistant_.get(), &PhoneAssistantEngine::replyFinished, this, [this](const QString &reply, bool) {
        if (!reply.isEmpty() && live_->target() == LivePage::Target::PhoneLive) {
            live_->setStatusNote(reply);
        }
    });
    connect(assistant_.get(), &PhoneAssistantEngine::failed, this, [this](const Error &err) {
        if (live_->target() == LivePage::Target::PhoneLive) live_->setStatusNote(err.message);
    });
}

void PhoneWindow::handleAssistantWake(const QString &mode, bool autoListen) {
    if (mode == u"setup"_s) {
        showPhoneLiveSetup();
        return;
    }
    if (phoneLive_->hasProEntitlement() || !settings_->geminiApiKey().isEmpty()) {
        openPhoneLive(autoListen);
        if (autoListen && phoneLive_->isActive()) {
            if (phoneLive_->isPaused()) phoneLive_->resume();
            if (phoneLive_->isMicMuted()) phoneLive_->setMicMuted(false);
        }
        return;
    }
    showPhoneLiveSetup(
        tr("Sign in or activate a Pro licence below to use Nexa as your Android System Assistant."));
}

void PhoneWindow::handleVoiceCommand(const QString &command, bool fromBackground) {
    const QString trimmed = command.trimmed();
    if (trimmed.isEmpty()) return;

    if (assistant_) {
        assistant_->setModel(settings_->nexaAiModel());
        assistant_->setVoice(settings_->nexaAiVoice());
    }

    if (!assistant_ || !assistant_->hasProEntitlement()) {
        const QString msg =
            tr("Nexa AI Assistant requires an active Pro or Team plan. Sign in or activate a Pro licence in Setup.");
        if (!fromBackground) showPhoneLiveSetup(msg);
        if (assistant_) assistant_->handleCommand(trimmed, fromBackground);
        return;
    }

    if (!fromBackground) {
        live_->setPairedAvailable(settings_->isPaired());
        live_->setTarget(LivePage::Target::PhoneLive);
        pages_->setCurrentWidget(live_);
        if (phoneLive_->isActive()) {
            phoneLive_->submitText(trimmed);
            return;
        }
        live_->setStatusNote(tr("You: %1").arg(trimmed));
    }

    assistant_->handleCommand(trimmed, fromBackground);
}

void PhoneWindow::setScheme(ThemeScheme scheme) {
    chat_->setScheme(scheme);
    live_->setScheme(scheme);
}

void PhoneWindow::applyLiveThemeFromRemote(const remote::ThemeStyle &style) {
    ThemeTokens tokens = NexaTheme::tokens(ThemeScheme::Dark);
    const auto parse = [](const QString &hex, QColor &target) {
        if (const QColor c = QColor::fromString(hex); c.isValid()) target = c;
    };
    parse(style.ground, tokens.ground);
    parse(style.panel, tokens.panel);
    parse(style.panelRaised, tokens.panelRaised);
    parse(style.line, tokens.line);
    parse(style.text, tokens.text);
    parse(style.muted, tokens.muted);
    parse(style.idle, tokens.idle);
    parse(style.wake, tokens.wake);
    parse(style.listen, tokens.listen);
    parse(style.stt, tokens.stt);
    parse(style.think, tokens.think);
    parse(style.act, tokens.act);
    parse(style.speak, tokens.speak);
    parse(style.fast, tokens.fast);
    parse(style.error, tokens.error);
    parse(style.onAccent, tokens.onAccent);
    live_->applyThemeTokens(tokens);
}

void PhoneWindow::openPcLive(const QString &initialMode) {
    if (phoneLive_->isActive()) phoneLive_->stop();
    live_->setPairedAvailable(settings_->isPaired());
    live_->setTarget(LivePage::Target::PcLive);
    live_->setVoiceAvailable(voiceAvailable_);
    live_->applyPcLiveState(pcLiveState_);
    if (!lastOverlayJson_.isEmpty()) live_->setOverlaySceneJson(lastOverlayJson_);
    pages_->setCurrentWidget(live_);

    if (!client_->isOnline()) {
        live_->setStatusNote(tr("Waiting for PC connection…"));
        return;
    }
    if (!pcLiveState_.active) {
        client_->sendLiveAction(u"enter"_s, initialMode);
    } else if (!initialMode.isEmpty() && pcLiveState_.mode != initialMode) {
        client_->sendLiveAction(u"mode"_s, initialMode);
    }
    if (pcLiveState_.active && !pcLiveState_.screenBlinded && live_->isPreviewEnabled()) {
        fetchPcLiveFrameNow();
    }
}

DirectLiveEngine PhoneWindow::resolvePhoneLiveEngine() const {
    const PhoneLiveProvider pref = settings_->liveProvider();
    if (pref == PhoneLiveProvider::NexaAi) return DirectLiveEngine::NexaAi;
    if (pref == PhoneLiveProvider::GeminiLive) return DirectLiveEngine::GeminiLive;
    if (phoneLive_ && phoneLive_->hasProEntitlement()) return DirectLiveEngine::NexaAi;
    if (!settings_->geminiApiKey().isEmpty()) return DirectLiveEngine::GeminiLive;
    return DirectLiveEngine::NexaAi;
}

bool PhoneWindow::startPhoneLiveForEngine(DirectLiveEngine engine, bool openSetupOnMissing) {
    if (engine == DirectLiveEngine::NexaAi) {
        if (!phoneLive_->hasProEntitlement()) {
            const QString msg =
                tr("Nexa AI Live requires a Pro or Team plan. Sign in with your Nexa account or activate a Pro licence "
                   "below — no third-party API key needed.");
            if (openSetupOnMissing) {
                showPhoneLiveSetup(msg);
            } else {
                live_->setStatusNote(msg);
            }
            return false;
        }
        phoneLive_->startNexaAi(settings_->nexaAiModel(), settings_->nexaAiVoice());
        return true;
    }
    if (settings_->geminiApiKey().isEmpty()) {
        const QString msg =
            tr("Add a Gemini API key below, or sign in with a Pro account to use Nexa AI with no API key.");
        if (openSetupOnMissing) {
            showPhoneLiveSetup(msg);
        } else {
            live_->setStatusNote(msg);
        }
        return false;
    }
    phoneLive_->start(settings_->geminiApiKey(), settings_->geminiModel(), settings_->geminiVoice());
    return true;
}

void PhoneWindow::openPhoneLive(bool autoStart) {
    live_->setPairedAvailable(settings_->isPaired());
    live_->setTarget(LivePage::Target::PhoneLive);
    pages_->setCurrentWidget(live_);
    syncPhoneLiveView();

    if (!autoStart || phoneLive_->isActive()) return;
    startPhoneLiveForEngine(resolvePhoneLiveEngine(), true);
}

QWidget *PhoneWindow::buildTrustPage() {
    auto *page = new QWidget(pages_);
    page->setObjectName(u"trustPage"_s);
    auto *outer = new QVBoxLayout(page);
    outer->setContentsMargins(0, 0, 0, 0);

    auto *scroll = new QScrollArea(page);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    QScroller::grabGesture(scroll->viewport(), QScroller::TouchGesture);
    {
        QScroller *sc = QScroller::scroller(scroll->viewport());
        QScrollerProperties props = sc->scrollerProperties();
        props.setScrollMetric(QScrollerProperties::MousePressEventDelay, 0.05);
        props.setScrollMetric(QScrollerProperties::DragStartDistance, 0.008);
        sc->setScrollerProperties(props);
    }
    outer->addWidget(scroll);

    auto *body = new QWidget(scroll);
    scroll->setWidget(body);
    auto *lay = new QVBoxLayout(body);
    lay->setContentsMargins(20, 24, 20, 24);
    lay->setSpacing(14);

    auto *title = new QLabel(tr("Is this your Nexa?"), body);
    QFont tf = NexaTheme::scaled(title->font(), 1.5);
    tf.setBold(true);
    title->setFont(tf);
    lay->addWidget(title);

    trustHostLabel_ = new QLabel(body);
    trustHostLabel_->setWordWrap(true);
    lay->addWidget(trustHostLabel_);

    trustFingerprintEdit_ = new QPlainTextEdit(body);
    trustFingerprintEdit_->setObjectName(u"trustFingerprintEdit"_s);
    trustFingerprintEdit_->setReadOnly(true);
    trustFingerprintEdit_->setWordWrapMode(QTextOption::WrapAnywhere);
    trustFingerprintEdit_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    trustFingerprintEdit_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    trustFingerprintEdit_->setFixedHeight(108);
    QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    mono.setPointSizeF(std::max(10.0, mono.pointSizeF()));
    trustFingerprintEdit_->setFont(mono);
    lay->addWidget(trustFingerprintEdit_);

    auto *note = new QLabel(
        tr("Settings → Remote on the PC shows the fingerprint of the real one. "
           "Trust it only if the two are the same."),
        body);
    note->setWordWrap(true);
    lay->addWidget(note);

    auto *trustBtn = new QPushButton(tr("They match — trust it"), body);
    trustBtn->setObjectName(u"trustConfirmButton"_s);
    trustBtn->setMinimumHeight(48);
    trustBtn->setStyleSheet(
        u"QPushButton { background-color: #46B7B0; color: #0D1014; border: none; border-radius: 10px; font-weight: 700; }"_s);
    connect(trustBtn, &QPushButton::clicked, this, [this] {
        if (!pendingTrust_) {
            showPairPage();
            return;
        }
        const PendingTrust pt = std::exchange(pendingTrust_, std::nullopt).value();
        client_->setPinnedFingerprint(pt.fingerprint);
        pairNow(pt.endpoint, pt.code, pt.name);
    });
    lay->addWidget(trustBtn);

    auto *cancelBtn = new QPushButton(tr("Cancel"), body);
    cancelBtn->setObjectName(u"trustCancelButton"_s);
    cancelBtn->setMinimumHeight(46);
    connect(cancelBtn, &QPushButton::clicked, this, [this] {
        pendingTrust_.reset();
        showPairPage();
    });
    lay->addWidget(cancelBtn);
    lay->addStretch(1);
    return page;
}

QWidget *PhoneWindow::buildSetupPage() {
    auto *page = new QWidget(pages_);
    page->setObjectName(u"setupPage"_s);
    auto *outer = new QVBoxLayout(page);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    const auto returnFromSetup = [this] {
        QWidget *dest = setupReturnPage_;
        if (!dest || dest == setupPage_) dest = live_;
        pages_->setCurrentWidget(dest);
    };

    auto *header = new QHBoxLayout;
    header->setContentsMargins(12, 10, 12, 8);
    header->setSpacing(10);
    auto *backBtn = new QToolButton(page);
    backBtn->setObjectName(u"setupBackButton"_s);
    backBtn->setText(tr("←"));
    backBtn->setMinimumSize(42, 42);
    connect(backBtn, &QToolButton::clicked, this, returnFromSetup);
    header->addWidget(backBtn);
    auto *title = new QLabel(tr("Phone Assistant & Live"), page);
    QFont tf = NexaTheme::scaled(title->font(), 1.25);
    tf.setBold(true);
    title->setFont(tf);
    header->addWidget(title, 1);
    outer->addLayout(header);

    auto *scroll = new QScrollArea(page);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    QScroller::grabGesture(scroll->viewport(), QScroller::TouchGesture);
    {
        QScroller *sc = QScroller::scroller(scroll->viewport());
        QScrollerProperties props = sc->scrollerProperties();
        props.setScrollMetric(QScrollerProperties::MousePressEventDelay, 0.05);
        props.setScrollMetric(QScrollerProperties::DragStartDistance, 0.008);
        sc->setScrollerProperties(props);
    }
    outer->addWidget(scroll, 1);

    auto *body = new QWidget(scroll);
    scroll->setWidget(body);
    auto *lay = new QVBoxLayout(body);
    lay->setContentsMargins(16, 4, 16, 24);
    lay->setSpacing(10);

    auto *providerLbl = new QLabel(tr("Live Provider"), body);
    QFont secFont = providerLbl->font();
    secFont.setBold(true);
    providerLbl->setFont(secFont);
    lay->addWidget(providerLbl);

    setupProviderGroup_ = new QButtonGroup(this);
    setupProviderGroup_->setExclusive(true);
    auto *providerRow = new QHBoxLayout;
    providerRow->setSpacing(6);
    struct ProviderChoice {
        QString label;
        QString objName;
        PhoneLiveProvider value;
    };
    const QList<ProviderChoice> providerChoices = {
        {tr("Auto"), u"setupProviderAuto"_s, PhoneLiveProvider::Auto},
        {tr("Nexa AI"), u"setupProviderNexaAi"_s, PhoneLiveProvider::NexaAi},
        {tr("Gemini"), u"setupProviderGemini"_s, PhoneLiveProvider::GeminiLive},
    };
    for (int i = 0; i < providerChoices.size(); ++i) {
        const ProviderChoice &choice = providerChoices.at(i);
        auto *pb = new QPushButton(choice.label, body);
        pb->setObjectName(choice.objName);
        pb->setCheckable(true);
        pb->setMinimumHeight(40);
        pb->setStyleSheet(u"QPushButton { min-width: 0px; padding: 6px 10px; }"_s);
        setupProviderGroup_->addButton(pb, int(choice.value));
        connect(pb, &QPushButton::clicked, this, [this, val = choice.value] {
            selectedProvider_ = val;
            updateSetupProviderVisibility();
        });
        providerRow->addWidget(pb, 1);
    }
    lay->addLayout(providerRow);

    // ---- Section 1: Nexa AI (Pro / Team managed relay — zero third-party API keys) ----
    setupNexaSection_ = new QWidget(body);
    setupNexaSection_->setObjectName(u"setupNexaSection"_s);
    auto *nexaLay = new QVBoxLayout(setupNexaSection_);
    nexaLay->setContentsMargins(0, 6, 0, 6);
    nexaLay->setSpacing(8);

    auto *nexaTitle = new QLabel(tr("Nexa AI (Pro & Team · No API Key Needed)"), setupNexaSection_);
    nexaTitle->setFont(secFont);
    nexaTitle->setWordWrap(true);
    nexaTitle->setMinimumWidth(40);
    nexaLay->addWidget(nexaTitle);

    auto *nexaNote = new QLabel(
        tr("Pro and Team users can run Direct Phone Live through Nexa AI right away — no Gemini or OpenAI API key "
           "required. Only accounts with an active Pro or Team plan can use Nexa AI."),
        setupNexaSection_);
    nexaNote->setWordWrap(true);
    nexaNote->setMinimumWidth(40);
    nexaLay->addWidget(nexaNote);

    setupAccountPlanLabel_ = new QLabel(setupNexaSection_);
    setupAccountPlanLabel_->setObjectName(u"setupAccountPlanLabel"_s);
    setupAccountPlanLabel_->setWordWrap(true);
    setupAccountPlanLabel_->setMinimumWidth(40);
    nexaLay->addWidget(setupAccountPlanLabel_);

    setupAccountUsageLabel_ = new QLabel(setupNexaSection_);
    setupAccountUsageLabel_->setObjectName(u"setupAccountUsageLabel"_s);
    setupAccountUsageLabel_->setWordWrap(true);
    setupAccountUsageLabel_->setMinimumWidth(40);
    nexaLay->addWidget(setupAccountUsageLabel_);

    auto *signInRow = new QHBoxLayout;
    signInRow->setSpacing(6);
    setupSignInButton_ = new QPushButton(tr("Sign in"), setupNexaSection_);
    setupSignInButton_->setObjectName(u"setupSignInButton"_s);
    setupSignInButton_->setMinimumHeight(42);
    setupSignInButton_->setStyleSheet(u"QPushButton { min-width: 0px; padding: 6px 12px; }"_s);
    connect(setupSignInButton_, &QPushButton::clicked, this, [this] {
        if (!account_) return;
        if (setupAccountFeedbackLabel_) setupAccountFeedbackLabel_->hide();
        account_->beginSignIn();
        refreshAccountSetupUi();
    });
    signInRow->addWidget(setupSignInButton_, 1);

    setupOpenBrowserButton_ = new QPushButton(tr("Open browser"), setupNexaSection_);
    setupOpenBrowserButton_->setObjectName(u"setupOpenBrowserButton"_s);
    setupOpenBrowserButton_->setMinimumHeight(42);
    setupOpenBrowserButton_->setStyleSheet(u"QPushButton { min-width: 0px; padding: 6px 10px; }"_s);
    setupOpenBrowserButton_->hide();
    connect(setupOpenBrowserButton_, &QPushButton::clicked, this, [this] {
        if (account_ && !account_->signInUrl().isEmpty()) {
            QDesktopServices::openUrl(QUrl::fromUserInput(account_->signInUrl()));
        }
    });
    signInRow->addWidget(setupOpenBrowserButton_, 1);

    setupCancelSignInButton_ = new QPushButton(tr("Cancel"), setupNexaSection_);
    setupCancelSignInButton_->setObjectName(u"setupCancelSignInButton"_s);
    setupCancelSignInButton_->setMinimumHeight(42);
    setupCancelSignInButton_->setStyleSheet(u"QPushButton { min-width: 0px; padding: 6px 10px; }"_s);
    setupCancelSignInButton_->hide();
    connect(setupCancelSignInButton_, &QPushButton::clicked, this, [this] {
        if (account_) account_->cancelSignIn();
        refreshAccountSetupUi();
    });
    signInRow->addWidget(setupCancelSignInButton_);

    setupSignOutButton_ = new QPushButton(tr("Sign out"), setupNexaSection_);
    setupSignOutButton_->setObjectName(u"setupSignOutButton"_s);
    setupSignOutButton_->setMinimumHeight(42);
    setupSignOutButton_->setStyleSheet(u"QPushButton { min-width: 0px; padding: 6px 10px; }"_s);
    setupSignOutButton_->hide();
    connect(setupSignOutButton_, &QPushButton::clicked, this, [this] {
        if (account_) account_->signOut();
        refreshAccountSetupUi();
    });
    signInRow->addWidget(setupSignOutButton_, 1);

    setupRefreshAccountButton_ = new QPushButton(tr("Refresh"), setupNexaSection_);
    setupRefreshAccountButton_->setObjectName(u"setupRefreshAccountButton"_s);
    setupRefreshAccountButton_->setMinimumHeight(42);
    setupRefreshAccountButton_->setStyleSheet(u"QPushButton { min-width: 0px; padding: 6px 10px; }"_s);
    connect(setupRefreshAccountButton_, &QPushButton::clicked, this, [this] {
        if (account_) account_->refresh();
    });
    signInRow->addWidget(setupRefreshAccountButton_);
    nexaLay->addLayout(signInRow);

    setupSignInCodeLabel_ = new QLabel(setupNexaSection_);
    setupSignInCodeLabel_->setObjectName(u"setupSignInCodeLabel"_s);
    setupSignInCodeLabel_->setWordWrap(true);
    setupSignInCodeLabel_->setMinimumWidth(40);
    setupSignInCodeLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    setupSignInCodeLabel_->hide();
    nexaLay->addWidget(setupSignInCodeLabel_);

    auto *licLbl = new QLabel(tr("Or activate a Pro licence key"), setupNexaSection_);
    licLbl->setWordWrap(true);
    licLbl->setMinimumWidth(40);
    nexaLay->addWidget(licLbl);

    setupLicenseKeyEdit_ = new QLineEdit(setupNexaSection_);
    setupLicenseKeyEdit_->setObjectName(u"setupLicenseKeyEdit"_s);
    setupLicenseKeyEdit_->setPlaceholderText(u"NDM-XXXX-XXXX-XXXX"_s);
    setupLicenseKeyEdit_->setClearButtonEnabled(true);
    setupLicenseKeyEdit_->setMinimumWidth(40);
    connect(setupLicenseKeyEdit_, &QLineEdit::returnPressed, this, [this] {
        if (account_) account_->activate(setupLicenseKeyEdit_->text());
    });
    nexaLay->addWidget(setupLicenseKeyEdit_);

    auto *licBtnRow = new QHBoxLayout;
    licBtnRow->setSpacing(6);
    setupActivateKeyButton_ = new QPushButton(tr("Activate key"), setupNexaSection_);
    setupActivateKeyButton_->setObjectName(u"setupActivateKeyButton"_s);
    setupActivateKeyButton_->setMinimumHeight(42);
    setupActivateKeyButton_->setStyleSheet(u"QPushButton { min-width: 0px; padding: 6px 10px; }"_s);
    connect(setupActivateKeyButton_, &QPushButton::clicked, this, [this] {
        if (account_) account_->activate(setupLicenseKeyEdit_->text());
    });
    licBtnRow->addWidget(setupActivateKeyButton_, 1);

    setupDeactivateKeyButton_ = new QPushButton(tr("Remove key"), setupNexaSection_);
    setupDeactivateKeyButton_->setObjectName(u"setupDeactivateKeyButton"_s);
    setupDeactivateKeyButton_->setMinimumHeight(42);
    setupDeactivateKeyButton_->setStyleSheet(u"QPushButton { min-width: 0px; padding: 6px 10px; }"_s);
    connect(setupDeactivateKeyButton_, &QPushButton::clicked, this, [this] {
        if (account_) account_->deactivate();
    });
    licBtnRow->addWidget(setupDeactivateKeyButton_);
    nexaLay->addLayout(licBtnRow);

    auto *nexaModelLbl = new QLabel(tr("Nexa AI model"), setupNexaSection_);
    nexaLay->addWidget(nexaModelLbl);
    setupNexaModelEdit_ = new QLineEdit(setupNexaSection_);
    setupNexaModelEdit_->setObjectName(u"setupNexaModelEdit"_s);
    setupNexaModelEdit_->setPlaceholderText(u"nexa-fast"_s);
    setupNexaModelEdit_->setClearButtonEnabled(true);
    setupNexaModelEdit_->setMinimumWidth(40);
    nexaLay->addWidget(setupNexaModelEdit_);

    auto *nexaPresetRow = new QHBoxLayout;
    nexaPresetRow->setSpacing(6);
    for (const QString &alias : {u"nexa-fast"_s, u"nexa-smart"_s}) {
        auto *btn = new QPushButton(alias, setupNexaSection_);
        btn->setMinimumHeight(38);
        btn->setStyleSheet(u"QPushButton { min-width: 0px; padding: 6px 10px; }"_s);
        connect(btn, &QPushButton::clicked, this, [this, alias] { setupNexaModelEdit_->setText(alias); });
        nexaPresetRow->addWidget(btn, 1);
    }
    nexaLay->addLayout(nexaPresetRow);

    auto *nexaVoiceLbl = new QLabel(tr("Nexa AI voice"), setupNexaSection_);
    nexaLay->addWidget(nexaVoiceLbl);
    setupNexaVoiceGroup_ = new QButtonGroup(this);
    setupNexaVoiceGroup_->setExclusive(true);
    const QStringList nexaVoices = {u"troy"_s, u"autumn"_s, u"diana"_s, u"hannah"_s, u"austin"_s, u"daniel"_s};
    auto *nvRow1 = new QHBoxLayout;
    nvRow1->setSpacing(6);
    auto *nvRow2 = new QHBoxLayout;
    nvRow2->setSpacing(6);
    for (int i = 0; i < nexaVoices.size(); ++i) {
        const QString &v = nexaVoices.at(i);
        auto *vb = new QPushButton(v, setupNexaSection_);
        vb->setCheckable(true);
        vb->setProperty("voiceName", v);
        vb->setMinimumHeight(38);
        vb->setStyleSheet(u"QPushButton { min-width: 0px; padding: 6px 8px; }"_s);
        setupNexaVoiceGroup_->addButton(vb, i);
        connect(vb, &QPushButton::clicked, this, [this, v] { selectedNexaVoice_ = v; });
        (i < 3 ? nvRow1 : nvRow2)->addWidget(vb, 1);
    }
    nexaLay->addLayout(nvRow1);
    nexaLay->addLayout(nvRow2);
    lay->addWidget(setupNexaSection_);

    // ---- Section 2: Direct Gemini Live (optional BYOK) ----
    setupGeminiSection_ = new QWidget(body);
    setupGeminiSection_->setObjectName(u"setupGeminiSection"_s);
    auto *gemLay = new QVBoxLayout(setupGeminiSection_);
    gemLay->setContentsMargins(0, 8, 0, 6);
    gemLay->setSpacing(8);

    auto *gemTitle = new QLabel(tr("Gemini Live (Optional API Key)"), setupGeminiSection_);
    gemTitle->setFont(secFont);
    gemTitle->setWordWrap(true);
    gemTitle->setMinimumWidth(40);
    gemLay->addWidget(gemTitle);

    auto *note = new QLabel(
        tr("Optional: connect directly to Google Gemini Live with your own API key. Pro users do not need this "
           "when using Nexa AI above."),
        setupGeminiSection_);
    note->setWordWrap(true);
    note->setMinimumWidth(40);
    gemLay->addWidget(note);

    auto *keyLbl = new QLabel(tr("Gemini API key"), setupGeminiSection_);
    gemLay->addWidget(keyLbl);
    auto *keyRow = new QHBoxLayout;
    keyRow->setSpacing(8);
    setupKeyEdit_ = new QLineEdit(setupGeminiSection_);
    setupKeyEdit_->setObjectName(u"setupKeyEdit"_s);
    setupKeyEdit_->setEchoMode(QLineEdit::Password);
    setupKeyEdit_->setPlaceholderText(tr("AIza… Gemini API key"));
    setupKeyEdit_->setClearButtonEnabled(true);
    setupKeyEdit_->setMinimumWidth(40);
    keyRow->addWidget(setupKeyEdit_, 1);
    auto *showKeyBtn = new QToolButton(setupGeminiSection_);
    showKeyBtn->setObjectName(u"setupShowKeyButton"_s);
    showKeyBtn->setCheckable(true);
    showKeyBtn->setText(tr("Show"));
    showKeyBtn->setMinimumHeight(42);
    connect(showKeyBtn, &QToolButton::toggled, this, [this, showKeyBtn](bool shown) {
        setupKeyEdit_->setEchoMode(shown ? QLineEdit::Normal : QLineEdit::Password);
        showKeyBtn->setText(shown ? tr("Hide") : tr("Show"));
    });
    keyRow->addWidget(showKeyBtn);
    gemLay->addLayout(keyRow);

    auto *modelLbl = new QLabel(tr("Model"), setupGeminiSection_);
    gemLay->addWidget(modelLbl);
    setupModelEdit_ = new QLineEdit(setupGeminiSection_);
    setupModelEdit_->setObjectName(u"setupModelEdit"_s);
    setupModelEdit_->setPlaceholderText(u"gemini-2.5-flash-native-audio-preview-12-2025"_s);
    setupModelEdit_->setClearButtonEnabled(true);
    setupModelEdit_->setMinimumWidth(40);
    gemLay->addWidget(setupModelEdit_);

    // One-tap model presets inside the main window (avoids QComboBox popup QtWindow on Qt 6.8 Android).
    struct ModelPreset {
        QString label;
        QString id;
    };
    const QList<ModelPreset> presets = {
        {tr("2.5 Flash Native Audio (Recommended)"), u"gemini-2.5-flash-native-audio-preview-12-2025"_s},
        {tr("2.5 Flash Dialog"), u"gemini-2.5-flash-preview-native-audio-dialog"_s},
        {tr("2.0 Flash Live"), u"gemini-2.0-flash-live-001"_s},
    };
    for (const ModelPreset &p : presets) {
        auto *btn = new QPushButton(p.label, setupGeminiSection_);
        btn->setMinimumHeight(40);
        btn->setStyleSheet(u"QPushButton { min-width: 0px; padding: 6px 10px; }"_s);
        connect(btn, &QPushButton::clicked, this, [this, id = p.id] { setupModelEdit_->setText(id); });
        gemLay->addWidget(btn);
    }

    auto *voiceLbl = new QLabel(tr("Voice"), setupGeminiSection_);
    gemLay->addWidget(voiceLbl);
    setupVoiceGroup_ = new QButtonGroup(this);
    setupVoiceGroup_->setExclusive(true);
    const QStringList voices = {u"Aoede"_s, u"Puck"_s, u"Charon"_s, u"Kore"_s, u"Fenrir"_s};
    auto *voiceRow1 = new QHBoxLayout;
    voiceRow1->setSpacing(6);
    auto *voiceRow2 = new QHBoxLayout;
    voiceRow2->setSpacing(6);
    for (int i = 0; i < voices.size(); ++i) {
        const QString &v = voices.at(i);
        auto *vb = new QPushButton(v, setupGeminiSection_);
        vb->setCheckable(true);
        vb->setProperty("voiceName", v);
        vb->setMinimumHeight(40);
        vb->setStyleSheet(u"QPushButton { min-width: 0px; padding: 6px 8px; }"_s);
        setupVoiceGroup_->addButton(vb, i);
        connect(vb, &QPushButton::clicked, this, [this, v] { selectedVoice_ = v; });
        (i < 3 ? voiceRow1 : voiceRow2)->addWidget(vb, 1);
    }
    gemLay->addLayout(voiceRow1);
    gemLay->addLayout(voiceRow2);
    lay->addWidget(setupGeminiSection_);

    // ---- Section 3: Android System Assistant & Always-On "Hey Nexa" ----
    setupAssistantSection_ = new QWidget(body);
    setupAssistantSection_->setObjectName(u"setupAssistantSection"_s);
    auto *asstLay = new QVBoxLayout(setupAssistantSection_);
    asstLay->setContentsMargins(0, 8, 0, 6);
    asstLay->setSpacing(8);

    auto *asstTitle = new QLabel(tr("Android System Assistant & \"Hey Nexa\""), setupAssistantSection_);
    asstTitle->setFont(secFont);
    asstTitle->setWordWrap(true);
    asstTitle->setMinimumWidth(40);
    asstLay->addWidget(asstTitle);

    auto *asstNote = new QLabel(
        tr("Run Nexa in the background for hands-free \"Hey Nexa\" wake commands, set Nexa as your "
           "Default Digital Assistant (like Gemini), and enable Accessibility for full Android control."),
        setupAssistantSection_);
    asstNote->setWordWrap(true);
    asstNote->setMinimumWidth(40);
    asstLay->addWidget(asstNote);

    setupWakeToggleButton_ = new QPushButton(tr("Always-on \"Hey Nexa\": Off"), setupAssistantSection_);
    setupWakeToggleButton_->setObjectName(u"setupWakeToggleButton"_s);
    setupWakeToggleButton_->setCheckable(true);
    setupWakeToggleButton_->setMinimumHeight(42);
    setupWakeToggleButton_->setStyleSheet(u"QPushButton { min-width: 0px; padding: 6px 10px; }"_s);
    connect(setupWakeToggleButton_, &QPushButton::clicked, this, [this](bool checked) {
        settings_->setBackgroundWakeEnabled(checked);
        if (deviceController_) {
            if (checked) deviceController_->requestAssistantPermissions();
            deviceController_->setWakeServiceEnabled(checked, settings_->autoStartOnBoot());
        }
        refreshAssistantSetupUi();
    });
    asstLay->addWidget(setupWakeToggleButton_);

    setupWakeStatusLabel_ = new QLabel(setupAssistantSection_);
    setupWakeStatusLabel_->setObjectName(u"setupWakeStatusLabel"_s);
    setupWakeStatusLabel_->setWordWrap(true);
    setupWakeStatusLabel_->setMinimumWidth(40);
    asstLay->addWidget(setupWakeStatusLabel_);

    setupBootToggleButton_ = new QPushButton(tr("Auto-start on device boot: Off"), setupAssistantSection_);
    setupBootToggleButton_->setObjectName(u"setupBootToggleButton"_s);
    setupBootToggleButton_->setCheckable(true);
    setupBootToggleButton_->setMinimumHeight(42);
    setupBootToggleButton_->setStyleSheet(u"QPushButton { min-width: 0px; padding: 6px 10px; }"_s);
    connect(setupBootToggleButton_, &QPushButton::clicked, this, [this](bool checked) {
        settings_->setAutoStartOnBoot(checked);
        if (deviceController_) {
            deviceController_->setWakeServiceEnabled(settings_->backgroundWakeEnabled(), checked);
        }
        refreshAssistantSetupUi();
    });
    asstLay->addWidget(setupBootToggleButton_);

    setupAccessibilityStatusLabel_ = new QLabel(setupAssistantSection_);
    setupAccessibilityStatusLabel_->setObjectName(u"setupAccessibilityStatusLabel"_s);
    setupAccessibilityStatusLabel_->setWordWrap(true);
    setupAccessibilityStatusLabel_->setMinimumWidth(40);
    asstLay->addWidget(setupAccessibilityStatusLabel_);

    setupAccessibilityButton_ = new QPushButton(tr("Enable Full Android Control"), setupAssistantSection_);
    setupAccessibilityButton_->setObjectName(u"setupAccessibilityButton"_s);
    setupAccessibilityButton_->setMinimumHeight(42);
    setupAccessibilityButton_->setStyleSheet(u"QPushButton { min-width: 0px; padding: 6px 10px; }"_s);
    connect(setupAccessibilityButton_, &QPushButton::clicked, this, [this] {
        if (!deviceController_) return;
        const Result<QString> res = deviceController_->openSettings(u"accessibility"_s);
        if (!res && setupAccountFeedbackLabel_) {
            setupAccountFeedbackLabel_->setText(res.error().message);
            setupAccountFeedbackLabel_->setStyleSheet(u"color: #e5534b;"_s);
            setupAccountFeedbackLabel_->show();
        }
    });
    asstLay->addWidget(setupAccessibilityButton_);

    setupDefaultAssistStatusLabel_ = new QLabel(setupAssistantSection_);
    setupDefaultAssistStatusLabel_->setObjectName(u"setupDefaultAssistStatusLabel"_s);
    setupDefaultAssistStatusLabel_->setWordWrap(true);
    setupDefaultAssistStatusLabel_->setMinimumWidth(40);
    asstLay->addWidget(setupDefaultAssistStatusLabel_);

    setupDefaultAssistButton_ = new QPushButton(tr("Set as Default Digital Assistant"), setupAssistantSection_);
    setupDefaultAssistButton_->setObjectName(u"setupDefaultAssistButton"_s);
    setupDefaultAssistButton_->setMinimumHeight(42);
    setupDefaultAssistButton_->setStyleSheet(u"QPushButton { min-width: 0px; padding: 6px 10px; }"_s);
    connect(setupDefaultAssistButton_, &QPushButton::clicked, this, [this] {
        if (!deviceController_) return;
        const Result<QString> res = deviceController_->openSettings(u"assistant"_s);
        if (!res && setupAccountFeedbackLabel_) {
            setupAccountFeedbackLabel_->setText(res.error().message);
            setupAccountFeedbackLabel_->setStyleSheet(u"color: #e5534b;"_s);
            setupAccountFeedbackLabel_->show();
        }
    });
    asstLay->addWidget(setupDefaultAssistButton_);

    setupBatteryOptButton_ = new QPushButton(tr("Allow Unrestricted Background"), setupAssistantSection_);
    setupBatteryOptButton_->setObjectName(u"setupBatteryOptButton"_s);
    setupBatteryOptButton_->setMinimumHeight(42);
    setupBatteryOptButton_->setStyleSheet(u"QPushButton { min-width: 0px; padding: 6px 10px; }"_s);
    connect(setupBatteryOptButton_, &QPushButton::clicked, this, [this] {
        if (!deviceController_) return;
        const Result<QString> res = deviceController_->openSettings(u"battery_optimization"_s);
        if (!res && setupAccountFeedbackLabel_) {
            setupAccountFeedbackLabel_->setText(res.error().message);
            setupAccountFeedbackLabel_->setStyleSheet(u"color: #e5534b;"_s);
            setupAccountFeedbackLabel_->show();
        }
    });
    asstLay->addWidget(setupBatteryOptButton_);

    lay->addWidget(setupAssistantSection_);

    setupAccountFeedbackLabel_ = new QLabel(body);
    setupAccountFeedbackLabel_->setObjectName(u"setupAccountFeedbackLabel"_s);
    setupAccountFeedbackLabel_->setWordWrap(true);
    setupAccountFeedbackLabel_->setMinimumWidth(40);
    setupAccountFeedbackLabel_->hide();
    lay->addWidget(setupAccountFeedbackLabel_);

    lay->addSpacing(8);
    auto *saveBtn = new QPushButton(tr("Save & Start"), body);
    saveBtn->setObjectName(u"setupSaveButton"_s);
    saveBtn->setMinimumHeight(48);
    saveBtn->setStyleSheet(
        u"QPushButton { background-color: #46B7B0; color: #0D1014; border: none; border-radius: 10px; font-weight: 700; }"_s);
    connect(saveBtn, &QPushButton::clicked, this, [this] {
        settings_->setLiveProvider(selectedProvider_);
        settings_->setNexaAiModel(setupNexaModelEdit_->text());
        settings_->setNexaAiVoice(selectedNexaVoice_.isEmpty() ? u"troy"_s : selectedNexaVoice_);
        settings_->setGeminiApiKey(setupKeyEdit_->text());
        settings_->setGeminiModel(setupModelEdit_->text());
        settings_->setGeminiVoice(selectedVoice_.isEmpty() ? u"Aoede"_s : selectedVoice_);

        const DirectLiveEngine engine = resolvePhoneLiveEngine();
        if (engine == DirectLiveEngine::NexaAi && !phoneLive_->hasProEntitlement()) {
            if (setupAccountFeedbackLabel_) {
                setupAccountFeedbackLabel_->setText(
                    tr("Nexa AI requires an active Pro or Team plan. Sign in or activate a Pro licence above."));
                setupAccountFeedbackLabel_->setStyleSheet(u"color: #e5534b;"_s);
                setupAccountFeedbackLabel_->show();
            }
            return;
        }
        if (engine == DirectLiveEngine::GeminiLive && settings_->geminiApiKey().isEmpty()) {
            if (setupAccountFeedbackLabel_) {
                setupAccountFeedbackLabel_->setText(
                    tr("Enter a Gemini API key below, or sign in with Pro to use Nexa AI with no API key."));
                setupAccountFeedbackLabel_->setStyleSheet(u"color: #e5534b;"_s);
                setupAccountFeedbackLabel_->show();
            }
            return;
        }

        live_->setPairedAvailable(settings_->isPaired());
        live_->setTarget(LivePage::Target::PhoneLive);
        pages_->setCurrentWidget(live_);
        startPhoneLiveForEngine(engine, false);
        syncPhoneLiveView();
    });
    lay->addWidget(saveBtn);

    auto *cancelBtn = new QPushButton(tr("Cancel"), body);
    cancelBtn->setObjectName(u"setupCancelButton"_s);
    cancelBtn->setMinimumHeight(46);
    connect(cancelBtn, &QPushButton::clicked, this, returnFromSetup);
    lay->addWidget(cancelBtn);
    lay->addStretch(1);

    refreshAccountSetupUi();
    refreshAssistantSetupUi();
    return page;
}

void PhoneWindow::keyPressEvent(QKeyEvent *event) {
    if (event->key() == Qt::Key_Back || event->key() == Qt::Key_Escape) {
        if (pages_->currentWidget() == trustPage_) {
            pendingTrust_.reset();
            showPairPage();
            event->accept();
            return;
        }
        if (pages_->currentWidget() == setupPage_) {
            QWidget *dest = setupReturnPage_;
            if (!dest || dest == setupPage_) dest = live_;
            pages_->setCurrentWidget(dest);
            event->accept();
            return;
        }
        if (pages_->currentWidget() == chat_ && chat_->isMoreOpen()) {
            chat_->closeMore();
            event->accept();
            return;
        }
        if (pages_->currentWidget() == live_) {
            if (settings_->isPaired()) pages_->setCurrentWidget(chat_);
            else showPairPage();
            event->accept();
            return;
        }
    }
    QMainWindow::keyPressEvent(event);
}

void PhoneWindow::showPhoneLiveSetup(const QString &notice) {
    // Full in-window page inside PhoneWindow's single fullscreen QtWindow: avoids Qt 6.8 Android
    // secondary QtWindow/QtTextureView dialogs whose touch hit-testing breaks on mobile devices.
    if (pages_->currentWidget() != setupPage_) setupReturnPage_ = pages_->currentWidget();
    selectedProvider_ = settings_->liveProvider();
    if (QAbstractButton *btn = setupProviderGroup_->button(int(selectedProvider_))) {
        btn->setChecked(true);
    }
    setupNexaModelEdit_->setText(settings_->nexaAiModel());
    selectedNexaVoice_ = settings_->nexaAiVoice().isEmpty() ? u"troy"_s : settings_->nexaAiVoice();
    for (QAbstractButton *btn : setupNexaVoiceGroup_->buttons()) {
        btn->setChecked(btn->property("voiceName").toString() == selectedNexaVoice_);
    }
    setupKeyEdit_->setText(settings_->geminiApiKey());
    setupModelEdit_->setText(settings_->geminiModel());
    selectedVoice_ = settings_->geminiVoice().isEmpty() ? u"Aoede"_s : settings_->geminiVoice();
    for (QAbstractButton *btn : setupVoiceGroup_->buttons()) {
        btn->setChecked(btn->property("voiceName").toString() == selectedVoice_);
    }
    if (setupAccountFeedbackLabel_) {
        if (notice.trimmed().isEmpty()) {
            setupAccountFeedbackLabel_->hide();
        } else {
            setupAccountFeedbackLabel_->setText(notice.trimmed());
            setupAccountFeedbackLabel_->setStyleSheet(u"color: #e5534b;"_s);
            setupAccountFeedbackLabel_->show();
        }
    }
    refreshAccountSetupUi();
    refreshAssistantSetupUi();
    updateSetupProviderVisibility();
    pages_->setCurrentWidget(setupPage_);
}

void PhoneWindow::refreshAssistantSetupUi() {
    if (!setupAssistantSection_) return;
    const PhoneAssistantStatus st = deviceController_ ? deviceController_->assistantStatus() : PhoneAssistantStatus{};
    const bool wakeEnabled = settings_->backgroundWakeEnabled();
    const bool bootEnabled = settings_->autoStartOnBoot();

    if (setupWakeToggleButton_) {
        const QSignalBlocker b(setupWakeToggleButton_);
        setupWakeToggleButton_->setChecked(wakeEnabled);
        setupWakeToggleButton_->setText(wakeEnabled ? tr("Always-on \"Hey Nexa\": On")
                                                    : tr("Always-on \"Hey Nexa\": Off"));
    }
    if (setupWakeStatusLabel_) {
        if (!st.wakeStatus.isEmpty()) {
            setupWakeStatusLabel_->setText(st.wakeStatus);
        } else if (st.wakeServiceRunning) {
            setupWakeStatusLabel_->setText(st.wakeServicePaused
                                               ? tr("Background service running (paused)")
                                               : tr("Listening in background for \"Hey Nexa\""));
        } else if (wakeEnabled) {
            setupWakeStatusLabel_->setText(
                st.androidPlatform ? tr("Starting background \"Hey Nexa\" listener…")
                                   : tr("Saved — runs in background on Android devices"));
        } else {
            setupWakeStatusLabel_->setText(tr("Background \"Hey Nexa\" listening is off."));
        }
    }
    if (setupBootToggleButton_) {
        const QSignalBlocker b(setupBootToggleButton_);
        setupBootToggleButton_->setChecked(bootEnabled);
        setupBootToggleButton_->setText(bootEnabled ? tr("Auto-start on device boot: On")
                                                    : tr("Auto-start on device boot: Off"));
    }
    if (setupAccessibilityStatusLabel_) {
        setupAccessibilityStatusLabel_->setText(
            st.accessibilityEnabled
                ? tr("Full Android Control (Accessibility): Enabled")
                : tr("Full Android Control (Accessibility): Not enabled — needed to read screens, tap & type."));
    }
    if (setupDefaultAssistStatusLabel_) {
        setupDefaultAssistStatusLabel_->setText(
            st.defaultAssistant
                ? tr("Default Digital Assistant: Nexa (active)")
                : tr("Default Digital Assistant: Not set — choose Nexa to summon by long-pressing power/home."));
    }
    if (setupBatteryOptButton_) {
        setupBatteryOptButton_->setText(st.batteryOptimizationIgnored
                                            ? tr("Unrestricted Background: Allowed")
                                            : tr("Allow Unrestricted Background"));
    }
}

void PhoneWindow::updateSetupProviderVisibility() {
    if (!setupNexaSection_ || !setupGeminiSection_) return;
    if (selectedProvider_ == PhoneLiveProvider::NexaAi) {
        setupNexaSection_->show();
        setupGeminiSection_->hide();
    } else if (selectedProvider_ == PhoneLiveProvider::GeminiLive) {
        setupNexaSection_->hide();
        setupGeminiSection_->show();
    } else {
        setupNexaSection_->show();
        // In Auto mode, Pro users don't need any third-party API key — hide Gemini unless they already configured one.
        const bool showOptionalGemini = !phoneLive_->hasProEntitlement() || !settings_->geminiApiKey().isEmpty();
        setupGeminiSection_->setVisible(showOptionalGemini);
    }
}

void PhoneWindow::refreshAccountSetupUi() {
    if (!setupAccountPlanLabel_ || !setupAccountUsageLabel_) return;
    if (!account_) {
        setupAccountPlanLabel_->setText(tr("Plan: Free (account service unavailable)"));
        setupAccountUsageLabel_->setText(tr("Upgrade to Pro or Team to use Nexa AI with no API key."));
        for (QWidget *w : std::initializer_list<QWidget *>{setupSignInButton_, setupActivateKeyButton_,
                                                           setupDeactivateKeyButton_, setupRefreshAccountButton_,
                                                           setupLicenseKeyEdit_}) {
            if (w) w->setEnabled(false);
        }
        return;
    }

    const Entitlements ent = account_->verifiedFeatures();
    const bool signedIn = account_->isSignedIn();
    const bool inProgress = account_->signInInProgress();
    setupAccountPlanLabel_->setText(tr("Plan: %1").arg(account_->status()));

    if (setupSignInButton_) {
        setupSignInButton_->setVisible(!signedIn && !inProgress);
        setupSignInButton_->setEnabled(!inProgress);
    }
    if (setupOpenBrowserButton_) {
        setupOpenBrowserButton_->setVisible(inProgress && !account_->signInUrl().isEmpty());
    }
    if (setupCancelSignInButton_) setupCancelSignInButton_->setVisible(inProgress);
    if (setupSignOutButton_) setupSignOutButton_->setVisible(signedIn);
    if (setupRefreshAccountButton_) {
        setupRefreshAccountButton_->setEnabled(signedIn || account_->hasLicenseKey());
    }
    if (setupDeactivateKeyButton_) setupDeactivateKeyButton_->setEnabled(account_->hasLicenseKey());
    if (setupSignInCodeLabel_) {
        if (inProgress && !account_->signInCode().isEmpty()) {
            setupSignInCodeLabel_->setText(
                tr("Code: %1\nOpen %2 to finish sign-in.").arg(account_->signInCode(), account_->signInUrl()));
            setupSignInCodeLabel_->show();
        } else if (!inProgress) {
            setupSignInCodeLabel_->hide();
        }
    }

    if (!ent.nexaAi) {
        setupAccountUsageLabel_->setText(
            account_->isValidating()
                ? tr("Checking your Nexa plan…")
                : tr("Nexa AI locked — only Pro and Team plans can use Nexa AI on Live."));
    } else {
        const NexaAiUsage &u = account_->aiUsage();
        if (ent.nexaAiUnlimited || u.unlimited) {
            setupAccountUsageLabel_->setText(
                u.known ? tr("Nexa AI unlocked (Unlimited · %1 used this month)").arg(u.used)
                        : tr("Nexa AI unlocked (Unlimited requests)"));
        } else if (u.known) {
            setupAccountUsageLabel_->setText(
                tr("Nexa AI unlocked · %1 / %2 requests left this month").arg(u.remaining).arg(u.limit));
        } else {
            setupAccountUsageLabel_->setText(
                tr("Nexa AI unlocked · %1 requests/month included").arg(ent.nexaAiMonthlyRequests));
        }
    }
    updateSetupProviderVisibility();
}

void PhoneWindow::syncPhoneLiveView() {
    const DirectLiveEngine engine =
        phoneLive_->isActive() ? phoneLive_->activeEngine() : resolvePhoneLiveEngine();
    const QString engKey = (engine == DirectLiveEngine::NexaAi) ? u"nexa-ai"_s : u"gemini-live"_s;
    const QString engLabel = (engine == DirectLiveEngine::NexaAi) ? tr("Nexa AI") : tr("Gemini Live");
    live_->setPhoneLiveState(phoneLive_->isActive(), phaseKeyFromEnum(phoneLive_->phase()), phoneLive_->ticker(),
                             phoneLive_->isPaused(), phoneLive_->pauseReason(), phoneLive_->isMicMuted(),
                             phoneLive_->isCameraEnabled(), phoneLive_->voiceName(), engKey, engLabel);
}

void PhoneWindow::fetchPcLiveFrameNow() {
    if (!client_->isOnline() || !pcLiveState_.active || pcLiveState_.screenBlinded) return;
#ifdef Q_OS_ANDROID
    if (qGuiApp && qGuiApp->applicationState() != Qt::ApplicationActive) return;
    constexpr qint64 kMinFrameFetchMs = 200; // cap Android PC screen preview to <= 5 fps
    if (lastFrameFetchClock_.isValid()) {
        const qint64 elapsed = lastFrameFetchClock_.elapsed();
        if (elapsed < kMinFrameFetchMs) {
            if (!frameFetchTimer_.isActive()) frameFetchTimer_.start(int(kMinFrameFetchMs - elapsed));
            return;
        }
    }
#endif
    if (frameFetchInFlight_) {
        frameFetchPending_ = true;
        return;
    }
    frameFetchTimer_.stop();
    lastFrameFetchClock_.restart();
    frameFetchInFlight_ = true;
    frameFetchPending_ = false;
    const QPointer<PhoneWindow> self(this);
    client_->fetchLiveFrame([self](Result<QByteArray> res) {
        if (!self) return;
        if (!res || self->live_->target() != LivePage::Target::PcLive) {
            self->frameFetchInFlight_ = false;
            return;
        }
        const QByteArray bytes = res.value();
        // Decode and pre-scale JPEG off the UI thread so Android touch/scrolling never janks.
        QThreadPool::globalInstance()->start([self, bytes] {
            QImage img;
            if (img.loadFromData(bytes, "JPEG")) {
                constexpr int kMaxPreviewWidth = 800;
                if (img.width() > kMaxPreviewWidth) {
                    img = img.scaledToWidth(kMaxPreviewWidth, Qt::FastTransformation);
                }
            }
            if (!self) return;
            PhoneWindow *win = self.data();
            QMetaObject::invokeMethod(
                win,
                [win, img] {
                    win->frameFetchInFlight_ = false;
                    if (!img.isNull() && win->live_->target() == LivePage::Target::PcLive
                        && win->pcLiveState_.active && !win->pcLiveState_.screenBlinded) {
                        win->live_->setPreviewFrame(img);
                    }
                    if (win->frameFetchPending_ && win->pages_->currentWidget() == win->live_
                        && win->live_->target() == LivePage::Target::PcLive && win->live_->isPreviewEnabled()
                        && win->pcLiveState_.active && !win->pcLiveState_.screenBlinded) {
                        win->frameFetchPending_ = false;
                        win->fetchPcLiveFrameNow();
                    }
                },
                Qt::QueuedConnection);
        });
    });
}

void PhoneWindow::start() {
    if (ownedDeviceBridge_) ownedDeviceBridge_->installNativeBridge();
    if (deviceController_ && settings_->backgroundWakeEnabled()) {
        deviceController_->setWakeServiceEnabled(true, settings_->autoStartOnBoot());
    }
    refreshAssistantSetupUi();
    pair_->setDeviceName(settings_->deviceName());
    const RemoteEndpoint endpoint = settings_->endpoint();
    if (endpoint.isValid()) {
        pair_->setAddress(endpoint.port == RemoteEndpoint::kDefaultPort ? endpoint.host
                                                                        : u"%1:%2"_s.arg(endpoint.host).arg(endpoint.port));
    }
    if (!settings_->isPaired()) {
        showPairPage();
        return;
    }
    client_->setEndpoint(endpoint);
    client_->setPinnedFingerprint(settings_->fingerprint());
    client_->setToken(settings_->token());
    useLearnedRoutes();
    pages_->setCurrentWidget(chat_);
    client_->connectToNexa();
}

void PhoneWindow::useLearnedRoutes() {
    QList<RemoteEndpoint> ways;
    for (const RemoteRoute &route : settings_->routes()) {
        if (const std::optional<RemoteEndpoint> way = RemoteEndpoint::fromRoute(route)) ways.append(*way);
    }
    client_->setAlternates(ways);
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
    const QPointer<PhoneWindow> self(this);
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
        // Full in-window trust page inside PhoneWindow's single fullscreen QtWindow: avoids Qt 6.8
        // Android secondary QMessageBox QtWindow/QtTextureView touch bugs and shows the full wrapped fingerprint.
        self->pendingTrust_ = PendingTrust{endpoint, code, name, certificate.fingerprint};
        self->trustHostLabel_->setText(tr("Nexa at %1 shows this certificate:").arg(endpoint.host));
        self->trustFingerprintEdit_->setPlainText(certificate.fingerprint);
        self->pages_->setCurrentWidget(self->trustPage_);
    });
}

void PhoneWindow::pairNow(const RemoteEndpoint &endpoint, const QString &code, const QString &name) {
    qWarning().noquote() << "nexa pairing: asking" << endpoint.url(u"/api/pair"_s);
    const QPointer<PhoneWindow> self(this);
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
    switch (state) {
    case RemoteClient::State::Online:
        chat_->setStatus(tr("Your PC · connected"), ChatPage::Status::Ok);
        break;
    case RemoteClient::State::Connecting:
        chat_->setStatus(tr("connecting…"), ChatPage::Status::Plain);
        break;
    case RemoteClient::State::Waiting:
        chat_->setStatus(detail, ChatPage::Status::Warn);
        break;
    case RemoteClient::State::Offline:
        chat_->setStatus(detail.isEmpty() ? tr("offline") : detail, ChatPage::Status::Warn);
        break;
    }
    showCore();
}

void PhoneWindow::onWelcomed(const QString &device, bool voice, bool busy, const QString &mode) {
    device_ = device;
    voiceAvailable_ = voice;
    // The phone's own name (as it was paired) says nothing here; the pill keeps to what the phone is connected to.
    chat_->setStatus(tr("Your PC · connected"), ChatPage::Status::Ok);
    chat_->setVoiceAvailable(voice);
    live_->setPairedAvailable(true);
    live_->setVoiceAvailable(voice);
    // The PC sends its lock and what waits right after the welcome: whatever was shown before is out of date.
    chat_->setLocked(false, {});
    chat_->clearApprovals();
    chat_->setBusy(busy);
    pcMode_ = coreModeFromKey(mode).value_or(busy ? CoreMode::Thinking : CoreMode::Idle);
    pcNodes_ = NoNode;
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
        break;
    case Type::Step:
        chat_->addMessage(message.ok ? ChatPage::Kind::Step : ChatPage::Kind::StepFailed, message.text);
        break;
    case Type::Finished:
        chat_->endReply();
        if (localMode_ == CoreMode::Transcribing) setLocalMode(std::nullopt);
        break;
    case Type::Failed:
        chat_->endReply();
        chat_->addMessage(ChatPage::Kind::Error, message.text);
        if (localMode_ == CoreMode::Transcribing) setLocalMode(std::nullopt);
        break;
    case Type::Transcript:
        chat_->addMessage(ChatPage::Kind::Heard, u"“%1”"_s.arg(message.text));
        if (localMode_ == CoreMode::Transcribing) setLocalMode(std::nullopt);
        break;
    case Type::Speech: {
        const QPointer<PhoneWindow> self(this);
        client_->fetch(message.url, [self](Result<QByteArray> wav) {
            if (self && wav) self->player_->play(wav.value());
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
        break;
    case Type::Lock:
        chat_->setLocked(message.locked, message.text);
        break;
    case Type::Approval:
        chat_->addApproval(message.id, message.agent, message.tool, message.text);
        break;
    case Type::Settled:
        chat_->settleApproval(message.id);
        break;
    case Type::Welcome:
    case Type::Pong:
    case Type::Routes:          // the client says them (routesLearned)
    case Type::Theme:           // handled by RemoteClient::themeChanged
    case Type::LiveState:       // handled by RemoteClient::liveStateChanged
    case Type::LiveFrame:       // handled by RemoteClient::liveFrameAvailable
    case Type::LiveOverlay:     // handled by RemoteClient::liveOverlayChanged
    case Type::SessionsState:   // handled by RemoteClient::sessionsStateChanged
    case Type::MissionState:    // handled by RemoteClient::missionStateChanged
    case Type::ProactiveState:  // handled by RemoteClient::proactiveStateChanged
    case Type::ProactiveAlert:  // handled by RemoteClient::proactiveAlertReceived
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
    if (!client_->ask(text)) chat_->addMessage(ChatPage::Kind::Error, tr("Not connected to Nexa."));
}

void PhoneWindow::onAskWithFiles(const QString &text, const QStringList &filePaths) {
    const QPointer<PhoneWindow> self(this);
    client_->uploadAsk(text, filePaths, [self](Result<void> res) {
        if (self && !res) self->chat_->addMessage(ChatPage::Kind::Error, res.error().message);
    });
}

void PhoneWindow::onTalkPressed() {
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

void PhoneWindow::startHandsFreeFollowUp() {
    const bool onPcLiveVoice = (pages_->currentWidget() == live_ && live_->target() == LivePage::Target::PcLive
                                && pcLiveState_.active && pcLiveState_.inputMode != u"text"_s
                                && !pcLiveState_.micMuted);
    if ((!chat_->isHandsFree() && !onPcLiveVoice) || !voiceAvailable_ || !client_->isOnline()
        || recorder_->isRecording() || localMode_ == CoreMode::Speaking) {
        return;
    }
    wantTalk_ = false;
    tapRecording_ = true;
#if QT_CONFIG(permissions)
    QMicrophonePermission microphone;
    if (qApp->checkPermission(microphone) != Qt::PermissionStatus::Granted) {
        tapRecording_ = false;
        return;
    }
#endif
    beginRecording();
}

void PhoneWindow::beginRecording() {
    // The button was let go while the permission was being asked for — unless that was a tap.
    if (!wantTalk_ && !tapRecording_) return;
    player_->stop();        // talking over a reply cuts it, as on the PC
    recorder_->start();
    if (!recorder_->isRecording()) return;
    if (tapRecording_) recorder_->setStopOnSilence(true);
    chat_->setRecording(true);
    live_->setRecording(true);
    chat_->setStatus(tr("listening…"), ChatPage::Status::Recording);
    setLocalMode(CoreMode::Listening);
}

void PhoneWindow::onTalkReleased() {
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
    if (!client_->askAloud(pcm)) {
        chat_->addMessage(ChatPage::Kind::Error, tr("Not connected to Nexa."));
        return;
    }
    setLocalMode(CoreMode::Transcribing);
}

void PhoneWindow::onRecordingStopped() {
    tapRecording_ = false;
    chat_->setRecording(false);
    live_->setRecording(false);
    if (localMode_ == CoreMode::Listening) setLocalMode(std::nullopt);
    onStateChanged(client_->state(), device_);
}

void PhoneWindow::forget() {
    if (phoneLive_->isActive()) phoneLive_->stop();
    pcLiveState_ = {};
    lastOverlayJson_.clear();
    chat_->setLiveActive(false);
    live_->setPairedAvailable(false);
    client_->disconnectFromNexa();
    client_->setToken({});
    settings_->forgetToken();
    chat_->clear();
    showPairPage();
}

void PhoneWindow::setLocalMode(std::optional<CoreMode> mode) {
    localMode_ = mode;
    showCore();
}

void PhoneWindow::showCore() {
    const bool online = client_->isOnline();
    const CoreMode mode = !online ? CoreMode::Offline : localMode_.value_or(pcMode_);
    const CoreNodes nodes = online && !localMode_ ? pcNodes_ : NoNode;
    // The phone's own listening, recognising and reading aloud say what to do here; the PC's say it is the PC.
    const bool mine = localMode_.has_value();
    QString hint;
    switch (mode) {
    case CoreMode::Idle: hint = tr("Say a request, or type one."); break;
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
