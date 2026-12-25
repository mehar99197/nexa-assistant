#include "app/LiveHudBar.h"

#include "ui/NexaChrome.h"
#include "ui/NexaCoreWidget.h"
#include "ui/NexaIcons.h"
#include "ui/NexaTheme.h"

#include <QCursor>
#include <QEvent>
#include <QFontMetrics>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScreen>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWindow>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(Q_OS_UNIX) && !defined(Q_OS_ANDROID) && !defined(Q_OS_MACOS)
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#endif

#include <algorithm>
#include <array>
#include <cmath>

using namespace Qt::StringLiterals;

namespace nexa {

namespace detail {

// Lightweight painted audio level bar visualizer for the Live HUD bar. Reacts smoothly to
// normalized 0..1 levels without extra timers and dims cleanly when voice input is muted.
class LiveWaveformWidget : public QWidget {
public:
    explicit LiveWaveformWidget(QWidget *parent = nullptr) : QWidget(parent) {
        setObjectName(u"liveWaveform"_s);
        setFixedSize(40, 20);
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
    }

    void setLevel(double level) {
        const double clamped = std::clamp(level, 0.0, 1.0);
        // Shift history gently outward from center for a symmetric living waveform.
        for (size_t i = bars_.size() - 1; i > 0; --i) {
            bars_[i] = bars_[i - 1] * 0.72 + clamped * 0.28;
        }
        bars_[0] = bars_[0] * 0.35 + clamped * 0.65;
        level_ = clamped;
        ++pulseStep_;
        update();
    }

    void setMuted(bool muted) {
        if (muted_ == muted) return;
        muted_ = muted;
        update();
    }

    void setColors(const QColor &accent, const QColor &muted) {
        accent_ = accent;
        mutedColor_ = muted;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);

        constexpr int kCount = 7;
        constexpr double kBarWidth = 3.0;
        constexpr double kGap = 2.5;
        const double totalW = kCount * kBarWidth + (kCount - 1) * kGap;
        const double startX = (width() - totalW) * 0.5;
        const double centerY = height() * 0.5;
        const double maxH = height() - 4.0;
        const double minH = 3.0;

        static constexpr std::array<double, kCount> kEnvelope{0.48, 0.74, 0.92, 1.0, 0.92, 0.74, 0.48};
        static constexpr std::array<size_t, kCount> kHistoryIdx{3, 2, 1, 0, 1, 2, 3};

        for (int i = 0; i < kCount; ++i) {
            double h = minH;
            QColor fill = mutedColor_;
            if (muted_) {
                fill.setAlphaF(0.38);
            } else {
                const double sample = bars_[kHistoryIdx[static_cast<size_t>(i)]];
                const double ripple = 0.85 + 0.15 * std::sin(static_cast<double>(pulseStep_ + i * 2) * 0.6);
                const double energy = std::clamp(sample * kEnvelope[static_cast<size_t>(i)] * ripple, 0.0, 1.0);
                h = minH + energy * (maxH - minH);
                fill = accent_;
                fill.setAlphaF(0.45 + 0.55 * std::max(energy, level_ * 0.5));
            }
            const double x = startX + i * (kBarWidth + kGap);
            const QRectF barRect(x, centerY - h * 0.5, kBarWidth, h);
            p.setPen(Qt::NoPen);
            p.setBrush(fill);
            p.drawRoundedRect(barRect, kBarWidth * 0.5, kBarWidth * 0.5);
        }
    }

private:
    std::array<double, 4> bars_{0.0, 0.0, 0.0, 0.0};
    double level_{0.0};
    bool muted_{false};
    int pulseStep_{0};
    QColor accent_{0x5B, 0xE3, 0xD6};
    QColor mutedColor_{0x98, 0xA4, 0xB3};
};

} // namespace detail

namespace {

QColor withAlpha(QColor c, double alpha) {
    c.setAlphaF(std::clamp(alpha, 0.0, 1.0));
    return c;
}

QString cssColor(const QColor &c) {
    return c.alpha() == 255 ? c.name(QColor::HexRgb) : c.name(QColor::HexArgb);
}

CoreMode coreModeFor(LivePhase phase) {
    switch (phase) {
    case LivePhase::Off: return CoreMode::Idle;
    case LivePhase::Starting: return CoreMode::WakeWord;
    case LivePhase::Watching: return CoreMode::WakeWord;
    case LivePhase::Listening: return CoreMode::Listening;
    case LivePhase::Thinking: return CoreMode::Thinking;
    case LivePhase::Acting: return CoreMode::Acting;
    case LivePhase::Guiding: return CoreMode::Speaking;
    case LivePhase::AwaitingApproval: return CoreMode::Acting;
    case LivePhase::PausedByUser: return CoreMode::Offline;
    case LivePhase::Stopping: return CoreMode::Offline;
    }
    return CoreMode::Idle;
}

} // namespace

LiveHudBar::LiveHudBar(QWidget *parent)
    : QWidget(parent, Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool),
      pack_(NexaThemes::resolve(NexaThemes::defaultId())) {
    setObjectName(u"liveHudBar"_s);
    setWindowTitle(u"Nexa Live"_s);
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAttribute(Qt::WA_ShowWithoutActivating, true);
    setFocusPolicy(Qt::NoFocus);
    setMinimumWidth(780);
    setMaximumWidth(1120);

    buildUi();
    applyTheme(pack_);
    applyVisualState();
}

LiveHudBar::~LiveHudBar() = default;

void LiveHudBar::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(6);

    // ---- Primary compact bar row ----
    auto *mainRow = new QHBoxLayout;
    mainRow->setContentsMargins(0, 0, 0, 0);
    mainRow->setSpacing(5);

    core_ = new NexaCoreWidget(this);
    core_->setObjectName(u"liveCore"_s);
    core_->setDiameter(24);
    core_->setShowNodes(false);
    core_->setShowLabels(false);
    core_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    mainRow->addWidget(core_);

    phaseLabel_ = new QLabel(LiveSessionState::phaseLabel(phase_), this);
    phaseLabel_->setObjectName(u"livePhaseLabel"_s);
    phaseLabel_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    mainRow->addWidget(phaseLabel_);

    latencyBadge_ = new QLabel(this);
    latencyBadge_->setObjectName(u"liveLatencyBadge"_s);
    latencyBadge_->setAlignment(Qt::AlignCenter);
    latencyBadge_->setMinimumWidth(46);
    latencyBadge_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    latencyBadge_->hide();
    mainRow->addWidget(latencyBadge_);

    waveform_ = new detail::LiveWaveformWidget(this);
    waveform_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    mainRow->addWidget(waveform_);

    // Mode toggle pill: Act | Guide
    modePill_ = new QFrame(this);
    modePill_->setObjectName(u"liveModePill"_s);
    modePill_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    auto *modeLayout = new QHBoxLayout(modePill_);
    modeLayout->setContentsMargins(2, 2, 2, 2);
    modeLayout->setSpacing(2);

    actButton_ = new QPushButton(tr("Act"), modePill_);
    actButton_->setObjectName(u"liveModeAct"_s);
    actButton_->setCheckable(true);
    actButton_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    actButton_->setCursor(Qt::PointingHandCursor);
    actButton_->setFocusPolicy(Qt::NoFocus);
    actButton_->setToolTip(tr("Act mode: Nexa can click, type, and annotate live"));

    guideButton_ = new QPushButton(tr("Guide"), modePill_);
    guideButton_->setObjectName(u"liveModeGuide"_s);
    guideButton_->setCheckable(true);
    guideButton_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    guideButton_->setCursor(Qt::PointingHandCursor);
    guideButton_->setFocusPolicy(Qt::NoFocus);
    guideButton_->setToolTip(tr("Guide mode: visual overlays and voice guidance only (no input tools)"));

    modeLayout->addWidget(actButton_);
    modeLayout->addWidget(guideButton_);
    mainRow->addWidget(modePill_);

    connect(actButton_, &QPushButton::clicked, this, [this] {
        if (mode_ == LiveModeKind::Act) {
            actButton_->setChecked(true);
            return;
        }
        setMode(LiveModeKind::Act);
        emit modeToggled(LiveModeKind::Act);
    });
    connect(guideButton_, &QPushButton::clicked, this, [this] {
        if (mode_ == LiveModeKind::Guide) {
            guideButton_->setChecked(true);
            return;
        }
        setMode(LiveModeKind::Guide);
        emit modeToggled(LiveModeKind::Guide);
    });

    // Engine badge pill (clickable to toggle Gemini Live <-> active Nexa provider)
    engineButton_ = new QPushButton(this);
    engineButton_->setObjectName(u"liveEngineBadge"_s);
    engineButton_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    engineButton_->setCursor(Qt::PointingHandCursor);
    engineButton_->setFocusPolicy(Qt::NoFocus);
    engineButton_->setToolTip(tr("Switch Live engine (Gemini Live ↔ OpenAI Realtime ↔ active Nexa provider)"));
    connect(engineButton_, &QPushButton::clicked, this, &LiveHudBar::engineToggleRequested);
    mainRow->addWidget(engineButton_);

    // Voice <-> Text input toggle (Ctrl+D)
    inputModeButton_ = new QToolButton(this);
    inputModeButton_->setObjectName(u"liveInputModeButton"_s);
    inputModeButton_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    inputModeButton_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    inputModeButton_->setCursor(Qt::PointingHandCursor);
    inputModeButton_->setFocusPolicy(Qt::NoFocus);
    inputModeButton_->setToolTip(tr("Switch Voice / Text input (Ctrl+D)"));
    connect(inputModeButton_, &QToolButton::clicked, this, &LiveHudBar::toggleInputMode);
    mainRow->addWidget(inputModeButton_);

    // Compact quick-prompt / live-steer text field
    textInput_ = new QLineEdit(this);
    textInput_->setObjectName(u"liveTextInput"_s);
    textInput_->setPlaceholderText(tr("Ask or steer… (Ctrl+D)"));
    textInput_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    textInput_->setMinimumWidth(116);
    textInput_->setClearButtonEnabled(true);
    textInput_->installEventFilter(this);
    connect(textInput_, &QLineEdit::returnPressed, this, &LiveHudBar::submitTextField);
    mainRow->addWidget(textInput_, 1);

    // Optional one-click "Do it for me" action in Guide mode (hidden until a guided target exists)
    doItButton_ = new QPushButton(tr("Do it"), this);
    doItButton_->setObjectName(u"liveDoItButton"_s);
    doItButton_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    doItButton_->setCursor(Qt::PointingHandCursor);
    doItButton_->setFocusPolicy(Qt::NoFocus);
    doItButton_->setToolTip(tr("Switch to Act mode and perform the highlighted target"));
    doItButton_->hide();
    connect(doItButton_, &QPushButton::clicked, this, &LiveHudBar::doItForMeRequested);
    mainRow->addWidget(doItButton_);

    // 1-click Screen Privacy Shield toggle (blinds screen vision while keeping voice/text active)
    privacyButton_ = new QToolButton(this);
    privacyButton_->setObjectName(u"livePrivacyButton"_s);
    privacyButton_->setCheckable(true);
    privacyButton_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    privacyButton_->setCursor(Qt::PointingHandCursor);
    privacyButton_->setFocusPolicy(Qt::NoFocus);
    privacyButton_->setToolTip(tr("Privacy Shield: hide screen from AI while keeping voice/text live"));
    connect(privacyButton_, &QToolButton::clicked, this, [this](bool checked) {
        setScreenBlinded(checked);
        emit screenBlindedToggled(checked);
    });
    mainRow->addWidget(privacyButton_);

    // Stop button (error accent)
    stopButton_ = new QPushButton(tr("Stop"), this);
    stopButton_->setObjectName(u"liveStopButton"_s);
    stopButton_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    stopButton_->setCursor(Qt::PointingHandCursor);
    stopButton_->setFocusPolicy(Qt::NoFocus);
    stopButton_->setToolTip(tr("Stop Live task / exit (or press Esc twice)"));
    connect(stopButton_, &QPushButton::clicked, this, &LiveHudBar::stopRequested);
    mainRow->addWidget(stopButton_);

    // Expand button (return to MainWindow / Mission Control)
    expandButton_ = new QToolButton(this);
    expandButton_->setObjectName(u"liveExpandButton"_s);
    expandButton_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    expandButton_->setCursor(Qt::PointingHandCursor);
    expandButton_->setFocusPolicy(Qt::NoFocus);
    expandButton_->setToolTip(tr("Expand to Mission Control"));
    connect(expandButton_, &QToolButton::clicked, this, &LiveHudBar::expandRequested);
    mainRow->addWidget(expandButton_);

    root->addLayout(mainRow);

    // ---- Contextual sub-strip 1: Live transcript / action ticker ----
    tickerStrip_ = new QFrame(this);
    tickerStrip_->setObjectName(u"liveTickerStrip"_s);
    auto *tickerLayout = new QHBoxLayout(tickerStrip_);
    tickerLayout->setContentsMargins(8, 3, 8, 3);
    tickerLayout->setSpacing(6);

    tickerLabel_ = new QLabel(tickerStrip_);
    tickerLabel_->setObjectName(u"liveTickerLabel"_s);
    tickerLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    tickerLayout->addWidget(tickerLabel_, 1);
    tickerStrip_->hide();
    root->addWidget(tickerStrip_);

    // ---- Contextual sub-strip 2: Inline Approval Strip ----
    approvalStrip_ = new QFrame(this);
    approvalStrip_->setObjectName(u"liveApprovalStrip"_s);
    auto *approvalLayout = new QHBoxLayout(approvalStrip_);
    approvalLayout->setContentsMargins(10, 6, 10, 6);
    approvalLayout->setSpacing(8);

    auto *approvalTextCol = new QVBoxLayout;
    approvalTextCol->setContentsMargins(0, 0, 0, 0);
    approvalTextCol->setSpacing(2);

    approvalTitle_ = new QLabel(approvalStrip_);
    approvalTitle_->setObjectName(u"liveApprovalTitle"_s);
    approvalTextCol->addWidget(approvalTitle_);

    approvalDetail_ = new QLabel(approvalStrip_);
    approvalDetail_->setObjectName(u"liveApprovalDetail"_s);
    approvalDetail_->setWordWrap(true);
    approvalTextCol->addWidget(approvalDetail_);

    approvalHint_ = new QLabel(tr("or say approve / deny"), approvalStrip_);
    approvalHint_->setObjectName(u"liveApprovalHint"_s);
    approvalTextCol->addWidget(approvalHint_);

    approvalLayout->addLayout(approvalTextCol, 1);

    approveButton_ = new QPushButton(tr("Approve"), approvalStrip_);
    approveButton_->setObjectName(u"liveApproveButton"_s);
    approveButton_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    approveButton_->setCursor(Qt::PointingHandCursor);
    approveButton_->setFocusPolicy(Qt::NoFocus);
    connect(approveButton_, &QPushButton::clicked, this, [this] {
        if (!pendingApprovalId_.has_value()) return;
        const quint64 id = *pendingApprovalId_;
        clearApproval();
        emit approvalDecided(id, true);
    });
    approvalLayout->addWidget(approveButton_);

    denyButton_ = new QPushButton(tr("Deny"), approvalStrip_);
    denyButton_->setObjectName(u"liveDenyButton"_s);
    denyButton_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    denyButton_->setCursor(Qt::PointingHandCursor);
    denyButton_->setFocusPolicy(Qt::NoFocus);
    connect(denyButton_, &QPushButton::clicked, this, [this] {
        if (!pendingApprovalId_.has_value()) return;
        const quint64 id = *pendingApprovalId_;
        clearApproval();
        emit approvalDecided(id, false);
    });
    approvalLayout->addWidget(denyButton_);

    approvalStrip_->hide();
    root->addWidget(approvalStrip_);

    // ---- Contextual sub-strip 3: Takeover Paused Strip ----
    pausedStrip_ = new QFrame(this);
    pausedStrip_->setObjectName(u"livePausedStrip"_s);
    auto *pausedLayout = new QHBoxLayout(pausedStrip_);
    pausedLayout->setContentsMargins(10, 6, 10, 6);
    pausedLayout->setSpacing(8);

    pausedLabel_ = new QLabel(pausedStrip_);
    pausedLabel_->setObjectName(u"livePausedLabel"_s);
    pausedLabel_->setWordWrap(true);
    pausedLayout->addWidget(pausedLabel_, 1);

    resumeButton_ = new QPushButton(tr("Resume"), pausedStrip_);
    resumeButton_->setObjectName(u"liveResumeButton"_s);
    resumeButton_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    resumeButton_->setCursor(Qt::PointingHandCursor);
    resumeButton_->setFocusPolicy(Qt::NoFocus);
    connect(resumeButton_, &QPushButton::clicked, this, &LiveHudBar::resumeRequested);
    pausedLayout->addWidget(resumeButton_);

    pausedStopButton_ = new QPushButton(tr("Stop"), pausedStrip_);
    pausedStopButton_->setObjectName(u"livePausedStopButton"_s);
    pausedStopButton_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    pausedStopButton_->setCursor(Qt::PointingHandCursor);
    pausedStopButton_->setFocusPolicy(Qt::NoFocus);
    connect(pausedStopButton_, &QPushButton::clicked, this, &LiveHudBar::stopRequested);
    pausedLayout->addWidget(pausedStopButton_);

    pausedStrip_->hide();
    root->addWidget(pausedStrip_);
}

void LiveHudBar::applyTheme(const ThemePack &pack) {
    pack_ = pack;
    const ThemeTokens &t = pack_.tokens;

    if (core_) {
        core_->setIdleColor(t.idle);
        core_->setWakeColor(t.wake);
        core_->setListenColor(t.listen);
        core_->setSttColor(t.stt);
        core_->setThinkColor(t.think);
        core_->setActColor(t.act);
        core_->setSpeakColor(t.speak);
        core_->setFastColor(t.fast);
        core_->setErrorColor(t.error);
        core_->setPanelColor(t.panel);
        core_->setLineColor(t.line);
        core_->setMutedColor(t.muted);
        core_->setTextColor(t.text);
        core_->setGroundColor(t.ground);
        core_->setStyle(pack_.style);
    }

    if (waveform_) {
        waveform_->setColors(t.listen, t.muted);
    }

    const QString mono = NexaTheme::monoFamily();
    const QString sheet = uR"(
        QWidget#liveHudBar {
            background: transparent;
            color: %1;
        }
        QLabel#livePhaseLabel {
            background: transparent;
            color: %1;
            font-family: "%2";
            font-size: 11px;
            font-weight: 700;
        }
        QLabel#liveLatencyBadge {
            background: %3;
            color: %5;
            border: 1px solid %4;
            border-radius: 7px;
            padding: 2px 6px;
            font-family: "%2";
            font-size: 10px;
            font-weight: 600;
        }
        QToolButton#livePrivacyButton {
            background: %3;
            color: %1;
            border: 1px solid %4;
            border-radius: 9px;
            padding: 3px 6px;
            min-width: 20px;
            min-height: 20px;
        }
        QToolButton#livePrivacyButton:hover {
            background: %9;
            border-color: %6;
        }
        QToolButton#livePrivacyButton:checked {
            background: %12;
            border-color: %14;
        }
        QFrame#liveModePill {
            background: %3;
            border: 1px solid %4;
            border-radius: 9px;
        }
        QPushButton#liveModeAct, QPushButton#liveModeGuide {
            background: transparent;
            color: %5;
            border: 0;
            border-radius: 7px;
            padding: 3px 9px;
            font-size: 11px;
            font-weight: 600;
        }
        QPushButton#liveModeAct:hover, QPushButton#liveModeGuide:hover {
            color: %1;
        }
        QPushButton#liveModeAct:checked {
            background: %6;
            color: %7;
        }
        QPushButton#liveModeGuide:checked {
            background: %8;
            color: %7;
        }
        QPushButton#liveEngineBadge {
            background: %3;
            color: %1;
            border: 1px solid %4;
            border-radius: 9px;
            padding: 4px 9px;
            font-family: "%2";
            font-size: 10px;
            font-weight: 600;
        }
        QPushButton#liveEngineBadge:hover {
            background: %9;
            border-color: %6;
        }
        QToolButton#liveInputModeButton {
            background: %3;
            color: %1;
            border: 1px solid %4;
            border-radius: 9px;
            padding: 3px 8px;
            font-size: 11px;
            font-weight: 600;
        }
        QToolButton#liveInputModeButton:hover {
            background: %9;
            border-color: %5;
        }
        QLineEdit#liveTextInput {
            background: %3;
            color: %1;
            border: 1px solid %4;
            border-radius: 9px;
            padding: 4px 9px;
            font-size: 12px;
        }
        QLineEdit#liveTextInput:focus {
            border-color: %6;
            background: %9;
        }
        QPushButton#liveDoItButton {
            background: %10;
            color: %6;
            border: 1px solid %11;
            border-radius: 9px;
            padding: 4px 9px;
            font-size: 11px;
            font-weight: 700;
        }
        QPushButton#liveDoItButton:hover {
            background: %6;
            color: %7;
        }
        QPushButton#liveStopButton, QPushButton#livePausedStopButton {
            background: %12;
            color: %13;
            border: 1px solid %14;
            border-radius: 9px;
            padding: 4px 10px;
            font-size: 11px;
            font-weight: 700;
        }
        QPushButton#liveStopButton:hover, QPushButton#livePausedStopButton:hover {
            background: %13;
            color: %15;
        }
        QToolButton#liveExpandButton {
            background: %3;
            color: %1;
            border: 1px solid %4;
            border-radius: 9px;
            padding: 3px 6px;
            min-width: 20px;
            min-height: 20px;
        }
        QToolButton#liveExpandButton:hover {
            background: %9;
            border-color: %5;
        }
        QFrame#liveTickerStrip {
            background: %16;
            border: 1px solid %4;
            border-radius: 8px;
        }
        QLabel#liveTickerLabel {
            background: transparent;
            color: %5;
            font-size: 11px;
        }
        QFrame#liveApprovalStrip {
            background: %9;
            border: 1px solid %17;
            border-radius: 9px;
        }
        QLabel#liveApprovalTitle {
            background: transparent;
            color: %17;
            font-family: "%2";
            font-size: 11px;
            font-weight: 700;
        }
        QLabel#liveApprovalDetail {
            background: transparent;
            color: %1;
            font-size: 11px;
        }
        QLabel#liveApprovalHint {
            background: transparent;
            color: %5;
            font-family: "%2";
            font-size: 10px;
        }
        QPushButton#liveApproveButton {
            background: %17;
            color: %7;
            border: 0;
            border-radius: 8px;
            padding: 5px 12px;
            font-size: 11px;
            font-weight: 700;
        }
        QPushButton#liveApproveButton:hover {
            background: %6;
        }
        QPushButton#liveDenyButton {
            background: transparent;
            color: %17;
            border: 1px solid %17;
            border-radius: 8px;
            padding: 5px 11px;
            font-size: 11px;
            font-weight: 600;
        }
        QPushButton#liveDenyButton:hover {
            background: %12;
            color: %13;
            border-color: %13;
        }
        QFrame#livePausedStrip {
            background: %9;
            border: 1px solid %14;
            border-radius: 9px;
        }
        QLabel#livePausedLabel {
            background: transparent;
            color: %1;
            font-size: 11px;
            font-weight: 600;
        }
        QPushButton#liveResumeButton {
            background: %6;
            color: %7;
            border: 0;
            border-radius: 8px;
            padding: 5px 12px;
            font-size: 11px;
            font-weight: 700;
        }
        QPushButton#liveResumeButton:hover {
            background: %18;
        }
    )"_s
        .arg(cssColor(t.text),                          // %1
             mono,                                      // %2
             cssColor(withAlpha(t.ground, 0.78)),       // %3
             cssColor(t.line),                          // %4
             cssColor(t.muted),                         // %5
             cssColor(t.idle),                          // %6
             cssColor(t.onAccent),                      // %7
             cssColor(t.speak),                         // %8
             cssColor(t.panelRaised))                   // %9
        .arg(cssColor(withAlpha(t.idle, 0.16)),         // %10
             cssColor(withAlpha(t.idle, 0.55)),         // %11
             cssColor(withAlpha(t.error, 0.16)),        // %12
             cssColor(t.error),                         // %13
             cssColor(withAlpha(t.error, 0.52)),        // %14
             cssColor(t.ground),                        // %15
             cssColor(withAlpha(t.ground, 0.55)),       // %16
             cssColor(t.act),                           // %17
             cssColor(t.listen));                       // %18

    setStyleSheet(sheet);

    if (stopButton_) {
        stopButton_->setIconSize(QSize(14, 14));
        stopButton_->setIcon(NexaIcons::icon(NexaIcons::Kind::Stop, t.error, 14));
        stopButton_->updateGeometry();
    }
    if (expandButton_) {
        expandButton_->setIconSize(QSize(15, 15));
        expandButton_->setIcon(NexaIcons::icon(NexaIcons::Kind::Screen, t.text, 15));
        expandButton_->updateGeometry();
    }
    applyVisualState();
    update();
}

void LiveHudBar::setPhase(LivePhase phase) {
    phase_ = phase;
    applyVisualState();
    update();
}

void LiveHudBar::setMode(LiveModeKind mode) {
    mode_ = mode;
    if (mode_ == LiveModeKind::Act && doItButton_) {
        doItButton_->hide();
    }
    applyVisualState();
    update();
}

void LiveHudBar::setEngine(LiveEngineKind engine, const QString &providerLabel) {
    engine_ = engine;
    providerLabel_ = providerLabel.trimmed();
    applyVisualState();
}

void LiveHudBar::setInputMode(LiveInputMode inputMode) {
    if (inputMode_ == inputMode) return;
    inputMode_ = inputMode;
    applyVisualState();
}

void LiveHudBar::setMicMuted(bool muted) {
    micMuted_ = muted;
    applyVisualState();
}

void LiveHudBar::setScreenBlinded(bool blinded) {
    if (screenBlinded_ == blinded) return;
    screenBlinded_ = blinded;
    applyVisualState();
}

void LiveHudBar::setLatencyMetrics(const QString &badgeText, const QString &tooltip) {
    if (!latencyBadge_) return;
    const QString clean = badgeText.trimmed();
    const bool show = !clean.isEmpty();
    const bool visibilityChanged = (latencyBadge_->isVisible() != show);
    const bool textChanged = (latencyBadge_->text() != clean);
    const bool tipChanged = (latencyBadge_->toolTip() != tooltip);
    if (!visibilityChanged && !textChanged && !tipChanged) return;

    if (tipChanged) latencyBadge_->setToolTip(tooltip);
    if (textChanged) latencyBadge_->setText(clean);
    if (visibilityChanged) latencyBadge_->setVisible(show);

    // Avoid a 2–5 Hz full-window relayout/move jitter on every captured video frame: only re-run
    // layout geometry when badge visibility toggles or the new text needs more width than allocated.
    if (visibilityChanged || (textChanged && show && latencyBadge_->sizeHint().width() > latencyBadge_->width())) {
        latencyBadge_->updateGeometry();
        refreshLayoutGeometry();
    }
}

QString LiveHudBar::latencyBadgeText() const {
    return latencyBadge_ ? latencyBadge_->text() : QString();
}

void LiveHudBar::setAudioLevel(double level) {
    audioLevel_ = std::clamp(level, 0.0, 1.0);
    if (core_) core_->setLevel(audioLevel_);
    if (waveform_) waveform_->setLevel(audioLevel_);
}

void LiveHudBar::setTranscriptTicker(const QString &text) {
    tickerFullText_ = text.simplified();
    const bool show = !tickerFullText_.isEmpty();
    if (tickerStrip_) {
        tickerStrip_->setVisible(show);
        if (show) refreshTickerElision();
    }
    refreshLayoutGeometry();
}

void LiveHudBar::showApproval(quint64 actionId, const QString &tool, const QString &summary, const QString &risk) {
    pendingApprovalId_ = actionId;
    if (approvalTitle_) {
        approvalTitle_->setText(tr("Approval needed · %1").arg(tool.isEmpty() ? tr("action") : tool));
    }
    if (approvalDetail_) {
        QString detail = summary.trimmed();
        const QString cleanRisk = risk.trimmed();
        if (!cleanRisk.isEmpty()) {
            detail = detail.isEmpty() ? cleanRisk : u"%1 — %2"_s.arg(detail, cleanRisk);
        }
        approvalDetail_->setText(detail.isEmpty() ? tr("Confirm this sensitive action before Nexa proceeds.") : detail);
    }
    if (approvalStrip_) approvalStrip_->show();
    refreshLayoutGeometry();
}

void LiveHudBar::clearApproval() {
    pendingApprovalId_.reset();
    if (approvalStrip_) approvalStrip_->hide();
    refreshLayoutGeometry();
}

void LiveHudBar::showPaused(const QString &reason) {
    const QString clean = reason.trimmed();
    if (pausedLabel_) {
        pausedLabel_->setText(clean.isEmpty() ? tr("Paused") : tr("Paused — %1").arg(clean));
    }
    if (pausedStrip_) pausedStrip_->show();
    refreshLayoutGeometry();
}

void LiveHudBar::clearPaused() {
    if (pausedStrip_) pausedStrip_->hide();
    refreshLayoutGeometry();
}

bool LiveHudBar::isPausedVisible() const {
    return pausedStrip_ && !pausedStrip_->isHidden();
}

void LiveHudBar::setGuidedTargetAvailable(bool available, const QString &label) {
    if (!doItButton_) return;
    const bool show = available && mode_ == LiveModeKind::Guide;
    doItButton_->setVisible(show);
    if (show) {
        doItButton_->setText(tr("Do it"));
        doItButton_->setToolTip(
            label.trimmed().isEmpty()
                ? tr("Switch to Act mode and perform the highlighted target")
                : tr("Switch to Act mode and act on “%1”").arg(label.trimmed()));
    }
    refreshLayoutGeometry();
}

void LiveHudBar::anchorToTopCenter(QScreen *screen) {
    QScreen *target = screen;
    if (!target) target = QGuiApplication::screenAt(QCursor::pos());
    if (!target) target = QGuiApplication::primaryScreen();
    if (!target) return;

    userMoved_ = false;
    refreshLayoutGeometry();
    const QRect avail = target->availableGeometry();
    const int x = avail.x() + std::max(0, (avail.width() - width()) / 2);
    const int y = avail.y() + 14;
    move(x, y);
    pinOnCompositor();
}

void LiveHudBar::focusTextInput() {
    if (!textInput_) return;
    if (inputMode_ != LiveInputMode::Text) {
        inputMode_ = LiveInputMode::Text;
        applyVisualState();
    }
    activateWindow();
    textInput_->setFocus(Qt::ShortcutFocusReason);
    textInput_->selectAll();
}

void LiveHudBar::setCoreAnimated(bool animated) {
    if (core_) core_->setAnimated(animated);
}

bool LiveHudBar::eventFilter(QObject *watched, QEvent *event) {
    if (watched == textInput_ && event->type() == QEvent::KeyPress) {
        auto *keyEvent = static_cast<QKeyEvent *>(event);
        if (keyEvent->key() == Qt::Key_Escape) {
            emit escapePressed();
            return true;
        }
        if (keyEvent->key() == Qt::Key_D && (keyEvent->modifiers() & Qt::ControlModifier)) {
            toggleInputMode();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void LiveHudBar::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const ThemeTokens &t = pack_.tokens;
    const QRectF bounds = QRectF(rect()).adjusted(1.5, 1.5, -1.5, -1.5);
    const QColor accent = phaseAccent();

    if (pack_.chrome.panels != PanelChrome::Flat) {
        const ChromeColours colours{t.ground, withAlpha(t.panel, 0.96), t.line, accent, t.text};
        paintPanelChrome(p, bounds, pack_.chrome.panels, 14.0, colours);
        return;
    }

    constexpr double kRadius = 14.0;
    QPainterPath shell;
    shell.addRoundedRect(bounds, kRadius, kRadius);

    // Sleek dark panel surface with subtle phase-accent rim.
    p.fillPath(shell, withAlpha(t.panel, 0.96));

    // Crisp hairline top edge sheen for elevation.
    p.save();
    p.setClipPath(shell);
    p.setPen(QPen(withAlpha(t.panelRaised, 0.9), 1.0));
    p.drawLine(QPointF(bounds.left() + kRadius, bounds.top() + 1.0),
               QPointF(bounds.right() - kRadius, bounds.top() + 1.0));

    // Subtle left accent rail indicating live state color without garish glow.
    const QRectF rail(bounds.left(), bounds.top() + 8.0, 3.0, std::max(8.0, bounds.height() - 16.0));
    p.setPen(Qt::NoPen);
    p.setBrush(withAlpha(accent, phase_ == LivePhase::Off ? 0.35 : 0.9));
    p.drawRoundedRect(rail, 1.5, 1.5);
    p.restore();

    QColor border = t.line;
    if (phase_ == LivePhase::AwaitingApproval || phase_ == LivePhase::PausedByUser) {
        border = withAlpha(accent, 0.72);
    } else if (phase_ != LivePhase::Off) {
        border = withAlpha(accent, 0.42);
    }
    p.setPen(QPen(border, 1.25));
    p.setBrush(Qt::NoBrush);
    p.drawPath(shell);
}

void LiveHudBar::keyPressEvent(QKeyEvent *event) {
    if (event->key() == Qt::Key_Escape) {
        emit escapePressed();
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_D && (event->modifiers() & Qt::ControlModifier)) {
        toggleInputMode();
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

void LiveHudBar::mousePressEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton) {
        if (QGuiApplication::platformName().contains(u"wayland"_s, Qt::CaseInsensitive)) {
            if (QWindow *wh = windowHandle(); wh && wh->startSystemMove()) {
                userMoved_ = true;
                event->accept();
                return;
            }
        }
        dragging_ = true;
        dragOffset_ = event->globalPosition().toPoint() - frameGeometry().topLeft();
        setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void LiveHudBar::mouseMoveEvent(QMouseEvent *event) {
    if (dragging_ && (event->buttons() & Qt::LeftButton)) {
        move(event->globalPosition().toPoint() - dragOffset_);
        clampToScreen();
        userMoved_ = true;
        event->accept();
        return;
    }
    QWidget::mouseMoveEvent(event);
}

void LiveHudBar::mouseReleaseEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton && dragging_) {
        dragging_ = false;
        unsetCursor();
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void LiveHudBar::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    pinOnCompositor();
}

void LiveHudBar::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    refreshTickerElision();
}

void LiveHudBar::pinOnCompositor() {
    const QString platform = QGuiApplication::platformName().toLower();
    if (platform.contains(u"offscreen"_s) || platform.contains(u"minimal"_s)) return;
#ifdef Q_OS_WIN
    const HWND hwnd = reinterpret_cast<HWND>(winId());
    if (hwnd) {
        ::SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        // Hide the floating HUD bar from screen capture loops so the vision model sees the desktop cleanly.
        constexpr DWORD kExcludeFromCapture = 0x00000011; // WDA_EXCLUDEFROMCAPTURE (Win10 2004+)
        ::SetWindowDisplayAffinity(hwnd, kExcludeFromCapture);
    }
#elif defined(Q_OS_UNIX) && !defined(Q_OS_ANDROID) && !defined(Q_OS_MACOS)
    const QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected() || !bus.interface()) return;
    if (!bus.interface()->isServiceRegistered(u"org.nexa.LiveOverlay"_s)) return;
    QDBusMessage call = QDBusMessage::createMethodCall(u"org.nexa.LiveOverlay"_s, u"/org/nexa/LiveOverlay"_s,
                                                       u"org.nexa.LiveOverlay"_s, u"PinHudWindow"_s);
    call << windowTitle() << 16;
    bus.call(call, QDBus::NoBlock);
#endif
}

void LiveHudBar::applyVisualState() {
    const ThemeTokens &t = pack_.tokens;

    if (core_) core_->setMode(coreModeFor(phase_));
    if (phaseLabel_) {
        phaseLabel_->setText(LiveSessionState::phaseLabel(phase_));
        phaseLabel_->setStyleSheet(u"color: %1;"_s.arg(cssColor(phaseAccent())));
        phaseLabel_->updateGeometry();
    }

    if (actButton_ && guideButton_) {
        const QSignalBlocker b1(actButton_);
        const QSignalBlocker b2(guideButton_);
        actButton_->setChecked(mode_ == LiveModeKind::Act);
        guideButton_->setChecked(mode_ == LiveModeKind::Guide);
    }

    if (engineButton_) {
        if (engine_ == LiveEngineKind::GeminiLive) {
            engineButton_->setText(tr("Gemini Live"));
        } else if (engine_ == LiveEngineKind::OpenAiRealtime) {
            engineButton_->setText(tr("OpenAI Realtime"));
        } else if (!providerLabel_.isEmpty()) {
            engineButton_->setText(providerLabel_);
        } else {
            engineButton_->setText(tr("Universal"));
        }
        engineButton_->updateGeometry();
    }

    if (privacyButton_) {
        const QSignalBlocker bp(privacyButton_);
        privacyButton_->setChecked(screenBlinded_);
        privacyButton_->setIconSize(QSize(14, 14));
        privacyButton_->setIcon(NexaIcons::icon(screenBlinded_ ? NexaIcons::Kind::Lock : NexaIcons::Kind::Eye,
                                                screenBlinded_ ? t.error : t.muted, 14));
        privacyButton_->setToolTip(
            screenBlinded_ ? tr("Screen hidden (Privacy Shield ON) — click to resume watching")
                           : tr("Privacy Shield: click to hide screen from AI while keeping voice/text live"));
        privacyButton_->updateGeometry();
    }

    const bool voiceMutedVisual =
        micMuted_ || inputMode_ == LiveInputMode::Text || phase_ == LivePhase::PausedByUser || phase_ == LivePhase::Off;
    if (waveform_) {
        waveform_->setColors(phase_ == LivePhase::Guiding ? t.speak : t.listen, t.muted);
        waveform_->setMuted(voiceMutedVisual);
    }

    if (inputModeButton_) {
        if (inputMode_ == LiveInputMode::Voice) {
            inputModeButton_->setText(micMuted_ ? tr("Muted") : tr("Voice"));
            inputModeButton_->setIcon(
                NexaIcons::icon(NexaIcons::Kind::Mic, micMuted_ ? t.muted : t.listen, 14));
        } else {
            inputModeButton_->setText(tr("Text"));
            inputModeButton_->setIcon(NexaIcons::icon(NexaIcons::Kind::Send, t.idle, 14));
        }
        inputModeButton_->updateGeometry();
    }

    refreshLayoutGeometry();
}

void LiveHudBar::refreshTickerElision() {
    if (!tickerLabel_ || tickerFullText_.isEmpty()) return;
    const int avail = std::max(120, width() - 48);
    const QFontMetrics fm(tickerLabel_->font());
    tickerLabel_->setText(fm.elidedText(tickerFullText_, Qt::ElideRight, avail));
}

void LiveHudBar::refreshLayoutGeometry() {
    QScreen *target = screen() ? screen() : QGuiApplication::primaryScreen();
    int maxW = 1120;
    if (target) {
        const QRect avail = target->availableGeometry();
        if (avail.width() > 320) maxW = std::min(1120, avail.width() - 24);
    }
    const int minW = std::min(780, maxW);
    setMinimumWidth(minW);
    setMaximumWidth(maxW);

    ensurePolished();
    if (layout()) {
        layout()->invalidate();
        layout()->activate();
    }
    const QSize wanted = sizeHint().expandedTo(minimumSizeHint());
    const int targetW = std::clamp(wanted.width(), minW, maxW);
    const int targetH = std::max(wanted.height(), minimumSizeHint().height());
    resize(targetW, targetH);
    if (layout()) layout()->activate();
    refreshTickerElision();

    if (!userMoved_) {
        if (target) {
            const QRect avail = target->availableGeometry();
            const int x = avail.x() + std::max(0, (avail.width() - width()) / 2);
            move(x, y() > avail.y() ? y() : avail.y() + 14);
        }
    } else {
        clampToScreen();
    }
}

void LiveHudBar::clampToScreen() {
    QScreen *target = QGuiApplication::screenAt(frameGeometry().center());
    if (!target) target = screen();
    if (!target) target = QGuiApplication::primaryScreen();
    if (!target) return;

    const QRect avail = target->availableGeometry();
    const int maxX = std::max(avail.left(), avail.right() - width() + 1);
    const int maxY = std::max(avail.top(), avail.bottom() - height() + 1);
    const int clampedX = std::clamp(x(), avail.left(), maxX);
    const int clampedY = std::clamp(y(), avail.top(), maxY);
    if (clampedX != x() || clampedY != y()) move(clampedX, clampedY);
}

void LiveHudBar::toggleInputMode() {
    const LiveInputMode next =
        (inputMode_ == LiveInputMode::Voice) ? LiveInputMode::Text : LiveInputMode::Voice;
    setInputMode(next);
    if (next == LiveInputMode::Text) {
        focusTextInput();
    } else if (textInput_ && textInput_->hasFocus()) {
        textInput_->clearFocus();
    }
    emit inputModeToggled(next);
}

void LiveHudBar::submitTextField() {
    if (!textInput_) return;
    const QString text = textInput_->text().trimmed();
    if (text.isEmpty()) return;
    textInput_->clear();
    textInput_->clearFocus();
    emit textSubmitted(text);
}

QColor LiveHudBar::phaseAccent() const {
    const ThemeTokens &t = pack_.tokens;
    switch (phase_) {
    case LivePhase::Off: return t.muted;
    case LivePhase::Starting: return t.wake;
    case LivePhase::Watching: return t.wake;
    case LivePhase::Listening: return t.listen;
    case LivePhase::Thinking: return t.think;
    case LivePhase::Acting: return t.act;
    case LivePhase::Guiding: return t.speak;
    case LivePhase::AwaitingApproval: return t.act;
    case LivePhase::PausedByUser: return t.error;
    case LivePhase::Stopping: return t.error;
    }
    return t.idle;
}

} // namespace nexa
