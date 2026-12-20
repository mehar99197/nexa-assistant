#include "PhoneWindow.h"

#include "ChatPage.h"
#include "LivePage.h"
#include "PairPage.h"
#include "PhoneLiveController.h"
#include "PhoneSettings.h"
#include "Recorder.h"
#include "SpeechPlayer.h"
#include "core/Logging.h"

#include <QApplication>
#include <QButtonGroup>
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
                         QWidget *parent)
    : QMainWindow(parent),
      settings_(settings),
      client_(client),
      recorder_(recorder),
      player_(player),
      phoneLive_(std::make_unique<PhoneLiveController>(recorder, this)) {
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
    connect(live_, &LivePage::setupRequested, this, &PhoneWindow::showPhoneLiveSetup);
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
        }
    });
    connect(live_, &LivePage::cameraToggleRequested, this, [this] {
        if (live_->target() == LivePage::Target::PhoneLive) {
            phoneLive_->toggleCamera();
        }
    });
    connect(live_, &LivePage::previewToggled, this, [this](bool on) {
        if (on && live_->target() == LivePage::Target::PcLive && pcLiveState_.active) {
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

    connect(client_, &RemoteClient::stateChanged, this, &PhoneWindow::onStateChanged);
    connect(client_, &RemoteClient::welcomed, this, &PhoneWindow::onWelcomed);
    connect(client_, &RemoteClient::themeChanged, this, [this](const remote::ThemeStyle &style) {
        chat_->applyRemoteTheme(style);
        applyLiveThemeFromRemote(style);
    });
    connect(client_, &RemoteClient::liveStateChanged, this, [this](const remote::LiveState &state) {
        const bool becameActive = state.active && !pcLiveState_.active;
        pcLiveState_ = state;
        chat_->setLiveActive(state.active);
        live_->setPairedAvailable(settings_->isPaired());
        live_->applyPcLiveState(state);
        if (!state.active) {
            lastOverlayJson_.clear();
            if (live_->target() == LivePage::Target::PcLive) live_->clearPreview();
        } else if (becameActive && pages_->currentWidget() == live_
                   && live_->target() == LivePage::Target::PcLive && live_->isPreviewEnabled()) {
            fetchPcLiveFrameNow();
        }
    });
    connect(client_, &RemoteClient::liveFrameAvailable, this, [this](quint64, int, int, int, int) {
        if (pages_->currentWidget() == live_ && live_->target() == LivePage::Target::PcLive
            && live_->isPreviewEnabled() && pcLiveState_.active) {
            fetchPcLiveFrameNow();
        }
    });
    connect(client_, &RemoteClient::liveOverlayChanged, this, [this](const QString &json) {
        lastOverlayJson_ = json;
        if (live_->target() == LivePage::Target::PcLive) {
            live_->setOverlaySceneJson(json);
        }
    });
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
    connect(player_, &SpeechPlayer::started, this, [this] { setLocalMode(CoreMode::Speaking); });
    connect(player_, &SpeechPlayer::finished, this, [this] {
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
            && live_->isPreviewEnabled() && pcLiveState_.active) {
            fetchPcLiveFrameNow();
        }
    });
#ifdef Q_OS_ANDROID
    if (qGuiApp) {
        connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
            if (state != Qt::ApplicationActive && phoneLive_ && phoneLive_->isCameraEnabled()) {
                phoneLive_->setCameraEnabled(false);
            }
        });
    }
#endif
}

PhoneWindow::~PhoneWindow() = default;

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
    if (pcLiveState_.active && live_->isPreviewEnabled()) {
        fetchPcLiveFrameNow();
    }
}

void PhoneWindow::openPhoneLive(bool autoStart) {
    live_->setPairedAvailable(settings_->isPaired());
    live_->setTarget(LivePage::Target::PhoneLive);
    pages_->setCurrentWidget(live_);
    syncPhoneLiveView();

    if (!autoStart || phoneLive_->isActive()) return;
    if (settings_->geminiApiKey().isEmpty()) {
        showPhoneLiveSetup();
        return;
    }
    phoneLive_->start(settings_->geminiApiKey(), settings_->geminiModel(), settings_->geminiVoice());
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

    auto *header = new QHBoxLayout;
    header->setContentsMargins(12, 10, 12, 8);
    header->setSpacing(10);
    auto *backBtn = new QToolButton(page);
    backBtn->setObjectName(u"setupBackButton"_s);
    backBtn->setText(tr("←"));
    backBtn->setMinimumSize(42, 42);
    connect(backBtn, &QToolButton::clicked, this, [this] { pages_->setCurrentWidget(live_); });
    header->addWidget(backBtn);
    auto *title = new QLabel(tr("Direct Gemini Live"), page);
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

    auto *note = new QLabel(
        tr("Connect directly from Android to Gemini Live over WebSockets with live microphone audio and optional "
           "phone camera vision. Your API key stays only in this phone's private settings."),
        body);
    note->setWordWrap(true);
    lay->addWidget(note);

    auto *keyLbl = new QLabel(tr("Gemini API key"), body);
    lay->addWidget(keyLbl);
    auto *keyRow = new QHBoxLayout;
    keyRow->setSpacing(8);
    setupKeyEdit_ = new QLineEdit(body);
    setupKeyEdit_->setObjectName(u"setupKeyEdit"_s);
    setupKeyEdit_->setEchoMode(QLineEdit::Password);
    setupKeyEdit_->setPlaceholderText(tr("AIza… Gemini API key"));
    setupKeyEdit_->setClearButtonEnabled(true);
    keyRow->addWidget(setupKeyEdit_, 1);
    auto *showKeyBtn = new QToolButton(body);
    showKeyBtn->setObjectName(u"setupShowKeyButton"_s);
    showKeyBtn->setCheckable(true);
    showKeyBtn->setText(tr("Show"));
    showKeyBtn->setMinimumHeight(42);
    connect(showKeyBtn, &QToolButton::toggled, this, [this, showKeyBtn](bool shown) {
        setupKeyEdit_->setEchoMode(shown ? QLineEdit::Normal : QLineEdit::Password);
        showKeyBtn->setText(shown ? tr("Hide") : tr("Show"));
    });
    keyRow->addWidget(showKeyBtn);
    lay->addLayout(keyRow);

    auto *modelLbl = new QLabel(tr("Model"), body);
    lay->addWidget(modelLbl);
    setupModelEdit_ = new QLineEdit(body);
    setupModelEdit_->setObjectName(u"setupModelEdit"_s);
    setupModelEdit_->setPlaceholderText(u"gemini-2.5-flash-native-audio-preview-12-2025"_s);
    setupModelEdit_->setClearButtonEnabled(true);
    lay->addWidget(setupModelEdit_);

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
        auto *btn = new QPushButton(p.label, body);
        btn->setMinimumHeight(40);
        connect(btn, &QPushButton::clicked, this, [this, id = p.id] { setupModelEdit_->setText(id); });
        lay->addWidget(btn);
    }

    auto *voiceLbl = new QLabel(tr("Voice"), body);
    lay->addWidget(voiceLbl);
    setupVoiceGroup_ = new QButtonGroup(this);
    setupVoiceGroup_->setExclusive(true);
    const QStringList voices = {u"Aoede"_s, u"Puck"_s, u"Charon"_s, u"Kore"_s, u"Fenrir"_s};
    auto *voiceRow1 = new QHBoxLayout;
    voiceRow1->setSpacing(6);
    auto *voiceRow2 = new QHBoxLayout;
    voiceRow2->setSpacing(6);
    for (int i = 0; i < voices.size(); ++i) {
        const QString &v = voices.at(i);
        auto *vb = new QPushButton(v, body);
        vb->setCheckable(true);
        vb->setProperty("voiceName", v);
        vb->setMinimumHeight(40);
        setupVoiceGroup_->addButton(vb, i);
        connect(vb, &QPushButton::clicked, this, [this, v] { selectedVoice_ = v; });
        (i < 3 ? voiceRow1 : voiceRow2)->addWidget(vb, 1);
    }
    lay->addLayout(voiceRow1);
    lay->addLayout(voiceRow2);

    lay->addSpacing(8);
    auto *saveBtn = new QPushButton(tr("Save & Start"), body);
    saveBtn->setObjectName(u"setupSaveButton"_s);
    saveBtn->setMinimumHeight(48);
    saveBtn->setStyleSheet(
        u"QPushButton { background-color: #46B7B0; color: #0D1014; border: none; border-radius: 10px; font-weight: 700; }"_s);
    connect(saveBtn, &QPushButton::clicked, this, [this] {
        settings_->setGeminiApiKey(setupKeyEdit_->text());
        settings_->setGeminiModel(setupModelEdit_->text());
        settings_->setGeminiVoice(selectedVoice_.isEmpty() ? u"Aoede"_s : selectedVoice_);
        pages_->setCurrentWidget(live_);
        if (!settings_->geminiApiKey().isEmpty() && live_->target() == LivePage::Target::PhoneLive) {
            phoneLive_->start(settings_->geminiApiKey(), settings_->geminiModel(), settings_->geminiVoice());
        }
    });
    lay->addWidget(saveBtn);

    auto *cancelBtn = new QPushButton(tr("Cancel"), body);
    cancelBtn->setObjectName(u"setupCancelButton"_s);
    cancelBtn->setMinimumHeight(46);
    connect(cancelBtn, &QPushButton::clicked, this, [this] { pages_->setCurrentWidget(live_); });
    lay->addWidget(cancelBtn);
    lay->addStretch(1);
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
            pages_->setCurrentWidget(live_);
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

void PhoneWindow::showPhoneLiveSetup() {
    // Full in-window page inside PhoneWindow's single fullscreen QtWindow: avoids Qt 6.8 Android
    // secondary QtWindow/QtTextureView dialogs whose touch hit-testing breaks on mobile devices.
    setupKeyEdit_->setText(settings_->geminiApiKey());
    setupModelEdit_->setText(settings_->geminiModel());
    selectedVoice_ = settings_->geminiVoice().isEmpty() ? u"Aoede"_s : settings_->geminiVoice();
    for (QAbstractButton *btn : setupVoiceGroup_->buttons()) {
        btn->setChecked(btn->property("voiceName").toString() == selectedVoice_);
    }
    pages_->setCurrentWidget(setupPage_);
}

void PhoneWindow::syncPhoneLiveView() {
    live_->setPhoneLiveState(phoneLive_->isActive(), phaseKeyFromEnum(phoneLive_->phase()), phoneLive_->ticker(),
                             phoneLive_->isPaused(), phoneLive_->pauseReason(), phoneLive_->isMicMuted(),
                             phoneLive_->isCameraEnabled(), phoneLive_->voiceName());
}

void PhoneWindow::fetchPcLiveFrameNow() {
    if (!client_->isOnline() || !pcLiveState_.active) return;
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
                        && win->pcLiveState_.active) {
                        win->live_->setPreviewFrame(img);
                    }
                    if (win->frameFetchPending_ && win->pages_->currentWidget() == win->live_
                        && win->live_->target() == LivePage::Target::PcLive && win->live_->isPreviewEnabled()
                        && win->pcLiveState_.active) {
                        win->frameFetchPending_ = false;
                        win->fetchPcLiveFrameNow();
                    }
                },
                Qt::QueuedConnection);
        });
    });
}

void PhoneWindow::start() {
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
    case Type::Routes:      // the client says them (routesLearned)
    case Type::Theme:       // handled by RemoteClient::themeChanged
    case Type::LiveState:   // handled by RemoteClient::liveStateChanged
    case Type::LiveFrame:   // handled by RemoteClient::liveFrameAvailable
    case Type::LiveOverlay: // handled by RemoteClient::liveOverlayChanged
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
