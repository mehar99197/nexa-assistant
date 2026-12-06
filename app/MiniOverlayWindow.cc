#include "app/MiniOverlayWindow.h"

#include "app/WaveformWidget.h"
#include "ui/NexaCoreWidget.h"

#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QScreen>
#include <QVBoxLayout>

using namespace Qt::StringLiterals;

namespace nexa {

MiniOverlayWindow::MiniOverlayWindow(QWidget *parent)
    : QWidget(parent, Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool) {
    setObjectName(u"miniOverlayWindow"_s);
    setAttribute(Qt::WA_TranslucentBackground, true);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(8, 8, 8, 8);
    root->setSpacing(8);

    // 1. Compact Floating Pill Bar
    pillFrame_ = new QFrame(this);
    pillFrame_->setObjectName(u"miniOverlayPill"_s);
    auto *pill = new QHBoxLayout(pillFrame_);
    pill->setContentsMargins(12, 7, 10, 7);
    pill->setSpacing(10);

    pillCore_ = new NexaCoreWidget(pillFrame_);
    pillCore_->setDiameter(30);
    pillCore_->setShowNodes(false);
    pillCore_->setCursor(Qt::PointingHandCursor);
    pill->addWidget(pillCore_);

    statusLabel_ = new QLabel(tr("Nexa · Ready"), pillFrame_);
    statusLabel_->setObjectName(u"miniStatus"_s);
    statusLabel_->setMinimumWidth(120);
    statusLabel_->setMaximumWidth(210);
    pill->addWidget(statusLabel_);

    waveform_ = new WaveformWidget(pillFrame_);
    waveform_->setFixedSize(96, 22);
    waveform_->setBarCount(14);
    pill->addWidget(waveform_);

    callBadge_ = new QLabel(pillFrame_);
    callBadge_->setObjectName(u"miniCallBadge"_s);
    callBadge_->setVisible(false);
    pill->addWidget(callBadge_);

    hotkeyLabel_ = new QLabel(tr("Hold `"), pillFrame_);
    hotkeyLabel_->setObjectName(u"hotkeyBadge"_s);
    pill->addWidget(hotkeyLabel_);

    auto *talkBtn = new QPushButton(tr("Talk"), pillFrame_);
    talkBtn->setObjectName(u"miniActionBtn"_s);
    talkBtn->setCursor(Qt::PointingHandCursor);
    connect(talkBtn, &QPushButton::pressed, this, &MiniOverlayWindow::talkPressed);
    connect(talkBtn, &QPushButton::released, this, &MiniOverlayWindow::talkReleased);
    pill->addWidget(talkBtn);

    handsFreeBtn_ = new QPushButton(tr("Hands-free"), pillFrame_);
    handsFreeBtn_->setObjectName(u"miniToggleBtn"_s);
    handsFreeBtn_->setCheckable(true);
    handsFreeBtn_->setCursor(Qt::PointingHandCursor);
    connect(handsFreeBtn_, &QPushButton::toggled, this, &MiniOverlayWindow::handsFreeToggled);
    pill->addWidget(handsFreeBtn_);

    callBtn_ = new QPushButton(tr("Call"), pillFrame_);
    callBtn_->setObjectName(u"miniActionBtn"_s);
    callBtn_->setCursor(Qt::PointingHandCursor);
    connect(callBtn_, &QPushButton::clicked, this, &MiniOverlayWindow::callPhoneClicked);
    pill->addWidget(callBtn_);

    expandBtn_ = new QPushButton(tr("Expand"), pillFrame_);
    expandBtn_->setObjectName(u"miniActionBtn"_s);
    expandBtn_->setToolTip(tr("Open full Mission Control window"));
    expandBtn_->setCursor(Qt::PointingHandCursor);
    connect(expandBtn_, &QPushButton::clicked, this, &MiniOverlayWindow::expandRequested);
    pill->addWidget(expandBtn_);

    collapseBtn_ = new QPushButton(u"—"_s, pillFrame_);
    collapseBtn_->setObjectName(u"miniIconBtn"_s);
    collapseBtn_->setToolTip(tr("Collapse to corner orb"));
    collapseBtn_->setFixedSize(28, 28);
    collapseBtn_->setCursor(Qt::PointingHandCursor);
    connect(collapseBtn_, &QPushButton::clicked, this, [this] { setOrbCollapsed(true); });
    pill->addWidget(collapseBtn_);

    root->addWidget(pillFrame_, 0, Qt::AlignHCenter);

    // 2. Quick-response dropdown card beneath the pill
    replyCard_ = new QFrame(this);
    replyCard_->setObjectName(u"miniReplyCard"_s);
    replyCard_->setMinimumWidth(440);
    replyCard_->setVisible(false);
    auto *rcLayout = new QVBoxLayout(replyCard_);
    rcLayout->setContentsMargins(16, 12, 14, 14);
    rcLayout->setSpacing(6);

    auto *rcHead = new QHBoxLayout();
    replyTitle_ = new QLabel(tr("Nexa"), replyCard_);
    replyTitle_->setObjectName(u"miniReplyTitle"_s);
    rcHead->addWidget(replyTitle_, 1);

    dismissReplyBtn_ = new QPushButton(u"×"_s, replyCard_);
    dismissReplyBtn_->setObjectName(u"miniIconBtn"_s);
    dismissReplyBtn_->setFixedSize(26, 26);
    connect(dismissReplyBtn_, &QPushButton::clicked, this, &MiniOverlayWindow::clearQuickReply);
    rcHead->addWidget(dismissReplyBtn_);
    rcLayout->addLayout(rcHead);

    replyBody_ = new QLabel(replyCard_);
    replyBody_->setObjectName(u"miniReplyBody"_s);
    replyBody_->setWordWrap(true);
    replyBody_->setMinimumWidth(408);
    replyBody_->setMaximumWidth(560);
    replyBody_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::MinimumExpanding);
    rcLayout->addWidget(replyBody_);

    root->addWidget(replyCard_, 0, Qt::AlignHCenter);

    // 3. Collapsed 64px Floating Corner Orb
    orbFrame_ = new QFrame(this);
    orbFrame_->setObjectName(u"miniOrbFrame"_s);
    orbFrame_->setFixedSize(64, 64);
    orbFrame_->setVisible(false);
    orbFrame_->setCursor(Qt::PointingHandCursor);
    auto *orbLay = new QVBoxLayout(orbFrame_);
    orbLay->setContentsMargins(6, 6, 6, 6);
    orbCore_ = new NexaCoreWidget(orbFrame_);
    orbCore_->setDiameter(52);
    orbCore_->setShowNodes(false);
    orbLay->addWidget(orbCore_, 0, Qt::AlignCenter);
    root->addWidget(orbFrame_, 0, Qt::AlignRight);

    replyAutoHide_.setSingleShot(true);
    replyAutoHide_.setInterval(12'000);
    connect(&replyAutoHide_, &QTimer::timeout, this, &MiniOverlayWindow::clearQuickReply);

    adjustSize();
    repositionDefault();
}

void MiniOverlayWindow::setCoreMode(CoreMode mode) {
    pillCore_->setMode(mode);
    orbCore_->setMode(mode);
    waveform_->setMode(mode);
}

void MiniOverlayWindow::setAvatarLook(AvatarLook look) {
    pillCore_->setAvatarLook(look);
    orbCore_->setAvatarLook(look);
}

void MiniOverlayWindow::setAvatarShape(AvatarShape shape) {
    pillCore_->setAvatarShape(shape);
    orbCore_->setAvatarShape(shape);
}

void MiniOverlayWindow::setCustomAvatarPath(const QString &path) {
    pillCore_->setCustomAvatarPath(path);
    orbCore_->setCustomAvatarPath(path);
}

void MiniOverlayWindow::setLevel(double level) {
    pillCore_->setLevel(level);
    orbCore_->setLevel(level);
    waveform_->setLevel(level);
}

void MiniOverlayWindow::setAccent(const QColor &primary, const QColor &secondary) {
    waveform_->setColors(primary, secondary);
}

void MiniOverlayWindow::setHotkeyBadge(const QString &badge) {
    hotkeyLabel_->setText(badge);
}

void MiniOverlayWindow::setHandsFree(bool enabled) {
    const QSignalBlocker block(handsFreeBtn_);
    handsFreeBtn_->setChecked(enabled);
}

void MiniOverlayWindow::setStatusLine(const QString &text) {
    const QString compact = text.size() > 36 ? text.left(35) + u"…"_s : text;
    statusLabel_->setText(compact);
}

void MiniOverlayWindow::showQuickReply(const QString &title, const QString &body) {
    if (orbCollapsed_) setOrbCollapsed(false);
    replyTitle_->setText(title);
    replyBody_->setText(body.size() > 420 ? body.left(419) + u"…"_s : body);
    replyCard_->setVisible(true);
    replyCard_->adjustSize();
    if (layout()) layout()->activate();
    adjustSize();
    replyAutoHide_.start();
}

void MiniOverlayWindow::clearQuickReply() {
    replyAutoHide_.stop();
    replyCard_->setVisible(false);
    adjustSize();
}

void MiniOverlayWindow::setCallActive(bool active, const QString &label) {
    callActive_ = active;
    callBadge_->setVisible(active);
    callBadge_->setText(label.isEmpty() ? tr("● IN CALL") : label);
    repositionDefault();
}

void MiniOverlayWindow::setOrbCollapsed(bool collapsed) {
    if (orbCollapsed_ == collapsed) return;
    orbCollapsed_ = collapsed;
    pillFrame_->setVisible(!collapsed);
    if (collapsed) replyCard_->setVisible(false);
    orbFrame_->setVisible(collapsed);
    adjustSize();
    applyGeometryForState();
}

void MiniOverlayWindow::repositionDefault() {
    adjustSize();
    applyGeometryForState();
}

void MiniOverlayWindow::applyGeometryForState() {
    const QScreen *screen = QGuiApplication::primaryScreen();
    if (!screen) return;
    const QRect area = screen->availableGeometry();
    if (orbCollapsed_) {
        move(area.right() - width() - 18, area.top() + 20);
    } else if (callActive_) {
        // Step aside cleanly to top-right during active calls
        move(area.right() - width() - 20, area.top() + 14);
    } else {
        move(area.center().x() - width() / 2, area.top() + 14);
    }
}

void MiniOverlayWindow::mousePressEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton) {
        dragging_ = true;
        pressGlobal_ = event->globalPosition().toPoint();
        dragOffset_ = pressGlobal_ - frameGeometry().topLeft();
        event->accept();
    }
}

void MiniOverlayWindow::mouseMoveEvent(QMouseEvent *event) {
    if (dragging_) {
        move(event->globalPosition().toPoint() - dragOffset_);
        event->accept();
    }
}

void MiniOverlayWindow::mouseReleaseEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton && dragging_) {
        const QPoint moved = event->globalPosition().toPoint() - pressGlobal_;
        dragging_ = false;
        if (orbCollapsed_ && moved.manhattanLength() < 6) {
            setOrbCollapsed(false);
        }
        event->accept();
    }
}

} // namespace nexa
