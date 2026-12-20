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

    views_ = new QStackedWidget(this);
    outerLayout->addWidget(views_);

    chatView_ = new QWidget(views_);
    auto *layout = new QVBoxLayout(chatView_);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    // The header: the brand, and a pill saying whether the PC is there.
    auto *header = new QHBoxLayout;
    header->setContentsMargins(16, 10, 10, 6);
    header->setSpacing(8);
    brandCore_ = new NexaCoreWidget(chatView_);
    brandCore_->setShowNodes(false);
    brandCore_->setDiameter(28);
    brandCore_->setAnimated(false);
    header->addWidget(brandCore_);
    auto *brand = new QLabel(tr("Nexa"), chatView_);
    brand->setObjectName(u"brandTitle"_s);
    header->addWidget(brand);
    header->addStretch();
    status_ = new ElidedLabel(chatView_);
    status_->setObjectName(u"statusPill"_s);
    header->addWidget(status_);
    liveButton_ = new QPushButton(tr("Live"), chatView_);
    liveButton_->setObjectName(u"liveButton"_s);
    liveButton_->setCheckable(true);
    liveButton_->setToolTip(tr("Open Nexa Live Mode"));
    connect(liveButton_, &QPushButton::clicked, this, &ChatPage::liveRequested);
    header->addWidget(liveButton_);
    more_ = new QToolButton(chatView_);
    more_->setObjectName(u"moreButton"_s);
    more_->setToolTip(tr("More"));
    // In-window scrollable drawer instead of QMenu popup: Qt 6.8 Android QMenu creates a secondary
    // QtWindow (QtTextureView) whose touch coordinates break on mobile.
    connect(more_, &QToolButton::clicked, this, [this] {
        if (views_ && moreSheet_) views_->setCurrentWidget(moreSheet_);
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

    fileStrip_ = new QWidget(this);
    fileStrip_->setObjectName(u"fileStrip"_s);
    fileChips_ = new QHBoxLayout(fileStrip_);
    fileChips_->setContentsMargins(16, 4, 16, 0);
    fileChips_->setSpacing(6);
    fileChips_->addStretch(1);
    fileStrip_->hide();
    layout->addWidget(fileStrip_);

    auto *bottom = new QHBoxLayout;
    bottom->setContentsMargins(16, 8, 16, 8);
    bottom->setSpacing(10);
    attach_ = new QToolButton(this);
    attach_->setObjectName(u"attach"_s);
    attach_->setToolTip(tr("Attach files"));
    attach_->setAccessibleName(tr("Attach files"));
    attach_->setIconSize(QSize(22, 22));
    bottom->addWidget(attach_);
    input_ = new QLineEdit(this);
    input_->setObjectName(u"phoneInput"_s);
    input_->setPlaceholderText(tr("Type a request"));
    input_->setClearButtonEnabled(true);
    bottom->addWidget(input_, 1);
    send_ = new QToolButton(this);
    send_->setObjectName(u"send"_s);
    send_->setToolTip(tr("Send"));
    send_->setAccessibleName(tr("Send"));
    send_->setIconSize(QSize(24, 24));
    bottom->addWidget(send_);
    layout->addLayout(bottom);

    // Talk: the core again. Tap to listen until the pause; hold for push-to-talk.
    talkRow_ = new QWidget(this);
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
    talkLayout->addWidget(talk_, 0, Qt::AlignHCenter);
    talkLayout->addWidget(talkHint_, 0, Qt::AlignHCenter);
    talkRow_->hide();      // until Nexa says it can hear
    layout->addWidget(talkRow_);

    connect(attach_, &QToolButton::clicked, this, &ChatPage::chooseFiles);
    connect(send_, &QToolButton::clicked, this, &ChatPage::submit);
    connect(input_, &QLineEdit::returnPressed, this, &ChatPage::submit);
    connect(talk_, &NexaCoreButton::pressed, this, &ChatPage::talkPressed);
    connect(talk_, &NexaCoreButton::released, this, &ChatPage::talkReleased);

    views_->addWidget(chatView_);
    moreSheet_ = buildMoreSheet();
    views_->addWidget(moreSheet_);
    views_->setCurrentWidget(chatView_);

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

    addSection(tr("Nexa Live"));
    addActionBtn(tr("Nexa Live (PC Act mode)"), [this] { emit liveRequested(); }, u"menuLiveAct"_s);
    addActionBtn(tr("Nexa Live (PC Guide mode)"), [this] { emit liveGuideRequested(); }, u"menuLiveGuide"_s);
    addActionBtn(tr("Nexa Live (Direct on phone)"), [this] { emit directLiveRequested(); }, u"menuDirectLive"_s);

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
    return views_ && moreSheet_ && views_->currentWidget() == moreSheet_;
}

void ChatPage::closeMore() {
    if (views_ && chatView_) views_->setCurrentWidget(chatView_);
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
        "QListWidget#messages { background-color: %1; border: none; }"
        "QLineEdit#phoneInput { background-color: %4; color: %2; border: 1px solid %5; border-radius: %6px; padding: 6px 10px; }"
        "QToolButton#send { background-color: %7; color: %8; border-radius: %6px; border: none; }"
        "QToolButton#attach, QToolButton#attachmentChip { background-color: %4; color: %2; border: 1px solid %5; border-radius: %6px; padding: 4px 8px; }"
        "QPushButton#liveButton { background-color: %4; color: %2; border: 1px solid %5; border-radius: 10px; padding: 4px 12px; min-height: 34px; font-weight: 700; }"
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
        auto *chip = new QToolButton(fileStrip_);
        chip->setObjectName(u"attachmentChip"_s);
        chip->setText(u"📎 %1 ×"_s.arg(QString(name).replace(u'&', u"&&"_s)));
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
