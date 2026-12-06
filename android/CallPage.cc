#include "CallPage.h"

#include "ui/NexaCoreWidget.h"

#include <QApplication>
#include <QClipboard>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPaintEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QResizeEvent>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

using namespace Qt::StringLiterals;

namespace nexa {

CallPage::CallPage(QWidget *parent) : QWidget(parent) {
    setAutoFillBackground(false);
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 14, 14, 20);
    root->setSpacing(8);

    // Top row: "• PC LINK / route" on left, Pocket lock chip + "00:00" timer on right.
    auto *top = new QHBoxLayout();
    top->setSpacing(6);
    auto *leftCol = new QVBoxLayout();
    leftCol->setSpacing(2);
    auto *linkDot = new QLabel(u"●  PC LINK"_s, this);
    linkDot->setObjectName(u"sectionTag"_s);
    pcLink_ = new QLabel(tr("Nexa PC · Live Call"), this);
    pcLink_->setObjectName(u"mutedCaption"_s);
    leftCol->addWidget(linkDot);
    leftCol->addWidget(pcLink_);
    top->addLayout(leftCol, 1);

    pocketBtn_ = new QPushButton(tr("Pocket"), this);
    pocketBtn_->setObjectName(u"topChip"_s);
    pocketBtn_->setCursor(Qt::PointingHandCursor);
    pocketBtn_->setFixedHeight(28);
    top->addWidget(pocketBtn_, 0, Qt::AlignTop);

    timerLabel_ = new QLabel(u"00:00"_s, this);
    timerLabel_->setStyleSheet(u"font-family: Consolas, monospace; font-size: 14px; font-weight: 600; padding-top: 4px;"_s);
    top->addWidget(timerLabel_, 0, Qt::AlignTop);
    root->addLayout(top);

    // Live call body (core + status + rolling caption + side-by-side tasks tray).
    liveBody_ = new QWidget(this);
    auto *liveLay = new QVBoxLayout(liveBody_);
    liveLay->setContentsMargins(0, 0, 0, 0);
    liveLay->setSpacing(6);

    core_ = new NexaCoreWidget(liveBody_);
    core_->setDiameter(0);
    core_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    core_->setMinimumSize(180, 210);
    core_->setShowNodes(false);
    core_->setInteractive3d(true);
    core_->setAvatarLook(AvatarLook::FemaleLight);
    liveLay->addWidget(core_, 1);

    personaLabel_ = new QLabel(u"NEXA"_s, liveBody_);
    personaLabel_->setAlignment(Qt::AlignCenter);
    personaLabel_->setStyleSheet(u"font-size: 22px; font-weight: 700; letter-spacing: 5px;"_s);
    liveLay->addWidget(personaLabel_);

    stateLabel_ = new QLabel(u"●  Listening"_s, liveBody_);
    stateLabel_->setAlignment(Qt::AlignCenter);
    stateLabel_->setObjectName(u"voiceStatusPill"_s);
    liveLay->addWidget(stateLabel_, 0, Qt::AlignCenter);

    reasonLabel_ = new QLabel(liveBody_);
    reasonLabel_->setAlignment(Qt::AlignCenter);
    reasonLabel_->setWordWrap(true);
    reasonLabel_->setObjectName(u"mutedCaption"_s);
    liveLay->addWidget(reasonLabel_);

    captionLabel_ = new QLabel(liveBody_);
    captionLabel_->setAlignment(Qt::AlignCenter);
    captionLabel_->setWordWrap(true);
    captionLabel_->setStyleSheet(
        u"color: #cbd5e1; font-size: 12px; padding: 6px 10px; background: rgba(15, 23, 42, 140); border-radius: 8px;"_s);
    captionLabel_->hide();
    liveLay->addWidget(captionLabel_);

    // Side-by-side background tasks launched while speaking on the call.
    tasksWrap_ = new QWidget(liveBody_);
    auto *twLay = new QVBoxLayout(tasksWrap_);
    twLay->setContentsMargins(0, 4, 0, 0);
    twLay->setSpacing(4);
    tasksHeader_ = new QLabel(tr("SIDE-BY-SIDE TASKS"), tasksWrap_);
    tasksHeader_->setObjectName(u"sectionTag"_s);
    tasksList_ = new QListWidget(tasksWrap_);
    tasksList_->setMaximumHeight(92);
    tasksList_->setSelectionMode(QAbstractItemView::NoSelection);
    tasksList_->setFocusPolicy(Qt::NoFocus);
    tasksList_->setStyleSheet(
        u"QListWidget { background: rgba(15, 23, 42, 165); border: 1px solid #253047; border-radius: 8px; font-size: 11px; color: #e2e8f0; }"
        "QListWidget::item { padding: 4px 6px; }"_s);
    twLay->addWidget(tasksHeader_);
    twLay->addWidget(tasksList_);
    tasksWrap_->hide();
    liveLay->addWidget(tasksWrap_);

    root->addWidget(liveBody_, 1);

    // Post-call summary card (shown after hangup when a summary arrives).
    summaryPanel_ = new QWidget(this);
    auto *sumLay = new QVBoxLayout(summaryPanel_);
    sumLay->setContentsMargins(2, 12, 2, 8);
    sumLay->setSpacing(10);
    auto *sumHeading = new QLabel(tr("Call Summary"), summaryPanel_);
    sumHeading->setStyleSheet(u"font-size: 20px; font-weight: 700;"_s);
    summaryMeta_ = new QLabel(summaryPanel_);
    summaryMeta_->setObjectName(u"mutedCaption"_s);
    summaryText_ = new QPlainTextEdit(summaryPanel_);
    summaryText_->setReadOnly(true);
    summaryText_->setStyleSheet(
        u"background: rgba(15, 23, 42, 200); color: #e2e8f0; border: 1px solid #2a3449; border-radius: 10px; padding: 10px; font-size: 13px;"_s);
    auto *sumBtns = new QHBoxLayout;
    sumBtns->setSpacing(10);
    auto *copyBtn = new QPushButton(tr("Copy Summary"), summaryPanel_);
    copyBtn->setObjectName(u"topChip"_s);
    copyBtn->setMinimumHeight(44);
    auto *doneBtn = new QPushButton(tr("Back to Chat"), summaryPanel_);
    doneBtn->setObjectName(u"primary"_s);
    doneBtn->setMinimumHeight(44);
    sumBtns->addWidget(copyBtn);
    sumBtns->addWidget(doneBtn, 1);
    sumLay->addWidget(sumHeading);
    sumLay->addWidget(summaryMeta_);
    sumLay->addWidget(summaryText_, 1);
    sumLay->addLayout(sumBtns);
    summaryPanel_->hide();
    root->addWidget(summaryPanel_, 1);

    // Incoming call bar (Answer / Decline).
    incomingBar_ = new QWidget(this);
    auto *inLayout = new QHBoxLayout(incomingBar_);
    inLayout->setSpacing(28);
    inLayout->addStretch(1);
    declineBtn_ = new QPushButton(tr("Decline"), incomingBar_);
    declineBtn_->setObjectName(u"callDecline"_s);
    declineBtn_->setFixedSize(112, 54);
    answerBtn_ = new QPushButton(tr("Answer"), incomingBar_);
    answerBtn_->setObjectName(u"callAnswer"_s);
    answerBtn_->setFixedSize(112, 54);
    inLayout->addWidget(declineBtn_);
    inLayout->addWidget(answerBtn_);
    inLayout->addStretch(1);
    root->addWidget(incomingBar_);

    // Active call bar (Mute, Speak/Send, Summary, End) — 296px total, fits 360px narrow Android screens cleanly.
    activeBar_ = new QWidget(this);
    auto *actLayout = new QHBoxLayout(activeBar_);
    actLayout->setContentsMargins(0, 0, 0, 0);
    actLayout->setSpacing(8);
    actLayout->addStretch(1);
    muteBtn_ = new QPushButton(tr("Mute"), activeBar_);
    muteBtn_->setCheckable(true);
    muteBtn_->setObjectName(u"topChip"_s);
    muteBtn_->setFixedSize(64, 48);
    speakBtn_ = new QPushButton(tr("Speak"), activeBar_);
    speakBtn_->setObjectName(u"topChip"_s);
    speakBtn_->setFixedSize(68, 48);
    speakBtn_->setToolTip(tr("Tap to send what you just said or start speaking immediately"));
    summaryBtn_ = new QPushButton(tr("Recap"), activeBar_);
    summaryBtn_->setObjectName(u"topChip"_s);
    summaryBtn_->setFixedSize(64, 48);
    summaryBtn_->setToolTip(tr("Summarize our conversation and side-by-side tasks now"));
    endBtn_ = new QPushButton(tr("End"), activeBar_);
    endBtn_->setObjectName(u"callEnd"_s);
    endBtn_->setFixedSize(68, 52);
    actLayout->addWidget(muteBtn_);
    actLayout->addWidget(speakBtn_);
    actLayout->addWidget(summaryBtn_);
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
    connect(speakBtn_, &QPushButton::clicked, this, &CallPage::speakClicked);
    connect(summaryBtn_, &QPushButton::clicked, this, &CallPage::summarizeClicked);
    connect(pocketBtn_, &QPushButton::clicked, this, [this] { setPocketMode(true); });
    connect(poBtn, &QPushButton::clicked, this, [this] { setPocketMode(false); });
    connect(copyBtn, &QPushButton::clicked, this, [this] {
        if (QClipboard *cb = QApplication::clipboard()) cb->setText(summaryText_->toPlainText());
    });
    connect(doneBtn, &QPushButton::clicked, this, &CallPage::summaryDoneClicked);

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
    captionLabel_->hide();
    tasksList_->clear();
    taskItems_.clear();
    tasksWrap_->hide();
    core_->setMode(CoreMode::WakeWord);
    liveBody_->show();
    summaryPanel_->hide();
    pocketBtn_->hide();
    incomingBar_->show();
    activeBar_->hide();
}

void CallPage::showActive(const QString &persona, const QString &via) {
    phase_ = Phase::Active;
    setPocketMode(false);
    muted_ = false;
    recording_ = false;
    muteBtn_->setChecked(false);
    speakBtn_->setText(tr("Speak"));
    setRouteLabel(via);
    personaLabel_->setText(persona.trimmed().isEmpty() ? u"NEXA"_s : persona.trimmed().toUpper());
    stateLabel_->setText(u"●  Listening"_s);
    reasonLabel_->hide();
    captionLabel_->setText(tr("Talk naturally — say any task and I'll run it side-by-side."));
    captionLabel_->show();
    tasksList_->clear();
    taskItems_.clear();
    tasksWrap_->hide();
    core_->setMode(CoreMode::Listening);
    liveBody_->show();
    summaryPanel_->hide();
    pocketBtn_->show();
    incomingBar_->hide();
    activeBar_->show();
    callClock_.start();
    updateTimerText();
    tickTimer_.start();
}

void CallPage::showSummary(const QString &summary, int durationSec) {
    phase_ = Phase::Summary;
    setPocketMode(false);
    tickTimer_.stop();
    timerLabel_->setText(tr("ENDED"));
    const QString dur = durationSec > 0
                            ? u"%1:%2"_s.arg(durationSec / 60, 2, 10, QChar(u'0')).arg(durationSec % 60, 2, 10, QChar(u'0'))
                            : timerLabel_->text();
    summaryMeta_->setText(tr("Saved to your phone & PC · Duration %1").arg(dur));
    summaryText_->setPlainText(summary);
    liveBody_->hide();
    incomingBar_->hide();
    activeBar_->hide();
    pocketBtn_->hide();
    summaryPanel_->show();
}

void CallPage::setRouteLabel(const QString &via) {
    if (!pcLink_) return;
    pcLink_->setText(via.trimmed().isEmpty() ? tr("Nexa PC · Live Call") : tr("Nexa PC · via %1").arg(via));
}

void CallPage::setCallState(const QString &stateText, CoreMode mode) {
    stateLabel_->setText(u"●  "_s + stateText);
    core_->setMode(mode);
}

void CallPage::setRecording(bool recording) {
    recording_ = recording;
    if (speakBtn_) speakBtn_->setText(recording ? tr("Send") : tr("Speak"));
}

void CallPage::setCaption(const QString &speaker, const QString &text) {
    if (!captionLabel_ || text.trimmed().isEmpty()) return;
    const QString prefix = speaker == u"user"_s   ? tr("You: ")
                         : speaker == u"system"_s ? tr("Task: ")
                                                  : tr("Nexa: ");
    QString body = text.simplified();
    if (body.size() > 140) body = body.left(139).trimmed() + u"…"_s;
    captionLabel_->setText(prefix + body);
    captionLabel_->show();
}

void CallPage::upsertTask(quint64 taskId, const QString &title, const QString &status, const QString &detail) {
    if (!tasksList_) return;
    const QString icon = status == u"done"_s   ? u"✓"_s
                       : status == u"failed"_s ? u"✗"_s
                                               : u"⏳"_s;
    QString line = u"%1  %2"_s.arg(icon, title);
    if (!detail.trimmed().isEmpty()) line += u" — "_s + detail.simplified().left(70);
    QListWidgetItem *item = taskItems_.value(taskId, nullptr);
    if (!item) {
        item = new QListWidgetItem(line, tasksList_);
        taskItems_.insert(taskId, item);
    } else {
        item->setText(line);
    }
    tasksList_->scrollToBottom();
    tasksHeader_->setText(tr("SIDE-BY-SIDE TASKS (%1)").arg(tasksList_->count()));
    tasksWrap_->show();
}

void CallPage::setLevel(double level) {
    level_ = std::clamp(level, 0.0, 1.0);
    core_->setLevel(level_);
    // Throttle waveform bar repaints to ~18 Hz and dirty only the compact bar strip (never full screen).
    if (!levelPaintClock_.isValid() || levelPaintClock_.elapsed() >= 55) {
        levelPaintClock_.start();
        update(waveStripRect());
    }
}

void CallPage::setAvatarLook(AvatarLook look) {
    core_->setAvatarLook(look);
}

void CallPage::setAvatarShape(AvatarShape shape) {
    core_->setAvatarShape(shape);
}

void CallPage::setCustomAvatarPixmap(const QPixmap &pixmap) {
    core_->setCustomAvatarPixmap(pixmap);
}

void CallPage::setMuted(bool muted) {
    muted_ = muted;
    muteBtn_->setChecked(muted);
}

void CallPage::updateTimerText() {
    if (phase_ != Phase::Active) return;
    const qint64 secs = callClock_.elapsed() / 1000;
    timerLabel_->setText(u"%1:%2"_s.arg(secs / 60, 2, 10, QChar(u'0')).arg(secs % 60, 2, 10, QChar(u'0')));
}

void CallPage::setPocketMode(bool on) {
    pocket_ = on;
    if (pocketOverlay_) {
        pocketOverlay_->setGeometry(rect());
        pocketOverlay_->setVisible(on);
        if (on) pocketOverlay_->raise();
    }
}

QRect CallPage::waveStripRect() const {
    const int cy = activeBar_ && activeBar_->isVisible() ? activeBar_->geometry().top() - 16 : height() - 96;
    return QRect(0, std::max(0, cy - 16), width(), 32);
}

void CallPage::rebuildBackgroundCache() {
    if (width() <= 0 || height() <= 0) {
        bgCache_ = {};
        return;
    }
    const qreal dpr = devicePixelRatioF();
    bgCache_ = QPixmap(QSize(std::max(1, int(std::ceil(width() * dpr))), std::max(1, int(std::ceil(height() * dpr)))));
    bgCache_.setDevicePixelRatio(dpr);
    bgCache_.fill(QColor(u"#070A0F"_s));
    QPainter bp(&bgCache_);
    bp.setPen(QColor(34, 211, 238, 14));
    for (int x = 0; x < width(); x += 28) bp.drawLine(x, 0, x, height());
    for (int y = 0; y < height(); y += 28) bp.drawLine(0, y, width(), y);
}

void CallPage::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    rebuildBackgroundCache();
    if (pocket_ && pocketOverlay_) pocketOverlay_->setGeometry(rect());
}

void CallPage::paintEvent(QPaintEvent *event) {
    QPainter p(this);
    if (bgCache_.isNull() || bgCache_.deviceIndependentSize().toSize() != size()) {
        rebuildBackgroundCache();
    }
    if (!bgCache_.isNull()) {
        const QRect dirty = event ? event->rect() : rect();
        const qreal dpr = bgCache_.devicePixelRatio();
        const QRectF src(dirty.x() * dpr, dirty.y() * dpr, dirty.width() * dpr, dirty.height() * dpr);
        p.drawPixmap(dirty, bgCache_, src);
    } else {
        p.fillRect(rect(), QColor(u"#070A0F"_s));
    }

    if (phase_ == Phase::Active || phase_ == Phase::Incoming) {
        const QRect strip = waveStripRect();
        if (!event || event->rect().intersects(strip)) {
            const int bars = 26;
            const int cy = strip.center().y();
            const int span = std::min(width() - 80, 210);
            const int x0 = (width() - span) / 2;
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(34, 211, 238, recording_ ? 210 : 120));
            for (int i = 0; i < bars; ++i) {
                const double env = std::sin(double(i) / (bars - 1) * 3.14159265);
                const double amp = std::max(0.12, level_ * env);
                const int h = std::max(3, int(amp * 20.0));
                const int x = x0 + i * span / bars;
                p.drawRoundedRect(x, cy - h / 2, 3, h, 1.5, 1.5);
            }
        }
    }
}

} // namespace nexa
