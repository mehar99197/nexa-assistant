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
#include "app/CircuitTracesWidget.h"
#include "app/CoreCard.h"
#include "app/MetricsTiles.h"
#include "app/MiniOverlayWindow.h"
#include "app/MissionBoard.h"
#include "app/TaskListModel.h"
#include "app/TaskStrip.h"
#include "app/TaskTranscriptDrawer.h"
#include "app/WaveformWidget.h"
#include "app/WorldGlobeWidget.h"
#include "app/GlobalShortcuts.h"
#include "app/MicButton.h"
#include "app/PhonePanel.h"
#include "app/SettingsDialog.h"
#include "core/briefing/BriefingStore.h"
#include "core/config/CharacterCatalog.h"
#include "core/history/HistoryStore.h"
#include "core/memory/MemoryStore.h"
#include "core/memory/VisualMemoryStore.h"
#include "core/mission/MissionControl.h"
#include "core/notes/NotesStore.h"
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
#include <QButtonGroup>
#include <QCheckBox>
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
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHash>
#include <QIcon>
#include <QInputDialog>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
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

QString formatHotkeyLabel(const QString &raw) {
    const QString key = raw.trimmed();
    if (key.isEmpty() || key.compare(u"grave"_s, Qt::CaseInsensitive) == 0
        || key.compare(u"backtick"_s, Qt::CaseInsensitive) == 0
        || key.compare(u"quoteleft"_s, Qt::CaseInsensitive) == 0) {
        return u"`"_s;
    }
    return key;
}

bool matchesPushToTalkKey(const QKeyEvent *event, const QString &configured) {
    if (!event || event->modifiers() != Qt::NoModifier) return false;
    const QString label = formatHotkeyLabel(configured);
    if (label == u"`"_s) return event->key() == Qt::Key_QuoteLeft || event->text() == u"`"_s;
    if (label.compare(u"space"_s, Qt::CaseInsensitive) == 0) return event->key() == Qt::Key_Space;
    return label.size() == 1 && event->text().compare(label, Qt::CaseInsensitive) == 0;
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
    buildHud();
    buildStatusBar();
    applyDesign(design_);
    applyAvatarFromConfig();
    connectController();
    connectVoice();
    if (controller_->config().ui.autoShareScreen && !controller_->isScreenShared()) {
        controller_->setScreenShared(true);
    }
    if (controller_->config().ui.autoShareCamera && !controller_->isCameraShared()) {
        controller_->setCameraShared(true);
    }
    refreshTheme();
    showPolicy();
}

MainWindow::~MainWindow() {
    delete miniOverlay_;
}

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
    chatBar_.append(toolbar->addWidget(makeIconButton(NexaIcons::Kind::NewChat, u"iconButton"_s, newChat)));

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

    policyButton_ = new QToolButton(this);
    policyButton_->setObjectName(u"pillButton"_s);
    policyButton_->setToolTip(tr("When Nexa asks before acting. Click to change it (Settings → Policy)."));
    policyButton_->setCursor(Qt::PointingHandCursor);
    connect(policyButton_, &QToolButton::clicked, this, [this] { openSettings(tr("Policy")); });
    toolbar->addWidget(policyButton_);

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

    hardcoreBanner_ = new QFrame(this);
    hardcoreBanner_->setObjectName(u"hardcoreBanner"_s);
    auto *hbLayout = new QHBoxLayout(hardcoreBanner_);
    hbLayout->setContentsMargins(14, 8, 14, 8);
    hbLayout->setSpacing(10);
    hardcoreBannerLabel_ = new QLabel(hardcoreBanner_);
    hardcoreBannerLabel_->setWordWrap(true);
    hardcoreBannerLabel_->setStyleSheet(u"background: transparent; border: none;"_s);
    hbLayout->addWidget(hardcoreBannerLabel_, 1);
    hardcoreRepairBtn_ = new QPushButton(tr("Install / Repair Helper…"), hardcoreBanner_);
    hardcoreRepairBtn_->setObjectName(u"topChip"_s);
    hardcoreRepairBtn_->setCursor(Qt::PointingHandCursor);
    hardcoreRepairBtn_->hide();
    connect(hardcoreRepairBtn_, &QPushButton::clicked, this, [this] { repairHelper(true); });
    hbLayout->addWidget(hardcoreRepairBtn_);
    hardcoreOffBtn_ = new QPushButton(tr("Turn Off"), hardcoreBanner_);
    hardcoreOffBtn_->setObjectName(u"topChip"_s);
    hardcoreOffBtn_->setCursor(Qt::PointingHandCursor);
    hardcoreOffBtn_->hide();
    connect(hardcoreOffBtn_, &QPushButton::clicked, this, [this] { setHardcore(false, false); });
    hbLayout->addWidget(hardcoreOffBtn_);
    hardcoreBanner_->hide();

    QWidget *bar = inputBar_ = new QWidget(this);
    bar->setObjectName(u"inputBar"_s);
    auto *inputColumn = new QVBoxLayout(bar);
    inputColumn->setContentsMargins(10, 8, 10, 10);
    inputColumn->setSpacing(6);
    // The files attached to the request being typed, one chip each, above the box; hidden without any.
    attachmentStrip_ = new QWidget(bar);
    attachmentStrip_->setObjectName(u"attachmentStrip"_s);
    attachmentChips_ = new QHBoxLayout(attachmentStrip_);
    attachmentChips_->setContentsMargins(0, 0, 0, 0);
    attachmentChips_->setSpacing(6);
    attachmentChips_->addStretch(1);
    attachmentStrip_->hide();
    inputColumn->addWidget(attachmentStrip_);
    attachments_ = new AttachmentLoader(AttachmentLoader::defaultKeepDir(), this);
    setAcceptDrops(true);
    input_ = new QPlainTextEdit(bar);
    input_->setObjectName(u"input"_s);
    input_->setPlaceholderText(tr("Type a request…  (Enter to send, Shift+Enter for a new line)"));
    input_->setTabChangesFocus(true);
    input_->setFixedHeight(kInputHeight);
    input_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    input_->installEventFilter(this);
    inputColumn->addWidget(input_);

    auto *inputRow = new QHBoxLayout;
    inputRow->setContentsMargins(0, 0, 0, 0);
    inputRow->setSpacing(6);
    inputColumn->addLayout(inputRow);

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
        controller_->setAutoShareScreen(on);
        chatView_->addNotice(on ? tr("Screen shared — Nexa may look at it while this is on.")
                                : tr("Screen sharing stopped — Nexa works without looking at the screen."));
    });
    inputRow->addWidget(makeIconButton(NexaIcons::Kind::Pc, u"inputButton"_s, shareScreenAction_));

    // Share camera: opt-in privacy toggle, off by default until enabled by the user.
    shareCameraAction_ = new QAction(tr("Share camera"), this);
    shareCameraAction_->setCheckable(true);
    shareCameraAction_->setToolTip(tr("Share opt-in webcam snapshots with Nexa when you ask it to look through your "
                                      "camera · Ctrl+Shift+C"));
    shareCameraAction_->setShortcut(QKeySequence(u"Ctrl+Shift+C"_s));
    connect(shareCameraAction_, &QAction::toggled, this, [this](bool on) {
        if (controller_->isCameraShared() == on) return;
        controller_->setAutoShareCamera(on);
        chatView_->addNotice(on ? tr("Camera shared — Nexa may take opt-in webcam snapshots when you ask.")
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
    inputRow->addStretch(1);

    sendButton_ = new QPushButton(tr("Send"), bar);
    sendButton_->setObjectName(u"send"_s);
    sendButton_->setMinimumWidth(72);
    sendButton_->setFixedHeight(38);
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
    for (NexaCoreWidget *core : {presence_, hudCore_, statusCore_, coreCard_ ? coreCard_->core() : nullptr}) {
        if (core) core->setShape(design.shape);
    }
    if (micButton_) micButton_->setShape(design.shape);
    if (hudMissionsBtn_) {
        const QSignalBlocker block(hudMissionsBtn_);
        hudMissionsBtn_->setChecked(design_.layout == WindowLayout::MissionControl);
    }
    rebuildCentral();
    showCoreMode(controller_->coreMode());
}

void MainWindow::rebuildCentral() {
    const WindowLayout layout = design_.layout;
    missionColumns_ = missionColumnsFor(width());
    // Reclaim persistent pieces before swapping centralWidget so Qt never deletes them.
    for (QWidget *piece : std::initializer_list<QWidget *>{header_, chatView_, inputBar_, rail_, coreCard_, centreStack_,
                                                           stream_, hardcoreBanner_, hudTopBar_, worldCard_,
                                                           stageContainer_, rightHudCard_, nebulaRail_, pulseDock_}) {
        if (piece && piece->parentWidget() != this) piece->setParent(this);
    }
    const bool mission = layout == WindowLayout::MissionControl;
    const bool hud = !mission;
    for (QWidget *piece : std::initializer_list<QWidget *>{rail_, coreCard_, centreStack_, stream_}) {
        if (piece) piece->setVisible(false);
    }
    for (QWidget *piece : std::initializer_list<QWidget *>{hudTopBar_, worldCard_, stageContainer_, rightHudCard_,
                                                           nebulaRail_, pulseDock_}) {
        if (piece) piece->setVisible(false);
    }
    header_->setVisible(false);
    chatView_->setVisible(true);
    inputBar_->setVisible(true);
    chatView_->setMaximumWidth(QWIDGETSIZE_MAX);
    inputBar_->setMaximumWidth(QWIDGETSIZE_MAX);

    auto *central = new BackdropWidget(this);
    auto *column = new QVBoxLayout(central);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);

    column->addWidget(hardcoreBanner_);
    if (hudTopBar_) {
        column->addWidget(hudTopBar_);
        hudTopBar_->setVisible(true);
    }

    if (hud) {
        // Place chatView_ + inputBar_ inside the VOICE tab of rightHudCard_.
        if (voiceTabHost_) {
            if (!voiceTabHost_->layout()) {
                auto *vl = new QVBoxLayout(voiceTabHost_);
                vl->setContentsMargins(0, 0, 0, 0);
                vl->setSpacing(0);
            }
            auto *vl = static_cast<QVBoxLayout *>(voiceTabHost_->layout());
            vl->addWidget(chatView_, 1);
            vl->addWidget(inputBar_);
        }
        auto *body = new QHBoxLayout;
        body->setContentsMargins(14, 12, 14, 12);
        body->setSpacing(12);
        worldCard_->setMaximumWidth(290);
        worldCard_->setMinimumWidth(195);
        rightHudCard_->setMaximumWidth(430);
        rightHudCard_->setMinimumWidth(240);

        switch (layout) {
        case WindowLayout::Halo:
            body->addWidget(worldCard_, 0);
            body->addWidget(stageContainer_, 1);
            body->addWidget(rightHudCard_, 0);
            worldCard_->show();
            stageContainer_->show();
            rightHudCard_->show();
            break;
        case WindowLayout::Nebula:
            body->addWidget(nebulaRail_, 0);
            body->addWidget(stageContainer_, 1);
            body->addWidget(rightHudCard_, 0);
            nebulaRail_->show();
            stageContainer_->show();
            rightHudCard_->show();
            break;
        case WindowLayout::Pulse: {
            auto *leftCol = new QVBoxLayout;
            leftCol->setContentsMargins(0, 0, 0, 0);
            leftCol->setSpacing(10);
            leftCol->addWidget(stageContainer_, 1);
            leftCol->addWidget(pulseDock_, 0);
            body->addLayout(leftCol, 1);
            body->addWidget(rightHudCard_, 0);
            stageContainer_->show();
            pulseDock_->show();
            rightHudCard_->show();
            break;
        }
        case WindowLayout::Eclipse:
            // Mirrored HUD: Voice/Notes/History left, Core Stage center, Your World right.
            body->addWidget(rightHudCard_, 0);
            body->addWidget(stageContainer_, 1);
            body->addWidget(worldCard_, 0);
            rightHudCard_->show();
            stageContainer_->show();
            worldCard_->show();
            break;
        case WindowLayout::MissionControl:
            break;
        }
        column->addLayout(body, 1);
    } else {
        // Multi-agent Mission Control room: Agents rail | Core card & Mission board | Live activity.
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
    }

    setCentralWidget(central);
    showHardcore();

    removeDockWidget(actionLog_);
    addDockWidget(Qt::RightDockWidgetArea, actionLog_);
    actionLog_->setVisible(false);
    resizeDocks({actionLog_}, {340}, Qt::Horizontal);

    removeDockWidget(phonePanel_);
    addDockWidget(Qt::RightDockWidgetArea, phonePanel_);
    showPhonePanel(phonePanel_->isConnected());

    statusCore_->setVisible(false);
    statusState_->setVisible(false);

    for (QAction *action : missionBar_) action->setVisible(mission);
    stopAllButton_->setText(mission || compactBar_ ? tr("Stop all") : tr("Stop all · Ctrl+Alt+Esc"));
    modelCombo_->setMinimumContentsLength(mission ? 12 : 16);
    for (QAction *action : chatBar_) action->setVisible(!mission);
    fitTimer_.start();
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

    modelsLabel_ = new QLabel(this);
    modelsLabel_->setObjectName(u"modelsHint"_s);
    statusBar()->addPermanentWidget(modelsLabel_);
    showSpeechModels();
    if (status_.assets) {
        connect(status_.assets, &AssetDownloader::assetInstalled, this, &MainWindow::showSpeechModels);
        connect(status_.assets, &AssetDownloader::finished, this, &MainWindow::showSpeechModels);
        connect(status_.assets, &AssetDownloader::failed, this, &MainWindow::showSpeechModels);
    }

    if (status_.browser) {
        // Where the browser tools work; installing Playwright or adding the extension changes it.
        browserLabel_ = new QLabel(this);
        statusBar()->addPermanentWidget(browserLabel_);
        showBrowser();
        connect(status_.browser, &BrowserService::stateChanged, this, &MainWindow::showBrowser);
    }

    helperLabel_ = new QLabel(this);
    statusBar()->addPermanentWidget(helperLabel_);
    showHelper();
    // Installing the helper changes this while Nexa runs.
    if (status_.helper) connect(status_.helper, &HelperClient::readyChanged, this, &MainWindow::showHelper);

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
    if (inHud()) fitHud();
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

void MainWindow::fitHud() {
    const int w = width();
    const bool tightBar = w < 1140;
    const bool veryTightBar = w < 940;
    if (hudHotkeyFrame_) hudHotkeyFrame_->setVisible(!tightBar);
    if (hudTitleLabel_) hudTitleLabel_->setText(tightBar ? tr("Nexa") : tr("Nexa · Mission Control"));
    if (hudVoicePill_) hudVoicePill_->setVisible(!veryTightBar);
    if (hudFloatBtn_) hudFloatBtn_->setText(veryTightBar ? tr("Mini") : tr("Mini Overlay"));
    if (hudMissionsBtn_) hudMissionsBtn_->setText(veryTightBar ? tr("Agents") : tr("Agents Room"));
    if (hudCallBtn_) hudCallBtn_->setText(veryTightBar ? tr("Call") : tr("Call Phone"));
    if (hudHandsFreeBtn_) hudHandsFreeBtn_->setText(veryTightBar ? tr("Wake") : tr("Hands-Free"));

    const bool showLeft = w >= 1040;
    const bool drawerOpen = centerViewStack_ && centerViewStack_->currentIndex() != 0;
    const bool showStage = (w >= 640) || drawerOpen;
    if (design_.layout == WindowLayout::Halo || design_.layout == WindowLayout::Eclipse) {
        if (worldCard_) worldCard_->setVisible(showLeft);
    } else if (design_.layout == WindowLayout::Nebula) {
        if (nebulaRail_) nebulaRail_->setVisible(showLeft);
    } else if (design_.layout == WindowLayout::Pulse) {
        if (pulseDock_) pulseDock_->setVisible(w >= 760);
    }
    if (stageContainer_) stageContainer_->setVisible(showStage);
    if (rightHudCard_) {
        rightHudCard_->setVisible(!(drawerOpen && w < 640));
        rightHudCard_->setMaximumWidth(showStage ? 430 : QWIDGETSIZE_MAX);
    }
    if (circuitStage_) {
        circuitStage_->setSideNodesVisible(w >= 760);
        circuitStage_->setCompactNodes(w < 1200);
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
    const QList<QLabel *> optional{remoteLabel_, phoneLabel_, browserLabel_, screenLabel_, helperLabel_};
    for (QLabel *label : optional) {
        if (label) label->show();
    }
    const auto used = [this] {
        int total = 0;
        for (QLabel *label : {appLabel_, screenLabel_, browserLabel_, helperLabel_, sttLabel_, ttsLabel_, phoneLabel_,
                              remoteLabel_}) {
            if (label && label->isVisibleTo(statusBar())) total += label->sizeHint().width() + 10;
        }
        return total;
    };
    for (QLabel *label : optional) {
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
                lastUserPrompt_ = text;
                currentReplyBuffer_.clear();
                if (stageTranscript_) stageTranscript_->setText(tr("You: %1").arg(text.left(120)));
            });
    connect(controller_, &AppController::replyStarted, this, [this] {
        chatView_->beginAssistantMessage();
        currentReplyBuffer_.clear();
    });
    connect(controller_, &AppController::replyRoute, chatView_, &ChatView::setReplyRoute);
    connect(controller_, &AppController::replyVia, chatView_, &ChatView::setReplyVia);
    connect(controller_, &AppController::replyDelta, this, [this](const QString &delta) {
        chatView_->appendAssistantDelta(delta);
        currentReplyBuffer_ += delta;
        if (stageTranscript_) {
            const QString preview = currentReplyBuffer_.trimmed().simplified();
            stageTranscript_->setText(preview.size() > 140 ? preview.left(139) + u"…"_s : preview);
        }
    });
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
        const QString replyText = currentReplyBuffer_.trimmed();
        if (!replyText.isEmpty()) {
            if (status_.history) {
                const QString title = lastUserPrompt_.isEmpty() ? tr("Voice session") : lastUserPrompt_.left(48);
                status_.history->saveSession(
                    title, {{u"user"_s, lastUserPrompt_, u"pc"_s}, {u"assistant"_s, replyText, u"pc"_s}});
                refreshHistoryTab();
            }
            if (floating_ && miniOverlay_) {
                miniOverlay_->showQuickReply(controller_->config().character.customName, replyText);
            }
        }
        refreshNotesTab();
        refreshMemoryDrawer();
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
    connect(controller_, &AppController::coreModeChanged, this, &MainWindow::showCoreMode);
    connect(controller_, &AppController::litNodesChanged, this, [this](unsigned nodes) {
        presence_->setLitNodes(nodes);
        if (hudCore_) hudCore_->setLitNodes(nodes);
        coreCard_->core()->setLitNodes(nodes);
    });
    connect(controller_, &AppController::lastHeardChanged, coreCard_, &CoreCard::setLastHeard);
    connect(controller_, &AppController::screenSharingChanged, this, &MainWindow::showScreenSharing);
    connect(controller_, &AppController::cameraSharingChanged, this, &MainWindow::showCameraSharing);
    connect(controller_, &AppController::appContextChanged, this, &MainWindow::showAppContext);
    connect(phonePanel_, &PhonePanel::phoneChanged, this, &MainWindow::showPhonePanel);
    connect(controller_, &AppController::themeChanged, this,
            [this](const QString &theme) { applyPack(NexaThemes::resolve(theme)); });
    connect(controller_, &AppController::configChanged, this, [this](const Config &updated) {
        showPolicy();
        if (status_.phone) showPhone(status_.phone->currentDescription());
        const ThemePack pack = NexaThemes::resolve(updated.ui.theme);
        if (pack.id != pack_.id) {
            pack_ = pack;
            NexaTheme::apply(qApp, pack_.tokens, pack_.style, design_, pack_.chrome);
            refreshTheme();
            emit visualChanged();
        }
        // A new design: the pieces move, and the sheet is cut to its corners and type.
        const DesignSpec design = NexaDesigns::resolve(updated.ui.design);
        if (design.id != design_.id) {
            applyDesign(design);
            NexaTheme::apply(qApp, pack_.tokens, pack_.style, design_, pack_.chrome);
            refreshTheme();
            emit visualChanged();
        }
        applyAvatarFromConfig();
        const QString hkLabel = formatHotkeyLabel(updated.ui.pushToTalkKey);
        if (hudHotkeyKey_) hudHotkeyKey_->setText(hkLabel);
        if (hudHandsFreeBtn_) {
            const QSignalBlocker b(hudHandsFreeBtn_);
            hudHandsFreeBtn_->setChecked(updated.voice.wakeWord);
        }
        if (miniOverlay_) {
            miniOverlay_->setHotkeyBadge(tr("Hold %1").arg(hkLabel));
            miniOverlay_->setHandsFree(updated.voice.wakeWord);
        }
        refreshSettingsQuickHub();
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
        if (hudCore_) hudCore_->setLevel(level);
        if (waveform_) waveform_->setLevel(level);
        if (miniOverlay_) miniOverlay_->setLevel(level);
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
    const bool activeMode = (mode != CoreMode::Idle && mode != CoreMode::Offline && mode != CoreMode::WakeWord);
    presence_->setMode(mode);
    if (hudCore_) hudCore_->setMode(mode);
    if (waveform_) waveform_->setMode(mode);
    if (circuitStage_) circuitStage_->setBusy(activeMode);
    if (globe_) globe_->setBusy(activeMode);
    if (miniOverlay_) {
        miniOverlay_->setCoreMode(mode);
        miniOverlay_->setStatusLine(u"%1 · %2"_s.arg(controller_->config().character.customName, titleFor(mode)));
    }
    if (hudVoicePill_) {
        hudVoicePill_->setText(u"● %1"_s.arg(titleFor(mode).toUpper()));
        const QString prop = mode == CoreMode::Idle      ? u"idle"_s
                           : mode == CoreMode::Thinking  ? u"think"_s
                           : mode == CoreMode::Offline   ? u"error"_s
                                                         : u"active"_s;
        hudVoicePill_->setProperty("mode", prop);
        repolish(hudVoicePill_);
    }
    if (stageStateLabel_) {
        stageStateLabel_->setText(titleFor(mode).toUpper());
        stageStateLabel_->setStyleSheet(u"color: %1;"_s.arg(presence_->colorFor(mode).name()));
    }
    if (talkPill_) {
        const bool active = mode == CoreMode::Listening || mode == CoreMode::Speaking;
        talkPill_->setText(mode == CoreMode::Listening    ? tr("Listening… (release)")
                         : mode == CoreMode::Transcribing ? tr("Transcribing…")
                         : mode == CoreMode::Speaking     ? tr("Speaking…")
                                                          : tr("Hold to Talk"));
        talkPill_->setProperty("active", active);
        repolish(talkPill_);
    }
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
        if (!appHint_.isEmpty()) return appHint_ + (controller_->isScreenShared() ? tr(" Your screen is shared.") : QString());
        return (canListen ? tr("Type a request, or hold Talk and speak.") : tr("Type a request."))
               + (controller_->isScreenShared() ? tr(" Your screen is shared.") : QString());
    case CoreMode::WakeWord:
        // An overloaded microphone hears nothing as speech: say that instead of inviting the name.
        if (const QString trouble = voice ? voice->microphoneTrouble() : QString(); !trouble.isEmpty()) {
            return trouble.section(u". "_s, 0, 0) + u'.';
        }
        return tr("Say “Hey %1” and your request, type one, or hold Talk.").arg(controller_->config().voice.wakeName);
    case CoreMode::Listening:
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

void MainWindow::showHotkeys() {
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

void MainWindow::keyPressEvent(QKeyEvent *event) {
    QWidget *focused = QApplication::focusWidget();
    const bool typing = qobject_cast<QPlainTextEdit *>(focused) != nullptr
                     || qobject_cast<QLineEdit *>(focused) != nullptr;
    if (!typing && !event->isAutoRepeat()
        && matchesPushToTalkKey(event, controller_->config().ui.pushToTalkKey)) {
        if (VoicePipeline *voice = controller_->voice()) {
            pttKeyHeld_ = true;
            voice->startListening(true);
            event->accept();
            return;
        }
    }
    QMainWindow::keyPressEvent(event);
}

void MainWindow::keyReleaseEvent(QKeyEvent *event) {
    if (pttKeyHeld_ && !event->isAutoRepeat()
        && matchesPushToTalkKey(event, controller_->config().ui.pushToTalkKey)) {
        pttKeyHeld_ = false;
        if (VoicePipeline *voice = controller_->voice()) voice->releaseHold();
        event->accept();
        return;
    }
    QMainWindow::keyReleaseEvent(event);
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
    if (globe_) globe_->setAccent(tokens.idle, tokens.think);
    if (waveform_) waveform_->setColors(tokens.idle, tokens.think);
    if (circuitStage_) circuitStage_->setThemeColors(tokens.idle, tokens.think, tokens.line);
    if (miniOverlay_) miniOverlay_->setAccent(tokens.idle, tokens.think);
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
    lowerMicButton_->show();
    stateHint_->setText(hintFor(controller_->coreMode()));
}

void MainWindow::showPolicy() {
    const QString words = policyWords(controller_->config().policyMode);
    policyButton_->setText(compactBar_ ? words : tr("Policy: %1").arg(words));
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
    helperLabel_->setText(tr("Control: Windows UAC"));
    QStringList notes;
    if (status_.inputSummary) notes.append(status_.inputSummary());
    if (status_.inputNotes) notes.append(status_.inputNotes());
    notes.append(tr("Typing and clicking use Windows SendInput; administrator actions use Windows UAC."));
    helperLabel_->setToolTip(notes.join(u'\n'));
#else
    const bool installed = HelperClient::isInstalled();
    const bool broken = HelperClient::hasPartialOrBrokenInstall();
    helperLabel_->setText(installed ? tr("Helper: installed")
                          : broken  ? tr("Helper: repair needed")
                                    : tr("Helper: not installed"));
    QStringList notes;
    if (status_.inputSummary) notes.append(status_.inputSummary());
    if (status_.inputNotes) notes.append(status_.inputNotes());
    if (!installed) {
        notes.append(broken ? tr("nexa-helper.service is missing from systemd — open Settings → Helper and click Install / Repair.")
                            : tr("Root commands, Hardcore Lock and Wayland typing need it: %1").arg(HelperClient::installCommand()));
    }
    helperLabel_->setToolTip(notes.join(u'\n'));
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
    if (hudVisionBtn_) {
        const QSignalBlocker blocker(hudVisionBtn_);
        hudVisionBtn_->setChecked(shared);
        hudVisionBtn_->setText(shared ? tr("Vision ON") : tr("Vision"));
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
    if (hudCameraBtn_) {
        const QSignalBlocker blocker(hudCameraBtn_);
        hudCameraBtn_->setChecked(shared);
        hudCameraBtn_->setText(shared ? tr("Camera ON") : tr("Camera"));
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
        const QString name = chip->fontMetrics().elidedText(file.name, Qt::ElideMiddle, 180);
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

void MainWindow::repairHelper(bool armHardcoreAfter) {
#ifdef Q_OS_WIN
    Q_UNUSED(armHardcoreAfter);
    return;
#else
    if (!status_.helper) return;
    if (hardcoreRepairBtn_) hardcoreRepairBtn_->setEnabled(false);
    showStatus(tr("Installing / repairing nexa-helper — answer your desktop administrator prompt…"), false);
    const QPointer<MainWindow> self(this);
    status_.helper->installOrRepair([self, armHardcoreAfter](Result<void> done) {
        if (!self) return;
        if (self->hardcoreRepairBtn_) self->hardcoreRepairBtn_->setEnabled(true);
        self->showHelper();
        if (!done) {
            self->showStatus(tr("Helper repair failed: %1").arg(done.error().message), true);
            self->chatView_->addNotice(tr("Root helper repair did not finish: %1").arg(done.error().message));
            return;
        }
        self->showStatus(tr("Root helper is installed and ready."), false);
        self->chatView_->addNotice(tr("Root helper repaired and verified — Hardcore Lock mode is ready."));
        if (armHardcoreAfter) self->setHardcore(true, false);
    });
#endif
}

void MainWindow::setHardcore(bool on, bool ask) {
    HardcoreMode *hardcore = controller_->hardcore();
    const auto untick = [this] {
        const QSignalBlocker blocker(hardcoreAction_);
        hardcoreAction_->setChecked(false);
        if (hudHardcoreBtn_) {
            const QSignalBlocker hb(hudHardcoreBtn_);
            hudHardcoreBtn_->setChecked(false);
            hudHardcoreBtn_->setText(tr("Hardcore"));
        }
    };
    if (!hardcore) {
        untick();
        return;
    }
    if (!on) {
        if (!hardcore->isSwitchOn()) {
            untick();
            return;
        }
        hardcore->setSwitch(false);
        chatView_->addNotice(tr("Hardcore mode is off: tasks no longer lock the keyboard and mouse."));
        return;
    }
    if (hardcore->isSwitchOn()) return;
    if (QString why; !controller_->canUseHardcore(&why)) {
        untick();
#ifndef Q_OS_WIN
        if (!HelperClient::isInstalled() && status_.helper != nullptr) {
            QMessageBox box(QMessageBox::Warning, tr("Hardcore mode — Root Helper"),
                            tr("Hardcore Lock needs nexa-helper to be installed and registered with systemd."),
                            QMessageBox::NoButton, this);
            box.setInformativeText(
                HelperClient::hasPartialOrBrokenInstall()
                    ? tr("Nexa detected a broken helper installation (nexa-helper.service is missing from systemd). "
                         "Click 'Install / Repair Helper…' to fix it automatically using your desktop administrator prompt.")
                    : tr("%1\n\nClick 'Install / Repair Helper…' to install it automatically using your desktop administrator prompt.")
                          .arg(why));
            QPushButton *repair = box.addButton(tr("Install / Repair Helper…"), QMessageBox::AcceptRole);
            box.addButton(QMessageBox::Cancel);
            box.setDefaultButton(repair);
            box.exec();
            if (box.clickedButton() == repair) repairHelper(true);
            return;
        }
#endif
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
    const bool switchOn = hardcore->isSwitchOn();
    {
        const QSignalBlocker blocker(hardcoreAction_);
        hardcoreAction_->setChecked(switchOn);
    }
    if (hudHardcoreBtn_) {
        const QSignalBlocker blocker(hudHardcoreBtn_);
        hudHardcoreBtn_->setChecked(switchOn);
        hudHardcoreBtn_->setText(switchOn ? tr("Hardcore ON") : tr("Hardcore"));
    }
    using State = HardcoreMode::State;
    const State state = hardcore->state();
    QString text = hardcore->banner();
    const bool holding = state == State::Counting || state == State::Locking || state == State::Locked;
    if (holding) text += u' ' + controller_->hardcoreWaysOut();
    if (hardcoreBannerLabel_) hardcoreBannerLabel_->setText(text);
    if (hardcoreRepairBtn_) {
#ifdef Q_OS_WIN
        hardcoreRepairBtn_->hide();
#else
        hardcoreRepairBtn_->setVisible(state == State::Failed && status_.helper != nullptr);
#endif
    }
    if (hardcoreOffBtn_) {
        hardcoreOffBtn_->setVisible(state == State::Armed || state == State::Failed);
    }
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
    if (!voice || !coreCard_) return;
    micLevel_ = level;
    const QString trouble = voice->microphoneTrouble();
    if (!trouble.isEmpty()) {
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

void MainWindow::buildHud() {
    const Config &cfg = controller_->config();

    // 1. Top Compact Floating HUD Bar
    auto *bar = new QFrame(this);
    bar->setObjectName(u"topCompactBar"_s);
    hudTopBar_ = bar;
    auto *bl = new QHBoxLayout(bar);
    bl->setContentsMargins(14, 6, 14, 6);
    bl->setSpacing(10);

    auto *badge = new QLabel(u"N"_s, bar);
    badge->setObjectName(u"brandBadge"_s);
    badge->setAlignment(Qt::AlignCenter);
    badge->setFixedSize(26, 26);
    bl->addWidget(badge);

    auto *title = new QLabel(tr("Nexa · Mission Control"), bar);
    title->setObjectName(u"appTitle"_s);
    hudTitleLabel_ = title;
    bl->addWidget(title);

    hudVoicePill_ = new QLabel(tr("● READY"), bar);
    hudVoicePill_->setObjectName(u"voiceStatusPill"_s);
    bl->addWidget(hudVoicePill_);

    auto *hkFrame = new QFrame(bar);
    hkFrame->setObjectName(u"hotkeyBadge"_s);
    hudHotkeyFrame_ = hkFrame;
    auto *hkl = new QHBoxLayout(hkFrame);
    hkl->setContentsMargins(8, 3, 8, 3);
    hkl->setSpacing(6);
    auto *holdLbl = new QLabel(tr("Hold"), hkFrame);
    holdLbl->setObjectName(u"mutedCaption"_s);
    hudHotkeyKey_ = new QLabel(formatHotkeyLabel(cfg.ui.pushToTalkKey), hkFrame);
    hudHotkeyKey_->setObjectName(u"hotkeyKey"_s);
    auto *speakLbl = new QLabel(tr("to speak"), hkFrame);
    speakLbl->setObjectName(u"mutedCaption"_s);
    hkl->addWidget(holdLbl);
    hkl->addWidget(hudHotkeyKey_);
    hkl->addWidget(speakLbl);
    bl->addWidget(hkFrame);

    bl->addStretch(1);

    hudHandsFreeBtn_ = new QPushButton(tr("Hands-Free"), bar);
    hudHandsFreeBtn_->setObjectName(u"topChip"_s);
    hudHandsFreeBtn_->setCheckable(true);
    hudHandsFreeBtn_->setChecked(cfg.voice.wakeWord);
    hudHandsFreeBtn_->setCursor(Qt::PointingHandCursor);
    connect(hudHandsFreeBtn_, &QPushButton::toggled, this, [this](bool on) {
        Config next = controller_->config();
        if (next.voice.wakeWord == on) return;
        next.voice.wakeWord = on;
        controller_->updateConfig(next);
    });
    bl->addWidget(hudHandsFreeBtn_);

    hudVisionBtn_ = new QPushButton(controller_->isScreenShared() ? tr("Vision ON") : tr("Vision"), bar);
    hudVisionBtn_->setObjectName(u"topChip"_s);
    hudVisionBtn_->setCheckable(true);
    hudVisionBtn_->setChecked(controller_->isScreenShared());
    hudVisionBtn_->setCursor(Qt::PointingHandCursor);
    hudVisionBtn_->setToolTip(tr("Allow Nexa to see your screen (screenshots & UI control · Ctrl+Shift+S)"));
    connect(hudVisionBtn_, &QPushButton::toggled, controller_, &AppController::setAutoShareScreen);
    bl->addWidget(hudVisionBtn_);

    hudCameraBtn_ = new QPushButton(controller_->isCameraShared() ? tr("Camera ON") : tr("Camera"), bar);
    hudCameraBtn_->setObjectName(u"topChip"_s);
    hudCameraBtn_->setCheckable(true);
    hudCameraBtn_->setChecked(controller_->isCameraShared());
    hudCameraBtn_->setCursor(Qt::PointingHandCursor);
    hudCameraBtn_->setToolTip(tr("Allow Nexa to take opt-in camera snapshots (Ctrl+Shift+C)"));
    connect(hudCameraBtn_, &QPushButton::toggled, controller_, &AppController::setAutoShareCamera);
    bl->addWidget(hudCameraBtn_);

    const bool hcOn = controller_->hardcore() && controller_->hardcore()->isSwitchOn();
    hudHardcoreBtn_ = new QPushButton(hcOn ? tr("Hardcore ON") : tr("Hardcore"), bar);
    hudHardcoreBtn_->setObjectName(u"topChip"_s);
    hudHardcoreBtn_->setCheckable(true);
    hudHardcoreBtn_->setChecked(hcOn);
    hudHardcoreBtn_->setEnabled(controller_->hardcore() != nullptr);
    hudHardcoreBtn_->setCursor(Qt::PointingHandCursor);
    hudHardcoreBtn_->setToolTip(tr("Hardcore Lock mode: lock keyboard & touchpad while tasks run (Ctrl+Shift+H)"));
    connect(hudHardcoreBtn_, &QPushButton::toggled, this, [this](bool on) { setHardcore(on); });
    bl->addWidget(hudHardcoreBtn_);

    hudCallBtn_ = new QPushButton(tr("Call Phone"), bar);
    hudCallBtn_->setObjectName(u"topChip"_s);
    hudCallBtn_->setCursor(Qt::PointingHandCursor);
    hudCallBtn_->setToolTip(tr("Live voice call with your paired phone / web remote, call recap & route settings"));
    connect(hudCallBtn_, &QPushButton::clicked, this, [this] {
        QMenu menu(this);
        const bool inCall = status_.remote && status_.remote->isCallActive();
        if (inCall) {
            menu.addAction(tr("Summarize Call Now (Recap Aloud)"), this, [this] {
                if (status_.remote) status_.remote->summarizeActiveCall(true);
            });
            menu.addAction(tr("End Active Call && Save Summary"), this, [this] {
                if (status_.remote) status_.remote->endCall(u"hangup"_s);
            });
            menu.addSeparator();
        } else {
            menu.addAction(tr("Start Live Voice Call (Paired Phone / Web)"), this, [this] {
                if (status_.callPhone) status_.callPhone();
                else openSettings(tr("Remote"));
            });
            menu.addSeparator();
        }
        if (status_.remote && !status_.remote->lastCallSummary().isEmpty()) {
            menu.addAction(tr("View Last Call Summary"), this, [this] {
                QMessageBox::information(this, tr("Last Call Summary"), status_.remote->lastCallSummary());
            });
        }
        menu.addAction(tr("Phone Call && Remote Routes Settings…"), this, [this] { openSettings(tr("Remote")); });
        menu.exec(hudCallBtn_->mapToGlobal(QPoint(0, hudCallBtn_->height() + 4)));
    });
    bl->addWidget(hudCallBtn_);

    hudFloatBtn_ = new QPushButton(tr("Mini Overlay"), bar);
    hudFloatBtn_->setObjectName(u"topChip"_s);
    hudFloatBtn_->setCursor(Qt::PointingHandCursor);
    hudFloatBtn_->setToolTip(tr("Switch to compact floating desktop pill"));
    connect(hudFloatBtn_, &QPushButton::clicked, this, [this] { showFloating(true, true); });
    bl->addWidget(hudFloatBtn_);

    hudMissionsBtn_ = new QPushButton(tr("Agents Room"), bar);
    hudMissionsBtn_->setObjectName(u"topChip"_s);
    hudMissionsBtn_->setCheckable(true);
    hudMissionsBtn_->setChecked(design_.layout == WindowLayout::MissionControl);
    hudMissionsBtn_->setCursor(Qt::PointingHandCursor);
    hudMissionsBtn_->setToolTip(tr("Toggle between Mission Control HUD and Multi-Agent Mission Board"));
    connect(hudMissionsBtn_, &QPushButton::toggled, this, [this](bool on) {
        Config next = controller_->config();
        next.ui.design = on ? u"agents"_s : (pack_.id.isEmpty() ? u"halo"_s : pack_.id);
        controller_->updateConfig(next);
    });
    bl->addWidget(hudMissionsBtn_);

    auto *accountChip = new QPushButton(tr("Account"), bar);
    accountChip->setObjectName(u"topChip"_s);
    accountChip->setCursor(Qt::PointingHandCursor);
    connect(accountChip, &QPushButton::clicked, this, [this] { openSettings(tr("Account")); });
    bl->addWidget(accountChip);

    // 2. Left Panel: "Your World" Daily Briefing + 3D Dotted Earth Globe
    worldCard_ = new QFrame(this);
    worldCard_->setObjectName(u"hudCard"_s);
    auto *wl = new QVBoxLayout(worldCard_);
    wl->setContentsMargins(14, 14, 14, 14);
    wl->setSpacing(10);

    auto *worldHead = new QHBoxLayout;
    auto *worldTag = new QLabel(tr("YOUR WORLD"), worldCard_);
    worldTag->setObjectName(u"sectionTag"_s);
    auto *refreshBriefBtn = new QPushButton(tr("Refresh"), worldCard_);
    refreshBriefBtn->setObjectName(u"topChip"_s);
    refreshBriefBtn->setCursor(Qt::PointingHandCursor);
    connect(refreshBriefBtn, &QPushButton::clicked, this, [this] {
        controller_->submit(
            tr("Give me a concise 3-topic daily briefing for Your World right now (title and 1-sentence summary each)."));
        refreshBriefing();
    });
    worldHead->addWidget(worldTag);
    worldHead->addStretch(1);
    worldHead->addWidget(refreshBriefBtn);
    wl->addLayout(worldHead);

    globe_ = new WorldGlobeWidget(worldCard_);
    globe_->setFixedHeight(168);
    wl->addWidget(globe_);

    briefingList_ = new QWidget(worldCard_);
    auto *blist = new QVBoxLayout(briefingList_);
    blist->setContentsMargins(0, 0, 0, 0);
    blist->setSpacing(8);
    wl->addWidget(briefingList_, 1);
    refreshBriefing();

    // 3. Center Stage: Wired PCB Circuit Stage + Inline Core System Drawers
    stageContainer_ = new QWidget(this);
    auto *scl = new QVBoxLayout(stageContainer_);
    scl->setContentsMargins(0, 0, 0, 0);
    scl->setSpacing(0);
    centerViewStack_ = new QStackedWidget(stageContainer_);
    scl->addWidget(centerViewStack_, 1);

    // Page 0: Wired PCB Circuit Stage — give the full tall center card to the avatar so full-body
    // photos, built-in 3D characters, and .obj/.stl/.glb meshes showcase edge-to-edge, with a sleek
    // compact voice dock floating gently across the bottom edge.
    circuitStage_ = new CircuitTracesWidget(centerViewStack_);
    auto *chamber = new QFrame(circuitStage_);
    chamber->setObjectName(u"coreChamber"_s);
    auto *stageStack = new QGridLayout(chamber);
    stageStack->setContentsMargins(2, 2, 2, 2);
    stageStack->setSpacing(0);

    hudCore_ = new NexaCoreWidget(chamber);
    hudCore_->setDiameter(0);
    hudCore_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    hudCore_->setMinimumSize(140, 180);
    hudCore_->setShowNodes(true);
    hudCore_->setShape(design_.shape);
    hudCore_->setInteractive3d(true);
    hudCore_->setToolTip(tr("Drag to rotate 3D avatar · Double-click to reset angle"));
    stageStack->addWidget(hudCore_, 0, 0);

    auto *stageDock = new QWidget(chamber);
    stageDock->setObjectName(u"stageDock"_s);
    stageDock->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
    auto *chl = new QVBoxLayout(stageDock);
    chl->setContentsMargins(14, 18, 14, 12);
    chl->setSpacing(5);

    waveform_ = new WaveformWidget(stageDock);
    waveform_->setMinimumWidth(110);
    waveform_->setMaximumWidth(188);
    waveform_->setFixedHeight(18);
    chl->addWidget(waveform_, 0, Qt::AlignHCenter);

    stageStateLabel_ = new QLabel(tr("READY"), stageDock);
    stageStateLabel_->setObjectName(u"stageStateLabel"_s);
    stageStateLabel_->setAlignment(Qt::AlignCenter);
    chl->addWidget(stageStateLabel_);

    stageTranscript_ = new QLabel(tr("Hold %1 or tap Talk to speak with %2.")
                                      .arg(formatHotkeyLabel(cfg.ui.pushToTalkKey), cfg.character.customName),
                                  stageDock);
    stageTranscript_->setObjectName(u"stageTranscript"_s);
    stageTranscript_->setAlignment(Qt::AlignCenter);
    stageTranscript_->setWordWrap(true);
    stageTranscript_->setMaximumHeight(44);
    chl->addWidget(stageTranscript_);

    talkPill_ = new QPushButton(tr("Hold to Talk"), stageDock);
    talkPill_->setObjectName(u"talkPill"_s);
    talkPill_->setCursor(Qt::PointingHandCursor);
    talkPill_->setToolTip(tr("Hold to speak and release when done — or tap once to listen until you pause (also Ctrl+M)"));
    connect(talkPill_, &QPushButton::pressed, this, [this] {
        if (VoicePipeline *v = controller_->voice()) v->startListening(true);
    });
    connect(talkPill_, &QPushButton::released, this, [this] {
        if (VoicePipeline *v = controller_->voice()) v->releaseHold();
    });
    chl->addWidget(talkPill_, 0, Qt::AlignHCenter);

    stageStack->addWidget(stageDock, 0, 0, Qt::AlignBottom);
    stageDock->raise();

    circuitStage_->setCenterWidget(chamber);
    connect(circuitStage_, &CircuitTracesWidget::moduleClicked, this, [this](const QString &moduleId) {
        if (moduleId == u"memory"_s) {
            openHudSection(2);
        } else if (moduleId == u"skills"_s) {
            openHudSection(3);
        } else if (moduleId == u"character"_s) {
            openHudSection(1);
        } else if (moduleId == u"settings"_s) {
            openHudSection(4);
        }
    });
    centerViewStack_->addWidget(circuitStage_);

    const auto makeDrawerHeader = [this](QWidget *parent, const QString &tag, const QString &subtitle) {
        auto *row = new QHBoxLayout;
        auto *back = new QPushButton(tr("← Core"), parent);
        back->setObjectName(u"topChip"_s);
        back->setCursor(Qt::PointingHandCursor);
        connect(back, &QPushButton::clicked, this, [this] { openHudSection(0); });
        auto *t = new QLabel(tag, parent);
        t->setObjectName(u"sectionTag"_s);
        auto *s = new QLabel(subtitle, parent);
        s->setObjectName(u"mutedCaption"_s);
        row->addWidget(back);
        row->addSpacing(8);
        row->addWidget(t);
        row->addWidget(s);
        row->addStretch(1);
        return row;
    };

    // Page 1: CHARACTER drawer (Live 3D preview, 11 3D Avatars + .OBJ/.STL/.GLB / 3D Image Import, 20 Personas, 4 Themes)
    auto *charCard = new QFrame(centerViewStack_);
    charCard->setObjectName(u"hudCard"_s);
    auto *charOuter = new QVBoxLayout(charCard);
    charOuter->setContentsMargins(16, 14, 16, 14);
    charOuter->setSpacing(10);
    charOuter->addLayout(makeDrawerHeader(charCard, tr("CHARACTER"), tr("3D Avatars, Personas & Themes")));

    auto *charScroll = new QScrollArea(charCard);
    charScroll->setWidgetResizable(true);
    charScroll->setFrameShape(QFrame::NoFrame);
    charScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    charScroll->viewport()->setAutoFillBackground(false);
    auto *charBody = new QWidget(charScroll);
    auto *charLay = new QVBoxLayout(charBody);
    charLay->setContentsMargins(0, 2, 6, 8);
    charLay->setSpacing(12);

    const auto escapeAmp = [](QString s) { return s.replace(u'&', u"&&"_s); };

    // Top live interactive 3D preview card + assistant name.
    auto *heroRow = new QHBoxLayout;
    heroRow->setSpacing(14);
    charPreviewCore_ = new NexaCoreWidget(charBody);
    charPreviewCore_->setDiameter(108);
    charPreviewCore_->setShowNodes(false);
    charPreviewCore_->setInteractive3d(true);
    charPreviewCore_->setToolTip(tr("Drag to spin 3D avatar · Double-click to reset"));
    heroRow->addWidget(charPreviewCore_, 0, Qt::AlignVCenter);

    auto *heroMeta = new QVBoxLayout;
    heroMeta->setSpacing(6);
    charActiveSummary_ = new QLabel(charBody);
    charActiveSummary_->setObjectName(u"mutedCaption"_s);
    charActiveSummary_->setWordWrap(true);
    heroMeta->addWidget(charActiveSummary_);

    auto *nameRow = new QHBoxLayout;
    nameRow->setSpacing(6);
    auto *nameLbl = new QLabel(tr("Name:"), charBody);
    nameLbl->setObjectName(u"mutedCaption"_s);
    charNameEdit_ = new QLineEdit(cfg.character.customName, charBody);
    charNameEdit_->setPlaceholderText(tr("Nexa"));
    charNameEdit_->setMaximumWidth(200);
    auto *saveNameBtn = new QPushButton(tr("Save"), charBody);
    saveNameBtn->setObjectName(u"topChip"_s);
    saveNameBtn->setCursor(Qt::PointingHandCursor);
    const auto commitName = [this] {
        if (!charNameEdit_) return;
        const QString nm = charNameEdit_->text().trimmed();
        if (nm.isEmpty() || nm == controller_->config().character.customName) return;
        Config next = controller_->config();
        next.character.customName = nm.left(40);
        controller_->updateConfig(next);
    };
    connect(saveNameBtn, &QPushButton::clicked, this, commitName);
    connect(charNameEdit_, &QLineEdit::returnPressed, this, commitName);
    nameRow->addWidget(nameLbl);
    nameRow->addWidget(charNameEdit_);
    nameRow->addWidget(saveNameBtn);
    nameRow->addStretch(1);
    heroMeta->addLayout(nameRow);

    auto *dragHint = new QLabel(tr("Tip: drag the 3D avatar above (or on Core stage) to rotate · double-click to reset."),
                                charBody);
    dragHint->setObjectName(u"mutedCaption"_s);
    dragHint->setWordWrap(true);
    heroMeta->addWidget(dragHint);
    heroRow->addLayout(heroMeta, 1);
    charLay->addLayout(heroRow);

    // Built-in 3D Avatars grid (with live miniature rendered icons!).
    auto *avatarTag = new QLabel(tr("3D AVATARS (%1 BUILT-IN + CUSTOM 3D)")
                                     .arg(CharacterCatalog::allAvatars().size() - 1),
                                 charBody);
    avatarTag->setObjectName(u"sectionTag"_s);
    charLay->addWidget(avatarTag);

    auto *avatarGroup = new QButtonGroup(charBody);
    avatarGroup->setExclusive(true);
    auto *avatarGrid = new QGridLayout;
    avatarGrid->setSpacing(8);
    int avIdx = 0;
    for (const AvatarSpec &spec : CharacterCatalog::allAvatars()) {
        auto *btn = new QPushButton(escapeAmp(spec.name), charBody);
        btn->setObjectName(u"personaCard"_s);
        btn->setCheckable(true);
        btn->setAutoExclusive(false);
        btn->setChecked(cfg.character.avatarLook == spec.id);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setToolTip(u"%1 — %2"_s.arg(spec.category, spec.subtitle));
        btn->setIconSize(QSize(34, 34));
        if (spec.id != u"core"_s) {
            QPixmap thumb(68, 68);
            thumb.fill(Qt::transparent);
            QPainter tp(&thumb);
            AvatarRenderParams rp;
            rp.look = avatarLookFromId(spec.id);
            rp.shape = avatarShapeFromId(cfg.character.avatarShape);
            rp.primary = QColor(spec.primaryHex);
            rp.secondary = QColor(spec.secondaryHex);
            rp.seconds = 0.0;
            AvatarRenderer::paint(tp, QRectF(1, 1, 66, 66), rp);
            btn->setIcon(QIcon(thumb));
        } else {
            NexaCoreWidget tmp;
            tmp.setAnimated(false);
            tmp.setShowNodes(false);
            tmp.setIdleColor(QColor(spec.primaryHex));
            btn->setIcon(QIcon(tmp.snapshot(CoreMode::Idle, 34, false, 2.0)));
        }
        avatarGroup->addButton(btn);
        charAvatarBtns_.insert(spec.id, btn);
        connect(btn, &QPushButton::clicked, this, [this, id = spec.id] {
            if (id == u"custom"_s && controller_->config().character.customAvatarPath.isEmpty()) {
                importCustomAvatar();
                return;
            }
            Config next = controller_->config();
            next.character.avatarLook = id;
            controller_->updateConfig(next);
        });
        avatarGrid->addWidget(btn, avIdx / 3, avIdx % 3);
        ++avIdx;
    }
    charLay->addLayout(avatarGrid);

    // Custom upload row (supports PNG/JPG/WebP/BMP as 3D shapes AND real 3D .OBJ / .STL / .GLB meshes).
    auto *importRow = new QHBoxLayout;
    importRow->setSpacing(6);
    auto *importBtn = new QPushButton(tr("Upload 3D / Image Avatar…"), charBody);
    importBtn->setObjectName(u"topChip"_s);
    importBtn->setCursor(Qt::PointingHandCursor);
    importBtn->setToolTip(tr("Import a photo (PNG/JPG/WebP — rendered in 3D!) or a 3D model (.OBJ / .STL / .GLB)"));
    connect(importBtn, &QPushButton::clicked, this, &MainWindow::importCustomAvatar);
    auto *clearBtn = new QPushButton(tr("Clear"), charBody);
    clearBtn->setObjectName(u"topChip"_s);
    clearBtn->setCursor(Qt::PointingHandCursor);
    connect(clearBtn, &QPushButton::clicked, this, [this] {
        Config next = controller_->config();
        next.character.customAvatarPath.clear();
        if (next.character.avatarLook == u"custom"_s) next.character.avatarLook = u"core"_s;
        controller_->updateConfig(next);
    });
    charAvatarPathLabel_ = new QLabel(charBody);
    charAvatarPathLabel_->setObjectName(u"mutedCaption"_s);
    charAvatarPathLabel_->setWordWrap(true);
    importRow->addWidget(importBtn);
    importRow->addWidget(clearBtn);
    importRow->addWidget(charAvatarPathLabel_, 1);
    charLay->addLayout(importRow);

    // 3D Shape selector for uploaded avatar images.
    auto *shapeRow = new QHBoxLayout;
    shapeRow->setSpacing(6);
    auto *shapeLbl = new QLabel(tr("3D Shape:"), charBody);
    shapeLbl->setObjectName(u"mutedCaption"_s);
    shapeRow->addWidget(shapeLbl);
    auto *shapeGroup = new QButtonGroup(charBody);
    shapeGroup->setExclusive(true);
    for (const AvatarShapeSpec &sh : CharacterCatalog::allShapes()) {
        auto *sb = new QPushButton(escapeAmp(sh.name), charBody);
        sb->setObjectName(u"topChip"_s);
        sb->setCheckable(true);
        sb->setAutoExclusive(false);
        sb->setChecked(cfg.character.avatarShape == sh.id);
        sb->setCursor(Qt::PointingHandCursor);
        sb->setToolTip(sh.subtitle);
        shapeGroup->addButton(sb);
        charShapeBtns_.insert(sh.id, sb);
        connect(sb, &QPushButton::clicked, this, [this, id = sh.id] {
            Config next = controller_->config();
            next.character.avatarShape = id;
            controller_->updateConfig(next);
        });
        shapeRow->addWidget(sb);
    }
    shapeRow->addStretch(1);
    charLay->addLayout(shapeRow);

    // Expanded Character / Persona List (20 personas + category filter bar).
    auto *personaTag = new QLabel(tr("CHARACTER PERSONAS (%1)").arg(CharacterCatalog::allPersonas().size()), charBody);
    personaTag->setObjectName(u"sectionTag"_s);
    charLay->addWidget(personaTag);

    auto *catRow = new QGridLayout;
    catRow->setSpacing(5);
    auto *catGroup = new QButtonGroup(charBody);
    catGroup->setExclusive(true);
    const QStringList cats = CharacterCatalog::personaCategories();

    auto *personaGroup = new QButtonGroup(charBody);
    personaGroup->setExclusive(true);
    auto *personaGrid = new QGridLayout;
    personaGrid->setSpacing(7);

    auto *personaWrap = new QWidget(charBody);
    personaWrap->setLayout(personaGrid);

    const auto rebuildPersonaVisibility = [this, personaGrid](const QString &category) {
        while (personaGrid->count() > 0) personaGrid->takeAt(0);
        int idx = 0;
        for (const PersonaSpec &spec : CharacterCatalog::allPersonas()) {
            QPushButton *btn = charPersonaBtns_.value(spec.id);
            if (!btn) continue;
            const bool show = (category == u"All"_s || spec.category == category);
            btn->setVisible(show);
            if (show) {
                personaGrid->addWidget(btn, idx / 2, idx % 2);
                ++idx;
            }
        }
    };

    for (const PersonaSpec &spec : CharacterCatalog::allPersonas()) {
        const QString title = u"%1\n%2"_s.arg(escapeAmp(spec.name), escapeAmp(spec.tagline));
        auto *btn = new QPushButton(title, personaWrap);
        btn->setObjectName(u"personaCard"_s);
        btn->setCheckable(true);
        btn->setAutoExclusive(false);
        btn->setChecked(cfg.character.persona == spec.id);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setToolTip(u"[%1] %2 — %3"_s.arg(spec.category, spec.name, spec.tagline));
        personaGroup->addButton(btn);
        charPersonaBtns_.insert(spec.id, btn);
        connect(btn, &QPushButton::clicked, this, [this, id = spec.id] {
            Config next = controller_->config();
            next.character.persona = id;
            controller_->updateConfig(next);
            if (charCustomPromptWrap_) charCustomPromptWrap_->setVisible(id == u"custom"_s);
        });
    }

    for (int ci = 0; ci < cats.size(); ++ci) {
        const QString &cat = cats[ci];
        auto *cb = new QPushButton(escapeAmp(cat), charBody);
        cb->setObjectName(u"topChip"_s);
        cb->setCheckable(true);
        cb->setAutoExclusive(false);
        cb->setChecked(ci == 0);
        cb->setCursor(Qt::PointingHandCursor);
        catGroup->addButton(cb);
        connect(cb, &QPushButton::clicked, this, [rebuildPersonaVisibility, cat] { rebuildPersonaVisibility(cat); });
        catRow->addWidget(cb, ci / 5, ci % 5);
    }
    charLay->addLayout(catRow);
    rebuildPersonaVisibility(u"All"_s);
    charLay->addWidget(personaWrap);

    // Custom persona prompt editor (shown when "Custom Persona" is selected).
    charCustomPromptWrap_ = new QWidget(charBody);
    auto *cpLay = new QVBoxLayout(charCustomPromptWrap_);
    cpLay->setContentsMargins(0, 2, 0, 2);
    cpLay->setSpacing(6);
    auto *cpLbl = new QLabel(tr("CUSTOM PERSONA INSTRUCTIONS"), charCustomPromptWrap_);
    cpLbl->setObjectName(u"sectionTag"_s);
    charCustomPromptEdit_ = new QPlainTextEdit(cfg.character.customPrompt, charCustomPromptWrap_);
    charCustomPromptEdit_->setPlaceholderText(
        tr("Describe personality, tone, expertise, or roleplay instructions…"));
    charCustomPromptEdit_->setFixedHeight(74);
    auto *cpSave = new QPushButton(tr("Save Custom Persona"), charCustomPromptWrap_);
    cpSave->setObjectName(u"topChip"_s);
    cpSave->setCursor(Qt::PointingHandCursor);
    connect(cpSave, &QPushButton::clicked, this, [this] {
        Config next = controller_->config();
        next.character.persona = u"custom"_s;
        next.character.customPrompt = charCustomPromptEdit_->toPlainText().trimmed().left(2000);
        controller_->updateConfig(next);
    });
    cpLay->addWidget(cpLbl);
    cpLay->addWidget(charCustomPromptEdit_);
    cpLay->addWidget(cpSave, 0, Qt::AlignLeft);
    charCustomPromptWrap_->setVisible(cfg.character.persona == u"custom"_s);
    charLay->addWidget(charCustomPromptWrap_);

    // Mission Control Themes (strictly the 4 dark sci-fi packs: Halo, Nebula, Pulse, Eclipse).
    auto *themeTag = new QLabel(tr("MISSION CONTROL THEMES"), charBody);
    themeTag->setObjectName(u"sectionTag"_s);
    charLay->addWidget(themeTag);
    auto *themeGroup = new QButtonGroup(charBody);
    themeGroup->setExclusive(true);
    auto *themeRow = new QHBoxLayout;
    for (const ThemePack &pack : NexaThemes::all()) {
        auto *sw = new QPushButton(escapeAmp(pack.name), charBody);
        sw->setObjectName(u"themeSwatch"_s);
        sw->setCheckable(true);
        sw->setAutoExclusive(false);
        sw->setChecked(pack.id == pack_.id);
        sw->setCursor(Qt::PointingHandCursor);
        sw->setToolTip(pack.blurb);
        themeGroup->addButton(sw);
        connect(sw, &QPushButton::clicked, this, [this, id = pack.id] {
            Config next = controller_->config();
            next.ui.theme = id;
            next.ui.design = id;
            controller_->updateConfig(next);
        });
        themeRow->addWidget(sw);
    }
    charLay->addLayout(themeRow);
    charLay->addStretch(1);

    charScroll->setWidget(charBody);
    charOuter->addWidget(charScroll, 1);
    centerViewStack_->addWidget(charCard);

    // Page 2: MEMORY drawer
    auto *memCard = new QFrame(centerViewStack_);
    memCard->setObjectName(u"hudCard"_s);
    auto *memLay = new QVBoxLayout(memCard);
    memLay->setContentsMargins(16, 16, 16, 16);
    memLay->setSpacing(10);
    memLay->addLayout(makeDrawerHeader(memCard, tr("MEMORY"), tr("Remembered facts & preferences")));

    visualMemCount_ = new QLabel(memCard);
    visualMemCount_->setObjectName(u"mutedCaption"_s);
    memLay->addWidget(visualMemCount_);

    memoryList_ = new QListWidget(memCard);
    memoryList_->setObjectName(u"hudList"_s);
    memLay->addWidget(memoryList_, 1);

    auto *memAddRow = new QHBoxLayout;
    memoryInput_ = new QLineEdit(memCard);
    memoryInput_->setPlaceholderText(tr("Add a fact for Nexa to remember…"));
    auto *memAddBtn = new QPushButton(tr("Remember"), memCard);
    memAddBtn->setObjectName(u"topChip"_s);
    auto *memDelBtn = new QPushButton(tr("Remove"), memCard);
    memDelBtn->setObjectName(u"topChip"_s);
    connect(memAddBtn, &QPushButton::clicked, this, [this] {
        const QString fact = memoryInput_->text().trimmed();
        if (fact.isEmpty() || !status_.memory) return;
        if (const auto res = status_.memory->remember(fact, u"asked"_s); !res) {
            showStatus(res.error().message, true);
        }
        memoryInput_->clear();
        refreshMemoryDrawer();
    });
    connect(memDelBtn, &QPushButton::clicked, this, [this] {
        if (!status_.memory || !memoryList_->currentItem()) return;
        const QString id = memoryList_->currentItem()->data(Qt::UserRole).toString();
        if (const auto res = status_.memory->forget(id.isEmpty() ? memoryList_->currentItem()->text() : id); !res) {
            showStatus(res.error().message, true);
        }
        refreshMemoryDrawer();
    });
    memAddRow->addWidget(memoryInput_, 1);
    memAddRow->addWidget(memAddBtn);
    memAddRow->addWidget(memDelBtn);
    memLay->addLayout(memAddRow);
    centerViewStack_->addWidget(memCard);

    // Page 3: SKILLS drawer
    auto *skillsCard = new QFrame(centerViewStack_);
    skillsCard->setObjectName(u"hudCard"_s);
    auto *skLay = new QVBoxLayout(skillsCard);
    skLay->setContentsMargins(16, 16, 16, 16);
    skLay->setSpacing(10);
    skLay->addLayout(makeDrawerHeader(skillsCard, tr("SKILLS"), tr("Everyday PC capabilities")));

    auto *skGrid = new QGridLayout;
    skGrid->setSpacing(8);
    const struct SkillToggleSpec {
        QString label;
        bool SkillsConfig::*member;
    } specs[] = {
        {tr("Launch Apps"), &SkillsConfig::launchApps},
        {tr("Media Control"), &SkillsConfig::mediaControl},
        {tr("Quick Web Search"), &SkillsConfig::webSearch},
        {tr("System Checks"), &SkillsConfig::systemChecks},
        {tr("Phone && Calls"), &SkillsConfig::phoneCalls},
        {tr("Screen Awareness"), &SkillsConfig::screenAwareness},
        {tr("Files && Office"), &SkillsConfig::filesOffice},
        {tr("Admin Commands"), &SkillsConfig::adminCommands},
    };
    int idx = 0;
    for (const SkillToggleSpec &sp : specs) {
        auto *cb = new QCheckBox(sp.label, skillsCard);
        cb->setObjectName(u"skillToggle"_s);
        cb->setChecked(cfg.skills.*(sp.member));
        connect(cb, &QCheckBox::toggled, this, [this, member = sp.member](bool on) {
            Config next = controller_->config();
            next.skills.*member = on;
            controller_->updateConfig(next);
        });
        skGrid->addWidget(cb, idx / 2, idx % 2);
        ++idx;
    }
    skLay->addLayout(skGrid);
    auto *openSkillsBtn = new QPushButton(tr("Manage All Skills && MCP Connectors…"), skillsCard);
    openSkillsBtn->setObjectName(u"topChip"_s);
    connect(openSkillsBtn, &QPushButton::clicked, this, [this] { openSettings(tr("Skills")); });
    skLay->addWidget(openSkillsBtn, 0, Qt::AlignLeft);
    skLay->addStretch(1);
    centerViewStack_->addWidget(skillsCard);

    // Page 4: SETTINGS Quick Hub (links straight to Account, Providers, Voice, Remote & Calls, General)
    auto *setCard = new QFrame(centerViewStack_);
    setCard->setObjectName(u"hudCard"_s);
    auto *setLay = new QVBoxLayout(setCard);
    setLay->setContentsMargins(16, 16, 16, 16);
    setLay->setSpacing(10);
    setLay->addLayout(makeDrawerHeader(setCard, tr("SETTINGS"), tr("Account, Providers, Voice & Phone Calls")));

    settingsSummaryLabel_ = new QLabel(setCard);
    settingsSummaryLabel_->setObjectName(u"hudTile"_s);
    settingsSummaryLabel_->setWordWrap(true);
    setLay->addWidget(settingsSummaryLabel_);

    auto *setGrid = new QGridLayout;
    setGrid->setSpacing(8);
    const QList<std::pair<QString, QString>> shortcutsList = {
        {tr("Account && Licence"), tr("Account")},
        {tr("AI Providers (50+ && Sign-In)"), tr("Providers")},
        {tr("Voice && Wake Word"), tr("Voice")},
        {tr("Phone Remote && Calls"), tr("Remote")},
        {tr("Mission Agents"), tr("Mission")},
        {tr("General && Avatar"), tr("General")},
    };
    for (int i = 0; i < shortcutsList.size(); ++i) {
        auto *b = new QPushButton(shortcutsList.at(i).first, setCard);
        b->setObjectName(u"quickPrompt"_s);
        b->setCursor(Qt::PointingHandCursor);
        const QString tab = shortcutsList.at(i).second;
        connect(b, &QPushButton::clicked, this, [this, tab] { openSettings(tab); });
        setGrid->addWidget(b, i / 2, i % 2);
    }
    setLay->addLayout(setGrid);
    setLay->addStretch(1);
    centerViewStack_->addWidget(setCard);
    refreshSettingsQuickHub();

    // 4. Right Panel: VOICE | NOTES | HISTORY
    rightHudCard_ = new QFrame(this);
    rightHudCard_->setObjectName(u"hudCard"_s);
    auto *rl = new QVBoxLayout(rightHudCard_);
    rl->setContentsMargins(10, 10, 10, 10);
    rl->setSpacing(8);

    auto *tabRow = new QHBoxLayout;
    tabRow->setSpacing(4);
    rightTabStack_ = new QStackedWidget(rightHudCard_);
    const QStringList tabs = {tr("VOICE"), tr("NOTES"), tr("HISTORY")};
    for (int i = 0; i < tabs.size(); ++i) {
        auto *tb = new QPushButton(tabs.at(i), rightHudCard_);
        tb->setObjectName(u"panelTab"_s);
        tb->setCheckable(true);
        tb->setAutoExclusive(true);
        tb->setChecked(i == 0);
        tb->setCursor(Qt::PointingHandCursor);
        connect(tb, &QPushButton::clicked, this, [this, i] {
            rightTabStack_->setCurrentIndex(i);
            if (i == 1) refreshNotesTab();
            if (i == 2) refreshHistoryTab();
        });
        tabRow->addWidget(tb);
    }
    tabRow->addStretch(1);
    rl->addLayout(tabRow);
    rl->addWidget(rightTabStack_, 1);

    // Tab 0: VOICE (chatView_ + inputBar_ reparented here in rebuildCentral)
    voiceTabHost_ = new QWidget(rightTabStack_);
    rightTabStack_->addWidget(voiceTabHost_);

    // Tab 1: NOTES
    auto *notesPage = new QWidget(rightTabStack_);
    auto *nl = new QVBoxLayout(notesPage);
    nl->setContentsMargins(0, 0, 0, 0);
    nl->setSpacing(8);
    notesList_ = new QListWidget(notesPage);
    notesList_->setObjectName(u"hudList"_s);
    nl->addWidget(notesList_, 1);
    auto *nRow = new QHBoxLayout;
    noteInput_ = new QLineEdit(notesPage);
    noteInput_->setPlaceholderText(tr("Quick note…"));
    auto *nAdd = new QPushButton(tr("Add"), notesPage);
    nAdd->setObjectName(u"topChip"_s);
    auto *nDel = new QPushButton(tr("Delete"), notesPage);
    nDel->setObjectName(u"topChip"_s);
    connect(nAdd, &QPushButton::clicked, this, [this] {
        const QString body = noteInput_->text().trimmed();
        if (body.isEmpty() || !status_.notes) return;
        if (const auto res = status_.notes->add(body, true); !res) showStatus(res.error().message, true);
        noteInput_->clear();
        refreshNotesTab();
    });
    connect(nDel, &QPushButton::clicked, this, [this] {
        if (!status_.notes || !notesList_->currentItem()) return;
        if (const auto res = status_.notes->remove(notesList_->currentItem()->data(Qt::UserRole).toString()); !res) {
            showStatus(res.error().message, true);
        }
        refreshNotesTab();
    });
    nRow->addWidget(noteInput_, 1);
    nRow->addWidget(nAdd);
    nRow->addWidget(nDel);
    nl->addLayout(nRow);
    rightTabStack_->addWidget(notesPage);

    // Tab 2: HISTORY
    auto *histPage = new QWidget(rightTabStack_);
    auto *hl = new QVBoxLayout(histPage);
    hl->setContentsMargins(0, 0, 0, 0);
    hl->setSpacing(8);
    historySearch_ = new QLineEdit(histPage);
    historySearch_->setPlaceholderText(tr("Search history…"));
    connect(historySearch_, &QLineEdit::textChanged, this, &MainWindow::refreshHistoryTab);
    hl->addWidget(historySearch_);
    historyList_ = new QListWidget(histPage);
    historyList_->setObjectName(u"hudList"_s);
    hl->addWidget(historyList_, 1);
    rightTabStack_->addWidget(histPage);

    // 5. Nebula Left Icon Rail & Pulse Bottom Dock (used in Nebula / Pulse layouts)
    nebulaRail_ = new QFrame(this);
    nebulaRail_->setObjectName(u"hudCard"_s);
    nebulaRail_->setFixedWidth(74);
    auto *nrl = new QVBoxLayout(nebulaRail_);
    nrl->setContentsMargins(6, 10, 6, 10);
    nrl->setSpacing(8);
    for (const auto &[label, pageIdx] : std::initializer_list<std::pair<QString, int>>{
             {tr("Core"), 0}, {tr("Char"), 1}, {tr("Mem"), 2}, {tr("Skill"), 3}, {tr("Set"), 4}}) {
        auto *rb = new QPushButton(label, nebulaRail_);
        rb->setObjectName(u"dockCard"_s);
        rb->setCursor(Qt::PointingHandCursor);
        connect(rb, &QPushButton::clicked, this, [this, pageIdx] { openHudSection(pageIdx); });
        nrl->addWidget(rb);
    }
    nrl->addStretch(1);

    pulseDock_ = new QWidget(this);
    auto *pdl = new QHBoxLayout(pulseDock_);
    pdl->setContentsMargins(0, 0, 0, 0);
    pdl->setSpacing(8);
    for (const auto &[label, pageIdx] : std::initializer_list<std::pair<QString, int>>{
             {tr("CHARACTER"), 1}, {tr("MEMORY"), 2}, {tr("SKILLS"), 3}, {tr("SETTINGS"), 4}}) {
        auto *db = new QPushButton(label, pulseDock_);
        db->setObjectName(u"dockCard"_s);
        db->setCursor(Qt::PointingHandCursor);
        connect(db, &QPushButton::clicked, this, [this, pageIdx] { openHudSection(pageIdx); });
        pdl->addWidget(db, 1);
    }

    // 6. Floating Frameless Mini-Overlay Window
    miniOverlay_ = new MiniOverlayWindow(nullptr);
    miniOverlay_->setHotkeyBadge(tr("Hold %1").arg(formatHotkeyLabel(cfg.ui.pushToTalkKey)));
    miniOverlay_->setHandsFree(cfg.voice.wakeWord);
    connect(miniOverlay_, &MiniOverlayWindow::talkPressed, this, [this] {
        if (VoicePipeline *v = controller_->voice()) v->startListening(true);
    });
    connect(miniOverlay_, &MiniOverlayWindow::talkReleased, this, [this] {
        if (VoicePipeline *v = controller_->voice()) v->releaseHold();
    });
    connect(miniOverlay_, &MiniOverlayWindow::handsFreeToggled, this, [this](bool on) {
        Config next = controller_->config();
        if (next.voice.wakeWord == on) return;
        next.voice.wakeWord = on;
        controller_->updateConfig(next);
    });
    connect(miniOverlay_, &MiniOverlayWindow::callPhoneClicked, this, [this] {
        if (status_.callPhone) status_.callPhone();
    });
    connect(miniOverlay_, &MiniOverlayWindow::expandRequested, this, [this] { showFloating(false, true); });

    refreshMemoryDrawer();
    refreshNotesTab();
    refreshHistoryTab();
}

void MainWindow::applyAvatarFromConfig() {
    const CharacterConfig &ch = controller_->config().character;
    const AvatarLook look = avatarLookFromId(ch.avatarLook);
    const AvatarShape shape = avatarShapeFromId(ch.avatarShape);
    for (NexaCoreWidget *core : {presence_, hudCore_, charPreviewCore_, coreCard_ ? coreCard_->core() : nullptr}) {
        if (!core) continue;
        core->setAvatarShape(shape);
        core->setCustomAvatarPath(ch.customAvatarPath);
        core->setAvatarLook(look);
    }
    if (miniOverlay_) {
        miniOverlay_->setAvatarShape(shape);
        miniOverlay_->setCustomAvatarPath(ch.customAvatarPath);
        miniOverlay_->setAvatarLook(look);
    }
    if (charAvatarPathLabel_) {
        const QString summary = hudCore_ ? hudCore_->customAvatarSummary() : QString();
        charAvatarPathLabel_->setText(summary.isEmpty()
                                          ? tr("PNG/JPG/WebP (3D-shaped) or .OBJ / .STL / .GLB")
                                          : summary);
    }
    if (charActiveSummary_) {
        const PersonaSpec *pSpec = CharacterCatalog::findPersona(ch.persona);
        const AvatarSpec *aSpec = CharacterCatalog::findAvatar(ch.avatarLook);
        charActiveSummary_->setText(
            tr("Active: %1 · Persona: %2 · Avatar: %3")
                .arg(ch.customName, pSpec ? pSpec->name : ch.persona, aSpec ? aSpec->name : ch.avatarLook));
    }
    for (auto it = charAvatarBtns_.cbegin(); it != charAvatarBtns_.cend(); ++it) {
        const QSignalBlocker b(it.value());
        it.value()->setChecked(it.key() == ch.avatarLook);
    }
    for (auto it = charShapeBtns_.cbegin(); it != charShapeBtns_.cend(); ++it) {
        const QSignalBlocker b(it.value());
        it.value()->setChecked(it.key() == ch.avatarShape);
    }
    for (auto it = charPersonaBtns_.cbegin(); it != charPersonaBtns_.cend(); ++it) {
        const QSignalBlocker b(it.value());
        it.value()->setChecked(it.key() == ch.persona);
    }
    if (charNameEdit_ && !charNameEdit_->hasFocus() && charNameEdit_->text() != ch.customName) {
        charNameEdit_->setText(ch.customName);
    }
    if (charCustomPromptWrap_) charCustomPromptWrap_->setVisible(ch.persona == u"custom"_s);
    if (charCustomPromptEdit_ && !charCustomPromptEdit_->hasFocus()
        && charCustomPromptEdit_->toPlainText() != ch.customPrompt) {
        charCustomPromptEdit_->setPlainText(ch.customPrompt);
    }
}

void MainWindow::importCustomAvatar() {
    const QString file = QFileDialog::getOpenFileName(
        this, tr("Import Custom Avatar (Image or 3D Model)"), QDir::homePath(),
        tr("Avatars — Images & 3D Models (*.png *.jpg *.jpeg *.webp *.bmp *.obj *.stl *.glb);;"
           "3D Models (*.obj *.stl *.glb);;"
           "Images (*.png *.jpg *.jpeg *.webp *.bmp);;All files (*)"));
    if (file.isEmpty()) return;
    Config next = controller_->config();
    next.character.customAvatarPath = file;
    next.character.avatarLook = u"custom"_s;
    controller_->updateConfig(next);
    applyAvatarFromConfig();
}

void MainWindow::refreshBriefing() {
    if (!briefingList_) return;
    auto *lay = qobject_cast<QVBoxLayout *>(briefingList_->layout());
    if (!lay) return;
    while (QLayoutItem *item = lay->takeAt(0)) {
        if (QWidget *w = item->widget()) w->deleteLater();
        delete item;
    }
    QList<BriefingPick> picks;
    if (status_.briefing) {
        picks = status_.briefing->current().picks;
    } else {
        picks = BriefingStore::defaultBriefing().picks;
    }
    for (const BriefingPick &pick : picks) {
        QString label = u"%1\n%2"_s.arg(pick.title, pick.summary);
        label.replace(u'&', u"&&"_s);
        auto *btn = new QPushButton(label, briefingList_);
        btn->setObjectName(u"briefingPick"_s);
        btn->setCursor(Qt::PointingHandCursor);
        const QString prompt = pick.prompt.isEmpty() ? pick.title : pick.prompt;
        connect(btn, &QPushButton::clicked, this, [this, prompt] { controller_->submit(prompt); });
        lay->addWidget(btn);
    }
    lay->addStretch(1);
}

void MainWindow::refreshMemoryDrawer() {
    if (!memoryList_) return;
    memoryList_->clear();
    if (status_.memory) {
        for (const MemoryEntry &entry : status_.memory->entries()) {
            auto *it = new QListWidgetItem(entry.text, memoryList_);
            it->setData(Qt::UserRole, entry.id);
        }
    }
    if (visualMemCount_) {
        const int count = status_.visualMemory ? int(status_.visualMemory->items().size()) : 0;
        visualMemCount_->setText(tr("Visual Memories captured: %1").arg(count));
    }
}

void MainWindow::refreshNotesTab() {
    if (!notesList_ || !status_.notes) return;
    notesList_->clear();
    for (const NoteItem &n : status_.notes->items()) {
        auto *it = new QListWidgetItem(u"%1 %2"_s.arg(n.done ? u"☑"_s : u"☐"_s, n.text), notesList_);
        it->setData(Qt::UserRole, n.id);
    }
}

void MainWindow::refreshHistoryTab() {
    if (!historyList_ || !status_.history) return;
    historyList_->clear();
    const QString query = historySearch_ ? historySearch_->text().trimmed().toLower() : QString();
    for (const HistorySession &s : status_.history->sessions()) {
        const QString preview = s.messages.isEmpty() ? s.title : s.messages.last().text.left(72);
        if (!query.isEmpty() && !s.title.toLower().contains(query) && !preview.toLower().contains(query)) continue;
        historyList_->addItem(u"[%1] %2 — %3"_s.arg(s.updatedAt.toLocalTime().toString(u"HH:mm"_s),
                                                    s.title.left(40), preview));
    }
}

void MainWindow::refreshSettingsQuickHub() {
    if (!settingsSummaryLabel_) return;
    const Config &c = controller_->config();
    const QString plan = status_.account ? status_.account->plan().toUpper() : tr("FREE");
    const QString prov = controller_->providerName().isEmpty() ? tr("None") : controller_->providerName();
    const QString model = controller_->currentModel().isEmpty() ? tr("default") : controller_->currentModel();
    settingsSummaryLabel_->setText(
        tr("Account Plan: %1\nActive Provider: %2 (%3)\nTheme: %4 · Avatar: %5\nPhone Calling: %6")
            .arg(plan, prov, model, pack_.name, c.character.avatarLook,
                 c.calls.twilioEnabled ? tr("In-App + Twilio PSTN") : tr("In-App WebSocket/TLS")));
}

void MainWindow::openHudSection(int pageIndex) {
    if (!centerViewStack_) return;
    centerViewStack_->setCurrentIndex(std::clamp(pageIndex, 0, centerViewStack_->count() - 1));
    if (pageIndex == 2) refreshMemoryDrawer();
    if (pageIndex == 4) refreshSettingsQuickHub();
    if (inHud()) fitHud();
}

void MainWindow::showFloating(bool floating, bool persist) {
    floating_ = floating;
    if (persist) {
        Config next = controller_->config();
        if (next.ui.floating != floating) {
            next.ui.floating = floating;
            controller_->updateConfig(next);
        }
    }
    if (!miniOverlay_) return;
    if (floating) {
        hide();
        miniOverlay_->repositionDefault();
        miniOverlay_->show();
        miniOverlay_->raise();
    } else {
        miniOverlay_->hide();
        show();
        raise();
        activateWindow();
    }
}

bool MainWindow::isFloating() const {
    return floating_;
}

void MainWindow::setCallActive(bool active, const QString &label) {
    if (miniOverlay_) miniOverlay_->setCallActive(active, label);
    if (hudCallBtn_) {
        hudCallBtn_->setText(active ? tr("● In Call") : tr("Call Phone"));
    }
}

} // namespace nexa
