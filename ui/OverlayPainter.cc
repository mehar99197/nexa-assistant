#include "ui/OverlayPainter.h"

#include <QFont>
#include <QFontMetricsF>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPolygonF>
#include <QRadialGradient>

#include <algorithm>
#include <cmath>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr double kPi = 3.14159265358979323846;

QColor withAlpha(QColor colour, double alpha) {
    colour.setAlphaF(std::clamp(alpha, 0.0, 1.0));
    return colour;
}

double pulseWave(qint64 timeMs, double periodMs) {
    if (periodMs <= 0.0) return 0.5;
    const double wrapped = std::fmod(std::fmod(double(timeMs), periodMs) + periodMs, periodMs);
    return 0.5 + 0.5 * std::sin((2.0 * kPi * wrapped) / periodMs);
}

QColor resolveAccent(const OverlayItem &item, const ThemeTokens &tokens) {
    if (item.color.isValid()) return item.color;
    if (item.kind == OverlayKind::ClickRipple || item.kind == OverlayKind::DragTrail) {
        if (tokens.act.isValid()) return tokens.act;
    }
    if (tokens.listen.isValid()) return tokens.listen;
    if (tokens.idle.isValid()) return tokens.idle;
    return QColor(0x5B, 0xE3, 0xD6);
}

QColor resolveWatchAccent(const ThemeTokens &tokens) {
    if (tokens.listen.isValid()) return tokens.listen;
    if (tokens.idle.isValid()) return tokens.idle;
    return QColor(0x5B, 0xE3, 0xD6);
}

QColor resolvePanel(const ThemeTokens &tokens) {
    return tokens.panel.isValid() ? tokens.panel : QColor(0x15, 0x1A, 0x21);
}

QColor resolveText(const ThemeTokens &tokens) {
    return tokens.text.isValid() ? tokens.text : QColor(0xE7, 0xEC, 0xF2);
}

QFont badgeFont(int pixelSize, bool bold = true) {
    QFont font;
    font.setPixelSize(pixelSize);
    font.setWeight(bold ? QFont::DemiBold : QFont::Normal);
    return font;
}

QRectF clampRectToCanvas(QRectF rect, const QRectF &bounds) {
    if (rect.width() > bounds.width()) {
        rect.moveLeft(bounds.left());
    } else if (rect.left() < bounds.left()) {
        rect.moveLeft(bounds.left());
    } else if (rect.right() > bounds.right()) {
        rect.moveRight(bounds.right());
    }

    if (rect.height() > bounds.height()) {
        rect.moveTop(bounds.top());
    } else if (rect.top() < bounds.top()) {
        rect.moveTop(bounds.top());
    } else if (rect.bottom() > bounds.bottom()) {
        rect.moveBottom(bounds.bottom());
    }
    return rect;
}

void drawFloatingBadge(QPainter &painter, const QRectF &canvas, QPointF anchor, const QString &label,
                       const QColor &accent, const ThemeTokens &tokens, double opacity, bool placeAbove) {
    if (label.isEmpty() || opacity <= 0.001) return;

    const QFont font = badgeFont(12, true);
    const QFontMetricsF fm(font);
    const double maxTextWidth = std::clamp(canvas.width() * 0.28, 120.0, 280.0);
    const QRectF textBounds = fm.boundingRect(QRectF(0.0, 0.0, maxTextWidth, 120.0),
                                              Qt::AlignLeft | Qt::TextWordWrap, label);
    constexpr double kPadX = 10.0;
    constexpr double kPadY = 5.0;
    const double pillW = textBounds.width() + 2.0 * kPadX;
    const double pillH = textBounds.height() + 2.0 * kPadY;

    const double topY = placeAbove ? (anchor.y() - pillH - 10.0) : (anchor.y() + 10.0);
    QRectF pill(anchor.x() - pillW * 0.5, topY, pillW, pillH);
    const QRectF safeBounds = canvas.adjusted(8.0, 8.0, -8.0, -8.0);
    if (placeAbove && pill.top() < safeBounds.top()) {
        pill.moveTop(anchor.y() + 10.0);
    }
    pill = clampRectToCanvas(pill, safeBounds);

    const QColor panel = resolvePanel(tokens);
    const QColor textColor = resolveText(tokens);

    painter.save();
    // Subtle dark drop shadow for legibility over bright desktop windows.
    painter.setPen(Qt::NoPen);
    painter.setBrush(withAlpha(QColor(Qt::black), 0.38 * opacity));
    painter.drawRoundedRect(pill.translated(0.0, 2.0), 7.0, 7.0);

    // Dark translucent pill body + glowing themed border.
    painter.setBrush(withAlpha(panel, 0.92 * opacity));
    painter.setPen(QPen(withAlpha(accent, 0.88 * opacity), 1.4));
    painter.drawRoundedRect(pill, 7.0, 7.0);

    painter.setFont(font);
    painter.setPen(withAlpha(textColor, opacity));
    painter.drawText(pill.adjusted(kPadX, kPadY, -kPadX, -kPadY), Qt::AlignLeft | Qt::AlignVCenter | Qt::TextWordWrap,
                     label);
    painter.restore();
}

void drawWatchBorder(QPainter &painter, const QRectF &canvas, const OverlayScene &scene,
                     const ThemeTokens &tokens, qint64 nowMs) {
    const QColor accent = resolveWatchAccent(tokens);
    const QColor panel = resolvePanel(tokens);
    const QColor textColor = resolveText(tokens);
    const double pulse = 0.72 + 0.28 * pulseWave(nowMs, 2600.0);

    painter.save();
    painter.setBrush(Qt::NoBrush);

    // Soft inward glow bands + crisp 3 px glowing perimeter frame.
    const QRectF outerGlow = canvas.adjusted(5.5, 5.5, -5.5, -5.5);
    if (outerGlow.width() > 2.0 && outerGlow.height() > 2.0) {
        painter.setPen(QPen(withAlpha(accent, 0.10 * pulse), 6.0));
        painter.drawRect(outerGlow);
    }
    const QRectF midGlow = canvas.adjusted(3.0, 3.0, -3.0, -3.0);
    if (midGlow.width() > 2.0 && midGlow.height() > 2.0) {
        painter.setPen(QPen(withAlpha(accent, 0.24 * pulse), 4.0));
        painter.drawRect(midGlow);
    }
    const QRectF primary = canvas.adjusted(1.5, 1.5, -1.5, -1.5);
    if (primary.width() > 1.0 && primary.height() > 1.0) {
        painter.setPen(QPen(withAlpha(accent, 0.68 * pulse), 3.0));
        painter.drawRect(primary);

        // Crisp HUD corner accent ticks.
        const double arm = std::clamp(std::min(canvas.width(), canvas.height()) * 0.025, 14.0, 28.0);
        painter.setPen(QPen(withAlpha(accent, 0.92 * pulse), 3.0, Qt::SolidLine, Qt::FlatCap));
        const struct {
            QPointF at;
            QPointF dx;
            QPointF dy;
        } corners[] = {
            {primary.topLeft(), {1.0, 0.0}, {0.0, 1.0}},
            {primary.topRight(), {-1.0, 0.0}, {0.0, 1.0}},
            {primary.bottomRight(), {-1.0, 0.0}, {0.0, -1.0}},
            {primary.bottomLeft(), {1.0, 0.0}, {0.0, -1.0}},
        };
        for (const auto &c : corners) {
            painter.drawLine(c.at, c.at + c.dx * arm);
            painter.drawLine(c.at, c.at + c.dy * arm);
        }
    }

    // Small unobtrusive top-right corner tally pill.
    const QString badgeText = scene.watchBorderBadge().isEmpty() ? u"NEXA LIVE · WATCHING"_s : scene.watchBorderBadge();
    const QFont font = badgeFont(11, true);
    const QFontMetricsF fm(font);
    const double textW = fm.horizontalAdvance(badgeText);
    const double textH = fm.height();
    constexpr double kDotRadius = 3.5;
    constexpr double kPadX = 10.0;
    constexpr double kPadY = 5.0;
    constexpr double kDotGap = 8.0;
    const double pillW = kPadX + kDotRadius * 2.0 + kDotGap + textW + kPadX;
    const double pillH = textH + 2.0 * kPadY;

    QRectF pill(canvas.right() - pillW - 14.0, canvas.top() + 14.0, pillW, pillH);
    pill = clampRectToCanvas(pill, canvas.adjusted(6.0, 6.0, -6.0, -6.0));
    const double radius = pill.height() * 0.5;

    painter.setPen(Qt::NoPen);
    painter.setBrush(withAlpha(QColor(Qt::black), 0.34));
    painter.drawRoundedRect(pill.translated(0.0, 1.5), radius, radius);

    painter.setBrush(withAlpha(panel, 0.86));
    painter.setPen(QPen(withAlpha(accent, 0.72 * pulse), 1.2));
    painter.drawRoundedRect(pill, radius, radius);

    const QPointF dotCenter(pill.left() + kPadX + kDotRadius, pill.center().y());
    painter.setPen(Qt::NoPen);
    painter.setBrush(withAlpha(accent, 0.32 * pulse));
    painter.drawEllipse(dotCenter, kDotRadius * 1.9, kDotRadius * 1.9);
    painter.setBrush(withAlpha(accent, 0.96));
    painter.drawEllipse(dotCenter, kDotRadius, kDotRadius);

    painter.setFont(font);
    painter.setPen(withAlpha(textColor, 0.95));
    const QRectF textRect(dotCenter.x() + kDotRadius + kDotGap, pill.top(),
                          pill.right() - (dotCenter.x() + kDotRadius + kDotGap) - kPadX + 2.0, pill.height());
    painter.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, badgeText);
    painter.restore();
}

void drawBox(QPainter &painter, const QRectF &canvas, const OverlayItem &item, const ThemeTokens &tokens,
             qint64 nowMs, double opacity) {
    QRectF rect = OverlayScene::mapRect(item.rect, item.normalized, item.referenceSize, canvas.size());
    if (rect.width() < 2.0 || rect.height() < 2.0) {
        const QPointF center = rect.center();
        rect = QRectF(center.x() - 16.0, center.y() - 16.0, 32.0, 32.0);
    }

    const QColor accent = resolveAccent(item, tokens);
    const double pulse = pulseWave(nowMs - item.createdMs, 1600.0);
    const double radius = std::clamp(std::min(rect.width(), rect.height()) * 0.12, 4.0, 12.0);

    painter.save();
    // Outer soft glow rings.
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(withAlpha(accent, 0.11 * opacity), 7.0));
    painter.drawRoundedRect(rect.adjusted(-2.5, -2.5, 2.5, 2.5), radius + 2.0, radius + 2.0);
    painter.setPen(QPen(withAlpha(accent, 0.24 * opacity), 4.0));
    painter.drawRoundedRect(rect.adjusted(-1.0, -1.0, 1.0, 1.0), radius + 1.0, radius + 1.0);

    // Subtle translucent fill + crisp primary border.
    painter.setBrush(withAlpha(accent, (0.09 + 0.05 * pulse) * opacity));
    painter.setPen(QPen(withAlpha(accent, 0.92 * opacity), 2.2));
    painter.drawRoundedRect(rect, radius, radius);

    // Pulsing corner brackets hugging the box.
    const double expand = 1.5 * pulse;
    const QRectF b = rect.adjusted(-expand, -expand, expand, expand);
    const double arm = std::clamp(std::min(b.width(), b.height()) * 0.24, 10.0, 22.0);
    QPen bracketPen(withAlpha(accent, (0.86 + 0.14 * pulse) * opacity), 3.2, Qt::SolidLine, Qt::RoundCap);
    painter.setPen(bracketPen);
    const struct {
        QPointF at;
        QPointF dx;
        QPointF dy;
    } corners[] = {
        {b.topLeft(), {1.0, 0.0}, {0.0, 1.0}},
        {b.topRight(), {-1.0, 0.0}, {0.0, 1.0}},
        {b.bottomRight(), {-1.0, 0.0}, {0.0, -1.0}},
        {b.bottomLeft(), {1.0, 0.0}, {0.0, -1.0}},
    };
    for (const auto &c : corners) {
        painter.drawLine(c.at, c.at + c.dx * arm);
        painter.drawLine(c.at, c.at + c.dy * arm);
    }
    painter.restore();

    if (!item.label.isEmpty()) {
        drawFloatingBadge(painter, canvas, QPointF(rect.center().x(), rect.top()), item.label, accent, tokens,
                          opacity, true);
    }
}

void drawCircle(QPainter &painter, const QRectF &canvas, const OverlayItem &item, const ThemeTokens &tokens,
                qint64 nowMs, double opacity) {
    QPointF center;
    double rx = 28.0;
    double ry = 28.0;
    if (item.rect.width() > 0.0 || item.rect.height() > 0.0) {
        const QRectF mapped = OverlayScene::mapRect(item.rect, item.normalized, item.referenceSize, canvas.size());
        center = mapped.center();
        rx = std::max(10.0, mapped.width() * 0.5);
        ry = std::max(10.0, mapped.height() * 0.5);
    } else {
        const QPointF rawCenter = item.to.isNull() ? item.rect.topLeft() : item.to;
        center = OverlayScene::mapPoint(rawCenter, item.normalized, item.referenceSize, canvas.size());
    }

    const QColor accent = resolveAccent(item, tokens);
    const double pulse = pulseWave(nowMs - item.createdMs, 1500.0);

    painter.save();
    // Pulsing outer echo ring.
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(withAlpha(accent, (0.42 * (1.0 - 0.45 * pulse)) * opacity), 2.0));
    painter.drawEllipse(center, rx + 4.0 + 4.5 * pulse, ry + 4.0 + 4.5 * pulse);

    // Outer glow stroke.
    painter.setPen(QPen(withAlpha(accent, 0.22 * opacity), 6.0));
    painter.drawEllipse(center, rx, ry);

    // Translucent fill + crisp primary ring.
    painter.setBrush(withAlpha(accent, (0.09 + 0.04 * pulse) * opacity));
    painter.setPen(QPen(withAlpha(accent, 0.96 * opacity), 2.6));
    painter.drawEllipse(center, rx, ry);
    painter.restore();

    if (!item.label.isEmpty()) {
        drawFloatingBadge(painter, canvas, QPointF(center.x(), center.y() - ry), item.label, accent, tokens,
                          opacity, true);
    }
}

void drawArrow(QPainter &painter, const QRectF &canvas, const OverlayItem &item, const ThemeTokens &tokens,
               qint64 nowMs, double opacity) {
    QPointF from = OverlayScene::mapPoint(item.from, item.normalized, item.referenceSize, canvas.size());
    const QPointF to = OverlayScene::mapPoint(item.to, item.normalized, item.referenceSize, canvas.size());
    const double dx = to.x() - from.x();
    const double dy = to.y() - from.y();
    double len = std::hypot(dx, dy);
    if (len < 2.0) {
        from = to + QPointF(-64.0, -40.0);
        len = std::hypot(to.x() - from.x(), to.y() - from.y());
    }

    const QPointF dir((to.x() - from.x()) / len, (to.y() - from.y()) / len);
    const QPointF perp(-dir.y(), dir.x());
    const QColor accent = resolveAccent(item, tokens);
    const double pulse = pulseWave(nowMs - item.createdMs, 1200.0);
    const double nudge = 3.5 * pulse;
    const QPointF tip = to - dir * nudge;
    const double headLen = std::clamp(len * 0.24, 13.0, 22.0);
    const double headHalfW = headLen * 0.62;
    const QPointF shaftEnd = tip - dir * (headLen * 0.35);

    painter.save();
    // Target pulse ring at `to`.
    painter.setPen(QPen(withAlpha(accent, (0.55 + 0.3 * pulse) * opacity), 1.8));
    painter.setBrush(withAlpha(accent, 0.22 * opacity));
    painter.drawEllipse(to, 4.5 + 2.5 * pulse, 4.5 + 2.5 * pulse);

    // Shaft glow + core stroke.
    QPen glowPen(withAlpha(accent, 0.22 * opacity), 8.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    painter.setPen(glowPen);
    painter.drawLine(from, shaftEnd);

    QLinearGradient grad(from, tip);
    grad.setColorAt(0.0, withAlpha(accent, 0.62 * opacity));
    grad.setColorAt(1.0, withAlpha(accent, 0.98 * opacity));
    QPen shaftPen(QBrush(grad), 3.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    painter.setPen(shaftPen);
    painter.drawLine(from, shaftEnd);

    // Crisp chevron arrowhead.
    const QPointF leftWing = tip - dir * headLen + perp * headHalfW;
    const QPointF rightWing = tip - dir * headLen - perp * headHalfW;
    QPolygonF chevron;
    chevron << leftWing << tip << rightWing;

    painter.setPen(QPen(withAlpha(accent, 0.25 * opacity), 7.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawPolyline(chevron);
    painter.setPen(QPen(withAlpha(accent, 0.98 * opacity), 3.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawPolyline(chevron);
    painter.restore();

    if (!item.label.isEmpty()) {
        drawFloatingBadge(painter, canvas, from, item.label, accent, tokens, opacity, true);
    }
}

void drawCallout(QPainter &painter, const QRectF &canvas, const OverlayItem &item, const ThemeTokens &tokens,
                 qint64 nowMs, double opacity) {
    QPointF anchor;
    if (item.rect.width() > 0.0 || item.rect.height() > 0.0) {
        anchor = OverlayScene::mapRect(item.rect, item.normalized, item.referenceSize, canvas.size()).center();
    } else {
        const QPointF raw = item.to.isNull() ? item.rect.topLeft() : item.to;
        anchor = OverlayScene::mapPoint(raw, item.normalized, item.referenceSize, canvas.size());
    }

    const QColor accent = resolveAccent(item, tokens);
    const QColor panel = resolvePanel(tokens);
    const QColor textColor = resolveText(tokens);
    const double pulse = pulseWave(nowMs - item.createdMs, 1800.0);

    const QString text = item.label.isEmpty() ? u"Here"_s : item.label;
    const QFont font = badgeFont(13, true);
    const QFontMetricsF fm(font);
    const double maxTextWidth = std::clamp(canvas.width() * 0.28, 160.0, 340.0);
    const QRectF textBounds = fm.boundingRect(QRectF(0.0, 0.0, maxTextWidth, 280.0),
                                              Qt::AlignLeft | Qt::TextWordWrap, text);

    constexpr double kPadX = 14.0;
    constexpr double kPadY = 9.0;
    const double pillW = textBounds.width() + 2.0 * kPadX;
    const double pillH = textBounds.height() + 2.0 * kPadY;

    const QRectF safe = canvas.adjusted(10.0, 10.0, -10.0, -10.0);
    QRectF pill(anchor.x() + 18.0, anchor.y() - pillH - 18.0, pillW, pillH);
    if (pill.top() < safe.top()) pill.moveTop(anchor.y() + 18.0);
    if (pill.right() > safe.right()) pill.moveRight(anchor.x() - 18.0);
    pill = clampRectToCanvas(pill, safe);

    // Nearest point on pill edge to anchor for clean leader line.
    const QPointF edgePoint(std::clamp(anchor.x(), pill.left() + 8.0, pill.right() - 8.0),
                            std::clamp(anchor.y(), pill.top() + 8.0, pill.bottom() - 8.0));

    painter.save();
    // Leader line connecting pointer dot to tooltip pill.
    painter.setPen(QPen(withAlpha(accent, 0.80 * opacity), 1.8, Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(anchor, edgePoint);

    // Anchor pointer halo + core dot.
    painter.setPen(Qt::NoPen);
    painter.setBrush(withAlpha(accent, (0.28 + 0.16 * pulse) * opacity));
    painter.drawEllipse(anchor, 8.5 + 2.5 * pulse, 8.5 + 2.5 * pulse);
    painter.setBrush(withAlpha(accent, 0.98 * opacity));
    painter.drawEllipse(anchor, 4.5, 4.5);

    // Tooltip drop shadow.
    painter.setBrush(withAlpha(QColor(Qt::black), 0.42 * opacity));
    painter.drawRoundedRect(pill.translated(0.0, 2.5), 10.0, 10.0);

    // Dark pill tooltip with themed glowing border.
    painter.setBrush(withAlpha(panel, 0.94 * opacity));
    painter.setPen(QPen(withAlpha(accent, 0.28 * opacity), 4.0));
    painter.drawRoundedRect(pill, 10.0, 10.0);
    painter.setPen(QPen(withAlpha(accent, 0.90 * opacity), 1.6));
    painter.drawRoundedRect(pill, 10.0, 10.0);

    painter.setFont(font);
    painter.setPen(withAlpha(textColor, opacity));
    painter.drawText(pill.adjusted(kPadX, kPadY, -kPadX, -kPadY), Qt::AlignLeft | Qt::AlignVCenter | Qt::TextWordWrap,
                     text);
    painter.restore();
}

void drawPath(QPainter &painter, const QRectF &canvas, const OverlayItem &item, const ThemeTokens &tokens,
              double opacity) {
    if (item.points.isEmpty()) return;

    QList<QPointF> mapped;
    mapped.reserve(item.points.size());
    for (const QPointF &pt : item.points) {
        mapped.append(OverlayScene::mapPoint(pt, item.normalized, item.referenceSize, canvas.size()));
    }

    const QColor accent = resolveAccent(item, tokens);
    painter.save();

    if (mapped.size() == 1) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(withAlpha(accent, 0.28 * opacity));
        painter.drawEllipse(mapped.first(), 10.0, 10.0);
        painter.setBrush(withAlpha(accent, 0.95 * opacity));
        painter.drawEllipse(mapped.first(), 4.5, 4.5);
        painter.restore();
        if (!item.label.isEmpty()) {
            drawFloatingBadge(painter, canvas, mapped.first(), item.label, accent, tokens, opacity, true);
        }
        return;
    }

    QPainterPath path;
    path.moveTo(mapped.first());
    if (mapped.size() == 2) {
        path.lineTo(mapped.at(1));
    } else {
        for (qsizetype i = 1; i < mapped.size() - 1; ++i) {
            const QPointF mid = (mapped.at(i) + mapped.at(i + 1)) * 0.5;
            path.quadTo(mapped.at(i), mid);
        }
        path.lineTo(mapped.last());
    }

    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(withAlpha(accent, 0.18 * opacity), 9.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawPath(path);
    painter.setPen(QPen(withAlpha(accent, 0.34 * opacity), 5.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawPath(path);
    painter.setPen(QPen(withAlpha(accent, 0.96 * opacity), 2.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawPath(path);

    // Subtle start/end nodes.
    painter.setPen(Qt::NoPen);
    painter.setBrush(withAlpha(accent, 0.85 * opacity));
    painter.drawEllipse(mapped.first(), 3.8, 3.8);
    painter.drawEllipse(mapped.last(), 3.8, 3.8);
    painter.restore();

    if (!item.label.isEmpty()) {
        drawFloatingBadge(painter, canvas, mapped.first(), item.label, accent, tokens, opacity, true);
    }
}

void drawClickRipple(QPainter &painter, const QRectF &canvas, const OverlayItem &item, const ThemeTokens &tokens,
                     qint64 nowMs, double opacity) {
    const QPointF center = OverlayScene::mapPoint(item.to, item.normalized, item.referenceSize, canvas.size());
    const QColor accent = resolveAccent(item, tokens);
    const double duration = double(std::max(1, item.ttlMs > 0 ? item.ttlMs : OverlayScene::kClickRippleTtlMs));
    const double t = std::clamp(double(nowMs - item.createdMs) / duration, 0.0, 1.0);
    const double eased = 1.0 - (1.0 - t) * (1.0 - t);

    painter.save();
    // Primary expanding ring.
    const double r1 = 8.0 + 38.0 * eased;
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(withAlpha(accent, 0.25 * opacity), 6.0));
    painter.drawEllipse(center, r1, r1);
    painter.setPen(QPen(withAlpha(accent, 0.92 * opacity), std::max(1.2, 2.6 * (1.0 - 0.45 * t))));
    painter.drawEllipse(center, r1, r1);

    // Concentric secondary ring trailing behind.
    if (t > 0.14) {
        const double t2 = std::clamp((t - 0.14) / 0.86, 0.0, 1.0);
        const double eased2 = 1.0 - (1.0 - t2) * (1.0 - t2);
        const double r2 = 5.0 + 26.0 * eased2;
        painter.setPen(QPen(withAlpha(accent, 0.65 * (1.0 - t2)), 1.8));
        painter.drawEllipse(center, r2, r2);
    }

    // Crisp initial tap flash dot.
    if (t < 0.45) {
        const double dotFade = 1.0 - (t / 0.45);
        painter.setPen(Qt::NoPen);
        painter.setBrush(withAlpha(accent, 0.78 * dotFade));
        const double dotR = 5.5 * (1.0 - 0.4 * t);
        painter.drawEllipse(center, dotR, dotR);
    }
    painter.restore();
}

void drawDragTrail(QPainter &painter, const QRectF &canvas, const OverlayItem &item, const ThemeTokens &tokens,
                   qint64 nowMs, double opacity) {
    const QPointF from = OverlayScene::mapPoint(item.from, item.normalized, item.referenceSize, canvas.size());
    const QPointF to = OverlayScene::mapPoint(item.to, item.normalized, item.referenceSize, canvas.size());
    const QColor accent = resolveAccent(item, tokens);
    const double duration = double(std::max(1, item.ttlMs > 0 ? item.ttlMs : OverlayScene::kDragTrailTtlMs));
    const double t = std::clamp(double(nowMs - item.createdMs) / duration, 0.0, 1.0);

    painter.save();
    QLinearGradient grad(from, to);
    grad.setColorAt(0.0, withAlpha(accent, 0.22 * opacity));
    grad.setColorAt(1.0, withAlpha(accent, 0.96 * opacity));

    // Soft glow under the motion trail.
    QPen glowPen(QBrush(grad), 7.0, Qt::SolidLine, Qt::RoundCap);
    painter.setPen(glowPen);
    painter.drawLine(from, to);

    // Dashed directional trail.
    QPen dashPen(QBrush(grad), 3.0, Qt::CustomDashLine, Qt::RoundCap);
    dashPen.setDashPattern({6.0, 4.0});
    dashPen.setDashOffset(-t * 18.0);
    painter.setPen(dashPen);
    painter.drawLine(from, to);

    // Start anchor dot.
    painter.setPen(Qt::NoPen);
    painter.setBrush(withAlpha(accent, 0.55 * opacity));
    painter.drawEllipse(from, 4.0, 4.0);

    // End target dot + expanding settling ring.
    painter.setBrush(withAlpha(accent, 0.92 * opacity));
    painter.drawEllipse(to, 4.5, 4.5);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(withAlpha(accent, 0.85 * opacity), 2.0));
    painter.drawEllipse(to, 7.0 + 12.0 * t, 7.0 + 12.0 * t);
    painter.restore();
}

void drawAiCursor(QPainter &painter, const QRectF &canvas, const OverlayItem &item, const ThemeTokens &tokens,
                  qint64 nowMs, double opacity) {
    const QPointF tip = OverlayScene::cursorPosition(item, canvas.size(), nowMs);
    const QColor accent = resolveAccent(item, tokens);
    const QColor panel = resolvePanel(tokens);
    const QColor text = resolveText(tokens);

    // Classic sharp pointer arrow anchored at `tip`.
    QPolygonF arrow;
    arrow << tip
          << (tip + QPointF(0.0, 22.0))
          << (tip + QPointF(5.5, 16.5))
          << (tip + QPointF(10.5, 25.0))
          << (tip + QPointF(13.8, 23.2))
          << (tip + QPointF(8.8, 15.0))
          << (tip + QPointF(16.0, 14.5));

    painter.save();
    // Soft glowing halo around tip.
    painter.setPen(Qt::NoPen);
    painter.setBrush(withAlpha(accent, 0.24 * opacity));
    painter.drawEllipse(tip, 11.0, 11.0);

    // Drop shadow + vibrant filled pointer with crisp bright outline.
    painter.setBrush(withAlpha(QColor(Qt::black), 0.48 * opacity));
    painter.drawPolygon(arrow.translated(1.5, 2.0));

    painter.setBrush(withAlpha(accent, 0.96 * opacity));
    painter.setPen(QPen(withAlpha(text, 0.95 * opacity), 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawPolygon(arrow);

    // Compact "NEXA" / "NEXA · <action>" floating tag beside the cursor tail.
    const QString tag = item.label.trimmed().isEmpty() ? u"NEXA"_s : u"NEXA · %1"_s.arg(item.label.trimmed());
    const QFont font = badgeFont(10, true);
    const QFontMetricsF fm(font);
    const QRectF textRect = fm.boundingRect(tag);
    const double padX = 8.0;
    const double pillH = std::max(20.0, textRect.height() + 6.0);
    const double pillW = textRect.width() + 2.0 * padX;
    QRectF pill(tip.x() + 18.0, tip.y() + 16.0, pillW, pillH);
    pill = clampRectToCanvas(pill, canvas.adjusted(6.0, 6.0, -6.0, -6.0));

    painter.setBrush(withAlpha(panel, 0.92 * opacity));
    painter.setPen(QPen(withAlpha(accent, 0.85 * opacity), 1.3));
    painter.drawRoundedRect(pill, pillH * 0.5, pillH * 0.5);
    painter.setFont(font);
    painter.setPen(withAlpha(text, 0.96 * opacity));
    painter.drawText(pill, Qt::AlignCenter, tag);
    painter.restore();
}

} // namespace

void OverlayPainter::paint(QPainter &painter, const QSizeF &canvasSize, const OverlayScene &scene,
                           const ThemeTokens &tokens, qint64 nowMs) {
    if (canvasSize.width() <= 0.0 || canvasSize.height() <= 0.0) return;

    const QRectF canvas(0.0, 0.0, canvasSize.width(), canvasSize.height());
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);

    if (scene.watchBorderActive()) {
        drawWatchBorder(painter, canvas, scene, tokens, nowMs);
    }

    for (const OverlayItem &item : scene.items()) {
        const double opacity = OverlayScene::fadeOpacity(item, nowMs);
        if (opacity <= 0.001) continue;

        switch (item.kind) {
        case OverlayKind::Box:
            drawBox(painter, canvas, item, tokens, nowMs, opacity);
            break;
        case OverlayKind::Circle:
            drawCircle(painter, canvas, item, tokens, nowMs, opacity);
            break;
        case OverlayKind::Arrow:
            drawArrow(painter, canvas, item, tokens, nowMs, opacity);
            break;
        case OverlayKind::Callout:
            drawCallout(painter, canvas, item, tokens, nowMs, opacity);
            break;
        case OverlayKind::Path:
            drawPath(painter, canvas, item, tokens, opacity);
            break;
        case OverlayKind::ClickRipple:
            drawClickRipple(painter, canvas, item, tokens, nowMs, opacity);
            break;
        case OverlayKind::DragTrail:
            drawDragTrail(painter, canvas, item, tokens, nowMs, opacity);
            break;
        case OverlayKind::AiCursor:
            drawAiCursor(painter, canvas, item, tokens, nowMs, opacity);
            break;
        }
    }

    painter.restore();
}

} // namespace nexa
