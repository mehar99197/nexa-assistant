#include "MessageDelegate.h"

#include <QAbstractItemView>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QHashFunctions>
#include <QPainter>

#include <algorithm>

namespace nexa {

namespace {

// ChatPage::Kind, by value: User, FromPc, Nexa, Step, StepFailed, Heard, Error.
constexpr int kUser = 0;
constexpr int kFromPc = 1;
constexpr int kNexa = 2;
constexpr int kStep = 3;
constexpr int kStepFailed = 4;
constexpr int kHeard = 5;
constexpr int kError = 6;

constexpr int kMargin = 12;             // inset from the list's edges
constexpr int kPadX = 13;               // inside a bubble
constexpr int kPadY = 10;
constexpr int kGap = 4;                 // above and below a line
constexpr double kUserShare = 0.85;     // user bubble takes at most 85% width
constexpr double kNexaShare = 0.92;     // Nexa reply card takes at most 92% width

bool hasBubble(int kind) {
    return kind == kUser || kind == kFromPc;
}

bool isErrorKind(int kind) {
    return kind == kStepFailed || kind == kError;
}

bool isSmall(int kind) {
    return kind == kStep || kind == kStepFailed || kind == kHeard;
}

QColor mixTint(const QColor &a, const QColor &b, double t) {
    t = std::clamp(t, 0.0, 1.0);
    return QColor::fromRgbF(float(a.redF() + (b.redF() - a.redF()) * t),
                            float(a.greenF() + (b.greenF() - a.greenF()) * t),
                            float(a.blueF() + (b.blueF() - a.blueF()) * t),
                            1.0f);
}

QColor withAlpha(QColor c, double a) {
    c.setAlphaF(float(std::clamp(a, 0.0, 1.0)));
    return c;
}

} // namespace

MessageDelegate::MessageDelegate(QAbstractItemView *view)
    : QStyledItemDelegate(view), view_(view), tokens_(NexaTheme::tokens(ThemeScheme::Dark)) {}

void MessageDelegate::setTokens(const ThemeTokens &tokens) {
    tokens_ = tokens;
    if (view_) view_->viewport()->update();
}

void MessageDelegate::setDesign(BubbleStyle bubbles, int radius, FontFace face) {
    bubbles_ = bubbles;
    radius_ = std::clamp(radius, 0, 22);
    face_ = face;
    shapeCache_.clear();
    if (view_) {
        view_->doItemsLayout();
        view_->viewport()->update();
    }
}

MessageDelegate::Shape MessageDelegate::shape(const QStyleOptionViewItem &option, const QModelIndex &index) const {
    const int kind = index.data(KindRole).toInt();
    const QString text = index.data(Qt::DisplayRole).toString();
    // sizeHint() may be asked without a rectangle: the list's own width is the one that counts.
    const int width = option.rect.width() > 0 ? option.rect.width() : (view_ ? view_->viewport()->width() : 320);

    const QString fontKey = option.font.key();
    if (fontKey != cachedFontKey_) {
        cachedFontKey_ = fontKey;
        shapeCache_.clear();
    }
    const quint64 cacheKey = (quint64(uint(width) & 0xFFFFu) << 48)
                           ^ (quint64(uint(kind) & 0xFFu) << 40)
                           ^ (quint64(qHash(text)) & 0xFFFFFFFFFFull);
    if (const auto it = shapeCache_.constFind(cacheKey); it != shapeCache_.constEnd()) {
        Shape cached = it.value();
        if (!cached.bubble.isEmpty()) cached.bubble.translate(option.rect.topLeft());
        cached.text.translate(option.rect.topLeft());
        return cached;
    }

    const int usable = std::max(40, width - 2 * kMargin);
    constexpr int left = kMargin;
    constexpr int top = kGap;

    Shape rel;
    rel.font = option.font;
    if (isSmall(kind)) {
        rel.font = NexaTheme::scaled(option.font, 0.86, QFontDatabase::systemFont(QFontDatabase::FixedFont).family());
    } else if (face_ != FontFace::Sans) {
        rel.font.setFamily(NexaDesigns::fontFamily(face_));
    }
    const QFontMetrics metrics(rel.font);
    const bool userMsg = hasBubble(kind);
    const bool isNexa = kind == kNexa;
    if (bubbles_ == BubbleStyle::Cards && (userMsg || isNexa)) {
        const int maxText = std::max(20, usable - 2 * kPadX);
        const QRect wrapped = metrics.boundingRect(QRect(0, 0, maxText, 100000), Qt::TextWordWrap, text);
        const int boxHeight = wrapped.height() + 2 * kPadY;
        rel.bubble = QRect(left, top, usable, boxHeight);
        rel.text = rel.bubble.adjusted(kPadX, kPadY, -kPadX, -kPadY);
        rel.height = boxHeight + 2 * kGap;
    } else if (bubbles_ == BubbleStyle::Lines && (userMsg || isNexa)) {
        if (userMsg) {
            const int maxText = std::max(20, int(usable * kUserShare) - kPadX);
            const QRect wrapped = metrics.boundingRect(QRect(0, 0, maxText, 100000), Qt::TextWordWrap, text);
            const int textWidth = std::max(20, wrapped.width());
            rel.text = QRect(left + usable - kPadX - textWidth, top + 2, textWidth, wrapped.height());
            rel.height = wrapped.height() + 4 + 2 * kGap;
        } else {
            const QRect wrapped = metrics.boundingRect(QRect(0, 0, usable, 100000), Qt::TextWordWrap, text);
            rel.text = QRect(left, top, usable, wrapped.height());
            rel.height = wrapped.height() + 2 * kGap;
        }
    } else if (userMsg) {
        const int maxText = std::max(20, int(usable * kUserShare) - 2 * kPadX);
        const QRect wrapped = metrics.boundingRect(QRect(0, 0, maxText, 100000), Qt::TextWordWrap, text);
        const int boxWidth = std::min(usable, std::max(44, wrapped.width() + 2 * kPadX));
        const int boxHeight = wrapped.height() + 2 * kPadY;
        rel.bubble = QRect(left + usable - boxWidth, top, boxWidth, boxHeight);
        rel.text = rel.bubble.adjusted(kPadX, kPadY, -kPadX, -kPadY);
        rel.height = boxHeight + 2 * kGap;
    } else if (isNexa) {
        const int maxText = std::max(20, int(usable * kNexaShare) - 2 * kPadX);
        const QRect wrapped = metrics.boundingRect(QRect(0, 0, maxText, 100000), Qt::TextWordWrap, text);
        const int boxWidth = std::min(usable, std::max(56, wrapped.width() + 2 * kPadX));
        const int boxHeight = wrapped.height() + 2 * kPadY;
        rel.bubble = QRect(left, top, boxWidth, boxHeight);
        rel.text = rel.bubble.adjusted(kPadX, kPadY, -kPadX, -kPadY);
        rel.height = boxHeight + 2 * kGap;
    } else if (isErrorKind(kind)) {
        constexpr int kErrPadX = 11;
        constexpr int kErrPadY = 7;
        const int maxText = std::max(20, usable - 2 * kErrPadX);
        const QRect wrapped = metrics.boundingRect(QRect(0, 0, maxText, 100000), Qt::TextWordWrap, text);
        const int boxHeight = wrapped.height() + 2 * kErrPadY;
        rel.bubble = QRect(left, top, usable, boxHeight);
        rel.text = rel.bubble.adjusted(kErrPadX, kErrPadY, -kErrPadX, -kErrPadY);
        rel.height = boxHeight + 2 * kGap;
    } else {
        const QRect wrapped = metrics.boundingRect(QRect(0, 0, std::max(20, usable - 8), 100000), Qt::TextWordWrap, text);
        rel.text = QRect(left + 4, top, std::max(20, usable - 8), wrapped.height());
        rel.height = wrapped.height() + 2 * kGap;
    }

    if (shapeCache_.size() > 512) shapeCache_.clear();
    shapeCache_.insert(cacheKey, rel);

    Shape out = rel;
    if (!out.bubble.isEmpty()) out.bubble.translate(option.rect.topLeft());
    out.text.translate(option.rect.topLeft());
    return out;
}

void MessageDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const {
    const int kind = index.data(KindRole).toInt();
    const Shape s = shape(option, index);
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    if (!s.bubble.isEmpty()) {
        if (isErrorKind(kind)) {
            painter->setPen(QPen(withAlpha(tokens_.error, 0.42), 1));
            painter->setBrush(withAlpha(tokens_.error, 0.12));
            painter->drawRoundedRect(s.bubble, std::min(radius_, 10), std::min(radius_, 10));
        } else if (kind == kUser) {
            painter->setPen(QPen(mixTint(tokens_.line, tokens_.idle, 0.45), 1));
            painter->setBrush(mixTint(tokens_.panelRaised, tokens_.idle, 0.16));
            painter->drawRoundedRect(s.bubble, radius_, radius_);
        } else if (kind == kFromPc) {
            painter->setPen(QPen(tokens_.line, 1));
            painter->setBrush(tokens_.panelRaised);
            painter->drawRoundedRect(s.bubble, radius_, radius_);
        } else {
            painter->setPen(QPen(tokens_.line, 1));
            painter->setBrush(tokens_.panel);
            painter->drawRoundedRect(s.bubble, radius_, radius_);
        }
    } else if (bubbles_ == BubbleStyle::Lines && hasBubble(kind)) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(kind == kUser ? tokens_.idle : tokens_.line);
        painter->drawRoundedRect(QRect(s.text.right() + 7, s.text.top(), 3, s.text.height()), 1.5, 1.5);
    }
    QColor colour = tokens_.text;
    if (kind == kStep || kind == kHeard) colour = tokens_.muted;
    if (isErrorKind(kind)) colour = tokens_.error;
    painter->setFont(s.font);
    painter->setPen(colour);
    painter->drawText(s.text, Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop, index.data(Qt::DisplayRole).toString());
    painter->restore();
}

QSize MessageDelegate::sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const {
    const Shape s = shape(option, index);
    const int width = option.rect.width() > 0 ? option.rect.width() : (view_ ? view_->viewport()->width() : 320);
    return {width, s.height};
}

} // namespace nexa
