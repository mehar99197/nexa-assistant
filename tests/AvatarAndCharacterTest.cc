// CharacterCatalog, CharacterConfig, AvatarMesh (.obj/.stl/.glb + 3D relief cloud), and AvatarRenderer.

#include "core/config/CharacterCatalog.h"
#include "core/config/Config.h"
#include "ui/AvatarMesh.h"
#include "ui/AvatarRenderer.h"
#include "ui/NexaCoreWidget.h"

#include "QtStringMakers.h"

#include <QFile>
#include <QFont>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QPixmap>
#include <QSet>
#include <QTemporaryDir>

#include <catch2/catch_test_macros.hpp>

#include <cstring>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

int countVisiblePixels(const QImage &img) {
    int count = 0;
    for (int y = 0; y < img.height(); ++y) {
        const QRgb *line = reinterpret_cast<const QRgb *>(img.constScanLine(y));
        for (int x = 0; x < img.width(); ++x) {
            if (qAlpha(line[x]) > 24) ++count;
        }
    }
    return count;
}

void writeBytes(const QString &path, const QByteArray &bytes) {
    QFile f(path);
    REQUIRE(f.open(QIODevice::WriteOnly));
    REQUIRE(f.write(bytes) == bytes.size());
}

void appendU32(QByteArray &buf, quint32 v) {
    char raw[4];
    std::memcpy(raw, &v, 4);
    buf.append(raw, 4);
}

void appendU16(QByteArray &buf, quint16 v) {
    char raw[2];
    std::memcpy(raw, &v, 2);
    buf.append(raw, 2);
}

void appendF32(QByteArray &buf, float v) {
    char raw[4];
    std::memcpy(raw, &v, 4);
    buf.append(raw, 4);
}

QByteArray makeOctahedronObj() {
    return QByteArray(
        "# simple colored octahedron\n"
        "v  0.0  1.0  0.0 0.2 0.9 1.0\n"
        "v  1.0  0.0  0.0 0.6 0.4 1.0\n"
        "v  0.0  0.0  1.0 0.1 0.8 0.9\n"
        "v -1.0  0.0  0.0 0.8 0.3 0.9\n"
        "v  0.0  0.0 -1.0 0.3 0.6 1.0\n"
        "v  0.0 -1.0  0.0 0.9 0.2 0.7\n"
        "f 1 2 3\n"
        "f 1 3 4\n"
        "f 1 4 5\n"
        "f 1 5 2\n"
        "f 6 3 2\n"
        "f 6 4 3\n"
        "f 6 5 4\n"
        "f 6 2 5\n");
}

QByteArray makeBinaryStlTriangle() {
    QByteArray out(80, '\0');
    appendU32(out, 1u);
    appendF32(out, 0.0f); appendF32(out, 0.0f); appendF32(out, 1.0f);
    appendF32(out, 0.0f); appendF32(out, 0.0f); appendF32(out, 0.0f);
    appendF32(out, 1.0f); appendF32(out, 0.0f); appendF32(out, 0.0f);
    appendF32(out, 0.0f); appendF32(out, 1.0f); appendF32(out, 1.0f);
    appendU16(out, 0u);
    return out;
}

QByteArray makeMinimalGlb() {
    QByteArray bin;
    const float verts[] = {0.0f, 1.0f, 0.0f, -1.0f, -1.0f, 0.5f, 1.0f, -1.0f, 0.5f, 0.0f, -0.5f, -1.0f};
    for (float v : verts) appendF32(bin, v);
    const quint16 idxs[] = {0, 1, 2, 0, 2, 3, 0, 3, 1, 1, 3, 2};
    for (quint16 i : idxs) appendU16(bin, i);
    while (bin.size() % 4 != 0) bin.append('\0');

    const QJsonObject root{
        {u"asset"_s, QJsonObject{{u"version"_s, u"2.0"_s}}},
        {u"bufferViews"_s, QJsonArray{
            QJsonObject{{u"buffer"_s, 0}, {u"byteOffset"_s, 0}, {u"byteLength"_s, 48}},
            QJsonObject{{u"buffer"_s, 0}, {u"byteOffset"_s, 48}, {u"byteLength"_s, 24}},
        }},
        {u"accessors"_s, QJsonArray{
            QJsonObject{{u"bufferView"_s, 0}, {u"componentType"_s, 5126}, {u"count"_s, 4}, {u"type"_s, u"VEC3"_s}},
            QJsonObject{{u"bufferView"_s, 1}, {u"componentType"_s, 5123}, {u"count"_s, 12}, {u"type"_s, u"SCALAR"_s}},
        }},
        {u"meshes"_s, QJsonArray{
            QJsonObject{{u"primitives"_s, QJsonArray{
                QJsonObject{{u"attributes"_s, QJsonObject{{u"POSITION"_s, 0}}}, {u"indices"_s, 1}},
            }}},
        }},
    };
    QByteArray json = QJsonDocument(root).toJson(QJsonDocument::Compact);
    while (json.size() % 4 != 0) json.append(' ');

    QByteArray glb;
    appendU32(glb, 0x46546C67u); // "glTF"
    appendU32(glb, 2u);
    appendU32(glb, quint32(12 + 8 + json.size() + 8 + bin.size()));
    appendU32(glb, quint32(json.size()));
    appendU32(glb, 0x4E4F534Au); // "JSON"
    glb.append(json);
    appendU32(glb, quint32(bin.size()));
    appendU32(glb, 0x004E4942u); // "BIN\0"
    glb.append(bin);
    return glb;
}

} // namespace

TEST_CASE("CharacterCatalog provides all requested built-in avatars, 3D shapes, and rich personas") {
    const auto &personas = CharacterCatalog::allPersonas();
    REQUIRE(personas.size() >= 18);
    QSet<QString> personaIds;
    for (const PersonaSpec &p : personas) {
        CHECK_FALSE(p.id.isEmpty());
        CHECK_FALSE(p.name.isEmpty());
        CHECK_FALSE(p.category.isEmpty());
        CHECK_FALSE(p.tagline.isEmpty());
        CHECK_FALSE(personaIds.contains(p.id));
        personaIds.insert(p.id);
    }
    for (const QString &needed : {u"assistant"_s, u"mentor"_s, u"best_friend"_s, u"cybersec"_s, u"girlfriend"_s,
                                  u"teacher"_s, u"developer"_s, u"researcher"_s, u"founder"_s, u"coach"_s,
                                  u"creative"_s, u"gamer"_s, u"anime_sensei"_s, u"jarvis"_s, u"custom"_s}) {
        INFO(needed.toStdString());
        const PersonaSpec *found = CharacterCatalog::findPersona(needed);
        REQUIRE(found != nullptr);
        if (needed != u"assistant"_s && needed != u"custom"_s) CHECK_FALSE(found->systemPrompt.isEmpty());
    }

    for (const QString &av : {u"core"_s, u"female_light"_s, u"male_hologram"_s, u"naruto"_s, u"itachi"_s,
                              u"minato"_s, u"superman"_s, u"ninja"_s, u"ironman"_s, u"hacker"_s, u"custom"_s}) {
        INFO(av.toStdString());
        REQUIRE(CharacterCatalog::findAvatar(av) != nullptr);
        CHECK(avatarLookId(avatarLookFromId(av)) == av);
    }

    for (const QString &sh : {u"full"_s, u"orb"_s, u"coin"_s, u"bust"_s, u"prism"_s}) {
        CHECK(CharacterCatalog::isValidShape(sh));
        CHECK(avatarShapeId(avatarShapeFromId(sh)) == sh);
    }

    CHECK(CharacterCatalog::is3dModelPath(u"hero.obj"_s));
    CHECK(CharacterCatalog::is3dModelPath(u"HERO.STL"_s));
    CHECK(CharacterCatalog::is3dModelPath(u"C:/models/avatar.glb"_s));
    CHECK_FALSE(CharacterCatalog::is3dModelPath(u"portrait.png"_s));
}

TEST_CASE("CharacterConfig round-trips new avatars, 3D shapes, and personas through JSON") {
    CharacterConfig cfg;
    cfg.persona = u"cybersec"_s;
    cfg.customName = u"Shadow"_s;
    cfg.avatarLook = u"itachi"_s;
    cfg.avatarShape = u"bust"_s;
    cfg.customAvatarPath = u"C:/avatars/mask.glb"_s;

    const CharacterConfig loaded = CharacterConfig::fromJson(cfg.toJson());
    CHECK(loaded == cfg);

    // Unknown values fall back safely to defaults.
    QJsonObject bad = cfg.toJson();
    bad.insert(u"persona"_s, u"nonexistent"_s);
    bad.insert(u"avatarLook"_s, u"unknown_look"_s);
    bad.insert(u"avatarShape"_s, u"sphere99"_s);
    const CharacterConfig safe = CharacterConfig::fromJson(bad);
    CHECK(safe.persona == u"assistant"_s);
    CHECK(safe.avatarLook == u"core"_s);
    CHECK(safe.avatarShape == u"orb"_s);
}

TEST_CASE("AvatarMesh parses OBJ, ASCII/binary STL, and GLB files and rejects corrupt inputs") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());

    const QString objPath = dir.filePath(u"octa.obj"_s);
    writeBytes(objPath, makeOctahedronObj());
    QString err;
    const AvatarMesh obj = AvatarMesh::loadFromFile(objPath, &err);
    REQUIRE_FALSE(obj.isEmpty());
    CHECK(obj.format == u"OBJ"_s);
    CHECK(obj.triangleCount() == 8);
    CHECK(obj.triangles.front().tint.isValid());

    const QString stlBinPath = dir.filePath(u"tri.stl"_s);
    writeBytes(stlBinPath, makeBinaryStlTriangle());
    const AvatarMesh stlBin = AvatarMesh::loadFromFile(stlBinPath, &err);
    REQUIRE_FALSE(stlBin.isEmpty());
    CHECK(stlBin.format == u"STL"_s);
    CHECK(stlBin.triangleCount() == 1);

    const QString stlAsciiPath = dir.filePath(u"ascii.stl"_s);
    writeBytes(stlAsciiPath,
               "solid s\nfacet normal 0 0 1\nouter loop\n"
               "vertex 0 0 0\nvertex 1 0 0\nvertex 0 1 0\n"
               "endloop\nendfacet\nendsolid s\n");
    const AvatarMesh stlAscii = AvatarMesh::loadFromFile(stlAsciiPath, &err);
    REQUIRE_FALSE(stlAscii.isEmpty());
    CHECK(stlAscii.triangleCount() == 1);

    const QString glbPath = dir.filePath(u"tetra.glb"_s);
    writeBytes(glbPath, makeMinimalGlb());
    const AvatarMesh glb = AvatarMesh::loadFromFile(glbPath, &err);
    REQUIRE_FALSE(glb.isEmpty());
    CHECK(glb.format == u"GLB"_s);
    CHECK(glb.triangleCount() == 4);

    const QString badPath = dir.filePath(u"corrupt.glb"_s);
    writeBytes(badPath, "not a glb");
    err.clear();
    CHECK(AvatarMesh::loadFromFile(badPath, &err).isEmpty());
    CHECK_FALSE(err.isEmpty());
}

TEST_CASE("AvatarRenderer renders every built-in 3D avatar, custom 3D image shape, and 3D mesh") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString objPath = dir.filePath(u"octa.obj"_s);
    writeBytes(objPath, makeOctahedronObj());
    const AvatarMesh mesh = AvatarMesh::loadFromFile(objPath);
    REQUIRE_FALSE(mesh.isEmpty());

    // Synthetic colourful gradient portrait image for 3D shape tests.
    QImage sampleImg(96, 96, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < 96; ++y) {
        for (int x = 0; x < 96; ++x) {
            sampleImg.setPixelColor(x, y, QColor::fromHsv((x * 3 + y) % 360, 185, 225));
        }
    }
    const QPixmap samplePix = QPixmap::fromImage(sampleImg);
    const auto relief = AvatarMesh::buildReliefCloud(sampleImg, 28);
    CHECK(relief.size() > 300);

    struct Tile {
        QString label;
        AvatarRenderParams params;
    };
    QList<Tile> tiles;
    for (const AvatarSpec &spec : CharacterCatalog::allAvatars()) {
        if (spec.id == u"core"_s || spec.id == u"custom"_s) continue;
        AvatarRenderParams rp;
        rp.look = avatarLookFromId(spec.id);
        rp.primary = QColor(spec.primaryHex);
        rp.secondary = QColor(spec.secondaryHex);
        rp.seconds = 0.6;
        rp.level = 0.25;
        tiles.append({spec.name, rp});
    }
    for (const AvatarShapeSpec &sh : CharacterCatalog::allShapes()) {
        AvatarRenderParams rp;
        rp.look = AvatarLook::CustomImage;
        rp.shape = avatarShapeFromId(sh.id);
        rp.primary = QColor(u"#a855f7"_s);
        rp.secondary = QColor(u"#22d3ee"_s);
        rp.seconds = 0.7;
        rp.customPixmap = &samplePix;
        rp.reliefCloud = &relief;
        tiles.append({u"Custom · "_s + sh.name, rp});
    }
    {
        AvatarRenderParams rp;
        rp.look = AvatarLook::CustomImage;
        rp.primary = QColor(u"#38bdf8"_s);
        rp.secondary = QColor(u"#a855f7"_s);
        rp.seconds = 0.8;
        rp.customMesh = &mesh;
        tiles.append({u"Custom · .OBJ 3D"_s, rp});
    }

    for (const Tile &t : tiles) {
        QImage out(140, 140, QImage::Format_ARGB32_Premultiplied);
        out.fill(Qt::transparent);
        QPainter p(&out);
        AvatarRenderer::paint(p, QRectF(2, 2, 136, 136), t.params);
        p.end();
        INFO(t.label.toStdString());
        CHECK(countVisiblePixels(out) > 2500);
    }

    // Optional visual verification contact sheet dump when requested by environment variable.
    const QString sheetPath = qEnvironmentVariable("NEXA_AVATAR_SHEET_PATH");
    if (!sheetPath.isEmpty()) {
        constexpr int cols = 5;
        constexpr int cell = 176;
        const int rows = (int(tiles.size()) + cols - 1) / cols;
        QImage sheet(cols * cell, rows * cell, QImage::Format_ARGB32_Premultiplied);
        sheet.fill(QColor(11, 13, 22));
        QPainter sp(&sheet);
        sp.setRenderHint(QPainter::Antialiasing, true);
        QFont f;
        f.setBold(true);
        f.setPixelSize(12);
        sp.setFont(f);
        for (int i = 0; i < tiles.size(); ++i) {
            const int x = (i % cols) * cell;
            const int y = (i / cols) * cell;
            sp.setPen(QColor(42, 48, 72));
            sp.setBrush(QColor(17, 20, 34));
            sp.drawRoundedRect(QRectF(x + 6, y + 6, cell - 12, cell - 12), 12, 12);
            AvatarRenderer::paint(sp, QRectF(x + 14, y + 10, cell - 28, cell - 40), tiles[i].params);
            sp.setPen(QColor(226, 232, 240));
            sp.drawText(QRectF(x + 8, y + cell - 28, cell - 16, 20), Qt::AlignCenter, tiles[i].label);
        }
        sp.end();
        REQUIRE(sheet.save(sheetPath));
    }
}

TEST_CASE("AvatarRenderer paints full-body stage shape across tall portrait rect") {
    QImage portrait(240, 420, QImage::Format_ARGB32_Premultiplied);
    portrait.fill(QColor(35, 95, 165));
    const QPixmap pix = QPixmap::fromImage(portrait);

    QImage canvas(320, 560, QImage::Format_ARGB32_Premultiplied);
    canvas.fill(Qt::transparent);
    QPainter painter(&canvas);
    AvatarRenderParams params;
    params.look = AvatarLook::CustomImage;
    params.shape = AvatarShape::Full;
    params.customPixmap = &pix;
    params.primary = QColor(56, 189, 248);
    params.secondary = QColor(139, 92, 246);
    params.level = 0.25;
    params.seconds = 1.2;
    params.active = true;
    AvatarRenderer::paint(painter, QRectF(0, 0, 320, 560), params);
    painter.end();

    // Full-body stage should fill the vast majority of the tall card area (not just a tiny circle).
    CHECK(countVisiblePixels(canvas) > int(320 * 560 * 0.90));
}
