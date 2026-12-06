#include "app/WorldGlobeWidget.h"

#include <QPainter>
#include <QPainterPath>
#include <QRadialGradient>

#include <cmath>

namespace nexa {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg2Rad = kPi / 180.0;

// Compact bounding-ellipse land mask approximating Earth's continents so the dotted globe looks
// unmistakably like Earth without external assets or map files.
bool isRoughLand(double lat, double lon) {
    struct Blob {
        double lat;
        double lon;
        double rLat;
        double rLon;
    };
    static constexpr Blob kContinents[] = {
        // North America
        {48.0, -104.0, 20.0, 32.0},
        {26.0, -98.0, 12.0, 14.0},
        {62.0, -145.0, 8.0, 18.0},
        // Greenland
        {73.0, -42.0, 9.0, 15.0},
        // South America
        {-8.0, -60.0, 18.0, 16.0},
        {-34.0, -66.0, 18.0, 9.0},
        // Europe
        {50.0, 14.0, 12.0, 22.0},
        {62.0, 18.0, 9.0, 14.0},
        // Africa
        {16.0, 16.0, 16.0, 22.0},
        {-12.0, 24.0, 20.0, 14.0},
        // Asia
        {54.0, 86.0, 19.0, 48.0},
        {30.0, 78.0, 16.0, 22.0},
        {34.0, 108.0, 15.0, 18.0},
        {24.0, 46.0, 11.0, 12.0},
        {12.0, 104.0, 10.0, 9.0},
        {36.0, 138.0, 6.0, 6.0},
        // Australia & New Zealand
        {-25.0, 134.0, 12.0, 19.0},
        {-42.0, 172.0, 5.0, 4.0},
        // Antarctica rim
        {-78.0, 0.0, 10.0, 180.0},
    };
    for (const Blob &b : kContinents) {
        double dLon = lon - b.lon;
        if (dLon > 180.0) dLon -= 360.0;
        if (dLon < -180.0) dLon += 360.0;
        const double nx = dLon / b.rLon;
        const double ny = (lat - b.lat) / b.rLat;
        if (nx * nx + ny * ny <= 1.0) return true;
    }
    return false;
}

} // namespace

WorldGlobeWidget::WorldGlobeWidget(QWidget *parent) : QWidget(parent) {
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    buildDots();
    timer_.setInterval(40); // 25 Hz smooth rotation
    connect(&timer_, &QTimer::timeout, this, [this] {
        rotationRad_ += 0.012;
        if (rotationRad_ > 2.0 * kPi) rotationRad_ -= 2.0 * kPi;
        pulsePhase_ += 0.09;
        if (pulsePhase_ > 2.0 * kPi) pulsePhase_ -= 2.0 * kPi;
        update();
    });
}

void WorldGlobeWidget::setAccent(const QColor &primary, const QColor &secondary) {
    primary_ = primary;
    secondary_ = secondary;
    update();
}

void WorldGlobeWidget::setPinLocation(double latDeg, double lonDeg) {
    pinLatDeg_ = latDeg;
    pinLonDeg_ = lonDeg;
    update();
}

void WorldGlobeWidget::setAnimated(bool animated) {
    animated_ = animated;
    updateTimer();
    update();
}

QSize WorldGlobeWidget::sizeHint() const {
    return QSize(136, 136);
}

QSize WorldGlobeWidget::minimumSizeHint() const {
    return QSize(112, 112);
}

void WorldGlobeWidget::buildDots() {
    dots_.clear();
    for (int lat = -76; lat <= 76; lat += 9) {
        const double cosLat = std::cos(lat * kDeg2Rad);
        const int lonStep = std::max(9, int(std::round(10.0 / std::max(0.28, cosLat))));
        for (int lon = -180; lon < 180; lon += lonStep) {
            const bool land = isRoughLand(lat, lon);
            // Keep all land dots and sparse ocean grid dots for a holographic sphere feel.
            if (!land && ((lat + lon) % 3 != 0)) continue;
            dots_.append(GlobeDot{lat * kDeg2Rad, lon * kDeg2Rad, land});
        }
    }
}

void WorldGlobeWidget::updateTimer() {
    if (animated_ && isVisible()) {
        if (!timer_.isActive()) timer_.start();
    } else {
        timer_.stop();
    }
}

void WorldGlobeWidget::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    updateTimer();
}

void WorldGlobeWidget::hideEvent(QHideEvent *event) {
    QWidget::hideEvent(event);
    updateTimer();
}

void WorldGlobeWidget::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const double side = std::min(width(), height());
    const QPointF center(width() / 2.0, height() / 2.0);
    const double r = side * 0.42;
    const double tilt = 16.0 * kDeg2Rad;
    const double sinTilt = std::sin(tilt);
    const double cosTilt = std::cos(tilt);

    // Outer atmosphere aura
    QRadialGradient aura(center, r * 1.25);
    QColor glow = primary_;
    glow.setAlpha(46);
    aura.setColorAt(0.55, glow);
    QColor edge = secondary_;
    edge.setAlpha(20);
    aura.setColorAt(0.84, edge);
    aura.setColorAt(1.0, Qt::transparent);
    p.setPen(Qt::NoPen);
    p.setBrush(aura);
    p.drawEllipse(center, r * 1.24, r * 1.24);

    // Dark planetary sphere fill
    QRadialGradient sphereGrad(center - QPointF(r * 0.28, r * 0.28), r * 1.35);
    sphereGrad.setColorAt(0.0, QColor(0x16, 0x20, 0x32, 235));
    sphereGrad.setColorAt(0.7, QColor(0x0B, 0x10, 0x1A, 245));
    sphereGrad.setColorAt(1.0, QColor(0x06, 0x09, 0x10, 250));
    p.setBrush(sphereGrad);
    QColor rim = primary_;
    rim.setAlpha(110);
    p.setPen(QPen(rim, 1.1));
    p.drawEllipse(center, r, r);

    // Subtle latitude/longitude graticule
    QColor gridCol = primary_;
    gridCol.setAlpha(30);
    p.setPen(QPen(gridCol, 0.7));
    p.setBrush(Qt::NoBrush);
    for (double factor : {0.35, 0.7}) {
        p.drawEllipse(center, r, r * factor * 0.45);
        p.drawEllipse(center, r * factor, r);
    }

    auto project = [&](double latRad, double lonRad, double &x, double &y, double &z) {
        const double lon = lonRad + rotationRad_;
        const double x0 = std::cos(latRad) * std::sin(lon);
        const double y0 = std::sin(latRad);
        const double z0 = std::cos(latRad) * std::cos(lon);
        // Apply axial tilt around X axis
        x = x0;
        y = y0 * cosTilt - z0 * sinTilt;
        z = y0 * sinTilt + z0 * cosTilt;
    };

    // Pass 1: Back hemisphere faint dots; Pass 2: Front hemisphere glowing continents
    p.setPen(Qt::NoPen);
    for (int pass = 0; pass < 2; ++pass) {
        for (const GlobeDot &dot : dots_) {
            double x = 0, y = 0, z = 0;
            project(dot.latRad, dot.lonRad, x, y, z);
            if ((pass == 0 && z >= 0.0) || (pass == 1 && z < 0.0)) continue;

            const QPointF pt(center.x() + x * r * 0.96, center.y() - y * r * 0.96);
            if (pass == 0) {
                QColor c = secondary_;
                c.setAlpha(dot.land ? 34 : 14);
                p.setBrush(c);
                const double rad = dot.land ? 1.1 : 0.7;
                p.drawEllipse(pt, rad, rad);
            } else {
                const double depth = 0.35 + 0.65 * z;
                QColor c = dot.land ? primary_ : secondary_;
                c.setAlpha(int((dot.land ? 220 : 52) * depth));
                p.setBrush(c);
                const double rad = dot.land ? (1.2 + 0.75 * depth) : 0.85;
                p.drawEllipse(pt, rad, rad);
            }
        }
    }

    // Location beacon pin when facing front
    double px = 0, py = 0, pz = 0;
    project(pinLatDeg_ * kDeg2Rad, pinLonDeg_ * kDeg2Rad, px, py, pz);
    if (pz > 0.05) {
        const QPointF pin(center.x() + px * r * 0.96, center.y() - py * r * 0.96);
        const double pulse = 0.5 + 0.5 * std::sin(pulsePhase_);
        QColor ring = primary_;
        ring.setAlpha(int(170 * (1.0 - 0.5 * pulse)));
        p.setPen(QPen(ring, 1.3));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(pin, 4.0 + pulse * 4.5, 4.0 + pulse * 4.5);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0xFF, 0xFF, 0xFF, 235));
        p.drawEllipse(pin, 2.3, 2.3);
    }

    // Gloss specular arc on top-left rim
    QColor spec(255, 255, 255, 34);
    p.setPen(QPen(spec, 1.2));
    p.setBrush(Qt::NoBrush);
    p.drawArc(QRectF(center.x() - r + 2, center.y() - r + 2, (r - 2) * 2, (r - 2) * 2), 115 * 16, 60 * 16);
}

} // namespace nexa
