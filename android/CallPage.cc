#include "CallPage.h"

#include "ui/NexaCoreWidget.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

using namespace Qt::StringLiterals;

namespace nexa {

CallPage::CallPage(QWidget *parent) : QWidget(parent) {
    setAutoFillBackground(false);
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 16, 14, 24);
    root->setSpacing(10);

    // Top row: "• PC LINK  /  Nexa — Windows" on left, "00:00" timer on right.
    auto *top = new QHBoxLayout();
    auto *leftCol = new QVBoxLayout();
    leftCol->setSpacing(2);
    auto *linkDot = new QLabel(u"●  PC LINK"_s, this);
    linkDot->setObjectName(u"sectionTag"_s);
    pcLink_ = new QLabel(u"Nexa — Windows"_s, this);
    pcLink_->setObjectName(u"mutedCaption"_s);
    leftCol->addWidget(linkDot);
    leftCol->addWidget(pcLink_);
    top->addLayout(leftCol);
    top->addStretch(1);
    timerLabel_ = new QLabel(u"00:00"_s, this);
    timerLabel_->setStyleSheet(u"font-family: Consolas, monospace; font-size: 14px; font-weight: 600;"_s);
    top->addWidget(timerLabel_, 0, Qt::AlignTop);
    root->addLayout(top);

    root->addStretch(1);

    // Center glowing core / hologram character.
    core_ = new NexaCoreWidget(this);
    core_->setDiameter(220);
    core_->setShowNodes(false);
    core_->setAvatarLook(AvatarLook::FemaleLight);
    root->addWidget(core_, 0, Qt::AlignCenter);

    personaLabel_ = new QLabel(u"NEXA"_s, this);
    personaLabel_->setAlignment(Qt::AlignCenter);
    personaLabel_->setStyleSheet(u"font-size: 24px; font-weight: 700; letter-spacing: 5px;"_s);
    root->addWidget(personaLabel_);

    stateLabel_ = new QLabel(u"●  Listening"_s, this);
    stateLabel_->setAlignment(Qt::AlignCenter);
    stateLabel_->setObjectName(u"voiceStatusPill"_s);
    root->addWidget(stateLabel_, 0, Qt::AlignCenter);

    reasonLabel_ = new QLabel(this);
    reasonLabel_->setAlignment(Qt::AlignCenter);
    reasonLabel_->setWordWrap(true);
    reasonLabel_->setObjectName(u"mutedCaption"_s);
    root->addWidget(reasonLabel_);

    root->addStretch(1);

    auto *keepOpen = new QLabel(tr("Keep this screen open during the call."), this);
    keepOpen->setAlignment(Qt::AlignCenter);
    keepOpen->setObjectName(u"mutedCaption"_s);
    root->addWidget(keepOpen);

    // Incoming call bar (Answer / Decline).
    incomingBar_ = new QWidget(this);
    auto *inLayout = new QHBoxLayout(incomingBar_);
    inLayout->setSpacing(36);
    inLayout->addStretch(1);
    declineBtn_ = new QPushButton(tr("Decline"), incomingBar_);
    declineBtn_->setObjectName(u"callDecline"_s);
    declineBtn_->setFixedSize(112, 56);
    answerBtn_ = new QPushButton(tr("Answer"), incomingBar_);
    answerBtn_->setObjectName(u"callAnswer"_s);
    answerBtn_->setFixedSize(112, 56);
    inLayout->addWidget(declineBtn_);
    inLayout->addWidget(answerBtn_);
    inLayout->addStretch(1);
    root->addWidget(incomingBar_);

    // Active call bar (Mute, Camera, Pocket, End) — compact so it fits 360px narrow screens cleanly.
    activeBar_ = new QWidget(this);
    auto *actLayout = new QHBoxLayout(activeBar_);
    actLayout->setContentsMargins(0, 0, 0, 0);
    actLayout->setSpacing(8);
    actLayout->addStretch(1);
    muteBtn_ = new QPushButton(tr("Mute"), activeBar_);
    muteBtn_->setCheckable(true);
    muteBtn_->setObjectName(u"topChip"_s);
    muteBtn_->setFixedSize(64, 48);
    cameraBtn_ = new QPushButton(tr("Camera"), activeBar_);
    cameraBtn_->setObjectName(u"topChip"_s);
    cameraBtn_->setFixedSize(68, 48);
    pocketBtn_ = new QPushButton(tr("Pocket"), activeBar_);
    pocketBtn_->setObjectName(u"topChip"_s);
    pocketBtn_->setFixedSize(64, 48);
    endBtn_ = new QPushButton(tr("End"), activeBar_);
    endBtn_->setObjectName(u"callEnd"_s);
    endBtn_->setFixedSize(68, 52);
    actLayout->addWidget(muteBtn_);
    actLayout->addWidget(cameraBtn_);
    actLayout->addWidget(pocketBtn_);
    actLayout->addWidget(endBtn_);
    actLayout->addStretch(1);
    root->addWidget(activeBar_);

    // Pocket lock overlay (dims screen to prevent accidental taps).
    pocketOverlay_ = new QWidget(this);
    pocketOverlay_->setStyleSheet(u"background: rgba(5, 7, 10, 235);"_s);
    auto *poLay = new QVBoxLayout(pocketOverlay_);
    auto *poBtn = new QPushButton(tr("Pocket Mode Active\nTap here to unlock"), pocketOverlay_);
    poBtn->setFlat(true);
    poBtn->setStyleSheet(u"color: #8b95a7; font-size: 14px; border: 1px dashed #252e3d; padding: 24px;"_s);
    poLay->addStretch(1);
    poLay->addWidget(poBtn, 0, Qt::AlignCenter);
    poLay->addStretch(1);
    pocketOverlay_->hide();

    connect(answerBtn_, &QPushButton::clicked, this, &CallPage::answerClicked);
    connect(declineBtn_, &QPushButton::clicked, this, &CallPage::declineClicked);
    connect(endBtn_, &QPushButton::clicked, this, &CallPage::endClicked);
    connect(muteBtn_, &QPushButton::toggled, this, [this](bool on) {
        muted_ = on;
        muteBtn_->setText(on ? tr("Unmute") : tr("Mute"));
        emit muteToggled(on);
    });
    connect(cameraBtn_, &QPushButton::clicked, this, &CallPage::cameraClicked);
    connect(pocketBtn_, &QPushButton::clicked, this, [this] { setPocketMode(true); });
    connect(poBtn, &QPushButton::clicked, this, [this] { setPocketMode(false); });

    tickTimer_.setInterval(500);
    connect(&tickTimer_, &QTimer::timeout, this, &CallPage::updateTimerText);
}

void CallPage::showIncoming(const QString &persona, const QString &reason) {
    phase_ = Phase::Incoming;
    setPocketMode(false);
    tickTimer_.stop();
    timerLabel_->setText(tr("RINGING"));
    personaLabel_->setText(persona.trimmed().isEmpty() ? u"NEXA"_s : persona.trimmed().toUpper());
    stateLabel_->setText(u"●  Incoming voice call"_s);
    reasonLabel_->setText(reason.isEmpty() ? tr("Your assistant is calling you…") : reason);
    reasonLabel_->show();
    core_->setMode(CoreMode::WakeWord);
    incomingBar_->show();
    activeBar_->hide();
}

void CallPage::showActive(const QString &persona) {
    phase_ = Phase::Active;
    setPocketMode(false);
    muted_ = false;
    muteBtn_->setChecked(false);
    personaLabel_->setText(persona.trimmed().isEmpty() ? u"NEXA"_s : persona.trimmed().toUpper());
    stateLabel_->setText(u"●  Listening"_s);
    reasonLabel_->hide();
    core_->setMode(CoreMode::Listening);
    incomingBar_->hide();
    activeBar_->show();
    callClock_.start();
    updateTimerText();
    tickTimer_.start();
}

void CallPage::setCallState(const QString &stateText, CoreMode mode) {
    stateLabel_->setText(u"●  "_s + stateText);
    core_->setMode(mode);
}

void CallPage::setLevel(double level) {
    level_ = std::clamp(level, 0.0, 1.0);
    core_->setLevel(level_);
    update();
}

void CallPage::setAvatarLook(AvatarLook look) {
    core_->setAvatarLook(look);
}

void CallPage::setMuted(bool muted) {
    muted_ = muted;
    muteBtn_->setChecked(muted);
}

void CallPage::updateTimerText() {
    if (phase_ != Phase::Active) return;
    const qint64 secs = callClock_.elapsed() / 1000;
    timerLabel_->setText(u"%1:%2"_s.arg(secs / 60, 2, 10, u'0').arg(secs % 60, 2, 10, u'0'));
}

void CallPage::setPocketMode(bool on) {
    pocket_ = on;
    if (pocketOverlay_) {
        pocketOverlay_->setGeometry(rect());
        pocketOverlay_->setVisible(on);
        if (on) pocketOverlay_->raise();
    }
}

void CallPage::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.fillRect(rect(), QColor(u"#070A0F"_s));
    // Subtle HUD coordinate grid.
    p.setPen(QColor(34, 211, 238, 14));
    for (int x = 0; x < width(); x += 28) p.drawLine(x, 0, x, height());
    for (int y = 0; y < height(); y += 28) p.drawLine(0, y, width(), y);

    // Subtle live waveform strip positioned cleanly below the status / reason label.
    const int bars = 26;
    const int cy = (reasonLabel_ && reasonLabel_->isVisible() && !reasonLabel_->text().isEmpty())
                       ? reasonLabel_->geometry().bottom() + 20
                       : height() / 2 + 128;
    const int span = std::min(width() - 80, 210);
    const int x0 = (width() - span) / 2;
    p.setPen(Qt::NoPen);
    for (int i = 0; i < bars; ++i) {
        const double env = std::sin(double(i) / (bars - 1) * 3.14159265);
        const double amp = std::max(0.12, level_ * env);
        const int h = std::max(3, int(amp * 22.0));
        const int x = x0 + i * span / bars;
        p.setBrush(QColor(34, 211, 238, 175));
        p.drawRoundedRect(x, cy - h / 2, 3, h, 1.5, 1.5);
    }
    if (pocket_ && pocketOverlay_) pocketOverlay_->setGeometry(rect());
}

} // namespace nexa
