#include "varypictures.h"

#include <QCryptographicHash>
#include <QFileInfo>
#include <QQuaternion>
#include <QThread>
#include <QVector2D>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <numeric>

#include "attributes.h"
#include "bake.h"
#include "materialparts.h"
#include "modifiers.h"
#include "parallel.h"
#include "picking.h"
#include "sceneimage.h"
#include "texcoords.h"
#include "texture.h"
#include "textureexport.h"
#include "unwrap.h"
#include "vary.h"

QByteArray packCoordinates(const QVector<QVector<QVector2D>> &coordinates);

namespace {

float linearOf(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
float srgbOf(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(std::max(0.0f, c), 1 / 2.4f) - 0.055f; }
int byteOf(float value) { return std::clamp(int(std::lround(std::clamp(value, 0.0f, 1.0f) * 255)), 0, 255); }

int powerOf(int pixels) {
    int size = VaryBudget::minSize;
    while (size < pixels && size < VaryBudget::maxSize)
        size *= 2;
    return size;
}

// Which inputs a formula reads, and which channels it writes. Told from the
// steps, so a layer that is the same on every copy can be shared, and one
// that is a single number needs no picture.
struct Needs {
    bool place = false, height = false, up = false, object = false, painted = false, measured = false;
    bool color = false, rough = false, metal = false, glow = false, bump = false;
    bool constant() const { return !place && !height && !up && !painted && !measured; }
};

Needs needsOf(const MaterialVary &vary) {
    Needs needs;
    if (!vary.isSet())
        return needs;
    needs.measured = vary.made().measures;
    const QVector<vary::Step> &steps = vary.made().steps;
    for (qsizetype i = 0; i < steps.size(); ++i) {
        const int op = int(steps.at(i).op) % vary::keepsBefore;
        if (op == vary::Load) {
            const int input = int(steps.at(i).a);
            if (input <= vary::Z)
                needs.place = true;
            else if (input == vary::Height)
                needs.height = true;
            else if (input == vary::Up)
                needs.up = true;
            else if (input == vary::Object)
                needs.object = true;
            else if (input >= vary::firstPainted && !vary.made().painted.value(input - vary::firstPainted).measured())
                needs.painted = true;
        } else if (op == vary::NoiseSame) {
            needs.place = true;
        } else if (op == vary::NoiseRows) {
            needs.place = true;
            i += 3;
        } else if (op == vary::Color || op == vary::Painted) {
            needs.color = true;
            if (op == vary::Painted)
                needs.painted = true;
        } else if (op == vary::Ramp) {
            needs.color = true;
            i += int(steps.at(i).a);
        } else if (op == vary::Rough) {
            needs.rough = true;
        } else if (op == vary::Metal) {
            needs.metal = true;
        } else if (op == vary::Glow) {
            needs.glow = true;
        } else if (op == vary::Bump) {
            needs.bump = true;
        }
    }
    return needs;
}

// A colour image the card will sample, V up, as sceneimage hands one over
// already flipped. Row 0 of the QImage is V = 1.
struct Sampled {
    QImage image;
    bool srgb = false, once = false;
    bool isSet() const { return !image.isNull(); }
    // Linear colour, and the alpha.
    void at(float u, float v, float *rgb, float *alpha) const {
        const int w = image.width(), h = image.height();
        const auto within = [&](float t) { return once ? std::clamp(t, 0.0f, 1.0f) : t - std::floor(t); };
        const float x = within(u) * w - 0.5f, y = (1 - within(v)) * h - 0.5f;
        const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
        const float fx = x - x0, fy = y - y0;
        float a[4][4];
        const int xs[2] = {x0, x0 + 1}, ys[2] = {y0, y0 + 1};
        for (int j = 0; j < 2; ++j)
            for (int i = 0; i < 2; ++i)
                texel(xs[i], ys[j], a[j * 2 + i]);
        for (int c = 0; c < 4; ++c) {
            const float mixed = (a[0][c] * (1 - fx) + a[1][c] * fx) * (1 - fy) + (a[2][c] * (1 - fx) + a[3][c] * fx) * fy;
            (c < 3 ? rgb[c] : *alpha) = mixed;
        }
    }

private:
    void texel(int x, int y, float *out) const {
        const int w = image.width(), h = image.height();
        x = once ? std::clamp(x, 0, w - 1) : (x % w + w) % w;
        y = once ? std::clamp(y, 0, h - 1) : (y % h + h) % h;
        const uchar *p = image.constScanLine(y) + 4 * x;
        for (int c = 0; c < 3; ++c)
            out[c] = srgb ? linearOf(p[c] / 255.0f) : p[c] / 255.0f;
        out[3] = p[3] / 255.0f;
    }
};

struct Maps {
    Sampled color, rough, metal, glow, normal, opacity, occlusion;
    bool holes = false;
};

Maps mapsOf(const SceneTexture &texture) {
    Maps maps;
    const auto load = [](const QString &path, bool srgb, bool once) {
        Sampled sampled;
        if (path.isEmpty())
            return sampled;
        sampled.image = sceneimage::load(path).convertToFormat(QImage::Format_RGBA8888);
        sampled.srgb = srgb;
        sampled.once = once;
        return sampled;
    };
    const bool once = liesOnce(texture.fit);
    maps.color = load(texture.image, true, once);
    maps.rough = load(texture.roughnessMap(), false, once);
    maps.metal = load(texture.metallic, false, once);
    maps.glow = load(texture.emission, true, once);
    maps.normal = load(texture.normalMap(), false, once);
    maps.opacity = load(texture.opacity, false, once);
    maps.occlusion = load(texture.occlusion, false, once);
    maps.holes = texture.isClear();
    return maps;
}

// The coordinates a picture is looked up by, the same ones the geometry is
// drawn with. A mesh that already lies in the square without overlapping
// keeps its own; anything else is unwrapped, as bake does, with a margin so
// a seam is not sampled from the next island.
struct Layout {
    QVector<QVector<QVector2D>> coordinates;
    bool own = false;
    QString error;
};

void hashBytes(QCryptographicHash *hash, const void *data, qsizetype bytes) {
    hash->addData(QByteArrayView(static_cast<const char *>(data), bytes));
}

Layout layoutOf(const PolyMesh &mesh, const QVector3D &scale, int size) {
    Layout layout;
    if (mesh.faces.isEmpty()) {
        layout.error = "it has no faces";
        return layout;
    }
    SceneObject probe;
    probe.mesh = mesh;
    probe.kind = "mesh";
    if (ownTextureCoordinates(mesh)) {
        const Bake::Layout check = Bake::layoutOf({probe});
        if (check.without < 0 && check.good()) {
            const Attribute *uv = ownTextureCoordinates(mesh);
            const float *next = uv->values.constData();
            layout.coordinates.resize(mesh.faces.size());
            for (int f = 0; f < mesh.faces.size(); ++f)
                for (int c = 0; c < mesh.faces[f].size(); ++c, next += 2)
                    layout.coordinates[f] << QVector2D(next[0], next[1]);
            layout.own = true;
            return layout;
        }
    }
    PolyMesh scaled = mesh;
    // At its size in the scene, so a long face is given more of the square
    // than a short one and a texel stays about the same length.
    if (scaled.unbent.size() == scaled.vertices.size())
        scaled.vertices = scaled.unbent;
    for (QVector3D &vertex : scaled.vertices)
        vertex *= scale;
    UnwrapOptions options;
    options.margin = std::min(0.05f, float(std::max(Bake::marginFor(size), 2)) / float(size));
    // Pictures are read from the surface, so a chart may stretch a little.
    // charted() projects large meshes; a cube or a cylinder still goes through
    // unwrapped(), which leaves fewer seams and is already quick.
    const Unwrapped laid = charted(scaled, options);
    if (!laid.ok()) {
        layout.error = laid.error;
        return layout;
    }
    const Attribute *uv = ownTextureCoordinates(laid.mesh);
    if (!uv || uv->values.size() != mesh.faces.cornerCount() * 2) {
        layout.error = "it can't be laid out flat";
        return layout;
    }
    const float *next = uv->values.constData();
    layout.coordinates.resize(mesh.faces.size());
    for (int f = 0; f < mesh.faces.size(); ++f)
        for (int c = 0; c < mesh.faces[f].size(); ++c, next += 2)
            layout.coordinates[f] << QVector2D(next[0], next[1]);
    return layout;
}

// The points the layout was made from: at rest when the mesh bends, at the
// object's scale, so a long face is a long edge here too.
QVector<QVector3D> placedPoints(const PolyMesh &mesh, const QVector3D &scale) {
    QVector<QVector3D> points = mesh.unbent.size() == mesh.vertices.size() ? mesh.unbent : mesh.vertices;
    for (QVector3D &point : points)
        point = QVector3D(point.x() * scale.x(), point.y() * scale.y(), point.z() * scale.z());
    return points;
}

float placedDiameter(const QVector<QVector3D> &points) {
    if (points.isEmpty())
        return 0;
    QVector3D low = points.first(), high = low;
    for (const QVector3D &point : points) {
        low.setX(std::min(low.x(), point.x())), low.setY(std::min(low.y(), point.y())), low.setZ(std::min(low.z(), point.z()));
        high.setX(std::max(high.x(), point.x())), high.setY(std::max(high.y(), point.y())), high.setZ(std::max(high.z(), point.z()));
    }
    const QVector3D center = (low + high) * 0.5f;
    float radius = 0;
    for (const QVector3D &point : points)
        radius = std::max(radius, (point - center).length());
    return 2 * radius;
}

// Texels across the square so that a screen pixel has about one, over all but a
// twentieth of the edges' length: a single sliver laid out small must not ask
// for a picture sixteen times as large. The islands share the square, so this
// is more than the object's footprint when a face gets only part of it.
float texelsAcross(const PolyMesh &mesh, const QVector3D &scale, const QVector<QVector<QVector2D>> &coordinates, int footprint) {
    const QVector<QVector3D> points = placedPoints(mesh, scale);
    const float diameter = placedDiameter(points);
    if (!(diameter > 0) || footprint <= 0)
        return 0;
    const float pixelsPerWorld = float(footprint) / diameter;
    std::vector<std::pair<float, float>> stretched; // Texels an edge asks for, and its length.
    double whole = 0;
    for (int f = 0; f < mesh.faces.size() && f < coordinates.size(); ++f) {
        const Face face = mesh.faces[f];
        if (coordinates[f].size() != face.size())
            continue;
        for (int c = 0; c < face.size(); ++c) {
            const int next = (c + 1) % face.size();
            if (face[c] < 0 || face[next] < 0 || face[c] >= points.size() || face[next] >= points.size())
                continue;
            const float world = (points[face[next]] - points[face[c]]).length();
            const float uv = (coordinates[f][next] - coordinates[f][c]).length();
            if (world > 1e-5f && uv > 1e-6f)
                stretched.push_back({world / uv * pixelsPerWorld, world}), whole += world;
        }
    }
    std::sort(stretched.begin(), stretched.end());
    double under = 0;
    for (const auto &[texels, world] : stretched)
        if (under += world; under >= 0.95 * whole)
            return texels;
    return 0;
}

// `footprint` is already a power of two: the picture changes by that class,
// not on every pixel the object grows, which is what the store's signature
// already hashes. The layout at 256 has the same margin, as a fraction, as
// every larger size, so those coordinates can be drawn at the chosen size.
int sizeFromLayout(const PolyMesh &mesh, const QVector3D &scale, int footprint, const Layout &laid) {
    const int base = powerOf(std::clamp(footprint, VaryBudget::minSize, VaryBudget::maxSize));
    float need = float(base);
    if (laid.error.isEmpty() && !laid.coordinates.isEmpty())
        if (const float across = texelsAcross(mesh, scale, laid.coordinates, base); across > 0)
            need = std::max(need, across);
    return powerOf(int(std::ceil(need)));
}

// Layouts by what they are made from. A thousand copies that each have a picture
// of their own are still one shape, which takes far longer to unwrap than to look up.
class Layouts {
public:
    // The gap between charts is that of a picture so large, or smaller where the
    // picture is. With a border there is half of one along the picture's edges too:
    // drawn repeating, as other programs do, a chart that reached one would get
    // the colours at the far side.
    explicit Layouts(int gapOf = 256, bool border = false) : m_gapOf(gapOf), m_border(border) {}
    const Layout &of(const PolyMesh &mesh, const QVector3D &scale, int size) {
        QCryptographicHash hash(QCryptographicHash::Sha1);
        const auto add = [&](const auto *data, qsizetype count) { hash.addData(QByteArrayView(reinterpret_cast<const char *>(data), count * qsizetype(sizeof *data))); };
        const QVector<QVector3D> &points = mesh.unbent.size() == mesh.vertices.size() ? mesh.unbent : mesh.vertices;
        add(points.constData(), points.size());
        for (const Face face : mesh.faces) {
            const int corners = int(face.size());
            add(&corners, 1), add(face.constData(), corners);
        }
        for (const QString &name : {uvName, seamName})
            if (const Attribute *one = attributeNamed(mesh, name)) {
                hash.addData(name.toUtf8() + QByteArray::number(int(one->on)) + QByteArray::number(int(one->type)));
                add(one->values.constData(), one->values.size());
            }
        // Only a small one has a margin of its own (see layoutOf()).
        const int margin = std::min(size, m_gapOf);
        add(&scale, 1), add(&margin, 1);
        const QByteArray key = hash.result();
        auto found = m_made.find(key);
        if (found == m_made.end()) {
            found = m_made.insert(key, layoutOf(mesh, scale, margin));
            const float edge = 1.0f / float(margin);
            if (m_border && !found->own)
                for (QVector<QVector2D> &face : found->coordinates)
                    for (QVector2D &corner : face)
                        corner = QVector2D(edge, edge) + corner * (1 - 2 * edge);
        }
        return *found;
    }

private:
    int m_gapOf;
    bool m_border;
    QHash<QByteArray, Layout> m_made;
};

// Triangle-texel tests the pictures this thread just made, summed across the
// groups. The window makes pictures on its own thread, so a test's count must
// not share a variable with that.
thread_local qint64 rasterTries = 0;
// Pictures worked out, not reused, in this process. The store and a test both
// read it; a picture thread and the window's thread may add to it together.

// Texels whose centres can lie in the triangle, including the 0.001 of
// barycentric slack the sample test allows. False when it has no area or
// misses the picture entirely.
bool texelsOf(const QVector2D &a, const QVector2D &b, const QVector2D &c, int size, int *x0, int *x1, int *y0, int *y1) {
    const float twice = (b.x() - a.x()) * (c.y() - a.y()) - (b.y() - a.y()) * (c.x() - a.x());
    if (!(std::abs(twice) > 1e-8f) || !std::isfinite(twice))
        return false;
    const float shortest = std::max(std::min({(b - a).length(), (c - b).length(), (a - c).length()}), 1e-12f);
    // How far, in UV, a centre 0.001 outside an edge still counts, plus a texel
    // so rounding the box onto whole texels does not drop one.
    float pad = 0.001f * std::abs(twice) / shortest + 1.0f / float(size);
    if (!std::isfinite(pad))
        pad = 1.0f / float(size);
    const float minU = std::min({a.x(), b.x(), c.x()}) - pad, maxU = std::max({a.x(), b.x(), c.x()}) + pad;
    const float minV = std::min({a.y(), b.y(), c.y()}) - pad, maxV = std::max({a.y(), b.y(), c.y()}) + pad;
    const float xLo = minU * float(size) - 0.5f, xHi = maxU * float(size) - 0.5f;
    // Row 0 is V = 1, so a higher V is a lower row.
    const float yLo = (1.0f - maxV) * float(size) - 0.5f, yHi = (1.0f - minV) * float(size) - 0.5f;
    if (xHi < -1e-3f || yHi < -1e-3f || xLo > float(size - 1) + 1e-3f || yLo > float(size - 1) + 1e-3f)
        return false;
    *x0 = std::clamp(int(std::floor(xLo - 1e-3f)), 0, size - 1);
    *x1 = std::clamp(int(std::floor(xHi + 1e-3f)), 0, size - 1);
    *y0 = std::clamp(int(std::floor(yLo - 1e-3f)), 0, size - 1);
    *y1 = std::clamp(int(std::floor(yHi + 1e-3f)), 0, size - 1);
    return *x0 <= *x1 && *y0 <= *y1;
}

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

struct Job {
    int id = 0, part = 0;
    QString name;
    PolyMesh mesh;
    MaterialVary vary;
    VaryStance stance;
    QColor color;
    float roughness = 0.6f, metallic = 0, emission = 0;
    SceneTexture texture;
    QString kind;
    Shading shading = Shading::Auto;
    int pixels = 256;
    int partCount = 0;
    Needs needs;
};

// What one picture is made from, apart from how large it is. shareKey hashes
// this with the size. The store's signature hashes it, and that size, for
// every picture it would show, so an edit is seen exactly when a picture
// would come out differently.
//
// In, because the pixels or the layout change with them:
// - the formulas, which part wears them, and how many parts the mesh has
// - shading, which decides the normals a formula and a bump read
// - the positions the formulas read: the unbent ones when the mesh is bent,
//   otherwise the vertices. drawnMesh has already applied modifiers, so their
//   result is these points and faces, not a separate input
// - the faces
// - the uv and seam attributes: a layout keeps its own coordinates, or parts
//   along the seams
// - painted attributes, when a formula reads one, and which it reads; the width
//   of an edge or a hollow
// - the scale, when place, up, an edge, a hollow, a bump, a layout that is not the mesh's own
//   coordinates, or a texture laid from the shape uses it
// - up, when a formula reads it
// - the object's own number, when a formula reads it and is not one number
//   for the whole object
// - colour, roughness, metallic and emission: what shows through the layers
// - when a texture is set: the paths that are sampled, the tile size, fit,
//   rotation, proportion, upright, alpha, cutoff, and the object's kind. A
//   file's size and modification time stand in for its contents, which is
//   when sceneimage reads the file again. A builtin does not change
//
// Out, because a picture does not change with them:
// - where the object stands, and how it is turned: a vary is carried along.
//   A turn can change the picture's size, and that size is hashed beside this
// - height does not read the scale. It is 0 to 1 along the unscaled Y
// - whether the object is shown: that only decides whether a picture is asked
//   for, which the signature sees by the picture being listed or not
// - the view, but for the size hashed beside this
// - another object's place, colour, or anything else
void hashPictureDepends(QCryptographicHash *hash, const Job &job) {
    const QVector<vary::Step> &steps = job.vary.made().steps;
    hashBytes(hash, steps.constData(), steps.size() * qsizetype(sizeof(vary::Step)));
    for (const MaterialVary::Painted &one : job.vary.made().painted)
        hash->addData(one.name.toUtf8() + ' ' + QByteArray::number(one.part) + ' ' + QByteArray::number(int(one.color)) + ' ' + QByteArray::number(double(one.width), 'g', 9) + ' ');
    hash->addData(QByteArray::number(job.part));
    hash->addData(QByteArray::number(job.partCount));
    hash->addData(QByteArray::number(int(job.shading)));
    const bool bent = !job.mesh.unbent.isEmpty() && job.mesh.unbent.size() == job.mesh.vertices.size();
    hash->addData(bent ? "bent" : "still");
    const QVector<QVector3D> &points = bent ? job.mesh.unbent : job.mesh.vertices;
    hashBytes(hash, points.constData(), points.size() * qsizetype(sizeof(QVector3D)));
    for (const Face face : job.mesh.faces) {
        hashBytes(hash, face.constData(), face.size() * qsizetype(sizeof(int)));
        hash->addData("*");
    }
    const auto hashAttribute = [&](const Attribute *one) {
        if (!one) {
            hash->addData("-");
            return;
        }
        hash->addData(one->name.toUtf8());
        hash->addData(QByteArray::number(int(one->on)));
        hash->addData(QByteArray::number(int(one->type)));
        hashBytes(hash, one->values.constData(), one->values.size() * qsizetype(sizeof(float)));
    };
    hashAttribute(attributeNamed(job.mesh, uvName));
    hashAttribute(attributeNamed(job.mesh, seamName));
    if (job.needs.painted)
        for (const Attribute &attribute : job.mesh.attributes)
            hashAttribute(&attribute);
    // Own coordinates are kept as they are. A layout made from the shape is at
    // the object's scale, so a long face gets more of the square. A texture
    // laid from the shape is tiled at that scale too; one laid on the mesh's
    // own coordinates is not.
    const bool layoutScaled = !ownTextureCoordinates(job.mesh);
    const bool textureScaled = job.texture.isSet() && !laidByItsOwn(job.mesh, job.texture.fit);
    if (job.needs.place || job.needs.up || job.needs.measured || job.needs.bump || layoutScaled || textureScaled)
        hashBytes(hash, &job.stance.scale, sizeof job.stance.scale);
    if (job.needs.up)
        hashBytes(hash, &job.stance.up, sizeof job.stance.up);
    if (job.needs.object && !job.needs.constant())
        hashBytes(hash, &job.stance.number, sizeof job.stance.number);
    const auto number = [&](float value) { hash->addData(QByteArray::number(double(value), 'g', 6)); };
    number(linearOf(job.color.redF()));
    number(linearOf(job.color.greenF()));
    number(linearOf(job.color.blueF()));
    number(job.roughness);
    number(job.metallic);
    number(job.emission);
    if (job.texture.isSet()) {
        const auto hashPath = [&](const QString &path) {
            hash->addData(path.toUtf8());
            if (path.isEmpty() || sceneimage::isBuiltin(path) || sceneimage::isMemory(path))
                return;
            const QFileInfo info(path);
            hash->addData(QByteArray::number(info.exists() ? info.size() : qint64(-1)));
            hash->addData(QByteArray::number(info.lastModified().toMSecsSinceEpoch()));
        };
        hashPath(job.texture.image);
        hashPath(job.texture.roughnessMap());
        hashPath(job.texture.metallic);
        hashPath(job.texture.emission);
        hashPath(job.texture.normalMap());
        hashPath(job.texture.opacity);
        hashPath(job.texture.occlusion);
        number(job.texture.tileSize());
        number(job.texture.rotation);
        number(job.texture.proportion());
        hash->addData(job.texture.upright() ? "up" : "flat");
        hash->addData(QByteArray::number(int(job.texture.fit)));
        hash->addData(textureAlphaName(job.texture.alpha).toUtf8());
        number(job.texture.cutoff);
        hash->addData(job.kind.toUtf8());
    }
}

QString shareKey(const Job &job, int size) {
    QCryptographicHash hash(QCryptographicHash::Sha1);
    hashPictureDepends(&hash, job);
    hash.addData(QByteArray::number(size));
    return QString::fromLatin1(hash.result().toHex());
}

struct Made {
    QImage color, roughness, metallic, emission, normal, occlusion;
    float emissionFactor = 0;
    QString error;
    qint64 bytes = 0;
};

int channelsOf(const QImage &image) { return image.format() == QImage::Format_Grayscale8 ? 1 : 4; }

void readTexel(const QImage &image, int x, int y, float *out) {
    const uchar *p = image.constScanLine(y);
    if (image.format() == QImage::Format_Grayscale8) {
        out[0] = p[x];
        return;
    }
    p += 4 * x;
    for (int c = 0; c < 4; ++c)
        out[c] = p[c];
}

void writeTexel(QImage *image, int x, int y, const float *value) {
    uchar *p = image->scanLine(y);
    if (image->format() == QImage::Format_Grayscale8) {
        p[x] = uchar(std::clamp(int(std::lround(value[0])), 0, 255));
        return;
    }
    p += 4 * x;
    for (int c = 0; c < 4; ++c)
        p[c] = uchar(std::clamp(int(std::lround(value[c])), 0, 255));
}

void fillOutward(QImage *image, std::vector<char> *covered, int rings) {
    const int size = image->width();
    const bool grey = image->format() == QImage::Format_Grayscale8;
    for (int ring = 0; ring < rings; ++ring) {
        std::vector<char> next = *covered;
        for (int y = 0; y < size; ++y) {
            uchar *row = image->scanLine(y);
            for (int x = 0; x < size; ++x) {
                const size_t at = size_t(y) * size_t(size) + size_t(x);
                if (covered->at(at))
                    continue;
                int sum[4] = {}, count = 0;
                for (int j = std::max(0, y - 1); j <= std::min(size - 1, y + 1); ++j)
                    for (int i = std::max(0, x - 1); i <= std::min(size - 1, x + 1); ++i) {
                        const size_t beside = size_t(j) * size_t(size) + size_t(i);
                        if (!covered->at(beside))
                            continue;
                        const uchar *from = image->constScanLine(j);
                        if (grey)
                            sum[0] += from[i];
                        else {
                            from += 4 * i;
                            for (int c = 0; c < 4; ++c)
                                sum[c] += from[c];
                        }
                        ++count;
                    }
                if (count == 0)
                    continue;
                if (grey)
                    row[x] = uchar(sum[0] / count);
                else {
                    uchar *to = row + 4 * x;
                    for (int c = 0; c < 4; ++c)
                        to[c] = uchar(sum[c] / count);
                }
                next[at] = 1;
            }
        }
        *covered = std::move(next);
    }
}

// The rest of the square, as bake fills a picture: each empty texel from ever
// coarser copies, each the mean of what is already there. Two rings are not
// enough once the card builds mipmaps, or an island is smaller than a texel:
// what is left black is sampled, and a seam or a whole letter goes dark.
void fillFromCoarser(QImage *image, const std::vector<char> &covered) {
    const int size = image->width();
    if (size <= 1 || image->height() != size)
        return;
    if (std::none_of(covered.cbegin(), covered.cend(), [](char bit) { return bit != 0; }))
        return;
    const int channels = channelsOf(*image);
    struct Level {
        int size = 0;
        std::vector<float> values;
        std::vector<float> has;
    };
    // The picture itself is read and written where it is: as numbers it would be
    // four times as large, beside all its coarser copies.
    const auto coarser = [channels](int n, const auto &valueAt, const auto &has) {
        Level level;
        level.size = (n + 1) / 2;
        level.values.assign(size_t(level.size) * size_t(level.size) * size_t(channels), 0);
        level.has.assign(size_t(level.size) * size_t(level.size), 0);
        for (int y = 0; y < n; ++y)
            for (int x = 0; x < n; ++x) {
                const size_t from = size_t(y) * size_t(n) + size_t(x);
                if (!(has[from] > 0))
                    continue;
                float pixel[4];
                valueAt(x, y, pixel);
                const float weight = float(has[from]);
                const size_t to = size_t(y / 2) * size_t(level.size) + size_t(x / 2);
                level.has[to] += weight;
                for (int c = 0; c < channels; ++c)
                    level.values[to * size_t(channels) + size_t(c)] += pixel[c] * weight;
            }
        for (size_t i = 0; i < level.has.size(); ++i)
            if (level.has[i] > 0) {
                for (int c = 0; c < channels; ++c)
                    level.values[i * size_t(channels) + size_t(c)] /= level.has[i];
                level.has[i] = 1;
            }
        return level;
    };
    std::vector<Level> levels;
    levels.push_back(coarser(size, [&](int x, int y, float *pixel) { readTexel(*image, x, y, pixel); }, covered));
    while (levels.back().size > 1) {
        const Level &last = levels.back();
        Level next = coarser(last.size, [&](int x, int y, float *pixel) {
            const float *from = &last.values[(size_t(y) * size_t(last.size) + size_t(x)) * size_t(channels)];
            std::copy(from, from + channels, pixel);
        }, last.has);
        levels.push_back(std::move(next));
    }
    const auto fillFrom = [channels](const Level &level, int n, const auto &mask, const auto &write) {
        for (int y = 0; y < n; ++y)
            for (int x = 0; x < n; ++x) {
                const size_t at = size_t(y) * size_t(n) + size_t(x);
                if (mask[at] > 0)
                    continue;
                const float fx = std::clamp((x + 0.5f) / 2 - 0.5f, 0.0f, float(level.size) - 1);
                const float fy = std::clamp((y + 0.5f) / 2 - 0.5f, 0.0f, float(level.size) - 1);
                const int i = std::min(int(fx), std::max(0, level.size - 2));
                const int j = std::min(int(fy), std::max(0, level.size - 2));
                const int ii = std::min(i + 1, level.size - 1), jj = std::min(j + 1, level.size - 1);
                const float tx = fx - i, ty = fy - j;
                const auto value = [&](int a, int b, int c) {
                    return level.values[(size_t(b) * size_t(level.size) + size_t(a)) * size_t(channels) + size_t(c)];
                };
                float pixel[4];
                for (int c = 0; c < channels; ++c) {
                    const float top = value(i, j, c) * (1 - tx) + value(ii, j, c) * tx;
                    const float bottom = value(i, jj, c) * (1 - tx) + value(ii, jj, c) * tx;
                    pixel[c] = top * (1 - ty) + bottom * ty;
                }
                write(x, y, pixel);
            }
    };
    for (size_t i = levels.size() - 1; i > 0; --i) {
        Level &finer = levels[i - 1];
        fillFrom(levels[i], finer.size, finer.has, [&](int x, int y, const float *pixel) {
            std::copy(pixel, pixel + channels, &finer.values[(size_t(y) * size_t(finer.size) + size_t(x)) * size_t(channels)]);
        });
    }
    fillFrom(levels[0], size, covered, [&](int x, int y, const float *pixel) { writeTexel(image, x, y, pixel); });
}

Made rasterize(const Job &job, const Layout &layout, int size, bool oneThread = false) {
    Made made;
    const Shading shading = job.shading;
    const Mesh triangles = triangulate(job.mesh, shading, layout.coordinates);
    const VaryCorners corners = VaryCorners::of(job.mesh, triangles, shading, job.vary.made(), job.stance);
    const QVector<int> ofFaces = partOfFaces(job.mesh, job.partCount);
    const qsizetype count = triangles.indices.size() / 3;
    QVector<int> which;
    which.reserve(int(count));
    for (qsizetype t = 0; t < count; ++t) {
        const int face = triangles.faceOf.value(t);
        if (!ofFaces.isEmpty() && ofFaces.value(face) != job.part)
            continue;
        which << int(t);
    }
    if (which.isEmpty()) {
        made.error = "nothing wears it";
        return made;
    }
    const Maps maps = mapsOf(job.texture);
    const QVector<QVector<QVector2D>> tiling = job.texture.isSet() ? textureCoordinates(job.mesh, textureMapping(job.kind, job.stance.scale, job.texture))
                                                                    : QVector<QVector<QVector2D>>();
    // The tiling's coordinates by triangle corner. Hunting a face corner by
    // distance takes the wrong one when two corners sit in one place, or when
    // the mesh is smaller than that hunt. Cutting the mesh again with the
    // tiling as its coordinates lists the same triangles in the same order.
    std::vector<QVector2D> tiledCorners;
    if (!tiling.isEmpty()) {
        const Mesh tiled = triangulate(job.mesh, shading, tiling);
        const bool sameOrder = tiled.faceOf == triangles.faceOf && tiled.indices.size() == triangles.indices.size();
        Q_ASSERT(sameOrder);
        if (!sameOrder) {
            made.error = "the texture triangles are not in the same order";
            return made;
        }
        tiledCorners.resize(size_t(count) * 3);
        for (qsizetype t = 0; t < count; ++t) {
            const quint32 *here = &triangles.indices[3 * t];
            const quint32 *there = &tiled.indices[3 * t];
            if (triangles.positions.at(int(here[0])) != tiled.positions.at(int(there[0]))
                || triangles.positions.at(int(here[1])) != tiled.positions.at(int(there[1]))
                || triangles.positions.at(int(here[2])) != tiled.positions.at(int(there[2]))) {
                Q_ASSERT(false);
                made.error = "the texture triangles are not in the same order";
                return made;
            }
            for (int k = 0; k < 3; ++k)
                tiledCorners[size_t(t) * 3 + size_t(k)] = tiled.texcoords.at(int(there[k]));
        }
    }
    const auto tiledUv = [&](int triangle, float w, float along, float up) {
        if (tiledCorners.empty())
            return QVector2D();
        const QVector2D *at = &tiledCorners[size_t(triangle) * 3];
        return at[0] * w + at[1] * along + at[2] * up;
    };
    // One box per triangle this part wears, in triangle order so a tie keeps
    // the lower one whichever row a thread owns.
    struct Span {
        int index = 0;
        QVector2D uv[3];
        int x0 = 0, x1 = -1, y0 = 0, y1 = -1;
    };
    std::vector<Span> spans;
    spans.reserve(size_t(which.size()));
    for (int index : which) {
        const quint32 *corner = &triangles.indices[3 * index];
        if (triangles.texcoords.size() <= int(corner[0]) || triangles.texcoords.size() <= int(corner[1]) || triangles.texcoords.size() <= int(corner[2]))
            continue;
        Span span;
        span.index = index;
        span.uv[0] = triangles.texcoords.at(int(corner[0]));
        span.uv[1] = triangles.texcoords.at(int(corner[1]));
        span.uv[2] = triangles.texcoords.at(int(corner[2]));
        if (!texelsOf(span.uv[0], span.uv[1], span.uv[2], size, &span.x0, &span.x1, &span.y0, &span.y1))
            continue;
        spans.push_back(span);
    }
    struct Winner {
        int triangle = -1;
        float along = 0, up = 0, margin = -1;
    };
    // One that no formula or picture changes is a number, and has no picture.
    const bool bumps = job.needs.bump || maps.normal.isSet(), roughs = job.needs.rough || maps.rough.isSet(),
               metals = job.needs.metal || maps.metal.isSet(), glows = job.needs.glow || maps.glow.isSet() || job.emission > 0;
    // Linear glow colour times its strength, so the one factor the material can
    // hold can be the most and the picture the share of it.
    std::vector<float> glowLight(glows ? size_t(size) * size_t(size) * 3 : 0, 0);
    made.color = QImage(size, size, QImage::Format_RGBA8888);
    made.color.fill(Qt::black);
    // One number each. The card holds them as a single byte (see SharedImage
    // grey), and Qt takes that, so the picture is stored that way too.
    if (roughs) {
        made.roughness = QImage(size, size, QImage::Format_Grayscale8);
        made.roughness.fill(Qt::black);
    }
    if (metals) {
        made.metallic = QImage(size, size, QImage::Format_Grayscale8);
        made.metallic.fill(Qt::black);
    }
    if (glows) {
        made.emission = QImage(size, size, QImage::Format_RGBA8888);
        made.emission.fill(Qt::black);
    }
    if (bumps) {
        made.normal = QImage(size, size, QImage::Format_RGBA8888);
        made.normal.fill(QColor(128, 128, 255));
    }
    // No formula says how much light from all around a place gets: only a picture does.
    if (maps.occlusion.isSet()) {
        made.occlusion = QImage(size, size, QImage::Format_Grayscale8);
        made.occlusion.fill(Qt::black);
    }
    std::vector<char> covered(size_t(size) * size_t(size), 0);
    std::vector<float> glowMost(size_t(mostRuns()), 0);
    std::vector<qint64> runTries(size_t(mostRuns()), 0);

    // A few rows at a time, as what each texel found is larger than its pictures
    // and is done with once they are written.
    const int together = 64;
    const auto rows = [&](int begin, int end, std::vector<Winner> &winners, qint64 &tries, float &localMost) {
        winners.assign(size_t(end - begin) * size_t(size), Winner());
        // Walk each triangle over the texels it can cover, and only the rows
        // this thread owns, so two threads never write one texel. A later
        // triangle replaces one only when its margin is strictly larger, which
        // is the old rule: the largest inner margin wins, and a tie stays with
        // the lower triangle.
        for (const Span &span : spans) {
            const int y0 = std::max(begin, span.y0), y1 = std::min(end - 1, span.y1);
            if (y0 > y1)
                continue;
            for (int y = y0; y <= y1; ++y) {
                const float v = 1.0f - (y + 0.5f) / float(size);
                Winner *row = &winners[size_t(y - begin) * size_t(size)];
                for (int x = span.x0; x <= span.x1; ++x) {
                    ++tries;
                    float along = 0, up = 0;
                    if (!barycentric(span.uv[0], span.uv[1], span.uv[2], (x + 0.5f) / float(size), v, &along, &up))
                        continue;
                    const float margin = std::min({along, up, 1 - along - up});
                    if (margin > row[x].margin)
                        row[x] = {span.index, along, up, margin};
                }
            }
        }
        for (int y = begin; y < end; ++y) {
            uchar *colorRow = made.color.scanLine(y);
            uchar *roughRow = made.roughness.isNull() ? nullptr : made.roughness.scanLine(y);
            uchar *metalRow = made.metallic.isNull() ? nullptr : made.metallic.scanLine(y);
            uchar *glowRow = made.emission.isNull() ? nullptr : made.emission.scanLine(y);
            uchar *normalRow = made.normal.isNull() ? nullptr : made.normal.scanLine(y);
            uchar *occlusionRow = made.occlusion.isNull() ? nullptr : made.occlusion.scanLine(y);
            const Winner *row = &winners[size_t(y - begin) * size_t(size)];
            for (int x = 0; x < size; ++x) {
                if (row[x].triangle < 0)
                    continue;
                const int triangle = row[x].triangle;
                const float along = row[x].along, up = row[x].up;
                const quint32 *corner = &triangles.indices[3 * triangle];
                const float w = 1 - along - up;
                vary::Look look;
                const QVector3D base = job.color.isValid() ? QVector3D(linearOf(job.color.redF()), linearOf(job.color.greenF()), linearOf(job.color.blueF()))
                                                           : QVector3D(0.5f, 0.5f, 0.5f);
                look.color[0] = base.x(), look.color[1] = base.y(), look.color[2] = base.z();
                look.roughness = job.roughness;
                look.metallic = job.metallic;
                look.emission = job.emission;
                float alpha = 1;
                if (maps.color.isSet() || maps.rough.isSet() || maps.metal.isSet() || maps.glow.isSet() || maps.opacity.isSet() || occlusionRow) {
                    const QVector2D at = tiledUv(triangle, w, along, up);
                    if (maps.color.isSet()) {
                        float rgb[3], a = 1;
                        maps.color.at(at.x(), at.y(), rgb, &a);
                        look.color[0] *= rgb[0], look.color[1] *= rgb[1], look.color[2] *= rgb[2];
                        if (!maps.opacity.isSet() && maps.holes)
                            alpha = a;
                    }
                    if (maps.opacity.isSet()) {
                        float rgb[3], a = 1;
                        maps.opacity.at(at.x(), at.y(), rgb, &a);
                        alpha = rgb[0];
                    }
                    if (occlusionRow) {
                        float rgb[3], a = 1;
                        maps.occlusion.at(at.x(), at.y(), rgb, &a);
                        occlusionRow[x] = uchar(byteOf(rgb[0]));
                    }
                    if (maps.rough.isSet()) {
                        float rgb[3], a = 1;
                        maps.rough.at(at.x(), at.y(), rgb, &a);
                        look.roughness *= rgb[0];
                    }
                    if (maps.metal.isSet()) {
                        float rgb[3], a = 1;
                        maps.metal.at(at.x(), at.y(), rgb, &a);
                        look.metallic *= rgb[0];
                    }
                }
                vary::run(job.vary.made().steps, varyInputs(corners, triangle, along, up, job.stance), &look);
                const QVector3D n0 = triangles.normals[corner[0]], n1 = triangles.normals[corner[1]], n2 = triangles.normals[corner[2]];
                QVector3D geometric = n0 * w + n1 * along + n2 * up;
                if (geometric.lengthSquared() > 0)
                    geometric.normalize();
                else
                    geometric = {0, 1, 0};
                const QVector3D tangent = triangles.tangents.value(corner[0]) * w + triangles.tangents.value(corner[1]) * along + triangles.tangents.value(corner[2]) * up;
                const QVector3D binormal = triangles.binormals.value(corner[0]) * w + triangles.binormals.value(corner[1]) * along
                    + triangles.binormals.value(corner[2]) * up;
                // A bump is as high as it says in the scene, whatever the object's scale, and lies
                // over what the normal map makes, as in the traced render (see varied()).
                QVector3D bumpedNormal = geometric;
                const bool mapped = maps.normal.isSet() && !tiling.isEmpty();
                if (job.needs.bump || mapped) {
                    const QVector3D scale = job.stance.scale;
                    const auto scene = [&](QVector3D v) { return QVector3D(v.x() * scale.x(), v.y() * scale.y(), v.z() * scale.z()); };
                    QVector3D normal(geometric.x() / (scale.x() == 0 ? 1 : scale.x()), geometric.y() / (scale.y() == 0 ? 1 : scale.y()),
                                     geometric.z() / (scale.z() == 0 ? 1 : scale.z()));
                    if (normal.lengthSquared() > 0)
                        normal.normalize();
                    if (mapped) {
                        const QVector2D at = tiledUv(triangle, w, along, up);
                        float rgb[3], a = 1;
                        maps.normal.at(at.x(), at.y(), rgb, &a);
                        const QVector3D t = scene(tangent), b = scene(binormal);
                        if (t.lengthSquared() > 0 && b.lengthSquared() > 0)
                            normal = (t.normalized() * (rgb[0] * 2 - 1) + b.normalized() * (rgb[1] * 2 - 1) + normal * std::max(0.05f, rgb[2] * 2 - 1)).normalized();
                    }
                    if (job.needs.bump) {
                        const QVector3D a = triangles.positions[corner[0]];
                        normal = bumped(normal, scene(triangles.positions[corner[1]] - a), scene(triangles.positions[corner[2]] - a), look.height);
                    }
                    const QVector3D back = scene(normal);
                    const float length = back.length();
                    bumpedNormal = length > 0 ? back / length : geometric;
                }
                const QVector3D encoded = inTangents(tangent, binormal, geometric, bumpedNormal);
                float glowColor[3] = {look.color[0], look.color[1], look.color[2]};
                if (maps.glow.isSet()) {
                    const QVector2D at = tiledUv(triangle, w, along, up);
                    if (!tiling.isEmpty()) {
                        float a = 1;
                        maps.glow.at(at.x(), at.y(), glowColor, &a);
                    }
                }
                localMost = std::max(localMost, look.emission);
                const size_t at = size_t(y) * size_t(size) + size_t(x);
                covered[at] = 1;
                uchar *to = colorRow + 4 * x;
                to[0] = uchar(byteOf(srgbOf(look.color[0]))), to[1] = uchar(byteOf(srgbOf(look.color[1]))), to[2] = uchar(byteOf(srgbOf(look.color[2])));
                to[3] = uchar(byteOf(alpha));
                if (roughRow)
                    roughRow[x] = uchar(byteOf(look.roughness));
                if (metalRow)
                    metalRow[x] = uchar(byteOf(look.metallic));
                // The strength is recovered from the factor, so a texel stores
                // the colour only. The factor is the most, filled in after.
                if (glowRow) {
                    for (int c = 0; c < 3; ++c)
                        glowLight[at * 3 + size_t(c)] = glowColor[c] * look.emission;
                    glowRow[4 * x + 3] = 255;
                }
                if (normalRow) {
                    normalRow[4 * x] = uchar(byteOf(encoded.x() * 0.5f + 0.5f));
                    normalRow[4 * x + 1] = uchar(byteOf(encoded.y() * 0.5f + 0.5f));
                    normalRow[4 * x + 2] = uchar(byteOf(encoded.z() * 0.5f + 0.5f));
                    normalRow[4 * x + 3] = 255;
                }
            }
        }
    };
    const auto work = [&](qsizetype begin, qsizetype end, int run) {
        std::vector<Winner> winners;
        qint64 tries = 0;
        float localMost = 0;
        for (int y = int(begin); y < int(end); y += together)
            rows(y, std::min(y + together, int(end)), winners, tries, localMost);
        runTries[size_t(run)] = tries;
        glowMost[size_t(run)] = localMost;
    };
    // Rows don't share a texel, so the threads write disjoint bytes.
    inRuns(size, oneThread ? size : 8, work);
    for (qint64 n : runTries)
        rasterTries += n;
    made.emissionFactor = *std::max_element(glowMost.cbegin(), glowMost.cend());
    if (glows && made.emissionFactor > 1e-6f) {
        for (int y = 0; y < size; ++y) {
            uchar *row = made.emission.scanLine(y);
            for (int x = 0; x < size; ++x) {
                const size_t at = size_t(y) * size_t(size) + size_t(x);
                if (!covered[at])
                    continue;
                const float *light = &glowLight[at * 3];
                row[4 * x] = uchar(byteOf(srgbOf(light[0] / made.emissionFactor)));
                row[4 * x + 1] = uchar(byteOf(srgbOf(light[1] / made.emissionFactor)));
                row[4 * x + 2] = uchar(byteOf(srgbOf(light[2] / made.emissionFactor)));
                row[4 * x + 3] = 255;
            }
        }
    }
    // Two rings, then the rest from coarser copies, as a bake fills. Each map
    // keeps its own mask: they were written on the same texels, and a grown
    // mask would leave a margin the black, or the flat normal, it was cleared to.
    glowLight = {};
    const int rings = 2;
    const std::vector<char> written = covered;
    const auto dilate = [&](QImage *image, std::vector<char> there) {
        if (image->isNull())
            return;
        fillOutward(image, &there, rings);
        fillFromCoarser(image, there);
    };
    dilate(&made.color, covered);
    dilate(&made.roughness, written);
    dilate(&made.metallic, written);
    dilate(&made.emission, written);
    dilate(&made.normal, written);
    dilate(&made.occlusion, written);
    const auto bytes = [](const QImage &image) {
        if (image.isNull())
            return qint64(0);
        const int channels = image.format() == QImage::Format_Grayscale8 ? 1 : 4;
        return qint64(image.width()) * image.height() * channels;
    };
    made.bytes = bytes(made.color) + bytes(made.roughness) + bytes(made.metallic) + bytes(made.emission) + bytes(made.normal) + bytes(made.occlusion);
    return made;
}

bool varies(const SceneObject &object) {
    return object.material.vary.isSet()
        || std::any_of(object.parts.cbegin(), object.parts.cend(), [](const MaterialPart &part) { return part.material.vary.isSet(); });
}

// An object that others give off copies of: where those are, near enough, and how
// many times as large as it.
struct GivenOff {
    const SceneObject *from;
    float size;
};

QMultiHash<QString, GivenOff> givenOff(const QVector<SceneObject> &objects) {
    QMultiHash<QString, GivenOff> found;
    const auto note = [&](const SceneObject &from, const Particles &one) {
        if (one.look == Particles::Look::Copies)
            found.insert(one.copies, {&from, one.ownSize() * (1 + one.sizeSpread)});
    };
    for (const SceneObject &object : objects)
        for (const Particles &one : object.particles) {
            note(object, one);
            for (const Particles &child : one.children)
                note(object, child);
        }
    return found;
}

// How large each of them that varies is in the picture, the hidden ones left out
// unless there are copies of them. The others need no picture, and to measure one
// looks at all of its points.
QHash<int, int> footprintsOf(const QVector<SceneObject> &objects, const VaryView &view) {
    QHash<int, int> pixels;
    const QMultiHash<QString, GivenOff> copies = givenOff(objects);
    for (const SceneObject &object : objects) {
        if (!object.hasMesh() || !varies(object))
            continue;
        if (object.visible)
            pixels.insert(object.id, varyFootprint(object, view));
        for (auto one = copies.constFind(object.key); one != copies.cend() && one.key() == object.key; ++one) {
            SceneObject copy = object;
            copy.position = one->from->position;
            copy.scale *= one->size;
            pixels.insert(object.id, std::max(pixels.value(object.id), varyFootprint(copy, view)));
        }
    }
    return pixels;
}

QVector<Job> jobsOf(const QVector<SceneObject> &objects, const QHash<int, int> &pixels) {
    QVector<Job> jobs;
    for (const SceneObject &object : objects) {
        if (!(object.visible || pixels.contains(object.id)) || !object.hasMesh())
            continue;
        if (!varies(object))
            continue;
        const PolyMesh mesh = drawnMesh(object);
        const VaryStance stance = VaryStance::of(object, mesh);
        const WornMaterials worn = wornMaterials(object);
        const int partCount = int(shownParts(object).size());
        for (const WornMaterial &one : worn.list) {
            if (!one.material.vary.isSet())
                continue;
            Job job;
            job.id = object.id;
            job.part = one.part;
            job.name = object.name.isEmpty() ? QStringLiteral("an object") : object.name;
            job.mesh = mesh;
            job.vary = one.material.vary;
            job.stance = stance;
            job.color = one.color;
            job.roughness = one.material.roughness;
            job.metallic = one.material.metallic;
            job.emission = one.material.emission;
            job.texture = one.material.texture;
            job.kind = object.kind;
            job.shading = drawnShading(object);
            job.pixels = pixels.value(object.id, 256);
            job.partCount = partCount;
            job.needs = needsOf(one.material.vary);
            jobs << job;
        }
    }
    return jobs;
}

// Colour is four bytes. Roughness and metallic are one: that is what the card
// holds. The rest are colours or a normal, four bytes each.
int bytesPerTexel(const Job &job) {
    int bytes = 4;
    if (job.needs.rough || !job.texture.roughnessMap().isEmpty())
        bytes += 1;
    if (job.needs.metal || !job.texture.metallic.isEmpty())
        bytes += 1;
    if (!job.texture.occlusion.isEmpty())
        bytes += 1;
    if (job.needs.glow || job.emission > 0 || !job.texture.emission.isEmpty())
        bytes += 4;
    if (job.needs.bump || !job.texture.normalMap().isEmpty())
        bytes += 4;
    return bytes;
}

qint64 pictureBytes(int size, int perTexel) { return qint64(size) * size * perTexel; }

QString refusedText(const QString &name, int copies) {
    return QString("%1's vary needs a picture for each of %2 copies, and they don't fit in the %3 MB the quick render keeps for them. "
                   "Give each a shade of its own with random(object), or bake.")
        .arg(name)
        .arg(copies)
        .arg(VaryBudget::mostBytes / (1024 * 1024));
}

QString shrunkText(const QString &name) {
    return QString("%1's vary is drawn coarser than it is in the picture, so the quick render can keep every one.").arg(name);
}

// Pictures that are one: the copies that share it, its side and what there is room for.
struct Group {
    QString key;
    QVector<int> jobs;
    int size = 0, wanted = 0; // Its side, and what that was before the limit.
    int perTexel = 4;
    bool refused = false, shrunk = false;
    Layout layout;
    Made made;
};

struct Plan {
    QVector<Group> groups;
    QVector<VaryDraw> draws; // One for each job.
};

// Which pictures there are to be and how large, before any is drawn: what is
// made and what `describe` warns of are both read from this.
Plan planOf(const QVector<Job> &jobs, qint64 budget, Layouts *layouts, const QHash<QString, VaryPictureStore::Kept> *have = nullptr) {
    Plan plan;
    QVector<Group> &groups = plan.groups;
    QVector<VaryDraw> &draws = plan.draws;
    draws.resize(jobs.size());
    QHash<QString, int> groupOf;
    for (int i = 0; i < jobs.size(); ++i) {
        const Job &job = jobs.at(i);
        VaryDraw &draw = draws[i];
        draw.id = job.id;
        draw.part = job.part;
        draw.roughness = job.roughness;
        draw.metallic = job.metallic;
        draw.emission = job.emission;
        draw.color = job.color;
        if (job.needs.constant() && !job.texture.isSet()) {
            vary::Inputs inputs{};
            inputs[vary::Object] = {job.stance.number, 0, 0};
            inputs[vary::Up] = {1, 0, 0};
            vary::Look look;
            const QVector3D base(linearOf(job.color.redF()), linearOf(job.color.greenF()), linearOf(job.color.blueF()));
            look.color[0] = base.x(), look.color[1] = base.y(), look.color[2] = base.z();
            look.roughness = job.roughness;
            look.metallic = job.metallic;
            look.emission = job.emission;
            vary::run(job.vary.made().steps, inputs, &look);
            const bool same = std::abs(look.color[0] - base.x()) < 1e-4f && std::abs(look.color[1] - base.y()) < 1e-4f
                && std::abs(look.color[2] - base.z()) < 1e-4f && std::abs(look.roughness - job.roughness) < 1e-4f
                && std::abs(look.metallic - job.metallic) < 1e-4f && std::abs(look.emission - job.emission) < 1e-4f;
            if (same) {
                draw.nothing = true;
                continue;
            }
            draw.constant = true;
            draw.setColor = job.needs.color;
            draw.setRough = job.needs.rough;
            draw.setMetal = job.needs.metal;
            draw.setGlow = job.needs.glow;
            if (draw.setColor)
                draw.color = QColor::fromRgbF(srgbOf(look.color[0]), srgbOf(look.color[1]), srgbOf(look.color[2]));
            if (draw.setRough)
                draw.roughness = look.roughness;
            if (draw.setMetal)
                draw.metallic = look.metallic;
            if (draw.setGlow)
                draw.emission = look.emission;
            continue;
        }
        // The footprint's class, not the picture's side: copies of one mesh at
        // one size on screen share a layout, so a thousand are not unwrapped
        // a thousand times. The side itself is chosen from that layout.
        const int klass = powerOf(std::clamp(job.pixels, VaryBudget::minSize, VaryBudget::maxSize));
        const QString key = shareKey(job, klass);
        if (!groupOf.contains(key)) {
            groupOf.insert(key, int(groups.size()));
            Group group;
            group.key = key;
            // One that is kept was sized already, and needn't be laid out again.
            const VaryPictureStore::Kept kept = have ? have->value(key) : VaryPictureStore::Kept();
            group.wanted = kept.wanted > 0 ? kept.wanted : sizeFromLayout(job.mesh, job.stance.scale, klass, layouts->of(job.mesh, job.stance.scale, 256));
            group.size = group.wanted;
            group.perTexel = bytesPerTexel(job);
            groups << group;
        }
        groups[groupOf.value(key)].jobs << i;
        draw.share = key;
        draw.pictures = true;
    }
    qint64 wanted = 0;
    for (const Group &group : groups)
        wanted += pictureBytes(group.size, group.perTexel);
    while (wanted > budget) {
        int largest = 0;
        for (const Group &group : groups)
            if (group.size > VaryBudget::minSize)
                largest = std::max(largest, group.size);
        if (largest <= VaryBudget::minSize)
            break;
        // The largest first, not every picture by the same factor: a small
        // one that already fits is left at the size the view asked for.
        for (Group &group : groups)
            if (group.size == largest) {
                group.size /= 2;
                group.shrunk = true;
            }
        wanted = 0;
        for (const Group &group : groups)
            wanted += pictureBytes(group.size, group.perTexel);
    }
    if (wanted > budget) {
        // The smallest pictures still don't fit. Refuse the largest groups
        // until they do, and say so.
        QVector<int> order(groups.size());
        std::iota(order.begin(), order.end(), 0);
        std::sort(order.begin(), order.end(), [&](int a, int b) { return groups[a].jobs.size() > groups[b].jobs.size(); });
        for (int index : order) {
            if (wanted <= budget)
                break;
            Group &group = groups[index];
            wanted -= pictureBytes(group.size, group.perTexel);
            group.refused = true;
            group.shrunk = false;
        }
    }
    return plan;
}

// Works out the pictures there are none of yet, and says what each thing draws with.
VaryScene picturesFrom(const QVector<Job> &jobs, qint64 budget, const QHash<QString, VaryPictureStore::Kept> *have = nullptr,
                       QHash<QString, VaryPictureStore::Kept> *used = nullptr, const std::atomic<bool> *unwanted = nullptr, bool forFile = false) {
    const auto stopped = [&] { return unwanted && *unwanted; };
    VaryScene scene;
    if (jobs.isEmpty())
        return scene;
    Layouts layouts(forFile ? 64 : 256, forFile);
    Plan plan = planOf(jobs, budget, &layouts, have);
    QVector<Group> &groups = plan.groups;
    QVector<VaryDraw> &draws = plan.draws;
    const auto keptFor = [&](const Group &group) -> const VaryPictureStore::Kept * {
        const auto found = have ? have->constFind(group.key) : decltype(have->cend())();
        return have && found != have->cend() && !found->color.isNull() && found->color.width() == group.size ? &found.value() : nullptr;
    };
    // Small ones are made side by side, a thread to each; one that is large has
    // threads enough of its own, and is made in its turn below.
    std::vector<Group *> small;
    for (Group &group : groups) {
        if (group.refused || keptFor(group))
            continue;
        const Job &job = jobs.at(group.jobs.first());
        group.layout = layouts.of(job.mesh, job.stance.scale, group.size);
        if (group.size <= 512 && group.layout.error.isEmpty())
            small.push_back(&group);
    }
    if (small.size() > 1) {
        std::atomic<size_t> next{0};
        inRuns(qsizetype(small.size()), 1, [&](qsizetype, qsizetype, int) {
            for (size_t i = next++; i < small.size() && !stopped(); i = next++)
                small[i]->made = rasterize(jobs.at(small[i]->jobs.first()), small[i]->layout, small[i]->size, true);
        });
    }
    for (Group &group : groups) {
        if (stopped())
            return {};
        const Job &job = jobs.at(group.jobs.first());
        if (group.refused) {
            const QString text = refusedText(job.name, group.jobs.size());
            if (!scene.problems.contains(text))
                scene.problems << text;
            for (int index : group.jobs) {
                draws[index].pictures = false;
                draws[index].refused = true;
                draws[index].problem = text;
                draws[index].share.clear();
            }
            continue;
        }
        QByteArray packed;
        const VaryPictureStore::Kept *cached = keptFor(group);
        if (cached) {
            group.made.color = cached->color;
            group.made.roughness = cached->roughness;
            group.made.metallic = cached->metallic;
            group.made.emission = cached->emission;
            group.made.normal = cached->normal;
            group.made.occlusion = cached->occlusion;
            group.made.emissionFactor = cached->emissionFactor;
            group.made.bytes = cached->bytes;
            packed = cached->layout;
            if (used)
                used->insert(group.key, *cached);
        } else {
            if (!group.layout.error.isEmpty()) {
                const QString text = QString("%1's vary can't be laid out: %2").arg(job.name, group.layout.error);
                if (!scene.problems.contains(text))
                    scene.problems << text;
                for (int index : group.jobs) {
                    draws[index].pictures = false;
                    draws[index].refused = true;
                    draws[index].problem = text;
                    draws[index].share.clear();
                }
                continue;
            }
            // The key was made at the wanted size. A shrunk picture is still the
            // same share: every copy of the group uses it.
            if (group.made.color.isNull() && group.made.error.isEmpty())
                group.made = rasterize(job, group.layout, group.size);
            packed = packCoordinates(group.layout.coordinates);
        }
        if (!group.made.error.isEmpty()) {
            for (int index : group.jobs) {
                draws[index].pictures = false;
                draws[index].refused = true;
                draws[index].problem = group.made.error;
            }
            continue;
        }
        if (!cached) {
            ++scene.made;
            if (used) {
                VaryPictureStore::Kept kept;
                kept.color = group.made.color;
                kept.roughness = group.made.roughness;
                kept.metallic = group.made.metallic;
                kept.emission = group.made.emission;
                kept.normal = group.made.normal;
                kept.occlusion = group.made.occlusion;
                kept.alpha = job.texture.isClear() ? textureAlphaName(job.texture.alpha) : QString();
                kept.cutoff = job.texture.cutoff;
                kept.layout = packed;
                kept.emissionFactor = group.made.emissionFactor;
                kept.bytes = group.made.bytes;
                kept.wanted = group.wanted;
                used->insert(group.key, kept);
            }
        }
        scene.bytes += group.made.bytes;
        ++scene.pictures;
        if (group.shrunk) {
            const QString text = shrunkText(job.name);
            if (!scene.problems.contains(text))
                scene.problems << text;
        }
        for (int index : group.jobs) {
            VaryDraw &draw = draws[index];
            draw.layout = packed;
            draw.colorImage = group.made.color;
            draw.roughnessImage = group.made.roughness;
            draw.metallicImage = group.made.metallic;
            draw.emissionImage = group.made.emission;
            draw.normalImage = group.made.normal;
            draw.occlusionImage = group.made.occlusion;
            draw.bytes = group.made.bytes;
            draw.shrunk = group.shrunk;
            draw.emission = group.made.emissionFactor > 0 ? group.made.emissionFactor : job.emission;
            draw.setGlow = true;
            draw.setColor = true;
            draw.color = QColor(Qt::white);
            draw.setRough = group.made.roughness.isNull();
            draw.setMetal = group.made.metallic.isNull();
            if (draw.setRough)
                draw.roughness = job.roughness;
            else
                draw.roughness = 1;
            if (draw.setMetal)
                draw.metallic = job.metallic;
            else
                draw.metallic = 1;
            if (group.shrunk)
                draw.problem = shrunkText(job.name);
        }
    }
    scene.draws = draws;
    return scene;
}

QVariantMap mapOf(const VaryDraw &draw) {
    if (draw.nothing || draw.refused)
        return {};
    QVariantMap map;
    if (draw.constant) {
        map.insert("constant", true);
        if (draw.setColor) {
            map.insert("setColor", true);
            map.insert("color", draw.color);
        }
        if (draw.setRough) {
            map.insert("setRough", true);
            map.insert("roughness", double(draw.roughness));
        }
        if (draw.setMetal) {
            map.insert("setMetal", true);
            map.insert("metallic", double(draw.metallic));
        }
        if (draw.setGlow) {
            map.insert("setGlow", true);
            map.insert("emission", double(draw.emission));
        }
        return map;
    }
    if (!draw.pictures)
        return {};
    map.insert("pictures", true);
    map.insert("share", draw.share);
    map.insert("texture", draw.texture);
    map.insert("setColor", true);
    map.insert("color", draw.color);
    map.insert("roughness", double(draw.roughness));
    map.insert("metallic", double(draw.metallic));
    map.insert("emission", double(draw.emission));
    map.insert("setRough", true);
    map.insert("setMetal", true);
    map.insert("setGlow", true);
    if (!draw.problem.isEmpty())
        map.insert("problem", draw.problem);
    return map;
}

QString signatureOf(const QVector<SceneObject> &objects, const VaryView &view) {
    // The pictures that would be shown, and how large each is. A camera move
    // that leaves those sizes alone, and another object's place, are not in
    // this: the size already carries tanHalf, the eye and the picture's
    // height, through varyFootprint.
    const QHash<int, int> pixels = footprintsOf(objects, view);
    QCryptographicHash hash(QCryptographicHash::Sha1);
    for (const Job &job : jobsOf(objects, pixels)) {
        const int size = powerOf(job.pixels);
        hash.addData(QByteArray::number(job.id));
        hash.addData(QByteArray::number(job.part));
        hash.addData(QByteArray::number(size));
        hashPictureDepends(&hash, job);
    }
    return QString::fromLatin1(hash.result().toHex());
}

} // namespace

QVector<QVector<QVector2D>> pictureLayout(const PolyMesh &mesh, const QVector3D &scale, int size, QString *why) {
    const Layout layout = layoutOf(mesh, scale, size);
    if (why)
        *why = layout.error;
    return layout.coordinates;
}

qint64 pictureLayoutWork() { return chartWork(); }

namespace {
std::atomic<qint64> s_footprintWork = 0;
}
qint64 footprintWork() { return s_footprintWork; }

int varyFootprint(const SceneObject &object, const VaryView &view) {
    if (!view.known)
        return 256;
    s_footprintWork += object.mesh.vertices.size();
    const QPair<QVector3D, float> ball = boundingSphere(object);
    if (!(ball.second > 0))
        return VaryBudget::minSize;
    const QVector3D rel = ball.first - view.eye;
    const float depth = QVector3D::dotProduct(rel, view.ahead);
    float pixels;
    if (view.parallel > 0)
        pixels = 2 * ball.second / view.parallel * float(view.picture.height());
    else if (depth <= 0)
        return VaryBudget::minSize;
    else
        pixels = ball.second / std::max(depth, ball.second * 0.25f) / std::max(view.tanHalf, 0.05f) * float(view.picture.height());
    return std::clamp(int(std::ceil(pixels)), VaryBudget::minSize, VaryBudget::maxSize);
}

VaryView varyView(const SceneObject &camera, const QSize &picture) {
    VaryView view;
    view.picture = picture;
    view.known = true;
    view.eye = camera.position;
    const QQuaternion turn = QQuaternion::fromEulerAngles(camera.rotation);
    view.ahead = turn.rotatedVector({0, 0, -1});
    view.right = turn.rotatedVector({1, 0, 0});
    view.up = turn.rotatedVector({0, 1, 0});
    view.parallel = camera.parallelHeight;
    view.tanHalf = std::tan(camera.fieldOfView * 0.5f * 3.14159265f / 180);
    return view;
}

const VaryDraw *VaryScene::find(int id, int part) const {
    for (const VaryDraw &draw : draws)
        if (draw.id == id && draw.part == part)
            return &draw;
    return nullptr;
}

qint64 varyRasterTries() { return rasterTries; }


VaryScene varyPictures(const QVector<SceneObject> &objects, const QHash<int, int> &pixels, qint64 budget) {
    rasterTries = 0;
    return picturesFrom(jobsOf(objects, pixels), budget);
}

VaryScene varyPicturesForFile(const QVector<SceneObject> &objects, const QHash<int, int> &pixels) {
    return picturesFrom(jobsOf(objects, pixels), VaryBudget::mostBytes, nullptr, nullptr, nullptr, true);
}

VaryScene varyPictures(const QVector<SceneObject> &objects, const VaryView &view, qint64 budget) {
    const QHash<int, int> pixels = footprintsOf(objects, view);
    return varyPictures(objects, pixels, budget);
}

QVector<VaryFault> varyPictureFaults(const QVector<SceneObject> &objects, const VaryView &view) {
    const QHash<int, int> pixels = footprintsOf(objects, view);
    const QVector<Job> jobs = jobsOf(objects, pixels);
    // Laying a mesh out takes far longer than adding up its faces. Pictures of which
    // three quarters lay empty would be larger than any that are made, so where even
    // those have room there is nothing to plan. Shared ones are counted once for each.
    qint64 most = 0;
    for (const Job &job : jobs) {
        if (job.needs.constant() && !job.texture.isSet())
            continue;
        const int klass = powerOf(std::clamp(job.pixels, VaryBudget::minSize, VaryBudget::maxSize));
        const QVector<QVector3D> points = placedPoints(job.mesh, job.stance.scale);
        const float across = placedDiameter(points);
        double area = 0;
        for (const Face face : job.mesh.faces)
            for (int c = 2; c < face.size(); ++c)
                area += 0.5 * QVector3D::crossProduct(points[face[c - 1]] - points[face[0]], points[face[c]] - points[face[0]]).length();
        const bool own = ownTextureCoordinates(job.mesh);
        const double side = own || !(across > 0) ? VaryBudget::maxSize : std::sqrt(4 * area) * klass / across;
        most += pictureBytes(powerOf(std::max(klass, int(std::min(side, double(VaryBudget::maxSize))))), bytesPerTexel(job));
    }
    QVector<VaryFault> faults;
    if (most <= VaryBudget::mostBytes)
        return faults;
    Layouts layouts;
    for (const Group &group : planOf(jobs, VaryBudget::mostBytes, &layouts).groups) {
        const Job &first = jobs.at(group.jobs.first());
        if (group.refused)
            faults << VaryFault{first.id, refusedText(first.name, int(group.jobs.size()))};
        else if (group.shrunk)
            faults << VaryFault{first.id, shrunkText(first.name)};
    }
    return faults;
}

struct VaryPictureStore::Ready {
    VaryScene scene;
    QString key;
    QHash<QString, QByteArray> coordinates;
    QHash<QString, Kept> kept;
    bool taken = false;
    std::atomic<bool> unwanted{false}; // The store is going, and nobody will look.
};

namespace {
void releaseKept(const VaryPictureStore::Kept &kept) {
    sceneimage::release(kept.colorName);
    sceneimage::release(kept.roughName);
    sceneimage::release(kept.metalName);
    sceneimage::release(kept.glowName);
    sceneimage::release(kept.normalName);
    sceneimage::release(kept.occlusionName);
}

// Names the pictures for a material, the same way a scene's own image is named
// for SceneImageTexture, but without a file. One name per picture, shared by
// every copy. A picture already handed over keeps its name.
void handOver(QHash<QString, VaryPictureStore::Kept> *kept) {
    const auto keep = [](const QImage &image) { return image.isNull() ? QString() : sceneimage::keep(image); };
    for (auto it = kept->begin(); it != kept->end(); ++it) {
        if (!it->colorName.isEmpty() || it->color.isNull())
            continue;
        it->colorName = keep(it->color);
        it->roughName = keep(it->roughness);
        it->metalName = keep(it->metallic);
        it->glowName = keep(it->emission);
        it->normalName = keep(it->normal);
        it->occlusionName = keep(it->occlusion);
        // As textureMap() has a texture. What is clear is in the alpha of the colours,
        // whichever picture of the texture said so.
        QVariantMap map{{"size", 1.0}, {"rotation", 0.0}, {"upright", false}, {"fit", 0}, {"proportion", 1.0}, {"once", true}, {"alpha", it->alpha}, {"cutoff", it->cutoff}};
        if (!it->colorName.isEmpty())
            map.insert("image", it->colorName);
        if (!it->roughName.isEmpty())
            map.insert("roughness", it->roughName);
        if (!it->metalName.isEmpty())
            map.insert("metallic", it->metalName);
        if (!it->glowName.isEmpty())
            map.insert("emission", it->glowName);
        if (!it->normalName.isEmpty())
            map.insert("normal", it->normalName);
        if (!it->occlusionName.isEmpty())
            map.insert("occlusion", it->occlusionName);
        it->texture = map;
    }
}
} // namespace

QByteArray packCoordinates(const QVector<QVector<QVector2D>> &coordinates) {
    QByteArray bytes;
    const auto put = [&](const void *data, int size) { bytes.append(static_cast<const char *>(data), size); };
    const int faces = int(coordinates.size());
    put(&faces, int(sizeof faces));
    for (const QVector<QVector2D> &face : coordinates) {
        const int corners = int(face.size());
        put(&corners, int(sizeof corners));
        for (const QVector2D &at : face) {
            const float u = at.x(), v = at.y();
            put(&u, int(sizeof u));
            put(&v, int(sizeof v));
        }
    }
    return bytes;
}

QVector<QVector<QVector2D>> coordinatesOf(const QByteArray &bytes) {
    QVector<QVector<QVector2D>> coordinates;
    const char *p = bytes.constData(), *end = p + bytes.size();
    const auto take = [&](void *out, int size) {
        if (p + size > end)
            return false;
        std::memcpy(out, p, size_t(size));
        p += size;
        return true;
    };
    int faces = 0;
    if (!take(&faces, int(sizeof faces)) || faces < 0)
        return {};
    coordinates.resize(faces);
    for (int f = 0; f < faces; ++f) {
        int corners = 0;
        if (!take(&corners, int(sizeof corners)) || corners < 0)
            return {};
        coordinates[f].resize(corners);
        for (int c = 0; c < corners; ++c) {
            float u = 0, v = 0;
            if (!take(&u, int(sizeof u)) || !take(&v, int(sizeof v)))
                return {};
            coordinates[f][c] = QVector2D(u, v);
        }
    }
    return coordinates;
}

VaryPictureStore::VaryPictureStore(QObject *parent) : QObject(parent) {}

VaryPictureStore::~VaryPictureStore() {
    if (m_pending)
        m_pending->unwanted = true;
    if (m_thread) {
        m_thread->wait();
        delete m_thread;
        m_thread = nullptr;
    }
    m_pending.reset();
    for (const Kept &kept : m_kept)
        releaseKept(kept);
    m_kept.clear();
}

QVariantMap VaryPictureStore::drawMap(int id, int part) const {
    return m_draws.value((qint64(id) << 16) | quint16(part));
}

QByteArray VaryPictureStore::coordinates(const QString &share) const { return m_coordinates.value(share); }

// Everything here but the working out itself is on the thread that owns the
// store. What a thread made arrives by its finished signal, or sooner by a
// prepare() that waits for it here, and whichever comes second finds it taken.
void VaryPictureStore::adopt(const std::shared_ptr<Ready> &ready) {
    if (ready->taken)
        return;
    ready->taken = true;
    if (m_thread) {
        m_thread->wait();
        delete m_thread;
        m_thread = nullptr;
    }
    m_running = false;
    m_pending.reset();
    // Shown even when another request waits: a steady stream of changes would
    // otherwise show nothing until it ends.
    handOver(&ready->kept);
    QVector<Kept> dropped;
    for (auto it = m_kept.cbegin(); it != m_kept.cend(); ++it)
        if (const auto still = ready->kept.constFind(it.key()); still == ready->kept.cend() || still->colorName != it->colorName)
            dropped << it.value();
    m_kept = ready->kept;
    m_coordinates = ready->coordinates;
    m_problems = ready->scene.problems;
    m_made += ready->scene.made;
    m_draws.clear();
    for (VaryDraw &draw : ready->scene.draws) {
        if (draw.pictures && !draw.share.isEmpty())
            draw.texture = m_kept.value(draw.share).texture;
        m_draws.insert((qint64(draw.id) << 16) | quint16(draw.part), mapOf(draw));
    }
    m_key = ready->key;
    ++m_revision;
    emit revisionChanged();
    // Only now does no material name the old ones any more.
    for (const Kept &gone : std::as_const(dropped))
        releaseKept(gone);
    if (m_again && !m_running) {
        m_again = false;
        const QVector<SceneObject> objects = m_againObjects;
        const VaryView view = m_againView;
        start(objects, view);
    }
}

void VaryPictureStore::start(const QVector<SceneObject> &objects, const VaryView &view) {
    const QString key = signatureOf(objects, view);
    if (key == m_key && !m_running)
        return;
    const bool any = std::any_of(objects.cbegin(), objects.cend(), varies);
    if (!any) {
        const QHash<QString, Kept> dropped = m_kept;
        m_kept.clear();
        if (!m_draws.isEmpty() || !m_key.isEmpty()) {
            m_draws.clear();
            m_coordinates.clear();
            m_problems.clear();
            m_key = key;
            ++m_revision;
            emit revisionChanged();
        } else {
            m_key = key;
        }
        for (const Kept &gone : dropped)
            releaseKept(gone);
        return;
    }
    m_running = true;
    m_view = view;
    auto ready = std::make_shared<Ready>();
    ready->key = key;
    m_pending = ready;
    const QHash<QString, Kept> have = m_kept;
    QThread *thread = QThread::create([objects, view, ready, have] {
        try {
            const QHash<int, int> pixels = footprintsOf(objects, view);
            ready->scene = picturesFrom(jobsOf(objects, pixels), VaryBudget::mostBytes, &have, &ready->kept, &ready->unwanted);
            // The draw already holds the coordinates it was laid out on.
            // Laying the mesh out again would repeat the unwrap.
            for (const VaryDraw &draw : ready->scene.draws) {
                if (!draw.pictures || draw.share.isEmpty() || ready->coordinates.contains(draw.share))
                    continue;
                ready->coordinates.insert(draw.share, draw.layout);
            }
        } catch (...) {
            ready->scene.problems << QStringLiteral("the pictures could not be made");
        }
    });
    m_thread = thread;
    // Queued, so that it comes to the thread that owns the store.
    QObject::connect(thread, &QThread::finished, this, [this, ready] {
        adopt(ready);
    }, Qt::QueuedConnection);
    thread->start(QThread::LowPriority);
}

void VaryPictureStore::request(const QVector<SceneObject> &objects, const VaryView &view) {
    if (m_running) {
        m_again = true;
        m_againObjects = objects;
        m_againView = view;
        return;
    }
    start(objects, view);
}

void VaryPictureStore::prepare(const QVector<SceneObject> &objects, const VaryView &view) {
    request(objects, view);
    // Waits for the thread and turns no event loop: a timer or a click must not
    // run inside a render.
    while (m_running)
        adopt(std::shared_ptr<Ready>(m_pending));
}
