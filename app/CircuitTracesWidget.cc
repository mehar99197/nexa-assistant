#include "app/CircuitTracesWidget.h"

#include <QGuiApplication>
#include <QHBoxLayout>
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QResizeEvent>
#include <QStyle>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

using namespace Qt::StringLiterals;

namespace nexa {

CircuitTracesWidget::CircuitTracesWidget(QWidget *parent) : QWidget(parent) {
    setObjectName(u"circuitStage"_s);
    setAttribute(Qt::WA_StyledBackground, false);

    traceColors_[u"memory"_s] = QColor(0x22, 0xD3, 0xEE);    // cyan
    traceColors_[u"skills"_s] = QColor(0x34, 0xD3, 0x99);    // emerald
    traceColors_[u"character"_s] = QColor(0x8B, 0x5C, 0xF6); // violet
    traceColors_[u"settings"_s] = QColor(0x60, 0xA5, 0xFA);  // ice blue

    auto *root = new QHBoxLayout(this);
    root->setContentsMargins(4, 4, 4, 4);
    root->setSpacing(14);

    auto *leftCol = new QVBoxLayout();
    leftCol->setContentsMargins(0, 14, 0, 14);
    leftCol->setSpacing(22);
    leftCol->addStretch(1);
    leftCol->addWidget(makeNodeButton(u"memory"_s, tr("MEMORY"), tr("Facts && Visuals")));
    leftCol->addWidget(makeNodeButton(u"skills"_s, tr("SKILLS"), tr("PC Actions")));
    leftCol->addStretch(1);

    centerHost_ = new QWidget(this);
    auto *centerLayout = new QVBoxLayout(centerHost_);
    centerLayout->setContentsMargins(0, 0, 0, 0);
    centerLayout->setSpacing(0);

    auto *rightCol = new QVBoxLayout();
    rightCol->setContentsMargins(0, 14, 0, 14);
    rightCol->setSpacing(22);
    rightCol->addStretch(1);
    rightCol->addWidget(makeNodeButton(u"character"_s, tr("CHARACTER"), tr("Persona && Theme")));
    rightCol->addWidget(makeNodeButton(u"settings"_s, tr("SETTINGS"), tr("Voice && Calls")));
    rightCol->addStretch(1);

    root->addLayout(leftCol, 0);
    root->addWidget(centerHost_, 1);
    root->addLayout(rightCol, 0);

    timer_.setInterval(80);
    connect(&timer_, &QTimer::timeout, this, [this] {
        if (window() && window()->isMinimized()) return;
        QRegion dirty = lastPulseRegion_;
        pulse_ += 0.045;
        if (pulse_ > 1.0) pulse_ -= 1.0;
        lastPulseRegion_ = pulseDotRegion(pulse_);
        dirty |= lastPulseRegion_;
        if (staticCache_.isNull() || dirty.isEmpty()) {
            update();
        } else {
            update(dirty);
        }
    });
    if (qGuiApp) {
        connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState) {
            updateTimer();
        });
    }
}

QPushButton *CircuitTracesWidget::makeNodeButton(const QString &id, const QString &title, const QString &subtitle) {
    titles_[id] = title;
    subtitles_[id] = subtitle;
    auto *btn = new QPushButton(u"%1\n%2"_s.arg(title, subtitle), this);
    btn->setObjectName(u"circuitNode"_s);
    btn->setProperty("moduleId", id);
    btn->setProperty("active", false);
    btn->setCursor(Qt::PointingHandCursor);
    btn->setFixedSize(130, 54);
    connect(btn, &QPushButton::clicked, this, [this, id] { emit moduleClicked(id); });
    buttons_[id] = btn;
    return btn;
}

void CircuitTracesWidget::setCenterWidget(QWidget *center) {
    if (!center || center == centerWidget_) return;
    if (centerWidget_) centerHost_->layout()->removeWidget(centerWidget_);
    centerWidget_ = center;
    center->setParent(centerHost_);
    centerHost_->layout()->addWidget(center);
    invalidateCache();
    update();
}

void CircuitTracesWidget::setActiveModule(const QString &moduleId) {
    if (activeModule_ == moduleId) return;
    activeModule_ = moduleId;
    refreshButtonStates();
    invalidateCache();
    updateTimer();
    update();
}

void CircuitTracesWidget::setNodeSubtitle(const QString &moduleId, const QString &subtitle) {
    subtitles_[moduleId] = subtitle;
    if (QPushButton *btn = buttons_.value(moduleId, nullptr)) {
        btn->setText(compactNodes_ ? titles_.value(moduleId)
                                   : u"%1\n%2"_s.arg(titles_.value(moduleId), subtitle));
    }
}

void CircuitTracesWidget::setThemeColors(const QColor &primary, const QColor &secondary, const QColor &line) {
    primary_ = primary;
    secondary_ = secondary;
    line_ = line;
    traceColors_[u"memory"_s] = primary;
    traceColors_[u"character"_s] = secondary;
    invalidateCache();
    update();
}

void CircuitTracesWidget::setAnimated(bool animated) {
    animated_ = animated;
    updateTimer();
    update();
}

void CircuitTracesWidget::setBusy(bool busy) {
    if (busy_ == busy) return;
    busy_ = busy;
    updateTimer();
    update();
}

void CircuitTracesWidget::setCompactNodes(bool compact) {
    if (compactNodes_ == compact) return;
    compactNodes_ = compact;
    for (auto it = buttons_.cbegin(); it != buttons_.cend(); ++it) {
        it.value()->setFixedSize(compact ? QSize(88, 44) : QSize(130, 54));
        it.value()->setText(compact ? titles_.value(it.key())
                                    : u"%1\n%2"_s.arg(titles_.value(it.key()), subtitles_.value(it.key())));
    }
    invalidateCache();
    update();
}

void CircuitTracesWidget::setSideNodesVisible(bool visible) {
    if (sideNodesVisible_ == visible) return;
    sideNodesVisible_ = visible;
    for (auto it = buttons_.cbegin(); it != buttons_.cend(); ++it) {
        it.value()->setVisible(visible);
    }
    invalidateCache();
    updateTimer();
    update();
}

void CircuitTracesWidget::invalidateCache() {
    staticCache_ = QPixmap{};
    cacheDpr_ = 0.0;
    cachedCenterRect_ = QRect{};
    lastPulseRegion_ = QRegion{};
}

void CircuitTracesWidget::refreshButtonStates() {
    for (auto it = buttons_.cbegin(); it != buttons_.cend(); ++it) {
        it.value()->setProperty("active", it.key() == activeModule_);
        it.value()->style()->unpolish(it.value());
        it.value()->style()->polish(it.value());
    }
}

void CircuitTracesWidget::updateTimer() {
    const bool isOffscreen = qGuiApp && QGuiApplication::platformName() == u"offscreen"_s;
    const bool appActive = !qGuiApp || isOffscreen || qGuiApp->applicationState() == Qt::ApplicationActive;
    const bool minimized = window() && window()->isMinimized();
    if (animated_ && (busy_ || !activeModule_.isEmpty()) && sideNodesVisible_ && isVisible() && appActive && !minimized) {
        if (!timer_.isActive()) timer_.start();
    } else {
        timer_.stop();
    }
}

void CircuitTracesWidget::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    invalidateCache();
}

void CircuitTracesWidget::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    updateTimer();
}

void CircuitTracesWidget::hideEvent(QHideEvent *event) {
    QWidget::hideEvent(event);
    updateTimer();
}

QRegion CircuitTracesWidget::pulseDotRegion(double pulse) const {
    if (!centerHost_) return {};
    const QRect centerRect = centerHost_->geometry();
    const double midY = centerRect.center().y();
    QRegion region;
    const auto addDot = [&](const QString &id, bool isLeft, double yOffsetRatio) {
        QPushButton *btn = buttons_.value(id, nullptr);
        if (!btn) return;
        const QRect br = btn->geometry();
        const QPointF start(isLeft ? br.right() + 1.0 : br.left() - 1.0, br.center().y());
        const QPointF end(isLeft ? centerRect.left() + 2.0 : centerRect.right() - 2.0,
                          midY + centerRect.height() * yOffsetRatio);
        const double midX = (start.x() + end.x()) * 0.5;
        const double bend = isLeft ? 8.0 : -8.0;
        QPainterPath path;
        path.moveTo(start);
        path.lineTo(midX - bend, start.y());
        path.lineTo(midX + bend, end.y());
        path.lineTo(end);
        const bool active = (activeModule_ == id);
        const double t = active ? pulse : std::fmod(pulse + (isLeft ? 0.0 : 0.45), 1.0);
        const QPointF dot = path.pointAtPercent(t);
        region |= QRect(int(std::floor(dot.x())) - 7, int(std::floor(dot.y())) - 7, 15, 15);
    };
    addDot(u"memory"_s, true, -0.16);
    addDot(u"skills"_s, true, 0.16);
    addDot(u"character"_s, false, -0.16);
    addDot(u"settings"_s, false, 0.16);
    return region;
}

void CircuitTracesWidget::ensureStaticCache() {
    if (!centerHost_ || width() <= 0 || height() <= 0) return;
    const qreal dpr = std::max<qreal>(1.0, devicePixelRatioF());
    const QSize targetPx(int(std::lround(width() * dpr)), int(std::lround(height() * dpr)));
    const QRect centerRect = centerHost_->geometry();
    if (!staticCache_.isNull() && staticCache_.size() == targetPx && cacheDpr_ == dpr
        && cachedCenterRect_ == centerRect) {
        return;
    }
    staticCache_ = QPixmap(targetPx);
    staticCache_.setDevicePixelRatio(dpr);
    staticCache_.fill(Qt::transparent);
    cacheDpr_ = dpr;
    cachedCenterRect_ = centerRect;

    QPainter p(&staticCache_);
    // Fast axis-aligned integer grid lines without antialiasing (avoids per-line software rasterizer thread pool thrashing).
    p.setRenderHint(QPainter::Antialiasing, false);
    QColor grid = line_;
    grid.setAlpha(34);
    p.setPen(QPen(grid, 1));
    constexpr int kStep = 28;
    for (int x = kStep; x < width(); x += kStep) p.drawLine(x, 0, x, height());
    for (int y = kStep; y < height(); y += kStep) p.drawLine(0, y, width(), y);

    p.setRenderHint(QPainter::Antialiasing, true);
    const double midY = centerRect.center().y();
    const auto drawStaticTrace = [&](const QString &id, bool isLeft, double yOffsetRatio) {
        QPushButton *btn = buttons_.value(id, nullptr);
        if (!btn) return;
        const QRect br = btn->geometry();
        const bool active = (activeModule_ == id);
        const QColor color = traceColors_.value(id, primary_);

        const QPointF start(isLeft ? br.right() + 1.0 : br.left() - 1.0, br.center().y());
        const QPointF end(isLeft ? centerRect.left() + 2.0 : centerRect.right() - 2.0,
                          midY + centerRect.height() * yOffsetRatio);
        const double midX = (start.x() + end.x()) * 0.5;
        const double bend = isLeft ? 8.0 : -8.0;

        QPainterPath path;
        path.moveTo(start);
        path.lineTo(midX - bend, start.y());
        path.lineTo(midX + bend, end.y());
        path.lineTo(end);

        QColor glow = color;
        glow.setAlpha(active ? 115 : 40);
        p.setPen(QPen(glow, active ? 5.0 : 3.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        p.drawPath(path);

        QColor trace = color;
        trace.setAlpha(active ? 245 : 135);
        p.setPen(QPen(trace, active ? 1.8 : 1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPath(path);

        p.setPen(QPen(trace, 1.2));
        p.setBrush(QColor(0x0A, 0x0D, 0x12));
        p.drawEllipse(start, 3.0, 3.0);
        p.drawEllipse(end, 3.0, 3.0);
    };

    if (sideNodesVisible_) {
        drawStaticTrace(u"memory"_s, true, -0.16);
        drawStaticTrace(u"skills"_s, true, 0.16);
        drawStaticTrace(u"character"_s, false, -0.16);
        drawStaticTrace(u"settings"_s, false, 0.16);
    }
}

void CircuitTracesWidget::paintEvent(QPaintEvent *event) {
    if (!centerHost_) return;
    ensureStaticCache();

    QPainter p(this);
    const QRect dirty = event->rect();
    if (!staticCache_.isNull()) {
        const qreal dpr = cacheDpr_ > 0.0 ? cacheDpr_ : 1.0;
        p.drawPixmap(dirty, staticCache_,
                     QRectF(dirty.left() * dpr, dirty.top() * dpr, dirty.width() * dpr, dirty.height() * dpr));
    }

    if (!animated_ || !sideNodesVisible_ || (!busy_ && activeModule_.isEmpty())) return;
    p.setRenderHint(QPainter::Antialiasing, true);
    const QRect centerRect = centerHost_->geometry();
    const double midY = centerRect.center().y();

    const auto drawPulse = [&](const QString &id, bool isLeft, double yOffsetRatio) {
        QPushButton *btn = buttons_.value(id, nullptr);
        if (!btn) return;
        const QRect br = btn->geometry();
        const bool active = (activeModule_ == id);
        const QColor color = traceColors_.value(id, primary_);

        const QPointF start(isLeft ? br.right() + 1.0 : br.left() - 1.0, br.center().y());
        const QPointF end(isLeft ? centerRect.left() + 2.0 : centerRect.right() - 2.0,
                          midY + centerRect.height() * yOffsetRatio);
        const double midX = (start.x() + end.x()) * 0.5;
        const double bend = isLeft ? 8.0 : -8.0;

        QPainterPath path;
        path.moveTo(start);
        path.lineTo(midX - bend, start.y());
        path.lineTo(midX + bend, end.y());
        path.lineTo(end);

        const double t = active ? pulse_ : std::fmod(pulse_ + (isLeft ? 0.0 : 0.45), 1.0);
        const QPointF dot = path.pointAtPercent(t);
        if (!dirty.adjusted(-6, -6, 6, 6).contains(dot.toPoint())) return;
        QColor spark = active ? QColor(255, 255, 255, 235) : color;
        spark.setAlpha(active ? 240 : 170);
        p.setPen(Qt::NoPen);
        p.setBrush(spark);
        p.drawEllipse(dot, active ? 3.2 : 2.1, active ? 3.2 : 2.1);
    };

    drawPulse(u"memory"_s, true, -0.16);
    drawPulse(u"skills"_s, true, 0.16);
    drawPulse(u"character"_s, false, -0.16);
    drawPulse(u"settings"_s, false, 0.16);
}

} // namespace nexa
