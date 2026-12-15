#include "ChatPage.h"

#include "MessageDelegate.h"
#include "remote/RemoteProtocol.h"
#include "ui/ElidedLabel.h"
#include "ui/NexaCoreWidget.h"
#include "ui/NexaDesigns.h"
#include "ui/NexaIcons.h"

#include <QApplication>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QScroller>
#include <QStyle>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr int kPresenceLarge = 156;
constexpr int kPresenceSmall = 48;
// Below this height the large presence does not fit with the line to type in and the Talk button.
constexpr int kRoomForLargePresence = 620;

void repolish(QWidget *widget) {
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
    widget->update();
}

} // namespace

ChatPage::ChatPage(QWidget *parent) : QWidget(parent), tokens_(NexaTheme::tokens(ThemeScheme::Dark)) {
    setObjectName(u"chatPage"_s);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    // The header: the brand, and a pill saying whether the PC is there.
    auto *headerBar = new QWidget(this);
    headerBar->setObjectName(u"phoneHeader"_s);
    auto *header = new QHBoxLayout(headerBar);
    header->setContentsMargins(12, 8, 10, 8);
    header->setSpacing(6);
    brandCore_ = new NexaCoreWidget(headerBar);
    brandCore_->setShowNodes(false);
    brandCore_->setDiameter(24);
    brandCore_->setAnimated(false);
    header->addWidget(brandCore_);
    auto *brand = new QLabel(tr("Nexa"), headerBar);
    brand->setObjectName(u"brandTitle"_s);
    header->addWidget(brand);
    proBadge_ = new QLabel(tr("PRO"), headerBar);
    proBadge_->setObjectName(u"phoneCallChip"_s);
    proBadge_->hide();
    header->addWidget(proBadge_);
    header->addStretch(1);
    status_ = new ElidedLabel(headerBar);
    status_->setObjectName(u"statusPill"_s);
    status_->setCursor(Qt::PointingHandCursor);
    status_->setToolTip(tr("Tap to choose route (Tailscale / Domain / ngrok / Wi-Fi / Call)"));
    status_->installEventFilter(this);
    header->addWidget(status_);
    auto *callBtn = new QPushButton(tr("Call"), headerBar);
    callBtn->setObjectName(u"phoneCallChip"_s);
    callBtn->setToolTip(tr("Start a live voice call with Nexa on your PC"));
    callBtn->setCursor(Qt::PointingHandCursor);
    connect(callBtn, &QPushButton::clicked, this, &ChatPage::callRequested);
    header->addWidget(callBtn);
    more_ = new QToolButton(headerBar);
    more_->setObjectName(u"moreButton"_s);
    more_->setCheckable(true);
    more_->setToolTip(tr("More"));
    header->addWidget(more_);
    layout->addWidget(headerBar);

    // Inline collapsible quick-action drawer (avoids top-level QMenu popup windows, which
    // crash Qt 6 Android QRhiGles2 because Android Activities own a single EGLSurface).
    quickMenu_ = new QFrame(this);
    quickMenu_->setObjectName(u"phoneQuickMenu"_s);
    auto *qmLayout = new QVBoxLayout(quickMenu_);
    qmLayout->setContentsMargins(12, 8, 12, 10);
    qmLayout->setSpacing(6);
    const auto addMenuBtn = [&](const QString &label, auto signalFn) {
        auto *btn = new QPushButton(label, quickMenu_);
        btn->setObjectName(u"topChip"_s);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setMinimumHeight(38);
        connect(btn, &QPushButton::clicked, this, [this, signalFn] {
            quickMenu_->hide();
            more_->setChecked(false);
            (this->*signalFn)();
        });
        qmLayout->addWidget(btn);
    };
    addMenuBtn(tr("Set as Default Digital Assistant…"), &ChatPage::defaultAssistantRequested);
    addMenuBtn(tr("Phone Screen Control (Accessibility)…"), &ChatPage::accessibilityRequested);
    addMenuBtn(tr("Connect, Routes & On-Device AI…"), &ChatPage::connectRequested);
    addMenuBtn(tr("Start Live Voice Call"), &ChatPage::callRequested);
    addMenuBtn(tr("Last Call Summary"), &ChatPage::summaryRequested);
    addMenuBtn(tr("Pair with a PC…"), &ChatPage::pairRequested);
    addMenuBtn(tr("Forget this PC"), &ChatPage::forgetRequested);
    quickMenu_->hide();
    layout->addWidget(quickMenu_);
    connect(more_, &QToolButton::toggled, quickMenu_, &QWidget::setVisible);

    // Quick Controls strip: Screen Sharing, Camera Sharing/Vision, and Hardcore Lock right from Android.
    controlsBar_ = new QWidget(this);
    controlsBar_->setObjectName(u"phoneControlsBar"_s);
    auto *ctrlRow = new QHBoxLayout(controlsBar_);
    ctrlRow->setContentsMargins(12, 4, 12, 6);
    ctrlRow->setSpacing(6);
    const auto makeCtrlBtn = [&](const QString &label, const QString &tip, const QString &ctrlKey) {
        auto *btn = new QPushButton(label, controlsBar_);
        btn->setObjectName(u"topChip"_s);
        btn->setCheckable(true);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setMinimumHeight(32);
        btn->setToolTip(tip);
        connect(btn, &QPushButton::clicked, this, [this, btn, ctrlKey] {
            emit pcControlToggled(ctrlKey, btn->isChecked());
        });
        ctrlRow->addWidget(btn, 1);
        return btn;
    };
    screenToggle_ = makeCtrlBtn(tr("Screen"), tr("Share screen (toggles PC Screen Share when paired, or reads phone screen)"),
                                u"screen"_s);
    cameraToggle_ = makeCtrlBtn(tr("Camera"), tr("Share camera (toggles PC Camera Share when paired, or snaps phone camera)"),
                                u"camera"_s);
    hardcoreToggle_ = makeCtrlBtn(tr("Hardcore"), tr("Toggle PC Hardcore keyboard/mouse lock from this phone"),
                                  u"hardcore"_s);
    layout->addWidget(controlsBar_);

    // The presence: the core and the state's name, never colour alone.
    presence_ = new QWidget(this);
    presence_->setObjectName(u"presence"_s);
    presenceLayout_ = new QBoxLayout(QBoxLayout::TopToBottom, presence_);
    presenceLayout_->setContentsMargins(16, 8, 16, 12);
    presenceLayout_->setSpacing(10);
    core_ = new NexaCoreWidget(presence_);
    core_->setObjectName(u"core"_s);
    core_->setShowNodes(true);
    core_->setDiameter(kPresenceLarge);
    presenceText_ = new QWidget(presence_);
    auto *textLayout = new QVBoxLayout(presenceText_);
    textLayout->setContentsMargins(0, 0, 0, 0);
    textLayout->setSpacing(2);
    title_ = new QLabel(presenceText_);
    title_->setObjectName(u"stateTitle"_s);
    hint_ = new QLabel(presenceText_);
    hint_->setObjectName(u"stateHint"_s);
    hint_->setWordWrap(true);
    textLayout->addWidget(title_);
    textLayout->addWidget(hint_);
    presenceLayout_->addWidget(core_, 0, Qt::AlignHCenter);
    presenceLayout_->addWidget(presenceText_);
    layout->addWidget(presence_);

    // Hardcore mode on the PC: its keyboard and mouse are locked, and this phone is a way to end it.
    lockBar_ = new QFrame(this);
    lockBar_->setObjectName(u"lockBar"_s);
    auto *lockRow = new QHBoxLayout(lockBar_);
    lockRow->setContentsMargins(12, 10, 12, 10);
    lockRow->setSpacing(10);
    lockText_ = new QLabel(lockBar_);
    lockText_->setObjectName(u"lockText"_s);
    lockText_->setWordWrap(true);
    lockText_->setTextFormat(Qt::PlainText);
    lockRow->addWidget(lockText_, 1);
    unlock_ = new QPushButton(tr("Unlock PC"), lockBar_);
    unlock_->setObjectName(u"unlockButton"_s);
    lockRow->addWidget(unlock_);
    lockBar_->hide();
    auto *lockMargin = new QHBoxLayout;
    lockMargin->setContentsMargins(16, 8, 16, 0);
    lockMargin->addWidget(lockBar_);
    layout->addLayout(lockMargin);
    connect(unlock_, &QPushButton::clicked, this, [this] {
        unlock_->setEnabled(false);
        emit unlockRequested();
    });

    approvals_ = new QWidget(this);
    approvals_->setObjectName(u"approvals"_s);
    approvalsLayout_ = new QVBoxLayout(approvals_);
    approvalsLayout_->setContentsMargins(16, 8, 16, 0);
    approvalsLayout_->setSpacing(8);
    approvals_->hide();
    layout->addWidget(approvals_);

    messages_ = new QListWidget(this);
    messages_->setObjectName(u"messages"_s);
    delegate_ = new MessageDelegate(messages_);
    messages_->setItemDelegate(delegate_);
    messages_->setResizeMode(QListView::Adjust);     // bubbles re-wrap when the width changes
    messages_->setSelectionMode(QAbstractItemView::NoSelection);
    messages_->setFocusPolicy(Qt::NoFocus);
    messages_->setSpacing(2);
    messages_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    messages_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    QScroller::grabGesture(messages_->viewport(), QScroller::TouchGesture);
    layout->addWidget(messages_, 1);

    fileStrip_ = new QWidget(this);
    fileStrip_->setObjectName(u"fileStrip"_s);
    fileChips_ = new QHBoxLayout(fileStrip_);
    fileChips_->setContentsMargins(16, 4, 16, 0);
    fileChips_->setSpacing(6);
    fileChips_->addStretch(1);
    fileStrip_->hide();
    layout->addWidget(fileStrip_);

    auto *composer = new QWidget(this);
    composer->setObjectName(u"phoneComposer"_s);
    auto *bottom = new QHBoxLayout(composer);
    bottom->setContentsMargins(12, 8, 12, 8);
    bottom->setSpacing(8);
    attach_ = new QToolButton(composer);
    attach_->setObjectName(u"attach"_s);
    attach_->setToolTip(tr("Attach files"));
    attach_->setAccessibleName(tr("Attach files"));
    attach_->setIconSize(QSize(20, 20));
    attach_->setCursor(Qt::PointingHandCursor);
    bottom->addWidget(attach_);
    cameraSnap_ = new QToolButton(composer);
    cameraSnap_->setObjectName(u"cameraSnap"_s);
    cameraSnap_->setToolTip(tr("Snap phone camera photo and ask Nexa"));
    cameraSnap_->setAccessibleName(tr("Camera snapshot"));
    cameraSnap_->setIconSize(QSize(20, 20));
    cameraSnap_->setCursor(Qt::PointingHandCursor);
    bottom->addWidget(cameraSnap_);
    input_ = new QLineEdit(composer);
    input_->setObjectName(u"phoneInput"_s);
    input_->setPlaceholderText(tr("Type a request"));
    input_->setClearButtonEnabled(true);
    bottom->addWidget(input_, 1);
    send_ = new QToolButton(composer);
    send_->setObjectName(u"send"_s);
    send_->setToolTip(tr("Send"));
    send_->setAccessibleName(tr("Send"));
    send_->setIconSize(QSize(22, 22));
    send_->setCursor(Qt::PointingHandCursor);
    bottom->addWidget(send_);
    layout->addWidget(composer);

    // Talk: the core again. Tap to listen until the pause; hold for push-to-talk.
    talkRow_ = new QWidget(this);
    auto *talkLayout = new QVBoxLayout(talkRow_);
    talkLayout->setContentsMargins(16, 4, 16, 14);
    talkLayout->setSpacing(6);
    talk_ = new NexaCoreButton(talkRow_);
    talk_->setObjectName(u"talk"_s);
    talk_->setDiameter(76);
    talk_->setAnimated(false);  // only animate while recording so mobile CPU stays cool and snappy
    talk_->setAccessibleName(tr("Talk"));
    talkHint_ = new QLabel(tr("Tap to talk. Hold for push-to-talk."), talkRow_);
    talkHint_->setObjectName(u"talkHint"_s);
    talkLayout->addWidget(talk_, 0, Qt::AlignHCenter);
    talkLayout->addWidget(talkHint_, 0, Qt::AlignHCenter);
    talkRow_->hide();      // until Nexa says it can hear
    layout->addWidget(talkRow_);

    connect(attach_, &QToolButton::clicked, this, &ChatPage::chooseFiles);
    connect(cameraSnap_, &QToolButton::clicked, this, &ChatPage::phoneCameraSnapRequested);
    connect(send_, &QToolButton::clicked, this, &ChatPage::submit);
    connect(input_, &QLineEdit::returnPressed, this, &ChatPage::submit);
    connect(talk_, &NexaCoreButton::pressed, this, &ChatPage::talkPressed);
    connect(talk_, &NexaCoreButton::released, this, &ChatPage::talkReleased);

    replyLayoutTimer_.setSingleShot(true);
    replyLayoutTimer_.setInterval(75);
    connect(&replyLayoutTimer_, &QTimer::timeout, this, [this] {
        messages_->doItemsLayout();
        messages_->scrollToBottom();
    });

    refreshIcons();
    layoutPresence();
    setCore(CoreMode::Offline, NoNode, tr("Not connected to the PC."));
}

bool ChatPage::eventFilter(QObject *watched, QEvent *event) {
    if (watched == status_ && event && event->type() == QEvent::MouseButtonRelease) {
        emit connectRequested();
        return true;
    }
    return QWidget::eventFilter(watched, event);
}

void ChatPage::setScheme(ThemeScheme scheme) {
    tokens_ = NexaTheme::tokens(scheme);
    delegate_->setTokens(tokens_);
    refreshIcons();
    setCore(mode_, NoNode, hint_->text());
}

void ChatPage::applyRemoteTheme(const remote::ThemeStyle &style) {
    const auto parseColor = [](const QString &hex, QColor &target) {
        if (const QColor c = QColor::fromString(hex); c.isValid()) target = c;
    };
    parseColor(style.ground, tokens_.ground);
    parseColor(style.panel, tokens_.panel);
    parseColor(style.panelRaised, tokens_.panelRaised);
    parseColor(style.line, tokens_.line);
    parseColor(style.text, tokens_.text);
    parseColor(style.muted, tokens_.muted);
    parseColor(style.idle, tokens_.idle);
    parseColor(style.wake, tokens_.wake);
    parseColor(style.listen, tokens_.listen);
    parseColor(style.stt, tokens_.stt);
    parseColor(style.think, tokens_.think);
    parseColor(style.act, tokens_.act);
    parseColor(style.speak, tokens_.speak);
    parseColor(style.fast, tokens_.fast);
    parseColor(style.error, tokens_.error);
    parseColor(style.onAccent, tokens_.onAccent);

    const BubbleStyle bubbles = style.bubbleStyle == u"lines"_s ? BubbleStyle::Lines
                              : style.bubbleStyle == u"cards"_s ? BubbleStyle::Cards
                                                                : BubbleStyle::Bubbles;
    const FontFace face = style.fontFace == u"mono"_s  ? FontFace::Mono
                        : style.fontFace == u"serif"_s ? FontFace::Serif
                                                       : FontFace::Sans;
    const int radius = std::clamp(style.radius, 0, 22);
    delegate_->setTokens(tokens_);
    delegate_->setDesign(bubbles, radius, face);

    DesignSpec design = NexaDesigns::resolve(style.designId.isEmpty() ? u"halo"_s : style.designId);
    design.bubbles = bubbles;
    design.font = face;
    design.radius = radius;
    if (auto *app = qobject_cast<QApplication *>(QCoreApplication::instance())) {
        NexaTheme::apply(app, tokens_, CoreStyle::Classic, design);
    }
    setStyleSheet(u"QWidget#chatPage, QListWidget#messages { background-color: %1; }"_s.arg(tokens_.ground.name()));

    for (NexaCoreWidget *c : {brandCore_, core_, static_cast<NexaCoreWidget *>(talk_)}) {
        if (!c) continue;
        c->setGroundColor(tokens_.ground);
        c->setPanelColor(tokens_.panel);
        c->setLineColor(tokens_.line);
        c->setTextColor(tokens_.text);
        c->setMutedColor(tokens_.muted);
        c->setIdleColor(tokens_.idle);
        c->setWakeColor(tokens_.wake);
        c->setListenColor(tokens_.listen);
        c->setSttColor(tokens_.stt);
        c->setThinkColor(tokens_.think);
        c->setActColor(tokens_.act);
        c->setSpeakColor(tokens_.speak);
        c->setFastColor(tokens_.fast);
        c->setErrorColor(tokens_.error);
    }
    if (core_) {
        if (!style.avatarLook.isEmpty()) core_->setAvatarLook(avatarLookFromId(style.avatarLook));
        if (!style.avatarShape.isEmpty()) core_->setAvatarShape(avatarShapeFromId(style.avatarShape));
        if (style.avatarLook != u"custom"_s) core_->setCustomAvatarPixmap({});
    }
    refreshIcons();
    setCore(mode_, NoNode, hint_->text());
    presenceLaidOut_ = false;
    layoutPresence();
}

void ChatPage::setCustomAvatarPixmap(const QPixmap &pixmap) {
    if (core_) core_->setCustomAvatarPixmap(pixmap);
}

void ChatPage::refreshIcons() {
    if (attach_) attach_->setIcon(NexaIcons::icon(NexaIcons::Kind::Attach, tokens_.muted, 22));
    if (cameraSnap_) cameraSnap_->setIcon(NexaIcons::icon(NexaIcons::Kind::Camera, tokens_.muted, 20));
    send_->setIcon(NexaIcons::icon(busy_ ? NexaIcons::Kind::Stop : NexaIcons::Kind::Send,
                                   busy_ ? tokens_.ground : tokens_.onAccent, 24));
    more_->setIcon(NexaIcons::icon(NexaIcons::Kind::More, tokens_.muted, 20));
}

void ChatPage::setPcControls(const remote::PcControls &controls, bool pcOnline) {
    if (screenToggle_) {
        const QSignalBlocker b(screenToggle_);
        screenToggle_->setChecked(pcOnline && controls.screenShared);
        screenToggle_->setText(pcOnline ? (controls.screenShared ? tr("● Screen") : tr("Screen"))
                                        : tr("Phone Screen"));
    }
    if (cameraToggle_) {
        const QSignalBlocker b(cameraToggle_);
        cameraToggle_->setChecked(pcOnline && controls.cameraShared);
        cameraToggle_->setText(pcOnline ? (controls.cameraShared ? tr("● Camera") : tr("Camera"))
                                        : tr("Phone Cam"));
    }
    if (hardcoreToggle_) {
        const QSignalBlocker b(hardcoreToggle_);
        const bool active = pcOnline && (controls.hardcoreSwitch || controls.hardcoreLocked);
        hardcoreToggle_->setChecked(active);
        hardcoreToggle_->setEnabled(pcOnline);
        hardcoreToggle_->setText(controls.hardcoreLocked && pcOnline ? tr("🔒 Locked")
                                 : active                            ? tr("🔒 Hardcore")
                                                                     : tr("Hardcore"));
    }
}

void ChatPage::setProBadge(bool pro, const QString &plan) {
    if (!proBadge_) return;
    if (!pro) {
        proBadge_->hide();
        return;
    }
    const QString label = plan.compare(u"team"_s, Qt::CaseInsensitive) == 0 ? tr("✦ TEAM") : tr("✦ PRO");
    proBadge_->setText(label);
    proBadge_->show();
}

void ChatPage::setStatus(const QString &text, Status status) {
    QColor dot;
    switch (status) {
    case Status::Ok: dot = tokens_.wake; break;
    case Status::Warn: dot = tokens_.act; break;
    case Status::Recording: dot = tokens_.listen; break;
    case Status::Plain: dot = tokens_.muted; break;
    }
    status_->setElidedText(text, u"<span style=\"color:%1\">●</span>&nbsp; "_s.arg(dot.name()));
}

void ChatPage::setCore(CoreMode mode, CoreNodes nodes, const QString &hint) {
    mode_ = mode;
    core_->setMode(mode);
    core_->setLitNodes(nodes);
    talk_->setMode(mode);
    brandCore_->setMode(mode);
    title_->setText(mode == CoreMode::Idle ? tr("Ready") : mode == CoreMode::WakeWord ? tr("Wake word on") : coreModeName(mode));
    const QString colHex = core_->colorFor(mode).name();
    if (lastTitleColor_ != colHex) {
        lastTitleColor_ = colHex;
        title_->setStyleSheet(u"color: %1;"_s.arg(colHex));
    }
    hint_->setText(hint);
}

void ChatPage::setLevel(double level) {
    core_->setLevel(level);
    talk_->setLevel(level);
}

void ChatPage::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    layoutPresence();
}

void ChatPage::layoutPresence() {
    const bool compact = messages_->count() > 0 || (height() > 0 && height() < kRoomForLargePresence);
    if (presenceLaidOut_ && compact == compact_) return;
    presenceLaidOut_ = true;
    compact_ = compact;
    presenceLayout_->setDirection(compact ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
    presenceLayout_->setContentsMargins(16, compact ? 4 : 8, 16, compact ? 8 : 12);
    presenceLayout_->setSpacing(compact ? 14 : 10);
    if (!compact && core_ && core_->avatarLook() != AvatarLook::Core && core_->avatarShape() == AvatarShape::Full) {
        const int w = width() > 0 ? std::clamp(width() - 48, 210, 310) : 240;
        const int h = height() > 0 ? std::clamp(int(height() * 0.42), 230, 360) : 280;
        core_->setDiameter(0);
        core_->setFixedSize(w, h);
    } else {
        core_->setDiameter(compact ? kPresenceSmall : kPresenceLarge);
    }
    presenceLayout_->setAlignment(core_, compact ? Qt::AlignVCenter : Qt::AlignHCenter);
    title_->setAlignment(compact ? Qt::AlignLeft : Qt::AlignHCenter);
    hint_->setAlignment(compact ? Qt::AlignLeft : Qt::AlignHCenter);
    QFont titleFont = NexaTheme::scaled(font(), compact ? 1.25 : 1.7);
    titleFont.setBold(true);
    title_->setFont(titleFont);
    presence_->setProperty("compact", compact);
    repolish(presence_);
}

void ChatPage::addMessage(Kind kind, const QString &text, const QString &attachments) {
    const QString shown = attachments.isEmpty() ? text : (text + u"\n📎 "_s + attachments);
    auto *item = new QListWidgetItem(shown);
    item->setData(MessageDelegate::KindRole, static_cast<int>(kind));
    messages_->addItem(item);
    messages_->scrollToBottom();
    if (kind == Kind::Nexa) reply_ = item;
    layoutPresence();
}

void ChatPage::chooseFiles() {
    // Non-modal QFileDialog::open() avoids nested event-loop ANRs on Android and lets SAF launch cleanly.
    auto *dialog = new QFileDialog(this, tr("Attach files"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setFileMode(QFileDialog::ExistingFiles);
    connect(dialog, &QFileDialog::filesSelected, this, &ChatPage::addPendingFiles);
    dialog->open();
}

void ChatPage::addPendingFiles(const QStringList &paths) {
    for (const QString &path : paths) {
        if (pendingFiles_.size() >= 8) break;
        if (path.isEmpty() || pendingFiles_.contains(path)) continue;
        pendingFiles_.append(path);
    }
    refreshFileStrip();
}

void ChatPage::clearPendingFiles() {
    pendingFiles_.clear();
    refreshFileStrip();
}

void ChatPage::refreshFileStrip() {
    while (fileChips_->count() > 1) {
        QLayoutItem *item = fileChips_->takeAt(0);
        delete item->widget();
        delete item;
    }
    for (int i = 0; i < pendingFiles_.size(); ++i) {
        const QString &path = pendingFiles_.at(i);
        QString name = QFileInfo(path).fileName();
        if (name.isEmpty()) name = QUrl(path).fileName();
        if (name.isEmpty()) name = path;
        auto *chip = new QToolButton(fileStrip_);
        chip->setObjectName(u"attachmentChip"_s);
        chip->setText(u"📎 %1 ×"_s.arg(name));
        chip->setToolTip(tr("Remove %1").arg(name));
        connect(chip, &QToolButton::clicked, this, [this, i] {
            if (i >= 0 && i < pendingFiles_.size()) {
                pendingFiles_.removeAt(i);
                refreshFileStrip();
            }
        });
        fileChips_->insertWidget(fileChips_->count() - 1, chip);
    }
    fileStrip_->setVisible(!pendingFiles_.isEmpty());
}

void ChatPage::appendReply(const QString &text) {
    if (!reply_) {
        addMessage(Kind::Nexa, text);
        return;
    }
    reply_->setText(reply_->text() + text);
    // Coalesce expensive full list relayouts across streamed tokens to prevent mobile frame drops.
    if (!replyLayoutTimer_.isActive()) replyLayoutTimer_.start();
}

void ChatPage::endReply() {
    if (replyLayoutTimer_.isActive()) {
        replyLayoutTimer_.stop();
        messages_->doItemsLayout();
        messages_->scrollToBottom();
    }
    reply_ = nullptr;
}

void ChatPage::setBusy(bool busy) {
    busy_ = busy;
    send_->setIcon(NexaIcons::icon(busy ? NexaIcons::Kind::Stop : NexaIcons::Kind::Send,
                                   busy ? tokens_.ground : tokens_.onAccent, 24));
    send_->setToolTip(busy ? tr("Stop") : tr("Send"));
    send_->setProperty("busy", busy);
    repolish(send_);
}

void ChatPage::setVoiceAvailable(bool available) {
    talkRow_->setVisible(available);
}

void ChatPage::setRecording(bool recording) {
    if (talk_) talk_->setAnimated(recording);
    talkHint_->setText(recording ? tr("Listening… let go, or tap, to send") : tr("Tap to talk. Hold for push-to-talk."));
}

void ChatPage::clear() {
    replyLayoutTimer_.stop();
    messages_->clear();
    reply_ = nullptr;
    layoutPresence();
}

void ChatPage::submit() {
    if (busy_) {
        emit cancelRequested();
        return;
    }
    const QString text = input_->text().trimmed();
    if (text.isEmpty() && pendingFiles_.isEmpty()) return;
    if (!pendingFiles_.isEmpty()) {
        const QStringList files = std::exchange(pendingFiles_, {});
        refreshFileStrip();
        input_->clear();
        emit askWithFilesRequested(text.isEmpty() ? tr("Look at what I attached.") : text, files);
        return;
    }
    input_->clear();
    emit askRequested(text);
}

void ChatPage::setLocked(bool locked, const QString &text) {
    lockText_->setText(text.isEmpty() ? tr("Your PC's keyboard and mouse are locked.") : text);
    unlock_->setEnabled(true);
    lockBar_->setVisible(locked);
}

void ChatPage::addApproval(quint64 id, const QString &agent, const QString &tool, const QString &question) {
    if (id == 0) return;
    for (const QFrame *card : approvals_->findChildren<QFrame *>(u"approvalCard"_s, Qt::FindDirectChildrenOnly)) {
        if (card->property("approvalId").toULongLong() == id) return;       // shown already
    }
    auto *card = new QFrame(approvals_);
    card->setObjectName(u"approvalCard"_s);
    card->setProperty("approvalId", QVariant::fromValue(id));
    auto *column = new QVBoxLayout(card);
    column->setContentsMargins(12, 10, 12, 10);
    column->setSpacing(6);
    auto *title = new QLabel(tr("%1 needs you · %2").arg(agent.isEmpty() ? tr("A task") : agent, tool), card);
    title->setObjectName(u"approvalTitle"_s);
    title->setTextFormat(Qt::PlainText);
    auto *text = new QLabel(question, card);
    text->setWordWrap(true);
    text->setTextFormat(Qt::PlainText);
    column->addWidget(title);
    column->addWidget(text);
    auto *row = new QHBoxLayout;
    row->setSpacing(8);
    auto *approve = new QPushButton(tr("Approve"), card);
    approve->setObjectName(u"approve"_s);
    auto *deny = new QPushButton(tr("Deny"), card);
    deny->setObjectName(u"deny"_s);
    row->addWidget(approve, 1);
    row->addWidget(deny, 1);
    column->addLayout(row);
    for (auto [button, allow] : {std::pair{approve, true}, std::pair{deny, false}}) {
        connect(button, &QPushButton::clicked, this, [this, approve, deny, id, allow = allow] {
            approve->setEnabled(false);
            deny->setEnabled(false);
            emit approvalAnswered(id, allow);
        });
    }
    approvalsLayout_->addWidget(card);
    approvals_->show();
}

void ChatPage::settleApproval(quint64 id) {
    bool waiting = false;
    for (QFrame *card : approvals_->findChildren<QFrame *>(u"approvalCard"_s, Qt::FindDirectChildrenOnly)) {
        if (card->property("approvalId").toULongLong() != id) {
            waiting = true;
            continue;
        }
        // Later: this may be the card whose button was just pressed.
        card->setObjectName(QString());
        card->hide();
        card->deleteLater();
    }
    approvals_->setVisible(waiting);
}

void ChatPage::clearApprovals() {
    for (QFrame *card : approvals_->findChildren<QFrame *>(u"approvalCard"_s, Qt::FindDirectChildrenOnly)) delete card;
    approvals_->hide();
}

} // namespace nexa
