#pragma once

#include <QColor>
#include <QImage>
#include <QString>
#include <QVector3D>

#include <vector>

namespace nexa {

// Lightweight dependency-free 3D triangle mesh for custom avatar uploads (.obj, .stl, .glb)
// and optional image depth-relief projections. Pure Qt Gui math (no Qt3D/OpenGL required).
struct AvatarMesh {
    struct Triangle {
        int a{0};
        int b{0};
        int c{0};
        QVector3D normal;
        QColor tint;        // invalid => shaded with avatar/theme hologram colors
    };

    // Coloured 3D relief sample generated from a portrait image for the "3D Point Bust" shape.
    struct ReliefPoint {
        float x{0.0f};
        float y{0.0f};
        float z{0.0f};
        QColor color;
        float size{1.0f};
    };

    static constexpr int kMaxTriangles = 3600;
    static constexpr int kMaxFileBytes = 32 * 1024 * 1024;

    std::vector<QVector3D> vertices;
    std::vector<Triangle> triangles;
    int sourceTriangleCount{0};
    QString format;         // "OBJ" | "STL" | "GLB"

    bool isEmpty() const { return vertices.empty() || triangles.empty(); }
    int triangleCount() const { return int(triangles.size()); }

    // Loads .obj, .stl (ASCII or binary), or .glb (glTF 2.0 binary). Returns an empty mesh on error.
    static AvatarMesh loadFromFile(const QString &path, QString *errorOut = nullptr);
    static bool isSupportedModelExtension(const QString &path);

    // Samples a user image into a rotating spherical/depth-relief 3D point cloud.
    static std::vector<ReliefPoint> buildReliefCloud(const QImage &image, int grid = 34);

private:
    static AvatarMesh loadObj(const QByteArray &data, QString *errorOut);
    static AvatarMesh loadStl(const QByteArray &data, QString *errorOut);
    static AvatarMesh loadGlb(const QByteArray &data, QString *errorOut);
    void normalizeAndBuildNormals();
};

} // namespace nexa
