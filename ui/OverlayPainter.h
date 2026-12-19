#pragma once

#include "ui/NexaTheme.h"
#include "ui/OverlayScene.h"

#include <QSizeF>
#include <QtGlobal>

class QPainter;

namespace nexa {

// Pure QPainter renderer (Strategy pattern) for the fullscreen Nexa Live click-through overlay.
// Renders glowing HUD annotations (Box, Circle, Arrow, Callout, Path), ephemeral action feedback
// (ClickRipple, DragTrail), and the live-watch perimeter border using ThemeTokens at 60 fps.
class OverlayPainter {
public:
    static void paint(QPainter &painter, const QSizeF &canvasSize, const OverlayScene &scene,
                      const ThemeTokens &tokens, qint64 nowMs);
};

} // namespace nexa
