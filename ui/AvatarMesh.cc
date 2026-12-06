#include "ui/AvatarMesh.h"

#include <QByteArrayView>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <cmath>
#include <cstring>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

bool isFiniteVec(const QVector3D &v) {
    return std::isfinite(v.x()) && std::isfinite(v.y()) && std::isfinite(v.z());
}

quint32 readU32LE(const char *p) {
    quint32 v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

quint16 readU16LE(const char *p) {
    quint16 v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

float readF32LE(const char *p) {
    float v = 0.0f;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

int parseObjVertexIndex(QByteArrayView token, int vertexCount) {
    const qsizetype slash = token.indexOf('/');
    const QByteArrayView num = slash >= 0 ? token.left(slash) : token;
    bool ok = false;
    const int idx = num.toInt(&ok);
    if (!ok || idx == 0) return -1;
    const int resolved = idx > 0 ? idx - 1 : vertexCount + idx;
    return (resolved >= 0 && resolved < vertexCount) ? resolved : -1;
}

} // namespace

bool AvatarMesh::isSupportedModelExtension(const QString &path) {
    const QString ext = QFileInfo(path.trimmed()).suffix().toLower();
    return ext == u"obj"_s || ext == u"stl"_s || ext == u"glb"_s;
}

AvatarMesh AvatarMesh::loadFromFile(const QString &path, QString *errorOut) {
    QFile file(path);
    if (!file.exists()) {
        if (errorOut) *errorOut = u"3D model file not found."_s;
        return {};
    }
    if (file.size() <= 0 || file.size() > kMaxFileBytes) {
        if (errorOut) *errorOut = u"3D model must be between 1 byte and 32 MB."_s;
        return {};
    }
    if (!file.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = u"Could not open 3D model file."_s;
        return {};
    }
    const QByteArray data = file.readAll();
    const QString ext = QFileInfo(path).suffix().toLower();
    AvatarMesh mesh;
    if (ext == u"obj"_s) {
        mesh = loadObj(data, errorOut);
    } else if (ext == u"stl"_s) {
        mesh = loadStl(data, errorOut);
    } else if (ext == u"glb"_s) {
        mesh = loadGlb(data, errorOut);
    } else {
        if (errorOut) *errorOut = u"Unsupported 3D format (use .obj, .stl, or .glb)."_s;
        return {};
    }
    if (!mesh.isEmpty()) mesh.normalizeAndBuildNormals();
    return mesh;
}

AvatarMesh AvatarMesh::loadObj(const QByteArray &data, QString *errorOut) {
    AvatarMesh mesh;
    mesh.format = u"OBJ"_s;
    std::vector<QColor> vColors;
    bool hasColors = false;

    const qsizetype len = data.size();
    qsizetype pos = 0;
    while (pos < len) {
        qsizetype end = data.indexOf('\n', pos);
        if (end < 0) end = len;
        QByteArray line = data.mid(pos, end - pos).trimmed();
        pos = end + 1;
        if (line.size() < 3 || line[0] == '#') continue;

        if (line[0] == 'v' && (line[1] == ' ' || line[1] == '\t')) {
            const QList<QByteArray> parts = line.mid(1).simplified().split(' ');
            if (parts.size() < 3) continue;
            bool okX = false, okY = false, okZ = false;
            const float x = parts[0].toFloat(&okX);
            const float y = parts[1].toFloat(&okY);
            const float z = parts[2].toFloat(&okZ);
            if (!okX || !okY || !okZ) continue;
            // OBJ uses +Y up; our screen projection uses +Y down, so flip Y.
            const QVector3D v(x, -y, z);
            if (!isFiniteVec(v)) continue;
            mesh.vertices.push_back(v);
            QColor col;
            if (parts.size() >= 6) {
                bool orOk = false, ogOk = false, obOk = false;
                const float r = parts[3].toFloat(&orOk);
                const float g = parts[4].toFloat(&ogOk);
                const float b = parts[5].toFloat(&obOk);
                if (orOk && ogOk && obOk) {
                    const float scale = (r > 1.0f || g > 1.0f || b > 1.0f) ? 1.0f : 255.0f;
                    col = QColor(std::clamp(int(r * scale), 0, 255),
                                 std::clamp(int(g * scale), 0, 255),
                                 std::clamp(int(b * scale), 0, 255));
                    hasColors = true;
                }
            }
            vColors.push_back(col);
        } else if (line[0] == 'f' && (line[1] == ' ' || line[1] == '\t')) {
            const QList<QByteArray> parts = line.mid(1).simplified().split(' ');
            if (parts.size() < 3) continue;
            std::vector<int> ring;
            ring.reserve(size_t(parts.size()));
            const int vCount = int(mesh.vertices.size());
            for (const QByteArray &tok : parts) {
                const int idx = parseObjVertexIndex(tok, vCount);
                if (idx >= 0) ring.push_back(idx);
            }
            for (size_t i = 1; i + 1 < ring.size(); ++i) {
                Triangle t;
                t.a = ring[0];
                t.b = ring[i];
                t.c = ring[i + 1];
                if (hasColors && vColors[size_t(t.a)].isValid() && vColors[size_t(t.b)].isValid()
                    && vColors[size_t(t.c)].isValid()) {
                    t.tint = QColor(
                        (vColors[size_t(t.a)].red() + vColors[size_t(t.b)].red() + vColors[size_t(t.c)].red()) / 3,
                        (vColors[size_t(t.a)].green() + vColors[size_t(t.b)].green() + vColors[size_t(t.c)].green()) / 3,
                        (vColors[size_t(t.a)].blue() + vColors[size_t(t.b)].blue() + vColors[size_t(t.c)].blue()) / 3);
                }
                mesh.triangles.push_back(t);
            }
        }
    }

    if (mesh.triangles.empty()) {
        if (errorOut) *errorOut = u"No polygon faces found in OBJ file."_s;
        return {};
    }
    return mesh;
}

AvatarMesh AvatarMesh::loadStl(const QByteArray &data, QString *errorOut) {
    AvatarMesh mesh;
    mesh.format = u"STL"_s;

    // Check binary STL exact size: 80-byte header + 4-byte count + count * 50 bytes.
    if (data.size() >= 84) {
        const quint32 count = readU32LE(data.constData() + 80);
        const qint64 expected = 84 + qint64(count) * 50;
        if (count > 0 && expected == data.size()) {
            mesh.sourceTriangleCount = int(std::min<quint32>(count, 10'000'000u));
            const quint32 stride = std::max<quint32>(1u, (count + kMaxTriangles - 1) / kMaxTriangles);
            const char *raw = data.constData();
            for (quint32 i = 0; i < count; i += stride) {
                const char *rec = raw + 84 + qint64(i) * 50;
                // Binary STL is usually Z-up; map (x, -z, y) so upright busts stand naturally.
                const QVector3D va(readF32LE(rec + 12), -readF32LE(rec + 20), readF32LE(rec + 16));
                const QVector3D vb(readF32LE(rec + 24), -readF32LE(rec + 32), readF32LE(rec + 28));
                const QVector3D vc(readF32LE(rec + 36), -readF32LE(rec + 44), readF32LE(rec + 40));
                if (!isFiniteVec(va) || !isFiniteVec(vb) || !isFiniteVec(vc)) continue;
                const int base = int(mesh.vertices.size());
                mesh.vertices.push_back(va);
                mesh.vertices.push_back(vb);
                mesh.vertices.push_back(vc);
                mesh.triangles.push_back(Triangle{base, base + 1, base + 2, {}, {}});
            }
            if (!mesh.triangles.empty()) return mesh;
        }
    }

    // ASCII STL fallback.
    std::vector<QVector3D> triVerts;
    const qsizetype len = data.size();
    qsizetype pos = 0;
    while (pos < len) {
        qsizetype end = data.indexOf('\n', pos);
        if (end < 0) end = len;
        const QByteArray line = data.mid(pos, end - pos).trimmed();
        pos = end + 1;
        if (!line.startsWith("vertex")) continue;
        const QList<QByteArray> parts = line.simplified().split(' ');
        if (parts.size() < 4) continue;
        bool okX = false, okY = false, okZ = false;
        const float x = parts[1].toFloat(&okX);
        const float y = parts[2].toFloat(&okY);
        const float z = parts[3].toFloat(&okZ);
        if (!okX || !okY || !okZ) continue;
        const QVector3D v(x, -z, y);
        if (!isFiniteVec(v)) continue;
        triVerts.push_back(v);
        if (triVerts.size() == 3) {
            const int base = int(mesh.vertices.size());
            mesh.vertices.push_back(triVerts[0]);
            mesh.vertices.push_back(triVerts[1]);
            mesh.vertices.push_back(triVerts[2]);
            mesh.triangles.push_back(Triangle{base, base + 1, base + 2, {}, {}});
            triVerts.clear();
        }
    }

    if (mesh.triangles.empty()) {
        if (errorOut) *errorOut = u"No triangles found in STL file."_s;
        return {};
    }
    return mesh;
}

AvatarMesh AvatarMesh::loadGlb(const QByteArray &data, QString *errorOut) {
    AvatarMesh mesh;
    mesh.format = u"GLB"_s;

    // glTF 2.0 binary header: magic "glTF" (0x46546C67), version 2, total length.
    if (data.size() < 20) {
        if (errorOut) *errorOut = u"Invalid GLB header."_s;
        return {};
    }
    const char *raw = data.constData();
    if (readU32LE(raw) != 0x46546C67u || readU32LE(raw + 4) != 2u) {
        if (errorOut) *errorOut = u"Unsupported GLB version (requires glTF 2.0 binary)."_s;
        return {};
    }

    QByteArray jsonChunk;
    QByteArray binChunk;
    qsizetype offset = 12;
    while (offset + 8 <= data.size()) {
        const quint32 chunkLen = readU32LE(raw + offset);
        const quint32 chunkType = readU32LE(raw + offset + 4);
        offset += 8;
        if (qint64(offset) + qint64(chunkLen) > data.size()) break;
        if (chunkType == 0x4E4F534Au && jsonChunk.isEmpty()) {
            jsonChunk = data.mid(offset, qsizetype(chunkLen));
        } else if (chunkType == 0x004E4942u && binChunk.isEmpty()) {
            binChunk = data.mid(offset, qsizetype(chunkLen));
        }
        offset += qsizetype(chunkLen);
    }
    if (jsonChunk.isEmpty() || binChunk.isEmpty()) {
        if (errorOut) *errorOut = u"GLB file is missing geometry buffer."_s;
        return {};
    }

    const QJsonObject root = QJsonDocument::fromJson(jsonChunk).object();
    const QJsonArray meshes = root.value(u"meshes"_s).toArray();
    const QJsonArray accessors = root.value(u"accessors"_s).toArray();
    const QJsonArray bufferViews = root.value(u"bufferViews"_s).toArray();
    const QJsonArray materials = root.value(u"materials"_s).toArray();
    const char *bin = binChunk.constData();
    const qint64 binSize = binChunk.size();

    for (const QJsonValue &mVal : meshes) {
        const QJsonArray prims = mVal.toObject().value(u"primitives"_s).toArray();
        for (const QJsonValue &pVal : prims) {
            const QJsonObject prim = pVal.toObject();
            const int mode = prim.value(u"mode"_s).toInt(4);
            if (mode != 4) continue; // TRIANGLES only

            const int posAccIdx = prim.value(u"attributes"_s).toObject().value(u"POSITION"_s).toInt(-1);
            if (posAccIdx < 0 || posAccIdx >= accessors.size()) continue;
            const QJsonObject posAcc = accessors[posAccIdx].toObject();
            if (posAcc.value(u"componentType"_s).toInt() != 5126 || posAcc.value(u"type"_s).toString() != u"VEC3"_s) {
                continue;
            }
            const int posBvIdx = posAcc.value(u"bufferView"_s).toInt(-1);
            if (posBvIdx < 0 || posBvIdx >= bufferViews.size()) continue;
            const QJsonObject posBv = bufferViews[posBvIdx].toObject();
            const qint64 posBase = qint64(posBv.value(u"byteOffset"_s).toInteger(0))
                                 + qint64(posAcc.value(u"byteOffset"_s).toInteger(0));
            const int posCount = posAcc.value(u"count"_s).toInt(0);
            const qint64 posStride = std::max<qint64>(12, posBv.value(u"byteStride"_s).toInteger(12));
            if (posCount <= 0 || posBase < 0 || posBase + qint64(posCount - 1) * posStride + 12 > binSize) continue;

            QColor matColor;
            const int matIdx = prim.value(u"material"_s).toInt(-1);
            if (matIdx >= 0 && matIdx < materials.size()) {
                const QJsonArray factor = materials[matIdx].toObject()
                                              .value(u"pbrMetallicRoughness"_s).toObject()
                                              .value(u"baseColorFactor"_s).toArray();
                if (factor.size() >= 3) {
                    matColor = QColor(std::clamp(int(factor[0].toDouble(1.0) * 255.0), 0, 255),
                                      std::clamp(int(factor[1].toDouble(1.0) * 255.0), 0, 255),
                                      std::clamp(int(factor[2].toDouble(1.0) * 255.0), 0, 255));
                }
            }

            const int vOffset = int(mesh.vertices.size());
            mesh.vertices.reserve(mesh.vertices.size() + size_t(posCount));
            for (int i = 0; i < posCount; ++i) {
                const char *vp = bin + posBase + qint64(i) * posStride;
                // glTF is +Y up; flip Y for screen coords.
                QVector3D v(readF32LE(vp), -readF32LE(vp + 4), readF32LE(vp + 8));
                if (!isFiniteVec(v)) v = QVector3D(0.0f, 0.0f, 0.0f);
                mesh.vertices.push_back(v);
            }

            const int idxAccIdx = prim.value(u"indices"_s).toInt(-1);
            if (idxAccIdx >= 0 && idxAccIdx < accessors.size()) {
                const QJsonObject idxAcc = accessors[idxAccIdx].toObject();
                const int comp = idxAcc.value(u"componentType"_s).toInt(0);
                const int idxBvIdx = idxAcc.value(u"bufferView"_s).toInt(-1);
                if (idxBvIdx < 0 || idxBvIdx >= bufferViews.size()) continue;
                const QJsonObject idxBv = bufferViews[idxBvIdx].toObject();
                const qint64 idxBase = qint64(idxBv.value(u"byteOffset"_s).toInteger(0))
                                     + qint64(idxAcc.value(u"byteOffset"_s).toInteger(0));
                const int idxCount = idxAcc.value(u"count"_s).toInt(0);
                const int elemBytes = (comp == 5121) ? 1 : (comp == 5123) ? 2 : (comp == 5125) ? 4 : 0;
                if (elemBytes == 0 || idxCount < 3 || idxBase < 0
                    || idxBase + qint64(idxCount) * elemBytes > binSize) {
                    continue;
                }
                const auto readIdx = [&](int k) -> int {
                    const char *ip = bin + idxBase + qint64(k) * elemBytes;
                    quint32 r = 0;
                    if (elemBytes == 1) r = static_cast<quint8>(*ip);
                    else if (elemBytes == 2) r = readU16LE(ip);
                    else r = readU32LE(ip);
                    return r < quint32(posCount) ? vOffset + int(r) : -1;
                };
                for (int i = 0; i + 2 < idxCount; i += 3) {
                    const int a = readIdx(i);
                    const int b = readIdx(i + 1);
                    const int c = readIdx(i + 2);
                    if (a >= 0 && b >= 0 && c >= 0) {
                        mesh.triangles.push_back(Triangle{a, b, c, {}, matColor});
                    }
                }
            } else {
                for (int i = 0; i + 2 < posCount; i += 3) {
                    mesh.triangles.push_back(Triangle{vOffset + i, vOffset + i + 1, vOffset + i + 2, {}, matColor});
                }
            }
        }
    }

    if (mesh.triangles.empty()) {
        if (errorOut) *errorOut = u"No triangle meshes found in GLB file."_s;
        return {};
    }
    return mesh;
}

void AvatarMesh::normalizeAndBuildNormals() {
    if (sourceTriangleCount == 0) sourceTriangleCount = int(triangles.size());

    // Uniformly downsample very dense meshes so real-time QPainter rotation stays smooth at 60 FPS.
    if (int(triangles.size()) > kMaxTriangles) {
        std::vector<Triangle> reduced;
        reduced.reserve(kMaxTriangles);
        const double step = double(triangles.size()) / double(kMaxTriangles);
        for (int i = 0; i < kMaxTriangles; ++i) {
            reduced.push_back(triangles[std::min(triangles.size() - 1, size_t(i * step))]);
        }
        triangles.swap(reduced);
    }

    QVector3D lo = vertices.front();
    QVector3D hi = vertices.front();
    for (const QVector3D &v : vertices) {
        lo.setX(std::min(lo.x(), v.x()));
        lo.setY(std::min(lo.y(), v.y()));
        lo.setZ(std::min(lo.z(), v.z()));
        hi.setX(std::max(hi.x(), v.x()));
        hi.setY(std::max(hi.y(), v.y()));
        hi.setZ(std::max(hi.z(), v.z()));
    }
    const QVector3D center = (lo + hi) * 0.5f;
    float maxRadius = 0.0001f;
    for (QVector3D &v : vertices) {
        v -= center;
        maxRadius = std::max(maxRadius, v.length());
    }
    const float inv = 0.68f / maxRadius;
    for (QVector3D &v : vertices) v *= inv;

    for (Triangle &t : triangles) {
        const QVector3D e1 = vertices[size_t(t.b)] - vertices[size_t(t.a)];
        const QVector3D e2 = vertices[size_t(t.c)] - vertices[size_t(t.a)];
        QVector3D n = QVector3D::crossProduct(e1, e2);
        const float len = n.length();
        t.normal = len > 1e-6f ? (n / len) : QVector3D(0.0f, 0.0f, 1.0f);
    }
}

std::vector<AvatarMesh::ReliefPoint> AvatarMesh::buildReliefCloud(const QImage &image, int grid) {
    std::vector<ReliefPoint> pts;
    if (image.isNull() || grid < 8) return pts;
    const QImage rgba = image.scaled(grid, grid, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation)
                             .convertToFormat(QImage::Format_RGBA8888);
    const int offX = (rgba.width() - grid) / 2;
    const int offY = (rgba.height() - grid) / 2;
    pts.reserve(size_t(grid * grid));

    for (int gy = 0; gy < grid; ++gy) {
        for (int gx = 0; gx < grid; ++gx) {
            const float u = (float(gx) + 0.5f) / float(grid) * 2.0f - 1.0f;
            const float v = (float(gy) + 0.5f) / float(grid) * 2.0f - 1.0f;
            const float r2 = u * u + v * v;
            if (r2 > 0.96f) continue;

            const QColor col = rgba.pixelColor(offX + gx, offY + gy);
            if (col.alpha() < 28) continue;

            const float lum = (0.299f * col.redF() + 0.587f * col.greenF() + 0.114f * col.blueF());
            // Spherical base bulge + image luminance relief so portraits protrude organically in 3D.
            const float dome = std::sqrt(std::max(0.0f, 1.0f - r2 * 0.92f));
            const float z = (dome * 0.36f + lum * 0.24f) - 0.10f;
            const float x = u * 0.62f;
            const float y = v * 0.62f;
            pts.push_back(ReliefPoint{x, y, z, col, 0.72f + lum * 0.55f});
        }
    }
    return pts;
}

} // namespace nexa
