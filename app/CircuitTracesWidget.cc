#include "app/CircuitTracesWidget.h"

#include <QHBoxLayout>
#include <QPainter>
#include <QPainterPath>
#include <QStyle>
#include <QVBoxLayout>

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
    root->setContentsMargins(6, 6, 6, 6);
    root->setSpacing(26);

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

    timer_.setInterval(45);
    connect(&timer_, &QTimer::timeout, this, [this] {
        pulse_ += 0.035;
        if (pulse_ > 1.0) pulse_ -= 1.0;
        update();
    });
}

QPushButton *CircuitTracesWidget::makeNodeButton(const QString &id, const QString &title, const QString &subtitle) {
    titles_[id] = title;
    auto *btn = new QPushButton(u"%1\n%2"_s.arg(title, subtitle), this);
    btn->setObjectName(u"circuitNode"_s);
    btn->setProperty("moduleId", id);
    btn->setProperty("active", false);
    btn->setCursor(Qt::PointingHandCursor);
    btn->setFixedSize(148, 60);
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
    update();
}

void CircuitTracesWidget::setActiveModule(const QString &moduleId) {
    if (activeModule_ == moduleId) return;
    activeModule_ = moduleId;
    refreshButtonStates();
    update();
}

void CircuitTracesWidget::setNodeSubtitle(const QString &moduleId, const QString &subtitle) {
    if (QPushButton *btn = buttons_.value(moduleId, nullptr)) {
        btn->setText(u"%1\n%2"_s.arg(titles_.value(moduleId), subtitle));
    }
}

void CircuitTracesWidget::setThemeColors(const QColor &primary, const QColor &secondary, const QColor &line) {
    primary_ = primary;
    secondary_ = secondary;
    line_ = line;
    traceColors_[u"memory"_s] = primary;
    traceColors_[u"character"_s] = secondary;
    update();
}

void CircuitTracesWidget::setAnimated(bool animated) {
    animated_ = animated;
    updateTimer();
    update();
}

void CircuitTracesWidget::refreshButtonStates() {
    for (auto it = buttons_.cbegin(); it != buttons_.cend(); ++it) {
        it.value()->setProperty("active", it.key() == activeModule_);
        it.value()->style()->unpolish(it.value());
        it.value()->style()->polish(it.value());
    }
}

void CircuitTracesWidget::updateTimer() {
    if (animated_ && isVisible()) {
        if (!timer_.isActive()) timer_.start();
    } else {
        timer_.stop();
    }
}

void CircuitTracesWidget::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    updateTimer();
}

void CircuitTracesWidget::hideEvent(QHideEvent *event) {
    QWidget::hideEvent(event);
    updateTimer();
}

void CircuitTracesWidget::paintEvent(QPaintEvent *) {
    if (!centerHost_) return;

    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    // Subtle sci-fi background blueprint grid
    QColor grid = line_;
    grid.setAlpha(34);
    p.setPen(QPen(grid, 0.8));
    constexpr int kStep = 28;
    for (int x = kStep; x < width(); x += kStep) p.drawLine(x, 0, x, height());
    for (int y = kStep; y < height(); y += kStep) p.drawLine(0, y, width(), y);

    const QRect centerRect = centerHost_->geometry();
    const double midY = centerRect.center().y();

    const auto drawTrace = [&](const QString &id, bool isLeft, double yOffsetRatio) {
        QPushButton *btn = buttons_.value(id, nullptr);
        if (!btn) return;
        const QRect br = btn->geometry();
        const bool active = (activeModule_ == id);
        QColor color = traceColors_.value(id, primary_);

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

        // Glow under-stroke
        QColor glow = color;
        glow.setAlpha(active ? 115 : 40);
        p.setPen(QPen(glow, active ? 5.0 : 3.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        p.drawPath(path);

        // Core PCB trace line
        QColor trace = color;
        trace.setAlpha(active ? 245 : 135);
        p.setPen(QPen(trace, active ? 1.8 : 1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPath(path);

        // Animated data pulse travelling along the wire
        if (animated_) {
            const double t = active ? pulse_ : std::fmod(pulse_ + (isLeft ? 0.0 : 0.45), 1.0);
            const QPointF dot = path.pointAtPercent(t);
            QColor spark = active ? QColor(255, 255, 255, 235) : color;
            spark.setAlpha(active ? 240 : 170);
            p.setPen(Qt::NoPen);
            p.setBrush(spark);
            p.drawEllipse(dot, active ? 3.2 : 2.1, active ? 3.2 : 2.1);
        }

        // Solder-pad endpoints
        p.setPen(QPen(trace, 1.2));
        p.setBrush(QColor(0x0A, 0x0D, 0x12));
        p.drawEllipse(start, 3.0, 3.0);
        p.drawEllipse(end, 3.0, 3.0);
    };

    drawTrace(u"memory"_s, true, -0.16);
    drawTrace(u"skills"_s, true, 0.16);
    drawTrace(u"character"_s, false, -0.16);
    drawTrace(u"settings"_s, false, 0.16);
}

} // namespace nexa
