// Materials that vary by formulas (vary.h): that the short steps come to what the
// formulas say, what is refused and warned of, that it is kept wherever a scene
// is, and that the quick and the traced render show the same.

#include <QDir>
#include <QFile>
#include <QSet>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRandomGenerator>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <thread>
#include <vector>

#include "backend.h"
#include "describeparts.h"
#include "gpu.h"
#include "materialparts.h"
#include "modifiers.h"
#include "objectgroups.h"
#include "pathtrace.h"
#include "meshshape.h"
#include "sceneimage.h"
#include "scenefile.h"
#include "sceneops.h"
#include "subdivision.h"
#include "text.h"
#include "texcoords.h"
#include "textureexport.h"
#include "vary.h"
#include "varynoise.h"
#include "varypictures.h"

namespace {
QJsonArray list(const QString &text) {
    QJsonParseError bad;
    const QJsonDocument document = QJsonDocument::fromJson(QString(text).replace('\'', '"').toUtf8(), &bad);
    if (!document.isArray())
        qFatal("Bad test JSON: %s in %s", qPrintable(bad.errorString()), qPrintable(text));
    return document.array();
}
QString tried(Backend &backend, const QString &text) {
    QJsonArray results;
    QString why;
    int failedAt = -1;
    return applyOps(backend, list(text), &results, &why, &failedAt) ? QString() : why;
}

// A formula by chance, `deep` at most.
QString some(QRandomGenerator &chance, int deep) {
    const auto pick = [&](const QStringList &from) { return from[chance.bounded(from.size())]; };
    if (deep <= 0 || chance.bounded(5) == 0)
        return chance.bounded(3) ? pick({"x", "y", "z", "height", "up", "object", "wear"})
                                 : pick({"0", "1", "0.5", "-2", "3", "8", "1e20", "-1e20", "1e-30", "0.25", "360"});
    const auto more = [&] { return some(chance, deep - 1); };
    switch (chance.bounded(7)) {
    case 0:
    case 1: return '(' + more() + ' ' + pick({"+", "-", "*", "/", "%"}) + ' ' + more() + ')';
    case 2: return '(' + more() + ' ' + pick({"<", "<=", ">", ">=", "==", "!=", "and", "or"}) + ' ' + more() + ')';
    case 3: return pick({"sin", "cos", "tan", "asin", "acos", "atan", "sqrt", "abs", "sign", "floor", "ceil", "round", "exp", "log", "random", "noise"}) + '(' + more() + ')';
    case 4: return pick({"min", "max", "atan", "random", "noise"}) + '(' + more() + ", " + more() + ')';
    case 5: return pick({"clamp", "mix", "smooth", "if", "noise", "random"}) + '(' + more() + ", " + more() + ", " + more() + ')';
    default: return chance.bounded(2) ? "noise(x*" + pick({"2", "8", "0.3"}) + ", y*8, z*8)" : "(-" + more() + ")^" + pick({"2", "0.5", "-1", "3"});
    }
}
const QStringList names{"x", "y", "z", "height", "up", "object", "wear"};
int inputOf(const QString &name) { return name == "wear" ? int(vary::firstPainted) : int(varyNames().indexOf(name)); }

float linearOf(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
float srgbOf(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(std::max(0.0f, c), 1 / 2.4f) - 0.055f; }
int byteOf(float value) { return std::clamp(int(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f)), 0, 255); }

// The same test the picture maker uses, so a texel it filled is the one found here.
bool barycentric(const QVector2D &a, const QVector2D &b, const QVector2D &c, float u, float v, float *along, float *up) {
    const QVector2D ab = b - a, ac = c - a, p = QVector2D(u, v) - a;
    const float twice = ab.x() * ac.y() - ab.y() * ac.x();
    if (!(std::abs(twice) > 1e-8f))
        return false;
    const float uu = (p.x() * ac.y() - p.y() * ac.x()) / twice, vv = (ab.x() * p.y() - ab.y() * p.x()) / twice;
    if (uu < -1e-3f || vv < -1e-3f || uu + vv > 1.001f)
        return false;
    *along = std::clamp(uu, 0.0f, 1.0f);
    *up = std::clamp(vv, 0.0f, 1.0f);
    return true;
}

// along is the weight of the second corner, up of the third. The centre of a
// texel, which is where the picture maker samples, and the triangle it is
// furthest inside. None when that centre lies in no triangle.
struct TexelHit {
    int triangle = -1;
    float along = 0, up = 0, margin = -1;
};
TexelHit texelHit(const Mesh &triangles, int size, int x, int y) {
    TexelHit hit;
    const float u = (x + 0.5f) / float(size), v = 1.0f - (y + 0.5f) / float(size);
    const qsizetype count = triangles.indices.size() / 3;
    for (qsizetype index = 0; index < count; ++index) {
        const quint32 *corner = &triangles.indices[3 * index];
        if (triangles.texcoords.size() <= int(corner[0]) || triangles.texcoords.size() <= int(corner[1]) || triangles.texcoords.size() <= int(corner[2]))
            continue;
        float along = 0, up = 0;
        if (!barycentric(triangles.texcoords[corner[0]], triangles.texcoords[corner[1]], triangles.texcoords[corner[2]], u, v, &along, &up))
            continue;
        const float margin = std::min({along, up, 1 - along - up});
        if (margin > hit.margin)
            hit.margin = margin, hit.triangle = int(index), hit.along = along, hit.up = up;
    }
    return hit;
}

// A bumped normal written as a tangent-space map, as the picture does.
QVector3D inTangents(QVector3D t, QVector3D b, QVector3D n, QVector3D normal) {
    t.normalize();
    b.normalize();
    const float whole = QVector3D::dotProduct(t, QVector3D::crossProduct(b, n));
    if (std::abs(whole) < 1e-6f)
        return {0, 0, 1};
    QVector3D made(QVector3D::dotProduct(normal, QVector3D::crossProduct(b, n)), QVector3D::dotProduct(t, QVector3D::crossProduct(normal, n)),
                   QVector3D::dotProduct(t, QVector3D::crossProduct(b, normal)));
    made /= whole;
    const float length = made.length();
    return length > 0 ? made / length : QVector3D(0, 0, 1);
}

const uchar *texelBytes(const QImage &image, int x, int y) { return image.constScanLine(y) + image.depth() / 8 * x; }

int channelApart(const uchar *got, int r, int g, int b) {
    return std::max({std::abs(int(got[0]) - r), std::abs(int(got[1]) - g), std::abs(int(got[2]) - b)});
}

// What the picture should hold at one texel the surface owns, from the formulas.
// Empty when it agrees; otherwise which channel does not.
QString disagreeAt(const SceneObject &object, const Mesh &triangles, const VaryCorners &corners, const VaryStance &stance, const VaryDraw &draw,
                   const TexelHit &hit, int x, int y, bool *tilted) {
    const quint32 *corner = &triangles.indices[3 * hit.triangle];
    vary::Look look;
    const QColor color = object.color.isValid() ? object.color : QColor::fromRgbF(0.5, 0.5, 0.5);
    look.color[0] = linearOf(color.redF());
    look.color[1] = linearOf(color.greenF());
    look.color[2] = linearOf(color.blueF());
    look.roughness = object.material.roughness;
    look.metallic = object.material.metallic;
    look.emission = object.material.emission;
    vary::run(object.material.vary.made().steps, varyInputs(corners, hit.triangle, hit.along, hit.up, stance), &look);
    const uchar *stored = texelBytes(draw.colorImage, x, y);
    const int wantR = byteOf(srgbOf(look.color[0])), wantG = byteOf(srgbOf(look.color[1])), wantB = byteOf(srgbOf(look.color[2]));
    if (channelApart(stored, wantR, wantG, wantB) > 1)
        return QString("colour %1,%2,%3 and not %4,%5,%6").arg(stored[0]).arg(stored[1]).arg(stored[2]).arg(wantR).arg(wantG).arg(wantB);
    if (draw.roughnessImage.isNull() || draw.metallicImage.isNull() || draw.emissionImage.isNull() || draw.normalImage.isNull())
        return QStringLiteral("a channel has no picture");
    const int rough = byteOf(look.roughness), metal = byteOf(look.metallic);
    if (std::abs(int(texelBytes(draw.roughnessImage, x, y)[0]) - rough) > 1)
        return QString("roughness %1 and not %2").arg(texelBytes(draw.roughnessImage, x, y)[0]).arg(rough);
    if (std::abs(int(texelBytes(draw.metallicImage, x, y)[0]) - metal) > 1)
        return QString("metallic %1 and not %2").arg(texelBytes(draw.metallicImage, x, y)[0]).arg(metal);
    const float factor = draw.emission;
    const int glowR = factor > 1e-6f ? byteOf(srgbOf(look.color[0] * look.emission / factor)) : 0;
    const int glowG = factor > 1e-6f ? byteOf(srgbOf(look.color[1] * look.emission / factor)) : 0;
    const int glowB = factor > 1e-6f ? byteOf(srgbOf(look.color[2] * look.emission / factor)) : 0;
    if (channelApart(texelBytes(draw.emissionImage, x, y), glowR, glowG, glowB) > 1)
        return QString("glow %1,%2,%3 and not %4,%5,%6")
            .arg(texelBytes(draw.emissionImage, x, y)[0])
            .arg(texelBytes(draw.emissionImage, x, y)[1])
            .arg(texelBytes(draw.emissionImage, x, y)[2])
            .arg(glowR)
            .arg(glowG)
            .arg(glowB);
    const float w = 1 - hit.along - hit.up;
    QVector3D geometric = triangles.normals[corner[0]] * w + triangles.normals[corner[1]] * hit.along + triangles.normals[corner[2]] * hit.up;
    if (geometric.lengthSquared() > 0)
        geometric.normalize();
    else
        geometric = {0, 1, 0};
    const QVector3D scale = stance.scale;
    const QVector3D a = triangles.positions[corner[0]], across = triangles.positions[corner[1]] - a, alongEdge = triangles.positions[corner[2]] - a;
    const auto scene = [&](QVector3D v) { return QVector3D(v.x() * scale.x(), v.y() * scale.y(), v.z() * scale.z()); };
    const auto objectSpace = [&](QVector3D v) {
        const QVector3D back(v.x() * scale.x(), v.y() * scale.y(), v.z() * scale.z());
        const float length = back.length();
        return length > 0 ? back / length : geometric;
    };
    QVector3D sceneN(geometric.x() / (scale.x() == 0 ? 1 : scale.x()), geometric.y() / (scale.y() == 0 ? 1 : scale.y()),
                     geometric.z() / (scale.z() == 0 ? 1 : scale.z()));
    if (sceneN.lengthSquared() > 0)
        sceneN.normalize();
    const QVector3D bumpedNormal = objectSpace(bumped(sceneN, scene(across), scene(alongEdge), look.height));
    const QVector3D tangent = triangles.tangents.value(corner[0]) * w + triangles.tangents.value(corner[1]) * hit.along + triangles.tangents.value(corner[2]) * hit.up;
    const QVector3D binormal = triangles.binormals.value(corner[0]) * w + triangles.binormals.value(corner[1]) * hit.along
        + triangles.binormals.value(corner[2]) * hit.up;
    const QVector3D encoded = inTangents(tangent, binormal, geometric, bumpedNormal);
    const int nR = byteOf(encoded.x() * 0.5f + 0.5f), nG = byteOf(encoded.y() * 0.5f + 0.5f), nB = byteOf(encoded.z() * 0.5f + 0.5f);
    if (std::abs(nR - 128) > 4 || std::abs(nG - 128) > 4 || std::abs(nB - 255) > 4)
        *tilted = true;
    if (channelApart(texelBytes(draw.normalImage, x, y), nR, nG, nB) > 1)
        return QString("normal %1,%2,%3 and not %4,%5,%6")
            .arg(texelBytes(draw.normalImage, x, y)[0])
            .arg(texelBytes(draw.normalImage, x, y)[1])
            .arg(texelBytes(draw.normalImage, x, y)[2])
            .arg(nR)
            .arg(nG)
            .arg(nB);
    return {};
}

void fillOutward(QImage *image, std::vector<char> *covered, int rings) {
    const int size = image->width();
    for (int ring = 0; ring < rings; ++ring) {
        std::vector<char> next = *covered;
        for (int y = 0; y < size; ++y) {
            uchar *row = image->scanLine(y);
            for (int x = 0; x < size; ++x) {
                const size_t at = size_t(y) * size_t(size) + size_t(x);
                if (covered->at(at))
                    continue;
                int red = 0, green = 0, blue = 0, alpha = 0, count = 0;
                for (int j = std::max(0, y - 1); j <= std::min(size - 1, y + 1); ++j)
                    for (int i = std::max(0, x - 1); i <= std::min(size - 1, x + 1); ++i) {
                        const size_t beside = size_t(j) * size_t(size) + size_t(i);
                        if (!covered->at(beside))
                            continue;
                        const uchar *from = image->constScanLine(j) + 4 * i;
                        red += from[0], green += from[1], blue += from[2], alpha += from[3], ++count;
                    }
                if (count == 0)
                    continue;
                uchar *to = row + 4 * x;
                to[0] = uchar(red / count), to[1] = uchar(green / count), to[2] = uchar(blue / count), to[3] = uchar(alpha / count);
                next[at] = 1;
            }
        }
        *covered = std::move(next);
    }
}

// The picture maker as it was: every triangle at every texel. Kept here so the
// fast raster can be checked byte for byte, and not used by the window.
struct SlowPictures {
    QImage color, roughness, metallic, emission, normal;
};
SlowPictures slowPictures(const SceneObject &object, const QVector<QVector<QVector2D>> &coordinates, int size) {
    SlowPictures made;
    const PolyMesh mesh = drawnMesh(object);
    const Shading shading = drawnShading(object);
    const Mesh triangles = triangulate(mesh, shading, coordinates);
    const VaryCorners corners = VaryCorners::of(mesh, triangles, shading, object.material.vary.made(), VaryStance::of(object, mesh));
    const VaryStance stance = VaryStance::of(object, mesh);
    const bool bump = object.material.vary.made().bumps;
    made.color = QImage(size, size, QImage::Format_RGBA8888);
    made.roughness = QImage(size, size, QImage::Format_RGBA8888);
    made.metallic = QImage(size, size, QImage::Format_RGBA8888);
    made.emission = QImage(size, size, QImage::Format_RGBA8888);
    made.normal = QImage(size, size, QImage::Format_RGBA8888);
    made.color.fill(Qt::black);
    made.roughness.fill(Qt::black);
    made.metallic.fill(Qt::black);
    made.emission.fill(Qt::black);
    made.normal.fill(QColor(128, 128, 255));
    std::vector<char> covered(size_t(size) * size_t(size), 0);
    std::vector<float> glowLight(size_t(size) * size_t(size) * 3, 0);
    float most = 0;
    const QVector3D base = object.color.isValid() ? QVector3D(linearOf(object.color.redF()), linearOf(object.color.greenF()), linearOf(object.color.blueF()))
                                                   : QVector3D(0.5f, 0.5f, 0.5f);
    for (int y = 0; y < size; ++y) {
        uchar *colorRow = made.color.scanLine(y);
        uchar *roughRow = made.roughness.scanLine(y);
        uchar *metalRow = made.metallic.scanLine(y);
        uchar *normalRow = made.normal.scanLine(y);
        for (int x = 0; x < size; ++x) {
            const TexelHit hit = texelHit(triangles, size, x, y);
            if (hit.triangle < 0)
                continue;
            const quint32 *corner = &triangles.indices[3 * hit.triangle];
            const float w = 1 - hit.along - hit.up;
            vary::Look look;
            look.color[0] = base.x(), look.color[1] = base.y(), look.color[2] = base.z();
            look.roughness = object.material.roughness;
            look.metallic = object.material.metallic;
            look.emission = object.material.emission;
            vary::run(object.material.vary.made().steps, varyInputs(corners, hit.triangle, hit.along, hit.up, stance), &look);
            const QVector3D n0 = triangles.normals[corner[0]], n1 = triangles.normals[corner[1]], n2 = triangles.normals[corner[2]];
            QVector3D geometric = n0 * w + n1 * hit.along + n2 * hit.up;
            if (geometric.lengthSquared() > 0)
                geometric.normalize();
            else
                geometric = {0, 1, 0};
            QVector3D bumpedNormal = geometric;
            if (bump) {
                const QVector3D a = triangles.positions[corner[0]], across = triangles.positions[corner[1]] - a, alongEdge = triangles.positions[corner[2]] - a;
                const QVector3D scale = stance.scale;
                const auto scene = [&](QVector3D v) { return QVector3D(v.x() * scale.x(), v.y() * scale.y(), v.z() * scale.z()); };
                const auto objectSpace = [&](QVector3D v) {
                    const QVector3D back(v.x() * scale.x(), v.y() * scale.y(), v.z() * scale.z());
                    const float length = back.length();
                    return length > 0 ? back / length : geometric;
                };
                QVector3D sceneN(geometric.x() / (scale.x() == 0 ? 1 : scale.x()), geometric.y() / (scale.y() == 0 ? 1 : scale.y()),
                                 geometric.z() / (scale.z() == 0 ? 1 : scale.z()));
                if (sceneN.lengthSquared() > 0)
                    sceneN.normalize();
                bumpedNormal = objectSpace(bumped(sceneN, scene(across), scene(alongEdge), look.height));
            }
            const QVector3D tangent = triangles.tangents.value(corner[0]) * w + triangles.tangents.value(corner[1]) * hit.along
                + triangles.tangents.value(corner[2]) * hit.up;
            const QVector3D binormal = triangles.binormals.value(corner[0]) * w + triangles.binormals.value(corner[1]) * hit.along
                + triangles.binormals.value(corner[2]) * hit.up;
            const QVector3D encoded = inTangents(tangent, binormal, geometric, bumpedNormal);
            most = std::max(most, look.emission);
            const size_t at = size_t(y) * size_t(size) + size_t(x);
            glowLight[at * 3] = look.color[0] * look.emission;
            glowLight[at * 3 + 1] = look.color[1] * look.emission;
            glowLight[at * 3 + 2] = look.color[2] * look.emission;
            covered[at] = 1;
            uchar *to = colorRow + 4 * x;
            to[0] = uchar(byteOf(srgbOf(look.color[0]))), to[1] = uchar(byteOf(srgbOf(look.color[1]))), to[2] = uchar(byteOf(srgbOf(look.color[2])));
            to[3] = 255;
            const auto grey = [](uchar *dest, float value) {
                const int byte = byteOf(value);
                dest[0] = dest[1] = dest[2] = uchar(byte), dest[3] = 255;
            };
            grey(roughRow + 4 * x, look.roughness);
            grey(metalRow + 4 * x, look.metallic);
            made.emission.scanLine(y)[4 * x + 3] = 255;
            normalRow[4 * x] = uchar(byteOf(encoded.x() * 0.5f + 0.5f));
            normalRow[4 * x + 1] = uchar(byteOf(encoded.y() * 0.5f + 0.5f));
            normalRow[4 * x + 2] = uchar(byteOf(encoded.z() * 0.5f + 0.5f));
            normalRow[4 * x + 3] = 255;
        }
    }
    if (most > 1e-6f) {
        for (int y = 0; y < size; ++y) {
            uchar *row = made.emission.scanLine(y);
            for (int x = 0; x < size; ++x) {
                const size_t at = size_t(y) * size_t(size) + size_t(x);
                if (!covered[at])
                    continue;
                const float *light = &glowLight[at * 3];
                row[4 * x] = uchar(byteOf(srgbOf(light[0] / most)));
                row[4 * x + 1] = uchar(byteOf(srgbOf(light[1] / most)));
                row[4 * x + 2] = uchar(byteOf(srgbOf(light[2] / most)));
                row[4 * x + 3] = 255;
            }
        }
    }
    const std::vector<char> written = covered;
    fillOutward(&made.color, &covered, 2);
    const auto dilate = [&](QImage *image) {
        std::vector<char> there = written;
        fillOutward(image, &there, 2);
    };
    dilate(&made.roughness);
    dilate(&made.metallic);
    dilate(&made.emission);
    dilate(&made.normal);
    // One number each, as the card holds them.
    for (QImage *image : {&made.roughness, &made.metallic})
        *image = image->convertToFormat(QImage::Format_Grayscale8);
    return made;
}

QString firstDiffer(const QImage &got, const QImage &want, const std::vector<char> &keep = {}) {
    if (got.size() != want.size() || got.format() != want.format())
        return QString("size %1x%2 and %3x%4").arg(got.width()).arg(got.height()).arg(want.width()).arg(want.height());
    const int step = got.format() == QImage::Format_Grayscale8 ? 1 : 4;
    for (int y = 0; y < got.height(); ++y)
        for (int x = 0; x < got.width(); ++x) {
            if (!keep.empty() && !keep[size_t(y) * size_t(got.width()) + size_t(x)])
                continue;
            const uchar *a = got.constScanLine(y) + step * x, *b = want.constScanLine(y) + step * x;
            if (std::memcmp(a, b, size_t(step)) != 0)
                return QString("%1,%2 is %3,%4,%5,%6 not %7,%8,%9,%10")
                    .arg(x)
                    .arg(y)
                    .arg(a[0])
                    .arg(step > 1 ? a[1] : a[0])
                    .arg(step > 1 ? a[2] : a[0])
                    .arg(step > 1 ? a[3] : 255)
                    .arg(b[0])
                    .arg(step > 1 ? b[1] : b[0])
                    .arg(step > 1 ? b[2] : b[0])
                    .arg(step > 1 ? b[3] : 255);
        }
    return {};
}

// Island texels and the two rings the slow copy fills. Further out, the
// picture is filled from coarser copies and the slow copy is still black.
std::vector<char> differNearIslands(const Mesh &triangles, int size) {
    std::vector<char> inside(size_t(size) * size_t(size), 0);
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
            if (texelHit(triangles, size, x, y).triangle >= 0)
                inside[size_t(y) * size_t(size) + size_t(x)] = 1;
    std::vector<char> near(inside.size(), 0);
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
            for (int j = -2; j <= 2 && !near[size_t(y) * size_t(size) + size_t(x)]; ++j)
                for (int i = -2; i <= 2; ++i) {
                    const int xx = x + i, yy = y + j;
                    if (xx >= 0 && yy >= 0 && xx < size && yy < size && inside[size_t(yy) * size_t(size) + size_t(xx)])
                        near[size_t(y) * size_t(size) + size_t(x)] = 1;
                }
    return near;
}

// The old corner hunt, so a test can see it would have picked the wrong texel.
QVector2D huntedUv(const PolyMesh &mesh, const Mesh &triangles, const QVector<QVector<QVector2D>> &tiling, int triangle, float w, float along, float up) {
    const int face = triangles.faceOf.value(triangle);
    if (face < 0 || face >= tiling.size())
        return {};
    const Face corners = mesh.faces[face];
    const quint32 *index = &triangles.indices[3 * triangle];
    int which[3] = {0, 0, 0};
    for (int k = 0; k < 3; ++k) {
        const QVector3D point = triangles.positions[index[k]];
        for (int c = 0; c < corners.size(); ++c)
            if ((mesh.vertices[corners[c]] - point).lengthSquared() < 1e-10f) {
                which[k] = c;
                break;
            }
    }
    if (which[0] >= tiling[face].size() || which[1] >= tiling[face].size() || which[2] >= tiling[face].size())
        return {};
    return tiling[face][which[0]] * w + tiling[face][which[1]] * along + tiling[face][which[2]] * up;
}

void sampleSrgb(const QImage &image, float u, float v, float *rgb) {
    const int w = image.width(), h = image.height();
    const auto within = [](float t) { return t - std::floor(t); };
    const float x = within(u) * float(w) - 0.5f, y = (1 - within(v)) * float(h) - 0.5f;
    const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
    const float fx = x - x0, fy = y - y0;
    float a[4][3];
    const int xs[2] = {x0, x0 + 1}, ys[2] = {y0, y0 + 1};
    for (int j = 0; j < 2; ++j)
        for (int i = 0; i < 2; ++i) {
            const int px = (xs[i] % w + w) % w, py = (ys[j] % h + h) % h;
            const uchar *p = image.constScanLine(py) + 4 * px;
            for (int c = 0; c < 3; ++c)
                a[j * 2 + i][c] = linearOf(p[c] / 255.0f);
        }
    for (int c = 0; c < 3; ++c)
        rgb[c] = (a[0][c] * (1 - fx) + a[1][c] * fx) * (1 - fy) + (a[2][c] * (1 - fx) + a[3][c] * fx) * fy;
}
PolyMesh noisyTerrain(int n) {
    PolyMesh mesh;
    mesh.vertices.reserve((n + 1) * (n + 1));
    for (int z = 0; z <= n; ++z)
        for (int x = 0; x <= n; ++x) {
            const float fx = (x / float(n) - 0.5f) * 8, fz = (z / float(n) - 0.5f) * 8;
            const float h = 0.55f * std::sin(fx * 1.7f) + 0.35f * std::sin(fz * 2.1f + 0.4f) + 0.2f * std::sin((fx + fz) * 3.3f);
            mesh.vertices << QVector3D(fx, h, fz);
        }
    for (int z = 0; z < n; ++z)
        for (int x = 0; x < n; ++x) {
            const int i = z * (n + 1) + x;
            mesh.faces << QVector<int>{i, i + 1, i + n + 2, i + n + 1};
        }
    return mesh;
}

// A tight coil: faces that look one way still land on the next turn.
PolyMesh helixMesh() {
    QVector<QPointF> profile;
    for (int i = 0; i < 8; ++i) {
        const float a = 2 * 3.14159265f * i / 8;
        profile << QPointF(0.16 * std::cos(a), 0.16 * std::sin(a));
    }
    QVector<QVector3D> path;
    const int steps = 72;
    for (int i = 0; i <= steps; ++i) {
        const float t = i / float(steps), ang = t * 6 * 3.14159265f;
        path << QVector3D(std::cos(ang) * 0.45f, t * 0.18f, std::sin(ang) * 0.45f);
    }
    return sweep(profile, path).mesh;
}

bool sameLayout(const QVector<QVector<QVector2D>> &a, const QVector<QVector<QVector2D>> &b) {
    if (a.size() != b.size())
        return false;
    for (int f = 0; f < a.size(); ++f) {
        if (a[f].size() != b[f].size())
            return false;
        for (int c = 0; c < a[f].size(); ++c)
            if (a[f][c].x() != b[f][c].x() || a[f][c].y() != b[f][c].y())
                return false;
    }
    return true;
}

QSet<quint64> neighbourPairs(const PolyMesh &mesh) {
    struct Side {
        int a, b, face;
    };
    std::vector<Side> sides;
    for (int f = 0; f < mesh.faces.size(); ++f)
        for (int c = 0; c < mesh.faces[f].size(); ++c) {
            const int u = mesh.faces[f][c], v = mesh.faces[f][(c + 1) % mesh.faces[f].size()];
            sides.push_back({std::min(u, v), std::max(u, v), f});
        }
    std::sort(sides.begin(), sides.end(), [](const Side &x, const Side &y) {
        return x.a != y.a ? x.a < y.a : x.b != y.b ? x.b < y.b : x.face < y.face;
    });
    QSet<quint64> pairs;
    for (size_t i = 0; i < sides.size();) {
        size_t j = i + 1;
        while (j < sides.size() && sides[j].a == sides[i].a && sides[j].b == sides[i].b)
            ++j;
        for (size_t p = i; p < j; ++p)
            for (size_t q = p + 1; q < j; ++q) {
                int a = sides[p].face, b = sides[q].face;
                if (a > b)
                    std::swap(a, b);
                pairs.insert(quint64(quint32(a)) << 32 | quint32(b));
            }
        i = j;
    }
    return pairs;
}

// A texel centre strictly inside two faces that do not share an edge.
QString sharedTexel(const PolyMesh &mesh, const QVector<QVector<QVector2D>> &uv, int size) {
    if (uv.size() != mesh.faces.size())
        return QStringLiteral("coordinates do not match the faces");
    const QSet<quint64> pairs = neighbourPairs(mesh);
    const auto neighbours = [&](int a, int b) {
        if (a > b)
            std::swap(a, b);
        return a != b && pairs.contains(quint64(quint32(a)) << 32 | quint32(b));
    };
    std::vector<int> owner(size_t(size) * size_t(size), -1);
    int looked = 0;
    for (int f = 0; f < mesh.faces.size(); ++f) {
        if (uv[f].size() != mesh.faces[f].size())
            return QStringLiteral("a face has the wrong number of coordinates");
        for (const auto &cut : faceTriangles(mesh, f)) {
            int at[3];
            bool found = true;
            for (int k = 0; k < 3; ++k) {
                at[k] = int(mesh.faces[f].indexOf(cut[size_t(k)]));
                found = found && at[k] >= 0;
            }
            if (!found)
                continue;
            const QVector2D p[3] = {uv[f][at[0]], uv[f][at[1]], uv[f][at[2]]};
            const float minU = std::min({p[0].x(), p[1].x(), p[2].x()}), maxU = std::max({p[0].x(), p[1].x(), p[2].x()});
            const float minV = std::min({p[0].y(), p[1].y(), p[2].y()}), maxV = std::max({p[0].y(), p[1].y(), p[2].y()});
            const int x0 = std::max(0, int(std::floor(minU * size - 1))), x1 = std::min(size - 1, int(std::ceil(maxU * size)));
            const int y0 = std::max(0, int(std::floor((1 - maxV) * size - 1))), y1 = std::min(size - 1, int(std::ceil((1 - minV) * size)));
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x) {
                    const float u = (x + 0.5f) / float(size), v = 1.0f - (y + 0.5f) / float(size);
                    float along = 0, up = 0;
                    if (!barycentric(p[0], p[1], p[2], u, v, &along, &up))
                        continue;
                    if (std::min({along, up, 1 - along - up}) <= 0.002f)
                        continue;
                    int &held = owner[size_t(y) * size_t(size) + size_t(x)];
                    if (held < 0) {
                        held = f;
                        ++looked;
                    } else if (held != f && !neighbours(held, f)) {
                        return QString("texel %1,%2 is in faces %3 and %4").arg(x).arg(y).arg(held).arg(f);
                    }
                }
        }
    }
    return looked > 0 ? QString() : QStringLiteral("no texel was claimed");
}

QString stretchFault(const PolyMesh &mesh, const QVector<QVector<QVector2D>> &uv) {
    double least = 1e300, most = 0;
    int counted = 0;
    for (int f = 0; f < mesh.faces.size(); ++f) {
        const Face face = mesh.faces[f];
        if (f >= uv.size() || uv[f].size() != face.size())
            return QStringLiteral("coordinates do not match the faces");
        for (int c = 0; c < face.size(); ++c) {
            const int next = (c + 1) % face.size();
            if (face[c] < 0 || face[next] < 0 || face[c] >= mesh.vertices.size() || face[next] >= mesh.vertices.size())
                continue;
            const float world = (mesh.vertices[face[next]] - mesh.vertices[face[c]]).length();
            if (!(world > 1e-5f))
                continue;
            const float rate = (uv[f][next] - uv[f][c]).length() / world;
            if (!std::isfinite(rate))
                return QStringLiteral("a scale is not finite");
            least = std::min(least, double(rate));
            most = std::max(most, double(rate));
            ++counted;
        }
    }
    if (counted < 3 || !(most > 0))
        return QStringLiteral("no edges to measure");
    const double ratio = least / most;
    if (ratio < 0.4)
        return QString("least texels per length is %1 of the most").arg(ratio, 0, 'f', 3);
    return {};
}

} // namespace

class VaryTests : public QObject {
    Q_OBJECT

private slots:
    // One formula in two ways: its steps by the machine every render has, in
    // small numbers, and itself, in large ones.
    void stepsSayWhatTheFormulaDoes() {
        QRandomGenerator chance(20261226);
        int made = 0, compared = 0, without = 0, held = 0, lost = 0;
        for (int n = 0; n < 6000; ++n) {
            const QString text = some(chance, 1 + n % 4);
            Formula formula;
            QString why;
            QVERIFY2(Formula::read(text, &formula, &why), qPrintable(text + ": " + why));
            QVector<int> inputs;
            for (const QString &name : formula.names())
                inputs << inputOf(name);
            QVector<vary::Step> steps;
            if (!vary::addSteps(formula, inputs, &steps)) {
                ++held;
                continue;
            }
            ++made;
            for (int spot = 0; spot < 12; ++spot) {
                vary::Inputs at{};
                for (int i = 0; i < 3; ++i)
                    at[size_t(i)].v = spot == 0 ? 0 : float(chance.bounded(6.0) - 3);
                at[vary::Height].v = spot == 1 ? 0 : float(chance.bounded(1.0));
                at[vary::Up].v = spot == 2 ? 1 : float(chance.bounded(2.0) - 1);
                at[vary::Object].v = float(chance.bounded(1 << 9));
                at[vary::firstPainted].v = spot == 3 ? 0 : float(chance.bounded(1.0));
                const auto value = [&](double by, bool *missing) {
                    QVector<double> values;
                    for (int input : std::as_const(inputs))
                        values << double(at[size_t(input)].v) * (1 + by) + by;
                    return formula.materialValue(values.constData(), missing);
                };
                bool none = false, gone = false;
                const double wanted = value(0, &none);
                QVERIFY2(std::isfinite(wanted) && std::abs(wanted) <= vary::most, qPrintable(text));
                const vary::Changing got = vary::number(steps, at, &gone);
                QVERIFY2(std::isfinite(got.v) && std::isfinite(got.s) && std::isfinite(got.t) && std::abs(got.v) <= float(vary::most), qPrintable(text));
                // Where a hair's breadth makes another number of it, small and
                // large numbers may well disagree.
                const double loose = 2e-3 * std::max(1.0, std::abs(wanted));
                bool other = false;
                double shift = 0;
                for (double by : {1e-6, -1e-6, 1e-5, -1e-5}) {
                    bool there = false;
                    shift = std::max(shift, std::abs(value(by, &there) - wanted));
                    other = other || there != none;
                }
                if (shift > loose / 4 || other)
                    continue;
                ++compared;
                without += none;
                // Small numbers lose what is beside a huge one, so a few of those with
                // both come out otherwise, as "1e15 + z - 1e15" does.
                if (std::abs(got.v - wanted) > loose && text.contains("1e20")) {
                    ++lost;
                    continue;
                }
                QVERIFY2(std::abs(got.v - wanted) <= loose, qPrintable(QString("%1 is %2 and not %3").arg(text).arg(got.v).arg(wanted)));
            }
        }
        qInfo("%d formulas, %d places compared, %d of them with no number, %d formulas that hold too much, %d places lost beside huge numbers", made, compared, without, held, lost);
        QVERIFY(lost < compared / 200);
        QVERIFY(made > 5000 && compared > 30000 && without > 1000);
    }

    // A sum of noises is a step each, as each step takes the graphics card time.
    void takesFewSteps() {
        const auto stepsOf = [](const QString &text) {
            Formula formula;
            QString why;
            QVector<vary::Step> steps;
            QVector<int> inputs;
            if (Formula::read(text, &formula, &why))
                for (const QString &name : formula.names())
                    inputs << inputOf(name);
            vary::addSteps(formula, inputs, &steps);
            return steps.size();
        };
        QCOMPARE(stepsOf("noise(x*2, y*2, z*2) + 0.5 * noise(x*4, y*4, z*4) + 0.25 * noise(x*8, y*8, z*8)"), 3);
        QCOMPARE(stepsOf("smooth(0.5, 0.8, up + 0.2 * noise(x*8, y*8, z*8))"), 3);
        QCOMPARE(stepsOf("0.5"), 1);
    }

    // The slopes that bumps are made of, against the difference of two places.
    void slopesAreRight() {
        for (const char *text : {"noise(x*3, y*2, z*5)", "noise(x + 2*y, z, 1) * x", "smooth(0.2, 0.9, height)", "sin(x*90) * y / (z + 5)", "sqrt(x*x + y*y)", "x^2 * 0.5 - y^3",
                                 "noise(noise(x*2) + y, z)", "mix(x, y, height)", "atan(x, y)", "exp(-x*x)", "max(x, 0.3*y)", "x % 0.7"}) {
            Formula formula;
            QString why;
            QVERIFY2(Formula::read(text, &formula, &why), qPrintable(why));
            QVector<int> inputs;
            for (const QString &name : formula.names())
                inputs << inputOf(name);
            QVector<vary::Step> steps;
            QVERIFY(vary::addSteps(formula, inputs, &steps));
            for (int spot = 0; spot < 20; ++spot) {
                vary::Inputs at{};
                const float base[4] = {0.31f + 0.13f * spot, 1.27f - 0.11f * spot, 0.83f + 0.07f * spot, 0.03f * spot + 0.21f};
                const float way[4] = {0.7f, -0.4f, 0.5f, 0.2f};
                for (int i = 0; i < 4; ++i)
                    at[size_t(i)] = {base[i], way[i], -way[3 - i]};
                const vary::Changing got = vary::number(steps, at);
                const auto along = [&](double by, bool second) {
                    QVector<double> values;
                    for (int input : std::as_const(inputs))
                        values << double(at[size_t(input)].v) + by * double(second ? at[size_t(input)].t : at[size_t(input)].s);
                    return formula.materialValue(values.constData());
                };
                constexpr double h = 1e-3;
                for (bool second : {false, true}) {
                    const double wanted = (along(h, second) - along(-h, second)) / (2 * h), near = (along(h, second) - along(0, second)) / h;
                    if (std::abs(wanted - near) > 0.05 * std::max(1.0, std::abs(wanted)))
                        continue; // A corner.
                    QVERIFY2(std::abs((second ? got.t : got.s) - wanted) < 0.03 * std::max(1.0, std::abs(wanted)),
                             qPrintable(QString("%1: %2 and not %3").arg(text).arg(second ? got.t : got.s).arg(wanted)));
                }
            }
        }
    }

    void refusesWhatIsWrong_data() {
        QTest::addColumn<QString>("vary");
        QTest::addColumn<QString>("said");
        const QVector<QPair<QString, QString>> all{
            {"[{'color': 'red'}]", "vary[0].color: must be a colour"},
            {"[{'where': 'up'}]", "changes nothing"},
            {"[{'where': 'edge(up)', 'color': '#ffffff'}]", "edge takes one plain number above 0"},
            {"[{'where': 'hollow()', 'color': '#ffffff'}]", "vary[0].where"},
            {"[{'where': 'edge(0)', 'color': '#ffffff'}]", "above 0"},
            {"[{'where': 'edge(0.1, 2)', 'color': '#ffffff'}]", "one plain number"},
            {"[{'where': 'edge(0.00001)', 'color': '#ffffff'}]", "must be from 0.0001"},
            {"[{'where': 'corner(0.1)', 'color': '#ffffff'}]", "there are edge, hollow"},
            {"[{'roughness': 'edge(1)+edge(2)+edge(3)+edge(4)+edge(5)+edge(6)+edge(7)+edge(8)+edge(9)'}]", "one for each width"},
            {"[{'wher': 'up', 'color': '#ffffff'}]", "\"where\""},
            {"[{'color': '#ffffff'}, {'where': 'up +', 'color': '#ffffff'}]", "vary[1].where"},
            {"[{'ramp': [[0, '#ffffff']]}]", "\"along\""},
            {"[{'along': 'x', 'color': '#ffffff'}]", "there is none"},
            {"[{'along': 'x', 'ramp': [[1, '#ffffff'], [0, '#000000']]}]", "rising order"},
            {"[{'color': '#ffffff', 'along': 'x', 'ramp': [[0, '#ffffff']]}]", "not both"},
            {"[{'roughness': 1.5}]", "from 0 to 1"},
            {"[{'color': '#ffffff'},{'color': '#ffffff'},{'color': '#ffffff'},{'color': '#ffffff'},{'color': '#ffffff'},{'color': '#ffffff'},{'color': '#ffffff'},{'color': '#ffffff'},"
             "{'color': '#ffffff'}]",
             "the most is 8"},
            {"[{'roughness': 'a1+a2+a3+a4+a5+a6+a7+a8+a9'}]", "8 painted numbers"},
            {QString("[{'roughness': '%1'}]").arg(QString("noise(x*3,y,z)+").repeated(60) + "1"), "fewer noises"},
            {"'mossy'", "a list of layers"}};
        int n = 0;
        for (const auto &[vary, said] : all)
            QTest::addRow("%d", n++) << vary << said;
    }
    void refusesWhatIsWrong() {
        QFETCH(QString, vary);
        QFETCH(QString, said);
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A'}]"), QString());
        const QString why = tried(backend, QString("[{'op': 'set', 'object': 'A', 'vary': %1}]").arg(vary));
        QVERIFY2(why.contains(said), qPrintable(why));
        QVERIFY(!backend.objects().last().material.vary.isSet());
    }

    void isKeptWithTheMaterial() {
        QTemporaryDir folder;
        const QString path = folder.filePath("a.omablend");
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'vary': [{'where': 'up', 'color': '#ffffff', 'bump': 0.01}]},"
                                " {'op': 'paint', 'object': 'A', 'material': 'Top', 'faces': 'top', 'vary': [{'roughness': 'height'}]},"
                                " {'op': 'duplicate', 'object': 'A', 'name': 'B'}]"),
                 QString());
        const auto named = [&](const Backend &scene, const QString &name) {
            for (const SceneObject &object : scene.objects())
                if (object.name == name)
                    return object;
            return SceneObject();
        };
        QCOMPARE(named(backend, "A").material.vary.made().layers, 1);
        QVERIFY(named(backend, "A").material.vary.made().bumps);
        QCOMPARE(named(backend, "B").material, named(backend, "A").material);
        QCOMPARE(named(backend, "A").parts.first().material.vary.json(), list("[{'roughness': 'height'}]"));
        QVERIFY(backend.saveAs(path));
        Backend again;
        QVERIFY(again.open(path));
        QCOMPARE(named(again, "A").material, named(backend, "A").material);
        QCOMPARE(named(again, "A").parts, named(backend, "A").parts);
        QCOMPARE(tried(again, "[{'op': 'set', 'object': 'A', 'vary': null}]"), QString());
        QVERIFY(!named(again, "A").material.vary.isSet());
        again.undo();
        QVERIFY(named(again, "A").material.vary.isSet());
        // Nothing else has a word of it.
        QVERIFY(tried(again, "[{'op': 'add', 'kind': 'sun', 'name': 'S', 'vary': [{'color': '#ffffff'}]}]").contains("vary"));
    }

    void warnsOfWhatDoesNothing() {
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'vary': [{'where': 'up - 1', 'color': '#ffffff'}, {'where': 'up', 'color': '#000000'},"
                                " {'roughness': 'heigth + 1/(x*0)'}, {'color': {'attribute': 'tint'}}]}]"),
                 QString());
        const QString said = varyFaults(backend.objects().last()).join('\n');
        QVERIFY2(said.contains("vary[0] is hardly to be seen") && !said.contains("vary[1] is"), qPrintable(said));
        QVERIFY2(said.contains("\"heigth\"") && said.contains("height"), qPrintable(said));
        QVERIFY2(said.contains("painted as \"tint\"") && said.contains("divides by zero"), qPrintable(said));
        QCOMPARE(tried(backend, "[{'op': 'set', 'object': 'A', 'vary': [{'where': 'up', 'color': '#ffffff'}]}]"), QString());
        QCOMPARE(varyFaults(backend.objects().last()), QStringList());
    }

    // Noise isn't the same in a recipe and in a material, which is told where both are.
    void tellsNoiseApart() {
        const auto notes = [&](const QString &more) {
            Backend backend;
            const QString wrong = tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', " + more + "}]");
            if (!wrong.isEmpty())
                return wrong;
            return QString::fromUtf8(QJsonDocument(describing::modifiersJson(backend.objects(), backend.objects().last())).toJson()).contains("other numbers here") ? QString("told") : QString("quiet");
        };
        const QString bumpy = "'modifiers': [{'type': 'recipe', 'recipe': {'name': 'Bumpy', 'nodes': {'all': {'node': 'move', 'of': 'base', 'by': [0, '0.1 * noise(1.3, 2.4)', 0]}}, 'result': 'all'}}]";
        QCOMPARE(notes(bumpy + ", 'vary': [{'roughness': 'noise(x, y, z)'}]"), QString("told"));
        QCOMPARE(notes(bumpy + ", 'vary': [{'roughness': 'up'}]"), QString("quiet"));
        QCOMPARE(notes("'vary': [{'roughness': 'noise(x, y, z)'}]"), QString("quiet"));
    }

    // It goes by the object as it is without its animation.
    void staysInPlace() {
        SceneObject rock;
        rock.rotation = {0, 0, 90};
        rock.scale = {2, 3, 4};
        const VaryStance lying = VaryStance::of(rock, {});
        QVERIFY((lying.up - QVector3D(1, 0, 0)).length() < 1e-5f);
        SceneObject tumbling = rock;
        tumbling.rested = true, tumbling.restRotation = rock.rotation, tumbling.restScale = rock.scale;
        tumbling.rotation = {40, 10, 200}, tumbling.scale = {1, 1, 1};
        QVERIFY(VaryStance::of(tumbling, {}) == lying);
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'rotation': [0, 0, 90], 'vary': [{'where': 'up', 'color': '#ffffff'}]},"
                                " {'op': 'key', 'object': 'A', 'channel': 'rotation', 'keys': [{'frame': 1, 'value': [0, 0, 90]}, {'frame': 20, 'value': [0, 0, 180]}]}]"),
                 QString());
        for (int frame : {1, 12, 20}) {
            backend.setCurrentFrame(frame);
            QVERIFY((VaryStance::of(backend.objects().last()).up - QVector3D(1, 0, 0)).length() < 1e-4f);
        }
    }

    // No other program knows the formulas, which every kind of file says.
    // Pictures would hold still what changes over time, so a file that has the change
    // gets that and says what it lacks. A file without materials has neither.
    void exportsSayItIsLeftOut() {
        QTemporaryDir folder;
        const QString path = folder.filePath("a.omablend");
        const auto left = [&](const char *kind) {
            QProcess run;
            run.start(OMABLEND, {"export", path, folder.filePath(QString("a.") + kind), "--json"});
            run.waitForFinished(60000);
            QString said = run.exitCode() == 0 ? QString() : QString("failed");
            for (const QJsonValue &one : QJsonDocument::fromJson(run.readAllStandardOutput()).object()["leftOut"].toArray())
                said += one.toString() + '\n';
            return said;
        };
        const auto says = [](const QString &said) { return said.contains("varies by formulas") && said.contains("\"Mossy\"") && !said.contains("\"Even\""); };
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Mossy', 'vary': [{'where': 'up', 'color': '#ffffff'}]}, {'op': 'add', 'kind': 'cube', 'name': 'Even'}]"), QString());
        QVERIFY(backend.saveAs(path));
        for (const char *kind : {"glb", "usda", "usdz", "obj"})
            QCOMPARE(kind + left(kind), QString(kind));
        QVERIFY2(says(left("stl")), qPrintable(left("stl")));
        QCOMPARE(tried(backend, "[{'op': 'key', 'object': 'Mossy', 'channel': 'color', 'frame': 1, 'value': '#ff0000'}, {'op': 'key', 'object': 'Mossy', 'channel': 'color', 'frame': 20, 'value': '#00ff00'}]"), QString());
        QVERIFY(backend.save());
        QVERIFY2(says(left("usda")), qPrintable(left("usda")));
        QVERIFY2(!left("glb").contains("varies by formulas"), qPrintable(left("glb")));
    }

    // Other programs repeat a picture and show it from afar, where what lies at one
    // edge is mixed with what lies at the other: nothing is laid against an edge.
    void picturesForFilesHaveABorder() {
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cylinder', 'name': 'Pipe', 'scale': [0.7, 2.4, 0.7], 'vary': [{'where': '(y * 3 + 9) % 1 < 0.5', 'color': '#d02020'}]}]"), QString());
        const VaryScene scene = varyPicturesForFile(backend.objects(), {{backend.objects()[0].id, 512}});
        QCOMPARE(scene.draws.size(), 1);
        const QVector<QVector<QVector2D>> laid = coordinatesOf(scene.draws[0].layout);
        QVERIFY(!laid.isEmpty());
        float low = 1, high = 0;
        for (const QVector<QVector2D> &face : laid)
            for (const QVector2D &at : face)
                low = std::min({low, at.x(), at.y()}), high = std::max({high, at.x(), at.y()});
        QVERIFY2(low > 0.015f && high < 0.985f, qPrintable(QString("%1 to %2").arg(low).arg(high)));
    }

    // What varies has a shader of its own, which has to draw all else as the one for
    // plain things does: its glow and the halo, its glass, varnish and metal.
    void looksTheSameWhenNothingVaries() {
        QTemporaryDir folder;
        const auto drawn = [&](const QString &how, const QString &vary) {
            Backend backend;
            const QString path = folder.filePath(vary.isEmpty() ? "plain.omablend" : "varied.omablend"), picture = path + how + ".png";
            const QString wrong = tried(backend, QString("[{'op': 'add', 'kind': 'sphere', 'name': 'Metal', 'position': [-2.4, 0.5, 0], 'metallic': 1, 'roughness': 0.3%1},"
                                                         " {'op': 'add', 'kind': 'sphere', 'name': 'Coat', 'position': [-1.2, 0.5, 0], 'clearcoat': 1, 'roughness': 0.6, 'color': '#a02020'%1},"
                                                         " {'op': 'add', 'kind': 'cube', 'name': 'Glass', 'position': [0, 0.5, 0], 'transmission': 0.9, 'roughness': 0.1%1},"
                                                         " {'op': 'add', 'kind': 'cube', 'name': 'Behind', 'position': [0.2, 0.5, -1.4], 'color': '#20a040'%1},"
                                                         " {'op': 'add', 'kind': 'cube', 'name': 'Lamp', 'position': [1.5, 0.5, 0], 'emission': 2, 'color': '#ffa040'%1},"
                                                         " {'op': 'add', 'kind': 'camera', 'name': 'Eye', 'position': [0, 1.5, 5], 'lookAt': [0, 0.5, 0]},"
                                                         " {'op': 'add', 'kind': 'sun', 'name': 'S', 'rotation': [-50, 30, 0], 'strength': 1}]").arg(vary));
            if (!wrong.isEmpty() || !backend.saveAs(path))
                qWarning("%s", qPrintable(wrong));
            QProcess run;
            run.start(OMABLEND, QStringList{how, path, picture} + (how == "render" ? QStringList{"--size", "320x180"} : QStringList()));
            run.waitForFinished(120000);
            return QImage(picture).convertToFormat(QImage::Format_RGB32);
        };
        for (const char *how : {"render", "look"}) {
            const QImage plain = drawn(how, {}), varied = drawn(how, ", 'vary': [{'where': '0', 'roughness': 0.5}]");
            if (plain.isNull())
                SKIP_WITHOUT_GPU("There is no GPU renderer here.");
            QCOMPARE(varied.size(), plain.size());
            int apart = 0;
            for (int y = 0; y < plain.height(); ++y)
                for (int x = 0; x < plain.width(); ++x) {
                    const QRgb a = plain.pixel(x, y), b = varied.pixel(x, y);
                    apart = std::max({apart, std::abs(qRed(a) - qRed(b)), std::abs(qGreen(a) - qGreen(b)), std::abs(qBlue(a) - qBlue(b))});
                }
            QVERIFY2(apart <= 6, qPrintable(QString("%1: %2").arg(how).arg(apart)));
        }
    }

    // The same picture by following light and by the graphics card, of things that
    // vary in every way there is, one of them bent and one with a part.
    void quickAndTracedAgree() {
        QTemporaryDir folder;
        const QString path = folder.filePath("a.omablend");
        Backend backend;
        QCOMPARE(tried(backend,
                       "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'position': [-1.3, 0.5, 0], 'scale': [1, 1, 1], 'vary': [{'where': 'smooth(-0.3, 0.3, noise(x*3, y*3, z*3))', 'color': '#c03010'}]},"
                       " {'op': 'add', 'kind': 'cube', 'name': 'B', 'position': [0, 0.6, 0], 'rotation': [0, 0, 20], 'scale': [1, 1.2, 1], 'vary': [{'along': 'height', 'ramp': [[0, '#103080'], [1, '#f0e080']]},"
                       "  {'where': 'up > 0.5', 'color': '#ffffff'}]},"
                       " {'op': 'add', 'kind': 'sphere', 'name': 'C', 'position': [1.4, 0.5, 0], 'vary': [{'where': 'x * 4 % 1 < 0.5', 'color': '#208040'}, {'bump': '0.03 * noise(x*6, y*6, z*6)'}]},"
                       " {'op': 'add', 'kind': 'camera', 'name': 'Eye', 'position': [0, 2, 5], 'lookAt': [0, 0.5, 0]},"
                       " {'op': 'add', 'kind': 'sun', 'name': 'S', 'rotation': [-50, 30, 0], 'strength': 1}]"),
                 QString());
        QVERIFY(backend.saveAs(path));
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        const auto drawn = [&](const QStringList &more, const QString &name, const QString &inADraw = {}) {
            QProcess run;
            QProcessEnvironment around = QProcessEnvironment::systemEnvironment();
            if (!inADraw.isEmpty())
                around.insert("OMABLEND_VARY_DRAW", inADraw);
            run.setProcessEnvironment(around);
            run.start(OMABLEND, QStringList{"render", path, folder.filePath(name), "--size", "240x135"} + more);
            run.waitForFinished(120000);
            if (run.exitCode() != 0)
                qWarning("%s", run.readAllStandardError().constData());
            return QImage(folder.filePath(name)).convertToFormat(QImage::Format_RGB32);
        };
        const QImage quick = drawn({}, "quick.png");
        if (quick.isNull())
            SKIP_WITHOUT_GPU("There is no GPU renderer here.");
        const QImage traced = drawn({"--traced", "--samples", "64"}, "traced.png");
        QCOMPARE(traced.size(), quick.size());
        // Which hue each place has, whatever the light: near the same but at edges.
        int looked = 0, other = 0;
        for (int y = 0; y < quick.height(); ++y)
            for (int x = 0; x < quick.width(); ++x) {
                const QColor a = quick.pixelColor(x, y), b = traced.pixelColor(x, y);
                if (a.saturation() < 60 && b.saturation() < 60)
                    continue;
                ++looked;
                const auto hue = [](const QColor &c) { return QVector3D(c.redF(), c.greenF(), c.blueF()).normalized(); };
                other += (hue(a) - hue(b)).length() > 0.35f;
            }
        qInfo("%d of %d coloured places differ", other, looked);
        QVERIFY(looked > 1000);
        QVERIFY2(other < looked * 0.06, qPrintable(QString("%1 of %2").arg(other).arg(looked)));
    }

    // The pictures the quick render looks up, without drawing. A texel the
    // surface owns is the formula at that place; the margin is filled later
    // and is not this comparison. Stored bytes, not a drawn frame: software
    // drawing here makes no picture.
    void picturesFollowTheFormulas() {
        const QString vary = "[{'along': 'x', 'ramp': [[-0.5, '#103080'], [0.5, '#f0e080']]},"
                             " {'roughness': '0.2 + 0.6 * (z + 0.5)', 'metallic': '0.15 + 0.7 * (x + 0.5)',"
                             " 'emission': '0.5 + (x + 0.5)', 'bump': '0.2 * x + 0.15 * y'}]";
        int tilted = 0;
        for (const char *kind : {"cube", "sphere", "cylinder", "plane"}) {
            Backend backend;
            QCOMPARE(tried(backend, QString("[{'op': 'add', 'kind': '%1', 'name': 'A', 'vary': %2}]").arg(kind, vary)), QString());
            const SceneObject object = backend.objects().last();
            const QHash<int, int> pixels{{object.id, 64}};
            const VaryScene scene = varyPictures(backend.objects(), pixels);
            const VaryDraw *draw = scene.find(object.id, 0);
            QVERIFY2(draw && draw->pictures && !draw->colorImage.isNull(), qPrintable(draw ? draw->problem : QString(kind)));
            QCOMPARE(draw->colorImage.format(), QImage::Format_RGBA8888);
            const PolyMesh mesh = drawnMesh(object);
            const QVector<QVector<QVector2D>> coordinates = coordinatesOf(draw->layout);
            QCOMPARE(coordinates.size(), mesh.faces.size());
            const Shading shading = drawnShading(object);
            const Mesh triangles = triangulate(mesh, shading, coordinates);
            QVERIFY(!triangles.texcoords.isEmpty());
            QVERIFY(!triangles.tangents.isEmpty());
            const VaryCorners corners = VaryCorners::of(mesh, triangles, shading, object.material.vary.made(), VaryStance::of(object, mesh));
            const VaryStance stance = VaryStance::of(object, mesh);
            const int size = draw->colorImage.width();
            int looked = 0, moved = 0;
            const int base = byteOf(srgbOf(linearOf(object.color.redF())));
            for (int y = 0; y < size; ++y)
                for (int x = 0; x < size; ++x) {
                    const TexelHit hit = texelHit(triangles, size, x, y);
                    // Strictly inside, so the fill that grows the islands is not in this texel.
                    if (hit.triangle < 0 || hit.margin <= 0.002f)
                        continue;
                    bool tilt = false;
                    const QString wrong = disagreeAt(object, triangles, corners, stance, *draw, hit, x, y, &tilt);
                    QVERIFY2(wrong.isEmpty(), qPrintable(QString("%1 texel %2,%3: %4").arg(kind).arg(x).arg(y).arg(wrong)));
                    ++looked;
                    tilted += tilt;
                    moved += std::abs(int(texelBytes(draw->colorImage, x, y)[0]) - base) > 20;
                }
            qInfo("%s: %d texels", kind, looked);
            QVERIFY2(looked > 40, qPrintable(QString("%1 has %2").arg(kind).arg(looked)));
            QVERIFY2(moved > 8, qPrintable(QString("%1 colour did not leave the material").arg(kind)));
            QVERIFY(scene.bytes < VaryBudget::mostBytes);
            QVERIFY(scene.problems.isEmpty());
        }
        // A flat normal would agree even if the bump were never run.
        QVERIFY2(tilted > 20, qPrintable(QString::number(tilted)));
    }

    void noSeamOnACube() {
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'vary': [{'along': 'height', 'ramp': [[0, '#2040a0'], [1, '#f0e060']]}]}]"),
                 QString());
        const SceneObject object = backend.objects().last();
        const VaryScene scene = varyPictures(backend.objects(), QHash<int, int>{{object.id, 128}});
        const VaryDraw *draw = scene.find(object.id, 0);
        QVERIFY(draw && !draw->colorImage.isNull());
        // The whole square is filled, as the coarser copies do, so a mipmap
        // never reads the black the picture was cleared to. The ramp itself
        // is not black, and neither is a seam between islands.
        const QImage &image = draw->colorImage;
        int filled = 0, black = 0;
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x) {
                const QRgb here = image.pixel(x, y);
                if (qRed(here) + qGreen(here) + qBlue(here) > 20)
                    ++filled;
                else
                    ++black;
            }
        QVERIFY(filled > image.width() * 8);
        QVERIFY2(black == 0, qPrintable(QString("%1 black texels").arg(black)));
    }

    // What is held while the largest picture is made is beside the window's own, and
    // was over ten times as large as the picture.
    void largestPictureIsMadeInLittleMemory() {
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'vary': [{'where': 'smooth(-0.2, 0.4, noise(x*3, y*3, z*3))', 'color': '#c03010'}]}]"),
                 QString());
        const SceneObject one = backend.objects().last();
        const auto megabytes = [](const char *which) {
            QFile file("/proc/self/status");
            if (!file.open(QIODevice::ReadOnly))
                return -1;
            for (const QByteArray &line : file.readAll().split('\n'))
                if (line.startsWith(which))
                    return line.mid(int(std::strlen(which))).simplified().split(' ').first().toInt() / 1024;
            return -1;
        };
        // The most that was held so far is counted from here on.
        QFile peak("/proc/self/clear_refs");
        if (!peak.open(QIODevice::WriteOnly) || peak.write("5") != 1 || !peak.flush())
            QSKIP("The most memory held can't be counted afresh here.");
        const int before = megabytes("VmRSS:");
        const VaryScene made = varyPictures({one}, QHash<int, int>{{one.id, VaryBudget::maxSize}});
        const int most = megabytes("VmHWM:") - before;
        QCOMPARE(made.pictures, 1);
        QVERIFY2(made.bytes >= 64 << 20, qPrintable(QString::number(made.bytes)));
        qInfo() << "held" << most << "MB for a picture of" << made.bytes / (1 << 20) << "MB";
        QVERIFY2(most < 450, qPrintable(QString("%1 MB").arg(most)));
    }

    void thousandCopiesStayWithinTheLimit() {
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'vary': [{'where': 'smooth(-0.2, 0.4, noise(x*3, y*3, z*3))', 'color': '#c03010'}]}]"),
                 QString());
        const SceneObject one = backend.objects().last();
        QVector<SceneObject> copies;
        QHash<int, int> pixels;
        for (int i = 0; i < 1000; ++i) {
            SceneObject copy = one;
            copy.id = i + 1;
            copy.key = QString::number(i);
            copy.position.setX(i * 0.02f);
            copies << copy;
            pixels.insert(copy.id, 32);
        }
        const VaryScene shared = varyPictures(copies, pixels);
        QVERIFY2(shared.bytes <= VaryBudget::mostBytes, qPrintable(QString::number(shared.bytes)));
        QCOMPARE(shared.pictures, 1);
        QVERIFY(shared.problems.isEmpty());

        Backend tinted;
        QCOMPARE(tried(tinted, "[{'op': 'add', 'kind': 'cube', 'name': 'Post', 'vary': [{'along': 'random(object)', 'ramp': [[0, '#7a5230'], [1, '#a87848']]}]}]"),
                 QString());
        const SceneObject post = tinted.objects().last();
        QVector<SceneObject> posts;
        QHash<int, int> postPixels;
        for (int i = 0; i < 1000; ++i) {
            SceneObject copy = post;
            copy.id = i + 1;
            copy.key = QString::number(i + 1);
            posts << copy;
            postPixels.insert(copy.id, 64);
        }
        const VaryScene numbers = varyPictures(posts, postPixels);
        QCOMPARE(numbers.pictures, 0);
        QCOMPARE(numbers.bytes, qint64(0));
        QVERIFY(numbers.problems.isEmpty());
        int coloured = 0;
        QSet<QRgb> shades;
        for (const VaryDraw &draw : numbers.draws) {
            QVERIFY(draw.constant);
            QVERIFY(draw.setColor);
            shades.insert(draw.color.rgb());
            ++coloured;
        }
        QCOMPARE(coloured, 1000);
        QVERIFY(shades.size() > 10);
    }

    void changingANumberRefreshesThePicture() {
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'sphere', 'name': 'A', 'vary': [{'roughness': '0.2 + 0.1 * height'}]}]"), QString());
        const auto picture = [](const SceneObject &object) {
            return varyPictures(QVector<SceneObject>{object}, QHash<int, int>{{object.id, 32}}).find(object.id, 0)->roughnessImage;
        };
        const QImage first = picture(backend.objects().last());
        QCOMPARE(tried(backend, "[{'op': 'set', 'object': 'A', 'vary': [{'roughness': '0.8 + 0.1 * height'}]}]"), QString());
        const QImage second = picture(backend.objects().last());
        QVERIFY(!first.isNull() && !second.isNull());
        int apart = 0;
        for (int y = 0; y < first.height(); ++y)
            for (int x = 0; x < first.width(); ++x)
                apart = std::max(apart, std::abs(qRed(first.pixel(x, y)) - qRed(second.pixel(x, y))));
        QVERIFY2(apart > 40, qPrintable(QString::number(apart)));
    }

    void noFormulaReachesAShader() {
        QVERIFY(!QFile(QStringLiteral(":/vary.frag")).exists());
        QVERIFY(!QFile(QStringLiteral(":/vary.vert")).exists());
        QVERIFY(!QFile(QStringLiteral(":/varycopies.vert")).exists());
        QVERIFY(!QFile(QStringLiteral(":/varycoat.frag")).exists());
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'vary': [{'where': 'up', 'color': '#ffffff'}]}]"), QString());
        backend.prepareVaryPictures(QSize(64, 64));
        const QVariantMap vary = backend.data(backend.index(0), Backend::VaryRole).toMap();
        QVERIFY(!vary.contains("steps"));
        QVERIFY(!vary.contains("load"));
        QVERIFY(vary.value("pictures").toBool() || vary.value("constant").toBool() || vary.isEmpty());
    }

    // Texels the triangles do not cover, which the fill copies from their
    // neighbours. A cleared roughness is black and a cleared normal is
    // (128, 128, 255); either of those in the margin is the fill not reaching
    // that map. Colour is already filled, which is how the margin is known.
    void marginCopiesTheNeighbour() {
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'vary': [{'along': 'height', 'ramp': [[0, '#2040a0'], [1, '#f0e060']]},"
                                 " {'roughness': 0.62, 'metallic': 0.73, 'emission': 1.5, 'bump': '0.35 * y'}]}]"),
                 QString());
        const SceneObject object = backend.objects().last();
        const VaryScene scene = varyPictures(backend.objects(), QHash<int, int>{{object.id, 128}});
        const VaryDraw *draw = scene.find(object.id, 0);
        QVERIFY(draw && draw->pictures && !draw->colorImage.isNull() && !draw->roughnessImage.isNull() && !draw->metallicImage.isNull()
                && !draw->emissionImage.isNull() && !draw->normalImage.isNull());
        const PolyMesh mesh = drawnMesh(object);
        const Mesh triangles = triangulate(mesh, drawnShading(object), coordinatesOf(draw->layout));
        const int size = draw->colorImage.width();
        QVector<char> inside(size * size, 0);
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x)
                if (texelHit(triangles, size, x, y).triangle >= 0)
                    inside[y * size + x] = 1;
        const auto filled = [&](int x, int y) {
            const uchar *p = texelBytes(draw->colorImage, x, y);
            return p[0] + p[1] + p[2] > 24;
        };
        const auto flatNormal = [](const uchar *p) { return p[0] == 128 && p[1] == 128 && p[2] == 255; };
        int margin = 0, tilted = 0;
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x) {
                if (inside[y * size + x] || !filled(x, y))
                    continue;
                // Two rings of the fill reach two texels out, and a ring is the mean
                // of what is already there, so a margin stays inside what those
                // neighbours hold. A cleared map does not.
                int roughLo = 255, roughHi = 0, metalLo = 255, metalHi = 0, closeTilt = 0;
                int glowLo[3] = {255, 255, 255}, glowHi[3] = {}, normalLo[3] = {255, 255, 255}, normalHi[3] = {};
                for (int j = -2; j <= 2; ++j)
                    for (int i = -2; i <= 2; ++i) {
                        const int xx = x + i, yy = y + j;
                        if ((i == 0 && j == 0) || xx < 0 || yy < 0 || xx >= size || yy >= size || !inside[yy * size + xx])
                            continue;
                        const uchar *roughN = texelBytes(draw->roughnessImage, xx, yy);
                        const uchar *metalN = texelBytes(draw->metallicImage, xx, yy);
                        const uchar *glowN = texelBytes(draw->emissionImage, xx, yy);
                        const uchar *normalN = texelBytes(draw->normalImage, xx, yy);
                        roughLo = std::min(roughLo, int(roughN[0]));
                        roughHi = std::max(roughHi, int(roughN[0]));
                        metalLo = std::min(metalLo, int(metalN[0]));
                        metalHi = std::max(metalHi, int(metalN[0]));
                        for (int c = 0; c < 3; ++c) {
                            glowLo[c] = std::min(glowLo[c], int(glowN[c]));
                            glowHi[c] = std::max(glowHi[c], int(glowN[c]));
                        }
                        // The first ring is what a margin texel is copied from. A tilt
                        // two away can sit beside a flat edge, which is not this texel.
                        if (std::max(std::abs(i), std::abs(j)) > 1)
                            continue;
                        for (int c = 0; c < 3; ++c) {
                            normalLo[c] = std::min(normalLo[c], int(normalN[c]));
                            normalHi[c] = std::max(normalHi[c], int(normalN[c]));
                        }
                        closeTilt += !flatNormal(normalN)
                            && (std::abs(normalN[0] - 128) > 8 || std::abs(normalN[1] - 128) > 8 || std::abs(normalN[2] - 255) > 8);
                    }
                if (roughHi == 0)
                    continue;
                ++margin;
                tilted += closeTilt > 0;
                const uchar *rough = texelBytes(draw->roughnessImage, x, y);
                const uchar *metal = texelBytes(draw->metallicImage, x, y);
                const uchar *glow = texelBytes(draw->emissionImage, x, y);
                const uchar *normal = texelBytes(draw->normalImage, x, y);
                const auto inRange = [](int value, int low, int high) { return value >= low - 2 && value <= high + 2; };
                QVERIFY2(inRange(rough[0], roughLo, roughHi) && rough[0] != 0,
                         qPrintable(QString("roughness %1 beside %2..%3 at %4,%5").arg(rough[0]).arg(roughLo).arg(roughHi).arg(x).arg(y)));
                QVERIFY2(inRange(metal[0], metalLo, metalHi) && metal[0] != 0,
                         qPrintable(QString("metallic %1 beside %2..%3 at %4,%5").arg(metal[0]).arg(metalLo).arg(metalHi).arg(x).arg(y)));
                QVERIFY2(inRange(glow[0], glowLo[0], glowHi[0]) && inRange(glow[1], glowLo[1], glowHi[1]) && inRange(glow[2], glowLo[2], glowHi[2])
                             && glow[0] + glow[1] + glow[2] > 0,
                         qPrintable(QString("glow %1,%2,%3 beside %4..%5 / %6..%7 / %8..%9")
                                        .arg(glow[0])
                                        .arg(glow[1])
                                        .arg(glow[2])
                                        .arg(glowLo[0])
                                        .arg(glowHi[0])
                                        .arg(glowLo[1])
                                        .arg(glowHi[1])
                                        .arg(glowLo[2])
                                        .arg(glowHi[2])
                                    + QString(" at %1,%2").arg(x).arg(y)));
                if (closeTilt == 0)
                    continue;
                QVERIFY2(!flatNormal(normal) && inRange(normal[0], normalLo[0], normalHi[0]) && inRange(normal[1], normalLo[1], normalHi[1])
                             && inRange(normal[2], normalLo[2], normalHi[2]),
                         qPrintable(QString("normal %1,%2,%3 beside %4..%5 / %6..%7 / %8..%9")
                                        .arg(normal[0])
                                        .arg(normal[1])
                                        .arg(normal[2])
                                        .arg(normalLo[0])
                                        .arg(normalHi[0])
                                        .arg(normalLo[1])
                                        .arg(normalHi[1])
                                        .arg(normalLo[2])
                                        .arg(normalHi[2])
                                    + QString(" at %1,%2").arg(x).arg(y)));
            }
        qInfo("%d margin texels, %d beside a tilted normal", margin, tilted);
        QVERIFY2(margin > 20, qPrintable(QString::number(margin)));
        QVERIFY2(tilted > 8, qPrintable(QString::number(tilted)));
    }

    // A layer that is one number for the whole object is drawn as that number.
    // Twelve copies stay in one group, so the group is what the window draws.
    void constantNumbersStayOnAGroup() {
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'vary': [{'roughness': 0.25, 'metallic': 0.7, 'emission': 4}]}]"),
                 QString());
        const int first = backend.objects().last().id;
        for (int i = 1; i < ObjectGroups::fewest; ++i)
            QVERIFY(backend.duplicate(first) >= 0);
        QCOMPARE(backend.count(), ObjectGroups::fewest);
        backend.prepareVaryPictures(QSize(32, 32));
        const SceneObject &object = backend.objects().first();
        vary::Look look;
        look.roughness = object.material.roughness;
        look.metallic = object.material.metallic;
        look.emission = object.material.emission;
        vary::Inputs inputs{};
        inputs[vary::Up] = {1, 0, 0};
        inputs[vary::Object] = {VaryStance::of(object).number, 0, 0};
        vary::run(object.material.vary.made().steps, inputs, &look);
        const QVariantMap told = backend.index(0).data(Backend::VaryRole).toMap();
        QVERIFY2(told.value("constant").toBool(), qPrintable(QJsonDocument::fromVariant(told).toJson(QJsonDocument::Compact)));
        QCOMPARE(told.value("roughness").toFloat(), look.roughness);
        QCOMPARE(told.value("metallic").toFloat(), look.metallic);
        QCOMPARE(told.value("emission").toFloat(), look.emission);
        ObjectGroups groups;
        groups.setScene(&backend);
        groups.bringUpToDate();
        QCOMPARE(groups.groups().size(), 1);
        QCOMPARE(groups.singles()->rowCount(), 0);
        const auto *group = qobject_cast<const ObjectGroup *>(groups.groups().first());
        QVERIFY(group);
        QCOMPARE(float(group->roughness()), look.roughness);
        QCOMPARE(float(group->metallic()), look.metallic);
        QCOMPARE(float(group->emission()), look.emission);
    }

    // The fast raster must come to the same bytes as trying every triangle at
    // every texel. The slow way lives only here.
    void fastPicturesMatchTheSlowWay() {
        const QString vary = "[{'along': 'x', 'ramp': [[-0.5, '#103080'], [0.5, '#f0e080']]},"
                             " {'roughness': '0.2 + 0.6 * (z + 0.5)', 'metallic': '0.15 + 0.7 * (x + 0.5)',"
                             " 'emission': '0.5 + (x + 0.5)', 'bump': '0.2 * x + 0.15 * y'}]";
        for (const char *kind : {"cube", "sphere", "cylinder"}) {
            Backend backend;
            QCOMPARE(tried(backend, QString("[{'op': 'add', 'kind': '%1', 'name': 'A', 'vary': %2}]").arg(kind, vary)), QString());
            const SceneObject object = backend.objects().last();
            const VaryScene scene = varyPictures(backend.objects(), QHash<int, int>{{object.id, 64}});
            const VaryDraw *draw = scene.find(object.id, 0);
            QVERIFY2(draw && draw->pictures && !draw->colorImage.isNull(), qPrintable(draw ? draw->problem : QString(kind)));
            const QVector<QVector<QVector2D>> layout = coordinatesOf(draw->layout);
            const SlowPictures slow = slowPictures(object, layout, draw->colorImage.width());
            const Mesh triangles = triangulate(drawnMesh(object), drawnShading(object), layout);
            // The slow copy still stops after two rings. Past that, the picture
            // is filled from coarser copies, which the next test checks.
            const auto near = differNearIslands(triangles, draw->colorImage.width());
            QVERIFY2(firstDiffer(draw->colorImage, slow.color, near).isEmpty(), qPrintable(QString("%1 colour %2").arg(kind, firstDiffer(draw->colorImage, slow.color, near))));
            QVERIFY2(firstDiffer(draw->roughnessImage, slow.roughness, near).isEmpty(),
                     qPrintable(QString("%1 roughness %2").arg(kind, firstDiffer(draw->roughnessImage, slow.roughness, near))));
            QVERIFY2(firstDiffer(draw->metallicImage, slow.metallic, near).isEmpty(),
                     qPrintable(QString("%1 metallic %2").arg(kind, firstDiffer(draw->metallicImage, slow.metallic, near))));
            QVERIFY2(firstDiffer(draw->emissionImage, slow.emission, near).isEmpty(),
                     qPrintable(QString("%1 glow %2").arg(kind, firstDiffer(draw->emissionImage, slow.emission, near))));
            QVERIFY2(firstDiffer(draw->normalImage, slow.normal, near).isEmpty(),
                     qPrintable(QString("%1 normal %2").arg(kind, firstDiffer(draw->normalImage, slow.normal, near))));
        }
    }

    // Averaged down to an eighth, as a mipmap is, a texel that meets an island is
    // no darker and no lighter than the formulas are in that place: nothing of the
    // black that the picture was cleared to comes in.
    void coarseCopiesMatchTheFormulas() {
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'vary': [{'along': 'x', 'ramp': [[-0.5, '#103080'], [0.5, '#f0e080']]},"
                                 " {'roughness': '0.2 + 0.6 * (z + 0.5)', 'metallic': '0.15 + 0.7 * (x + 0.5)',"
                                 " 'emission': '0.4 + 0.4 * (y + 0.5)', 'bump': '0.2 * x + 0.15 * y'}]}]"),
                 QString());
        const SceneObject object = backend.objects().last();
        const VaryScene scene = varyPictures(backend.objects(), QHash<int, int>{{object.id, 64}});
        const VaryDraw *draw = scene.find(object.id, 0);
        QVERIFY(draw && draw->pictures && !draw->colorImage.isNull());
        const int size = draw->colorImage.width();
        QVERIFY(size >= 64 && size % 8 == 0);
        const Mesh triangles = triangulate(drawnMesh(object), drawnShading(object), coordinatesOf(draw->layout));
        std::vector<char> inside(size_t(size) * size_t(size), 0);
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x)
                if (texelHit(triangles, size, x, y).triangle >= 0)
                    inside[size_t(y) * size_t(size) + size_t(x)] = 1;
        const auto byteAt = [](const QImage &image, int x, int y, int channel) {
            const uchar *p = image.constScanLine(y);
            if (image.format() == QImage::Format_Grayscale8)
                return int(p[x]);
            return int(p[4 * x + channel]);
        };
        const QImage *maps[] = {&draw->colorImage, &draw->roughnessImage, &draw->metallicImage, &draw->emissionImage, &draw->normalImage};
        const char *names[] = {"colour", "roughness", "metallic", "glow", "normal"};
        const int channels[] = {3, 1, 1, 3, 3};
        int mixed = 0;
        for (int map = 0; map < 5; ++map) {
            QVERIFY2(!maps[map]->isNull(), names[map]);
            int worst = 0, looked = 0;
            for (int cy = 0; cy < size / 8; ++cy)
                for (int cx = 0; cx < size / 8; ++cx) {
                    int island = 0, low[3] = {255, 255, 255}, high[3] = {}, picture[3] = {};
                    for (int j = 0; j < 8; ++j)
                        for (int i = 0; i < 8; ++i) {
                            const int x = cx * 8 + i, y = cy * 8 + j;
                            for (int c = 0; c < channels[map]; ++c)
                                picture[c] += byteAt(*maps[map], x, y, c);
                            if (!inside[size_t(y) * size_t(size) + size_t(x)])
                                continue;
                            ++island;
                            for (int c = 0; c < channels[map]; ++c) {
                                const int value = byteAt(*maps[map], x, y, c);
                                low[c] = std::min(low[c], value), high[c] = std::max(high[c], value);
                            }
                        }
                    if (island == 0 || island == 64)
                        continue;
                    ++mixed;
                    ++looked;
                    for (int c = 0; c < channels[map]; ++c) {
                        const int got = picture[c] / 64;
                        worst = std::max({worst, low[c] - got, got - high[c]});
                    }
                }
            qInfo("%s averaged to 1/8: %d outside, over %d mixed blocks", names[map], worst, looked);
            QVERIFY2(looked > 4, qPrintable(QString("%1 has %2 mixed blocks").arg(names[map]).arg(looked)));
            QVERIFY2(worst <= 12, qPrintable(QString("%1 is %2 outside what the formulas are there").arg(names[map]).arg(worst)));
        }
        QVERIFY(mixed > 4);
    }

    // What is clear in an image stays clear once the surface varies, cut or soft as
    // the texture has it and at its own cutoff, and its occlusion still darkens.
    void varyingKeepsWhatIsClearAndOccluded() {
        QTemporaryDir folder;
        QImage leaf(8, 8, QImage::Format_RGBA8888), shade(8, 8, QImage::Format_Grayscale8);
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 8; ++x) {
                leaf.setPixelColor(x, y, QColor(40, 200, 60, x < 4 ? 255 : 90));
                shade.scanLine(y)[x] = y < 4 ? 220 : 60;
            }
        const QString image = folder.filePath("leaf.png"), dark = folder.filePath("shade.png");
        QVERIFY(leaf.save(image) && shade.save(dark));
        for (const QString &alpha : {QString("cut"), QString("soft")}) {
            Backend backend;
            QCOMPARE(tried(backend, QString("[{'op': 'add', 'kind': 'plane', 'name': 'A', 'texture': {'image': '%1', 'occlusion': '%2', 'alpha': %3, 'fit': 'stretch'},"
                                            " 'vary': [{'roughness': '0.3 + 0.4 * (x + 0.5)'}]}]")
                                        .arg(image, dark, alpha == "cut" ? "'cut', 'cutoff': 0.3" : "'soft'")),
                     QString());
            const QVector<SceneObject> objects = backend.objects();
            VaryPictureStore store;
            store.prepare(objects, {});
            const QVariantMap map = store.drawMap(objects.last().id, 0).value("texture").toMap();
            QCOMPARE(map.value("alpha").toString(), alpha);
            QVERIFY(alpha == "soft" || std::abs(map.value("cutoff").toDouble() - 0.3) < 1e-5);
            const QImage colors = sceneimage::load(map.value("image").toString()), shades = sceneimage::load(map.value("occlusion").toString());
            QVERIFY(!colors.isNull() && !shades.isNull());
            int clear = 0, solid = 0, lit = 0, unlit = 0;
            for (int y = 0; y < colors.height(); ++y)
                for (int x = 0; x < colors.width(); ++x) {
                    clear += std::abs(colors.pixelColor(x, y).alpha() - 90) < 4, solid += colors.pixelColor(x, y).alpha() > 250;
                    lit += std::abs(shades.pixelColor(x, y).red() - 220) < 4, unlit += std::abs(shades.pixelColor(x, y).red() - 60) < 4;
                }
            const int most = colors.width() * colors.height();
            QVERIFY2(clear > most / 4 && solid > most / 4 && lit > most / 4 && unlit > most / 4,
                     qPrintable(QString("%1 clear, %2 solid, %3 lit, %4 not, of %5").arg(clear).arg(solid).arg(lit).arg(unlit).arg(most)));
        }
    }

    // A bump over a normal map is as high in the scene as the same bump without
    // one, whatever the object's scale: a flat map changes nothing.
    void bumpOverANormalMapKeepsItsHeight() {
        QTemporaryDir folder;
        QImage flat(4, 4, QImage::Format_RGB888);
        flat.fill(QColor(128, 128, 255));
        const QString path = folder.filePath("flat.png");
        QVERIFY(flat.save(path));
        const auto normalsOf = [&](const QString &texture) {
            Backend backend;
            const QString wrong = tried(backend, QString("[{'op': 'add', 'kind': 'plane', 'name': 'A', 'scale': [4, 1, 4], %1 'vary': [{'bump': '0.05 * sin(x * 360)'}]}]").arg(texture));
            if (!wrong.isEmpty())
                qWarning() << wrong;
            const SceneObject object = backend.objects().last();
            const VaryScene scene = varyPictures(backend.objects(), QHash<int, int>{{object.id, 128}});
            const VaryDraw *draw = scene.find(object.id, 0);
            return draw ? draw->normalImage : QImage();
        };
        const QImage without = normalsOf(""), with = normalsOf(QString("'texture': {'normal': '%1', 'fit': 'stretch'},").arg(path));
        QVERIFY(!without.isNull());
        QCOMPARE(with.size(), without.size());
        int apart = 0, tilted = 0;
        for (int y = 0; y < with.height(); ++y)
            for (int x = 0; x < with.width(); ++x)
                for (int c = 0; c < 3; ++c) {
                    const int a = with.constScanLine(y)[4 * x + c], b = without.constScanLine(y)[4 * x + c];
                    apart = std::max(apart, std::abs(a - b)), tilted = std::max(tilted, c < 2 ? std::abs(b - 128) : 0);
                }
        qInfo("%d apart, tilted by up to %d", apart, tilted);
        QVERIFY(tilted > 6);
        QVERIFY2(apart <= 3, qPrintable(QString::number(apart)));
    }

    // A file for another program has the pictures and lays them where they belong,
    // on a shape that modifiers finish, and beside a part that doesn't vary. Read
    // back in, it is drawn as the scene was.
    void filesHaveWhatVaries_data() {
        QTest::addColumn<QString>("name");
        for (const char *name : {"a.glb", "a.usda", "a.usdc", "a.obj"})
            QTest::newRow(name) << name;
    }
    void filesHaveWhatVaries() {
        QFETCH(QString, name);
        QTemporaryDir folder;
        const QString path = folder.filePath("a.omablend"), file = folder.filePath(name), back = folder.filePath("back.omablend");
        const QByteArray eye = "{'op': 'add', 'kind': 'camera', 'name': 'Eye', 'position': [0, 3, 6], 'lookAt': [0, 0.4, 0]},"
                               "{'op': 'add', 'kind': 'sun', 'name': 'S', 'rotation': [-50, 30, 0], 'strength': 1}";
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'position': [-1.2, 0.5, 0], 'color': '#c03010', 'modifiers': [{'type': 'subdivision', 'levels': 2}],"
                                "  'vary': [{'where': 'x > 0', 'color': '#1030c0', 'roughness': 0.2}]},"
                                " {'op': 'add', 'kind': 'cube', 'name': 'B', 'position': [1.2, 0.5, 0], 'vary': [{'along': 'height', 'ramp': [[0, '#c03010'], [1, '#20a040']]}]},"
                                " {'op': 'add', 'kind': 'cube', 'name': 'C', 'position': [3, 0.5, 0], 'color': '#808080', 'vary': [{'color': '#c0a010'}]},"
                                " {'op': 'add', 'kind': 'cube', 'name': 'E', 'position': [0, 0.5, -1.8], 'color': '#c03010', 'vary': [{'where': 'edge(0.3) > 0.5', 'color': '#7010d0'}]},"
                                " {'op': 'add', 'kind': 'cube', 'name': 'D', 'position': [-3, 0.5, 0], 'texture': {'image': 'builtin:wood', 'size': 0.7, 'rotation': 90}},"
                                " {'op': 'paint', 'object': 'D', 'faces': 'top', 'material': 'Lid', 'color': '#30a0c0', 'vary': [{'where': 'x > 0', 'color': '#c030a0'}]}," + eye + "]"), QString());
        QVERIFY(backend.saveAs(path));
        QVERIFY(name.endsWith(".glb") ? backend.exportGltf(file) : name.endsWith(".obj") ? backend.exportObj(file) : backend.exportUsd(file));
        QVERIFY2(backend.leftOut().filter("varies").isEmpty(), qPrintable(backend.leftOut().join("\n")));
        // The scene has its formulas still.
        QVERIFY(backend.objects()[0].material.vary.isSet() && !backend.objects()[0].laid);
        Backend other;
        QVERIFY(other.importModel(file));
        QCOMPARE(tried(other, "[" + (name.endsWith(".obj") ? eye : QByteArray("{'op': 'set', 'object': 0, 'visible': true}")) + "]"), QString());
        QVERIFY(other.saveAs(back));
        const auto drawn = [&](const QString &scene, const QString &out) {
            QProcess run;
            run.start(OMABLEND, {"render", scene, folder.filePath(out), "--size", "240x135"});
            run.waitForFinished(60000);
            return QImage(folder.filePath(out)).convertToFormat(QImage::Format_RGB32);
        };
        const QImage before = drawn(path, "before.png");
        if (before.isNull())
            SKIP_WITHOUT_GPU("There is no GPU renderer here.");
        const QImage after = drawn(back, "after.png");
        QCOMPARE(after.size(), before.size());
        int looked = 0, others = 0, worn = 0;
        for (int y = 0; y < before.height(); ++y)
            for (int x = 0; x < before.width(); ++x) {
                const QColor a = before.pixelColor(x, y), b = after.pixelColor(x, y);
                if (a.saturation() < 60)
                    continue;
                ++looked;
                const int apart = std::abs(a.hue() - b.hue());
                // Nothing but the worn edges of E is violet.
                worn += std::abs(b.hue() - 270) < 15 && b.saturation() > 100;
                others += b.saturation() < 40 || std::min(apart, 360 - apart) > 20;
            }
        if (const QString out = qEnvironmentVariable("OMABLEND_TEST_OUT"); !out.isEmpty())
            before.save(out + "/file-before.png"), after.save(out + "/file-" + name + ".png");
        QVERIFY2(looked > 2000 && others < looked * 0.04, qPrintable(QString("%1 of %2 are of another colour").arg(others).arg(looked)));
        QVERIFY2(worn > 100, qPrintable(QString("%1 places are worn").arg(worn)));
    }

    // Linked copies have one material, and still each its own picture where the
    // formulas tell them apart.
    void filesTellLinkedCopiesApart_data() {
        QTest::addColumn<QString>("name");
        for (const char *name : {"a.glb", "a.usda", "a.usdc"})
            QTest::newRow(name) << name;
    }
    void filesTellLinkedCopiesApart() {
        QFETCH(QString, name);
        QTemporaryDir folder;
        const QString file = folder.filePath(name);
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'vary': [{'along': 'random(object)', 'ramp': [[0, '#ff0000'], [1, '#0000ff']]}, {'where': 'x > 0', 'color': '#101010'}]},"
                                " {'op': 'duplicate', 'object': 'A', 'name': 'B', 'linked': true}, {'op': 'duplicate', 'object': 'A', 'name': 'C', 'linked': true}]"), QString());
        QCOMPARE(backend.objects()[0].materialId, backend.objects()[2].materialId);
        QVERIFY(name.endsWith(".glb") ? backend.exportGltf(file) : backend.exportUsd(file));
        Backend other;
        QVERIFY(other.importModel(file));
        QSet<QString> pictures;
        for (const SceneObject &object : other.objects())
            if (!object.mesh.isEmpty())
                pictures.insert(object.material.texture.image);
        QVERIFY(!pictures.contains(QString()));
        QCOMPARE(pictures.size(), 3);
    }

    // look's own views lay the pictures where the render does: a plane of two colours
    // seen from above has half of each.
    void lookShowsWhatVaries() {
        QTemporaryDir folder;
        const QString path = folder.filePath("a.omablend"), out = folder.filePath("look.png");
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'plane', 'name': 'A', 'scale': [6, 1, 6], 'color': '#c03010', 'vary': [{'where': 'x > 0', 'color': '#1030c0'}]}]"), QString());
        QVERIFY(backend.saveAs(path));
        QProcess run;
        run.start(OMABLEND, {"look", path, out, "--views", "top", "--no-labels", "--size", "400x400"});
        run.waitForFinished(60000);
        const QImage seen = QImage(out).convertToFormat(QImage::Format_RGB32);
        if (seen.isNull())
            SKIP_WITHOUT_GPU("There is no GPU renderer here.");
        int red = 0, blue = 0;
        for (int y = 0; y < seen.height(); ++y)
            for (int x = 0; x < std::min(400, seen.width()); ++x) {
                const QColor c = seen.pixelColor(x, y);
                red += c.red() > 90 && c.red() > 2 * c.blue(), blue += c.blue() > 90 && c.blue() > 2 * c.red();
            }
        QVERIFY2(red > 10000 && blue > 10000 && std::abs(red - blue) < 0.1 * red, qPrintable(QString("%1 red, %2 blue").arg(red).arg(blue)));
    }

    // look draws from sides the camera doesn't. What lies behind the camera, or far
    // off for it, still gets a picture as large as it is drawn.
    void lookSizesPicturesForItsOwnEye() {
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Behind', 'position': [0, 0, 30], 'vary': [{'color': '#c03010', 'where': 'smooth(-0.1, 0.1, x)'}]},"
                                 " {'op': 'add', 'kind': 'camera', 'name': 'Cam', 'position': [0, 0, 5]}]"),
                 QString());
        const int id = backend.objects().first().id;
        auto *store = qobject_cast<VaryPictureStore *>(backend.varyPictures());
        QVERIFY(store);
        const auto sideFor = [&](const QVariantMap &look) {
            backend.prepareVaryPictures(QSize(400, 400), look);
            return pictureOf(*store, id).width();
        };
        const int byCamera = sideFor({});
        const QVariantMap eye{{"eyePosition", QVector3D(0, 0, 33)}, {"eyeRotation", QQuaternion()}, {"fieldOfView", 40.0}, {"pixelsPerUnit", 200.0}};
        QVariantMap flat = eye, deep = eye;
        flat.insert("view", "orthographic"), deep.insert("view", "perspective");
        const int side = sideFor(flat), near = sideFor(deep);
        QVERIFY2(byCamera <= 64 && side >= 512 && near >= 512, qPrintable(QString("%1, %2 and %3").arg(byCamera).arg(side).arg(near)));
    }

    // The limit is the scene's: no one object reaches it, and all of them do.
    void aSceneOverTheLimitSaysSo() {
        QString ops = "[{'op': 'add', 'kind': 'camera', 'name': 'Cam', 'position': [0, 0, 1.4]}, {'op': 'scene', 'width': 3840, 'height': 2160}";
        for (int i = 0; i < 6; ++i)
            ops += QString(", {'op': 'add', 'kind': 'cube', 'name': 'Cube %1', 'scale': [1, 1, %2], 'vary': [{'color': '#c03010', 'where': 'smooth(-0.1, 0.1, x)', 'roughness': '0.5 + 0.2 * x',"
                           " 'bump': '0.01 * sin(x * 900)'}]}").arg(i + 1).arg(1 + 0.1 * i);
        Backend backend;
        QCOMPARE(tried(backend, ops + "]"), QString());
        QVector<SceneObject> objects = backend.objects();
        const VaryView view = varyView(objects.first(), QSize(3840, 2160));
        const QVector<VaryFault> faults = varyPictureFaults(objects, view);
        QVERIFY(!faults.isEmpty());
        QVERIFY2(faults.first().text.contains("Cube"), qPrintable(faults.first().text));
        // What it says is what is made.
        const VaryScene scene = varyPictures(objects, view);
        QCOMPARE(scene.problems.size(), faults.size());
        for (const VaryFault &fault : faults)
            QVERIFY2(scene.problems.contains(fault.text), qPrintable(fault.text));
        for (const SceneObject &object : std::as_const(objects))
            if (object.hasMesh())
                QVERIFY(varyPictureFaults({objects.first(), object}, view).isEmpty());
    }

    // A mesh 0.001 across, with two corners in one place and different texture
    // coordinates. A distance hunt cannot tell those corners apart.
    void smallTexturedObjectKeepsItsTexels() {
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        QImage ramp(8, 8, QImage::Format_RGBA8888);
        for (int y = 0; y < ramp.height(); ++y)
            for (int x = 0; x < ramp.width(); ++x) {
                const int g = x * 32;
                ramp.setPixel(x, y, qRgba(g, g, g, 255));
            }
        const QString path = folder.filePath("ramp.png");
        QVERIFY(ramp.save(path));

        PolyMesh mesh;
        mesh.vertices << QVector3D(0, 0, 0) << QVector3D(0, 0, 0) << QVector3D(0, 0.001f, 0);
        mesh.faces = {{0, 1, 2}};
        mesh.attributes << Attribute{uvName, AttributeOn::Corner, AttributeType::Vector2, {0, 0, 1, 0, 0, 1}};
        SceneObject object;
        object.id = 1;
        object.name = "Dot";
        object.kind = importedKind;
        object.color = QColor("#ffffff");
        object.mesh = mesh;
        object.material.texture.image = path;
        object.material.texture.size = 1;
        QString why;
        QVERIFY2(MaterialVary::read(QJsonDocument::fromJson(QByteArray("[{'roughness': '0.4 + 0.1 * x'}]").replace('\'', '"')).array(), &object.material.vary, &why),
                 qPrintable(why));
        const VaryScene scene = varyPictures(QVector<SceneObject>{object}, QHash<int, int>{{object.id, 64}});
        const VaryDraw *draw = scene.find(object.id, 0);
        QVERIFY2(draw && draw->pictures && !draw->colorImage.isNull(), qPrintable(draw ? draw->problem : QString("no picture")));
        const PolyMesh drawn = drawnMesh(object);
        const QVector<QVector<QVector2D>> layout = coordinatesOf(draw->layout);
        QCOMPARE(layout.size(), drawn.faces.size());
        const Shading shading = drawnShading(object);
        const Mesh triangles = triangulate(drawn, shading, layout);
        const QVector<QVector<QVector2D>> tiling = textureCoordinates(drawn, textureMapping(object.kind, object.scale, object.material.texture));
        const Mesh tiled = triangulate(drawn, shading, tiling);
        QCOMPARE(tiled.faceOf, triangles.faceOf);
        const QImage loaded = QImage(path).convertToFormat(QImage::Format_RGBA8888);
        QVERIFY(!loaded.isNull());
        const int size = draw->colorImage.width();
        int looked = 0, wouldMiss = 0;
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x) {
                const TexelHit hit = texelHit(triangles, size, x, y);
                if (hit.triangle < 0 || hit.margin <= 0.02f)
                    continue;
                const float w = 1 - hit.along - hit.up;
                const quint32 *there = &tiled.indices[3 * hit.triangle];
                const QVector2D at = tiled.texcoords.at(int(there[0])) * w + tiled.texcoords.at(int(there[1])) * hit.along + tiled.texcoords.at(int(there[2])) * hit.up;
                const QVector2D wrong = huntedUv(drawn, triangles, tiling, hit.triangle, w, hit.along, hit.up);
                float rgb[3], bad[3];
                sampleSrgb(loaded, at.x(), at.y(), rgb);
                sampleSrgb(loaded, wrong.x(), wrong.y(), bad);
                const int want = byteOf(srgbOf(rgb[0])), missed = byteOf(srgbOf(bad[0]));
                const int got = int(texelBytes(draw->colorImage, x, y)[0]);
                if (std::abs(want - missed) > 20)
                    ++wouldMiss;
                QVERIFY2(std::abs(got - want) <= 1, qPrintable(QString("texel %1,%2 is %3, texture says %4 (a distance hunt would say %5)")
                                                                     .arg(x)
                                                                     .arg(y)
                                                                     .arg(got)
                                                                     .arg(want)
                                                                     .arg(missed)));
                ++looked;
            }
        qInfo("%d texels, %d the old hunt would miss", looked, wouldMiss);
        QVERIFY2(looked > 20, qPrintable(QString::number(looked)));
        QVERIFY2(wouldMiss > 5, qPrintable(QString::number(wouldMiss)));
    }

    // No texel centre lies in two faces that do not share an edge. A helix
    // stacks its turns; the chart has to be parted, not hoped clear.
    void chartsDoNotShareATexel() {
        const PolyMesh ball = subdivided(makePrimitive("sphere"), 3);
        Text words;
        words.string = QStringLiteral("Omablend");
        const QVector<std::pair<const char *, PolyMesh>> meshes = {
            {"ball", ball},
            {"torus", makePrimitive("torus")},
            {"helix", helixMesh()},
            {"text", textMesh(words)},
            {"terrain", noisyTerrain(200)},
        };
        for (const auto &one : meshes) {
            QVERIFY2(!one.second.faces.isEmpty(), one.first);
            QVERIFY2(one.second.faces.size() > 256, qPrintable(QString("%1 has %2 faces, so it would keep the careful unwrap").arg(one.first).arg(one.second.faces.size())));
            QString why;
            const QVector<QVector<QVector2D>> laid = pictureLayout(one.second, QVector3D(1, 1, 1), 64, &why);
            QVERIFY2(why.isEmpty(), qPrintable(QString("%1: %2").arg(one.first, why)));
            const QString shared = sharedTexel(one.second, laid, 64);
            QVERIFY2(shared.isEmpty(), qPrintable(QString("%1: %2").arg(one.first, shared)));
            const QString stretch = stretchFault(one.second, laid);
            QVERIFY2(stretch.isEmpty(), qPrintable(QString("%1: %2").arg(one.first, stretch)));
            qInfo("%s: %lld faces, work %lld", one.first, qlonglong(one.second.faces.size()), qlonglong(pictureLayoutWork()));
        }
    }

    // The cheap layout's checks stay with the faces. The careful flatten does
    // not count them, so this fails if a large mesh is still unwrapped.
    void layoutWorkStaysWithTheFaces() {
        const PolyMesh ball = subdivided(makePrimitive("sphere"), 3);
        const PolyMesh terrain = noisyTerrain(200);
        PolyMesh wide = noisyTerrain(316);
        for (const PolyMesh &mesh : {ball, terrain, wide}) {
            QString why;
            const QVector<QVector<QVector2D>> laid = pictureLayout(mesh, QVector3D(1, 1, 1), 64, &why);
            QVERIFY2(why.isEmpty(), qPrintable(why));
            QCOMPARE(laid.size(), mesh.faces.size());
            const qint64 work = pictureLayoutWork();
            QVERIFY2(work >= mesh.faces.size() && work < mesh.faces.size() * 400,
                     qPrintable(QString("%1 checks for %2 faces").arg(work).arg(mesh.faces.size())));
        }
    }

    // Bits, not a fuzzy compare: a race in the charting would move a corner.
    void layoutIsTheSameOnEveryThread() {
        const PolyMesh ball = subdivided(makePrimitive("sphere"), 2);
        const PolyMesh cube = makePrimitive("cube");
        for (const PolyMesh &mesh : {cube, ball}) {
            QString why;
            const QVector<QVector<QVector2D>> first = pictureLayout(mesh, QVector3D(1, 1, 1), 64, &why);
            QVERIFY2(why.isEmpty(), qPrintable(why));
            const QVector<QVector<QVector2D>> again = pictureLayout(mesh, QVector3D(1, 1, 1), 64, &why);
            QVERIFY2(sameLayout(first, again), "a second layout differed");
            QVector<QVector<QVector<QVector2D>>> fromThreads(4);
            std::vector<std::thread> threads;
            for (int i = 0; i < 4; ++i)
                threads.emplace_back([&, i] {
                    const PolyMesh copy = mesh;
                    fromThreads[i] = pictureLayout(copy, QVector3D(1, 1, 1), 64);
                });
            for (std::thread &thread : threads)
                thread.join();
            for (int i = 0; i < 4; ++i)
                QVERIFY2(sameLayout(first, fromThreads[i]), qPrintable(QString("thread %1 differed").arg(i)));
        }
    }

    // The formulas, on shapes the careful unwrap is too slow to be the one
    // the pictures use. picturesFollowTheFormulas already covers the small ones.
    void picturesFollowTheFormulasOnHardShapes() {
        const QByteArray vary = QByteArray("[{'along': 'x', 'ramp': [[-0.5, '#103080'], [0.5, '#f0e080']]},"
                                           " {'roughness': '0.2 + 0.6 * (z + 0.5)', 'metallic': '0.15 + 0.7 * (x + 0.5)',"
                                           " 'emission': '0.5 + (x + 0.5)', 'bump': '0.2 * x + 0.15 * y'}]")
                                      .replace('\'', '"');
        Text words;
        words.string = QStringLiteral("Omablend");
        const QVector<std::pair<const char *, PolyMesh>> meshes = {
            {"torus", makePrimitive("torus")},
            {"helix", helixMesh()},
            {"text", textMesh(words)},
            {"terrain", noisyTerrain(40)},
            {"ball", subdivided(makePrimitive("sphere"), 2)},
        };
        int tilted = 0;
        for (const auto &one : meshes) {
            SceneObject object;
            object.id = 1;
            object.name = one.first;
            object.kind = importedKind;
            object.color = QColor("#808080");
            object.mesh = one.second;
            QString why;
            QVERIFY2(MaterialVary::read(QJsonDocument::fromJson(vary).array(), &object.material.vary, &why), qPrintable(why));
            const int pixels = one.second.faces.size() > 2000 ? 16 : 32;
            const VaryScene scene = varyPictures(QVector<SceneObject>{object}, QHash<int, int>{{object.id, pixels}});
            const VaryDraw *draw = scene.find(object.id, 0);
            QVERIFY2(draw && draw->pictures && !draw->colorImage.isNull(), qPrintable(draw ? draw->problem : QString(one.first)));
            const PolyMesh drawn = drawnMesh(object);
            const QVector<QVector<QVector2D>> coordinates = coordinatesOf(draw->layout);
            QCOMPARE(coordinates.size(), drawn.faces.size());
            const Shading shading = drawnShading(object);
            const Mesh triangles = triangulate(drawn, shading, coordinates);
            const VaryCorners corners = VaryCorners::of(drawn, triangles, shading, object.material.vary.made(), VaryStance::of(object, drawn));
            const VaryStance stance = VaryStance::of(object, drawn);
            const int size = draw->colorImage.width();
            int looked = 0;
            for (int y = 0; y < size; ++y)
                for (int x = 0; x < size; ++x) {
                    const TexelHit hit = texelHit(triangles, size, x, y);
                    if (hit.triangle < 0 || hit.margin <= 0.002f)
                        continue;
                    bool tilt = false;
                    const QString wrong = disagreeAt(object, triangles, corners, stance, *draw, hit, x, y, &tilt);
                    QVERIFY2(wrong.isEmpty(), qPrintable(QString("%1 texel %2,%3: %4").arg(one.first).arg(x).arg(y).arg(wrong)));
                    ++looked;
                    tilted += tilt;
                }
            qInfo("%s: %d texels", one.first, looked);
            QVERIFY2(looked > 8, qPrintable(QString("%1 has %2").arg(one.first).arg(looked)));
        }
        QVERIFY2(tilted > 4, qPrintable(QString::number(tilted)));
    }

    // Tries stay near the texels, not triangles times texels.
    void rasterTriesStayNearTheTexels() {
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'sphere', 'name': 'A', 'vary': [{'roughness': '0.3 + 0.4 * height'}]}]"), QString());
        const SceneObject object = backend.objects().last();
        const VaryScene scene = varyPictures(backend.objects(), QHash<int, int>{{object.id, 64}});
        const VaryDraw *draw = scene.find(object.id, 0);
        QVERIFY(draw && !draw->colorImage.isNull());
        const qint64 texels = qint64(draw->colorImage.width()) * draw->colorImage.height();
        const qint64 tries = varyRasterTries();
        qInfo("%lld tries for %lld texels", tries, texels);
        QVERIFY2(tries > 0 && tries < texels * 8, qPrintable(QString("%1 tries, %2 texels").arg(tries).arg(texels)));
    }

    // How near an edge, or how deep in a hollow, a place on the surface is: the
    // first place where the line from `from` toward `way` meets the mesh.
    static float measuredAt(const PolyMesh &mesh, const char *formula, const QVector3D &from, const QVector3D &way, const QVector3D &scale = {1, 1, 1},
                            Shading shading = Shading::Auto) {
        SceneObject object;
        object.kind = importedKind;
        object.mesh = mesh;
        object.scale = scale;
        object.material.shading = shading;
        QString why;
        if (!MaterialVary::read(QJsonArray{QJsonObject{{"roughness", formula}}}, &object.material.vary, &why))
            qFatal("%s", qPrintable(why));
        const PolyMesh drawn = drawnMesh(object);
        const Mesh triangles = triangulate(drawn, drawnShading(object));
        const VaryStance stance = VaryStance::of(object, drawn);
        const VaryCorners corners = VaryCorners::of(drawn, triangles, drawnShading(object), object.material.vary.made(), stance);
        float nearest = 1e9f;
        vary::Inputs inputs{};
        for (qsizetype t = 0; t < triangles.faceOf.size(); ++t) {
            const auto point = [&](int k) { return triangles.positions[triangles.indices[3 * t + k]] * scale; };
            const QVector3D a = point(0), ab = point(1) - a, ac = point(2) - a, p = QVector3D::crossProduct(way, ac);
            const float all = QVector3D::dotProduct(ab, p);
            if (std::abs(all) < 1e-12f)
                continue;
            const QVector3D s = from - a, q = QVector3D::crossProduct(s, ab);
            const float u = QVector3D::dotProduct(s, p) / all, v = QVector3D::dotProduct(way, q) / all, far = QVector3D::dotProduct(ac, q) / all;
            if (u < -1e-5f || v < -1e-5f || u + v > 1.00001f || far < 0 || far >= nearest)
                continue;
            nearest = far;
            inputs = varyInputs(corners, t, u, v, stance);
        }
        if (nearest > 1e8f)
            return -1;
        // The formula alone, without the layer's share before it and what it goes to after.
        const QVector<vary::Step> &steps = object.material.vary.made().steps;
        return vary::number(steps.mid(1, steps.size() - 2), inputs).v;
    }
    // On top of something, at x and z.
    static float onTop(const PolyMesh &mesh, const char *formula, float x, float z, const QVector3D &scale = {1, 1, 1}, Shading shading = Shading::Auto) {
        return measuredAt(mesh, formula, {x, 50, z}, {0, -1, 0}, scale, shading);
    }
    // So many squares each way on every face of a cube a unit across, all welded.
    static PolyMesh cutCube(int pieces) {
        PolyMesh mesh;
        std::map<std::array<int, 3>, int> known;
        for (int axis = 0; axis < 3; ++axis)
            for (int side : {0, pieces})
                for (int i = 0; i < pieces; ++i)
                    for (int j = 0; j < pieces; ++j) {
                        QVector<int> face;
                        for (const auto &[a, b] : {std::pair{0, 0}, {1, 0}, {1, 1}, {0, 1}}) {
                            std::array<int, 3> at;
                            at[size_t(axis)] = side, at[size_t(axis + 1) % 3] = i + a, at[size_t(axis + 2) % 3] = j + b;
                            if (known.try_emplace(at, int(mesh.vertices.size())).second)
                                mesh.vertices << QVector3D(at[0], at[1], at[2]) / float(pieces) - QVector3D(0.5f, 0.5f, 0.5f);
                            face << known.at(at);
                        }
                        if (side == 0)
                            std::reverse(face.begin(), face.end());
                        mesh.faces << face;
                    }
        return mesh;
    }
    static void addTo(PolyMesh *mesh, const PolyMesh &other, const QVector3D &by) {
        const int first = int(mesh->vertices.size());
        for (const QVector3D &point : other.vertices)
            mesh->vertices << point + by;
        for (const Face face : other.faces) {
            QVector<int> moved;
            for (const int vertex : face)
                moved << vertex + first;
            mesh->faces << moved;
        }
    }

    // Beside a square edge it falls evenly from 1 to 0 a width away, whatever the
    // faces are cut into, and a flat seam is nothing.
    void edgesGoByTheShapeAndNotItsFaces() {
        const PolyMesh whole = makePrimitive("cube");
        for (int pieces : {1, 2, 5, 40, 120}) {
            const PolyMesh cut = cutCube(pieces);
            float worst = 0;
            for (int i = 0; i <= 20; ++i) {
                const float away = 0.0005f + 0.0125f * i, x = 0.5f - away, z = 0.037f;
                const float here = onTop(cut, "edge(0.2)", x, z), there = onTop(whole, "edge(0.2)", x, z);
                worst = std::max(worst, std::abs(here - there));
                QVERIFY2(std::abs(here - std::max(0.0f, 1 - away / 0.2f)) < 0.07f, qPrintable(QString("%1 pieces, %2 away: %3").arg(pieces).arg(away).arg(here)));
                QCOMPARE(onTop(cut, "hollow(0.2)", x, z), 0.0f);
            }
            qInfo("%d pieces: at most %.3f from the whole cube", pieces, worst);
            QVERIFY2(worst < 0.05f, qPrintable(QString("%1 pieces: %2").arg(pieces).arg(worst)));
            // In the middle, and on a seam there: nothing at all.
            QCOMPARE(onTop(cut, "edge(0.2)", 0, 0), 0.0f);
            QCOMPARE(onTop(cut, "edge(0.2)", 0.2f, 0.1f), 0.0f);
            // A point is worn farther in than an edge is.
            QVERIFY(onTop(cut, "edge(0.2)", 0.42f, 0.42f) > onTop(cut, "edge(0.2)", 0.42f, 0) + 0.2f);
        }
    }

    // The width is in scene units, whichever way the object is stretched.
    void edgesAreInSceneUnits() {
        const PolyMesh cube = makePrimitive("cube");
        for (const QVector3D &scale : {QVector3D(4, 1, 0.5f), QVector3D(2, 2, 2), QVector3D(-4, 1, 2), QVector3D(0.5f, 8, 1)})
            for (float away : {0.01f, 0.05f, 0.09f}) {
                const float x = onTop(cube, "edge(0.1)", std::abs(scale.x()) / 2 - away, 0, scale), z = onTop(cube, "edge(0.1)", 0, scale.z() / 2 - away, scale);
                QVERIFY2(std::abs(x - (1 - away / 0.1f)) < 0.07f && std::abs(z - (1 - away / 0.1f)) < 0.07f,
                         qPrintable(QString("%1 wide, %2 away: %3 and %4").arg(scale.x()).arg(away).arg(x).arg(z)));
            }
    }

    // A narrow bevel is an edge as a sharp one is, and one much wider than asked for
    // is not. Nor is a ball, but for one as small as the width.
    void bevelsAndRoundThings() {
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Narrow'}, {'op': 'bevel', 'object': 'Narrow', 'width': 0.01, 'segments': 2},"
                                " {'op': 'add', 'kind': 'cube', 'name': 'Round'}, {'op': 'bevel', 'object': 'Round', 'width': 0.4, 'segments': 24}]"),
                 QString());
        const PolyMesh narrow = backend.objects().at(backend.objects().size() - 2).mesh, round = backend.objects().last().mesh;
        const PolyMesh cube = makePrimitive("cube");
        for (float away : {0.02f, 0.05f, 0.1f})
            QVERIFY2(std::abs(onTop(narrow, "edge(0.15)", 0.5f - away, 0) - onTop(cube, "edge(0.15)", 0.5f - away, 0)) < 0.1f, qPrintable(QString("%1 away: %2").arg(away).arg(onTop(narrow, "edge(0.15)", 0.5f - away, 0))));
        const QVector3D aslant(-1, -1, 0);
        const float worn = measuredAt(narrow, "edge(0.15)", {2, 2, 0.03f}, aslant);
        QVERIFY2(worn > 0.9f, qPrintable(QString::number(worn)));
        QVERIFY2(measuredAt(round, "edge(0.05)", {2, 2, 0.03f}, aslant) < 0.02f, qPrintable(QString::number(measuredAt(round, "edge(0.05)", {2, 2, 0.03f}, aslant))));
        // A ball of few faces is drawn round, and its facets are no edges. Where they
        // are drawn flat they are.
        const PolyMesh coarse = makePrimitive("sphere"), dense = subdivided(coarse, 2);
        float most = 0, apart = 0, least = 1, facets = 0;
        for (int i = 0; i < 60; ++i) {
            const QVector3D way = QQuaternion::fromEulerAngles(17.3f * i, 41.7f * i, 0).rotatedVector({0, 0, 1});
            most = std::max({most, measuredAt(coarse, "edge(0.05)", way * 3, -way), measuredAt(dense, "edge(0.05)", way * 3, -way)});
            facets = std::max(facets, measuredAt(coarse, "edge(0.05)", way * 3, -way, {1, 1, 1}, Shading::Flat));
            least = std::min({least, measuredAt(coarse, "edge(1.2)", way * 3, -way)});
            // Drawn rounder than it is, some of the ways out of it lead into it.
            QCOMPARE(measuredAt(coarse, "hollow(0.25)", way * 3, -way), 0.0f);
            apart = std::max(apart, std::abs(measuredAt(coarse, "edge(0.4)", way * 3, -way) - measuredAt(dense, "edge(0.4)", way * 3, -way)));
        }
        qInfo("a ball: at most %.3f narrow, %.3f flat, at least %.3f as wide as itself, %.3f apart by its faces", most, facets, least, apart);
        QVERIFY2(most < 0.02f, qPrintable(QString::number(most)));
        QVERIFY2(least > 0.8f, qPrintable(QString::number(least)));
        QVERIFY2(apart < 0.15f, qPrintable(QString::number(apart)));
    }

    // Inner corners, the gap between two things of one mesh, and what is none: the
    // face of a thin plate, a border, two blocks that lie side by side.
    void hollowsAndPlates() {
        // A step: the floor of it is at y = 0, and its wall at x = 0.
        PolyMesh step;
        step.vertices = {{-1, 1, 1}, {-1, -1, 1}, {1, -1, 1}, {1, 0, 1}, {0, 0, 1}, {0, 1, 1}, {-1, 1, -1}, {-1, -1, -1}, {1, -1, -1}, {1, 0, -1}, {0, 0, -1}, {0, 1, -1}};
        step.faces << QVector<int>{0, 1, 2, 3, 4, 5} << QVector<int>{11, 10, 9, 8, 7, 6};
        for (int i = 0; i < 6; ++i)
            step.faces << QVector<int>{(i + 1) % 6, i, i + 6, (i + 1) % 6 + 6};
        for (float away : {0.001f, 0.05f, 0.1f, 0.15f, 0.25f}) {
            const float deep = onTop(step, "hollow(0.2)", away, 0);
            QVERIFY2(std::abs(deep - std::max(0.0f, 1 - away / 0.2f)) < 0.07f, qPrintable(QString("%1 away: %2").arg(away).arg(deep)));
            QCOMPARE(onTop(step, "edge(0.2)", away, 0), 0.0f);
        }
        QVERIFY(onTop(step, "edge(0.2)", -0.01f, 0) > 0.9f);
        QCOMPARE(onTop(step, "hollow(0.2)", -0.01f, 0), 0.0f);

        const PolyMesh cube = makePrimitive("cube");
        const QVector3D thin(1, 0.01f, 1);
        QCOMPARE(onTop(cube, "edge(0.1)", 0, 0, thin), 0.0f);
        QVERIFY(onTop(cube, "edge(0.1)", 0.499f, 0, thin) > 0.9f);
        // Within reach of the rim as well, where one looks round.
        QVERIFY2(onTop(cube, "edge(0.1)", 0.45f, 0, thin) < 0.3f, qPrintable(QString::number(onTop(cube, "edge(0.1)", 0.45f, 0, thin))));
        PolyMesh sheet;
        sheet.vertices = {{-1, 0, 1}, {1, 0, 1}, {1, 0, -1}, {-1, 0, -1}};
        sheet.faces << QVector<int>{0, 1, 2, 3};
        QCOMPARE(onTop(sheet, "edge(0.2)", 0.99f, 0.3f), 0.0f);
        QCOMPARE(onTop(sheet, "hollow(0.2)", 0.99f, 0.3f), 0.0f);

        PolyMesh beside = cube;
        addTo(&beside, cube, {1, 0, 0});
        QVERIFY2(onTop(beside, "edge(0.2)", 0.48f, 0) < 0.03f, qPrintable(QString::number(onTop(beside, "edge(0.2)", 0.48f, 0))));
        QVERIFY(onTop(beside, "edge(0.2)", -0.48f, 0) > 0.8f);
        PolyMesh over = cube;
        addTo(&over, cube, {0, 1.02f, 0});
        QVERIFY(measuredAt(over, "hollow(0.2)", {0, 0.51f, 0}, {0, -1, 0}) > 0.9f);
    }

    // It goes by the object at rest, and is carried along as it bends; a bent frame
    // has nothing worked out anew. Also where the bend has faces cut another way.
    void edgesAreCarriedAlong() {
        Text words;
        words.string = QStringLiteral("SG");
        const PolyMesh still = textMesh(words);
        // Strong enough that the fronts of the letters are cut into other triangles.
        PolyMesh bent = still;
        bent.unbent = still.vertices;
        for (QVector3D &point : bent.vertices)
            point = QQuaternion::fromAxisAndAngle(0, 1, 0, 200 * point.y()).rotatedVector(point) + QVector3D(0.9f * point.y() * point.y(), 0.4f * std::sin(5 * point.x()), 0);
        SceneObject object;
        object.kind = importedKind;
        QString why;
        QVERIFY(MaterialVary::read(list("[{'roughness': 'edge(0.043)', 'bump': '0.01 * edge(0.043)'}]"), &object.material.vary, &why));
        const MaterialVary::Made &made = object.material.vary.made();
        const auto cornersOf = [&](const PolyMesh &mesh) { return VaryCorners::of(mesh, triangulate(mesh), Shading::Auto, made, VaryStance()); };
        const VaryCorners rest = cornersOf(still);
        const qint64 before = EdgeField::made();
        const VaryCorners moved = cornersOf(bent);
        QCOMPARE(EdgeField::made(), before);
        const Mesh one = triangulate(still), two = triangulate(bent);
        QCOMPARE(one.faceOf, two.faceOf);
        int otherwise = 0, looked = 0, outside = 0;
        for (qsizetype t = 0; t < two.faceOf.size(); ++t) {
            const auto place = [](const VaryCorners &corners, qsizetype t, int k) { return QVector3D(corners.at(t, k)[0], corners.at(t, k)[1], corners.at(t, k)[2]); };
            bool same = true;
            for (int k = 0; k < 3; ++k)
                same = same && place(rest, t, k) == place(moved, t, k);
            otherwise += !same;
            const vary::Changing got = varyInputs(moved, t, 0.3f, 0.25f, VaryStance())[vary::firstPainted];
            // The same place at rest, met from outside.
            const QVector3D a = place(moved, t, 0), at = a * 0.45f + place(moved, t, 1) * 0.3f + place(moved, t, 2) * 0.25f;
            const QVector3D out = faceNormal(still, two.faceOf[t]);
            if (QVector3D::crossProduct(place(moved, t, 1) - a, place(moved, t, 2) - a).length() < 1e-5f)
                continue;
            const float wanted = measuredAt(still, "edge(0.043)", at + out * 1e-3f, -out);
            // A bend that has a letter cut otherwise may have a triangle reach over what is
            // no letter at rest.
            if (wanted < 0) {
                ++outside;
                continue;
            }
            // On the border of two triangles either may be met, and they are as near each
            // other there as the field is to what it is measured from.
            QVERIFY2(std::abs(got.v - wanted) < 0.035f, qPrintable(QString("%1 and not %2").arg(got.v).arg(wanted)));
            const float h = 4e-3f;
            const auto along = [&](float u, float v) { return varyInputs(moved, t, 0.3f + u, 0.25f + v, VaryStance())[vary::firstPainted].v; };
            if (std::abs(along(h, 0) + along(-h, 0) - 2 * got.v) < 1e-5f && got.v < 0.99f) {
                const float wantedSlope = (along(h, 0) - along(-h, 0)) / (2 * h);
                QVERIFY2(std::abs(wantedSlope - got.s) < 0.02f, qPrintable(QString("a slope of %1 and not %2").arg(got.s).arg(wantedSlope)));
                ++looked;
            }
        }
        qInfo("%d triangles cut otherwise by the bend, %d of them over nothing, %d slopes", otherwise, outside, looked);
        QVERIFY(otherwise - outside > 10 && looked > 50);
    }

    // What the quick render and the window show is what the traced one has: the same
    // numbers, worked out once for both, for copies, for parts and for an export.
    void edgesInPictures() {
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Box', 'color': '#2050a0', 'vary': [{'where': 'smooth(0.35, 0.65, edge(0.17) + 0.3 * noise(x*9, y*9, z*9))',"
                                "  'color': '#e0d0c0', 'roughness': 0.3, 'metallic': '0.9 * edge(0.17)', 'emission': 'hollow(0.3)', 'bump': '-0.02 * edge(0.17)'}]},"
                                " {'op': 'inset', 'object': 'Box', 'faces': 'top', 'amount': 0.2, 'depth': -0.3}]"),
                 QString());
        SceneObject object = backend.objects().last();
        const qint64 before = EdgeField::made();
        const VaryScene scene = varyPictures(QVector<SceneObject>{object}, QHash<int, int>{{object.id, 128}});
        QCOMPARE(EdgeField::made(), before + 2); // One for each of the two widths.
        const VaryDraw *draw = scene.find(object.id, 0);
        QVERIFY(draw && draw->pictures);
        const PolyMesh drawn = drawnMesh(object);
        const Shading shading = drawnShading(object);
        const Mesh triangles = triangulate(drawn, shading, coordinatesOf(draw->layout));
        const VaryStance stance = VaryStance::of(object, drawn);
        const VaryCorners corners = VaryCorners::of(drawn, triangles, shading, object.material.vary.made(), stance);
        int looked = 0, worn = 0;
        const int size = draw->colorImage.width();
        for (int y = 0; y < size; y += 3)
            for (int x = 0; x < size; x += 3) {
                const TexelHit hit = texelHit(triangles, size, x, y);
                if (hit.triangle < 0 || hit.margin <= 0.002f)
                    continue;
                bool tilt = false;
                const QString wrong = disagreeAt(object, triangles, corners, stance, *draw, hit, x, y, &tilt);
                QVERIFY2(wrong.isEmpty(), qPrintable(QString("texel %1,%2: %3").arg(x).arg(y).arg(wrong)));
                ++looked, worn += qRed(draw->colorImage.pixel(x, y)) > 150;
            }
        qInfo("%d texels, %d worn", looked, worn);
        QVERIFY(looked > 1000 && worn > looked / 20 && worn < looked * 3 / 4);

        // A thousand copies, turned and moved: one picture, and nothing measured again.
        QVector<SceneObject> copies;
        for (int i = 0; i < 1000; ++i) {
            copies << object;
            copies.last().id = 1000 + i, copies.last().key = QString::number(i);
            copies.last().position = QVector3D(float(i), 0, 0), copies.last().rotation = QVector3D(0, float(i), 0);
        }
        const qint64 looks = EdgeField::looks();
        const VaryScene many = varyPictures(copies, QHash<int, int>());
        QCOMPARE(many.pictures, 1);
        QCOMPARE(EdgeField::made(), before + 2);
        QCOMPARE(EdgeField::looks(), looks);

        // Nor in the traced render, but for a copy of another size, whose edges are as
        // wide in the scene: of two that differ by a hair they are one.
        QVector<SceneObject> sizes{object, object, object};
        sizes[1].id = 2, sizes[1].scale = {2, 2, 2};
        sizes[2].id = 3, sizes[2].scale = {2.01f, 2.01f, 2.01f};
        for (const SceneObject &one : std::as_const(sizes)) {
            const PolyMesh mesh = drawnMesh(one);
            VaryCorners::of(mesh, triangulate(mesh), shading, one.material.vary.made(), VaryStance::of(one, mesh));
        }
        QCOMPARE(EdgeField::made(), before + 4);
        QVERIFY(varyPictures(sizes, QHash<int, int>()).pictures == 3);
    }

    // Two widths, and two painted numbers, make the same steps, and are not one picture.
    void widthsAndNamesHavePicturesOfTheirOwn() {
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'vary': [{'roughness': 'edge(0.1)'}]},"
                                " {'op': 'add', 'kind': 'cube', 'name': 'B', 'vary': [{'roughness': 'edge(0.3)'}]},"
                                " {'op': 'add', 'kind': 'cube', 'name': 'C', 'vary': [{'roughness': 'hollow(0.3)'}]},"
                                " {'op': 'add', 'kind': 'cube', 'name': 'D', 'vary': [{'roughness': 'one'}]},"
                                " {'op': 'add', 'kind': 'cube', 'name': 'E', 'vary': [{'roughness': 'two'}]}]"),
                 QString());
        QCOMPARE(varyPictures(backend.objects(), QHash<int, int>()).pictures, 5);
        // Nor are two sizes, also where the mesh has texture coordinates that fit either.
        Backend other;
        QCOMPARE(tried(other, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'vary': [{'roughness': 'edge(0.1)'}]}, {'op': 'unwrap', 'object': 'A'}]"), QString());
        QVector<SceneObject> sizes{other.objects().last(), other.objects().last()};
        QVERIFY(ownTextureCoordinates(sizes[0].mesh));
        sizes[1].id = sizes[0].id + 1, sizes[1].scale = {3, 3, 3};
        QCOMPARE(varyPictures(sizes, QHash<int, int>()).pictures, 2);
    }

    // The traced render at its own hits, on one of two materials of an object that is
    // stretched, and on a copy of another size: the edge ends where it is to.
    void tracedEdges() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        Backend backend;
        const QString worn = "[{'color': '#c00000', 'emission': 1}, {'where': 'edge(0.3) > 0.5', 'color': '#00c000'}]";
        QCOMPARE(tried(backend, QString("[{'op': 'add', 'kind': 'cube', 'name': 'Box', 'scale': [2, 1, 1]},"
                                        " {'op': 'paint', 'object': 'Box', 'material': 'Worn', 'faces': 'front', 'vary': %1},"
                                        " {'op': 'add', 'kind': 'cube', 'name': 'Small', 'position': [0, -1.5, 0], 'vary': %1},"
                                        " {'op': 'add', 'kind': 'cube', 'name': 'Large', 'position': [0, 1.5, 0], 'scale': [2, 2, 2], 'vary': %1},"
                                        " {'op': 'add', 'kind': 'camera', 'name': 'Eye', 'position': [0, 0, 8], 'lookAt': [0, 0, 0], 'height': 5, 'active': true}]").arg(worn)),
                 QString());
        PathTrace::Settings settings;
        settings.size = QSize(250, 250);
        settings.samples = 8;
        settings.denoise = false;
        QVector<SceneObject> shown = backend.objects();
        // As a copy has it: the very same formulas.
        shown[2].material = shown[1].material;
        QCOMPARE(shown[2].name, QString("Large"));
        const QImage picture = PathTrace::render(shown, shown.last(), backend.environment(), settings).image;
        QVERIFY(!picture.isNull());
        // A line down the middle of each front, a pixel being a fiftieth of a unit.
        const auto wornFrom = [&](float top, float bottom) {
            int from = -1;
            for (int y = int((2.5f - top) * 50) + 1; y < int((2.5f - bottom) * 50) - 1; ++y) {
                const QColor c = picture.pixelColor(125, y);
                if (from < 0 && c.red() > c.green())
                    from = y - int((2.5f - top) * 50);
            }
            return from;
        };
        for (const auto &[top, bottom] : {std::pair{0.5f, -0.5f}, {-1.0f, -2.0f}, {2.5f, 0.5f}}) {
            const int wide = wornFrom(top, bottom);
            QVERIFY2(std::abs(wide - 7.5f) < 1.6f, qPrintable(QString("the top %1 is worn for %2 pixels").arg(top).arg(wide)));
        }
    }

    // And the two renders beside each other, as they are drawn.
    void quickEdgesBesideTraced() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        QTemporaryDir folder;
        const QString path = folder.filePath("a.omablend");
        Backend backend;
        const QString worn = "'color': '#1030c0', 'vary': [{'where': 'smooth(0.4, 0.5, edge(0.2) + 0.25 * noise(x*7, y*7, z*7))', 'color': '#e0a010'}, {'where': 'hollow(0.25) > 0.4', 'color': '#c01010'}]";
        QCOMPARE(tried(backend, QString("[{'op': 'add', 'kind': 'cube', 'name': 'A', 'position': [-1.4, 0.5, 0], 'rotation': [0, 25, 0], %1},"
                                        " {'op': 'inset', 'object': 'A', 'faces': 'all', 'each': true, 'amount': 0.2, 'depth': -0.15},"
                                        " {'op': 'add', 'kind': 'cylinder', 'name': 'B', 'position': [0, 0.5, 0], 'scale': [1.3, 0.6, 1.3], %1},"
                                        " {'op': 'text', 'string': 'E', 'name': 'C', 'size': 1.4, 'depth': 0.4, 'position': [1.4, 0.3, 0], %1},"
                                        " {'op': 'add', 'kind': 'camera', 'name': 'Eye', 'position': [0, 2, 5], 'lookAt': [0, 0.5, 0], 'fov': 40},"
                                        " {'op': 'add', 'kind': 'sun', 'name': 'S', 'rotation': [-50, 30, 0], 'strength': 1}]").arg(worn)),
                 QString());
        QVERIFY(backend.saveAs(path));
        const auto drawn = [&](const QStringList &more, const QString &name) {
            QProcess run;
            run.start(OMABLEND, QStringList{"render", path, folder.filePath(name), "--size", "320x180"} + more);
            run.waitForFinished(120000);
            return QImage(folder.filePath(name)).convertToFormat(QImage::Format_RGB32);
        };
        const QImage quick = drawn({}, "quick.png");
        if (quick.isNull())
            SKIP_WITHOUT_GPU("There is no GPU renderer here.");
        const QImage traced = drawn({"--traced", "--samples", "64"}, "traced.png");
        QCOMPARE(traced.size(), quick.size());
        int looked = 0, other = 0, yellow = 0, red = 0;
        for (int y = 0; y < quick.height(); ++y)
            for (int x = 0; x < quick.width(); ++x) {
                const QColor a = quick.pixelColor(x, y), b = traced.pixelColor(x, y);
                if (a.saturation() < 60 && b.saturation() < 60)
                    continue;
                ++looked;
                const auto hue = [](const QColor &c) { return QVector3D(c.redF(), c.greenF(), c.blueF()).normalized(); };
                other += (hue(a) - hue(b)).length() > 0.35f;
                yellow += a.green() > a.blue() * 1.5, red += a.red() > 2 * a.green() && a.red() > 2 * a.blue();
            }
        qInfo("%d of %d coloured places differ; %d are worn and %d hollow", other, looked, yellow, red);
        QVERIFY(looked > 5000 && yellow > 800 && red > 200);
        QVERIFY2(other < looked * 0.06, qPrintable(QString("%1 of %2").arg(other).arg(looked)));
    }

    // An attribute called edge is read as it always was: only brackets make it
    // the measure. Without one, `describe` says what was meant.
    void anAttributeCalledEdge() {
        SceneObject object;
        object.kind = importedKind;
        object.mesh = makePrimitive("cube");
        QString why;
        QVERIFY(MaterialVary::read(list("[{'roughness': 'edge'}]"), &object.material.vary, &why));
        QStringList faults = varyFaults(object);
        QCOMPARE(faults.size(), 1);
        QVERIFY2(faults.first().contains("edge(0.05)"), qPrintable(faults.first()));
        Attribute painted;
        painted.name = "edge", painted.on = AttributeOn::Point, painted.type = AttributeType::Number;
        painted.values.fill(0.7f, object.mesh.vertices.size());
        object.mesh.attributes << painted;
        QCOMPARE(varyFaults(object), QStringList());
        QVERIFY(std::abs(onTop(object.mesh, "edge", 0.1f, 0.2f) - 0.7f) < 1e-5f);
        QVERIFY(std::abs(onTop(object.mesh, "edge * 10 + edge(0.1)", 0.1f, 0.2f) - 7) < 1e-4f);
        QVERIFY(std::abs(onTop(object.mesh, "edge * 10 + edge(0.1)", 0.499f, 0) - 8) < 0.05f);
    }

    // An edge so narrow that few places meet it is no layer that is hardly seen, and
    // a hollow where there is none is.
    void warnsOfEdgesRightly() {
        SceneObject object;
        object.kind = importedKind;
        object.mesh = makePrimitive("cube");
        QString why;
        QVERIFY(MaterialVary::read(list("[{'where': 'smooth(0.5, 0.7, edge(0.0015))', 'color': '#ffffff'}]"), &object.material.vary, &why));
        QCOMPARE(varyFaults(object, 8), QStringList());
        QVERIFY(MaterialVary::read(list("[{'where': 'hollow(0.1)', 'color': '#ffffff'}]"), &object.material.vary, &why));
        const QStringList faults = varyFaults(object);
        QCOMPARE(faults.size(), 1);
        QVERIFY2(faults.first().contains("0 everywhere"), qPrintable(faults.first()));
        QVERIFY(MaterialVary::read(list("[{'where': 'edge(0.0001)', 'color': '#ffffff'}]"), &object.material.vary, &why));
        object.scale = {500, 500, 500};
        const QStringList coarse = varyFaults(object, 128);
        QVERIFY2(coarse.join(' ').contains("very small for so large an object"), qPrintable(coarse.join(' ')));
    }

    // A dense mesh is looked at from so many places as it has, and no more: a bound
    // on the work, as a clock would be one on the machine.
    void edgesOfADenseMesh() {
        const PolyMesh terrain = noisyTerrain(200);
        const qint64 before = EdgeField::looks();
        onTop(terrain, "hollow(0.3)", 0.01f, 0.02f);
        const qint64 looks = EdgeField::looks() - before;
        qInfo("%lld looks for %lld points", qlonglong(looks), qlonglong(terrain.vertices.size()));
        QVERIFY(looks > 0 && looks < terrain.vertices.size() * 2);
        // One that is denser than it need be, from a part of them.
        const PolyMesh denser = noisyTerrain(400);
        const qint64 more = EdgeField::looks();
        onTop(denser, "hollow(1)", 0.01f, 0.02f);
        qInfo("%lld looks for %lld points", qlonglong(EdgeField::looks() - more), qlonglong(denser.vertices.size()));
        QVERIFY(EdgeField::looks() - more < denser.vertices.size() / 3);
        for (float x : {-2.3f, -1.1f, 0.4f, 1.7f, 2.9f})
            QVERIFY(std::abs(onTop(denser, "hollow(1)", x, 0.6f) - onTop(terrain, "hollow(1)", x, 0.6f)) < 0.07f);
        // And a flat one far larger than the width only along its edges.
        const qint64 then = EdgeField::looks();
        onTop(makePrimitive("cube"), "edge(0.05)", 0, 0, {30, 1, 30});
        const qint64 wide = EdgeField::looks() - then;
        qInfo("%lld looks for a slab 30 wide", qlonglong(wide));
        QVERIFY(wide < 1000000);
    }

    QImage pictureOf(const VaryPictureStore &store, int id, const char *map = "image") const {
        const QString path = store.drawMap(id, 0).value("texture").toMap().value(map).toString();
        return sceneimage::load(path);
    }

    int apart(const QImage &a, const QImage &b) const {
        if (a.size() != b.size() || a.isNull() || b.isNull())
            return 255;
        int most = 0;
        for (int y = 0; y < a.height(); ++y)
            for (int x = 0; x < a.width(); ++x)
                most = std::max(most, std::abs(qRed(a.pixel(x, y)) - qRed(b.pixel(x, y))));
        return most;
    }

    // Moving points keeps the faces, and used to leave the old picture: the
    // store only noticed a change of counts. The other picture is not made again.
    void movingPointsMakesNewPictures() {
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'vary': [{'roughness': '0.2 + 0.6 * x'}]},"
                                 " {'op': 'add', 'kind': 'sphere', 'name': 'B', 'vary': [{'roughness': '0.3 + 0.4 * height'}]}]"),
                 QString());
        QVector<SceneObject> objects = backend.objects();
        const int id = objects.first().id;
        VaryPictureStore store;
        store.prepare(objects, {});
        const qint64 made = store.made();
        const QImage first = pictureOf(store, id, "roughness");
        QVERIFY(!first.isNull());
        objects.first().mesh.vertices[0] += QVector3D(0.35f, 0.1f, 0);
        QCOMPARE(objects.first().mesh.faces.size(), backend.objects().first().mesh.faces.size());
        store.prepare(objects, {});
        QCOMPARE(store.made(), made + 1);
        QVERIFY2(apart(first, pictureOf(store, id, "roughness")) > 8, qPrintable(QString::number(apart(first, pictureOf(store, id, "roughness")))));
    }

    // Another object's place cannot change a picture. A camera step that leaves
    // the size alone used to make every picture again, because the view itself
    // was in the signature.
    void anotherObjectsPlaceMakesNoPicture() {
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'position': [0, 0, 0], 'vary': [{'roughness': '0.2 + 0.5 * height'}]},"
                                 " {'op': 'add', 'kind': 'sphere', 'name': 'Other', 'position': [4, 0, 0]}]"),
                 QString());
        QVector<SceneObject> objects = backend.objects();
        VaryPictureStore store;
        store.prepare(objects, {});
        const qint64 made = store.made();
        for (SceneObject &object : objects)
            if (object.name == "Other")
                object.position += QVector3D(3, 1, -2);
        store.prepare(objects, {});
        QCOMPARE(store.made(), made);

        VaryView view;
        view.known = true;
        view.picture = QSize(128, 128);
        view.eye = {0, 0, 6};
        view.ahead = {0, 0, -1};
        view.right = {1, 0, 0};
        view.up = {0, 1, 0};
        view.tanHalf = 0.5f;
        store.prepare(objects, view);
        const qint64 sized = store.made();
        view.eye = {0.2f, 0, 6};
        store.prepare(objects, view);
        QCOMPARE(store.made(), sized);
    }

    // A turn of the image changes which texels are sampled. The share used to
    // leave rotation out, so the old picture stayed.
    void aTextureTurnMakesANewPicture() {
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'vary': [{'roughness': '0.4 + 0.2 * height'}],"
                                 " 'texture': {'image': 'builtin:wood'}}]"),
                 QString());
        QVector<SceneObject> objects = backend.objects();
        VaryPictureStore store;
        store.prepare(objects, {});
        const qint64 made = store.made();
        const QImage first = pictureOf(store, objects.first().id);
        QVERIFY(!first.isNull());
        objects.first().material.texture.rotation = 90;
        store.prepare(objects, {});
        QVERIFY(store.made() > made);
        QVERIFY(apart(first, pictureOf(store, objects.first().id)) > 8);
    }

    void twoStoresDoNotDisturbEachOther() {
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'vary': [{'roughness': '0.2 + 0.6 * height'}]}]"), QString());
        const auto entries = [](const QString &path) {
            return QDir(path).exists() ? QDir(path).entryList(QDir::AllEntries | QDir::NoDotAndDotDot) : QStringList();
        };
        const QString temp = QDir::temp().filePath("omablend-vary");
        const QString slash = QStringLiteral("/tmp/omablend-vary");
        const bool hadTemp = QDir(temp).exists(), hadSlash = QDir(slash).exists();
        const QStringList tempBefore = entries(temp), slashBefore = entries(slash);
        QImage kept;
        {
            auto a = std::make_unique<VaryPictureStore>();
            auto b = std::make_unique<VaryPictureStore>();
            a->prepare(backend.objects(), {});
            b->prepare(backend.objects(), {});
            const int id = backend.objects().first().id;
            const QString pathA = a->drawMap(id, 0).value("texture").toMap().value("image").toString();
            const QString pathB = b->drawMap(id, 0).value("texture").toMap().value("image").toString();
            QVERIFY(pathA.startsWith("memory:"));
            QVERIFY(pathB.startsWith("memory:"));
            QVERIFY(pathA != pathB);
            kept = sceneimage::load(pathB);
            QVERIFY(!kept.isNull());
            a.reset();
            const QImage still = sceneimage::load(pathB);
            QVERIFY(!still.isNull());
            QCOMPARE(still.size(), kept.size());
            QCOMPARE(qRed(still.pixel(still.width() / 2, still.height() / 2)), qRed(kept.pixel(kept.width() / 2, kept.height() / 2)));
        }
        if (!hadTemp)
            QVERIFY2(!QDir(temp).exists(), qPrintable(temp));
        else
            QCOMPARE(entries(temp), tempBefore);
        if (!hadSlash)
            QVERIFY2(!QDir(slash).exists(), qPrintable(slash));
        else
            QCOMPARE(entries(slash), slashBefore);
    }

    // A second request that arrives before the first is adopted must not throw
    // the finished pictures away.
    void aStreamOfChangesStillShowsFinishedPictures() {
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'vary': [{'roughness': '0.15 + 0.7 * x'}]}]"), QString());
        QVector<SceneObject> first = backend.objects();
        QVector<SceneObject> second = first;
        second.first().mesh.vertices[0] += QVector3D(0.4f, 0, 0);
        const int id = first.first().id;
        const QString expected = varyPictures(first, VaryView{}).find(id, 0)->share;
        QVERIFY(!expected.isEmpty());
        VaryPictureStore store;
        QStringList shown;
        connect(&store, &VaryPictureStore::revisionChanged, &store, [&] { shown << store.drawMap(id, 0).value("share").toString(); });
        store.request(first, {});
        store.request(second, {});
        QTRY_VERIFY_WITH_TIMEOUT(!shown.isEmpty(), 20000);
        QCOMPARE(shown.first(), expected);
        QVERIFY(store.drawMap(id, 0).value("pictures").toBool());
    }

    void prepareDoesNotTurnAnEventLoop() {
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'vary': [{'roughness': '0.2 + 0.5 * height'}]}]"), QString());
        VaryPictureStore store;
        bool turned = false;
        QTimer timer;
        timer.setInterval(0);
        connect(&timer, &QTimer::timeout, &store, [&] { turned = true; });
        timer.start();
        store.prepare(backend.objects(), {});
        timer.stop();
        QVERIFY(!turned);
        QVERIFY(store.drawMap(backend.objects().first().id, 0).value("pictures").toBool());
    }
};

QTEST_MAIN(VaryTests)
#include "vary_tests.moc"
