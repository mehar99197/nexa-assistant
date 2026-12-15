#include "ui/BackdropWidget.h"

#include <QPaintEvent>
#include <QPainter>
#include <QResizeEvent>

#include <algorithm>
#include <cmath>

namespace nexa {

BackdropWidget::BackdropWidget(QWidget *parent) : QWidget(parent) {
    setAttribute(Qt::WA_OpaquePaintEvent, true);     // every pixel is painted here
    setAutoFillBackground(false);
}

void BackdropWidget::invalidateCache() {
    cache_ = QPixmap{};
    cacheDpr_ = 0.0;
}

void BackdropWidget::setBackdrop(Backdrop backdrop) {
    if (backdrop_ == backdrop) return;
    backdrop_ = backdrop;
    invalidateCache();
    update();
}

void BackdropWidget::setBackdropIndex(int index) {
    if (index < 0 || index >= kBackdropCount) return;
    setBackdrop(kBackdrops.at(static_cast<size_t>(index)));
}

void BackdropWidget::setColour(QColor &member, const QColor &colour) {
    if (member == colour) return;
    member = colour;
    invalidateCache();
    update();
}

void BackdropWidget::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    invalidateCache();
}

void BackdropWidget::ensureCache() {
    if (width() <= 0 || height() <= 0) return;
    const qreal dpr = std::max<qreal>(1.0, devicePixelRatioF());
    const QSize targetPx(int(std::lround(width() * dpr)), int(std::lround(height() * dpr)));
    if (!cache_.isNull() && cache_.size() == targetPx && cacheDpr_ == dpr) return;

    cache_ = QPixmap(targetPx);
    cache_.setDevicePixelRatio(dpr);
    cacheDpr_ = dpr;
    QPainter p(&cache_);
    p.fillRect(rect(), ground_);
    paintBackdrop(p, QRectF(rect()), backdrop_, ChromeColours{ground_, QColor(), line_, accent_, QColor()});
}

void BackdropWidget::paintEvent(QPaintEvent *event) {
    ensureCache();
    QPainter painter(this);
    const QRect dirty = event->rect();
    if (!cache_.isNull()) {
        const qreal dpr = cacheDpr_ > 0.0 ? cacheDpr_ : 1.0;
        painter.drawPixmap(dirty, cache_,
                           QRectF(dirty.left() * dpr, dirty.top() * dpr, dirty.width() * dpr, dirty.height() * dpr));
        return;
    }
    painter.setClipRect(dirty);
    painter.fillRect(rect(), ground_);
    paintBackdrop(painter, QRectF(rect()), backdrop_, ChromeColours{ground_, QColor(), line_, accent_, QColor()});
}

} // namespace nexa
