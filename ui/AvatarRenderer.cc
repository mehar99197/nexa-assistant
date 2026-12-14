#include "ui/AvatarRenderer.h"

#include <QFont>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QRadialGradient>
#include <QTransform>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr double kPi = std::numbers::pi;

QColor withAlpha(const QColor &c, double a) {
    QColor out = c;
    out.setAlphaF(float(std::clamp(a, 0.0, 1.0)));
    return out;
}

QColor mix(const QColor &a, const QColor &b, double t) {
    const double k = std::clamp(t, 0.0, 1.0);
    return QColor::fromRgbF(float(a.redF() + (b.redF() - a.redF()) * k),
                            float(a.greenF() + (b.greenF() - a.greenF()) * k),
                            float(a.blueF() + (b.blueF() - a.blueF()) * k),
                            float(a.alphaF() + (b.alphaF() - a.alphaF()) * k));
}

QPointF polar(double deg, double r) {
    const double rad = deg * kPi / 180.0;
    return QPointF(std::cos(rad) * r, std::sin(rad) * r);
}

struct ProjPoint {
    QPointF pt;
    double z{0.0};
    double scale{1.0};
};

// Simple right-handed 3D camera with yaw (around Y) + pitch (around X) and perspective divide.
struct Camera3D {
    double R{100.0};
    double breath{1.0};
    double cy{1.0};
    double sy{0.0};
    double cp{1.0};
    double sp{0.0};

    Camera3D(double radius, double breathScale, double yaw, double pitch)
        : R(radius),
          breath(breathScale),
          cy(std::cos(yaw)),
          sy(std::sin(yaw)),
          cp(std::cos(pitch)),
          sp(std::sin(pitch)) {}

    QVector3D rotate(double x, double y, double z) const {
        const double rx = x * cy + z * sy;
        const double rz1 = -x * sy + z * cy;
        const double ry = y * cp - rz1 * sp;
        const double rz = y * sp + rz1 * cp;
        return QVector3D(float(rx), float(ry), float(rz));
    }

    ProjPoint project(double x, double y, double z) const {
        const QVector3D r = rotate(x, y, z);
        const double rz = std::clamp(double(r.z()), -1.6, 1.6);
        const double persp = 1.0 / (1.0 - rz * 0.34);
        const double s = R * persp * breath;
        return ProjPoint{QPointF(double(r.x()) * s, double(r.y()) * s), rz, persp};
    }

    QPolygonF poly(std::initializer_list<QVector3D> pts, double *avgZ = nullptr) const {
        QPolygonF out;
        out.reserve(int(pts.size()));
        double sumZ = 0.0;
        for (const QVector3D &v : pts) {
            const ProjPoint pr = project(v.x(), v.y(), v.z());
            out.append(pr.pt);
            sumZ += pr.z;
        }
        if (avgZ && pts.size() > 0) *avgZ = sumZ / double(pts.size());
        return out;
    }
};

// Draws half of a tilted 3D orbital energy ring (backHalf = true draws z < 0 behind the subject).
void drawOrbitRing(QPainter &p, const Camera3D &cam, double radius, double yOffset, double tiltX, double tiltZ,
                   double phase, const QColor &col, double alpha, double width, bool backHalf) {
#ifdef Q_OS_ANDROID
    constexpr int kSteps = 32;
#else
    constexpr int kSteps = 56;
#endif
    const double ctx = std::cos(tiltX);
    const double stx = std::sin(tiltX);
    const double ctz = std::cos(tiltZ);
    const double stz = std::sin(tiltZ);

    QPainterPath path;
    bool open = false;
    for (int i = 0; i <= kSteps; ++i) {
        const double a = (double(i) / kSteps) * 2.0 * kPi + phase;
        const double lx = std::cos(a) * radius;
        const double lz0 = std::sin(a) * radius;
        // Tilt around X then Z.
        const double ly1 = -lz0 * stx;
        const double lz1 = lz0 * ctx;
        const double wx = lx * ctz - ly1 * stz;
        const double wy = lx * stz + ly1 * ctz + yOffset;
        const ProjPoint pr = cam.project(wx, wy, lz1);
        const bool want = backHalf ? (pr.z < 0.0) : (pr.z >= 0.0);
        if (want) {
            if (!open) {
                path.moveTo(pr.pt);
                open = true;
            } else {
                path.lineTo(pr.pt);
            }
        } else {
            open = false;
        }
    }
    if (!path.isEmpty()) {
        QPen pen(withAlpha(col, alpha * (backHalf ? 0.55 : 1.0)), width);
        pen.setCapStyle(Qt::RoundCap);
        p.setPen(pen);
        p.setBrush(Qt::NoBrush);
        p.drawPath(path);
    }
}

void drawPedestal(QPainter &p, const Camera3D &cam, double y, const QColor &col, double alpha) {
    drawOrbitRing(p, cam, 0.56, y, 0.08, 0.0, 0.0, col, alpha * 0.70, std::max(1.0, cam.R * 0.016), true);
    drawOrbitRing(p, cam, 0.56, y, 0.08, 0.0, 0.0, col, alpha * 0.90, std::max(1.2, cam.R * 0.018), false);
    drawOrbitRing(p, cam, 0.38, y + 0.03, 0.08, 0.0, 0.0, col, alpha * 0.45, std::max(0.8, cam.R * 0.010), false);
}

void drawDialAndAura(QPainter &p, const QPointF &c, double R, const QColor &primary, const QColor &secondary,
                     double level, double seconds, bool active) {
    p.setPen(QPen(withAlpha(primary, 0.25), 1.0));
    p.setBrush(Qt::NoBrush);
    p.drawEllipse(c, R * 0.96, R * 0.96);
#ifdef Q_OS_ANDROID
    constexpr int kTicks = 36;
    constexpr double kTickDeg = 10.0;
    constexpr int kMajorEvery = 3;
#else
    constexpr int kTicks = 60;
    constexpr double kTickDeg = 6.0;
    constexpr int kMajorEvery = 5;
#endif
    for (int i = 0; i < kTicks; ++i) {
        const double deg = i * kTickDeg + seconds * (active ? 14.0 : 3.2);
        const double len = (i % kMajorEvery == 0) ? 0.068 : 0.030;
        p.setPen(QPen(withAlpha(i % 2 ? primary : secondary, i % kMajorEvery == 0 ? 0.52 : 0.18), 1.0));
        p.drawLine(c + polar(deg, R * 0.96), c + polar(deg, R * (0.96 - len)));
    }
    QRadialGradient aura(c, R * 1.04);
    aura.setColorAt(0.0, withAlpha(primary, 0.30 + level * 0.24));
    aura.setColorAt(0.55, withAlpha(secondary, 0.14 + level * 0.10));
    aura.setColorAt(1.0, QColor(0, 0, 0, 0));
    p.setPen(Qt::NoPen);
    p.setBrush(aura);
    p.drawEllipse(c, R * 1.04, R * 1.04);
}

void drawScanlines(QPainter &p, double R, const QColor &col, double alpha) {
#ifdef Q_OS_ANDROID
    if (R < 96.0) return;
#else
    if (R < 34.0) return;
#endif
    p.save();
    QPainterPath clip;
    clip.addEllipse(QPointF(0, 0), R * 0.86, R * 0.86);
    p.setClipPath(clip);
    p.setPen(QPen(withAlpha(col, alpha), 1.0));
    const double step = std::max(4.5, R * 0.055);
    for (double y = -R * 0.80; y <= R * 0.80; y += step) {
        p.drawLine(QPointF(-R * 0.86, y), QPointF(R * 0.86, y));
    }
    p.restore();
}

void drawShadedHead(QPainter &p, const Camera3D &cam, const QColor &skinLight, const QColor &skinDark,
                    const QColor &rim, double rx = 0.245, double ry = 0.285, double cy = -0.21) {
    // Neck cylinder.
    const QPolygonF neck = cam.poly({
        {-0.095f, float(cy + ry * 0.72), -0.02f},
        {0.095f, float(cy + ry * 0.72), -0.02f},
        {0.115f, float(cy + ry * 1.24), 0.04f},
        {-0.115f, float(cy + ry * 1.24), 0.04f},
    });
    p.setPen(Qt::NoPen);
    p.setBrush(skinDark.darker(118));
    p.drawPolygon(neck);

    // Sculpted 3D head polygon with tapered jawline.
    const ProjPoint hc = cam.project(0.0, cy, 0.02);
    const QPolygonF jaw = cam.poly({
        {float(-rx * 0.96), float(cy - ry * 0.25), 0.02f},
        {float(-rx * 0.88), float(cy - ry * 0.78), 0.00f},
        {0.0f, float(cy - ry * 1.02), 0.03f},
        {float(rx * 0.88), float(cy - ry * 0.78), 0.00f},
        {float(rx * 0.96), float(cy - ry * 0.25), 0.02f},
        {float(rx * 0.84), float(cy + ry * 0.44), 0.06f},
        {float(rx * 0.36), float(cy + ry * 0.88), 0.14f},
        {0.0f, float(cy + ry * 0.98), 0.18f},
        {float(-rx * 0.36), float(cy + ry * 0.88), 0.14f},
        {float(-rx * 0.84), float(cy + ry * 0.44), 0.06f},
    });
    const double rad = cam.R * ry * 1.35 * hc.scale;
    QRadialGradient grad(hc.pt + QPointF(-rad * 0.18, -rad * 0.22), rad);
    grad.setColorAt(0.0, skinLight);
    grad.setColorAt(0.68, skinDark);
    grad.setColorAt(1.0, skinDark.darker(145));
    p.setBrush(grad);
    p.setPen(QPen(withAlpha(rim, 0.65), std::max(1.1, cam.R * 0.015)));
    p.drawPolygon(jaw);

    // Subtle 3D hologram contour points along cheek/brow ridge.
    p.setPen(Qt::NoPen);
    for (int i = 0; i < 18; ++i) {
        const double ang = -kPi * 0.45 + (double(i) / 17.0) * kPi * 0.9;
        const ProjPoint dot = cam.project(std::sin(ang) * rx * 0.96, cy - ry * 0.05, std::cos(ang) * 0.22);
        if (dot.z < 0.0) continue;
        p.setBrush(withAlpha(rim, 0.26 * std::clamp(dot.z * 2.5, 0.1, 1.0)));
        const double d = std::max(0.8, cam.R * 0.008);
        p.drawEllipse(dot.pt, d, d);
    }
}

void drawShadedTorso(QPainter &p, const Camera3D &cam, const QColor &mainCol, const QColor &accentCol,
                     const QColor &rim, double width = 0.56, double topY = 0.11, double botY = 0.57) {
    const QPolygonF body = cam.poly({
        {float(-width), float(botY), -0.06f},
        {float(-width * 0.94), float(topY + 0.15), -0.02f},
        {float(-width * 0.44), float(topY), 0.02f},
        {0.0f, float(topY - 0.02), 0.09f},
        {float(width * 0.44), float(topY), 0.02f},
        {float(width * 0.94), float(topY + 0.15), -0.02f},
        {float(width), float(botY), -0.06f},
        {0.0f, float(botY + 0.06), 0.16f},
    });
    const ProjPoint tc = cam.project(0.0, (topY + botY) * 0.45, 0.10);
    QLinearGradient grad(tc.pt + QPointF(-cam.R * width, -cam.R * 0.2), tc.pt + QPointF(cam.R * width, cam.R * 0.3));
    grad.setColorAt(0.0, mainCol.darker(135));
    grad.setColorAt(0.35, mainCol);
    grad.setColorAt(0.65, mix(mainCol, accentCol, 0.25));
    grad.setColorAt(1.0, mainCol.darker(155));
    p.setBrush(grad);
    p.setPen(QPen(withAlpha(rim, 0.70), std::max(1.2, cam.R * 0.016)));
    p.drawPolygon(body);
}

void drawGlowingEye(QPainter &p, const Camera3D &cam, double ex, double ey, double ez, const QColor &iris,
                    double w, double h, bool slanted, bool sharingan = false) {
    const ProjPoint ec = cam.project(ex, ey, ez);
    if (ec.z < -0.04) return;
    const double sgn = ex < 0 ? -1.0 : 1.0;
    const double tilt = slanted ? sgn * -0.015 : 0.0;
    const QPolygonF eyePoly = cam.poly({
        {float(ex - w), float(ey - tilt), float(ez - 0.01)},
        {float(ex), float(ey - h), float(ez + 0.015)},
        {float(ex + w), float(ey + tilt), float(ez - 0.01)},
        {float(ex), float(ey + h * 0.78), float(ez + 0.01)},
    });
    // Glow halo.
    const double gr = cam.R * w * 2.1 * ec.scale;
    QRadialGradient glow(ec.pt, gr);
    glow.setColorAt(0.0, withAlpha(iris, 0.85));
    glow.setColorAt(0.5, withAlpha(iris, 0.28));
    glow.setColorAt(1.0, QColor(0, 0, 0, 0));
    p.setPen(Qt::NoPen);
    p.setBrush(glow);
    p.drawEllipse(ec.pt, gr, gr);

    p.setBrush(sharingan ? QColor(220, 24, 34) : QColor(242, 248, 255));
    p.setPen(QPen(QColor(18, 18, 26), std::max(0.8, cam.R * 0.012)));
    p.drawPolygon(eyePoly);

    const double ir = std::max(1.4, cam.R * h * 0.72 * ec.scale);
    p.setPen(Qt::NoPen);
    p.setBrush(iris);
    p.drawEllipse(ec.pt, ir, ir);
    if (sharingan) {
        p.setPen(QPen(QColor(15, 5, 8), std::max(0.6, ir * 0.16)));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(ec.pt, ir * 0.62, ir * 0.62);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(12, 4, 6));
        p.drawEllipse(ec.pt, ir * 0.25, ir * 0.25);
        for (int t = 0; t < 3; ++t) {
            const double a = t * (2.0 * kPi / 3.0);
            p.drawEllipse(ec.pt + QPointF(std::cos(a) * ir * 0.62, std::sin(a) * ir * 0.62),
                          std::max(0.6, ir * 0.18), std::max(0.6, ir * 0.18));
        }
    } else {
        p.setBrush(QColor(255, 255, 255, 220));
        p.drawEllipse(ec.pt + QPointF(-ir * 0.24, -ir * 0.24), ir * 0.30, ir * 0.30);
    }
}

void drawHeadband(QPainter &p, const Camera3D &cam, const QColor &cloth, bool slashed, double y = -0.345) {
    const QPolygonF band = cam.poly({
        {-0.255f, float(y - 0.048), 0.02f},
        {0.0f, float(y - 0.060), 0.26f},
        {0.255f, float(y - 0.048), 0.02f},
        {0.255f, float(y + 0.048), 0.02f},
        {0.0f, float(y + 0.056), 0.26f},
        {-0.255f, float(y + 0.048), 0.02f},
    });
    p.setBrush(cloth);
    p.setPen(QPen(withAlpha(Qt::white, 0.22), std::max(0.8, cam.R * 0.01)));
    p.drawPolygon(band);

    const ProjPoint pc = cam.project(0.0, y, 0.27);
    if (pc.z > -0.02) {
        const QPolygonF plate = cam.poly({
            {-0.135f, float(y - 0.036), 0.225f},
            {0.0f, float(y - 0.040), 0.285f},
            {0.135f, float(y - 0.036), 0.225f},
            {0.135f, float(y + 0.036), 0.225f},
            {0.0f, float(y + 0.040), 0.285f},
            {-0.135f, float(y + 0.036), 0.225f},
        });
        QLinearGradient metal(plate.boundingRect().topLeft(), plate.boundingRect().bottomRight());
        metal.setColorAt(0.0, QColor(225, 234, 245));
        metal.setColorAt(0.45, QColor(148, 163, 184));
        metal.setColorAt(0.8, QColor(203, 213, 225));
        metal.setColorAt(1.0, QColor(100, 116, 139));
        p.setBrush(metal);
        p.setPen(QPen(QColor(30, 41, 59), std::max(0.8, cam.R * 0.01)));
        p.drawPolygon(plate);

        // Spiral leaf crest hint.
        const double sr = std::max(1.5, cam.R * 0.026 * pc.scale);
        p.setPen(QPen(QColor(30, 41, 59, 200), std::max(0.8, cam.R * 0.01)));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(pc.pt, sr, sr * 0.85);
        p.drawLine(pc.pt + QPointF(-sr * 1.4, sr * 0.35), pc.pt + QPointF(sr * 0.2, sr * 0.35));
        if (slashed) {
            p.setPen(QPen(QColor(220, 38, 38), std::max(1.1, cam.R * 0.016)));
            p.drawLine(cam.project(-0.115, y + 0.008, 0.255).pt, cam.project(0.115, y - 0.008, 0.255).pt);
        }
    }
}

void drawSpikeCrown(QPainter &p, const Camera3D &cam, const QColor &hairBright, const QColor &hairDark,
                    const QColor &rim, const std::vector<std::array<float, 9>> &spikes) {
    for (const auto &s : spikes) {
        const QPolygonF tri = cam.poly({
            {s[0], s[1], s[2]},
            {s[3], s[4], s[5]},
            {s[6], s[7], s[8]},
        });
        QLinearGradient g(tri[0], tri[2]);
        g.setColorAt(0.0, hairDark);
        g.setColorAt(0.55, hairBright);
        g.setColorAt(1.0, mix(hairBright, Qt::white, 0.25));
        p.setBrush(g);
        p.setPen(QPen(withAlpha(rim, 0.65), std::max(0.8, cam.R * 0.012)));
        p.drawPolygon(tri);
    }
}

// ---------------------------------------------------------------------------------------------
// Built-in 3D Avatars
// ---------------------------------------------------------------------------------------------

void paintFemaleLight(QPainter &p, double R, const QColor &primary, const QColor &secondary, double level,
                      double seconds, double breath) {
    p.scale(breath, breath);
    for (int i = 0; i < 7; ++i) {
        const double sway = std::sin(seconds * 1.4 + i * 0.7) * R * 0.05;
        const double k = double(i) / 6.0;
        QPainterPath hair;
        hair.moveTo(-R * (0.14 + k * 0.18), -R * (0.48 - k * 0.04));
        hair.cubicTo(-R * (0.55 + k * 0.12) + sway, -R * 0.12, -R * (0.62 - k * 0.08) - sway, R * 0.25,
                     -R * (0.36 - k * 0.10), R * 0.56);
        hair.moveTo(R * (0.10 + k * 0.12), -R * (0.45 - k * 0.05));
        hair.cubicTo(R * (0.42 + k * 0.08) - sway, -R * 0.06, R * (0.46 + k * 0.05) + sway, R * 0.24,
                     R * (0.54 - k * 0.06), R * 0.54);
        QPen ribbon(withAlpha(mix(primary, secondary, k), 0.16 + 0.12 * (1.0 - k) + level * 0.18),
                    std::max(1.2, R * (0.045 - k * 0.004)));
        ribbon.setCapStyle(Qt::RoundCap);
        p.setPen(ribbon);
        p.setBrush(Qt::NoBrush);
        p.drawPath(hair);
    }
    QPainterPath torso;
    torso.moveTo(-R * 0.62, R * 0.58);
    torso.cubicTo(-R * 0.42, R * 0.18, -R * 0.16, R * 0.14, 0.0, R * 0.12);
    torso.cubicTo(R * 0.18, R * 0.14, R * 0.44, R * 0.20, R * 0.60, R * 0.58);
    torso.closeSubpath();
    QRadialGradient torsoGrad(QPointF(0, R * 0.25), R * 0.65);
    torsoGrad.setColorAt(0.0, withAlpha(Qt::white, 0.42 + level * 0.2));
    torsoGrad.setColorAt(0.45, withAlpha(primary, 0.36));
    torsoGrad.setColorAt(1.0, withAlpha(secondary, 0.0));
    p.setPen(Qt::NoPen);
    p.setBrush(torsoGrad);
    p.drawPath(torso);

    for (int s = 0; s < 3; ++s) {
        QPainterPath fold;
        const double dy = s * R * 0.08;
        fold.moveTo(-R * 0.44, R * 0.34 + dy);
        fold.cubicTo(-R * 0.12, R * 0.52 + dy, R * 0.18, R * 0.46 + dy, R * 0.46, R * 0.32 + dy);
        p.setPen(QPen(withAlpha(Qt::white, 0.30 - s * 0.07 + level * 0.15), std::max(1.2, R * 0.018)));
        p.setBrush(Qt::NoBrush);
        p.drawPath(fold);
    }
    QRadialGradient headGrad(QPointF(R * 0.09, -R * 0.18), R * 0.34);
    headGrad.setColorAt(0.0, withAlpha(Qt::white, 0.90));
    headGrad.setColorAt(0.45, withAlpha(primary, 0.58));
    headGrad.setColorAt(1.0, withAlpha(primary, 0.0));
    p.setPen(Qt::NoPen);
    p.setBrush(headGrad);
    p.drawEllipse(QPointF(0.0, -R * 0.18), R * 0.24, R * 0.30);

    for (int i = 0; i < 36; ++i) {
        const double a = i * 2.39996 + seconds * 0.35;
        const double rad = R * (0.30 + 0.56 * std::fmod(i * 0.6180339, 1.0));
        const double alpha = 0.25 + 0.55 * std::pow(std::sin(seconds * 2.1 + i), 2.0);
        p.setBrush(withAlpha(i % 3 == 0 ? Qt::white : (i % 2 ? primary : secondary), alpha));
        const double sz = (i % 5 == 0) ? 2.2 : 1.3;
        p.drawEllipse(QPointF(std::cos(a) * rad, std::sin(a) * rad * 0.9), sz, sz);
    }
}

void paintMaleHologram(QPainter &p, const Camera3D &cam, const QColor &primary, const QColor &secondary, double level,
                       double seconds, bool active) {
    const auto plot = [&](double x, double y, double z, double bright) {
        const ProjPoint pr = cam.project(x, y, z);
        const double depth = std::clamp(0.45 + pr.z * 0.55, 0.15, 1.0);
        const double jitter = active ? (std::sin(seconds * 14.0 + x * 19.0 + y * 23.0) * level * 2.2) : 0.0;
        const QColor col = mix(secondary, primary, depth);
        p.setBrush(withAlpha(bright > 0.85 ? Qt::white : col, depth * (0.55 + 0.35 * bright + level * 0.25)));
        const double pt = std::max(1.0, cam.R * 0.011 * (0.7 + 0.6 * depth));
        p.drawEllipse(QPointF(pr.pt.x() + jitter, pr.pt.y()), pt, pt);
    };
    p.setPen(Qt::NoPen);
#ifdef Q_OS_ANDROID
    constexpr int kHeadPts = 140;
    constexpr int kTorsoCols = 14;
    constexpr int kTorsoPts = 98;
#else
    constexpr int kHeadPts = 260;
    constexpr int kTorsoCols = 20;
    constexpr int kTorsoPts = 160;
#endif
    for (int i = 0; i < kHeadPts; ++i) {
        const double v = 1.0 - 2.0 * (i + 0.5) / kHeadPts;
        const double phi = std::acos(std::clamp(v, -1.0, 1.0));
        const double theta = i * 2.39996323;
        double x = std::sin(phi) * std::cos(theta) * 0.27;
        const double y = -0.22 + std::cos(phi) * 0.33;
        const double z = std::sin(phi) * std::sin(theta) * 0.28;
        if (y > -0.10) x *= 0.86;
        const double eyeBand = (y > -0.27 && y < -0.17 && z > 0.16) ? 0.95 : 0.5;
        plot(x, y, z, eyeBand);
    }
    for (int i = 0; i < kTorsoPts; ++i) {
        const double u = double(i % kTorsoCols) / double(kTorsoCols - 1);
        const double row = double(i / kTorsoCols) / 7.0;
        const double y = 0.12 + row * 0.44;
        const double width = 0.14 + std::pow(row, 0.72) * 0.52;
        const double ang = (u - 0.5) * kPi;
        plot(std::sin(ang) * width, y, std::cos(ang) * (0.14 + row * 0.12), row < 0.25 ? 0.7 : 0.45);
    }
    drawScanlines(p, cam.R, primary, 0.10 + level * 0.10);
}

void paintNaruto(QPainter &p, const Camera3D &cam, double level, double seconds, bool active) {
    const QColor orange(249, 115, 22);
    const QColor gold(250, 204, 21);
    const QColor goldDark(202, 138, 4);
    const QColor rasengan(56, 189, 248);

    drawOrbitRing(p, cam, 0.76, 0.02, 0.42, -0.24, seconds * 1.1, orange, 0.55 + level * 0.3,
                  std::max(1.2, cam.R * 0.018), true);
    drawPedestal(p, cam, 0.61, orange, 0.55);

    // Orange & black high-collar shinobi jacket bust.
    drawShadedTorso(p, cam, orange, QColor(24, 24, 34), gold, 0.54, 0.12, 0.56);
    // Dark shoulder panels + center zipper stripe.
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(22, 24, 34));
    p.drawPolygon(cam.poly({{-0.51f, 0.27f, -0.01f}, {-0.23f, 0.12f, 0.04f}, {-0.13f, 0.29f, 0.12f}, {-0.40f, 0.36f, 0.04f}}));
    p.drawPolygon(cam.poly({{0.51f, 0.27f, -0.01f}, {0.23f, 0.12f, 0.04f}, {0.13f, 0.29f, 0.12f}, {0.40f, 0.36f, 0.04f}}));
    // High collar.
    p.setBrush(QColor(248, 250, 252, 235));
    p.drawPolygon(cam.poly({{-0.18f, 0.14f, 0.06f}, {-0.14f, 0.03f, 0.08f}, {0.0f, 0.17f, 0.19f},
                            {0.14f, 0.03f, 0.08f}, {0.18f, 0.14f, 0.06f}, {0.0f, 0.26f, 0.18f}}));
    p.setPen(QPen(QColor(226, 232, 240, 180), std::max(1.0, cam.R * 0.015)));
    p.drawLine(cam.project(0.0, 0.18, 0.19).pt, cam.project(0.0, 0.57, 0.16).pt);

    drawShadedHead(p, cam, QColor(255, 224, 189), QColor(232, 180, 138), orange);

    // Three whisker marks per cheek.
    p.setPen(QPen(QColor(120, 62, 32, 210), std::max(0.8, cam.R * 0.011)));
    for (int side : {-1, 1}) {
        for (int w = 0; w < 3; ++w) {
            const double wy = -0.115 + w * 0.032;
            const ProjPoint a = cam.project(side * 0.105, wy, 0.215);
            const ProjPoint b = cam.project(side * 0.185, wy + (w - 1) * 0.012, 0.155);
            if (a.z > 0.0 && b.z > -0.02) p.drawLine(a.pt, b.pt);
        }
    }

    // Glowing eyes (sky blue at rest, fiery sage/fox orange-gold while speaking/active).
    const QColor eyeCol = active ? QColor(251, 146, 60) : QColor(56, 189, 248);
    drawGlowingEye(p, cam, -0.095, -0.215, 0.22, eyeCol, 0.052, 0.028, true);
    drawGlowingEye(p, cam, 0.095, -0.215, 0.22, eyeCol, 0.052, 0.028, true);

    // Confident grin.
    if (cam.project(0.0, -0.025, 0.22).z > 0.0) {
        QPainterPath smile;
        smile.moveTo(cam.project(-0.075, -0.032, 0.205).pt);
        smile.quadTo(cam.project(0.0, -0.004 + level * 0.02, 0.235).pt, cam.project(0.075, -0.032, 0.205).pt);
        p.setPen(QPen(QColor(124, 58, 30), std::max(1.0, cam.R * 0.013)));
        p.setBrush(Qt::NoBrush);
        p.drawPath(smile);
    }

    drawHeadband(p, cam, QColor(24, 29, 44), false, -0.335);

    // Spiky golden 3D hair crown.
    drawSpikeCrown(p, cam, gold, goldDark, QColor(255, 243, 176), {
        {-0.26f, -0.34f, 0.02f, -0.14f, -0.46f, 0.05f, -0.39f, -0.51f, -0.02f},
        {-0.20f, -0.40f, 0.06f, -0.05f, -0.49f, 0.09f, -0.24f, -0.68f, 0.02f},
        {-0.09f, -0.45f, 0.10f, 0.09f, -0.45f, 0.10f, 0.0f, -0.74f, 0.08f},
        {0.05f, -0.49f, 0.09f, 0.20f, -0.40f, 0.06f, 0.24f, -0.68f, 0.02f},
        {0.14f, -0.46f, 0.05f, 0.26f, -0.34f, 0.02f, 0.39f, -0.51f, -0.02f},
        {-0.27f, -0.30f, 0.06f, -0.22f, -0.19f, 0.08f, -0.35f, -0.22f, 0.05f},
        {0.27f, -0.30f, 0.06f, 0.22f, -0.19f, 0.08f, 0.35f, -0.22f, 0.05f},
        // Forehead bangs flanking plate.
        {-0.21f, -0.38f, 0.15f, -0.13f, -0.38f, 0.22f, -0.19f, -0.24f, 0.20f},
        {0.21f, -0.38f, 0.15f, 0.13f, -0.38f, 0.22f, 0.19f, -0.24f, 0.20f},
    });

    // Orbiting luminous Rasengan chakra sphere!
    const double ra = seconds * 1.45 + 0.55;
    const ProjPoint rp = cam.project(std::cos(ra) * 0.49, 0.30 + std::sin(seconds * 2.5) * 0.04,
                                     std::sin(ra) * 0.30 + 0.18);
    const double rr = cam.R * (0.115 + level * 0.03) * rp.scale;
    QRadialGradient rg(rp.pt, rr * 1.9);
    rg.setColorAt(0.0, QColor(240, 252, 255, 245));
    rg.setColorAt(0.32, withAlpha(rasengan, 0.92));
    rg.setColorAt(0.68, withAlpha(QColor(14, 165, 233), 0.35));
    rg.setColorAt(1.0, QColor(0, 0, 0, 0));
    p.setPen(Qt::NoPen);
    p.setBrush(rg);
    p.drawEllipse(rp.pt, rr * 1.9, rr * 1.9);
    p.setPen(QPen(QColor(255, 255, 255, 200), std::max(0.9, cam.R * 0.011)));
    p.setBrush(Qt::NoBrush);
    for (int s = 0; s < 3; ++s) {
        p.save();
        p.translate(rp.pt);
        p.rotate(seconds * 190.0 + s * 60.0);
        p.drawEllipse(QPointF(0, 0), rr * 0.92, rr * 0.38);
        p.restore();
    }

    drawOrbitRing(p, cam, 0.76, 0.02, 0.42, -0.24, seconds * 1.1, orange, 0.72 + level * 0.25,
                  std::max(1.3, cam.R * 0.018), false);
    drawScanlines(p, cam.R, orange, 0.07 + level * 0.07);
}

void paintItachi(QPainter &p, const Camera3D &cam, double level, double seconds, bool active) {
    const QColor crimson(220, 38, 38);
    const QColor darkRed(127, 29, 29);
    const QColor cloak(18, 18, 24);

    drawOrbitRing(p, cam, 0.78, -0.02, -0.35, 0.26, -seconds * 0.9, crimson, 0.55 + level * 0.3,
                  std::max(1.2, cam.R * 0.018), true);
    drawPedestal(p, cam, 0.61, crimson, 0.60);

    // Tall dark rogue cloak & dramatic crimson-lined collar.
    drawShadedTorso(p, cam, cloak, darkRed, crimson, 0.58, 0.10, 0.57);
    const QPolygonF collar = cam.poly({
        {-0.30f, 0.18f, -0.02f},
        {-0.27f, -0.04f, 0.02f},
        {-0.14f, 0.08f, 0.16f},
        {0.0f, 0.15f, 0.21f},
        {0.14f, 0.08f, 0.16f},
        {0.27f, -0.04f, 0.02f},
        {0.30f, 0.18f, -0.02f},
        {0.0f, 0.28f, 0.20f},
    });
    p.setBrush(QColor(22, 16, 22));
    p.setPen(QPen(crimson, std::max(1.3, cam.R * 0.018)));
    p.drawPolygon(collar);

    // Iconic red cloud emblem on chest.
    const ProjPoint cc = cam.project(-0.18, 0.39, 0.15);
    if (cc.z > -0.02) {
        const double cr = cam.R * 0.048 * cc.scale;
        p.setBrush(crimson);
        p.setPen(QPen(QColor(248, 250, 252, 220), std::max(0.8, cam.R * 0.01)));
        p.drawEllipse(cc.pt, cr * 1.25, cr * 0.72);
        p.drawEllipse(cc.pt + QPointF(cr * 0.85, -cr * 0.25), cr * 0.75, cr * 0.58);
        p.drawEllipse(cc.pt + QPointF(-cr * 0.75, -cr * 0.15), cr * 0.62, cr * 0.48);
    }

    // Back raven hair mass.
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(15, 16, 22));
    p.drawPolygon(cam.poly({{-0.31f, -0.45f, -0.08f}, {0.0f, -0.58f, -0.10f}, {0.31f, -0.45f, -0.08f},
                            {0.30f, 0.02f, -0.12f}, {-0.30f, 0.02f, -0.12f}}));

    drawShadedHead(p, cam, QColor(238, 224, 214), QColor(196, 174, 164), crimson, 0.23, 0.285, -0.22);

    // Signature tear-trough stress lines under eyes.
    p.setPen(QPen(QColor(82, 58, 62, 200), std::max(0.9, cam.R * 0.012)));
    for (int side : {-1, 1}) {
        const ProjPoint a = cam.project(side * 0.055, -0.185, 0.235);
        const ProjPoint b = cam.project(side * 0.105, -0.090, 0.215);
        if (a.z > 0.0) p.drawLine(a.pt, b.pt);
    }

    // Crimson 3-tomoe Sharingan eyes!
    drawGlowingEye(p, cam, -0.092, -0.225, 0.22, QColor(239, 68, 68), 0.052, 0.029, true, true);
    drawGlowingEye(p, cam, 0.092, -0.225, 0.22, QColor(239, 68, 68), 0.052, 0.029, true, true);

    // Calm composed mouth.
    if (cam.project(0.0, -0.035, 0.22).z > 0.0) {
        p.setPen(QPen(QColor(96, 62, 66), std::max(1.0, cam.R * 0.012)));
        p.drawLine(cam.project(-0.055, -0.035, 0.215).pt, cam.project(0.055, -0.035, 0.215).pt);
    }

    // Slashed rogue headband!
    drawHeadband(p, cam, QColor(20, 22, 32), true, -0.345);

    // Sleek raven hair + iconic long face-framing cheek locks.
    drawSpikeCrown(p, cam, QColor(32, 34, 46), QColor(12, 12, 18), withAlpha(crimson, 0.6), {
        {-0.26f, -0.36f, 0.05f, 0.0f, -0.54f, 0.06f, -0.21f, -0.56f, 0.0f},
        {0.26f, -0.36f, 0.05f, 0.0f, -0.54f, 0.06f, 0.21f, -0.56f, 0.0f},
        {-0.18f, -0.45f, 0.08f, 0.18f, -0.45f, 0.08f, 0.0f, -0.59f, 0.05f},
        // Long inner framing locks beside cheeks.
        {-0.22f, -0.36f, 0.15f, -0.145f, -0.36f, 0.21f, -0.16f, -0.01f, 0.19f},
        {0.22f, -0.36f, 0.15f, 0.145f, -0.36f, 0.21f, 0.16f, -0.01f, 0.19f},
        // Center forehead strand.
        {-0.04f, -0.39f, 0.24f, 0.04f, -0.39f, 0.24f, 0.0f, -0.27f, 0.26f},
    });

    // Orbiting dark crow silhouettes with crimson eyes!
    for (int i = 0; i < 4; ++i) {
        const double ca = seconds * (active ? 1.55 : 0.85) + i * (kPi * 0.5);
        const double cy = -0.38 + (i % 2) * 0.50 + std::sin(seconds * 2.4 + i) * 0.05;
        const ProjPoint cp = cam.project(std::cos(ca) * 0.64, cy, std::sin(ca) * 0.42);
        const double s = cam.R * 0.072 * cp.scale;
        const double flap = std::sin(seconds * 9.0 + i * 2.1) * s * 0.42;
        QPainterPath crow;
        crow.moveTo(cp.pt + QPointF(-s, -flap));
        crow.quadTo(cp.pt + QPointF(-s * 0.35, -s * 0.45), cp.pt);
        crow.quadTo(cp.pt + QPointF(s * 0.35, -s * 0.45), cp.pt + QPointF(s, -flap));
        p.setPen(QPen(QColor(20, 12, 16, 230), std::max(1.8, s * 0.30)));
        p.setBrush(Qt::NoBrush);
        p.drawPath(crow);
        p.setPen(QPen(withAlpha(crimson, 0.78), std::max(0.8, s * 0.10)));
        p.drawPath(crow);
    }

    drawOrbitRing(p, cam, 0.78, -0.02, -0.35, 0.26, -seconds * 0.9, crimson, 0.78 + level * 0.22,
                  std::max(1.3, cam.R * 0.018), false);
    drawScanlines(p, cam.R, crimson, 0.07 + level * 0.08);
}

void paintMinato(QPainter &p, const Camera3D &cam, double level, double seconds, bool active) {
    const QColor yellow(250, 204, 21);
    const QColor amber(245, 158, 11);
    const QColor flame(239, 68, 68);
    const QColor sky(56, 189, 248);

    drawOrbitRing(p, cam, 0.78, 0.0, 0.30, 0.32, seconds * 1.6, yellow, 0.62 + level * 0.28,
                  std::max(1.2, cam.R * 0.018), true);
    drawPedestal(p, cam, 0.61, yellow, 0.62);

    // Crisp white Hokage cloak with iconic blazing red flame hem!
    drawShadedTorso(p, cam, QColor(241, 245, 249), QColor(226, 232, 240), yellow, 0.58, 0.10, 0.57);
    // High white collar.
    p.setBrush(QColor(248, 250, 252));
    p.setPen(QPen(withAlpha(flame, 0.8), std::max(1.0, cam.R * 0.014)));
    p.drawPolygon(cam.poly({{-0.26f, 0.15f, 0.03f}, {-0.22f, 0.0f, 0.06f}, {0.0f, 0.16f, 0.20f},
                            {0.22f, 0.0f, 0.06f}, {0.26f, 0.15f, 0.03f}, {0.0f, 0.27f, 0.19f}}));
    // Flame pattern along cloak bottom.
    p.setPen(Qt::NoPen);
    p.setBrush(flame);
    for (int f = -3; f <= 3; ++f) {
        const float fx = f * 0.15f;
        p.drawPolygon(cam.poly({
            {fx - 0.08f, 0.56f, 0.11f},
            {fx, 0.40f + (std::abs(f) % 2) * 0.04f, 0.16f},
            {fx + 0.08f, 0.56f, 0.11f},
        }));
    }

    drawShadedHead(p, cam, QColor(255, 228, 198), QColor(232, 186, 148), yellow, 0.235, 0.28, -0.22);
    drawGlowingEye(p, cam, -0.092, -0.22, 0.22, sky, 0.050, 0.027, true);
    drawGlowingEye(p, cam, 0.092, -0.22, 0.22, sky, 0.050, 0.027, true);
    drawHeadband(p, cam, QColor(30, 58, 138), false, -0.34);

    // Swept spiky Yellow Flash hair + long distinctive jaw-length side bangs.
    drawSpikeCrown(p, cam, yellow, amber, QColor(254, 249, 195), {
        {-0.26f, -0.34f, 0.02f, -0.14f, -0.45f, 0.04f, -0.44f, -0.44f, -0.03f},
        {-0.23f, -0.40f, 0.05f, -0.07f, -0.48f, 0.08f, -0.32f, -0.66f, 0.01f},
        {-0.11f, -0.45f, 0.09f, 0.06f, -0.47f, 0.09f, -0.06f, -0.76f, 0.06f},
        {0.02f, -0.47f, 0.09f, 0.17f, -0.42f, 0.06f, 0.18f, -0.72f, 0.04f},
        {0.14f, -0.45f, 0.04f, 0.26f, -0.34f, 0.02f, 0.44f, -0.46f, -0.03f},
        // Long Yellow Flash cheek bangs.
        {-0.25f, -0.36f, 0.14f, -0.15f, -0.36f, 0.20f, -0.24f, 0.06f, 0.17f},
        {0.25f, -0.36f, 0.14f, 0.15f, -0.36f, 0.20f, 0.24f, 0.06f, 0.17f},
    });

    // Orbiting glowing three-pronged Flying Raijin kunai!
    const double ka = seconds * (active ? 2.1 : 1.15) - 0.5;
    const ProjPoint kp = cam.project(std::cos(ka) * 0.56, 0.14, std::sin(ka) * 0.34 + 0.14);
    const double ks = cam.R * 0.11 * kp.scale;
    p.save();
    p.translate(kp.pt);
    p.rotate(seconds * 120.0);
    p.setBrush(QColor(226, 232, 240));
    p.setPen(QPen(yellow, std::max(1.0, ks * 0.12)));
    QPolygonF kunai;
    kunai << QPointF(0, -ks * 1.15) << QPointF(ks * 0.26, -ks * 0.25) << QPointF(ks * 0.62, -ks * 0.48)
          << QPointF(ks * 0.30, ks * 0.12) << QPointF(0, ks * 0.05) << QPointF(-ks * 0.30, ks * 0.12)
          << QPointF(-ks * 0.62, -ks * 0.48) << QPointF(-ks * 0.26, -ks * 0.25);
    p.drawPolygon(kunai);
    p.setPen(QPen(QColor(254, 240, 138), std::max(1.4, ks * 0.22)));
    p.drawLine(QPointF(0, ks * 0.08), QPointF(0, ks * 0.72));
    p.setBrush(Qt::NoBrush);
    p.drawEllipse(QPointF(0, ks * 0.88), ks * 0.18, ks * 0.18);
    p.restore();

    // Yellow flash lightning crackle arcs.
    p.setPen(QPen(withAlpha(QColor(254, 249, 195), 0.70 + level * 0.28), std::max(1.1, cam.R * 0.014)));
    for (int b = 0; b < 2; ++b) {
        const double ang = seconds * 2.3 + b * kPi;
        const ProjPoint p0 = cam.project(std::cos(ang) * 0.44, -0.54, std::sin(ang) * 0.20);
        const ProjPoint p1 = cam.project(std::cos(ang + 0.22) * 0.60, -0.25, std::sin(ang) * 0.25);
        const ProjPoint p2 = cam.project(std::cos(ang - 0.08) * 0.50, -0.02, std::sin(ang) * 0.22);
        p.drawLine(p0.pt, p1.pt);
        p.drawLine(p1.pt, p2.pt);
    }

    drawOrbitRing(p, cam, 0.78, 0.0, 0.30, 0.32, seconds * 1.6, yellow, 0.85, std::max(1.3, cam.R * 0.018), false);
    drawScanlines(p, cam.R, yellow, 0.06 + level * 0.08);
}

void paintSuperman(QPainter &p, const Camera3D &cam, double level, double seconds, bool active) {
    const QColor cobalt(37, 99, 235);
    const QColor crimson(220, 38, 38);
    const QColor gold(250, 204, 21);

    drawOrbitRing(p, cam, 0.78, 0.04, 0.28, -0.18, seconds * 0.9, QColor(96, 165, 250), 0.55 + level * 0.25,
                  std::max(1.2, cam.R * 0.018), true);
    drawPedestal(p, cam, 0.62, cobalt, 0.60);

    // Billowing crimson 3D cape behind shoulders!
    const float sway = float(std::sin(seconds * 2.1) * 0.06);
    const QPolygonF cape = cam.poly({
        {-0.30f, 0.10f, -0.06f},
        {0.30f, 0.10f, -0.06f},
        {0.72f + sway, 0.52f, -0.26f},
        {0.46f + sway, 0.64f, -0.22f},
        {-0.46f - sway, 0.64f, -0.22f},
        {-0.72f - sway, 0.52f, -0.26f},
    });
    QLinearGradient cg(cape.boundingRect().topLeft(), cape.boundingRect().bottomRight());
    cg.setColorAt(0.0, crimson);
    cg.setColorAt(0.6, QColor(153, 27, 27));
    cg.setColorAt(1.0, crimson.lighter(115));
    p.setBrush(cg);
    p.setPen(QPen(withAlpha(gold, 0.45), std::max(1.0, cam.R * 0.014)));
    p.drawPolygon(cape);

    // Broad heroic cobalt-blue armored bust.
    drawShadedTorso(p, cam, cobalt, QColor(56, 189, 248), QColor(147, 197, 253), 0.62, 0.10, 0.57);

    // Iconic red & gold diamond chest shield with geometric 'S'.
    const ProjPoint sc = cam.project(0.0, 0.34, 0.19);
    if (sc.z > -0.04) {
        const QPolygonF shield = cam.poly({
            {-0.145f, 0.22f, 0.175f},
            {0.145f, 0.22f, 0.175f},
            {0.205f, 0.30f, 0.165f},
            {0.0f, 0.49f, 0.195f},
            {-0.205f, 0.30f, 0.165f},
        });
        p.setBrush(gold);
        p.setPen(QPen(crimson, std::max(2.0, cam.R * 0.028 * sc.scale)));
        p.drawPolygon(shield);

        QFont f;
        f.setBold(true);
        f.setPixelSize(std::max(8, int(cam.R * 0.21 * sc.scale)));
        p.setFont(f);
        p.setPen(crimson);
        p.drawText(shield.boundingRect().adjusted(0, -cam.R * 0.03, 0, 0), Qt::AlignCenter, u"S"_s);
    }

    // Strong jawline head.
    drawShadedHead(p, cam, QColor(250, 214, 184), QColor(218, 170, 134), QColor(147, 197, 253), 0.24, 0.275, -0.22);

    // Eyes (heroic sky-blue at rest; glowing crimson heat-vision when speaking/active!).
    const QColor eyeCol = active ? QColor(248, 113, 113) : QColor(59, 130, 246);
    drawGlowingEye(p, cam, -0.088, -0.23, 0.225, eyeCol, 0.046, 0.024, false);
    drawGlowingEye(p, cam, 0.088, -0.23, 0.225, eyeCol, 0.046, 0.024, false);

    // Sculpted dark hair + signature forehead S-curl!
    p.setBrush(QColor(18, 22, 36));
    p.setPen(QPen(QColor(96, 165, 250, 140), std::max(0.9, cam.R * 0.012)));
    p.drawPolygon(cam.poly({
        {-0.25f, -0.28f, 0.04f},
        {-0.26f, -0.45f, 0.02f},
        {-0.10f, -0.55f, 0.08f},
        {0.14f, -0.54f, 0.08f},
        {0.26f, -0.43f, 0.02f},
        {0.25f, -0.28f, 0.04f},
        {0.18f, -0.37f, 0.20f},
        {0.0f, -0.40f, 0.24f},
        {-0.18f, -0.37f, 0.20f},
    }));
    // Signature curl.
    QPainterPath curl;
    curl.moveTo(cam.project(0.02, -0.40, 0.24).pt);
    curl.cubicTo(cam.project(-0.07, -0.35, 0.265).pt, cam.project(0.06, -0.29, 0.265).pt,
                 cam.project(-0.02, -0.285, 0.26).pt);
    p.setPen(QPen(QColor(18, 22, 36), std::max(1.8, cam.R * 0.024)));
    p.setBrush(Qt::NoBrush);
    p.drawPath(curl);

    drawOrbitRing(p, cam, 0.78, 0.04, 0.28, -0.18, seconds * 0.9, gold, 0.72 + level * 0.25,
                  std::max(1.3, cam.R * 0.018), false);
    drawScanlines(p, cam.R, QColor(96, 165, 250), 0.06 + level * 0.07);
}

void paintNinja(QPainter &p, const Camera3D &cam, double level, double seconds, bool active) {
    const QColor teal(20, 184, 166);
    const QColor cyan(56, 189, 248);
    const QColor obsidian(15, 20, 28);

    drawOrbitRing(p, cam, 0.76, 0.0, -0.38, -0.28, -seconds * 1.3, teal, 0.58 + level * 0.3,
                  std::max(1.2, cam.R * 0.017), true);
    drawPedestal(p, cam, 0.61, teal, 0.58);

    // Katana hilt rising diagonally behind right shoulder!
    p.setPen(QPen(QColor(226, 232, 240, 220), std::max(2.0, cam.R * 0.028)));
    p.drawLine(cam.project(0.16, 0.14, -0.18).pt, cam.project(0.50, -0.44, -0.22).pt);
    p.setPen(QPen(teal, std::max(2.2, cam.R * 0.032)));
    p.drawLine(cam.project(0.32, -0.14, -0.20).pt, cam.project(0.46, -0.38, -0.21).pt);
    // Tsuba guard.
    p.setPen(QPen(QColor(250, 204, 21), std::max(1.8, cam.R * 0.024)));
    p.drawLine(cam.project(0.24, -0.19, -0.19).pt, cam.project(0.39, -0.08, -0.19).pt);

    // Armored shinobi bust + crossed chest straps.
    drawShadedTorso(p, cam, obsidian, QColor(30, 41, 59), teal, 0.56, 0.11, 0.56);
    p.setPen(QPen(withAlpha(teal, 0.85), std::max(1.6, cam.R * 0.022)));
    p.drawLine(cam.project(-0.34, 0.14, 0.09).pt, cam.project(0.26, 0.54, 0.14).pt);
    p.drawLine(cam.project(0.34, 0.14, 0.09).pt, cam.project(-0.26, 0.54, 0.14).pt);

    // Full wrapped hood & face mask (dark silhouette with narrow eye opening).
    drawShadedHead(p, cam, QColor(36, 46, 62), obsidian, teal, 0.255, 0.295, -0.21);
    // Exposed skin band around eyes.
    const QPolygonF slit = cam.poly({
        {-0.195f, -0.275f, 0.16f},
        {0.0f, -0.285f, 0.255f},
        {0.195f, -0.275f, 0.16f},
        {0.185f, -0.175f, 0.16f},
        {0.0f, -0.165f, 0.255f},
        {-0.185f, -0.175f, 0.16f},
    });
    p.setBrush(QColor(225, 192, 166));
    p.setPen(QPen(teal, std::max(0.8, cam.R * 0.01)));
    p.drawPolygon(slit);

    // Intense glowing ninja eyes.
    drawGlowingEye(p, cam, -0.092, -0.225, 0.23, active ? QColor(250, 204, 21) : cyan, 0.050, 0.025, true);
    drawGlowingEye(p, cam, 0.092, -0.225, 0.23, active ? QColor(250, 204, 21) : cyan, 0.050, 0.025, true);

    // Glowing mask seam + metallic brow guard.
    p.setPen(QPen(withAlpha(teal, 0.65), std::max(1.0, cam.R * 0.013)));
    p.drawLine(cam.project(-0.15, -0.09, 0.20).pt, cam.project(0.15, -0.09, 0.20).pt);
    p.drawLine(cam.project(0.0, -0.16, 0.25).pt, cam.project(0.0, 0.06, 0.20).pt);

    // Trailing scarf ribbon waving behind neck.
    const float wave = float(std::sin(seconds * 3.4) * 0.08);
    p.setBrush(teal.darker(120));
    p.setPen(QPen(cyan, std::max(0.9, cam.R * 0.011)));
    p.drawPolygon(cam.poly({{-0.20f, 0.08f, -0.04f}, {-0.62f, 0.18f + wave, -0.14f},
                            {-0.54f, 0.30f + wave, -0.12f}, {-0.18f, 0.16f, -0.02f}}));

    // Spinning 4-point shuriken orbiting in 3D!
    for (int s = 0; s < 2; ++s) {
        const double sa = seconds * (active ? 2.4 : 1.3) + s * kPi;
        const ProjPoint sp = cam.project(std::cos(sa) * 0.62, -0.06 + s * 0.24, std::sin(sa) * 0.38);
        const double sr = cam.R * 0.082 * sp.scale;
        p.save();
        p.translate(sp.pt);
        p.rotate(seconds * 320.0 * (s == 0 ? 1.0 : -1.0));
        QPolygonF star;
        for (int k = 0; k < 8; ++k) {
            const double ang = k * kPi * 0.25;
            const double rr = (k % 2 == 0) ? sr : sr * 0.32;
            star << QPointF(std::cos(ang) * rr, std::sin(ang) * rr);
        }
        p.setBrush(QColor(226, 232, 240));
        p.setPen(QPen(cyan, std::max(0.8, sr * 0.12)));
        p.drawPolygon(star);
        p.setBrush(obsidian);
        p.drawEllipse(QPointF(0, 0), sr * 0.18, sr * 0.18);
        p.restore();
    }

    drawOrbitRing(p, cam, 0.76, 0.0, -0.38, -0.28, -seconds * 1.3, cyan, 0.76, std::max(1.2, cam.R * 0.017), false);
    drawScanlines(p, cam.R, teal, 0.08 + level * 0.08);
}

void paintIronman(QPainter &p, const Camera3D &cam, double level, double seconds, bool active) {
    const QColor crimson(185, 28, 28);
    const QColor brightRed(239, 68, 68);
    const QColor gold(250, 204, 21);
    const QColor goldDark(180, 118, 12);
    const QColor arc(103, 232, 249);

    drawOrbitRing(p, cam, 0.79, 0.0, 0.24, -0.32, seconds * 1.0, arc, 0.58 + level * 0.30,
                  std::max(1.2, cam.R * 0.017), true);
    drawPedestal(p, cam, 0.62, arc, 0.62);

    // Armored crimson & gold chest plate.
    drawShadedTorso(p, cam, crimson, brightRed, gold, 0.61, 0.11, 0.57);
    // Gold shoulder pauldrons.
    p.setBrush(gold);
    p.setPen(QPen(crimson.darker(150), std::max(0.9, cam.R * 0.012)));
    p.drawPolygon(cam.poly({{-0.58f, 0.28f, -0.02f}, {-0.30f, 0.12f, 0.05f}, {-0.26f, 0.24f, 0.12f}, {-0.50f, 0.36f, 0.03f}}));
    p.drawPolygon(cam.poly({{0.58f, 0.28f, -0.02f}, {0.30f, 0.12f, 0.05f}, {0.26f, 0.24f, 0.12f}, {0.50f, 0.36f, 0.03f}}));

    // Glowing Arc Reactor chest core!
    const ProjPoint ap = cam.project(0.0, 0.35, 0.20);
    if (ap.z > -0.04) {
        const double ar = cam.R * (0.115 + level * 0.025) * ap.scale;
        QRadialGradient ag(ap.pt, ar * 1.9);
        ag.setColorAt(0.0, QColor(240, 253, 255, 255));
        ag.setColorAt(0.38, withAlpha(arc, 0.95));
        ag.setColorAt(0.70, withAlpha(QColor(6, 182, 212), 0.38));
        ag.setColorAt(1.0, QColor(0, 0, 0, 0));
        p.setPen(Qt::NoPen);
        p.setBrush(ag);
        p.drawEllipse(ap.pt, ar * 1.9, ar * 1.9);
        p.setPen(QPen(QColor(226, 232, 240), std::max(1.6, ar * 0.16)));
        p.setBrush(QColor(207, 250, 254));
        p.drawEllipse(ap.pt, ar * 0.78, ar * 0.78);
        p.setPen(QPen(QColor(14, 116, 144), std::max(0.9, ar * 0.08)));
        for (int k = 0; k < 6; ++k) {
            const double ang = k * kPi / 3.0 + seconds * 0.7;
            p.drawLine(ap.pt + QPointF(std::cos(ang) * ar * 0.34, std::sin(ang) * ar * 0.34),
                       ap.pt + QPointF(std::cos(ang) * ar * 0.78, std::sin(ang) * ar * 0.78));
        }
    }

    // Armored crimson outer helmet dome.
    drawShadedHead(p, cam, brightRed, crimson.darker(120), gold, 0.255, 0.305, -0.22);

    // Iconic sculpted gold faceplate!
    const QPolygonF plate = cam.poly({
        {-0.175f, -0.455f, 0.14f},
        {-0.065f, -0.455f, 0.22f},
        {-0.045f, -0.375f, 0.255f},
        {0.045f, -0.375f, 0.255f},
        {0.065f, -0.455f, 0.22f},
        {0.175f, -0.455f, 0.14f},
        {0.215f, -0.255f, 0.14f},
        {0.170f, -0.065f, 0.16f},
        {0.115f, 0.055f, 0.18f},
        {-0.115f, 0.055f, 0.18f},
        {-0.170f, -0.065f, 0.16f},
        {-0.215f, -0.255f, 0.14f},
    });
    QLinearGradient fg(plate.boundingRect().topLeft(), plate.boundingRect().bottomRight());
    fg.setColorAt(0.0, QColor(254, 240, 138));
    fg.setColorAt(0.45, gold);
    fg.setColorAt(1.0, goldDark);
    p.setBrush(fg);
    p.setPen(QPen(QColor(80, 18, 18), std::max(1.0, cam.R * 0.014)));
    p.drawPolygon(plate);

    // Crimson jawline chin notch & cheek panel seams.
    p.setBrush(crimson);
    p.drawPolygon(cam.poly({{-0.105f, 0.005f, 0.21f}, {0.105f, 0.005f, 0.21f},
                            {0.085f, 0.062f, 0.19f}, {-0.085f, 0.062f, 0.19f}}));
    p.setPen(QPen(QColor(92, 24, 24, 210), std::max(0.9, cam.R * 0.012)));
    p.drawLine(cam.project(-0.185, -0.15, 0.19).pt, cam.project(-0.10, -0.06, 0.23).pt);
    p.drawLine(cam.project(0.185, -0.15, 0.19).pt, cam.project(0.10, -0.06, 0.23).pt);
    p.drawLine(cam.project(-0.085, -0.045, 0.235).pt, cam.project(0.085, -0.045, 0.235).pt);

    // Piercing glowing cyan-white visor eye slits!
    for (int side : {-1, 1}) {
        const QPolygonF slit = cam.poly({
            {float(side * 0.042), -0.235f, 0.265f},
            {float(side * 0.165), -0.265f, 0.215f},
            {float(side * 0.155), -0.212f, 0.215f},
            {float(side * 0.048), -0.195f, 0.265f},
        });
        const ProjPoint ec = cam.project(side * 0.105, -0.228, 0.245);
        if (ec.z < -0.04) continue;
        const double er = cam.R * (0.095 + (active ? 0.03 : 0.0) + level * 0.03) * ec.scale;
        QRadialGradient eg(ec.pt, er);
        eg.setColorAt(0.0, withAlpha(arc, 0.90));
        eg.setColorAt(1.0, QColor(0, 0, 0, 0));
        p.setPen(Qt::NoPen);
        p.setBrush(eg);
        p.drawEllipse(ec.pt, er, er);
        p.setBrush(QColor(236, 254, 255));
        p.drawPolygon(slit);
    }

    drawOrbitRing(p, cam, 0.79, 0.0, 0.24, -0.32, seconds * 1.0, arc, 0.85, std::max(1.3, cam.R * 0.018), false);
    drawScanlines(p, cam.R, arc, 0.06 + level * 0.08);
}

void paintHacker(QPainter &p, const Camera3D &cam, double level, double seconds, bool active) {
    const QColor neon(34, 197, 94);
    const QColor cyan(6, 182, 212);
    const QColor hoodDark(10, 16, 18);

    drawOrbitRing(p, cam, 0.78, 0.02, 0.34, 0.20, seconds * 1.0, neon, 0.60 + level * 0.30,
                  std::max(1.2, cam.R * 0.017), true);
    drawPedestal(p, cam, 0.62, neon, 0.65);

    // Hooded dark techwear torso.
    drawShadedTorso(p, cam, hoodDark, QColor(20, 44, 34), neon, 0.60, 0.10, 0.57);
    // Glowing circuit zipper seams.
    p.setPen(QPen(withAlpha(neon, 0.65), std::max(1.0, cam.R * 0.013)));
    p.drawLine(cam.project(0.0, 0.14, 0.18).pt, cam.project(0.0, 0.57, 0.16).pt);
    p.drawLine(cam.project(-0.14, 0.22, 0.17).pt, cam.project(-0.14, 0.42, 0.16).pt);
    p.drawLine(cam.project(0.14, 0.22, 0.17).pt, cam.project(0.14, 0.42, 0.16).pt);

    // Oversized pointed 3D cyber hood framing deep shadow!
    const QPolygonF hood = cam.poly({
        {-0.39f, 0.15f, -0.02f},
        {-0.38f, -0.26f, 0.02f},
        {-0.26f, -0.53f, 0.04f},
        {0.0f, -0.63f, 0.09f},
        {0.26f, -0.53f, 0.04f},
        {0.38f, -0.26f, 0.02f},
        {0.39f, 0.15f, -0.02f},
        {0.0f, 0.22f, 0.16f},
    });
    p.setBrush(hoodDark);
    p.setPen(QPen(neon, std::max(1.5, cam.R * 0.020)));
    p.drawPolygon(hood);

    // Inner shadowy recess.
    p.setBrush(QColor(3, 7, 10));
    p.setPen(Qt::NoPen);
    p.drawPolygon(cam.poly({
        {-0.26f, 0.06f, 0.08f},
        {-0.27f, -0.27f, 0.09f},
        {0.0f, -0.49f, 0.11f},
        {0.27f, -0.27f, 0.09f},
        {0.26f, 0.06f, 0.08f},
        {0.0f, 0.14f, 0.12f},
    }));

    // Crisp luminous white/neon geometric cyber-mask!
    const QPolygonF mask = cam.poly({
        {-0.185f, -0.34f, 0.17f},
        {0.0f, -0.41f, 0.22f},
        {0.185f, -0.34f, 0.17f},
        {0.195f, -0.14f, 0.17f},
        {0.115f, 0.01f, 0.19f},
        {0.0f, 0.085f, 0.22f},
        {-0.115f, 0.01f, 0.19f},
        {-0.195f, -0.14f, 0.17f},
    });
    QLinearGradient mg(mask.boundingRect().topLeft(), mask.boundingRect().bottomRight());
    mg.setColorAt(0.0, QColor(240, 253, 244));
    mg.setColorAt(0.65, QColor(203, 213, 225));
    mg.setColorAt(1.0, QColor(148, 163, 184));
    p.setBrush(mg);
    p.setPen(QPen(withAlpha(neon, 0.85), std::max(1.0, cam.R * 0.014)));
    p.drawPolygon(mask);

    // Sharp cyber mask brows, glowing neon eyes, and iconic stylized smirk/goatee lines.
    p.setPen(QPen(QColor(12, 18, 22), std::max(1.4, cam.R * 0.018)));
    p.drawLine(cam.project(-0.145, -0.285, 0.215).pt, cam.project(-0.045, -0.255, 0.245).pt);
    p.drawLine(cam.project(0.145, -0.285, 0.215).pt, cam.project(0.045, -0.255, 0.245).pt);
    drawGlowingEye(p, cam, -0.088, -0.215, 0.23, active ? cyan : neon, 0.046, 0.022, true);
    drawGlowingEye(p, cam, 0.088, -0.215, 0.23, active ? cyan : neon, 0.046, 0.022, true);

    QPainterPath smirk;
    smirk.moveTo(cam.project(-0.115, -0.065, 0.215).pt);
    smirk.quadTo(cam.project(0.0, -0.010, 0.245).pt, cam.project(0.115, -0.065, 0.215).pt);
    p.setPen(QPen(QColor(15, 23, 26), std::max(1.3, cam.R * 0.016)));
    p.setBrush(Qt::NoBrush);
    p.drawPath(smirk);
    p.drawLine(cam.project(0.0, -0.005, 0.235).pt, cam.project(0.0, 0.068, 0.22).pt);

    // Orbiting 3D Matrix neon binary/hex glyphs!
    if (cam.R >= 36.0) {
        static const QString kGlyphs[] = {u"01"_s, u"10"_s, u"0x"_s, u"FF"_s, u"11"_s, u">_"_s};
        QFont gf(u"Consolas"_s);
        gf.setBold(true);
        for (int i = 0; i < 6; ++i) {
            const double ga = seconds * (active ? 1.45 : 0.72) + i * (kPi / 3.0);
            const double gy = -0.35 + (i % 3) * 0.34 + std::sin(seconds * 1.9 + i) * 0.05;
            const ProjPoint gp = cam.project(std::cos(ga) * 0.68, gy, std::sin(ga) * 0.44);
            gf.setPixelSize(std::max(7, int(cam.R * 0.095 * gp.scale)));
            p.setFont(gf);
            const double alpha = std::clamp(0.32 + gp.z * 0.55 + level * 0.2, 0.18, 0.95);
            p.setPen(withAlpha(i % 2 == 0 ? neon : cyan, alpha));
            p.drawText(gp.pt, kGlyphs[i]);
        }
    }

    drawOrbitRing(p, cam, 0.78, 0.02, 0.34, 0.20, seconds * 1.0, neon, 0.80, std::max(1.3, cam.R * 0.018), false);
    drawScanlines(p, cam.R, neon, 0.11 + level * 0.10);
}

// ---------------------------------------------------------------------------------------------
// Custom 3D Mesh (.obj / .stl / .glb) & 3D-Shaped Image Upload Renderers
// ---------------------------------------------------------------------------------------------

void paintCustomMesh(QPainter &p, const Camera3D &cam, const AvatarMesh &mesh, const QColor &primary,
                     const QColor &secondary, double level, double seconds) {
    drawOrbitRing(p, cam, 0.78, 0.04, 0.34, -0.22, seconds * 0.75, primary, 0.55 + level * 0.25,
                  std::max(1.1, cam.R * 0.016), true);
    drawPedestal(p, cam, 0.62, primary, 0.65);

    const size_t vCount = mesh.vertices.size();
    std::vector<ProjPoint> projected(vCount);
    for (size_t i = 0; i < vCount; ++i) {
        const QVector3D &v = mesh.vertices[i];
        projected[i] = cam.project(v.x(), v.y(), v.z());
    }

    struct DrawTri {
        const AvatarMesh::Triangle *tri{nullptr};
        double depth{0.0};
        double diff{0.0};
        double spec{0.0};
        double rim{0.0};
    };
    std::vector<DrawTri> drawList;
    drawList.reserve(mesh.triangles.size());

    const QVector3D keyLight = QVector3D(-0.42f, -0.58f, 0.70f).normalized();
    const QVector3D halfVec = (keyLight + QVector3D(0.0f, 0.0f, 1.0f)).normalized();

    for (const AvatarMesh::Triangle &t : mesh.triangles) {
        const ProjPoint &pa = projected[size_t(t.a)];
        const ProjPoint &pb = projected[size_t(t.b)];
        const ProjPoint &pc = projected[size_t(t.c)];
        // Double-sided lighting so inside-out STL/OBJ files still look solid and clean.
        QVector3D n = cam.rotate(t.normal.x(), t.normal.y(), t.normal.z());
        if (n.z() < 0.0f) n = -n;
        const double diff = std::clamp(double(QVector3D::dotProduct(n, keyLight)), 0.0, 1.0);
        const double spec = std::pow(std::clamp(double(QVector3D::dotProduct(n, halfVec)), 0.0, 1.0), 18.0);
        const double rim = std::pow(1.0 - std::clamp(double(n.z()), 0.0, 1.0), 2.0);
        drawList.push_back(DrawTri{&t, (pa.z + pb.z + pc.z) / 3.0, diff, spec, rim});
    }

    std::sort(drawList.begin(), drawList.end(),
              [](const DrawTri &lhs, const DrawTri &rhs) { return lhs.depth < rhs.depth; });

    const bool wire = drawList.size() <= 1400;
    const QPen wirePen(withAlpha(primary, 0.22 + level * 0.18), std::max(0.5, cam.R * 0.005));

    QPolygonF poly(3);
    for (const DrawTri &d : drawList) {
        poly[0] = projected[size_t(d.tri->a)].pt;
        poly[1] = projected[size_t(d.tri->b)].pt;
        poly[2] = projected[size_t(d.tri->c)].pt;
        const QColor base = d.tri->tint.isValid() ? mix(d.tri->tint, primary, 0.18) : mix(secondary, primary, 0.62);
        const double shade = 0.28 + 0.62 * d.diff + level * 0.10;
        QColor fill = QColor::fromRgbF(float(std::clamp(base.redF() * shade + d.spec * 0.38 + d.rim * primary.redF() * 0.45, 0.0, 1.0)),
                                       float(std::clamp(base.greenF() * shade + d.spec * 0.38 + d.rim * primary.greenF() * 0.45, 0.0, 1.0)),
                                       float(std::clamp(base.blueF() * shade + d.spec * 0.42 + d.rim * primary.blueF() * 0.48, 0.0, 1.0)),
                                       0.92f);
        p.setBrush(fill);
        p.setPen(wire ? wirePen : QPen(fill, 0.4));
        p.drawPolygon(poly);
    }

    drawOrbitRing(p, cam, 0.78, 0.04, 0.34, -0.22, seconds * 0.75, secondary, 0.80,
                  std::max(1.2, cam.R * 0.017), false);
    drawScanlines(p, cam.R, primary, 0.07 + level * 0.07);
}

void drawFittedPixmap(QPainter &p, const QRectF &targetCircle, const QPixmap &pix, const QPointF &parallax,
                      const QColor &primary, const QColor &secondary, double R) {
    if (!pix.isNull() && pix.width() > 0 && pix.height() > 0) {
        const double imgW = pix.width();
        const double imgH = pix.height();
        // Slight overscale (1.12) lets spherical parallax slide without showing gaps at the rim.
        const double scale = std::max(targetCircle.width() / imgW, targetCircle.height() / imgH) * 1.12;
        const double drawW = imgW * scale;
        const double drawH = imgH * scale;
        const QPointF c = targetCircle.center() + parallax;
        p.drawPixmap(QRectF(c.x() - drawW * 0.5, c.y() - drawH * 0.5, drawW, drawH), pix, QRectF(0, 0, imgW, imgH));
    } else {
        const QPointF c = targetCircle.center();
        const double r = targetCircle.width() * 0.5;
        QRadialGradient bg(c, r);
        bg.setColorAt(0.0, withAlpha(primary, 0.42));
        bg.setColorAt(1.0, withAlpha(secondary, 0.16));
        p.fillRect(targetCircle, bg);
        p.setPen(QPen(withAlpha(Qt::white, 0.78), std::max(1.4, R * 0.028)));
        p.setBrush(withAlpha(primary, 0.45));
        p.drawEllipse(QPointF(c.x(), c.y() - r * 0.18), r * 0.25, r * 0.25);
        p.drawEllipse(QPointF(c.x(), c.y() + r * 0.54), r * 0.48, r * 0.36);
    }
}

void paintCustomImage3D(QPainter &p, const Camera3D &cam, const AvatarRenderParams &params, double yaw, double pitch,
                        double breath) {
    const double R = cam.R;
    const QColor &primary = params.primary;
    const QColor &secondary = params.secondary;
    const double level = params.level;
    const double seconds = params.seconds;
    const QPixmap pix = params.customPixmap ? *params.customPixmap : QPixmap{};

    // Mode 1: True depth-sorted 3D luminance-relief particle bust!
    if (params.shape == AvatarShape::Bust && params.reliefCloud && !params.reliefCloud->empty()) {
        drawOrbitRing(p, cam, 0.78, 0.04, 0.34, -0.22, seconds * 0.9, primary, 0.55 + level * 0.25,
                      std::max(1.1, R * 0.016), true);
        drawPedestal(p, cam, 0.62, primary, 0.62);

        struct PDraw {
            QPointF pt;
            double z;
            QColor col;
            double sz;
        };
        std::vector<PDraw> list;
        list.reserve(params.reliefCloud->size());
        for (const AvatarMesh::ReliefPoint &rp : *params.reliefCloud) {
            const ProjPoint pr = cam.project(rp.x, rp.y, rp.z);
            const double depth = std::clamp(0.55 + pr.z * 0.75, 0.25, 1.15);
            const double jitter = params.active ? std::sin(seconds * 13.0 + rp.x * 20.0 + rp.y * 17.0) * level * 1.4 : 0.0;
            const double ptSz = std::max(1.2, R * 0.022 * rp.size * pr.scale);
            list.push_back(PDraw{QPointF(pr.pt.x() + jitter, pr.pt.y()), pr.z,
                                 mix(rp.color, primary, std::clamp(0.18 - pr.z * 0.25, 0.04, 0.35)),
                                 ptSz * std::clamp(depth, 0.75, 1.25)});
        }
        std::sort(list.begin(), list.end(), [](const PDraw &a, const PDraw &b) { return a.z < b.z; });
        p.setPen(Qt::NoPen);
        for (const PDraw &d : list) {
            p.setBrush(withAlpha(d.col, std::clamp(0.65 + d.z * 0.45, 0.30, 0.98)));
            p.drawEllipse(d.pt, d.sz, d.sz);
        }
        drawOrbitRing(p, cam, 0.78, 0.04, 0.34, -0.22, seconds * 0.9, secondary, 0.80,
                      std::max(1.2, R * 0.017), false);
        drawScanlines(p, R, primary, 0.08 + level * 0.08);
        return;
    }

    // Mode 2: Rotating extruded 3D metallic coin / medallion slab!
    if (params.shape == AvatarShape::Coin) {
        const double r = R * 0.69 * std::clamp(breath, 0.96, 1.06);
        const double sx = std::max(0.28, std::abs(std::cos(yaw)));
        const double sy = std::max(0.68, std::cos(pitch));
        const double thick = std::sin(yaw) * R * 0.13;
        drawPedestal(p, cam, 0.64, primary, 0.52);

        // Extruded metallic thickness edge slices.
        constexpr int kSlices = 7;
        for (int i = kSlices; i >= 1; --i) {
            const double f = double(i) / kSlices;
            const QColor edgeCol = mix(secondary.darker(150), primary, 1.0 - f * 0.55);
            p.setPen(Qt::NoPen);
            p.setBrush(withAlpha(edgeCol, 0.92));
            p.drawEllipse(QPointF(-thick * f, 0.0), r * sx, r * sy);
        }

        const QRectF face(-r * sx, -r * sy, r * sx * 2.0, r * sy * 2.0);
        QPainterPath clip;
        clip.addEllipse(face);
        p.save();
        p.setClipPath(clip);
        drawFittedPixmap(p, face, pix, QPointF(0, 0), primary, secondary, R);

        // Moving holographic diagonal glare reacting to tilt.
        const double gx = std::sin(yaw * 1.4 + seconds * 0.8) * r * 0.7;
        QLinearGradient glare(QPointF(gx - r * 0.6, -r), QPointF(gx + r * 0.6, r));
        glare.setColorAt(0.0, QColor(255, 255, 255, 0));
        glare.setColorAt(0.46, QColor(255, 255, 255, 58));
        glare.setColorAt(0.54, QColor(255, 255, 255, 0));
        glare.setColorAt(1.0, QColor(0, 0, 0, 52));
        p.fillRect(face, glare);
        p.restore();

        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(withAlpha(primary, 0.90), std::max(2.0, R * 0.036)));
        p.drawEllipse(face);
        p.setPen(QPen(withAlpha(Qt::white, 0.55), std::max(0.9, R * 0.012)));
        p.drawEllipse(face.adjusted(2.5, 2.5, -2.5, -2.5));
        return;
    }

    // Mode 3: Extruded tilting 3D holographic hexagonal shield!
    if (params.shape == AvatarShape::Prism) {
        const double r = R * 0.72 * std::clamp(breath, 0.96, 1.06);
        const double sx = std::max(0.45, std::abs(std::cos(yaw * 0.85)));
        const double sy = std::max(0.74, std::cos(pitch));
        const double thick = std::sin(yaw) * R * 0.11;
        const auto hexPoly = [&](double ox, double oy, double scale) {
            QPolygonF h;
            for (int i = 0; i < 6; ++i) {
                const double a = i * (kPi / 3.0) - kPi / 2.0;
                h << QPointF(ox + std::cos(a) * r * scale * sx, oy + std::sin(a) * r * scale * sy);
            }
            return h;
        };
        drawPedestal(p, cam, 0.65, primary, 0.56);
        for (int i = 6; i >= 1; --i) {
            const double f = double(i) / 6.0;
            p.setPen(Qt::NoPen);
            p.setBrush(withAlpha(mix(secondary.darker(155), primary, 1.0 - f * 0.5), 0.90));
            p.drawPolygon(hexPoly(-thick * f, f * R * 0.025, 1.0));
        }
        const QPolygonF front = hexPoly(0.0, 0.0, 1.0);
        QPainterPath clip;
        clip.addPolygon(front);
        p.save();
        p.setClipPath(clip);
        drawFittedPixmap(p, front.boundingRect(), pix, QPointF(std::sin(yaw) * r * 0.08, std::sin(pitch) * r * 0.06),
                         primary, secondary, R);
        // Vertical sweeping holographic scan bar.
        const double barY = std::sin(seconds * 1.7) * r * 0.85;
        QLinearGradient scan(QPointF(0, barY - r * 0.14), QPointF(0, barY + r * 0.14));
        scan.setColorAt(0.0, QColor(255, 255, 255, 0));
        scan.setColorAt(0.5, withAlpha(secondary, 0.28 + level * 0.2));
        scan.setColorAt(1.0, QColor(255, 255, 255, 0));
        p.fillRect(front.boundingRect(), scan);
        p.restore();

        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(withAlpha(primary, 0.92), std::max(2.0, R * 0.034)));
        p.drawPolygon(front);
        p.setPen(QPen(withAlpha(secondary, 0.55), std::max(1.0, R * 0.014)));
        p.drawPolygon(hexPoly(0.0, 0.0, 1.07));
        return;
    }

    // Mode 4 (default): True 3D Holographic Glass Orb with orbital rings, wireframe arcs, specular & parallax!
    drawOrbitRing(p, cam, 0.82, 0.0, 0.42, -0.34, seconds * 0.95, primary, 0.65 + level * 0.25,
                  std::max(1.3, R * 0.020), true);
    drawOrbitRing(p, cam, 0.76, 0.0, -0.52, 0.44, -seconds * 0.7, secondary, 0.50 + level * 0.22,
                  std::max(1.0, R * 0.014), true);
    drawPedestal(p, cam, 0.65, primary, 0.52);

    const double rClip = R * 0.67 * std::clamp(breath, 0.96, 1.06);
    const QRectF circle(-rClip, -rClip, rClip * 2.0, rClip * 2.0);
    QPainterPath clipPath;
    clipPath.addEllipse(circle);

    p.save();
    p.setClipPath(clipPath);
    const QPointF parallax(std::sin(yaw) * rClip * 0.11, std::sin(pitch) * rClip * 0.09);
    drawFittedPixmap(p, circle, pix, parallax, primary, secondary, R);

    // Spherical 3D limb darkening + Fresnel holographic rim light.
    QRadialGradient sphereShade(QPointF(-rClip * 0.26, -rClip * 0.28), rClip * 1.18);
    sphereShade.setColorAt(0.0, QColor(255, 255, 255, 32));
    sphereShade.setColorAt(0.58, QColor(0, 0, 0, 0));
    sphereShade.setColorAt(0.84, QColor(4, 8, 22, 95));
    sphereShade.setColorAt(0.95, withAlpha(primary, 0.48 + level * 0.25));
    sphereShade.setColorAt(1.0, withAlpha(secondary, 0.72));
    p.fillRect(circle, sphereShade);

    // Subtle rotating 3D latitude & longitude hologram arcs over the glass sphere.
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(withAlpha(primary, 0.17 + level * 0.10), std::max(0.7, R * 0.008)));
    for (int m = 0; m < 3; ++m) {
        const double ma = yaw + m * (kPi / 3.0);
        const double rx = std::abs(std::cos(ma)) * rClip;
        p.drawEllipse(QPointF(0, 0), rx, rClip);
    }
    p.drawEllipse(QPointF(0, -rClip * 0.36), rClip * 0.92, rClip * 0.18);
    p.drawEllipse(QPointF(0, rClip * 0.36), rClip * 0.92, rClip * 0.18);

    // Crisp glossy top-left glass specular highlight.
    QRadialGradient spec(QPointF(-rClip * 0.36, -rClip * 0.38), rClip * 0.46);
    spec.setColorAt(0.0, QColor(255, 255, 255, 115));
    spec.setColorAt(0.55, QColor(255, 255, 255, 22));
    spec.setColorAt(1.0, QColor(255, 255, 255, 0));
    p.setPen(Qt::NoPen);
    p.setBrush(spec);
    p.drawEllipse(QPointF(-rClip * 0.36, -rClip * 0.38), rClip * 0.42, rClip * 0.28);
    p.restore();

    // Luminous beveled glass edge ring.
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(withAlpha(primary, 0.85 + level * 0.15), std::max(1.8, R * 0.030)));
    p.drawEllipse(circle);

    // Front halves of the dual orbital energy rings wrapping over the 3D sphere!
    drawOrbitRing(p, cam, 0.82, 0.0, 0.42, -0.34, seconds * 0.95, primary, 0.86,
                  std::max(1.4, R * 0.022), false);
    drawOrbitRing(p, cam, 0.76, 0.0, -0.52, 0.44, -seconds * 0.7, secondary, 0.72,
                  std::max(1.1, R * 0.016), false);
}

} // namespace

AvatarLook avatarLookFromId(const QString &id) {
    if (id == u"female_light"_s) return AvatarLook::FemaleLight;
    if (id == u"male_hologram"_s) return AvatarLook::MaleHologram;
    if (id == u"naruto"_s) return AvatarLook::Naruto;
    if (id == u"itachi"_s) return AvatarLook::Itachi;
    if (id == u"minato"_s) return AvatarLook::Minato;
    if (id == u"superman"_s) return AvatarLook::Superman;
    if (id == u"ninja"_s) return AvatarLook::Ninja;
    if (id == u"ironman"_s) return AvatarLook::Ironman;
    if (id == u"hacker"_s) return AvatarLook::Hacker;
    if (id == u"custom"_s) return AvatarLook::CustomImage;
    return AvatarLook::Core;
}

QString avatarLookId(AvatarLook look) {
    switch (look) {
    case AvatarLook::Core: return u"core"_s;
    case AvatarLook::FemaleLight: return u"female_light"_s;
    case AvatarLook::MaleHologram: return u"male_hologram"_s;
    case AvatarLook::Naruto: return u"naruto"_s;
    case AvatarLook::Itachi: return u"itachi"_s;
    case AvatarLook::Minato: return u"minato"_s;
    case AvatarLook::Superman: return u"superman"_s;
    case AvatarLook::Ninja: return u"ninja"_s;
    case AvatarLook::Ironman: return u"ironman"_s;
    case AvatarLook::Hacker: return u"hacker"_s;
    case AvatarLook::CustomImage: return u"custom"_s;
    }
    return u"core"_s;
}

AvatarShape avatarShapeFromId(const QString &id) {
    if (id == u"full"_s) return AvatarShape::Full;
    if (id == u"coin"_s) return AvatarShape::Coin;
    if (id == u"bust"_s) return AvatarShape::Bust;
    if (id == u"prism"_s) return AvatarShape::Prism;
    return AvatarShape::Orb;
}

QString avatarShapeId(AvatarShape shape) {
    switch (shape) {
    case AvatarShape::Full: return u"full"_s;
    case AvatarShape::Orb: return u"orb"_s;
    case AvatarShape::Coin: return u"coin"_s;
    case AvatarShape::Bust: return u"bust"_s;
    case AvatarShape::Prism: return u"prism"_s;
    }
    return u"orb"_s;
}

void AvatarRenderer::paint(QPainter &p, const QRectF &rect, const AvatarRenderParams &params) {
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);

    const bool isMesh = params.look == AvatarLook::CustomImage && params.customMesh && !params.customMesh->isEmpty();
    const double breath = 1.0 + 0.022 * std::sin(params.seconds * 1.9) + params.level * 0.045;

    // Full-body stage showcase for custom photos: fills the entire card area cleanly with gentle 3D
    // parallax tilt, top-weighted head-to-toe framing, subtle holographic accents, and a soft dark
    // bottom vignette so the compact voice dock stays effortless to read.
    if (params.look == AvatarLook::CustomImage && !isMesh && params.shape == AvatarShape::Full) {
        const QPixmap pix = params.customPixmap ? *params.customPixmap : QPixmap{};
        const double w = rect.width();
        const double h = rect.height();
        const double minDim = std::min(w, h);
        const bool isCompactThumb = minDim < 110.0;
        const double cornerR = isCompactThumb ? std::min(12.0, minDim * 0.16) : 10.0;

        QPainterPath frameClip;
        frameClip.addRoundedRect(rect, cornerR, cornerR);
        p.setClipPath(frameClip);

        // Ambient holographic backdrop glowing softly behind full-body silhouettes / letterbox margins.
        QRadialGradient bg(QPointF(rect.center().x(), rect.top() + h * 0.42), std::max(w, h) * 0.72);
        bg.setColorAt(0.0, withAlpha(params.primary, 0.24 + params.level * 0.18));
        bg.setColorAt(0.50, withAlpha(params.secondary, 0.10 + params.level * 0.08));
        bg.setColorAt(1.0, QColor(5, 8, 15, 255));
        p.fillRect(rect, bg);

        const double yaw = std::sin(params.seconds * 0.55) * 0.12 + params.userYaw;
        const double pitch = std::sin(params.seconds * 0.42) * 0.04 + params.userPitch;

        if (!pix.isNull() && pix.width() > 0 && pix.height() > 0) {
            const double imgW = pix.width();
            const double imgH = pix.height();
            const double rectAspect = h > 0.0 ? (w / h) : 1.0;
            const double imgAspect = imgW / imgH;
            // Use cover when image and card aspect ratios are close so the avatar fills the whole stage
            // edge-to-edge; use full-height / contain when a tall full-body photo or very wide shot would
            // otherwise chop off limbs or head.
            const double ratioDiff = std::max(imgAspect / std::max(0.1, rectAspect),
                                              rectAspect / std::max(0.1, imgAspect));
            // Portrait / full-body photos fill the whole stage edge-to-edge smoothly; wide/square photos
            // stay uncropped horizontally with soft top/bottom feathered edges instead of harsh bars or ghosting.
            const bool useCover = (imgAspect <= 0.82 && ratioDiff <= 2.2) || (ratioDiff <= 1.55) || isCompactThumb;
            const double baseScale = useCover ? std::max(w / imgW, h / imgH) : std::min(w / imgW, h / imgH);
            const double zoom = (useCover ? 1.03 : 1.01) * std::clamp(breath, 0.99, 1.04);
            const double drawW = imgW * baseScale * zoom;
            const double drawH = imgH * baseScale * zoom;

            // Slight 3D parallax offset that responds to drag-to-spin and breathing.
            const double px = std::clamp(std::sin(yaw) * w * 0.030, -w * 0.035, w * 0.035);
            const double py = std::clamp(std::sin(pitch) * h * 0.022, -h * 0.025, h * 0.025);
            const double x = rect.center().x() - drawW * 0.5 + px;
            // Anchor toward the upper half above the bottom voice dock so head & full body stay nicely framed.
            const double usableH = isCompactThumb ? h : (h * 0.84);
            const double slackY = (useCover ? h : usableH) - drawH;
            const double y = useCover ? (rect.top() + slackY * 0.14 + py)
                                      : (rect.top() + std::max(0.0, slackY * 0.44) + py);

            const QRectF dstRect(x, y, drawW, drawH);
            p.drawPixmap(dstRect, pix, QRectF(0, 0, imgW, imgH));

            if (!useCover && !isCompactThumb) {
                // Feather top and bottom edges of non-matching aspect photos seamlessly into the dark stage.
                const double feather = std::clamp(drawH * 0.20, 24.0, 72.0);
                if (dstRect.top() > rect.top() + 2.0) {
                    QLinearGradient topFade(QPointF(0, dstRect.top()), QPointF(0, dstRect.top() + feather));
                    topFade.setColorAt(0.0, QColor(5, 8, 15, 250));
                    topFade.setColorAt(0.45, QColor(5, 8, 15, 110));
                    topFade.setColorAt(1.0, QColor(5, 8, 15, 0));
                    p.fillRect(QRectF(rect.left(), rect.top(), w, (dstRect.top() - rect.top()) + feather), topFade);
                }
                if (dstRect.bottom() < rect.bottom() - 2.0) {
                    QLinearGradient botFade(QPointF(0, dstRect.bottom() - feather), QPointF(0, dstRect.bottom()));
                    botFade.setColorAt(0.0, QColor(5, 8, 15, 0));
                    botFade.setColorAt(0.55, QColor(5, 8, 15, 140));
                    botFade.setColorAt(1.0, QColor(5, 8, 15, 252));
                    p.fillRect(QRectF(rect.left(), dstRect.bottom() - feather, w, (rect.bottom() - dstRect.bottom()) + feather), botFade);
                }
                // Subtle glowing holographic floor ring beneath the framed portrait.
                QRadialGradient glow(QPointF(rect.center().x(), dstRect.bottom() + 4.0), w * 0.42);
                glow.setColorAt(0.0, withAlpha(params.primary, 0.24 + params.level * 0.22));
                glow.setColorAt(1.0, QColor(0, 0, 0, 0));
                p.setPen(Qt::NoPen);
                p.setBrush(glow);
                p.drawEllipse(QPointF(rect.center().x(), dstRect.bottom() + 4.0), w * 0.40, 12.0);
            }
        } else {
            // Friendly placeholder silhouette before an image is picked.
            const double r = minDim * 0.24;
            const QPointF cc(rect.center().x(), rect.top() + h * 0.42);
            p.setPen(QPen(withAlpha(params.primary, 0.8), 2.0));
            p.setBrush(withAlpha(params.primary, 0.25));
            p.drawEllipse(QPointF(cc.x(), cc.y() - r * 0.65), r * 0.45, r * 0.52);
            p.drawRoundedRect(QRectF(cc.x() - r * 0.78, cc.y() - r * 0.02, r * 1.56, r * 1.75), r * 0.5, r * 0.5);
        }

        if (!isCompactThumb) {
            // Subtle speaking/listening aura sweep line.
            if (params.active && params.level > 0.04) {
                const double sy = rect.top() + (0.15 + 0.70 * (0.5 + 0.5 * std::sin(params.seconds * 2.1))) * h;
                QLinearGradient scan(QPointF(0, sy - 24), QPointF(0, sy + 24));
                scan.setColorAt(0.0, QColor(0, 0, 0, 0));
                scan.setColorAt(0.5, withAlpha(params.primary, std::min(0.24, 0.06 + params.level * 0.22)));
                scan.setColorAt(1.0, QColor(0, 0, 0, 0));
                p.fillRect(QRectF(rect.left(), sy - 24, w, 48), scan);
            }

            // Soft bottom gradient blend so overlaid waveform/state/caption/Talk button remain crystal clear.
            QLinearGradient bottomFade(QPointF(0, rect.top() + h * 0.62), QPointF(0, rect.bottom()));
            bottomFade.setColorAt(0.0, QColor(5, 8, 15, 0));
            bottomFade.setColorAt(0.52, QColor(5, 8, 15, 130));
            bottomFade.setColorAt(1.0, QColor(5, 8, 15, 232));
            p.fillRect(rect, bottomFade);

            // Subtle holographic corner frame brackets.
            const double bLen = std::clamp(minDim * 0.065, 12.0, 24.0);
            const QRectF br = rect.adjusted(8, 8, -8, -8);
            p.setPen(QPen(withAlpha(params.primary, 0.55 + params.level * 0.35), 1.6));
            p.setBrush(Qt::NoBrush);
            p.drawLine(br.topLeft(), br.topLeft() + QPointF(bLen, 0));
            p.drawLine(br.topLeft(), br.topLeft() + QPointF(0, bLen));
            p.drawLine(br.topRight(), br.topRight() + QPointF(-bLen, 0));
            p.drawLine(br.topRight(), br.topRight() + QPointF(0, bLen));
            p.drawLine(br.bottomLeft(), br.bottomLeft() + QPointF(bLen, 0));
            p.drawLine(br.bottomLeft(), br.bottomLeft() + QPointF(0, -bLen));
            p.drawLine(br.bottomRight(), br.bottomRight() + QPointF(-bLen, 0));
            p.drawLine(br.bottomRight(), br.bottomRight() + QPointF(0, -bLen));
        }

        // Crisp subtle reactive rim border.
        p.setPen(QPen(withAlpha(params.primary, 0.38 + params.level * 0.42), isCompactThumb ? 1.5 : 1.2));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(rect.adjusted(0.6, 0.6, -0.6, -0.6), cornerR, cornerR);
        p.restore();
        return;
    }

    const bool tallStage = rect.height() > rect.width() * 1.18 && rect.height() >= 260.0;
    const QPointF c = tallStage ? QPointF(rect.center().x(), rect.top() + rect.height() * 0.43) : rect.center();
    const double R = tallStage ? std::min(rect.width() * 0.485, rect.height() * 0.415)
                               : std::min(rect.width(), rect.height()) * 0.46;

    // Pick signature dial/aura palette for themed 3D characters, or keep active theme palette otherwise.
    QColor dialPrimary = params.primary;
    QColor dialSecondary = params.secondary;
    switch (params.look) {
    case AvatarLook::Naruto:
        dialPrimary = QColor(249, 115, 22);
        dialSecondary = QColor(56, 189, 248);
        break;
    case AvatarLook::Itachi:
        dialPrimary = QColor(220, 38, 38);
        dialSecondary = QColor(127, 29, 29);
        break;
    case AvatarLook::Minato:
        dialPrimary = QColor(250, 204, 21);
        dialSecondary = QColor(239, 68, 68);
        break;
    case AvatarLook::Superman:
        dialPrimary = QColor(59, 130, 246);
        dialSecondary = QColor(220, 38, 38);
        break;
    case AvatarLook::Ninja:
        dialPrimary = QColor(20, 184, 166);
        dialSecondary = QColor(56, 189, 248);
        break;
    case AvatarLook::Ironman:
        dialPrimary = QColor(239, 68, 68);
        dialSecondary = QColor(103, 232, 249);
        break;
    case AvatarLook::Hacker:
        dialPrimary = QColor(34, 197, 94);
        dialSecondary = QColor(6, 182, 212);
        break;
    default:
        break;
    }

    drawDialAndAura(p, c, R, dialPrimary, dialSecondary, params.level, params.seconds, params.active);

    p.translate(c);

    const double autoYaw = isMesh ? (params.seconds * 0.55) : (std::sin(params.seconds * 0.65) * 0.28);
    const double autoPitch = std::sin(params.seconds * 0.48) * 0.055;
    const double yaw = autoYaw + params.userYaw;
    const double pitch = std::clamp(autoPitch + params.userPitch, -0.85, 0.85);
    const Camera3D cam(R, breath, yaw, pitch);

    switch (params.look) {
    case AvatarLook::FemaleLight:
        paintFemaleLight(p, R, params.primary, params.secondary, params.level, params.seconds, breath);
        break;
    case AvatarLook::MaleHologram:
        paintMaleHologram(p, cam, params.primary, params.secondary, params.level, params.seconds, params.active);
        break;
    case AvatarLook::Naruto:
        paintNaruto(p, cam, params.level, params.seconds, params.active);
        break;
    case AvatarLook::Itachi:
        paintItachi(p, cam, params.level, params.seconds, params.active);
        break;
    case AvatarLook::Minato:
        paintMinato(p, cam, params.level, params.seconds, params.active);
        break;
    case AvatarLook::Superman:
        paintSuperman(p, cam, params.level, params.seconds, params.active);
        break;
    case AvatarLook::Ninja:
        paintNinja(p, cam, params.level, params.seconds, params.active);
        break;
    case AvatarLook::Ironman:
        paintIronman(p, cam, params.level, params.seconds, params.active);
        break;
    case AvatarLook::Hacker:
        paintHacker(p, cam, params.level, params.seconds, params.active);
        break;
    case AvatarLook::CustomImage:
        if (isMesh) {
            paintCustomMesh(p, cam, *params.customMesh, params.primary, params.secondary, params.level, params.seconds);
        } else {
            paintCustomImage3D(p, cam, params, yaw, pitch, breath);
        }
        break;
    case AvatarLook::Core:
        break;
    }

    p.restore();
}

} // namespace nexa
