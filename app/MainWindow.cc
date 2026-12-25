#include "app/MainWindow.h"
#include "core/account/AccountManager.h"
#include "core/account/UpdateChecker.h"
#include "voice/EngineLocator.h"
#include "system/setup/EngineAssets.h"
#include "system/setup/AssetDownloader.h"

#include "app/ActionLogDock.h"
#include "app/ActivityStream.h"
#include "app/AddTasksDialog.h"
#include "app/AgentsRail.h"
#include "app/AppController.h"
#include "app/ChatView.h"
#include "app/CoreCard.h"
#include "app/MetricsTiles.h"
#include "app/MissionBoard.h"
#include "app/TaskListModel.h"
#include "app/TaskStrip.h"
#include "app/TaskTranscriptDrawer.h"
#include "app/GlobalShortcuts.h"
#include "app/MicButton.h"
#include "app/PhonePanel.h"
#include "app/SessionHistoryDrawer.h"
#include "app/SettingsDialog.h"
#include "core/agent/Persona.h"
#include "core/mission/MissionControl.h"
#include "core/session/SessionStore.h"
#include "core/tools/ToolExecutor.h"
#include "remote/RemoteServer.h"
#include "system/android/AndroidDevice.h"
#include "system/browser/BrowserService.h"
#include "system/files/AttachmentLoader.h"
#include "system/helper/HelperClient.h"
#include "system/info/ProcessStats.h"
#include "ui/BackdropWidget.h"
#include "ui/ChromeFrame.h"
#include "ui/NexaCoreWidget.h"
#include "voice/pipeline/VoicePipeline.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QCompleter>
#include <QDialog>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QStatusBar>
#include <QStyle>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <initializer_list>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

// Ids of the portal hotkeys (see app/main.cc).
const QLatin1StringView kTalkShortcut{"talk"};
const QLatin1StringView kPanicShortcut{"panic"};

constexpr int kInputHeight = 50;

QString policyWords(const QString &mode) {
    if (mode == u"confirm-risky"_s) return QObject::tr("Confirm risky");
    if (mode == u"confirm-all"_s) return QObject::tr("Confirm all");
    return QObject::tr("Autonomous");
}

// A dynamic property the stylesheet selects on ([busy="true"]) takes effect after a repolish.
void repolish(QWidget *widget) {
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
    widget->update();
}

// "OpenRouter anyapi/google/gemini-2.5-flash-lite → whisper.cpp (base.en)" becomes
// "gemini-2.5-flash-lite, then whisper.cpp base.en": the status bar has one line for all of it.
QString shortEngineNames(const QString &chain, const QString &provider) {
    QStringList links;
    for (QString link : chain.split(u" → "_s, Qt::SkipEmptyParts)) {
        if (!provider.isEmpty() && link.startsWith(provider + u' ')) link.remove(0, provider.size() + 1);
        const QStringList segments = link.split(u'/');
        if (segments.size() >= 3) link = segments.last();
        // "Piper (en_US-lessac-medium)": the engine is the news, the voice is in the tooltip.
        if (link.startsWith(u"Piper"_s)) link = u"Piper"_s;
        link.remove(u'(').remove(u')');
        links.append(link.trimmed());
    }
    return links.join(u", then "_s);
}

} // namespace

MainWindow::MainWindow(AppController *controller, ProviderRegistry *registry, ToolExecutor *executor,
                       HttpClient *http, GlobalShortcuts *shortcuts, SystemStatus status, const QString &auditPath,
                       QWidget *parent)
    : QMainWindow(parent),
      controller_(controller),
      registry_(registry),
      executor_(executor),
      http_(http),
      shortcuts_(shortcuts),
      status_(std::move(status)),
      auditPath_(auditPath),
      pack_(NexaThemes::resolve(controller->config().ui.theme)),
      design_(NexaDesigns::resolve(controller->config().ui.design)) {
    setWindowTitle(tr("Nexa"));
    // 1280 × 800, or less: never bigger than the screen it opens on (a laptop at 125 % has 1536 × 864 in all, less the
    // top bar and the title bar).
    if (const QScreen *screen = this->screen()) {
        const QRect room = screen->availableGeometry();
        resize(std::min(1280, room.width() - 32), std::min(800, room.height() - 56));
    } else {
        resize(1280, 800);
    }
    fitTimer_.setSingleShot(true);
    fitTimer_.setInterval(0);
    connect(&fitTimer_, &QTimer::timeout, this, &MainWindow::fitToWidth);
    uptime_.start();
    buildToolbar();
    buildCentral();
    buildMission();
    buildStatusBar();
    applyDesign(design_);
    connectController();
    connectVoice();
    refreshTheme();
    showPolicy();
    showPersona();
}

MainWindow::~MainWindow() = default;

void MainWindow::buildToolbar() {
    QToolBar *toolbar = toolbar_ = addToolBar(tr("Main"));
    toolbar->setObjectName(u"mainToolbar"_s);
    toolbar->setMovable(false);
    toolbar->setFloatable(false);
    toolbar->setIconSize(QSize(18, 18));
    toolbar->setContextMenuPolicy(Qt::PreventContextMenu);

    providerLabel_ = new QLabel(this);
    providerLabel_->setObjectName(u"pillValue"_s);
    toolbar->addWidget(makePill(tr("Provider"), providerLabel_));

    modelCombo_ = new QComboBox(this);
    modelCombo_->setObjectName(u"modelCombo"_s);
    modelCombo_->setEditable(true);
    modelCombo_->setInsertPolicy(QComboBox::NoInsert);
    modelCombo_->setMinimumContentsLength(18);
    modelCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    modelCombo_->setToolTip(tr("Model used for replies (type to filter)"));
    modelCombo_->lineEdit()->setPlaceholderText(tr("model"));
    modelCombo_->completer()->setFilterMode(Qt::MatchContains);
    modelCombo_->completer()->setCompletionMode(QCompleter::PopupCompletion);
    connect(modelCombo_, &QComboBox::textActivated, controller_, &AppController::setCurrentModel);
    toolbar->addWidget(makePill(tr("Model"), modelCombo_));

    // Mission Control's top bar: whether the core is online, how long Nexa has run, the slots taken.
    onlineChip_ = new QLabel(this);
    onlineChip_->setObjectName(u"onlineChip"_s);
    missionBar_.append(toolbar->insertWidget(toolbar->actions().isEmpty() ? nullptr : toolbar->actions().first(), onlineChip_));

    auto *refresh = new QAction(tr("Reload the model list"), this);
    connect(refresh, &QAction::triggered, controller_, &AppController::refreshModels);
    refreshAction_ = toolbar->addWidget(makeIconButton(NexaIcons::Kind::Refresh, u"iconButton"_s, refresh));

    auto *newChat = new QAction(tr("New chat"), this);
    newChat->setShortcut(QKeySequence::New);
    connect(newChat, &QAction::triggered, controller_, &AppController::newConversation);
    toolbar->addWidget(makeIconButton(NexaIcons::Kind::NewChat, u"iconButton"_s, newChat));

    sessionHistory_ = new SessionHistoryDrawer(controller_->sessions(), this);
    addDockWidget(Qt::LeftDockWidgetArea, sessionHistory_);
    resizeDocks({sessionHistory_}, {280}, Qt::Horizontal);
    sessionHistory_->hide();
    QAction *showHistory = sessionHistory_->toggleViewAction();
    showHistory->setText(tr("Chat history"));
    showHistory->setToolTip(tr("Searchable multi-chat session history · Ctrl+H"));
    showHistory->setShortcut(QKeySequence(u"Ctrl+H"_s));
    historyAction_ = toolbar->addWidget(makeIconButton(NexaIcons::Kind::History, u"iconButton"_s, showHistory));

    auto *quickAssistAct = new QAction(tr("Quick Assist"), this);
    quickAssistAct->setToolTip(tr("Quick Assist on selected/clipboard text · Ctrl+Shift+A"));
    quickAssistAct->setShortcut(QKeySequence(u"Ctrl+Shift+A"_s));
    connect(quickAssistAct, &QAction::triggered, this, &MainWindow::quickAssistRequested);
    toolbar->addWidget(makeIconButton(NexaIcons::Kind::Sparkle, u"iconButton"_s, quickAssistAct));

    actionLog_ = new ActionLogDock(auditPath_, this);
    addDockWidget(Qt::RightDockWidgetArea, actionLog_);
    resizeDocks({actionLog_}, {340}, Qt::Horizontal);
    QAction *showActions = actionLog_->toggleViewAction();
    showActions->setText(tr("Actions panel"));
    showActions->setShortcut(QKeySequence(u"Ctrl+L"_s));
    chatBar_.append(toolbar->addWidget(makeIconButton(NexaIcons::Kind::Actions, u"iconButton"_s, showActions)));

    // The phone beside the chat while one is connected; the button brings it back by hand.
    phonePanel_ = new PhonePanel(status_.phone, this);
    addDockWidget(Qt::RightDockWidgetArea, phonePanel_);
    phonePanel_->hide();
    QAction *showPhonePanel = phonePanel_->toggleViewAction();
    showPhonePanel->setText(tr("Phone panel"));
    showPhonePanel->setToolTip(tr("The phone's screen, live, while one is connected · Ctrl+P"));
    showPhonePanel->setShortcut(QKeySequence(u"Ctrl+P"_s));
    phonePanelAction_ = toolbar->addWidget(makeIconButton(NexaIcons::Kind::Phone, u"iconButton"_s, showPhonePanel));

    auto *spacer = new QWidget(this);
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    toolbar->addWidget(spacer);

    uptimeLabel_ = new QLabel(this);
    uptimeLabel_->setObjectName(u"metaPill"_s);
    missionBar_.append(uptimeAction_ = toolbar->addWidget(uptimeLabel_));
    slotsLabel_ = new QLabel(this);
    slotsLabel_->setObjectName(u"metaPill"_s);
    missionBar_.append(slotsAction_ = toolbar->addWidget(slotsLabel_));
    clock_.setInterval(1000);
    connect(&clock_, &QTimer::timeout, this, &MainWindow::refreshMissionBar);
    connect(&clock_, &QTimer::timeout, this, &MainWindow::sampleProcesses);

    personaButton_ = new QToolButton(this);
    personaButton_->setObjectName(u"pillButton"_s);
    personaButton_->setCursor(Qt::PointingHandCursor);
    personaButton_->setPopupMode(QToolButton::InstantPopup);
    auto *personaMenu = new QMenu(personaButton_);
    for (const PersonaSpec &spec : Personas::all()) {
        QAction *act = personaMenu->addAction(u"%1 — %2"_s.arg(spec.name, spec.summary));
        connect(act, &QAction::triggered, this, [this, id = spec.id, name = spec.name, summary = spec.summary] {
            controller_->setPersona(id);
            chatView_->addNotice(tr("Persona set to %1 — %2.").arg(name, summary));
        });
    }
    personaMenu->addSeparator();
    personaMenu->addAction(tr("Customise in Settings…"), this, [this] { openSettings(tr("General")); });
    personaButton_->setMenu(personaMenu);
    toolbar->addWidget(personaButton_);

    policyButton_ = new QToolButton(this);
    policyButton_->setObjectName(u"pillButton"_s);
    policyButton_->setToolTip(tr("When Nexa asks before acting. Click to change it (Settings → Policy)."));
    policyButton_->setCursor(Qt::PointingHandCursor);
    connect(policyButton_, &QToolButton::clicked, this, [this] { openSettings(tr("Policy")); });
    toolbar->addWidget(policyButton_);

    liveButton_ = new QToolButton(this);
    liveButton_->setObjectName(u"pillButton"_s);
    liveButton_->setCheckable(true);
    liveButton_->setText(tr("Live"));
    liveButton_->setToolTip(tr("Nexa Live: real-time screen & voice co-pilot (Ctrl+Space)"));
    liveButton_->setCursor(Qt::PointingHandCursor);
    connect(liveButton_, &QToolButton::clicked, this, [this] {
        const QSignalBlocker blocker(liveButton_);
        liveButton_->setChecked(controller_->isLiveModeActive());
        emit liveModeRequested();
    });
    toolbar->addWidget(liveButton_);

    auto *stopAll = stopAllButton_ = new QPushButton(tr("Stop all · Ctrl+Alt+Esc"), this);
    stopAll->setObjectName(u"stopAll"_s);
    stopAll->setToolTip(tr("Stop the reply, every tool and every child process (also Ctrl+Shift+Esc)"));
    stopAll->setCursor(Qt::PointingHandCursor);
    connect(stopAll, &QPushButton::clicked, controller_, &AppController::panic);
    toolbar->addWidget(stopAll);

    themeAction_ = new QAction(tr("Next theme in this category"), this);
    connect(themeAction_, &QAction::triggered, this, &MainWindow::toggleTheme);
    toolbar->addWidget(makeIconButton(NexaIcons::Kind::Palette, u"iconButton"_s, themeAction_));
    themedActions_.pop_back();  // its tooltip names the theme on and the next; refreshTheme() sets both

    auto *settings = new QAction(tr("Settings"), this);
    settings->setShortcut(QKeySequence(u"Ctrl+,"_s));
    connect(settings, &QAction::triggered, this, [this] { openSettings(); });
    toolbar->addWidget(makeIconButton(NexaIcons::Kind::Gear, u"iconButton"_s, settings));
}

void MainWindow::buildCentral() {
    // The pieces; applyDesign() arranges them as the design says.
    // The core, with the state's name beside it — never colour alone.
    header_ = new QWidget(this);
    header_->setObjectName(u"stateHeader"_s);
    headerLayout_ = new QBoxLayout(QBoxLayout::LeftToRight, header_);
    headerLayout_->setContentsMargins(24, 12, 24, 12);
    headerLayout_->setSpacing(18);
    presence_ = new NexaCoreWidget(header_);
    presence_->setDiameter(88);
    presence_->setShowNodes(true);
    headerLayout_->addWidget(presence_);
    titles_ = new QWidget(header_);
    auto *titles = new QVBoxLayout(titles_);
    titles->setContentsMargins(0, 0, 0, 0);
    titles->setSpacing(2);
    stateTitle_ = new QLabel(titles_);
    stateTitle_->setObjectName(u"stateTitle"_s);
    stateHint_ = new QLabel(titles_);
    stateHint_->setObjectName(u"stateHint"_s);
    stateHint_->setWordWrap(true);
    titles->addStretch();
    titles->addWidget(stateTitle_);
    titles->addWidget(stateHint_);
    titles->addStretch();
    headerLayout_->addWidget(titles_, 1);
    headerLayout_->addStretch(0);   // stacked in a column, the words stay under the core

    chatView_ = new ChatView(this);

    hardcoreBanner_ = new QLabel(this);
    hardcoreBanner_->setObjectName(u"hardcoreBanner"_s);
    hardcoreBanner_->setWordWrap(true);
    hardcoreBanner_->hide();

#ifndef Q_OS_WIN
    helperAccessBar_ = new QFrame(this);
    helperAccessBar_->setObjectName(u"helperAccessBar"_s);
    auto *accessRow = new QHBoxLayout(helperAccessBar_);
    accessRow->setContentsMargins(20, 8, 20, 8);
    accessRow->setSpacing(12);
    helperAccessText_ = new QLabel(
        tr("Give Nexa administrator access for this login: root commands and typing for you."), helperAccessBar_);
    helperAccessText_->setObjectName(u"helperAccessText"_s);
    helperAccessText_->setWordWrap(true);
    helperAllowButton_ = new QPushButton(tr("Allow…"), helperAccessBar_);
    helperAllowButton_->setObjectName(u"helperAllowButton"_s);
    helperAllowButton_->setCursor(Qt::PointingHandCursor);
    connect(helperAllowButton_, &QPushButton::clicked, this, &MainWindow::requestHelperAccess);
    helperNotNowButton_ = new QPushButton(tr("Not now"), helperAccessBar_);
    helperNotNowButton_->setObjectName(u"helperNotNowButton"_s);
    helperNotNowButton_->setCursor(Qt::PointingHandCursor);
    connect(helperNotNowButton_, &QPushButton::clicked, this, [this] {
        helperOfferDismissed_ = true;
        helperOfferVisible_ = false;
        updateHelperAccessBar();
    });
    accessRow->addWidget(helperAccessText_, 1);
    accessRow->addWidget(helperAllowButton_);
    accessRow->addWidget(helperNotNowButton_);
    helperAccessBar_->hide();
#endif

    QWidget *bar = inputBar_ = new QWidget(this);
    bar->setObjectName(u"inputBar"_s);
    auto *inputColumn = new QVBoxLayout(bar);
    inputColumn->setContentsMargins(20, 12, 20, 14);
    inputColumn->setSpacing(8);
    // The files attached to the request being typed, one chip each, above the box; hidden without any.
    attachmentStrip_ = new QWidget(bar);
    attachmentStrip_->setObjectName(u"attachmentStrip"_s);
    attachmentChips_ = new QHBoxLayout(attachmentStrip_);
    attachmentChips_->setContentsMargins(0, 0, 0, 0);
    attachmentChips_->setSpacing(6);
    attachmentChips_->addStretch(1);
    attachmentStrip_->hide();
    inputColumn->addWidget(attachmentStrip_);
    auto *inputRow = new QHBoxLayout;
    inputRow->setContentsMargins(0, 0, 0, 0);
    inputRow->setSpacing(10);
    inputColumn->addLayout(inputRow);
    attachments_ = new AttachmentLoader(AttachmentLoader::defaultKeepDir(), this);
    setAcceptDrops(true);
    input_ = new QPlainTextEdit(bar);
    input_->setObjectName(u"input"_s);
    input_->setPlaceholderText(tr("Type a request…  (Enter to send, Shift+Enter for a new line)"));
    input_->setTabChangesFocus(true);
    input_->setFixedHeight(kInputHeight);
    input_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    input_->installEventFilter(this);
    inputRow->addWidget(input_, 1);

    // Attach: files given with the request — pictures, text, documents — as to any agent. A drop on the window or a
    // paste of files or of a picture does the same.
    auto *attach = new QAction(tr("Attach files"), this);
    attach->setObjectName(u"attachAction"_s);
    attach->setToolTip(tr("Attach files to the request: pictures, text, documents. You can also drop them here or "
                          "paste them · Ctrl+O"));
    attach->setShortcut(QKeySequence(u"Ctrl+O"_s));
    connect(attach, &QAction::triggered, this, &MainWindow::chooseFiles);
    inputRow->addWidget(makeIconButton(NexaIcons::Kind::Attach, u"inputButton"_s, attach));

    // Share screen: a switch, off at every start. On, the model may take screenshots to see what
    // you see; off, it works through commands and tools and never looks.
    shareScreenAction_ = new QAction(tr("Share screen"), this);
    shareScreenAction_->setCheckable(true);
    shareScreenAction_->setToolTip(tr("Share your screen with Nexa: while this is on, the model may take screenshots "
                                      "to see what you see. Off, it works through commands and tools without looking "
                                      "· Ctrl+Shift+S"));
    shareScreenAction_->setShortcut(QKeySequence(u"Ctrl+Shift+S"_s));
    connect(shareScreenAction_, &QAction::toggled, this, [this](bool on) {
        if (controller_->isScreenShared() == on) return;
        controller_->setScreenShared(on);
        chatView_->addNotice(on ? tr("Screen shared — Nexa may look at it while this is on.")
                                : tr("Screen sharing stopped — Nexa works without looking at the screen."));
    });
    inputRow->addWidget(makeIconButton(NexaIcons::Kind::Pc, u"inputButton"_s, shareScreenAction_));

    // Share camera: off at every start. On, the model may capture single on-demand frames via camera_snapshot;
    // off, camera_snapshot is withheld and the camera stays closed.
    shareCameraAction_ = new QAction(tr("Share camera"), this);
    shareCameraAction_->setObjectName(u"shareCameraSwitch"_s);
    shareCameraAction_->setCheckable(true);
    shareCameraAction_->setToolTip(tr("Share your camera with Nexa: while this is on, the model may take single "
                                      "on-demand snapshots when a request needs visual context. Off, the camera stays "
                                      "closed · Ctrl+Shift+C"));
    shareCameraAction_->setShortcut(QKeySequence(u"Ctrl+Shift+C"_s));
    connect(shareCameraAction_, &QAction::toggled, this, [this](bool on) {
        if (controller_->isCameraShared() == on) return;
        controller_->setCameraShared(on);
        chatView_->addNotice(on ? tr("Camera shared — Nexa may take single on-demand camera snapshots while this is on.")
                                : tr("Camera sharing stopped — camera_snapshot is withheld."));
    });
    inputRow->addWidget(makeIconButton(NexaIcons::Kind::Camera, u"inputButton"_s, shareCameraAction_));

    // Hardcore: a switch, off at every start. On, every task started locks this laptop's own keyboard and mouse while
    // it runs, so nothing typed or clicked here gets in its way; the screen stays on.
    hardcoreAction_ = new QAction(tr("Hardcore"), this);
    hardcoreAction_->setObjectName(u"hardcoreSwitch"_s);
    hardcoreAction_->setCheckable(true);
    hardcoreAction_->setToolTip(tr("Hardcore mode: while a task you start runs, your keyboard and mouse are locked until "
                                   "it is done, and the screen stays on · Ctrl+Shift+H"));
    hardcoreAction_->setShortcut(QKeySequence(u"Ctrl+Shift+H"_s));
    hardcoreAction_->setEnabled(controller_->hardcore() != nullptr);
    connect(hardcoreAction_, &QAction::toggled, this, [this](bool on) { setHardcore(on); });
    inputRow->addWidget(makeIconButton(NexaIcons::Kind::Lock, u"inputButton"_s, hardcoreAction_));

    auto *seePhone = new QAction(tr("See phone"), this);
    seePhone->setToolTip(tr("Take a screenshot of the phone and ask about it (the text in the box is the question) · "
                            "Ctrl+Shift+P"));
    seePhone->setShortcut(QKeySequence(u"Ctrl+Shift+P"_s));
    connect(seePhone, &QAction::triggered, this, [this] { controller_->askAboutPhone(input_->toPlainText()); });
    inputRow->addWidget(makeIconButton(NexaIcons::Kind::Phone, u"inputButton"_s, seePhone));

    sendButton_ = new QPushButton(tr("Send"), bar);
    sendButton_->setObjectName(u"send"_s);
    sendButton_->setMinimumWidth(84);
    sendButton_->setFixedHeight(kInputHeight);
    sendButton_->setCursor(Qt::PointingHandCursor);
    connect(sendButton_, &QPushButton::clicked, this, &MainWindow::sendOrStop);
    inputRow->addWidget(sendButton_);

    if (VoicePipeline *voice = controller_->voice()) {
        micButton_ = new MicButton(voice, bar);
        inputRow->addWidget(micButton_);
        auto *talk = new QAction(this);
        talk->setShortcut(QKeySequence(u"Ctrl+M"_s));
        connect(talk, &QAction::triggered, voice, &VoicePipeline::toggleListening);
        addAction(talk);
    }

    auto *stop = new QAction(this);
    stop->setShortcut(QKeySequence(Qt::Key_Escape));
    connect(stop, &QAction::triggered, controller_, &AppController::cancel);
    addAction(stop);

    // Panic: stop the reply, every tool and every child process. GNOME may keep Ctrl+Alt+Esc
    // for itself, so Ctrl+Shift+Esc works too.
    auto *panic = new QAction(this);
    panic->setShortcuts({QKeySequence(u"Ctrl+Alt+Esc"_s), QKeySequence(u"Ctrl+Shift+Esc"_s)});
    panic->setShortcutContext(Qt::ApplicationShortcut);
    connect(panic, &QAction::triggered, controller_, &AppController::panic);
    addAction(panic);

    input_->setFocus();
}

// Where everything goes, for the design on: the header beside the chat or stacked above it, the
// chat full width or a centred column, the Actions panel on a side or along the bottom or kept
// out of sight, the parts as cards. The pieces are built once; only their arrangement changes.
void MainWindow::applyDesign(const DesignSpec &design) {
    design_ = design;
    for (NexaCoreWidget *core : {presence_, statusCore_, coreCard_ ? coreCard_->core() : nullptr}) {
        if (core) core->setShape(design.shape);
    }
    if (micButton_) micButton_->setShape(design.shape);
    rebuildCentral();
    showCoreMode(controller_->coreMode());
}

void MainWindow::rebuildCentral() {
    const WindowLayout layout = design_.layout;
    missionColumns_ = missionColumnsFor(width());
    // A piece the new arrangement leaves out (Console has no header) must not go down with the
    // old central widget: every piece is taken back first, and placed again below.
    for (QWidget *piece : std::initializer_list<QWidget *>{header_, chatView_, inputBar_, rail_, coreCard_, centreStack_,
                                                           stream_, hardcoreBanner_, helperAccessBar_}) {
        if (piece && piece->parentWidget() != this) piece->setParent(this);
    }
    const bool mission = layout == WindowLayout::MissionControl;
    for (QWidget *piece : std::initializer_list<QWidget *>{rail_, coreCard_, centreStack_, stream_}) piece->setVisible(false);
    for (QWidget *piece : std::initializer_list<QWidget *>{header_, chatView_}) piece->setVisible(!mission);
    inputBar_->setVisible(true);
    auto *central = new BackdropWidget(this);     // the ground, wearing the theme's backdrop
    auto *column = new QVBoxLayout(central);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);

    // The header: beside the chat, or stacked and centred; its size by layout.
    const bool stacked = layout == WindowLayout::Focus || layout == WindowLayout::Orb || layout == WindowLayout::Sidebar;
    headerLayout_->setDirection(stacked ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    headerLayout_->setAlignment(presence_, stacked ? Qt::AlignHCenter : Qt::AlignVCenter);
    headerLayout_->setStretchFactor(titles_, stacked ? 0 : 1);
    titles_->setSizePolicy(QSizePolicy::Preferred, stacked ? QSizePolicy::Maximum : QSizePolicy::Preferred);
    headerLayout_->setContentsMargins(stacked ? QMargins(24, 24, 24, 12) : QMargins(24, 12, 24, 12));
    stateTitle_->setAlignment(stacked ? Qt::AlignHCenter : Qt::AlignLeft);
    stateHint_->setAlignment(stacked ? Qt::AlignHCenter : Qt::AlignLeft);
    stateTitle_->setObjectName(layout == WindowLayout::Orb ? u"orbTitle"_s : u"stateTitle"_s);
    repolish(stateTitle_);
    int diameter = 88;
    switch (layout) {
    case WindowLayout::Focus: diameter = 160; break;
    case WindowLayout::Orb: diameter = 240; break;
    case WindowLayout::Sidebar: diameter = 140; break;
    case WindowLayout::Dashboard: diameter = 96; break;
    case WindowLayout::Bottom: diameter = 72; break;
    default: break;
    }
    presence_->setDiameter(diameter);
    header_->setVisible(layout != WindowLayout::Console && layout != WindowLayout::MissionControl);
    header_->setMaximumWidth(layout == WindowLayout::Sidebar ? 300 : QWIDGETSIZE_MAX);
    header_->setMinimumWidth(layout == WindowLayout::Sidebar ? 240 : 0);
    header_->setProperty("tile", layout == WindowLayout::Dashboard);
    repolish(header_);

    // Centred layouts keep the conversation to a readable column.
    const int maxWidth = layout == WindowLayout::Focus ? 820 : layout == WindowLayout::Orb ? 760 : QWIDGETSIZE_MAX;
    chatView_->setMaximumWidth(maxWidth);
    inputBar_->setMaximumWidth(maxWidth);
    chatView_->setProperty("tile", layout == WindowLayout::Dashboard);
    repolish(chatView_);
    input_->setPlaceholderText(layout == WindowLayout::Console ? tr("› type a request  (Enter to send)")
                               : maxWidth < 900                ? tr("Type a request…")
                                                               : tr("Type a request…  (Enter to send, Shift+Enter for a new line)"));

    const auto centred = [](QWidget *widget) {
        auto *row = new QHBoxLayout;
        row->setContentsMargins(0, 0, 0, 0);
        row->addStretch();
        row->addWidget(widget, 1);
        row->addStretch();
        return row;
    };
    const auto tile = [central](QWidget *widget) {
        auto *frame = new ChromeFrame(central);     // a card, in the theme's chrome
        frame->setObjectName(u"tile"_s);
        auto *inside = new QVBoxLayout(frame);
        inside->setContentsMargins(6, 6, 6, 6);
        inside->addWidget(widget);
        return frame;
    };

    column->addWidget(hardcoreBanner_);     // every design: what hardcore mode holds is never out of sight
    if (helperAccessBar_) column->addWidget(helperAccessBar_);

    switch (layout) {
    case WindowLayout::Studio:
    case WindowLayout::Bottom:
        column->addWidget(header_);
        column->addWidget(chatView_, 1);
        column->addWidget(inputBar_);
        break;
    case WindowLayout::MissionControl: {
        // The agents | the core card, the board (or a task) and the input | the live activity.
        // As many columns as the width holds: below kThreeColumns the agents go (each board row names its agent),
        // below kTwoColumns the live activity too (a question then opens as a dialog). The side columns take their
        // share of the width, never a fixed minimum, so the window can always be made narrower.
        auto *row = new QHBoxLayout;
        row->setContentsMargins(12, 12, 12, 0);
        row->setSpacing(12);
        for (QWidget *side : std::initializer_list<QWidget *>{rail_, stream_}) {
            side->setMinimumWidth(0);
            side->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        }
        rail_->setMaximumWidth(320);
        stream_->setMaximumWidth(400);
        auto *middle = new QVBoxLayout;
        middle->setContentsMargins(0, 0, 0, 0);
        middle->setSpacing(12);
        middle->addWidget(coreCard_);
        middle->addWidget(centreStack_, 1);
        if (missionColumns_ >= 3) row->addWidget(rail_, 4);
        row->addLayout(middle, 9);
        if (missionColumns_ >= 2) row->addWidget(stream_, 5);
        column->addLayout(row, 1);
        column->addWidget(inputBar_);
        coreCard_->show();
        centreStack_->show();
        rail_->setVisible(missionColumns_ >= 3);
        stream_->setVisible(missionColumns_ >= 2);
        break;
    }
    case WindowLayout::Focus:
    case WindowLayout::Orb:
        column->addWidget(header_);
        column->addLayout(centred(chatView_), 1);
        column->addLayout(centred(inputBar_));
        break;
    case WindowLayout::Console:
        column->addWidget(chatView_, 1);
        column->addWidget(inputBar_);
        break;
    case WindowLayout::Sidebar: {
        auto *row = new QHBoxLayout;
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(0);
        row->addWidget(header_);
        auto *right = new QVBoxLayout;
        right->setContentsMargins(0, 0, 0, 0);
        right->setSpacing(0);
        right->addWidget(chatView_, 1);
        right->addWidget(inputBar_);
        row->addLayout(right, 1);
        column->addLayout(row, 1);
        break;
    }
    case WindowLayout::Dashboard:
        column->setContentsMargins(12, 12, 12, 12);
        column->setSpacing(12);
        column->addWidget(tile(header_));
        column->addWidget(tile(chatView_), 1);
        column->addWidget(tile(inputBar_));
        break;
    }
    // The pieces have moved into the new central widget; the old one, empty now, goes with it.
    setCentralWidget(central);
    showHardcore();
    updateHelperAccessBar();

    // The Actions panel: on a side, along the bottom, or out of sight until asked (Ctrl+L).
    const bool historyWasOpen = sessionHistory_ && !sessionHistory_->isHidden();
    const Qt::DockWidgetArea area = (layout == WindowLayout::Console || layout == WindowLayout::Bottom)
                                        ? Qt::BottomDockWidgetArea
                                        : layout == WindowLayout::Sidebar ? Qt::LeftDockWidgetArea : Qt::RightDockWidgetArea;
    removeDockWidget(actionLog_);
    addDockWidget(area, actionLog_);
    // Mission Control has its own live activity: the Actions panel stays out of the way there.
    const bool shown = !(layout == WindowLayout::Focus || layout == WindowLayout::Orb || mission);
    actionLog_->setVisible(shown);
    if (area == Qt::BottomDockWidgetArea) {
        resizeDocks({actionLog_}, {180}, Qt::Vertical);
    } else {
        resizeDocks({actionLog_}, {340}, Qt::Horizontal);
    }

    // Session History drawer: preserved cleanly across all 8 window designs on the left dock area.
    if (sessionHistory_) {
        removeDockWidget(sessionHistory_);
        addDockWidget(Qt::LeftDockWidgetArea, sessionHistory_);
        if (shown && area == Qt::LeftDockWidgetArea) {
            splitDockWidget(sessionHistory_, actionLog_, Qt::Vertical);
        }
        sessionHistory_->setVisible(historyWasOpen);
        if (historyWasOpen) resizeDocks({sessionHistory_}, {280}, Qt::Horizontal);
    }

    // The Phone panel: on the right, outside the Actions panel when that is there too; in view
    // while a phone is connected.
    removeDockWidget(phonePanel_);
    addDockWidget(Qt::RightDockWidgetArea, phonePanel_);
    if (shown && area == Qt::RightDockWidgetArea) splitDockWidget(actionLog_, phonePanel_, Qt::Horizontal);
    showPhonePanel(phonePanel_->isConnected());

    // Console: the state lives in the status line.
    statusCore_->setVisible(layout == WindowLayout::Console);
    statusState_->setVisible(layout == WindowLayout::Console);

    for (QAction *action : missionBar_) action->setVisible(mission);
    // The control room's top bar is full: the shortcut stays in the tooltip.
    stopAllButton_->setText(mission || compactBar_ ? tr("Stop all") : tr("Stop all · Ctrl+Alt+Esc"));
    modelCombo_->setMinimumContentsLength(mission ? 12 : 18);
    for (QAction *action : chatBar_) action->setVisible(!mission);
    fitTimer_.start();      // the pills that fit, for this design
    if (mission) {
        clock_.start();
        centreStack_->setCurrentWidget(board_);
    } else {
        clock_.stop();
    }
    refreshMissionBar();
}

void MainWindow::buildStatusBar() {
    statusBar()->setSizeGripEnabled(false);
    // Console keeps the core and the state's name here; the other designs hide them.
    statusCore_ = new NexaCoreWidget(this);
    statusCore_->setDiameter(20);
    statusCore_->setShowNodes(false);
    statusCore_->hide();
    statusBar()->addWidget(statusCore_);
    statusState_ = new QLabel(this);
    statusState_->setObjectName(u"statusState"_s);
    statusState_->hide();
    statusBar()->addWidget(statusState_);
    statusLabel_ = new QLabel(this);
    statusLabel_->setObjectName(u"statusMessage"_s);
    statusLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    // It takes what the permanent labels leave and elides (see eventFilter), never widening the window.
    statusLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    statusLabel_->installEventFilter(this);
    statusBar()->addWidget(statusLabel_, 1);
    // Shown with the microphone's trouble: steps the input volume down until nothing clips.
    lowerMicButton_ = new QToolButton(this);
    lowerMicButton_->setObjectName(u"lowerMicrophone"_s);
    lowerMicButton_->setText(tr("Lower it"));
    lowerMicButton_->setToolTip(tr("Lower the microphone's input volume until its sound is no longer clipped"));
    lowerMicButton_->hide();
    connect(lowerMicButton_, &QToolButton::clicked, this, [this] {
        lowerMicButton_->hide();
        controller_->lowerMicrophone();
    });
    statusBar()->addWidget(lowerMicButton_);
    // Shown when a program (agy, opencode, Codex) answers that it is not signed in: opens Settings → Providers,
    // where its Sign in button is.
    signInButton_ = new QToolButton(this);
    signInButton_->setObjectName(u"signInRequired"_s);
    signInButton_->setText(tr("Sign in…"));
    signInButton_->setToolTip(tr("Open Settings → Providers, where the provider can be signed in"));
    signInButton_->hide();
    connect(signInButton_, &QToolButton::clicked, this, [this] {
        signInButton_->hide();
        openSettings(tr("Providers"));
    });
    statusBar()->addWidget(signInButton_);

    accountButton_ = new QToolButton(this);
    accountButton_->setObjectName(u"accountRequired"_s);
    accountButton_->setText(tr("Account…"));
    accountButton_->setToolTip(tr("Open Settings → Account to sign in or activate a Pro/Team licence"));
    accountButton_->hide();
    connect(accountButton_, &QToolButton::clicked, this, [this] {
        accountButton_->hide();
        openSettings(tr("Account"));
    });
    statusBar()->addWidget(accountButton_);

    appLabel_ = new QLabel(this);
    statusBar()->addPermanentWidget(appLabel_);
    showAppContext(controller_->appContextName(), controller_->appContextHint());

    screenLabel_ = new QLabel(this);
    statusBar()->addPermanentWidget(screenLabel_);
    showScreenSharing(controller_->isScreenShared());

    cameraLabel_ = new QLabel(this);
    statusBar()->addPermanentWidget(cameraLabel_);
    showCameraSharing(controller_->isCameraShared());

    modelsLabel_ = new QToolButton(this);
    modelsLabel_->setObjectName(u"modelsHint"_s);
    modelsLabel_->setAutoRaise(true);
    modelsLabel_->setCursor(Qt::PointingHandCursor);
    connect(modelsLabel_, &QToolButton::clicked, this, [this] { openSettings(tr("Voice")); });
    statusBar()->addPermanentWidget(modelsLabel_);
    showSpeechModels();
    if (status_.assets) {
        connect(status_.assets, &AssetDownloader::started, this, &MainWindow::showSpeechModels);
        connect(status_.assets, &AssetDownloader::cancelled, this, &MainWindow::showSpeechModels);
        connect(status_.assets, &AssetDownloader::progress, this, [this](const QString &id, qint64 received, qint64 total) {
            if (!modelsLabel_) return;
            modelsLabel_->show();
            const int pct = total > 0 ? int(std::clamp<qint64>((received * 100) / total, 0, 100)) : 0;
            modelsLabel_->setText(tr("Speech models: %1 %2%").arg(id).arg(pct));
        });
        connect(status_.assets, &AssetDownloader::assetInstalled, this, &MainWindow::showSpeechModels);
        connect(status_.assets, &AssetDownloader::finished, this, [this] {
            showSpeechModels();
            showStatus(tr("Speech models ready."), false);
        });
        connect(status_.assets, &AssetDownloader::failed, this, [this](const QString &id, const Error &error) {
            showSpeechModels();
            showStatus(tr("Speech model download failed (%1): %2").arg(id, error.message), true);
        });
    }

    if (status_.browser) {
        // Where the browser tools work; installing Playwright or adding the extension changes it.
        browserLabel_ = new QLabel(this);
        statusBar()->addPermanentWidget(browserLabel_);
        showBrowser();
        connect(status_.browser, &BrowserService::stateChanged, this, &MainWindow::showBrowser);
    }

    helperLabel_ = new QToolButton(this);
    helperLabel_->setObjectName(u"helperStatus"_s);
    helperLabel_->setAutoRaise(true);
#ifndef Q_OS_WIN
    connect(helperLabel_, &QToolButton::clicked, this, &MainWindow::requestHelperAccess);
#endif
    statusBar()->addPermanentWidget(helperLabel_);
    showHelper();
    // Installing or authorising the helper changes this while Nexa runs.
    if (status_.helper) {
        connect(status_.helper, &HelperClient::readyChanged, this, &MainWindow::showHelper);
        connect(status_.helper, &HelperClient::authorizationChanged, this, [this](bool authorized) {
            if (authorized) {
                helperOfferVisible_ = false;
                helperOfferRefused_ = false;
                updateHelperAccessBar();
            }
            showHelper();
        });
    }

    if (controller_->voice()) {
        sttLabel_ = new QLabel(this);
        ttsLabel_ = new QLabel(this);
        statusBar()->addPermanentWidget(sttLabel_);
        statusBar()->addPermanentWidget(ttsLabel_);
        showVoiceEngines();
    }

    if (status_.phone) {
        // Which phone the android_* tools reach; it changes as phones come and go.
        phoneLabel_ = new QLabel(this);
        statusBar()->addPermanentWidget(phoneLabel_);
        showPhone(status_.phone->currentDescription());
        connect(status_.phone, &AndroidDevice::deviceChanged, this, &MainWindow::showPhone);
    }
    if (status_.remote) {
        remoteLabel_ = new QLabel(this);
        statusBar()->addPermanentWidget(remoteLabel_);
        showRemote();
        connect(status_.remote, &RemoteServer::runningChanged, this, &MainWindow::showRemote);
        connect(status_.remote, &RemoteServer::clientsChanged, this, &MainWindow::showRemote);
    }

    planButton_ = new QToolButton(this);
    planButton_->setObjectName(u"planPill"_s);
    planButton_->setCursor(Qt::PointingHandCursor);
    connect(planButton_, &QToolButton::clicked, this, [this] { openSettings(tr("Account")); });
    statusBar()->addPermanentWidget(planButton_);
    if (status_.account) {
        connect(status_.account, &AccountManager::entitlementChanged, this, &MainWindow::showPlan);
        connect(status_.account, &AccountManager::featuresChanged, this, &MainWindow::showPlan);
        connect(status_.account, &AccountManager::statusChanged, this, &MainWindow::showPlan);
        connect(status_.account, &AccountManager::seatRevoked, this, [this] {
            if (status_.account) showAccountRequired(status_.account->status());
        });
        connect(status_.account, &AccountManager::seatLimitReached, this, [this](int) {
            if (status_.account) showAccountRequired(status_.account->status());
        });
    }
    if (status_.updater) {
        connect(status_.updater, &UpdateChecker::updateAvailable, this,
                [this](const QString &version, const QString &, const QString &, const QString &) {
                    pendingUpdateVersion_ = version;
                    showPlan();
                });
        connect(status_.updater, &UpdateChecker::upToDate, this, [this] {
            pendingUpdateVersion_.clear();
            showPlan();
        });
    }
    showPlan();
}

int MainWindow::missionColumnsFor(int width) {
    constexpr int kThreeColumns = 1110;     // agents 220+, centre 560+, activity 290+, margins
    constexpr int kTwoColumns = 810;
    return width >= kThreeColumns ? 3 : width >= kTwoColumns ? 2 : 1;
}

void MainWindow::resizeEvent(QResizeEvent *event) {
    QMainWindow::resizeEvent(event);
    fitTimer_.start();
}

void MainWindow::fitToWidth() {
    const int columns = missionColumnsFor(width());
    if (inMission() && columns != missionColumns_) {
        const int before = missionColumns_;
        rebuildCentral();
        // The activity went: the questions it held open as dialogs.
        if (columns == 1 && before > 1) {
            for (const Approval &approval : controller_->mission()->approvals()) askApproval(approval.task, approval.actionId);
        }
    }
    fitToolbar();
    fitStatusBar();
    // The hint in the box: the long one only where it fits on one line.
    const QString longHint = tr("Type a request…  (Enter to send, Shift+Enter for a new line)");
    if (input_->placeholderText() != tr("› type a request  (Enter to send)")) {
        input_->setPlaceholderText(input_->fontMetrics().horizontalAdvance(longHint) + 40 < input_->width()
                                       ? longHint
                                       : tr("Type a request…"));
    }
}

void MainWindow::fitToolbar() {
    if (!toolbar_ || !uptimeAction_) return;
    const bool mission = inMission();
    const QList<QLabel *> captions = toolbar_->findChildren<QLabel *>(u"pillLabel"_s);
    const auto setCompact = [this, mission](bool compact) {
        compactBar_ = compact;
        refreshAction_->setVisible(!compact);
        phonePanelAction_->setVisible(!compact);
        modelCombo_->setMinimumContentsLength(compact ? 10 : mission ? 12 : 18);
        refreshMissionBar();
        showPolicy();
        showPersona();
        stopAllButton_->setText(mission || compact ? tr("Stop all") : tr("Stop all · Ctrl+Alt+Esc"));
    };
    uptimeAction_->setVisible(mission);
    slotsAction_->setVisible(mission);
    for (QLabel *caption : captions) caption->show();
    setCompact(false);
    const auto fits = [this] {
        toolbar_->layout()->invalidate();
        return toolbar_->sizeHint().width() <= width();
    };
    // Least needed first: how long Nexa has run, the slots (the agents rail says them too), "Provider" and "Model"
    // before the values, then short words and no reload button (Settings → Providers has it) — never Stop all,
    // the policy or Settings.
    if (mission && !fits()) uptimeAction_->setVisible(false);
    if (mission && !fits()) slotsAction_->setVisible(false);
    if (!fits()) {
        for (QLabel *caption : captions) caption->hide();
    }
    if (!fits()) setCompact(true);
}

void MainWindow::fitStatusBar() {
    // Least needed first; the message keeps at least a third of the bar.
    const QList<QWidget *> optional{remoteLabel_, phoneLabel_, browserLabel_, cameraLabel_, screenLabel_, helperLabel_};
    for (QWidget *label : optional) {
        if (label) label->show();
    }
    const auto used = [this] {
        int total = 0;
        for (QWidget *label : std::initializer_list<QWidget *>{appLabel_, screenLabel_, cameraLabel_, browserLabel_,
                                                               helperLabel_, sttLabel_, ttsLabel_, phoneLabel_,
                                                               remoteLabel_}) {
            if (label && label->isVisibleTo(statusBar())) total += label->sizeHint().width() + 10;
        }
        return total;
    };
    for (QWidget *label : optional) {
        if (used() <= width() * 2 / 3) break;
        if (label) label->hide();
    }
}

QWidget *MainWindow::makePill(const QString &label, QWidget *value) {
    auto *pill = new QFrame(this);
    pill->setObjectName(u"pill"_s);
    auto *layout = new QHBoxLayout(pill);
    layout->setContentsMargins(10, 5, 10, 5);
    layout->setSpacing(6);
    auto *caption = new QLabel(label, pill);
    caption->setObjectName(u"pillLabel"_s);
    layout->addWidget(caption);
    layout->addWidget(value);
    return pill;
}

QToolButton *MainWindow::makeIconButton(NexaIcons::Kind kind, const QString &objectName, QAction *action) {
    if (action->toolTip() == action->text() && !action->shortcut().isEmpty()) {
        action->setToolTip(u"%1 · %2"_s.arg(action->text(), action->shortcut().toString(QKeySequence::NativeText)));
    }
    auto *button = new QToolButton(this);
    button->setObjectName(objectName);
    button->setDefaultAction(action);
    button->setToolButtonStyle(Qt::ToolButtonIconOnly);
    button->setCursor(Qt::PointingHandCursor);
    button->setIconSize(objectName == u"inputButton"_s ? QSize(22, 22) : QSize(18, 18));
    themedActions_.push_back({action, kind});
    return button;
}

void MainWindow::connectController() {
    if (HardcoreMode *hardcore = controller_->hardcore()) {
        connect(hardcore, &HardcoreMode::stateChanged, this, [this, hardcore](HardcoreMode::State state) {
            showHardcore();
            if (state == HardcoreMode::State::Locked) {
                chatView_->addNotice(tr("Keyboard and mouse locked: %1.").arg(hardcore->devices().join(u", "_s)));
            } else if (state == HardcoreMode::State::Failed) {
                chatView_->addError(tr("Hardcore mode could not lock the keyboard and mouse, so the task runs "
                                       "unlocked: %1").arg(hardcore->reason()));
            }
        });
        connect(hardcore, &HardcoreMode::switchChanged, this, &MainWindow::showHardcore);
        connect(hardcore, &HardcoreMode::countdownTick, this, &MainWindow::showHardcore);
        connect(hardcore, &HardcoreMode::unlocked, this, [this](const QString &why) {
            chatView_->addNotice(tr("Your keyboard and mouse are back: %1").arg(why));
        });
    }
    connect(controller_, &AppController::providerChanged, this, [this](const QString &name) {
        providerLabel_->setText(name.isEmpty() ? tr("none") : name);
        if (signInButton_) signInButton_->hide();   // the providers were built again: it is asked again if still not signed in
        if (accountButton_) accountButton_->hide();
    });
    connect(controller_, &AppController::modelsChanged, this, &MainWindow::showModels);
    // An empty list while a program lists its models reads as broken; say what is happening instead.
    connect(controller_, &AppController::modelsLoading, this, [this](bool loading) {
        modelCombo_->lineEdit()->setPlaceholderText(loading ? tr("loading models…") : tr("model"));
    });
    connect(controller_, &AppController::statusChanged, this, &MainWindow::showStatus);
    connect(controller_, &AppController::microphoneOverloaded, this, &MainWindow::showMicrophoneTrouble);
    // Queued: the prompt is modal and must not run inside a network callback.
    connect(controller_, &AppController::apiKeyRequired, this, &MainWindow::promptForApiKey, Qt::QueuedConnection);
    connect(controller_, &AppController::signInRequired, this, &MainWindow::showSignInRequired);
    connect(controller_, &AppController::accountRequired, this, &MainWindow::showAccountRequired);

    connect(controller_, &AppController::userMessageAccepted, this,
            [this](const QString &text, const QString &source, const QString &attachments) {
                chatView_->addUserMessage(text, source, attachments);
                input_->clear();
            });
    connect(controller_, &AppController::replyStarted, this, [this] { chatView_->beginAssistantMessage(); });
    connect(controller_, &AppController::replyRoute, chatView_, &ChatView::setReplyRoute);
    connect(controller_, &AppController::replyVia, chatView_, &ChatView::setReplyVia);
    connect(controller_, &AppController::replyDelta, chatView_, &ChatView::appendAssistantDelta);
    connect(controller_, &AppController::replyNotice, chatView_, &ChatView::addNotice);
    connect(controller_, &AppController::replyAction, chatView_, &ChatView::addAction);
    connect(controller_, &AppController::replyFinished, this, [this](FinishReason reason, bool empty) {
        chatView_->endAssistantMessage();
        if (reason == FinishReason::Cancelled) {
            chatView_->addNotice(tr("Stopped."));
        } else if (reason == FinishReason::Length) {
            chatView_->addNotice(tr("The reply was cut off (token limit)."));
        } else if (reason == FinishReason::ContentFilter) {
            chatView_->addNotice(tr("The provider filtered this reply."));
        } else if (empty) {
            chatView_->addNotice(tr("(empty reply)"));
        }
    });
    connect(controller_, &AppController::replyFailed, this, [this](const QString &message) {
        chatView_->endAssistantMessage();
        chatView_->addError(message);
    });
    connect(controller_, &AppController::panicked, this, [this] { chatView_->addNotice(tr("Stopped everything.")); });
    connect(controller_, &AppController::replyingChanged, this, [this] { refreshSendButton(); });
    connect(input_, &QPlainTextEdit::textChanged, this, [this] { refreshSendButton(); });
    // A task's question (the confirm-risky policy's): asked without blocking, so the other tasks stay in reach.
    connect(controller_->mission(), &MissionControl::approvalRequested, this, &MainWindow::askApproval);
    connect(controller_, &AppController::conversationCleared, chatView_, &ChatView::clearTranscript);
    connect(controller_, &AppController::sessionRestored, this, &MainWindow::restoreSessionTranscript);
    connect(controller_, &AppController::sessionListRequested, this, [this] {
        if (sessionHistory_) sessionHistory_->focusSearch();
    });
    connect(controller_, &AppController::quickAssistRequested, this, &MainWindow::quickAssistRequested);
    if (sessionHistory_) {
        connect(sessionHistory_, &SessionHistoryDrawer::newChatRequested, controller_, &AppController::newConversation);
        connect(sessionHistory_, &SessionHistoryDrawer::sessionActivated, this, [this](const QString &id) {
            const Result<ChatSession> res = controller_->switchSession(id);
            if (!res) showStatus(res.error().message, true);
        });
        connect(sessionHistory_, &SessionHistoryDrawer::pinRequested, this, [this](const QString &id, bool pinned) {
            const Result<ChatSession> res = controller_->pinSession(id, pinned);
            if (!res) showStatus(res.error().message, true);
        });
        connect(sessionHistory_, &SessionHistoryDrawer::renameRequested, this,
                [this](const QString &id, const QString &title) {
                    const Result<ChatSession> res = controller_->renameSession(id, title);
                    if (!res) showStatus(res.error().message, true);
                });
        connect(sessionHistory_, &SessionHistoryDrawer::deleteRequested, this, [this](const QString &id) {
            const Result<void> res = controller_->deleteSession(id);
            if (!res) showStatus(res.error().message, true);
        });
    }
    connect(controller_, &AppController::coreModeChanged, this, &MainWindow::showCoreMode);
    connect(controller_, &AppController::litNodesChanged, this, [this](unsigned nodes) {
        presence_->setLitNodes(nodes);
        coreCard_->core()->setLitNodes(nodes);
    });
    connect(controller_, &AppController::lastHeardChanged, coreCard_, &CoreCard::setLastHeard);
    connect(controller_, &AppController::screenSharingChanged, this, &MainWindow::showScreenSharing);
    connect(controller_, &AppController::cameraSharingChanged, this, &MainWindow::showCameraSharing);
    connect(controller_, &AppController::personaChanged, this, [this](const QString &) { showPersona(); });
    connect(controller_, &AppController::appContextChanged, this, &MainWindow::showAppContext);
    connect(phonePanel_, &PhonePanel::phoneChanged, this, &MainWindow::showPhonePanel);
    connect(controller_, &AppController::themeChanged, this,
            [this](const QString &theme) { applyPack(NexaThemes::resolve(theme)); });
    connect(controller_, &AppController::configChanged, this, [this](const Config &updated) {
        showPolicy();
        showPersona();
        if (status_.phone) showPhone(status_.phone->currentDescription());
        // A new design: the pieces move, and the sheet is cut to its corners and type.
        const DesignSpec design = NexaDesigns::resolve(updated.ui.design);
        if (design.id != design_.id) {
            applyDesign(design);
            NexaTheme::apply(qApp, pack_.tokens, pack_.style, design_, pack_.chrome);
            refreshTheme();
            emit visualChanged();
        }
    });

    connect(executor_, &ToolExecutor::actionStarted, this,
            [this](quint64 id, const QString &tool, const QJsonObject &arguments, const QString &source) {
                currentTool_ = tool;
                actionLog_->actionStarted(id, tool, arguments, source);
                const CoreMode mode = controller_->coreMode();
                if (mode == CoreMode::Acting || mode == CoreMode::FastPath) stateHint_->setText(hintFor(mode));
            });
    connect(executor_, &ToolExecutor::actionFinished, actionLog_, &ActionLogDock::actionFinished);
    controller_->setConfirmer([this](const ConfirmRequest &request, std::function<void(bool)> answer) {
        confirm(request.question, std::move(answer));
    });
}

void MainWindow::connectVoice() {
    VoicePipeline *voice = controller_->voice();
    if (!voice) return;
    connect(voice, &VoicePipeline::levelChanged, this, [this](double level) {
        presence_->setLevel(level);
        coreCard_->core()->setLevel(level);
        coreCard_->pushLevel(level);
        rail_->pushVoiceLevel(int(level * 100));
        showMicLine(level);
    });
    connect(voice, &VoicePipeline::stateChanged, this, &MainWindow::showVoiceCard);
    connect(voice, &VoicePipeline::notice, this, &MainWindow::showStatus);
    connect(voice, &VoicePipeline::settingsChanged, this, [this] {
        showVoiceEngines();
        showVoiceCard();
        showMicLine(0);
        showCoreMode(controller_->coreMode());
    });

    if (!shortcuts_) return;
    // Hold the granted hotkey to talk from any window; a tap listens until the speaker pauses.
    connect(shortcuts_, &GlobalShortcuts::pressed, this, [this, voice](const QString &id) {
        if (id == kTalkShortcut) {
            voice->startListening(true);
        } else if (id == kPanicShortcut) {
            controller_->panic();
        }
    });
    connect(shortcuts_, &GlobalShortcuts::released, this, [voice](const QString &id) {
        if (id == kTalkShortcut) voice->releaseHold();
    });
    connect(shortcuts_, &GlobalShortcuts::registered, this, &MainWindow::showHotkeys);
}

void MainWindow::closeEvent(QCloseEvent *event) {
    if (closeToTray_ && closeToTray_()) {
        event->ignore();
        hide();
        return;
    }
    QMainWindow::closeEvent(event);
}

void MainWindow::showCoreMode(CoreMode mode) {
    presence_->setMode(mode);
    if (coreCard_) {
        coreCard_->core()->setMode(mode);
        coreCard_->setState(titleFor(mode), hintFor(mode));
    }
    if (onlineChip_) refreshMissionBar();
    if (micButton_) micButton_->setMode(mode);
    if (statusCore_) statusCore_->setMode(mode);
    stateTitle_->setText(titleFor(mode));
    stateTitle_->setStyleSheet(u"color: %1;"_s.arg(presence_->colorFor(mode).name()));
    stateHint_->setText(hintFor(mode));
    if (statusState_) {
        statusState_->setText(titleFor(mode));
        statusState_->setStyleSheet(u"color: %1;"_s.arg(presence_->colorFor(mode).name()));
        statusState_->setToolTip(hintFor(mode));
    }
}

QString MainWindow::titleFor(CoreMode mode) const {
    switch (mode) {
    case CoreMode::Idle: return tr("Ready");
    case CoreMode::WakeWord: return tr("Wake word on");
    default: return coreModeName(mode);
    }
}

QString MainWindow::hintFor(CoreMode mode) const {
    const VoicePipeline *voice = controller_->voice();
    const bool canListen = voice && voice->canListen();
    switch (mode) {
    case CoreMode::Idle:
        if (voice && voice->microphoneIsSilent()) {
            return voice->microphoneTrouble().section(u". "_s, 0, 0) + u'.';
        }
        if (!appHint_.isEmpty()) return appHint_ + (controller_->isScreenShared() ? tr(" Your screen is shared.") : QString());
        return (canListen ? tr("Type a request, or hold Talk and speak.") : tr("Type a request."))
               + (controller_->isScreenShared() ? tr(" Your screen is shared.") : QString());
    case CoreMode::WakeWord:
        // An overloaded or silent microphone hears nothing as speech: say that instead of inviting the name.
        if (const QString trouble = voice ? voice->microphoneTrouble() : QString(); !trouble.isEmpty()) {
            return trouble.section(u". "_s, 0, 0) + u'.';
        }
        return tr("Say “Hey %1” and your request, type one, or hold Talk.").arg(controller_->config().voice.wakeName);
    case CoreMode::Listening:
        if (const QString trouble = voice ? voice->microphoneTrouble() : QString(); !trouble.isEmpty()) {
            return trouble.section(u". "_s, 0, 0) + u'.';
        }
        if (controller_->config().voice.conversation) {
            return tr("Listening to you — no name needed. Say “that's all” to end the conversation.");
        }
        return tr("Speak now. Let go of Talk, or pause, to send.");
    case CoreMode::Transcribing:
        return voice ? tr("Recognising what you said with %1…").arg(voice->recognizerName())
                     : tr("Recognising what you said…");
    case CoreMode::Thinking:
        return tr("%1 is writing a reply…").arg(controller_->currentModel());
    case CoreMode::Acting:
        return currentTool_.isEmpty() ? tr("Running a tool…") : tr("Running %1…").arg(currentTool_);
    case CoreMode::Speaking:
        return tr("Reading the reply aloud. Press Talk or Esc to cut it.");
    case CoreMode::FastPath:
        return currentTool_.isEmpty() ? tr("Done directly, without the model.")
                                      : tr("%1, directly — no model.").arg(currentTool_);
    case CoreMode::Offline:
        return controller_->offlineReason().isEmpty() ? tr("The provider cannot be reached.")
                                                      : controller_->offlineReason();
    }
    return {};
}

void MainWindow::setLiveModeActive(bool active) {
    if (!liveButton_) return;
    const QSignalBlocker blocker(liveButton_);
    liveButton_->setChecked(active);
    liveButton_->setText(active ? tr("Live · On") : tr("Live"));
}

void MainWindow::showHotkeys() {
    if (liveButton_ && shortcuts_) {
        const QString liveKey = shortcuts_->trigger(u"live_mode"_s);
        liveButton_->setToolTip(liveKey.isEmpty()
                                    ? tr("Nexa Live: real-time screen & voice co-pilot (Ctrl+Space)")
                                    : tr("Nexa Live: real-time screen & voice co-pilot (%1)").arg(liveKey));
    }
    if (!micButton_) return;
    const QString talk = shortcuts_->trigger(kTalkShortcut);
    if (talk.isEmpty()) {
        // Registered with the desktop, but no key assigned to it yet.
        micButton_->setToolTip(tr("Click to speak a request (it ends when you pause), or hold to talk.\n"
                                  "In this window: Ctrl+M. For a key that works anywhere, assign one to "
                                  "Nexa Assistant in Settings → Keyboard."));
        showStatus(tr("To talk to Nexa from any window, assign a key to it in Settings → Keyboard."), false);
        return;
    }
    micButton_->setToolTip(tr("Click to speak a request (it ends when you pause), or hold to talk.\n"
                              "From any window: hold %1. In this window: Ctrl+M.")
                               .arg(talk));
    showStatus(tr("Hold %1 anywhere to talk to Nexa.").arg(talk), false);
}

void MainWindow::confirm(const QString &question, std::function<void(bool)> answer) {
    // Non-blocking: the action waits for the answer without a nested event loop.
    auto *box = new QMessageBox(QMessageBox::Question, tr("Allow this action?"), question,
                                QMessageBox::Yes | QMessageBox::No, this);
    box->setDefaultButton(QMessageBox::No);
    box->setAttribute(Qt::WA_DeleteOnClose);
    connect(box, &QMessageBox::finished, this, [answer = std::move(answer)](int result) {
        answer(result == QMessageBox::Yes);
    });
    box->open();
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event) {
    if (watched == statusLabel_ && event->type() == QEvent::Resize) {
        statusLabel_->setText(statusLabel_->fontMetrics().elidedText(statusMessage_, Qt::ElideRight,
                                                                     statusLabel_->width() - 4));
        return false;
    }
    if (watched == input_ && event->type() == QEvent::KeyPress) {
        const auto *key = static_cast<QKeyEvent *>(event);
        const bool enter = key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter;
        if (enter && !(key->modifiers() & Qt::ShiftModifier)) {
            submitInput();      // a new task, whatever else runs
            return true;
        }
        // Files or a picture pasted into the box are attached; words paste as usual.
        if (key->matches(QKeySequence::Paste) && attachFrom(QGuiApplication::clipboard()->mimeData())) return true;
    }
    // The box would paste a dropped file's path as words; the window takes the drop instead.
    if (watched == input_ && (event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove)) {
        auto *drag = static_cast<QDragMoveEvent *>(event);
        if (drag->mimeData()->hasUrls()) {
            drag->acceptProposedAction();
            return true;
        }
    }
    if (watched == input_ && event->type() == QEvent::Drop) {
        auto *drop = static_cast<QDropEvent *>(event);
        if (attachFrom(drop->mimeData())) {
            drop->acceptProposedAction();
            return true;
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::sendOrStop() {
    // Words or files in the box are a new task; with none, the button stops the reply in view.
    if (!input_->toPlainText().trimmed().isEmpty() || !pendingFiles_.isEmpty()) {
        submitInput();
    } else if (controller_->isReplying()) {
        controller_->cancel();
    }
}

void MainWindow::askApproval(quint64 task, quint64 actionId) {
    // The live activity holds the question, with Approve and Deny — unless the window is too narrow to show it.
    if (inMission() && missionColumns_ >= 2) return;
    if (findChild<QMessageBox *>(u"approval-%1"_s.arg(actionId))) return;     // asked already
    MissionControl *mission = controller_->mission();
    const QList<Approval> waiting = mission->approvals();
    const auto found = std::find_if(waiting.cbegin(), waiting.cend(), [actionId](const Approval &a) { return a.actionId == actionId; });
    if (found == waiting.cend()) return;
    const Task *asking = mission->task(task);
    auto *box = new QMessageBox(QMessageBox::Question, tr("%1 asks: allow this action?").arg(found->agentId),
                                (asking ? tr("Task: %1").arg(asking->title) + u"\n\n"_s : QString()) + found->question,
                                QMessageBox::Yes | QMessageBox::No, this);
    box->setDefaultButton(QMessageBox::No);
    box->setWindowModality(Qt::NonModal);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setObjectName(u"approval-%1"_s.arg(actionId));
    connect(box, &QMessageBox::finished, this, [mission, actionId](int result) {
        if (result == QMessageBox::Yes) {
            mission->approve(actionId);
        } else {
            mission->deny(actionId);
        }
    });
    // Answered elsewhere (the board, a stop): the question goes.
    connect(mission, &MissionControl::approvalSettled, box, [box, actionId](quint64, quint64 settled, bool) {
        if (settled != actionId) return;
        box->disconnect();
        box->close();
    });
    box->show();
}

void MainWindow::restoreSessionTranscript(const ChatSession &session) {
    if (!chatView_) return;
    chatView_->clearTranscript();
    for (const SessionTurn &turn : session.turns) {
        if (turn.role == u"user"_s) {
            chatView_->addUserMessage(turn.text, turn.source, turn.attachments);
        } else if (turn.role == u"assistant"_s) {
            chatView_->beginAssistantMessage();
            if (!turn.route.isEmpty()) chatView_->setReplyRoute(turn.route);
            if (!turn.via.isEmpty()) chatView_->setReplyVia(turn.via);
            for (const SessionStep &st : turn.steps) {
                chatView_->addAction(st.tool, st.ok, st.summary, st.elapsedMs);
            }
            if (!turn.text.isEmpty()) chatView_->appendAssistantDelta(turn.text);
            chatView_->endAssistantMessage();
        } else if (turn.role == u"error"_s) {
            chatView_->addError(turn.text);
        } else if (turn.role == u"notice"_s) {
            chatView_->addNotice(turn.text);
        }
    }
}

void MainWindow::toggleTheme() {
    // The next pack of the same category: Ocean becomes Abyss, Abyss Lagoon, and round again. Every pack is
    // dark, so there is no other scheme to switch to; the whole catalogue is in Settings → General.
    applyPack(NexaThemes::nextInCategory(pack_));
    controller_->setTheme(NexaThemes::settingFor(pack_));
}

void MainWindow::applyPack(const ThemePack &pack) {
    if (pack.id == pack_.id) return;
    pack_ = pack;
    NexaTheme::apply(qApp, pack_.tokens, pack_.style, design_, pack_.chrome);
    refreshTheme();
    emit visualChanged();
}

void MainWindow::refreshTheme() {
    const ThemeTokens &tokens = pack_.tokens;
    for (const auto &[action, kind] : themedActions_) action->setIcon(NexaIcons::icon(kind, tokens.text));
    themeAction_->setIcon(NexaIcons::icon(NexaIcons::Kind::Palette, tokens.text));
    const ThemePack next = NexaThemes::nextInCategory(pack_);
    themeAction_->setToolTip(next.id == pack_.id ? pack_.name
                                                 : tr("%1 · %2 — next: %3").arg(pack_.name, pack_.category, next.name));
    // The stylesheet has set the core's colours by now; the title takes the state's.
    showCoreMode(controller_->coreMode());
}

void MainWindow::openSettings(const QString &tab) {
    SettingsDialog dialog(controller_->config(), registry_, http_, status_, this);
    if (!tab.isEmpty()) dialog.showTab(tab);
    if (dialog.exec() == QDialog::Accepted) controller_->updateConfig(dialog.config());
}

void MainWindow::wear(const QString &palette, const QString &design) {
    if (!design.isEmpty()) applyDesign(NexaDesigns::resolve(design));
    const ThemePack pack = NexaThemes::resolve(palette.isEmpty() ? NexaThemes::settingFor(pack_) : palette);
    pack_ = pack;
    NexaTheme::apply(qApp, pack_.tokens, pack_.style, design_, pack_.chrome);
    refreshTheme();
    emit visualChanged();
}

void MainWindow::snapshotSettings(const QString &directory, std::function<void()> done) {
    auto *dialog = new SettingsDialog(controller_->config(), registry_, http_, status_, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->show();
    QTimer::singleShot(600, dialog, [dialog, directory, done = std::move(done)] {
        dialog->snapshotTabs(directory);
        dialog->close();
        if (done) done();
    });
}

void MainWindow::promptForApiKey(const QString &providerName) {
    if (promptingForKey_) return;
    promptingForKey_ = true;
    bool ok = false;
    const QString key = QInputDialog::getText(
        this, tr("API key"),
        tr("Enter the API key for %1.\nIt is stored in ~/.config/nexa/config.json, readable only by you.")
            .arg(providerName),
        QLineEdit::Password, {}, &ok);
    promptingForKey_ = false;
    if (ok && !key.trimmed().isEmpty()) {
        controller_->setApiKey(key);
    } else {
        showStatus(tr("No API key set — add one in Settings → Providers."), true);
    }
}

void MainWindow::showSignInRequired(const QString &providerName) {
    // Not an API key prompt: a program signs in through its own account. The chat has the sentence already (the
    // controller's note or the failed reply); the status bar gets the way to the button.
    showStatus(tr("%1 is not signed in — Settings → Providers → Sign in.").arg(providerName), true);
    signInButton_->show();
}

void MainWindow::showAccountRequired(const QString &message) {
    showStatus(message, true);
    if (accountButton_) accountButton_->show();
}

void MainWindow::showPlan() {
    if (!planButton_) return;
    QString label = tr("Free");
    QString tip = tr("Free plan — click to sign in, activate a Pro/Team licence, or configure local API.");
    if (status_.account) {
        const QString plan = status_.account->plan().trimmed().toLower();
        if (plan == u"team"_s) {
            label = tr("TEAM");
        } else if (plan == u"pro"_s) {
            label = tr("PRO");
        } else if (!plan.isEmpty() && plan != u"free"_s) {
            label = plan.toUpper();
        }
        tip = status_.account->status();
        const Entitlements ent = status_.account->verifiedFeatures();
        if (ent.nexaAi && status_.account->aiUsage().known) {
            tip += u"\n"_s + tr("Nexa AI: %1/%2 remaining this month")
                                 .arg(status_.account->aiUsage().remaining)
                                 .arg(status_.account->aiUsage().limit);
        }
    }
    if (!pendingUpdateVersion_.isEmpty()) {
        label += tr(" · Update v%1").arg(pendingUpdateVersion_);
        tip += u"\n"_s + tr("Signed update %1 is available (click to open Settings → Account).").arg(pendingUpdateVersion_);
    }
    planButton_->setText(label);
    planButton_->setToolTip(tip);
}

void MainWindow::showModels(const QStringList &models, const QString &current) {
    const QSignalBlocker blocker(modelCombo_);
    modelCombo_->clear();
    // Models known to take images wear an eye, so a screenshot can go to a fast one that sees.
    const QStringList seeing = controller_->imageModels();
    const QIcon eye = NexaIcons::icon(NexaIcons::Kind::Eye, palette().color(QPalette::Text), 16);
    for (const QString &model : models) {
        if (seeing.contains(model)) {
            modelCombo_->addItem(eye, model);
            modelCombo_->setItemData(modelCombo_->count() - 1, tr("Takes images"), Qt::ToolTipRole);
        } else {
            modelCombo_->addItem(model);
        }
    }
    const int index = modelCombo_->findText(current);
    if (index >= 0) {
        modelCombo_->setCurrentIndex(index);
    } else {
        modelCombo_->setEditText(current);
    }
}

void MainWindow::showStatus(const QString &message, bool isError) {
    statusMessage_ = message;
    statusLabel_->setText(statusLabel_->fontMetrics().elidedText(message, Qt::ElideRight, statusLabel_->width() - 4));
    statusLabel_->setToolTip(message);
    statusLabel_->setProperty("error", isError);
    repolish(statusLabel_);
}

void MainWindow::showMicrophoneTrouble(const QString &notice) {
    showStatus(notice, true);
    const VoicePipeline *voice = controller_->voice();
    const bool silent = voice && voice->microphoneIsSilent();
    lowerMicButton_->setVisible(!silent);
    hadMicTrouble_ = true;
    const CoreMode mode = controller_->coreMode();
    stateHint_->setText(hintFor(mode));
    if (coreCard_) coreCard_->setState(titleFor(mode), hintFor(mode));
    showMicLine(micLevel_);
}

void MainWindow::showPolicy() {
    const QString words = policyWords(controller_->config().policyMode);
    policyButton_->setText(compactBar_ ? words : tr("Policy: %1").arg(words));
}

void MainWindow::showPersona() {
    if (!personaButton_) return;
    const PersonaSpec &spec = Personas::resolve(controller_->personaId());
    personaButton_->setText(compactBar_ ? spec.name : tr("Persona: %1").arg(spec.name));
    personaButton_->setToolTip(tr("%1 — %2\nEvery persona keeps full system and Android tool control.")
                                   .arg(spec.name, spec.summary));
}

void MainWindow::showVoiceEngines() {
    const VoicePipeline *voice = controller_->voice();
    if (!voice || !sttLabel_) return;
    const QString provider = controller_->providerName();
    // Shortened to what fits a status bar; the whole chain is the tooltip.
    sttLabel_->setText(sttLabel_->fontMetrics().elidedText(
        tr("STT: %1").arg(voice->canListen() ? shortEngineNames(voice->recognizerName(), provider) : tr("off")),
        Qt::ElideRight, 300));
    sttLabel_->setToolTip(tr("Speech recognition, in the order tried (Settings → Voice): %1").arg(voice->recognizerName()));
    ttsLabel_->setText(tr("TTS: %1").arg(voice->canSpeak() ? shortEngineNames(voice->speechName(), provider)
                                                            : tr("off")));
    ttsLabel_->setToolTip(tr("The voice replies are read with, in the order tried (Settings → Voice): %1")
                              .arg(voice->speechName()));
}

void MainWindow::showSpeechModels() {
    const QString dataDir = status_.assets ? status_.assets->dataDir() : EngineLocator::defaultUserDataDir();
    const QList<engineassets::Asset> missing = engineassets::missing(dataDir);
    if (missing.isEmpty()) {
        modelsLabel_->hide();
        return;
    }
    modelsLabel_->show();
    if (status_.assets && status_.assets->isRunning()) {
        modelsLabel_->setText(tr("Speech models: downloading…"));
    } else {
        modelsLabel_->setText(tr("Speech models: %1 missing — Settings → Voice").arg(engineassets::sizeText(engineassets::totalBytes(missing))));
    }
    modelsLabel_->setToolTip(tr("Offline speech recognition, the wake name, your voice and Piper need models that download from Settings → Voice."));
}

void MainWindow::showHelper() {
#ifdef Q_OS_WIN
    helperLabel_->setText(tr("Admin: Windows UAC"));
    helperLabel_->setToolTip(tr("Administrator commands use Windows UAC; typing and clicking use Windows SendInput."));
    helperLabel_->setCursor(Qt::ArrowCursor);
    helperLabel_->setProperty("clickable", false);
    helperLabel_->setProperty("allowed", false);
    repolish(helperLabel_);
#else
    const bool installed = HelperClient::isInstalled();
    const bool authorized = installed && status_.helper && status_.helper->isKnownAuthorized();
    const bool clickable = installed && status_.helper != nullptr && !authorized && !helperAuthorizing_;
    if (!installed) {
        helperLabel_->setText(tr("Helper: not installed"));
    } else if (authorized) {
        helperLabel_->setText(tr("Helper: allowed for this login"));
    } else if (helperAuthorizing_) {
        helperLabel_->setText(tr("Helper: allowing…"));
    } else {
        helperLabel_->setText(tr("Helper: allow access…"));
    }
    helperLabel_->setCursor(clickable ? Qt::PointingHandCursor : Qt::ArrowCursor);
    helperLabel_->setProperty("clickable", clickable);
    helperLabel_->setProperty("allowed", authorized);
    repolish(helperLabel_);

    QStringList notes;
    if (authorized) {
        notes.append(tr("Administrator access is allowed for this login — nothing will ask again until you log out or "
                        "press Forget in Settings → Helper."));
    } else if (installed) {
        notes.append(tr("Click to give Nexa administrator access for this login (opens the system password prompt once)."));
    }
    if (status_.inputSummary) notes.append(status_.inputSummary());
    if (status_.inputNotes) notes.append(status_.inputNotes());
    if (!installed) notes.append(tr("Root commands and typing need it: %1").arg(HelperClient::installCommand()));
    helperLabel_->setToolTip(notes.join(u'\n'));
#endif
}

void MainWindow::offerHelperAccessIfNeeded() {
#ifndef Q_OS_WIN
    if (!status_.helper || !HelperClient::isInstalled()) return;
    const QPointer<MainWindow> self(this);
    status_.helper->isAuthorized([self](Result<bool> authorized) {
        if (!self || !authorized) return;
        if (authorized.value()) {
            self->helperOfferVisible_ = false;
            self->helperOfferRefused_ = false;
            self->updateHelperAccessBar();
            self->showHelper();
            return;
        }
        if (!self->helperOfferDismissed_ && self->controller_->config().helper.offerAccessAtStart) {
            self->helperOfferVisible_ = true;
            self->helperOfferRefused_ = false;
            self->updateHelperAccessBar();
        }
        self->showHelper();
    });
#endif
}

void MainWindow::requestHelperAccess() {
#ifndef Q_OS_WIN
    if (!status_.helper || !HelperClient::isInstalled() || status_.helper->isKnownAuthorized() || helperAuthorizing_) {
        return;
    }
    helperAuthorizing_ = true;
    updateHelperAccessBar();
    showHelper();
    const QPointer<MainWindow> self(this);
    status_.helper->authorize([self](Result<QString> version) {
        if (!self) return;
        self->helperAuthorizing_ = false;
        if (version) {
            self->helperOfferVisible_ = false;
            self->helperOfferRefused_ = false;
            self->updateHelperAccessBar();
            self->showHelper();
            self->showStatus(tr("Administrator access allowed for this login."), false);
            return;
        }
        self->helperOfferDismissed_ = false;
        self->helperOfferVisible_ = true;
        self->helperOfferRefused_ = true;
        self->updateHelperAccessBar();
        self->showHelper();
        if (version.error().code != ErrorCode::PermissionDenied) {
            self->showStatus(version.error().message, true);
        }
    });
#endif
}

void MainWindow::updateHelperAccessBar() {
#ifndef Q_OS_WIN
    if (!helperAccessBar_) return;
    if (helperAuthorizing_) {
        helperAccessText_->setText(tr("Waiting for the system password prompt…"));
    } else if (helperOfferRefused_) {
        helperAccessText_->setText(tr("Not allowed — try again"));
    } else {
        helperAccessText_->setText(
            tr("Give Nexa administrator access for this login: root commands and typing for you."));
    }
    helperAccessBar_->setProperty("refused", helperOfferRefused_ && !helperAuthorizing_);
    repolish(helperAccessBar_);
    helperAllowButton_->setEnabled(!helperAuthorizing_);
    helperAccessBar_->setVisible(helperOfferVisible_);
#endif
}

void MainWindow::showPhone(const QString &description) {
    if (!phoneLabel_) return;
    if (description.isEmpty()) {
        const bool remembered = !controller_->config().android.serial.isEmpty();
        phoneLabel_->setText(remembered ? tr("Phone: not connected") : tr("Phone: not paired"));
        phoneLabel_->setToolTip(tr("No phone is connected. Settings → Android shows how to connect one."));
        return;
    }
    phoneLabel_->setText(tr("Phone: %1").arg(description));
    phoneLabel_->setToolTip(tr("The phone Nexa's android_* tools act on."));
}

void MainWindow::showRemote() {
    if (!remoteLabel_) return;
    RemoteServer *remote = status_.remote;
    if (!remote->isRunning()) {
        remoteLabel_->setText(tr("Remote: off"));
        remoteLabel_->setToolTip(tr("Settings → Remote switches the web remote on, so a phone can talk to Nexa."));
        return;
    }
    const int clients = remote->clientCount();
    remoteLabel_->setText(clients == 0 ? tr("Remote: waiting") : tr("Remote: %n phone(s)", nullptr, clients));
    remoteLabel_->setToolTip(tr("The web remote is on: %1").arg(remote->lanUrl().isEmpty() ? remote->localUrl()
                                                                                             : remote->lanUrl()));
}

// The Phone panel comes with the phone and goes with it. Shown, it takes its width from the
// Actions panel when the two share the right side — sized once it is in view, or the split
// halves the Actions panel.
void MainWindow::showPhonePanel(bool connected) {
    phonePanel_->setVisible(connected);
    if (!connected) return;
    if (actionLog_->isVisible() && dockWidgetArea(actionLog_) == Qt::RightDockWidgetArea) {
        resizeDocks({actionLog_, phonePanel_}, {320, 280}, Qt::Horizontal);
    } else {
        resizeDocks({phonePanel_}, {280}, Qt::Horizontal);
    }
}

// Where the user is, as far as Nexa knows: the app it opened last for them.
void MainWindow::showAppContext(const QString &name, const QString &hint) {
    appHint_ = hint;
    appLabel_->setVisible(!name.isEmpty());
    appLabel_->setText(tr("In: %1").arg(name));
    appLabel_->setToolTip(hint.isEmpty() ? QString()
                                         : hint + u'\n' + tr("Opening another app, or closing this one, moves on."));
    showCoreMode(controller_->coreMode());
}

void MainWindow::showBrowser() {
    browserLabel_->setText(tr("Browser: %1").arg(status_.browser->summary()));
    browserLabel_->setToolTip(status_.browser->detail());
}

void MainWindow::showScreenSharing(bool shared) {
    {
        const QSignalBlocker blocker(shareScreenAction_);
        shareScreenAction_->setChecked(shared);
    }
    screenLabel_->setText(shared ? tr("Screen: shared") : tr("Screen: not shared"));
    screenLabel_->setToolTip(shared ? tr("Nexa may take screenshots to see what you see. Share screen (Ctrl+Shift+S) "
                                         "switches it off.")
                                    : tr("Nexa works through commands and tools without looking at your screen. Share "
                                         "screen (Ctrl+Shift+S) lets it look."));
    showCoreMode(controller_->coreMode());  // the hint beside the core says it too
}

void MainWindow::showCameraSharing(bool shared) {
    if (shareCameraAction_) {
        const QSignalBlocker blocker(shareCameraAction_);
        shareCameraAction_->setChecked(shared);
    }
    if (cameraLabel_) {
        cameraLabel_->setText(shared ? tr("Camera: shared") : tr("Camera: off"));
        cameraLabel_->setToolTip(shared ? tr("Nexa may capture single on-demand camera snapshots while this is on. "
                                             "Share camera (Ctrl+Shift+C) switches it off.")
                                        : tr("The camera stays closed and camera_snapshot is withheld. Share camera "
                                             "(Ctrl+Shift+C) lets Nexa capture single on-demand snapshots."));
    }
}

void MainWindow::buildMission() {
    MissionControl *mission = controller_->mission();
    tasks_ = new TaskListModel(mission, this);
    processStats_ = std::make_unique<ProcessStats>();

    rail_ = new AgentsRail(tasks_, this);
    coreCard_ = new CoreCard(this);
    board_ = new MissionBoard(tasks_, this);
    drawer_ = new TaskTranscriptDrawer(mission, this);
    // A question asked more of a task, with Hardcore on, locks the laptop as a new request would.
    connect(drawer_, &TaskTranscriptDrawer::followedUp, this, [this](quint64 id) {
        if (controller_->hardcore() && controller_->hardcore()->isSwitchOn()) controller_->mission()->setHardcore(id, true);
    });
    centreStack_ = new QStackedWidget(this);
    centreStack_->setObjectName(u"missionCentre"_s);
    centreStack_->addWidget(board_);
    centreStack_->addWidget(drawer_);
    stream_ = new ActivityStream(mission, this);
    for (QWidget *piece : std::initializer_list<QWidget *>{rail_, coreCard_, centreStack_, stream_}) piece->hide();

    connect(rail_, &AgentsRail::taskActivated, this, &MainWindow::openTask);
    connect(rail_, &AgentsRail::spawnRequested, this, &MainWindow::openAddTasks);
    connect(board_, &MissionBoard::taskActivated, this, &MainWindow::openTask);
    connect(board_, &MissionBoard::pauseRequested, mission, &MissionControl::pause);
    connect(board_, &MissionBoard::resumeRequested, mission, &MissionControl::resume);
    connect(board_, &MissionBoard::stopRequested, mission, &MissionControl::stop);
    connect(board_, &MissionBoard::removeRequested, mission, &MissionControl::remove);
    connect(board_, &MissionBoard::pauseAllRequested, mission, &MissionControl::pauseAll);
    connect(board_, &MissionBoard::addTasksRequested, this, &MainWindow::openAddTasks);
    connect(drawer_, &TaskTranscriptDrawer::backRequested, this, [this] { centreStack_->setCurrentWidget(board_); });
    connect(stream_, &ActivityStream::approved, mission, &MissionControl::approve);
    connect(stream_, &ActivityStream::denied, mission, &MissionControl::deny);
    connect(mission, &MissionControl::metricsChanged, this, &MainWindow::showMetrics);
    connect(mission, &MissionControl::countsChanged, this, &MainWindow::refreshMissionBar);

    // The other designs show the tasks at the top of the Actions panel.
    taskStrip_ = new TaskStrip(tasks_, this);
    actionLog_->setTop(taskStrip_);
    connect(taskStrip_, &TaskStrip::taskActivated, this, &MainWindow::openTask);

    // Keys of the board.
    const auto key = [this](const QString &sequence, std::function<void()> act) {
        auto *action = new QAction(this);
        action->setShortcut(QKeySequence(sequence));
        connect(action, &QAction::triggered, this, std::move(act));
        addAction(action);
    };
    key(u"Ctrl+T"_s, [this] { openAddTasks(); });
    key(u"Ctrl+Shift+Space"_s, [mission] { mission->pauseAll(); });
    key(u"Ctrl+Shift+Y"_s, [mission] {
        if (const QList<Approval> waiting = mission->approvals(); !waiting.isEmpty()) mission->approve(waiting.first().actionId);
    });
    key(u"Ctrl+Shift+N"_s, [mission] {
        if (const QList<Approval> waiting = mission->approvals(); !waiting.isEmpty()) mission->deny(waiting.first().actionId);
    });
    showVoiceCard();
    showMicLine(0);
}

void MainWindow::submitInput() {
    const QString text = input_->toPlainText();
    if (pendingFiles_.isEmpty()) {
        const quint64 id = controller_->submit(text);
        // In Mission Control a request typed here opens, so its answer is in view; the board is a click away.
        if (id != 0 && inMission()) openTask(id);
        return;
    }
    // The files are read on a worker (a document is converted first); the request is made once they are ready.
    const QList<Attachment> files = std::exchange(pendingFiles_, {});
    refreshAttachmentStrip();
    input_->clear();
    showStatus(tr("Reading %n file(s)…", nullptr, int(files.size())), false);
    attachments_->prepare(files, [this, text](QList<PreparedAttachment> prepared) {
        const quint64 id = controller_->submit(text, u"gui"_s, prepared);
        if (id != 0 && inMission()) openTask(id);
    });
}

void MainWindow::chooseFiles() {
    const QStringList paths = QFileDialog::getOpenFileNames(this, tr("Attach files"), QDir::homePath());
    if (!paths.isEmpty()) attachFiles(paths);
}

void MainWindow::attachFiles(const QStringList &paths) {
    QStringList refused;
    for (const QString &path : paths) {
        if (pendingFiles_.size() >= attachments::kMaxFiles) {
            refused.append(tr("At most %n files go with one request; %1 was left out.", nullptr, attachments::kMaxFiles)
                               .arg(QFileInfo(path).fileName()));
            break;
        }
        const Result<Attachment> file = attachments::describe(path);
        if (!file) {
            refused.append(file.error().message);
            continue;
        }
        const bool already = std::any_of(pendingFiles_.cbegin(), pendingFiles_.cend(),
                                         [&file](const Attachment &have) { return have.path == file.value().path; });
        if (!already) pendingFiles_.append(file.value());
    }
    refreshAttachmentStrip();
    if (!refused.isEmpty()) chatView_->addNotice(refused.join(u' '));
    input_->setFocus();
}

bool MainWindow::attachFrom(const QMimeData *data) {
    if (!data) return false;
    if (data->hasUrls()) {
        QStringList paths;
        for (const QUrl &url : data->urls()) {
            if (url.isLocalFile()) paths.append(url.toLocalFile());
        }
        if (paths.isEmpty()) return false;
        attachFiles(paths);
        return true;
    }
    // A picture (a screenshot copied, an image from a page): kept as a file of Nexa's own, then attached like one.
    if (data->hasImage() && !data->hasText()) {
        const Result<QString> kept = attachments_->keepPastedImage(qvariant_cast<QImage>(data->imageData()));
        if (!kept) {
            chatView_->addNotice(kept.error().message);
            return true;
        }
        attachFiles({kept.value()});
        return true;
    }
    return false;
}

void MainWindow::refreshAttachmentStrip() {
    while (attachmentChips_->count() > 1) {        // every chip; the stretch stays
        QLayoutItem *item = attachmentChips_->takeAt(0);
        delete item->widget();
        delete item;
    }
    for (int i = 0; i < pendingFiles_.size(); ++i) {
        const Attachment &file = pendingFiles_.at(i);
        auto *chip = new QToolButton(attachmentStrip_);
        chip->setObjectName(u"attachmentChip"_s);
        chip->setToolButtonStyle(Qt::ToolButtonTextOnly);
        chip->setCursor(Qt::PointingHandCursor);
        QString name = chip->fontMetrics().elidedText(file.name, Qt::ElideMiddle, 180);
        name.replace(u'&', u"&&"_s);
        chip->setText(u"%1 · %2  ✕"_s.arg(name, attachments::sizeInWords(file.size)));
        chip->setToolTip(tr("%1\nClick to take it off the request").arg(file.path));
        connect(chip, &QToolButton::clicked, this, [this, path = file.path] {
            pendingFiles_.removeIf([&path](const Attachment &have) { return have.path == path; });
            refreshAttachmentStrip();
        });
        attachmentChips_->insertWidget(i, chip);
    }
    attachmentStrip_->setVisible(!pendingFiles_.isEmpty());
    refreshSendButton();
}

void MainWindow::dragEnterEvent(QDragEnterEvent *event) {
    const QMimeData *data = event->mimeData();
    const bool files = data->hasUrls() && std::any_of(data->urls().cbegin(), data->urls().cend(),
                                                      [](const QUrl &url) { return url.isLocalFile(); });
    if (files || (data->hasImage() && !data->hasText())) event->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent *event) {
    if (attachFrom(event->mimeData())) event->acceptProposedAction();
}

void MainWindow::openTask(quint64 id) {
    if (!controller_->mission()->task(id)) return;
    if (inMission()) {
        drawer_->showTask(id);
        centreStack_->setCurrentWidget(drawer_);
        return;
    }
    // The other designs: the task in a window of its own, beside the conversation.
    auto *window = new QDialog(this);
    window->setAttribute(Qt::WA_DeleteOnClose);
    window->setWindowTitle(tr("Task — Nexa"));
    window->resize(720, 560);
    auto *column = new QVBoxLayout(window);
    column->setContentsMargins(0, 0, 0, 0);
    auto *transcript = new TaskTranscriptDrawer(controller_->mission(), window);
    column->addWidget(transcript);
    connect(transcript, &TaskTranscriptDrawer::backRequested, window, &QDialog::close);
    transcript->showTask(id);
    window->show();
}

void MainWindow::openAddTasks() {
    AddTasksDialog dialog(controller_->config(), this);
    if (!input_->toPlainText().trimmed().isEmpty()) dialog.setText(input_->toPlainText());
    if (HardcoreMode *hardcore = controller_->hardcore()) {
        QString why;
        const bool available = controller_->canUseHardcore(&why);
        dialog.setHardcore(hardcore->isSwitchOn(), available, controller_->hardcoreWaysOut(), why);
    } else {
        dialog.setHardcore(false, false, {}, tr("Hardcore mode needs the root helper."));
    }
    if (dialog.exec() != QDialog::Accepted) return;
    const QList<quint64> added =
        controller_->addTasks(dialog.lines(), dialog.model(), u"gui"_s, dialog.hardcore());
    if (!added.isEmpty() && dialog.lines().join(u'\n') == input_->toPlainText().trimmed()) input_->clear();
    if (inMission()) centreStack_->setCurrentWidget(board_);
    showStatus(tr("%n task(s) added to the board.", nullptr, int(added.size())), false);
}

void MainWindow::setHardcore(bool on, bool ask) {
    HardcoreMode *hardcore = controller_->hardcore();
    const auto untick = [this] {
        const QSignalBlocker blocker(hardcoreAction_);
        hardcoreAction_->setChecked(false);
    };
    if (!hardcore) {
        untick();
        return;
    }
    if (!on) {
        if (!hardcore->isSwitchOn()) return;
        hardcore->setSwitch(false);
        chatView_->addNotice(tr("Hardcore mode is off: tasks no longer lock the keyboard and mouse."));
        return;
    }
    if (hardcore->isSwitchOn()) return;
    if (QString why; !controller_->canUseHardcore(&why)) {
        untick();
        QMessageBox::warning(this, tr("Hardcore mode"), why);
        return;
    }
    if (ask) {
        QMessageBox box(QMessageBox::Warning, tr("Hardcore mode"), tr("Lock your keyboard and mouse while tasks run?"),
                        QMessageBox::NoButton, this);
        box.setInformativeText(
            tr("Every task you start while hardcore mode is on locks this laptop's keyboard and touchpad from a moment "
               "after it starts until it is done — its questions are answered by voice or from the phone. The screen "
               "stays on so you can watch. While it works, only Nexa Phone, the web remote or your own enrolled voice "
               "can end it early.\n\n%1\n\nNexa closing always gives them back.")
                .arg(controller_->hardcoreWaysOut()));
        QPushButton *lock = box.addButton(tr("Lock while tasks run"), QMessageBox::AcceptRole);
        QPushButton *cancel = box.addButton(QMessageBox::Cancel);
        box.setDefaultButton(cancel);
        box.exec();
        if (box.clickedButton() != lock) {
            untick();
            return;
        }
    }
    hardcore->setSwitch(true);
    chatView_->addNotice(tr("Hardcore mode is on: the next task locks your keyboard and mouse until it is done. %1")
                             .arg(controller_->hardcoreWaysOut()));
}

void MainWindow::showHardcore() {
    HardcoreMode *hardcore = controller_->hardcore();
    if (!hardcore) {
        hardcoreBanner_->hide();
        return;
    }
    {
        const QSignalBlocker blocker(hardcoreAction_);
        hardcoreAction_->setChecked(hardcore->isSwitchOn());
    }
    using State = HardcoreMode::State;
    const State state = hardcore->state();
    QString text = hardcore->banner();
    const bool holding = state == State::Counting || state == State::Locking || state == State::Locked;
    if (holding) text += u' ' + controller_->hardcoreWaysOut();
    hardcoreBanner_->setText(text);
    hardcoreBanner_->setProperty("level", holding ? u"locked"_s : state == State::Failed ? u"failed"_s : u"armed"_s);
    repolish(hardcoreBanner_);
    hardcoreBanner_->setVisible(!text.isEmpty());
}

void MainWindow::showMetrics() {
    MissionControl *mission = controller_->mission();
    const std::optional<quint64> newest = mission->newestRunning();
    if (!newest) return;     // the last numbers stay until another task works
    const TaskRunner::Metrics metrics = mission->metrics(*newest);
    coreCard_->tiles()->setLatency(metrics.firstTokenMs);
    coreCard_->tiles()->setTokensPerSecond(metrics.tokensPerSecond);
}

void MainWindow::showVoiceCard() {
    const VoicePipeline *voice = controller_->voice();
    if (!voice || !rail_) return;
    const QString name = controller_->config().voice.wakeName;
    const QString engines = voice->canListen() ? u"%1 · %2"_s.arg(voice->recognizerName(), voice->speechName()) : QString();
    switch (voice->state()) {
    case VoiceState::Listening: rail_->setVoice(tr("LISTENING"), tr("Listening to you…"), engines); return;
    case VoiceState::Transcribing: rail_->setVoice(tr("HEARING"), tr("Working out what you said…"), engines); return;
    case VoiceState::Speaking: rail_->setVoice(tr("SPEAKING"), tr("Reading the answer aloud."), engines); return;
    default: break;
    }
    if (voice->wakeWordActive()) {
        rail_->setVoice(tr("WAKE WORD ON"), tr("Listening for “Hey %1”").arg(name), engines);
    } else if (voice->canListen()) {
        rail_->setVoice(tr("READY"), tr("Hold Talk (or Ctrl+M) and speak."), engines);
    } else {
        rail_->setVoice(tr("OFF"), tr("No speech recognition: see Settings → Voice."), {});
    }
}

void MainWindow::showMicLine(double level) {
    const VoicePipeline *voice = controller_->voice();
    if (!voice) return;
    micLevel_ = level;
    const QString trouble = voice->microphoneTrouble();
    const bool hasTrouble = !trouble.isEmpty();
    if (hadMicTrouble_ && !hasTrouble) {
        hadMicTrouble_ = false;
        if (lowerMicButton_) lowerMicButton_->hide();
        const CoreMode mode = controller_->coreMode();
        stateHint_->setText(hintFor(mode));
        if (coreCard_) coreCard_->setState(titleFor(mode), hintFor(mode));
    }
    if (!coreCard_) return;
    if (hasTrouble) {
        coreCard_->setMicLine(tr("MIC · %1").arg(trouble.section(u'.', 0, 0)), true);
    } else if (level > 0) {
        const double db = 20.0 * std::log10(std::max(level, 0.001));
        coreCard_->setMicLine(tr("MIC OK · %1 dB").arg(int(std::lround(db))), false);
    } else {
        coreCard_->setMicLine(voice->wakeWordActive() ? tr("MIC OK · listening") : tr("MIC · closed"), false);
    }
}

void MainWindow::refreshMissionBar() {
    if (!onlineChip_) return;
    const bool offline = controller_->coreMode() == CoreMode::Offline;
    // Narrow, the chip is its dot (and the word when the core is offline, which must never go unsaid).
    onlineChip_->setText(compactBar_ ? (offline ? tr("● OFFLINE") : tr("●"))
                                     : (offline ? tr("● CORE OFFLINE") : tr("● CORE ONLINE")));
    onlineChip_->setProperty("offline", offline);
    repolish(onlineChip_);
    onlineChip_->setToolTip(offline ? controller_->offlineReason() : tr("The providers answer."));
    const qint64 seconds = uptime_.elapsed() / 1000;
    uptimeLabel_->setText(tr("UPTIME %1:%2:%3")
                              .arg(seconds / 3600, 2, 10, QChar(u'0'))
                              .arg((seconds % 3600) / 60, 2, 10, QChar(u'0'))
                              .arg(seconds % 60, 2, 10, QChar(u'0')));
    const MissionControl *mission = controller_->mission();
    slotsLabel_->setText(tr("SLOTS %1 / %2").arg(mission->running()).arg(mission->slotCount()));
}

void MainWindow::sampleProcesses() {
    // Every other tick of the clock: Nexa and the programs it runs, while the control room is in view.
    if (++processTick_ % 2 != 0) return;
    const ProcessStats::Sample sample = processStats_->sample();
    coreCard_->tiles()->setProcess(sample.cpuPercent, sample.residentBytes);
}

void MainWindow::refreshSendButton() {
    // Stop only while the reply in view runs and nothing new is typed or attached: a request is never blocked by another.
    const bool stop = controller_->isReplying() && input_->toPlainText().trimmed().isEmpty() && pendingFiles_.isEmpty();
    if (sendButton_->property("busy").toBool() == stop) return;
    sendButton_->setText(stop ? tr("Stop") : tr("Send"));
    sendButton_->setProperty("busy", stop);
    repolish(sendButton_);
}

} // namespace nexa
