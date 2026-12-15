#include "ui/NexaCoreWidget.h"

#include <QEnterEvent>
#include <QFileInfo>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>

#include <algorithm>
#include <cmath>
#include <vector>

namespace nexa {

namespace {

// The dark palette's values, so the core looks right before (or without) a stylesheet.
constexpr const char *kDefaultColors[kCoreModeCount] = {"#46B7B0", "#6FD38A", "#5BE3D6", "#9DB4FF", "#B39DFF",
                                                        "#F0B24B", "#7BE8C0", "#E6FFFB", "#FF7A66"};

QColor mixColor(const QColor &a, const QColor &b, double t) {
    t = std::clamp(t, 0.0, 1.0);
    return QColor::fromRgbF(a.redF() + (b.redF() - a.redF()) * t, a.greenF() + (b.greenF() - a.greenF()) * t,
                            a.blueF() + (b.blueF() - a.blueF()) * t);
}

} // namespace

NexaCoreWidget::NexaCoreWidget(QWidget *parent)
    : QWidget(parent),
      panel_(QStringLiteral("#151A21")),
      line_(QStringLiteral("#2A323D")),
      muted_(QStringLiteral("#98A4B3")),
      text_(QStringLiteral("#E7ECF2")),
      ground_(QStringLiteral("#0D1014")) {
    for (int i = 0; i < kCoreModeCount; ++i) colors_[i] = QColor(QLatin1StringView(kDefaultColors[i]));
    setAttribute(Qt::WA_TranslucentBackground);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    clock_.start();
    connect(&timer_, &QTimer::timeout, this, &NexaCoreWidget::tick);
    if (qGuiApp) {
        connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState) {
            restartTimer();
        });
    }
    restartTimer();
}

NexaCoreWidget::~NexaCoreWidget() = default;

void NexaCoreWidget::setMode(CoreMode mode) {
    pending_.reset();
    if (mode == mode_) return;
    // The fast-path snap lasts a few milliseconds in reality; it stays on screen for its ping,
    // unless something the user must see at once takes over.
    const bool holding = mode_ == CoreMode::FastPath && clock_.elapsed() - modeStartMs_ < kFastPathHoldMs;
    const bool urgent = mode == CoreMode::Listening || mode == CoreMode::Offline || mode == CoreMode::Speaking;
    if (holding && !urgent) {
        pending_ = mode;
        return;
    }
    applyMode(mode);
}

void NexaCoreWidget::applyMode(CoreMode mode) {
    previous_ = mode_;
    mode_ = mode;
    modeStartMs_ = clock_.elapsed();
    fadeStartMs_ = modeStartMs_;
    restartTimer();
    update();
    emit modeChanged(mode);
}

void NexaCoreWidget::setLevel(double level) {
    level_ = std::clamp(level, 0.0, 1.0);
}

void NexaCoreWidget::setStyle(CoreStyle style) {
    if (style_ == style) return;
    style_ = style;
    restartTimer();
    update();
}

void NexaCoreWidget::setCoreStyleIndex(int index) {
    if (index >= 0 && index < kCoreStyleCount) setStyle(static_cast<CoreStyle>(index));
}

void NexaCoreWidget::setShape(CoreShape shape) {
    if (shape_ == shape) return;
    shape_ = shape;
    update();
}

void NexaCoreWidget::setCoreShapeIndex(int index) {
    if (index >= 0 && index < kCoreShapeCount) setShape(static_cast<CoreShape>(index));
}

void NexaCoreWidget::setAvatarLook(AvatarLook look) {
    if (avatar_ == look) return;
    avatar_ = look;
    restartTimer();
    update();
}

void NexaCoreWidget::setAvatarShape(AvatarShape shape) {
    if (avatarShape_ == shape) return;
    avatarShape_ = shape;
    if (avatarShape_ == AvatarShape::Bust && reliefCloud_.empty() && !customAvatarPixmap_.isNull()) {
        reliefCloud_ = AvatarMesh::buildReliefCloud(customAvatarPixmap_.toImage(), 34);
    }
    update();
}

void NexaCoreWidget::setCustomAvatarPath(const QString &path) {
    const QString trimmed = path.trimmed();
    const bool alreadyLoaded = !trimmed.isEmpty() && (!customAvatarPixmap_.isNull() || !customMesh_.isEmpty());
    if (customAvatarPath_ == trimmed && alreadyLoaded) return;
    customAvatarPath_ = trimmed;
    customAvatarPixmap_ = QPixmap{};
    customMesh_ = AvatarMesh{};
    customLoadError_.clear();
    reliefCloud_.clear();
    if (!customAvatarPath_.isEmpty()) {
        if (AvatarMesh::isSupportedModelExtension(customAvatarPath_)) {
            customMesh_ = AvatarMesh::loadFromFile(customAvatarPath_, &customLoadError_);
        } else {
            QPixmap loaded(customAvatarPath_);
            if (!loaded.isNull()) {
#ifdef Q_OS_ANDROID
                constexpr int kMaxDim = 512;
#else
                constexpr int kMaxDim = 1024;
#endif
                if (loaded.width() > kMaxDim || loaded.height() > kMaxDim) {
                    loaded = loaded.scaled(kMaxDim, kMaxDim, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                }
                customAvatarPixmap_ = std::move(loaded);
                if (avatarShape_ == AvatarShape::Bust) {
                    reliefCloud_ = AvatarMesh::buildReliefCloud(customAvatarPixmap_.toImage(), 34);
                }
            } else {
                customLoadError_ = tr("Could not decode image file.");
            }
        }
    }
    update();
}

void NexaCoreWidget::setCustomAvatarPixmap(const QPixmap &pixmap) {
    customAvatarPath_.clear();
    customMesh_ = AvatarMesh{};
    customLoadError_.clear();
    reliefCloud_.clear();
    if (!pixmap.isNull()) {
#ifdef Q_OS_ANDROID
        constexpr int kMaxDim = 512;
#else
        constexpr int kMaxDim = 1024;
#endif
        customAvatarPixmap_ = (pixmap.width() > kMaxDim || pixmap.height() > kMaxDim)
                                  ? pixmap.scaled(kMaxDim, kMaxDim, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                                  : pixmap;
        if (avatarShape_ == AvatarShape::Bust) {
            reliefCloud_ = AvatarMesh::buildReliefCloud(customAvatarPixmap_.toImage(), 28);
        }
    } else {
        customAvatarPixmap_ = QPixmap{};
    }
    update();
}

QString NexaCoreWidget::customAvatarSummary() const {
    if (customAvatarPath_.isEmpty()) return {};
    const QString base = QFileInfo(customAvatarPath_).fileName();
    if (!customMesh_.isEmpty()) {
        return tr("%1 · 3D %2 (%3 tris)").arg(base, customMesh_.format).arg(customMesh_.sourceTriangleCount);
    }
    if (!customLoadError_.isEmpty()) {
        return tr("%1 · %2").arg(base, customLoadError_);
    }
    const QString shapeName = avatarShape_ == AvatarShape::Full  ? tr("Full Body")
                            : avatarShape_ == AvatarShape::Coin  ? tr("3D Coin")
                            : avatarShape_ == AvatarShape::Bust  ? tr("3D Point Bust")
                            : avatarShape_ == AvatarShape::Prism ? tr("3D Hex Shield")
                                                                 : tr("3D Orb");
    return tr("%1 · %2").arg(base, shapeName);
}

void NexaCoreWidget::setInteractive3d(bool enabled) {
    interactive3d_ = enabled;
    setCursor(enabled ? Qt::OpenHandCursor : Qt::ArrowCursor);
}

void NexaCoreWidget::resetViewAngle() {
    userYaw_ = 0.0;
    userPitch_ = 0.0;
    update();
}

void NexaCoreWidget::setLitNodes(CoreNodes nodes) {
    if (lit_ == nodes) return;
    lit_ = nodes;
    update();
}

void NexaCoreWidget::setShowNodes(bool show) {
    nodes_ = show;
    update();
}

void NexaCoreWidget::setShowLabels(bool show) {
    labels_ = show;
    update();
}

void NexaCoreWidget::setDiameter(int pixels) {
    diameter_ = pixels;
    if (pixels > 0) {
        setFixedSize(pixels, pixels);
    } else {
        setMinimumSize(0, 0);
        setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
    }
    updateGeometry();
}

void NexaCoreWidget::setAnimated(bool animated) {
    animated_ = animated;
    restartTimer();
}

QColor NexaCoreWidget::colorFor(CoreMode mode) const {
    return colors_[static_cast<int>(mode)];
}

void NexaCoreWidget::setColor(int index, const QColor &colour) {
    colors_[index] = colour;
    update();
}

QSize NexaCoreWidget::sizeHint() const {
    return diameter_ > 0 ? QSize(diameter_, diameter_) : QSize(96, 96);
}

QSize NexaCoreWidget::minimumSizeHint() const {
    return diameter_ > 0 ? QSize(diameter_, diameter_) : QSize(24, 24);
}

void NexaCoreWidget::restartTimer() {
    if (!animated_ || !isVisible()) {
        timer_.stop();
        return;
    }
    const bool isOffscreen = qGuiApp && QGuiApplication::platformName() == QLatin1StringView("offscreen");
    const bool appInactive = qGuiApp && !isOffscreen && qGuiApp->applicationState() != Qt::ApplicationActive;
    const bool minimized = window() && window()->isMinimized();
    if (minimized) {
        timer_.stop();
        return;
    }
#ifdef Q_OS_ANDROID
    // Stop raster repainting whenever the Android activity leaves the foreground to save CPU & avoid ANRs.
    if (appInactive) {
        timer_.stop();
        return;
    }
#endif
    const bool fading = fadeStartMs_ >= 0;
    const bool resting = !fading && (mode_ == CoreMode::Idle || mode_ == CoreMode::Offline || mode_ == CoreMode::WakeWord);
    if (resting) {
#ifdef Q_OS_ANDROID
        timer_.stop();
        return;
#else
        if (avatar_ == AvatarLook::Core || appInactive || (!hovered_ && !orbitDragging_)) {
            timer_.stop();
            return;
        }
        // 15 Hz hover/drag preview for 3D character avatars; 0% CPU at rest.
        timer_.start(66);
        return;
#endif
    }
    int hz = fading ? 40 : coreStyleFrameRate(style_, mode_);
#ifdef Q_OS_ANDROID
    hz = std::min(hz, 20);
#else
    if (avatar_ != AvatarLook::Core) hz = std::min(hz, 24);
#endif
    timer_.start(std::max(16, 1000 / std::max(1, hz)));
}

void NexaCoreWidget::tick() {
    const qint64 now = clock_.elapsed();
    if (pending_ && now - modeStartMs_ >= kFastPathHoldMs) {
        const CoreMode next = *pending_;
        pending_.reset();
        applyMode(next);
    }
    if (fadeStartMs_ >= 0 && now - fadeStartMs_ > kCrossFadeMs) {
        fadeStartMs_ = -1;
        restartTimer();
    }
    // A minimised window still counts as visible; painting it would only cost cores.
    if (window() && window()->isMinimized()) return;
    update();
}

void NexaCoreWidget::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    restartTimer();
}

void NexaCoreWidget::hideEvent(QHideEvent *event) {
    QWidget::hideEvent(event);
    timer_.stop();
}

void NexaCoreWidget::enterEvent(QEnterEvent *event) {
    QWidget::enterEvent(event);
    if (!hovered_) {
        hovered_ = true;
        restartTimer();
    }
}

void NexaCoreWidget::leaveEvent(QEvent *event) {
    QWidget::leaveEvent(event);
    if (hovered_) {
        hovered_ = false;
        restartTimer();
        update(); // render crisp full-DPR resting frame
    }
}

void NexaCoreWidget::mousePressEvent(QMouseEvent *event) {
    if (interactive3d_ && avatar_ != AvatarLook::Core && event->button() == Qt::LeftButton) {
        orbitDragging_ = true;
        lastDragPos_ = event->pos();
        setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void NexaCoreWidget::mouseMoveEvent(QMouseEvent *event) {
    if (orbitDragging_) {
        const QPoint delta = event->pos() - lastDragPos_;
        lastDragPos_ = event->pos();
        userYaw_ += delta.x() * 0.014;
        userPitch_ = std::clamp(userPitch_ + delta.y() * 0.011, -0.78, 0.78);
        update();
        event->accept();
        return;
    }
    QWidget::mouseMoveEvent(event);
}

void NexaCoreWidget::mouseReleaseEvent(QMouseEvent *event) {
    if (orbitDragging_ && event->button() == Qt::LeftButton) {
        orbitDragging_ = false;
        setCursor(interactive3d_ ? Qt::OpenHandCursor : Qt::ArrowCursor);
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void NexaCoreWidget::mouseDoubleClickEvent(QMouseEvent *event) {
    if (interactive3d_ && avatar_ != AvatarLook::Core && event->button() == Qt::LeftButton) {
        resetViewAngle();
        event->accept();
        return;
    }
    QWidget::mouseDoubleClickEvent(event);
}

CoreNodes NexaCoreWidget::litFor(CoreMode mode) const {
    switch (mode) {
    case CoreMode::Listening:
    case CoreMode::Speaking:
    case CoreMode::Transcribing:
    case CoreMode::WakeWord:
        return VoiceNode;
    case CoreMode::Acting:
    case CoreMode::FastPath:
        return lit_ != NoNode ? lit_ : (PcNode | ToolsNode);
    default:
        return NoNode;
    }
}

void NexaCoreWidget::paintFrame(QPainter &painter, const QRectF &rect) const {
    // Not animated: one still frame of the state at rest, the same every time (the phone's brand
    // mark, snapshots, tests). Otherwise this moment of the motion.
    const double t = animated_ ? seconds() : 0.0;
    const double sinceMode = animated_ ? (clock_.elapsed() - modeStartMs_) / 1000.0 : 10.0;
    double blend = 1.0;
    if (animated_ && fadeStartMs_ >= 0) blend = easeCross(double(clock_.elapsed() - fadeStartMs_) / kCrossFadeMs);

    std::vector<CoreLayer> layers;
    const CoreFrame current = coreFrame(mode_, shownLevel_, t, sinceMode, style_);
    layers.push_back({mode_, current, colorFor(mode_), blend});
    double coreScale = current.coreScale;
    QColor accent = colorFor(mode_);
    CoreNodes lit = litFor(mode_);
    if (blend < 1.0) {
        const CoreFrame old = coreFrame(previous_, shownLevel_, t, sinceMode + kCrossFadeMs / 1000.0, style_);
        layers.push_back({previous_, old, colorFor(previous_), 1.0 - blend});
        coreScale = old.coreScale + (current.coreScale - old.coreScale) * blend;
        accent = mixColor(colorFor(previous_), colorFor(mode_), blend);
        if (blend < 0.5) lit |= litFor(previous_);
    }
    accent = NexaCorePainter::shiftedHue(accent, current.hueShift);

    CorePaint paint;
    paint.accent = accent;
    paint.wake = wakeColor();
    paint.panel = panel_;
    paint.line = line_;
    paint.muted = muted_;
    paint.text = text_;
    paint.ground = ground_;
    paint.glyph = ground_;
    // A lit node takes the colour of what lights it: the state while it is about the voice, the
    // action colour while tools run.
    switch (mode_) {
    case CoreMode::Listening:
    case CoreMode::Speaking:
    case CoreMode::Transcribing:
    case CoreMode::WakeWord:
        paint.act = accent;
        break;
    default:
        paint.act = actColor();
        break;
    }
    if (avatar_ != AvatarLook::Core) {
        const bool active = mode_ != CoreMode::Idle && mode_ != CoreMode::Offline;
        if (timer_.isActive() && devicePixelRatioF() > 1.25 && rect.width() >= 64.0 && rect.height() >= 64.0) {
            const QSize logicalSz(std::max(1, int(std::ceil(rect.width()))),
                                  std::max(1, int(std::ceil(rect.height()))));
            if (animBuffer_.size() != logicalSz || animBuffer_.format() != QImage::Format_ARGB32_Premultiplied) {
                animBuffer_ = QImage(logicalSz, QImage::Format_ARGB32_Premultiplied);
            }
            animBuffer_.fill(Qt::transparent);
            QPainter bufPainter(&animBuffer_);
            NexaCorePainter::paintAvatar(bufPainter, QRectF(0.0, 0.0, rect.width(), rect.height()), avatar_,
                                         paint.accent, paint.act, shownLevel_, t, active, customAvatarPixmap_,
                                         avatarShape_, customMesh_.isEmpty() ? nullptr : &customMesh_,
                                         reliefCloud_.empty() ? nullptr : &reliefCloud_, userYaw_, userPitch_);
            bufPainter.end();
            painter.drawImage(rect, animBuffer_);
            return;
        }
        NexaCorePainter::paintAvatar(painter, rect, avatar_, paint.accent, paint.act, shownLevel_, t, active,
                                     customAvatarPixmap_, avatarShape_,
                                     customMesh_.isEmpty() ? nullptr : &customMesh_,
                                     reliefCloud_.empty() ? nullptr : &reliefCloud_, userYaw_, userPitch_);
        return;
    }
    QRectF coreRect = rect;
    if (rect.height() > rect.width() * 1.18 && rect.height() >= 260.0) {
        const double side = std::min(rect.width() * 0.90, rect.height() * 0.68);
        coreRect = QRectF(rect.center().x() - side * 0.5,
                          rect.top() + rect.height() * 0.41 - side * 0.5,
                          side, side);
    }
    NexaCorePainter::paint(painter, coreRect, paint,
                           CoreGeometry{nodes_, labels_, shape_, avatar_, avatarShape_, &customAvatarPixmap_,
                                        customMesh_.isEmpty() ? nullptr : &customMesh_,
                                        reliefCloud_.empty() ? nullptr : &reliefCloud_, userYaw_, userPitch_},
                           lit, coreScale, layers);
}

void NexaCoreWidget::paintEvent(QPaintEvent *) {
    shownLevel_ = animated_ ? shownLevel_ + (level_ - shownLevel_) * 0.35 : level_;
    QPainter painter(this);
    paintFrame(painter, QRectF(rect()).adjusted(1, 1, -1, -1));
}

QPixmap NexaCoreWidget::snapshot(CoreMode mode, int size, bool nodes, qreal devicePixelRatio) const {
    QPixmap pixmap(QSize(size, size) * devicePixelRatio);
    pixmap.setDevicePixelRatio(devicePixelRatio);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    CorePaint paint;
    paint.accent = colorFor(mode);
    paint.act = mode == CoreMode::Acting ? actColor() : paint.accent;
    paint.wake = wakeColor();
    paint.panel = panel_;
    paint.line = line_;
    paint.muted = muted_;
    paint.text = text_;
    paint.ground = ground_;
    paint.glyph = ground_;
    // At rest: well into the state, so one-shot motion (the fast-path ping) has passed.
    const CoreFrame frame = coreFrame(mode, 0.0, 0.0, 10.0, style_);
    const CoreLayer layer{mode, frame, paint.accent, 1.0};
    const std::array<CoreLayer, 1> layers{layer};
    const QRectF bounds = QRectF(0, 0, size, size).adjusted(0.5, 0.5, -0.5, -0.5);
    if (avatar_ != AvatarLook::Core) {
        const bool active = mode != CoreMode::Idle && mode != CoreMode::Offline;
        NexaCorePainter::paintAvatar(painter, bounds, avatar_, paint.accent, paint.act, 0.0, 0.0, active,
                                     customAvatarPixmap_, avatarShape_,
                                     customMesh_.isEmpty() ? nullptr : &customMesh_,
                                     reliefCloud_.empty() ? nullptr : &reliefCloud_, userYaw_, userPitch_);
        return pixmap;
    }
    NexaCorePainter::paint(painter, bounds, paint,
                           CoreGeometry{nodes, false, shape_, avatar_, avatarShape_, &customAvatarPixmap_,
                                        customMesh_.isEmpty() ? nullptr : &customMesh_,
                                        reliefCloud_.empty() ? nullptr : &reliefCloud_, userYaw_, userPitch_},
                           litFor(mode), 1.0, layers);
    return pixmap;
}

// ---------------------------------------------------------------------------------------------

NexaCoreButton::NexaCoreButton(QWidget *parent) : NexaCoreWidget(parent) {
    setShowNodes(false);
    setFocusPolicy(Qt::TabFocus);
    setCursor(Qt::PointingHandCursor);
}

void NexaCoreButton::mousePressEvent(QMouseEvent *event) {
    if (event->button() != Qt::LeftButton) {
        NexaCoreWidget::mousePressEvent(event);
        return;
    }
    held_ = true;
    emit pressed();
}

void NexaCoreButton::mouseReleaseEvent(QMouseEvent *event) {
    if (event->button() != Qt::LeftButton || !held_) {
        NexaCoreWidget::mouseReleaseEvent(event);
        return;
    }
    held_ = false;
    emit released();
}

void NexaCoreButton::keyPressEvent(QKeyEvent *event) {
    if (event->key() == Qt::Key_Space && !event->isAutoRepeat() && !held_) {
        held_ = true;
        emit pressed();
        return;
    }
    NexaCoreWidget::keyPressEvent(event);
}

void NexaCoreButton::keyReleaseEvent(QKeyEvent *event) {
    if (event->key() == Qt::Key_Space && !event->isAutoRepeat() && held_) {
        held_ = false;
        emit released();
        return;
    }
    NexaCoreWidget::keyReleaseEvent(event);
}

} // namespace nexa
