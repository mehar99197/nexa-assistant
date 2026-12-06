#pragma once

#include "ui/AvatarMesh.h"

#include <QColor>
#include <QPixmap>
#include <QRectF>
#include <QString>

#include <vector>

class QPainter;

namespace nexa {

enum class AvatarLook {
    Core,
    FemaleLight,
    MaleHologram,
    Naruto,
    Itachi,
    Minato,
    Superman,
    Ninja,
    Ironman,
    Hacker,
    CustomImage,
};

enum class AvatarShape {
    Full,   // Edge-to-edge full-body holographic portrait / stage showcase (fills full card area)
    Orb,    // 3D holographic glass sphere with latitude/longitude wireframe & orbital rings
    Coin,   // Rotating extruded 3D metallic medallion / coin slab
    Bust,   // True depth-sorted 3D luminance-relief particle cloud from the image
    Prism,  // Extruded tilting 3D holographic hexagonal shield
};

AvatarLook avatarLookFromId(const QString &id);
QString avatarLookId(AvatarLook look);
AvatarShape avatarShapeFromId(const QString &id);
QString avatarShapeId(AvatarShape shape);

// Parameters passed to AvatarRenderer::paint (pure software 3D QPainter rendering, 0 external deps).
struct AvatarRenderParams {
    AvatarLook look{AvatarLook::Core};
    AvatarShape shape{AvatarShape::Orb};
    QColor primary;
    QColor secondary;
    double level{0.0};       // microphone / speaking amplitude 0..1
    double seconds{0.0};     // animation clock
    bool active{false};      // listening / thinking / acting / speaking
    double userYaw{0.0};     // interactive horizontal drag rotation (radians)
    double userPitch{0.0};   // interactive vertical drag tilt (radians)
    const QPixmap *customPixmap{nullptr};
    const AvatarMesh *customMesh{nullptr};
    const std::vector<AvatarMesh::ReliefPoint> *reliefCloud{nullptr};
};

class AvatarRenderer {
public:
    static void paint(QPainter &p, const QRectF &rect, const AvatarRenderParams &params);
};

} // namespace nexa
