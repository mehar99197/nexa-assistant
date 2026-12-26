#include "ChatPage.h"

#include "MessageDelegate.h"
#include "core/agent/Persona.h"
#include "remote/RemoteProtocol.h"
#include "ui/ElidedLabel.h"
#include "ui/NexaCoreWidget.h"
#include "ui/NexaDesigns.h"
#include "ui/NexaIcons.h"

#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QScrollArea>
#include <QScroller>
#include <QScrollerProperties>
#include <QStackedWidget>
#include <QStyle>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr int kPresenceLarge = 200;
constexpr int kPresenceSmall = 56;
// Below this height the large presence does not fit with the line to type in and the Talk button.
constexpr int kRoomForLargePresence = 640;

void repolish(QWidget *widget) {
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
    widget->update();
}

} // namespace

ChatPage::ChatPage(QWidget *parent) : QWidget(parent), tokens_(NexaTheme::tokens(ThemeScheme::Dark)) {
    auto *outerLayout = new QVBoxLayout(this);
    outerLayout->setContentsMargins(0, 0, 0, 0);
    outerLayout->setSpacing(0);

    chatView_ = new QWidget(this);
    outerLayout->addWidget(chatView_);

    views_ = new QStackedWidget(this);
    views_->hide();
    outerLayout->addWidget(views_);

    auto *layout = new QVBoxLayout(chatView_);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    // The header: the brand, and a pill saying whether the PC is there.
    // Every header widget carries an explicit compact stylesheet / positive minimumWidth (remember:
    // setMinimumWidth(0) is the unset sentinel in Qt's qSmartMinSize and falls back to minimumSizeHint()),
    // so the row stays well inside 360 px even when Hub shows a running/timers badge and Live is active.
    auto *header = new QHBoxLayout;
    header->setContentsMargins(12, 10, 8, 6);
    header->setSpacing(4);
    brandCore_ = new NexaCoreWidget(chatView_);
    brandCore_->setShowNodes(false);
    brandCore_->setDiameter(26);
    brandCore_->setAnimated(false);
    header->addWidget(brandCore_);
    auto *brand = new QLabel(tr("Nexa"), chatView_);
    brand->setObjectName(u"brandTitle"_s);
    header->addWidget(brand);
    header->addStretch();
    status_ = new ElidedLabel(chatView_);
    status_->setObjectName(u"statusPill"_s);
    status_->setMinimumWidth(42);
    status_->setStyleSheet(u"QLabel#statusPill { padding: 4px 8px; }"_s);
    header->addWidget(status_);
    constexpr auto kHeaderPillButtonCss =
        "QPushButton#%1 { min-width: 0px; padding: 4px 8px; min-height: 34px; border-radius: 10px; font-weight: 700; }"_L1;
    hubButton_ = new QPushButton(tr("Hub"), chatView_);
    hubButton_->setObjectName(u"hubButton"_s);
    hubButton_->setStyleSheet(QString(kHeaderPillButtonCss).arg(u"hubButton"_s));
    hubButton_->setToolTip(tr("Chats, Mission Control & Timers"));
    connect(hubButton_, &QPushButton::clicked, this, [this] { openHub(0); });
    header->addWidget(hubButton_);
    liveButton_ = new QPushButton(tr("Live"), chatView_);
    liveButton_->setObjectName(u"liveButton"_s);
    liveButton_->setCheckable(true);
    liveButton_->setStyleSheet(QString(kHeaderPillButtonCss).arg(u"liveButton"_s));
    liveButton_->setToolTip(tr("Open Nexa Live Mode"));
    connect(liveButton_, &QPushButton::clicked, this, &ChatPage::liveRequested);
    header->addWidget(liveButton_);
    more_ = new QToolButton(chatView_);
    more_->setObjectName(u"moreButton"_s);
    more_->setToolTip(tr("More"));
    // In-window scrollable drawer instead of QMenu popup: Qt 6.8 Android QMenu creates a secondary
    // QtWindow (QtTextureView) whose touch coordinates break on mobile.
    connect(more_, &QToolButton::clicked, this, [this] {
        if (views_ && moreSheet_) {
            if (chatView_) chatView_->hide();
            views_->setCurrentWidget(moreSheet_);
            views_->show();
        }
    });
    header->addWidget(more_);
    layout->addLayout(header);

    // The presence: the core and the state's name, never colour alone.
    presence_ = new QWidget(chatView_);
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
    hint_->setMinimumWidth(40);
    textLayout->addWidget(title_);
    textLayout->addWidget(hint_);
    presenceLayout_->addWidget(core_, 0, Qt::AlignHCenter);
    presenceLayout_->addWidget(presenceText_);
    layout->addWidget(presence_);

    // Hardcore mode on the PC: its keyboard and mouse are locked, and this phone is a way to end it.
    lockBar_ = new QFrame(chatView_);
    lockBar_->setObjectName(u"lockBar"_s);
    auto *lockRow = new QHBoxLayout(lockBar_);
    lockRow->setContentsMargins(12, 10, 12, 10);
    lockRow->setSpacing(10);
    lockText_ = new QLabel(lockBar_);
    lockText_->setObjectName(u"lockText"_s);
    lockText_->setWordWrap(true);
    lockText_->setMinimumWidth(40);
    lockText_->setTextFormat(Qt::PlainText);
    lockRow->addWidget(lockText_, 1);
    unlock_ = new QPushButton(tr("Unlock PC"), lockBar_);
    unlock_->setObjectName(u"unlockButton"_s);
    unlock_->setStyleSheet(u"QPushButton#unlockButton { min-width: 0px; padding: 6px 12px; }"_s);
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

    // Proactive timer / reminder / watcher alert banner synced from the PC.
    proactiveAlertBar_ = new QFrame(chatView_);
    proactiveAlertBar_->setObjectName(u"proactiveAlertBar"_s);
    auto *alertRow = new QHBoxLayout(proactiveAlertBar_);
    alertRow->setContentsMargins(12, 8, 12, 8);
    alertRow->setSpacing(10);
    proactiveAlertLabel_ = new QLabel(proactiveAlertBar_);
    proactiveAlertLabel_->setObjectName(u"proactiveAlertLabel"_s);
    proactiveAlertLabel_->setWordWrap(true);
    proactiveAlertLabel_->setMinimumWidth(40);
    proactiveAlertLabel_->setTextFormat(Qt::PlainText);
    alertRow->addWidget(proactiveAlertLabel_, 1);
    auto *dismissAlert = new QPushButton(tr("Dismiss"), proactiveAlertBar_);
    dismissAlert->setObjectName(u"dismissProactiveAlert"_s);
    dismissAlert->setStyleSheet(u"QPushButton#dismissProactiveAlert { min-width: 0px; padding: 6px 10px; }"_s);
    connect(dismissAlert, &QPushButton::clicked, this, &ChatPage::dismissProactiveAlert);
    alertRow->addWidget(dismissAlert);
    proactiveAlertBar_->hide();
    auto *alertMargin = new QHBoxLayout;
    alertMargin->setContentsMargins(16, 6, 16, 0);
    alertMargin->addWidget(proactiveAlertBar_);
    layout->addLayout(alertMargin);

    approvals_ = new QWidget(chatView_);
    approvals_->setObjectName(u"approvals"_s);
    approvalsLayout_ = new QVBoxLayout(approvals_);
    approvalsLayout_->setContentsMargins(16, 8, 16, 0);
    approvalsLayout_->setSpacing(8);
    approvals_->hide();
    layout->addWidget(approvals_);

    messages_ = new QListWidget(chatView_);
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
    {
        QScroller *sc = QScroller::scroller(messages_->viewport());
        QScrollerProperties props = sc->scrollerProperties();
        props.setScrollMetric(QScrollerProperties::MousePressEventDelay, 0.05);
        props.setScrollMetric(QScrollerProperties::DragStartDistance, 0.008);
        sc->setScrollerProperties(props);
    }
    layout->addWidget(messages_, 1);

    replyLayoutTimer_.setSingleShot(true);
    replyLayoutTimer_.setInterval(60); // coalesce streamed token relayouts to <= 16 Hz
    connect(&replyLayoutTimer_, &QTimer::timeout, this, &ChatPage::flushReplyLayout);

    fileStrip_ = new QWidget(chatView_);
    fileStrip_->setObjectName(u"fileStrip"_s);
    fileChips_ = new QHBoxLayout(fileStrip_);
    fileChips_->setContentsMargins(12, 4, 12, 0);
    fileChips_->setSpacing(4);
    fileChips_->addStretch(1);
    fileStrip_->hide();
    layout->addWidget(fileStrip_);

    auto *bottom = new QHBoxLayout;
    bottom->setContentsMargins(16, 8, 16, 8);
    bottom->setSpacing(10);
    attach_ = new QToolButton(chatView_);
    attach_->setObjectName(u"attach"_s);
    attach_->setToolTip(tr("Attach files"));
    attach_->setAccessibleName(tr("Attach files"));
    attach_->setIconSize(QSize(22, 22));
    bottom->addWidget(attach_);
    input_ = new QLineEdit(chatView_);
    input_->setObjectName(u"phoneInput"_s);
    input_->setMinimumWidth(40);
    input_->setPlaceholderText(tr("Type a request"));
    input_->setClearButtonEnabled(true);
    bottom->addWidget(input_, 1);
    send_ = new QToolButton(chatView_);
    send_->setObjectName(u"send"_s);
    send_->setToolTip(tr("Send"));
    send_->setAccessibleName(tr("Send"));
    send_->setIconSize(QSize(24, 24));
    bottom->addWidget(send_);
    layout->addLayout(bottom);

    // Talk: the core again. Tap to listen until the pause; hold for push-to-talk.
    talkRow_ = new QWidget(chatView_);
    auto *talkLayout = new QVBoxLayout(talkRow_);
    talkLayout->setContentsMargins(16, 4, 16, 14);
    talkLayout->setSpacing(6);
    talk_ = new NexaCoreButton(talkRow_);
    talk_->setObjectName(u"talk"_s);
    talk_->setDiameter(76);
    talk_->setAnimated(false); // only animates while recording so ChatPage never runs 2 concurrent core timers
    talk_->setAccessibleName(tr("Talk"));
    talkHint_ = new QLabel(tr("Tap to talk. Hold for push-to-talk."), talkRow_);
    talkHint_->setObjectName(u"talkHint"_s);
    talkHint_->setAlignment(Qt::AlignHCenter);
    talkHint_->setWordWrap(true);
    talkHint_->setMinimumWidth(40);
    talkLayout->addWidget(talk_, 0, Qt::AlignHCenter);
    talkLayout->addWidget(talkHint_);
    talkRow_->hide();      // until Nexa says it can hear
    layout->addWidget(talkRow_);

    connect(attach_, &QToolButton::clicked, this, &ChatPage::chooseFiles);
    connect(send_, &QToolButton::clicked, this, &ChatPage::submit);
    connect(input_, &QLineEdit::returnPressed, this, &ChatPage::submit);
    connect(talk_, &NexaCoreButton::pressed, this, &ChatPage::talkPressed);
    connect(talk_, &NexaCoreButton::released, this, &ChatPage::talkReleased);

    moreSheet_ = buildMoreSheet();
    views_->addWidget(moreSheet_);
    hubSheet_ = buildHubSheet();
    views_->addWidget(hubSheet_);

    refreshIcons();
    layoutPresence();
    setCore(CoreMode::Offline, NoNode, tr("Not connected to the PC."));
}

QWidget *ChatPage::buildMoreSheet() {
    auto *sheet = new QWidget(views_);
    sheet->setObjectName(u"moreSheet"_s);
    auto *root = new QVBoxLayout(sheet);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto *header = new QHBoxLayout;
    header->setContentsMargins(12, 10, 12, 8);
    header->setSpacing(10);
    auto *back = new QToolButton(sheet);
    back->setObjectName(u"moreBackButton"_s);
    back->setText(tr("←"));
    back->setMinimumSize(42, 42);
    connect(back, &QToolButton::clicked, this, &ChatPage::closeMore);
    header->addWidget(back);
    auto *title = new QLabel(tr("Menu"), sheet);
    QFont titleFont = NexaTheme::scaled(title->font(), 1.25);
    titleFont.setBold(true);
    title->setFont(titleFont);
    header->addWidget(title, 1);
    root->addLayout(header);

    auto *scroll = new QScrollArea(sheet);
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
    auto *body = new QWidget(scroll);
    scroll->setWidget(body);
    root->addWidget(scroll, 1);

    auto *col = new QVBoxLayout(body);
    col->setContentsMargins(16, 4, 16, 20);
    col->setSpacing(8);

    const auto addSection = [&](const QString &label) {
        auto *lbl = new QLabel(label, body);
        lbl->setObjectName(u"stateHint"_s);
        QFont f = lbl->font();
        f.setBold(true);
        lbl->setFont(f);
        col->addSpacing(6);
        col->addWidget(lbl);
    };
    const auto addActionBtn = [&](const QString &label, auto fn, const QString &objName = {}) {
        auto *btn = new QPushButton(label, body);
        if (!objName.isEmpty()) btn->setObjectName(objName);
        btn->setMinimumHeight(44);
        connect(btn, &QPushButton::clicked, this, [this, fn] {
            closeMore();
            fn();
        });
        col->addWidget(btn);
        return btn;
    };

    addSection(tr("Continuity Hub"));
    addActionBtn(tr("Chat sessions"), [this] { openHub(0); }, u"menuHubChats"_s);
    addActionBtn(tr("Mission Control tasks"), [this] { openHub(1); }, u"menuHubMission"_s);
    addActionBtn(tr("Timers & watchers"), [this] { openHub(2); }, u"menuHubProactive"_s);
    addActionBtn(tr("New chat"), [this] { emit sessionActionRequested(u"new"_s, {}, {}, false); }, u"menuNewChat"_s);

    addSection(tr("Nexa Live"));
    addActionBtn(tr("Nexa Live (PC Act mode)"), [this] { emit liveRequested(); }, u"menuLiveAct"_s);
    addActionBtn(tr("Nexa Live (PC Guide mode)"), [this] { emit liveGuideRequested(); }, u"menuLiveGuide"_s);
    addActionBtn(tr("Nexa Live (Direct on phone)"), [this] { emit directLiveRequested(); }, u"menuDirectLive"_s);
    addActionBtn(tr("Android Assistant & Live setup"), [this] { emit phoneLiveSetupRequested(); },
                 u"menuPhoneLiveSetup"_s);

    addSection(tr("Voice"));
    handsFreeButton_ = new QPushButton(tr("Hands-free voice follow-up: Off"), body);
    handsFreeButton_->setObjectName(u"handsFreeButton"_s);
    handsFreeButton_->setCheckable(true);
    handsFreeButton_->setMinimumHeight(44);
    connect(handsFreeButton_, &QPushButton::toggled, this, &ChatPage::setHandsFree);
    col->addWidget(handsFreeButton_);

    addSection(tr("Persona"));
    QHBoxLayout *personaRow = nullptr;
    int colIdx = 0;
    for (const PersonaSpec &spec : Personas::all()) {
        if (colIdx % 2 == 0) {
            personaRow = new QHBoxLayout;
            personaRow->setSpacing(8);
            col->addLayout(personaRow);
        }
        auto *pBtn = new QPushButton(spec.name, body);
        pBtn->setMinimumHeight(42);
        connect(pBtn, &QPushButton::clicked, this, [this, id = spec.id] {
            closeMore();
            emit askRequested(u"switch persona to "_s + id);
        });
        personaRow->addWidget(pBtn, 1);
        ++colIdx;
    }

    addSection(tr("PC Controls"));
    addActionBtn(tr("Share PC screen"), [this] { emit askRequested(u"share my screen"_s); });
    addActionBtn(tr("Stop sharing PC screen"), [this] { emit askRequested(u"stop sharing my screen"_s); });
    addActionBtn(tr("Share PC camera"), [this] { emit askRequested(u"share my camera"_s); });
    addActionBtn(tr("Stop sharing PC camera"), [this] { emit askRequested(u"stop sharing my camera"_s); });
    addActionBtn(tr("What are you doing?"), [this] { emit askRequested(u"what are you doing?"_s); });
    addActionBtn(tr("Stop everything"), [this] { emit askRequested(u"stop everything"_s); });

    addSection(tr("Connection"));
    addActionBtn(tr("Forget this PC"), [this] { emit forgetRequested(); }, u"menuForgetPc"_s);
    col->addStretch(1);
    return sheet;
}

bool ChatPage::isMoreOpen() const {
    return views_ && !views_->isHidden();
}

bool ChatPage::isHubOpen() const {
    return views_ && !views_->isHidden() && hubSheet_ && views_->currentWidget() == hubSheet_;
}

void ChatPage::openHub(int tab) {
    if (!views_ || !hubSheet_ || !hubTabs_) return;
    const int idx = std::clamp(tab, 0, hubTabs_->count() - 1);
    hubTabs_->setCurrentIndex(idx);
    if (hubTabChats_) hubTabChats_->setChecked(idx == 0);
    if (hubTabMission_) hubTabMission_->setChecked(idx == 1);
    if (hubTabProactive_) hubTabProactive_->setChecked(idx == 2);
    if (chatView_) chatView_->hide();
    views_->setCurrentWidget(hubSheet_);
    views_->show();
}

void ChatPage::closeMore() {
    if (views_) views_->hide();
    if (chatView_) chatView_->show();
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
    delegate_->setTokens(tokens_);
    delegate_->setDesign(bubbles, style.radius, face);

    const int radius = std::clamp(style.radius, 0, 22);
    setStyleSheet(
        u"QWidget { background-color: %1; color: %2; font-family: \"%3\"; }"
        "QLabel#statusPill { background-color: %4; color: %9; border: 1px solid %5; border-radius: %6px; padding: 4px 8px; }"
        "QListWidget#messages { background-color: %1; border: none; }"
        "QLineEdit#phoneInput { background-color: %4; color: %2; border: 1px solid %5; border-radius: %6px; padding: 6px 10px; }"
        "QToolButton#send { background-color: %7; color: %8; border-radius: %6px; border: none; }"
        "QToolButton#attach, QToolButton#attachmentChip { background-color: %4; color: %2; border: 1px solid %5; border-radius: %6px; padding: 4px 8px; }"
        "QPushButton#hubButton, QPushButton#liveButton { min-width: 0px; background-color: %4; color: %2; border: 1px solid %5; border-radius: 10px; padding: 4px 8px; min-height: 34px; font-weight: 700; }"
        "QPushButton#liveButton:checked { background-color: %10; color: %8; border-color: %10; }"
        "QLabel#stateHint, QLabel#talkHint { color: %9; }"_s
            .arg(tokens_.ground.name(), tokens_.text.name(), NexaDesigns::fontFamily(face), tokens_.panel.name(),
                 tokens_.line.name())
            .arg(radius)
            .arg(tokens_.idle.name(), tokens_.onAccent.name(), tokens_.muted.name(), tokens_.act.name()));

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
    refreshIcons();
    setCore(mode_, NoNode, hint_->text());
}

void ChatPage::refreshIcons() {
    if (attach_) attach_->setIcon(NexaIcons::icon(NexaIcons::Kind::Attach, tokens_.muted, 22));
    send_->setIcon(NexaIcons::icon(busy_ ? NexaIcons::Kind::Stop : NexaIcons::Kind::Send,
                                   busy_ ? tokens_.ground : tokens_.onAccent, 24));
    more_->setIcon(NexaIcons::icon(NexaIcons::Kind::More, tokens_.muted, 20));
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
    const QString titleText =
        mode == CoreMode::Idle ? tr("Ready") : mode == CoreMode::WakeWord ? tr("Wake word on") : coreModeName(mode);
    if (title_->text() != titleText) title_->setText(titleText);
    const QColor titleCol = core_->colorFor(mode);
    if (titleCol != lastTitleColor_) {
        lastTitleColor_ = titleCol;
        title_->setStyleSheet(u"color: %1;"_s.arg(titleCol.name()));
    }
    if (hint_->text() != hint) hint_->setText(hint);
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
    core_->setDiameter(compact ? kPresenceSmall : kPresenceLarge);
    presenceLayout_->setAlignment(core_, compact ? Qt::AlignVCenter : Qt::AlignHCenter);
    title_->setAlignment(compact ? Qt::AlignLeft : Qt::AlignHCenter);
    hint_->setAlignment(compact ? Qt::AlignLeft : Qt::AlignHCenter);
    QFont titleFont = NexaTheme::scaled(font(), compact ? 1.25 : 1.7);
    titleFont.setBold(true);
    title_->setFont(titleFont);
    presence_->setProperty("compact", compact);
    repolish(presence_);
    presence_->updateGeometry();
    if (chatView_) chatView_->updateGeometry();
    if (views_) views_->updateGeometry();
    updateGeometry();
}

void ChatPage::addMessage(Kind kind, const QString &text, const QString &attachments) {
    if (replyLayoutTimer_.isActive()) flushReplyLayout();
    const QString shown = attachments.isEmpty() ? text : (text + u"\n📎 "_s + attachments);
    auto *item = new QListWidgetItem(shown);
    item->setData(MessageDelegate::KindRole, static_cast<int>(kind));
    messages_->addItem(item);
    constexpr int kMaxMessages = 250;
    while (messages_->count() > kMaxMessages) {
        QListWidgetItem *oldest = messages_->takeItem(0);
        if (oldest == reply_) reply_ = nullptr;
        delete oldest;
    }
    messages_->scrollToBottom();
    if (kind == Kind::Nexa) reply_ = item;
    layoutPresence();
}

void ChatPage::chooseFiles() {
    auto *dlg = new QFileDialog(this, tr("Attach files"), QDir::homePath());
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setFileMode(QFileDialog::ExistingFiles);
    connect(dlg, &QFileDialog::filesSelected, this, [this](const QStringList &picked) {
        if (!picked.isEmpty()) addPendingFiles(picked);
    });
    dlg->open();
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
        if (QWidget *w = item->widget()) {
            w->hide();
            w->setParent(nullptr);
            w->deleteLater();
        }
        delete item;
    }
    for (int i = 0; i < pendingFiles_.size(); ++i) {
        const QString &path = pendingFiles_.at(i);
        QString name = QFileInfo(path).fileName();
        if (name.isEmpty()) name = QUrl(path).fileName();
        if (name.isEmpty()) name = path;
        const QString displayName = name.size() > 20 ? (name.left(12) + u'…' + name.right(6)) : name;
        auto *chip = new QToolButton(fileStrip_);
        chip->setObjectName(u"attachmentChip"_s);
        chip->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        chip->setMinimumWidth(36);
        chip->setText(u"📎 %1 ×"_s.arg(QString(displayName).replace(u'&', u"&&"_s)));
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
    if (!replyLayoutTimer_.isActive()) replyLayoutTimer_.start();
}

void ChatPage::flushReplyLayout() {
    replyLayoutTimer_.stop();
    if (!messages_) return;
    messages_->doItemsLayout();
    messages_->scrollToBottom();
}

void ChatPage::endReply() {
    if (replyLayoutTimer_.isActive()) flushReplyLayout();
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
    recording_ = recording;
    if (talk_) talk_->setAnimated(recording);
    talkHint_->setText(recording    ? tr("Listening… let go, or tap, to send")
                       : handsFree_ ? tr("Hands-free on · listens after each spoken reply.")
                                    : tr("Tap to talk. Hold for push-to-talk."));
}

void ChatPage::setHandsFree(bool enabled) {
    if (handsFree_ == enabled) return;
    handsFree_ = enabled;
    if (handsFreeButton_) {
        const QSignalBlocker b(handsFreeButton_);
        handsFreeButton_->setChecked(enabled);
        handsFreeButton_->setText(enabled ? tr("Hands-free voice follow-up: On")
                                          : tr("Hands-free voice follow-up: Off"));
    }
    setRecording(recording_);
    emit handsFreeChanged(enabled);
}

void ChatPage::setLiveActive(bool active) {
    liveActive_ = active;
    if (liveButton_) {
        const QSignalBlocker b(liveButton_);
        liveButton_->setChecked(active);
        liveButton_->setText(active ? tr("● Live") : tr("Live"));
    }
}

void ChatPage::clear() {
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
    title->setWordWrap(true);
    title->setMinimumWidth(40);
    title->setTextFormat(Qt::PlainText);
    auto *text = new QLabel(question, card);
    text->setWordWrap(true);
    text->setMinimumWidth(40);
    text->setTextFormat(Qt::PlainText);
    column->addWidget(title);
    column->addWidget(text);
    auto *row = new QHBoxLayout;
    row->setSpacing(8);
    auto *approve = new QPushButton(tr("Approve"), card);
    approve->setObjectName(u"approve"_s);
    approve->setStyleSheet(u"QPushButton#approve { min-width: 0px; }"_s);
    auto *deny = new QPushButton(tr("Deny"), card);
    deny->setObjectName(u"deny"_s);
    deny->setStyleSheet(u"QPushButton#deny { min-width: 0px; }"_s);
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

namespace {

void clearLayout(QVBoxLayout *layout) {
    if (!layout) return;
    while (QLayoutItem *item = layout->takeAt(0)) {
        if (QWidget *w = item->widget()) {
            w->hide();
            w->setParent(nullptr);
            w->deleteLater();
        }
        delete item;
    }
}

QScrollArea *makeTouchScroll(QWidget *parent, QVBoxLayout **outCol) {
    auto *scroll = new QScrollArea(parent);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    QScroller::grabGesture(scroll->viewport(), QScroller::TouchGesture);
    auto *body = new QWidget(scroll);
    scroll->setWidget(body);
    auto *col = new QVBoxLayout(body);
    col->setContentsMargins(14, 8, 14, 20);
    col->setSpacing(8);
    col->addStretch(1);
    *outCol = col;
    return scroll;
}

} // namespace

QWidget *ChatPage::buildHubSheet() {
    auto *sheet = new QWidget(views_);
    sheet->setObjectName(u"hubSheet"_s);
    auto *root = new QVBoxLayout(sheet);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto *header = new QHBoxLayout;
    header->setContentsMargins(12, 10, 12, 8);
    header->setSpacing(8);
    auto *back = new QToolButton(sheet);
    back->setObjectName(u"hubBackButton"_s);
    back->setText(tr("←"));
    back->setMinimumSize(42, 42);
    connect(back, &QToolButton::clicked, this, &ChatPage::closeMore);
    header->addWidget(back);

    hubTabChats_ = new QPushButton(tr("Chats"), sheet);
    hubTabChats_->setObjectName(u"hubTabChats"_s);
    hubTabChats_->setCheckable(true);
    hubTabChats_->setChecked(true);
    hubTabMission_ = new QPushButton(tr("Mission"), sheet);
    hubTabMission_->setObjectName(u"hubTabMission"_s);
    hubTabMission_->setCheckable(true);
    hubTabProactive_ = new QPushButton(tr("Timers"), sheet);
    hubTabProactive_->setObjectName(u"hubTabProactive"_s);
    hubTabProactive_->setCheckable(true);
    for (QPushButton *tb : {hubTabChats_, hubTabMission_, hubTabProactive_}) {
        tb->setStyleSheet(u"QPushButton { min-width: 0px; padding: 6px 6px; }"_s);
    }
    connect(hubTabChats_, &QPushButton::clicked, this, [this] { openHub(0); });
    connect(hubTabMission_, &QPushButton::clicked, this, [this] { openHub(1); });
    connect(hubTabProactive_, &QPushButton::clicked, this, [this] { openHub(2); });
    header->addWidget(hubTabChats_, 1);
    header->addWidget(hubTabMission_, 1);
    header->addWidget(hubTabProactive_, 1);
    root->addLayout(header);

    hubTabs_ = new QStackedWidget(sheet);
    root->addWidget(hubTabs_, 1);

    // Tab 0: Synced Chat Sessions
    auto *chatsPage = new QWidget(hubTabs_);
    auto *chatsCol = new QVBoxLayout(chatsPage);
    chatsCol->setContentsMargins(0, 0, 0, 0);
    chatsCol->setSpacing(6);
    auto *chatsBar = new QHBoxLayout;
    chatsBar->setContentsMargins(14, 6, 14, 0);
    chatsBar->setSpacing(8);
    sessionSearchEdit_ = new QLineEdit(chatsPage);
    sessionSearchEdit_->setObjectName(u"hubSessionSearch"_s);
    sessionSearchEdit_->setMinimumWidth(40);
    sessionSearchEdit_->setPlaceholderText(tr("Filter saved chats…"));
    sessionSearchEdit_->setClearButtonEnabled(true);
    connect(sessionSearchEdit_, &QLineEdit::textChanged, this, [this] { rebuildSessionsList(); });
    chatsBar->addWidget(sessionSearchEdit_, 1);
    auto *newChatBtn = new QPushButton(tr("+ New"), chatsPage);
    newChatBtn->setObjectName(u"hubNewChatButton"_s);
    newChatBtn->setStyleSheet(u"QPushButton#hubNewChatButton { min-width: 0px; padding: 6px 10px; }"_s);
    connect(newChatBtn, &QPushButton::clicked, this, [this] {
        emit sessionActionRequested(u"new"_s, {}, {}, false);
        closeMore();
    });
    chatsBar->addWidget(newChatBtn);
    chatsCol->addLayout(chatsBar);
    chatsCol->addWidget(makeTouchScroll(chatsPage, &sessionsListLayout_), 1);
    hubTabs_->addWidget(chatsPage);

    // Tab 1: Synced Mission Control Board
    auto *missionPage = new QWidget(hubTabs_);
    auto *missionCol = new QVBoxLayout(missionPage);
    missionCol->setContentsMargins(0, 0, 0, 0);
    missionCol->setSpacing(6);
    auto *missionSummaryRow = new QHBoxLayout;
    missionSummaryRow->setContentsMargins(14, 6, 14, 0);
    missionSummaryLabel_ = new QLabel(tr("No active tasks"), missionPage);
    missionSummaryLabel_->setObjectName(u"hubMissionSummary"_s);
    missionSummaryLabel_->setWordWrap(true);
    missionSummaryLabel_->setMinimumWidth(40);
    missionSummaryRow->addWidget(missionSummaryLabel_, 1);
    missionCol->addLayout(missionSummaryRow);

    auto *missionTop = new QHBoxLayout;
    missionTop->setContentsMargins(14, 0, 14, 0);
    missionTop->setSpacing(8);
    auto *pauseAllBtn = new QPushButton(tr("Pause all"), missionPage);
    pauseAllBtn->setObjectName(u"hubPauseAllButton"_s);
    pauseAllBtn->setStyleSheet(u"QPushButton#hubPauseAllButton { min-width: 0px; padding: 6px 10px; }"_s);
    connect(pauseAllBtn, &QPushButton::clicked, this, [this] { emit missionActionRequested(u"pause_all"_s, 0, {}); });
    missionTop->addWidget(pauseAllBtn, 1);
    auto *stopAllBtn = new QPushButton(tr("Stop all"), missionPage);
    stopAllBtn->setObjectName(u"hubStopAllButton"_s);
    stopAllBtn->setStyleSheet(u"QPushButton#hubStopAllButton { min-width: 0px; padding: 6px 10px; }"_s);
    connect(stopAllBtn, &QPushButton::clicked, this, [this] { emit missionActionRequested(u"stop_all"_s, 0, {}); });
    missionTop->addWidget(stopAllBtn, 1);
    missionCol->addLayout(missionTop);

    auto *missionAddRow = new QHBoxLayout;
    missionAddRow->setContentsMargins(14, 0, 14, 0);
    missionAddRow->setSpacing(8);
    missionAddEdit_ = new QLineEdit(missionPage);
    missionAddEdit_->setObjectName(u"hubMissionAddEdit"_s);
    missionAddEdit_->setMinimumWidth(40);
    missionAddEdit_->setPlaceholderText(tr("Add background task…"));
    missionAddRow->addWidget(missionAddEdit_, 1);
    auto *missionAddBtn = new QPushButton(tr("Add"), missionPage);
    missionAddBtn->setObjectName(u"hubMissionAddButton"_s);
    missionAddBtn->setStyleSheet(u"QPushButton#hubMissionAddButton { min-width: 0px; padding: 6px 10px; }"_s);
    const auto submitMissionAdd = [this] {
        const QString prompt = missionAddEdit_->text().trimmed();
        if (prompt.isEmpty()) return;
        missionAddEdit_->clear();
        emit missionActionRequested(u"add"_s, 0, prompt);
    };
    connect(missionAddBtn, &QPushButton::clicked, this, submitMissionAdd);
    connect(missionAddEdit_, &QLineEdit::returnPressed, this, submitMissionAdd);
    missionAddRow->addWidget(missionAddBtn);
    missionCol->addLayout(missionAddRow);
    missionCol->addWidget(makeTouchScroll(missionPage, &missionListLayout_), 1);
    hubTabs_->addWidget(missionPage);

    // Tab 2: Synced Proactive Timers, Reminders, Routines & Watchers
    auto *proactivePage = new QWidget(hubTabs_);
    auto *proactiveCol = new QVBoxLayout(proactivePage);
    proactiveCol->setContentsMargins(0, 0, 0, 0);
    proactiveCol->setSpacing(6);
    auto *presetsRow = new QHBoxLayout;
    presetsRow->setContentsMargins(14, 6, 14, 0);
    presetsRow->setSpacing(6);
    for (const auto &[lbl, dur] : {std::pair{u"+1m"_s, u"60"_s}, std::pair{u"+5m"_s, u"300"_s},
                                   std::pair{u"+10m"_s, u"600"_s}, std::pair{u"+25m"_s, u"1500"_s}}) {
        auto *pBtn = new QPushButton(lbl, proactivePage);
        pBtn->setStyleSheet(u"QPushButton { min-width: 0px; padding: 6px 6px; }"_s);
        connect(pBtn, &QPushButton::clicked, this, [this, dur] {
            const QString label = timerLabelEdit_ ? timerLabelEdit_->text().trimmed() : QString();
            emit proactiveActionRequested(u"add_timer"_s, label, dur, false);
        });
        presetsRow->addWidget(pBtn, 1);
    }
    auto *cancelAllTimersBtn = new QPushButton(tr("Clear"), proactivePage);
    cancelAllTimersBtn->setObjectName(u"hubCancelAllTimers"_s);
    cancelAllTimersBtn->setStyleSheet(u"QPushButton#hubCancelAllTimers { min-width: 0px; padding: 6px 6px; }"_s);
    connect(cancelAllTimersBtn, &QPushButton::clicked, this, [this] {
        emit proactiveActionRequested(u"cancel_timer"_s, u"all"_s, {}, false);
    });
    presetsRow->addWidget(cancelAllTimersBtn, 1);
    proactiveCol->addLayout(presetsRow);

    auto *customTimerRow = new QHBoxLayout;
    customTimerRow->setContentsMargins(14, 0, 14, 0);
    customTimerRow->setSpacing(6);
    timerDurEdit_ = new QLineEdit(proactivePage);
    timerDurEdit_->setObjectName(u"hubTimerDurationEdit"_s);
    timerDurEdit_->setMinimumWidth(36);
    timerDurEdit_->setPlaceholderText(tr("15m"));
    customTimerRow->addWidget(timerDurEdit_, 1);
    timerLabelEdit_ = new QLineEdit(proactivePage);
    timerLabelEdit_->setObjectName(u"hubTimerLabelEdit"_s);
    timerLabelEdit_->setMinimumWidth(36);
    timerLabelEdit_->setPlaceholderText(tr("Label"));
    customTimerRow->addWidget(timerLabelEdit_, 1);
    auto *startTimerBtn = new QPushButton(tr("Start"), proactivePage);
    startTimerBtn->setObjectName(u"hubStartTimerButton"_s);
    startTimerBtn->setStyleSheet(u"QPushButton#hubStartTimerButton { min-width: 0px; padding: 6px 10px; }"_s);
    connect(startTimerBtn, &QPushButton::clicked, this, [this] {
        const QString dur = timerDurEdit_->text().trimmed();
        if (dur.isEmpty()) return;
        const QString lbl = timerLabelEdit_->text().trimmed();
        timerDurEdit_->clear();
        timerLabelEdit_->clear();
        emit proactiveActionRequested(u"add_timer"_s, lbl, dur, false);
    });
    customTimerRow->addWidget(startTimerBtn);
    proactiveCol->addLayout(customTimerRow);
    proactiveCol->addWidget(makeTouchScroll(proactivePage, &proactiveListLayout_), 1);
    hubTabs_->addWidget(proactivePage);

    rebuildSessionsList();
    rebuildMissionList();
    rebuildProactiveList();
    updateHubBadge();
    return sheet;
}

void ChatPage::updateHubBadge() {
    if (!hubButton_) return;
    int activeTimers = 0;
    for (const remote::RemoteProactiveItem &it : proactiveItems_) {
        if (it.enabled) ++activeTimers;
    }
    if (missionSnap_.running > 0 || activeTimers > 0) {
        hubButton_->setText(tr("Hub · %1/%2").arg(missionSnap_.running).arg(activeTimers));
    } else {
        hubButton_->setText(tr("Hub"));
    }
}

void ChatPage::setSessionsSnapshot(const remote::SessionsSnapshot &snapshot) {
    sessionsSnap_ = snapshot;
    if (snapshot.includeTurns) {
        messages_->clear();
        reply_ = nullptr;
        for (const remote::RemoteSessionTurn &turn : snapshot.activeTurns) {
            for (const QString &step : turn.steps) {
                const bool failed = step.startsWith(u"[failed] "_s);
                addMessage(failed ? Kind::StepFailed : Kind::Step, failed ? step.mid(9) : step);
            }
            if (turn.role == u"user"_s) {
                const bool fromPhone = turn.source.startsWith(u"phone"_s);
                addMessage(fromPhone ? Kind::User : Kind::FromPc, turn.text, turn.attachments);
            } else if (turn.role == u"error"_s) {
                addMessage(Kind::Error, turn.text);
            } else if (!turn.text.isEmpty()) {
                addMessage(Kind::Nexa, turn.text);
                endReply();
            }
        }
        layoutPresence();
    }
    rebuildSessionsList();
    updateHubBadge();
}

void ChatPage::setMissionSnapshot(const remote::MissionSnapshot &snapshot) {
    missionSnap_ = snapshot;
    rebuildMissionList();
    updateHubBadge();
}

void ChatPage::setProactiveItems(const QList<remote::RemoteProactiveItem> &items) {
    proactiveItems_ = items;
    rebuildProactiveList();
    updateHubBadge();
}

void ChatPage::showProactiveAlert(const remote::RemoteProactiveAlert &alert) {
    const QString line = alert.title.isEmpty() ? u"⏰ %1"_s.arg(alert.message)
                                               : u"⏰ %1 — %2"_s.arg(alert.title, alert.message);
    if (proactiveAlertLabel_ && proactiveAlertBar_) {
        proactiveAlertLabel_->setText(line);
        proactiveAlertBar_->show();
    }
    addMessage(Kind::Step, line);
}

void ChatPage::dismissProactiveAlert() {
    if (proactiveAlertBar_) proactiveAlertBar_->hide();
}

void ChatPage::rebuildSessionsList() {
    if (!sessionsListLayout_) return;
    clearLayout(sessionsListLayout_);
    const QString filter = sessionSearchEdit_ ? sessionSearchEdit_->text().trimmed() : QString();
    QWidget *host = sessionsListLayout_->parentWidget();
    int shown = 0;
    for (const remote::RemoteSessionSummary &s : sessionsSnap_.sessions) {
        if (!filter.isEmpty() && !s.title.contains(filter, Qt::CaseInsensitive)
            && !s.preview.contains(filter, Qt::CaseInsensitive)) {
            continue;
        }
        ++shown;
        auto *card = new QFrame(host);
        card->setObjectName(u"sessionCard"_s);
        auto *col = new QVBoxLayout(card);
        col->setContentsMargins(10, 8, 10, 8);
        col->setSpacing(4);
        const bool isActive = (s.id == sessionsSnap_.activeSessionId);
        const QString titlePrefix = (s.pinned ? u"📌 "_s : QString()) + (isActive ? u"● "_s : QString());
        auto *titleLbl = new QLabel(u"%1%2 (%3)"_s.arg(titlePrefix, s.title).arg(s.turnCount), card);
        titleLbl->setTextFormat(Qt::PlainText);
        QFont tf = titleLbl->font();
        tf.setBold(true);
        titleLbl->setFont(tf);
        col->addWidget(titleLbl);
        if (!s.preview.isEmpty()) {
            auto *prev = new QLabel(s.preview, card);
            prev->setTextFormat(Qt::PlainText);
            prev->setWordWrap(true);
            col->addWidget(prev);
        }
        auto *btns = new QHBoxLayout;
        btns->setSpacing(6);
        auto *openBtn = new QPushButton(isActive ? tr("Active") : tr("Open"), card);
        openBtn->setEnabled(!isActive);
        connect(openBtn, &QPushButton::clicked, this, [this, id = s.id] {
            emit sessionActionRequested(u"switch"_s, id, {}, false);
            closeMore();
        });
        btns->addWidget(openBtn, 1);
        auto *pinBtn = new QPushButton(s.pinned ? tr("Unpin") : tr("Pin"), card);
        connect(pinBtn, &QPushButton::clicked, this, [this, id = s.id, next = !s.pinned] {
            emit sessionActionRequested(u"pin"_s, id, {}, next);
        });
        btns->addWidget(pinBtn);
        auto *delBtn = new QPushButton(tr("Delete"), card);
        connect(delBtn, &QPushButton::clicked, this, [this, id = s.id] {
            emit sessionActionRequested(u"delete"_s, id, {}, false);
        });
        btns->addWidget(delBtn);
        col->addLayout(btns);
        sessionsListLayout_->addWidget(card);
    }
    if (shown == 0) {
        auto *empty = new QLabel(tr("No saved chat sessions yet."), host);
        sessionsListLayout_->addWidget(empty);
    }
    sessionsListLayout_->addStretch(1);
}

void ChatPage::rebuildMissionList() {
    if (!missionListLayout_) return;
    clearLayout(missionListLayout_);
    if (missionSummaryLabel_) {
        missionSummaryLabel_->setText(
            tr("%1 running · %2 queued · %3 done today")
                .arg(missionSnap_.running)
                .arg(missionSnap_.queued)
                .arg(missionSnap_.doneToday));
    }
    QWidget *host = missionListLayout_->parentWidget();
    if (missionSnap_.tasks.isEmpty()) {
        missionListLayout_->addWidget(new QLabel(tr("Mission Control board is clear."), host));
        missionListLayout_->addStretch(1);
        return;
    }
    for (qsizetype i = missionSnap_.tasks.size() - 1; i >= 0; --i) {
        const remote::RemoteTaskItem &t = missionSnap_.tasks.at(i);
        auto *card = new QFrame(host);
        card->setObjectName(u"missionTaskCard"_s);
        auto *col = new QVBoxLayout(card);
        col->setContentsMargins(10, 8, 10, 8);
        col->setSpacing(4);
        auto *hdr = new QLabel(u"%1 · %2 (%3%)"_s.arg(t.agentId, t.state).arg(t.progress), card);
        hdr->setTextFormat(Qt::PlainText);
        QFont hf = hdr->font();
        hf.setBold(true);
        hdr->setFont(hf);
        col->addWidget(hdr);
        auto *title = new QLabel(t.title, card);
        title->setTextFormat(Qt::PlainText);
        title->setWordWrap(true);
        col->addWidget(title);
        if (!t.subStatus.isEmpty()) {
            auto *sub = new QLabel(t.subStatus, card);
            sub->setTextFormat(Qt::PlainText);
            sub->setWordWrap(true);
            col->addWidget(sub);
        }
        if (!t.checklist.isEmpty()) {
            auto *chk = new QLabel(t.checklist.join(u"\n"_s), card);
            chk->setTextFormat(Qt::PlainText);
            chk->setWordWrap(true);
            col->addWidget(chk);
        }
        auto *btns = new QHBoxLayout;
        btns->setSpacing(6);
        const bool finished = (t.state == u"DONE"_s || t.state == u"FAILED"_s || t.state == u"STOPPED"_s);
        if (!finished) {
            const bool paused = (t.state == u"PAUSED"_s);
            auto *prBtn = new QPushButton(paused ? tr("Resume") : tr("Pause"), card);
            connect(prBtn, &QPushButton::clicked, this, [this, id = t.id, paused] {
                emit missionActionRequested(paused ? u"resume"_s : u"pause"_s, id, {});
            });
            btns->addWidget(prBtn, 1);
            auto *stopBtn = new QPushButton(tr("Stop"), card);
            connect(stopBtn, &QPushButton::clicked, this, [this, id = t.id] {
                emit missionActionRequested(u"stop"_s, id, {});
            });
            btns->addWidget(stopBtn, 1);
        } else {
            auto *rmBtn = new QPushButton(tr("Remove"), card);
            connect(rmBtn, &QPushButton::clicked, this, [this, id = t.id] {
                emit missionActionRequested(u"remove"_s, id, {});
            });
            btns->addWidget(rmBtn, 1);
        }
        col->addLayout(btns);
        missionListLayout_->addWidget(card);
    }
    missionListLayout_->addStretch(1);
}

void ChatPage::rebuildProactiveList() {
    if (!proactiveListLayout_) return;
    clearLayout(proactiveListLayout_);
    QWidget *host = proactiveListLayout_->parentWidget();
    if (proactiveItems_.isEmpty()) {
        proactiveListLayout_->addWidget(new QLabel(tr("No active timers, reminders, or watchers."), host));
        proactiveListLayout_->addStretch(1);
        return;
    }
    for (const remote::RemoteProactiveItem &it : proactiveItems_) {
        auto *card = new QFrame(host);
        card->setObjectName(u"proactiveItemCard"_s);
        auto *col = new QVBoxLayout(card);
        col->setContentsMargins(10, 8, 10, 8);
        col->setSpacing(4);
        auto *hdr = new QLabel(u"[%1] %2"_s.arg(it.kind.toUpper(), it.label.isEmpty() ? it.id : it.label), card);
        hdr->setTextFormat(Qt::PlainText);
        QFont hf = hdr->font();
        hf.setBold(true);
        hdr->setFont(hf);
        col->addWidget(hdr);
        if (!it.detail.isEmpty()) {
            auto *det = new QLabel(it.detail, card);
            det->setTextFormat(Qt::PlainText);
            det->setWordWrap(true);
            col->addWidget(det);
        }
        auto *btns = new QHBoxLayout;
        btns->setSpacing(6);
        auto *toggleBtn = new QPushButton(it.enabled ? tr("Pause") : tr("Enable"), card);
        connect(toggleBtn, &QPushButton::clicked, this, [this, id = it.id, next = !it.enabled] {
            emit proactiveActionRequested(u"toggle"_s, id, {}, next);
        });
        btns->addWidget(toggleBtn, 1);
        auto *rmBtn = new QPushButton(it.kind == u"timer"_s ? tr("Cancel") : tr("Remove"), card);
        connect(rmBtn, &QPushButton::clicked, this, [this, id = it.id, kind = it.kind] {
            emit proactiveActionRequested(kind == u"timer"_s ? u"cancel_timer"_s : u"remove"_s, id, {}, false);
        });
        btns->addWidget(rmBtn, 1);
        col->addLayout(btns);
        proactiveListLayout_->addWidget(card);
    }
    proactiveListLayout_->addStretch(1);
}

} // namespace nexa
