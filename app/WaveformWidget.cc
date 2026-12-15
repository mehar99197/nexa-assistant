#include "app/WaveformWidget.h"

#include <QGuiApplication>
#include <QLinearGradient>
#include <QPainter>

#include <algorithm>
#include <cmath>

namespace nexa {

WaveformWidget::WaveformWidget(QWidget *parent) : QWidget(parent) {
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    timer_.setInterval(45);
    connect(&timer_, &QTimer::timeout, this, [this] {
        smoothLevel_ += (level_ - smoothLevel_) * 0.28;
        if (smoothLevel_ < 0.005 && level_ <= 0.005) smoothLevel_ = 0.0;
        const double speed = (mode_ == CoreMode::Listening || mode_ == CoreMode::Speaking) ? 0.34
                             : (mode_ == CoreMode::Thinking || mode_ == CoreMode::Acting)  ? 0.24
                                                                                           : 0.10;
        phase_ += speed;
        if (phase_ > 62.83185) phase_ -= 62.83185;
        update();
        updateTimer();
    });
    if (qGuiApp) {
        connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState) {
            updateTimer();
        });
    }
}

void WaveformWidget::setMode(CoreMode mode) {
    if (mode_ == mode) return;
    mode_ = mode;
    updateTimer();
    update();
}

void WaveformWidget::setLevel(double level) {
    level_ = std::clamp(level, 0.0, 1.0);
    if (level_ > 0.005) updateTimer();
}

void WaveformWidget::setColors(const QColor &primary, const QColor &secondary) {
    primary_ = primary;
    secondary_ = secondary;
    update();
}

void WaveformWidget::setBarCount(int count) {
    bars_ = std::clamp(count, 8, 40);
    update();
}

void WaveformWidget::setAnimated(bool animated) {
    animated_ = animated;
    updateTimer();
    update();
}

QSize WaveformWidget::sizeHint() const {
    return QSize(220, 28);
}

QSize WaveformWidget::minimumSizeHint() const {
    return QSize(80, 20);
}

void WaveformWidget::updateTimer() {
    const bool isOffscreen = qGuiApp && QGuiApplication::platformName() == QLatin1StringView("offscreen");
    const bool appActive = !qGuiApp || isOffscreen || qGuiApp->applicationState() == Qt::ApplicationActive;
    const bool minimized = window() && window()->isMinimized();
    const bool activeMode = (mode_ == CoreMode::Listening || mode_ == CoreMode::Speaking
                             || mode_ == CoreMode::Thinking || mode_ == CoreMode::Acting
                             || mode_ == CoreMode::Transcribing);
    if (animated_ && isVisible() && appActive && !minimized
        && (activeMode || level_ > 0.005 || smoothLevel_ > 0.005)) {
        if (!timer_.isActive()) timer_.start();
    } else {
        timer_.stop();
    }
}

void WaveformWidget::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    updateTimer();
}

void WaveformWidget::hideEvent(QHideEvent *event) {
    QWidget::hideEvent(event);
    updateTimer();
}

void WaveformWidget::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const int n = bars_;
    const double w = width();
    const double h = height();
    if (w < 8 || h < 6 || n <= 0) return;

    const double step = w / double(n);
    const double barW = std::max(2.0, std::min(4.2, step * 0.45));
    const double midY = h * 0.5;
    const double maxHalf = h * 0.44;

    QLinearGradient grad(0.0, 0.0, w, 0.0);
    grad.setColorAt(0.0, primary_);
    grad.setColorAt(0.5, primary_.lighter(115));
    grad.setColorAt(1.0, secondary_);

    p.setPen(Qt::NoPen);
    p.setBrush(grad);

    for (int i = 0; i < n; ++i) {
        const double t = double(i) / std::max(1, n - 1);
        const double envelope = std::sin(t * 3.14159265); // tapered edges
        double amp = 0.14;
        switch (mode_) {
        case CoreMode::Listening: {
            const double wave = 0.5 + 0.5 * std::sin(phase_ * 1.6 + i * 0.65);
            amp = (0.18 + 0.78 * std::max(smoothLevel_, 0.24 * wave)) * (0.45 + 0.55 * wave);
            break;
        }
        case CoreMode::Speaking: {
            const double w1 = 0.5 + 0.5 * std::sin(phase_ * 1.4 + i * 0.52);
            const double w2 = 0.5 + 0.5 * std::cos(phase_ * 0.9 - i * 0.37);
            amp = 0.22 + 0.70 * (0.6 * w1 + 0.4 * w2);
            break;
        }
        case CoreMode::Thinking:
        case CoreMode::Acting:
        case CoreMode::Transcribing: {
            const double scan = std::exp(-std::pow((t - (0.5 + 0.42 * std::sin(phase_ * 0.6))) * 4.5, 2.0));
            amp = 0.16 + 0.58 * scan;
            break;
        }
        case CoreMode::Offline:
            amp = 0.12;
            break;
        default: {
            const double idleWave = 0.5 + 0.5 * std::sin(phase_ + i * 0.38);
            amp = 0.10 + 0.14 * idleWave;
            break;
        }
        }
        const double barHalf = std::max(2.0, amp * envelope * maxHalf);
        const double x = i * step + (step - barW) * 0.5;
        p.drawRoundedRect(QRectF(x, midY - barHalf, barW, barHalf * 2.0), barW * 0.5, barW * 0.5);
    }
}

} // namespace nexa
