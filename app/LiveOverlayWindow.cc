#include "app/LiveOverlayWindow.h"

#include "ui/OverlayPainter.h"

#include <QColor>
#include <QGuiApplication>
#include <QPainter>
#include <QScreen>

#include <algorithm>
#include <utility>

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

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr int kFrameIntervalMs = 16; // ~60 fps

bool isWaylandDisplay() {
    return QGuiApplication::platformName().toLower().contains(u"wayland"_s);
}

bool isOffscreenDisplay() {
    const QString name = QGuiApplication::platformName().toLower();
    return name.contains(u"offscreen"_s) || name.contains(u"minimal"_s);
}

OverlayKind parseKind(const QString &kind) {
    const QString lower = kind.trimmed().toLower();
    if (lower == u"circle"_s) return OverlayKind::Circle;
    if (lower == u"arrow"_s) return OverlayKind::Arrow;
    if (lower == u"callout"_s) return OverlayKind::Callout;
    if (lower == u"path"_s) return OverlayKind::Path;
    return OverlayKind::Box;
}

} // namespace

LiveOverlayWindow::LiveOverlayWindow(QWidget *parent)
    : QWidget(parent),
      tokens_(NexaTheme::tokens(ThemeScheme::Dark)) {
    setWindowFlags(Qt::FramelessWindowHint
                   | Qt::WindowStaysOnTopHint
                   | Qt::Tool
                   | Qt::WindowTransparentForInput
                   | Qt::WindowDoesNotAcceptFocus);
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setAttribute(Qt::WA_ShowWithoutActivating, true);
    setFocusPolicy(Qt::NoFocus);

    clock_.start();
    timer_.setInterval(kFrameIntervalMs);
    connect(&timer_, &QTimer::timeout, this, &LiveOverlayWindow::tick);

    if (auto *guiApp = qobject_cast<QGuiApplication *>(QCoreApplication::instance())) {
        connect(guiApp, &QGuiApplication::primaryScreenChanged, this, [this](QScreen *primary) {
            if (followPrimary_) {
                attachScreenSignals(primary);
                syncToScreen();
            }
        });
        connect(guiApp, &QGuiApplication::screenRemoved, this, [this](QScreen *removed) {
            if (screen_ == removed) {
                followPrimary_ = true;
                attachScreenSignals(QGuiApplication::primaryScreen());
                syncToScreen();
            }
        });
    }

    attachScreenSignals(QGuiApplication::primaryScreen());
    syncToScreen();
}

void LiveOverlayWindow::setTheme(const ThemeTokens &tokens) {
    tokens_ = tokens;
    if (compositorActive_) pushCompositorScene();
    notifyRemoteScene(true);
    if (isVisible()) update();
}

void LiveOverlayWindow::setWatchBorder(bool active, const QString &badge) {
    scene_.setWatchBorder(active, badge);
    syncVisualState();
}

void LiveOverlayWindow::setTargetScreen(QScreen *screen) {
    followPrimary_ = (screen == nullptr);
    attachScreenSignals(screen ? screen : QGuiApplication::primaryScreen());
    syncToScreen();
}

QScreen *LiveOverlayWindow::targetScreen() const {
    return screen_ ? screen_.data() : QGuiApplication::primaryScreen();
}

void LiveOverlayWindow::clearAll() {
    scene_.clearAll();
    syncVisualState();
}

QString LiveOverlayWindow::sceneJson() const {
    if (!scene_.hasActiveVisuals()) return {};
    return scene_.toJsonString(QSizeF(overlayScreenSize()), tokens_, clock_.elapsed());
}

QImage LiveOverlayWindow::renderToImage(const QSize &size, qint64 nowMs) const {
    const QSize targetSize = !size.isEmpty() ? size : (!this->size().isEmpty() ? this->size() : QSize(1280, 720));
    QImage image(targetSize, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    qint64 effectiveNow = nowMs;
    if (effectiveNow < 0) {
        effectiveNow = clock_.elapsed();
        // Deterministic snapshots taken immediately after addAnnotation() settle past fade-in.
        for (const OverlayItem &item : scene_.items()) {
            const qint64 elapsed = effectiveNow - item.createdMs;
            if (elapsed >= 0 && elapsed < OverlayScene::kFadeInMs) {
                const qint64 settled = item.createdMs + OverlayScene::kFadeInMs;
                if (item.ttlMs <= 0 || settled < item.createdMs + item.ttlMs) {
                    effectiveNow = std::max(effectiveNow, settled);
                }
            }
        }
    }
    OverlayPainter::paint(painter, QSizeF(targetSize), scene_, tokens_, effectiveNow);
    return image;
}

void LiveOverlayWindow::addAnnotation(const OverlayAnnotationRequest &req) {
    OverlayItem item;
    item.id = req.id;
    item.kind = parseKind(req.kind);
    item.label = req.label;
    item.normalized = req.normalized;
    item.referenceSize = (req.referenceSize.isValid() && !req.referenceSize.isEmpty())
                             ? QSizeF(req.referenceSize)
                             : QSizeF(overlayScreenSize());
    item.createdMs = clock_.elapsed();
    item.ttlMs = req.ttlMs;

    if (!req.colorHex.isEmpty()) {
        const QColor parsed = QColor::fromString(req.colorHex);
        if (parsed.isValid()) item.color = parsed;
    }

    switch (item.kind) {
    case OverlayKind::Box:
        item.rect = QRectF(req.x, req.y, req.w, req.h);
        break;
    case OverlayKind::Circle:
        item.rect = QRectF(req.x, req.y, req.w, req.h);
        item.to = QPointF(req.w > 0.0 && req.h > 0.0 ? (req.x + req.w * 0.5) : req.x,
                          req.w > 0.0 && req.h > 0.0 ? (req.y + req.h * 0.5) : req.y);
        break;
    case OverlayKind::Arrow:
        item.from = QPointF(req.x, req.y);
        item.to = QPointF(req.toX, req.toY);
        break;
    case OverlayKind::Callout:
        item.rect = QRectF(req.x, req.y, req.w, req.h);
        item.to = QPointF(req.x, req.y);
        break;
    case OverlayKind::Path:
        item.points = req.points;
        break;
    case OverlayKind::ClickRipple:
    case OverlayKind::DragTrail:
    case OverlayKind::AiCursor:
        break;
    }

    scene_.upsert(std::move(item));
    syncVisualState();
}

void LiveOverlayWindow::removeAnnotation(const QString &id) {
    if (scene_.remove(id)) {
        syncVisualState();
    }
}

void LiveOverlayWindow::clearAnnotations() {
    scene_.clearAnnotations();
    syncVisualState();
}

void LiveOverlayWindow::showClickRipple(QPoint screenPos, QSize refSize) {
    const QSizeF effectiveRef = (refSize.isValid() && !refSize.isEmpty())
                                    ? QSizeF(refSize)
                                    : QSizeF(overlayScreenSize());
    scene_.addClickRipple(QPointF(screenPos), effectiveRef, clock_.elapsed());
    syncVisualState();
}

void LiveOverlayWindow::showDragTrail(QPoint from, QPoint to, QSize refSize) {
    const QSizeF effectiveRef = (refSize.isValid() && !refSize.isEmpty())
                                    ? QSizeF(refSize)
                                    : QSizeF(overlayScreenSize());
    scene_.addDragTrail(QPointF(from), QPointF(to), effectiveRef, clock_.elapsed());
    syncVisualState();
}

void LiveOverlayWindow::moveAiCursor(QPoint screenPos, QSize refSize, const QString &actionLabel) {
    const QSizeF effectiveRef = (refSize.isValid() && !refSize.isEmpty())
                                    ? QSizeF(refSize)
                                    : QSizeF(overlayScreenSize());
    scene_.setAiCursor(QPointF(screenPos), effectiveRef, clock_.elapsed(), actionLabel);
    syncVisualState();
}

void LiveOverlayWindow::showMultiCursor(int index, QPoint screenPos, QSize refSize, const QString &actionLabel) {
    static const QList<QColor> kPalette{
        QColor(0x38, 0xbd, 0xf8), // cyan
        QColor(0x34, 0xd3, 0x99), // emerald
        QColor(0xfb, 0xbf, 0x24), // amber
        QColor(0xa7, 0x8b, 0xfa), // violet
        QColor(0xfb, 0x71, 0x85), // coral
    };
    const QSizeF effectiveRef = (refSize.isValid() && !refSize.isEmpty())
                                    ? QSizeF(refSize)
                                    : QSizeF(overlayScreenSize());
    const int safeIdx = std::max(1, index);
    if (safeIdx == 1) scene_.hideAiCursor();
    const QColor col = kPalette.at((safeIdx - 1) % kPalette.size());
    const QString label = actionLabel.trimmed().isEmpty() ? u"#%1"_s.arg(safeIdx)
                                                          : u"#%1 %2"_s.arg(safeIdx).arg(actionLabel.trimmed());
    scene_.setAiCursor(QPointF(screenPos), effectiveRef, clock_.elapsed(), label, col,
                       u"nexa-ai-cursor-%1"_s.arg(safeIdx));
    syncVisualState();
}

void LiveOverlayWindow::clearMultiCursors() {
    scene_.hideAllAiCursors();
    syncVisualState();
}

void LiveOverlayWindow::hideAiCursor() {
    scene_.hideAllAiCursors();
    syncVisualState();
}

QSize LiveOverlayWindow::overlayScreenSize() const {
    if (QScreen *s = targetScreen()) {
        const QSize geo = s->geometry().size();
        if (geo.isValid() && !geo.isEmpty()) return geo;
    }
    if (!size().isEmpty()) return size();
    return QSize(1920, 1080);
}

void LiveOverlayWindow::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    OverlayPainter::paint(painter, QSizeF(size()), scene_, tokens_, clock_.elapsed());
}

void LiveOverlayWindow::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    syncToScreen();
    applyPlatformClickThrough();
    if (scene_.hasActiveVisuals() && !timer_.isActive()) {
        timer_.start(kFrameIntervalMs);
    }
}

void LiveOverlayWindow::hideEvent(QHideEvent *event) {
    QWidget::hideEvent(event);
    timer_.stop();
}

void LiveOverlayWindow::attachScreenSignals(QScreen *screen) {
    if (screen_) {
        disconnect(screen_, nullptr, this, nullptr);
    }
    screen_ = screen;
    if (!screen_) return;

    connect(screen_, &QScreen::geometryChanged, this, [this](const QRect &) { syncToScreen(); });
    connect(screen_, &QScreen::logicalDotsPerInchChanged, this, [this](qreal) { syncToScreen(); });
    connect(screen_, &QScreen::physicalDotsPerInchChanged, this, [this](qreal) { syncToScreen(); });
}

void LiveOverlayWindow::syncToScreen() {
    if (QScreen *s = targetScreen()) {
        const QRect geo = s->geometry();
        if (geo.isValid() && !geo.isEmpty() && geometry() != geo) {
            setGeometry(geo);
        }
    }
}

void LiveOverlayWindow::syncVisualState() {
    if (scene_.hasActiveVisuals()) {
        syncToScreen();
        if (hasCompositorOverlay()) {
            compositorActive_ = true;
            if (isVisible()) hide();
            pushCompositorScene();
            notifyRemoteScene(true);
            if (!timer_.isActive()) timer_.start(kFrameIntervalMs);
            return;
        }
        compositorActive_ = false;
        notifyRemoteScene(true);
        // On Wayland without the GNOME Shell compositor extension, a fullscreen xdg_toplevel
        // cannot stay click-through above other apps (Mutter lets it block clicks or sinks it).
        // Avoid spawning a blocking Wayland window; X11, Windows, and offscreen paint natively.
        if (isWaylandDisplay() && !isOffscreenDisplay()) {
            timer_.stop();
            if (isVisible()) hide();
            return;
        }
        if (!isVisible()) {
            show();
        } else {
#ifdef Q_OS_WIN
            applyPlatformClickThrough();
#endif
        }
        if (!timer_.isActive()) {
            timer_.start(kFrameIntervalMs);
        }
        update();
    } else {
        timer_.stop();
        if (compositorActive_) {
            clearCompositorScene();
            compositorActive_ = false;
        }
        notifyRemoteScene(true);
        if (isVisible()) {
            update();
            hide();
        }
    }
}

bool LiveOverlayWindow::hasCompositorOverlay() const {
#if defined(Q_OS_UNIX) && !defined(Q_OS_ANDROID) && !defined(Q_OS_MACOS)
    if (isOffscreenDisplay()) return false;
    const QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected() || !bus.interface()) return false;
    return bus.interface()->isServiceRegistered(u"org.nexa.LiveOverlay"_s);
#else
    return false;
#endif
}

void LiveOverlayWindow::pushCompositorScene() {
#if defined(Q_OS_UNIX) && !defined(Q_OS_ANDROID) && !defined(Q_OS_MACOS)
    const QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) return;
    const qint64 nowMs = clock_.elapsed();
    const QString json = scene_.toJsonString(QSizeF(overlayScreenSize()), tokens_, nowMs);
    if (json == lastCompositorJson_) return; // 0 Hz D-Bus traffic when scene is static
    lastCompositorJson_ = json;
    lastCompositorPushMs_ = nowMs;
    QDBusMessage call = QDBusMessage::createMethodCall(u"org.nexa.LiveOverlay"_s, u"/org/nexa/LiveOverlay"_s,
                                                       u"org.nexa.LiveOverlay"_s, u"SetScene"_s);
    call << json;
    bus.call(call, QDBus::NoBlock);
#endif
}

void LiveOverlayWindow::clearCompositorScene() {
    lastCompositorJson_.clear();
#if defined(Q_OS_UNIX) && !defined(Q_OS_ANDROID) && !defined(Q_OS_MACOS)
    const QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) return;
    QDBusMessage call = QDBusMessage::createMethodCall(u"org.nexa.LiveOverlay"_s, u"/org/nexa/LiveOverlay"_s,
                                                       u"org.nexa.LiveOverlay"_s, u"Clear"_s);
    bus.call(call, QDBus::NoBlock);
#endif
}

void LiveOverlayWindow::applyPlatformClickThrough() {
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() == u"offscreen"_s) return;
    const HWND hwnd = reinterpret_cast<HWND>(winId());
    if (!hwnd) return;
    const LONG_PTR exStyle = ::GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    const LONG_PTR desired = exStyle | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOPMOST;
    if (desired != exStyle) {
        ::SetWindowLongPtrW(hwnd, GWL_EXSTYLE, desired);
    }
    ::SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    constexpr DWORD kExcludeFromCapture = 0x00000011; // WDA_EXCLUDEFROMCAPTURE (Win10 2004+)
    ::SetWindowDisplayAffinity(hwnd, kExcludeFromCapture);
#endif
}

void LiveOverlayWindow::notifyRemoteScene(bool force) {
    const qint64 nowMs = clock_.elapsed();
    if (!force && (nowMs - lastRemotePushMs_) < 100) return;
    const QString json = sceneJson();
    if (json == lastRemoteJson_) return;
    lastRemoteJson_ = json;
    lastRemotePushMs_ = nowMs;
    emit sceneJsonChanged(json);
}

void LiveOverlayWindow::tick() {
    const qint64 nowMs = clock_.elapsed();
    const bool active = scene_.pruneExpired(nowMs);
    if (!active) {
        timer_.stop();
        if (compositorActive_) {
            clearCompositorScene();
            compositorActive_ = false;
        }
        notifyRemoteScene(true);
        if (isVisible()) {
            update();
            hide();
        }
        return;
    }
    notifyRemoteScene(false);
    if (compositorActive_) {
        // Cap animated GNOME Shell D-Bus redraws to ~30 Hz (0 Hz when static via lastCompositorJson_).
        if (nowMs - lastCompositorPushMs_ >= 33) {
            pushCompositorScene();
        }
        return;
    }
    update();
}

} // namespace nexa
