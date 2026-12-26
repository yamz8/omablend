#include "importparts.h"

#include <QHash>
#include <QQuaternion>
#include <QSet>
#include <QtMath>
#include <algorithm>

#include "attributes.h"
#include "bones.h"
#include "leftout.h"
#include "lights.h"
#include "materialparts.h"
#include "sceneindex.h"

namespace {
double dot(const Vector &a, const Vector &b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
Vector cross(const Vector &a, const Vector &b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
Vector scaled(const Vector &v, double by) { return {v[0] * by, v[1] * by, v[2] * by}; }

// A unit vector square to this unit one.
Vector squareTo(const Vector &v) {
    const Vector axis = std::abs(v[0]) < 0.6 ? Vector{1, 0, 0} : Vector{0, 1, 0};
    const Vector out = cross(v, axis);
    return scaled(out, 1 / std::sqrt(dot(out, out)));
}

// The angles, in degrees about Z, then X, then Y, as Node.eulerRotation and
// QQuaternion::fromEulerAngles() take them, that turn the axes onto these.
// Worked out from the matrix in doubles, as a quaternion of floats loses
// hundredths of a degree near a pitch of 90, which "straight down" is.
QVector3D anglesOf(const Vector axes[3]) {
    const double pitch = std::atan2(-axes[2][1], std::hypot(axes[0][1], axes[1][1]));
    double yaw, roll = 0;
    if (std::hypot(axes[0][1], axes[1][1]) > 1e-6) {
        yaw = std::atan2(axes[2][0], axes[2][2]);
        roll = std::atan2(axes[0][1], axes[1][1]);
    } else {
        // Straight up or down, a yaw and a roll are the same turn.
        yaw = std::atan2(-axes[0][2], axes[0][0]);
    }
    // The file's floats leave 45 degrees as 45.0000032: a thousandth of a
    // degree but for that noise is put on it, and anything else kept.
    auto tidy = [](double radians) {
        const double degrees = qRadiansToDegrees(radians), snapped = std::round(degrees * 1000) / 1000;
        const double kept = std::abs(degrees - snapped) < 2e-5 ? snapped : degrees;
        return float(kept <= -180 ? 180 : kept) + 0.0f;
    };
    return {tidy(pitch), tidy(yaw), tidy(roll)};
}

// The same for a scale: 0.99999994 is 1.
float tidyScale(double scale) {
    const double snapped = std::round(scale * 1e4) / 1e4;
    return float(std::abs(scale - snapped) <= 1e-6 * std::abs(snapped) ? snapped : scale) + 0.0f;
}

double encoded(double c) {
    c = std::clamp(c, 0.0, 1.0);
    return c <= 0.0031308 ? c * 12.92 : 1.055 * std::pow(c, 1 / 2.4) - 0.055;
}

constexpr int mostNamed = 200;
} // namespace

bool split(const Place &place, const Vector &signs, QVector3D *rotation, QVector3D *scale) {
    Vector axes[3];
    double lengths[3], longest = 0;
    for (int c = 0; c < 3; ++c) {
        axes[c] = {place.m[0][c], place.m[1][c], place.m[2][c]};
        lengths[c] = std::sqrt(dot(axes[c], axes[c]));
        longest = std::max(longest, lengths[c]);
    }
    QVector<int> flat;
    for (int c = 0; c < 3; ++c) {
        if (lengths[c] <= longest * 1e-12) {
            lengths[c] = 0;
            flat << c;
        } else {
            axes[c] = scaled(axes[c], 1 / lengths[c]);
        }
    }
    // An axis scaled away has no direction left; any that is square to the
    // others will do.
    if (flat.size() == 3) {
        axes[0] = {1, 0, 0}, axes[1] = {0, 1, 0}, axes[2] = {0, 0, 1};
    } else if (flat.size() == 2) {
        const int kept = 3 - flat[0] - flat[1];
        axes[(kept + 1) % 3] = squareTo(axes[kept]);
        axes[(kept + 2) % 3] = cross(axes[kept], axes[(kept + 1) % 3]);
    } else if (flat.size() == 1) {
        const int c = flat.first();
        if (std::abs(dot(axes[(c + 1) % 3], axes[(c + 2) % 3])) > 1e-4)
            return false;
        axes[c] = cross(axes[(c + 1) % 3], axes[(c + 2) % 3]);
    }
    for (int c = 0; c < 3; ++c)
        if (std::abs(dot(axes[c], axes[(c + 1) % 3])) > 1e-4)
            return false;
    double turned[3];
    for (int c = 0; c < 3; ++c) {
        turned[c] = signs[c] < 0 ? -1 : 1;
        axes[c] = scaled(axes[c], turned[c]);
    }
    if (dot(cross(axes[0], axes[1]), axes[2]) < 0) {
        axes[0] = scaled(axes[0], -1);
        turned[0] = -turned[0];
    }
    *rotation = anglesOf(axes);
    *scale = {tidyScale(lengths[0] * turned[0]), tidyScale(lengths[1] * turned[1]), tidyScale(lengths[2] * turned[2])};
    return true;
}

bool splitNearest(const Place &place, const Vector &signs, QVector3D *rotation, QVector3D *scale) {
    Place way = place;
    double turned[3];
    for (int c = 0; c < 3; ++c)
        turned[c] = signs[c] < 0 ? -1 : 1;
    if (volumeOf(place) * turned[0] * turned[1] * turned[2] < 0)
        turned[0] = -turned[0];
    double longest = 0;
    for (auto &row : way.m)
        for (int c = 0; c < 3; ++c)
            row[c] *= turned[c], longest = std::max(longest, std::abs(row[c]));
    if (!(longest > 0) || !std::isfinite(longest))
        return false;
    for (auto &row : way.m)
        for (double &part : row)
            part /= longest;
    if (std::abs(volumeOf(way)) < 1e-9)
        return false;
    // Halfway to its own inverse the other way round, over and over, is the
    // turning in it; it doubles the digits that are right each time.
    for (int step = 0; step < 60; ++step) {
        Place back;
        if (!inverse(way, &back))
            return false;
        double changed = 0;
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c) {
                const double next = (way.m[r][c] + back.m[c][r]) / 2;
                changed = std::max(changed, std::abs(next - way.m[r][c]));
                way.m[r][c] = next;
            }
        if (changed < 1e-12)
            break;
    }
    Vector axes[3];
    for (int c = 0; c < 3; ++c) {
        axes[c] = {way.m[0][c], way.m[1][c], way.m[2][c]};
        (*scale)[c] = tidyScale(way.m[0][c] * place.m[0][c] + way.m[1][c] * place.m[1][c] + way.m[2][c] * place.m[2][c]);
    }
    *rotation = anglesOf(axes);
    return true;
}

QVector3D facing(const Place &place) {
    Vector back{place.m[0][2], place.m[1][2], place.m[2][2]}, up{place.m[0][1], place.m[1][1], place.m[2][1]};
    const double length = std::sqrt(dot(back, back));
    if (!(length > 0))
        return {};
    back = scaled(back, 1 / length);
    const double along = dot(up, back), whole = std::sqrt(dot(up, up));
    for (int i = 0; i < 3; ++i)
        up[i] -= along * back[i];
    const double left = std::sqrt(dot(up, up));
    up = left > whole * 1e-6 ? scaled(up, 1 / left) : squareTo(back);
    const Vector axes[3] = {cross(up, back), up, back};
    return anglesOf(axes);
}

QVector3D positionOf(const Place &place) {
    auto tidy = [](double v) {
        const double snapped = std::round(v * 1e4) / 1e4;
        return float(std::abs(v - snapped) <= 1e-7 * std::max(1.0, std::abs(v)) ? snapped : v) + 0.0f;
    };
    return {tidy(place.at[0]), tidy(place.at[1]), tidy(place.at[2])};
}

QMatrix4x4 matrixOf(const Place &place) {
    QMatrix4x4 matrix;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c)
            matrix(r, c) = float(place.m[r][c]);
        matrix(r, 3) = float(place.at[r]);
    }
    return matrix;
}

Place placeOf(const QMatrix4x4 &matrix) {
    Place place;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c)
            place.m[r][c] = double(matrix(r, c));
        place.at[r] = double(matrix(r, 3));
    }
    return place;
}

Place turnedBy(double w, double x, double y, double z) {
    const double length = std::sqrt(w * w + x * x + y * y + z * z);
    if (!(length > 0) || !std::isfinite(length))
        return {};
    w /= length, x /= length, y /= length, z /= length;
    return {{{1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)},
             {2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)},
             {2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)}},
            {0, 0, 0}};
}
double volumeOf(const Place &p) {
    return p.m[0][0] * (p.m[1][1] * p.m[2][2] - p.m[1][2] * p.m[2][1]) - p.m[0][1] * (p.m[1][0] * p.m[2][2] - p.m[1][2] * p.m[2][0])
        + p.m[0][2] * (p.m[1][0] * p.m[2][1] - p.m[1][1] * p.m[2][0]);
}
bool inverse(const Place &p, Place *out) {
    const double volume = volumeOf(p);
    if (!(std::abs(volume) > 1e-30) || !std::isfinite(volume))
        return false;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) {
            const int a = (c + 1) % 3, b = (c + 2) % 3, d = (r + 1) % 3, e = (r + 2) % 3;
            out->m[r][c] = (p.m[a][d] * p.m[b][e] - p.m[a][e] * p.m[b][d]) / volume;
        }
    for (int r = 0; r < 3; ++r)
        out->at[r] = -(out->m[r][0] * p.at[0] + out->m[r][1] * p.at[1] + out->m[r][2] * p.at[2]);
    return true;
}

void blendTurns(const double *a, const double *b, double share, double *out) {
    double dot = 0, sizeA = 0, sizeB = 0;
    for (int i = 0; i < 4; ++i)
        dot += a[i] * b[i], sizeA += a[i] * a[i], sizeB += b[i] * b[i];
    const double side = dot < 0 ? -1 : 1;
    const double angle = std::acos(std::min(1.0, std::abs(dot) / std::max(1e-30, std::sqrt(sizeA * sizeB))));
    const double whole = std::sin(angle), near = whole > 1e-6 ? std::sin((1 - share) * angle) / whole : 1 - share,
                 far = whole > 1e-6 ? std::sin(share * angle) / whole : share;
    for (int i = 0; i < 4; ++i)
        out[i] = near * a[i] + side * far * b[i];
}

void standBones(QVector<ImportedBone> *bones) {
    QVector<QVector<int>> below(bones->size());
    for (qsizetype i = 0; i < bones->size(); ++i)
        if (const int parent = bones->at(i).parent; parent >= 0)
            below[parent] << int(i);
    QSet<QString> names;
    for (qsizetype i = 0; i < bones->size(); ++i) {
        ImportedBone &bone = (*bones)[i];
        bone.key = freshId();
        bone.position = positionOf(bone.bound);
        QVector3D scale;
        const bool whole = split(bone.bound, {1, 1, 1}, &bone.rotation, &scale);
        const QVector3D along = QVector3D(float(bone.bound.m[0][1]), float(bone.bound.m[1][1]), float(bone.bound.m[2][1])).normalized();
        if (!(whole && bone.length >= minBoneLength && bone.length <= maxBoneLength)) {
            QVector3D way;
            for (int child : std::as_const(below[i])) {
                const QVector3D to = positionOf(bones->at(child).bound) - bone.position;
                if (to.length() >= minBoneLength && (way.isNull() || QVector3D::dotProduct(to.normalized(), along) > QVector3D::dotProduct(way.normalized(), along)))
                    way = to;
            }
            const bool leaf = way.isNull();
            if (leaf) {
                // The last of a finger goes on as the one before it.
                const ImportedBone *parent = bone.parent < 0 ? nullptr : &bones->at(bone.parent);
                const QVector3D from = parent ? bone.position - parent->position : QVector3D();
                const QVector3D before = parent ? QQuaternion::fromEulerAngles(parent->rotation).rotatedVector({0, 1, 0}) : along;
                way = before * (from.isNull() ? 0.1f : from.length() / 2);
            }
            bone.length = std::clamp(way.length(), minBoneLength, maxBoneLength);
            if (!whole || QVector3D::dotProduct(way.normalized(), along) < (leaf ? 0.5f : 0.98f))
                bone.rotation = boneRotation(way);
        }
        const QString plain = bone.name.trimmed().left(60).isEmpty() ? QStringLiteral("Bone") : bone.name.trimmed().left(60);
        bone.name = plain;
        for (int n = 2; names.contains(bone.name); ++n)
            bone.name = QString("%1 %2").arg(plain).arg(n);
        names << bone.name;
    }
}

SceneObject boneOf(const ImportedBone &bone) {
    SceneObject object;
    object.kind = boneKind;
    object.key = bone.key;
    object.name = bone.name;
    object.position = bone.position;
    object.rotation = bone.rotation;
    object.length = bone.length;
    return object;
}

PolyMesh baked(PolyMesh mesh, const Place &place) {
    for (QVector3D &v : mesh.vertices) {
        const double x = v.x(), y = v.y(), z = v.z();
        v = QVector3D(float(place.m[0][0] * x + place.m[0][1] * y + place.m[0][2] * z),
                      float(place.m[1][0] * x + place.m[1][1] * y + place.m[1][2] * z),
                      float(place.m[2][0] * x + place.m[2][1] * y + place.m[2][2] * z));
    }
    if (!mesh.shapes.isEmpty()) {
        QMatrix4x4 turn;
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                turn(r, c) = float(place.m[r][c]);
        transformShapes(&mesh, turn);
    }
    // One that mirrors turns every face inside out; wound the other way
    // they face out again.
    const Vector a{place.m[0][0], place.m[1][0], place.m[2][0]}, b{place.m[0][1], place.m[1][1], place.m[2][1]},
        c{place.m[0][2], place.m[1][2], place.m[2][2]};
    return dot(cross(a, b), c) < 0 ? turnedOver(mesh) : mesh;
}

QColor colorOf(const Vector &linear, double alpha) {
    return QColor(qRound(encoded(linear[0]) * 255), qRound(encoded(linear[1]) * 255), qRound(encoded(linear[2]) * 255),
                  qRound(std::clamp(alpha, 0.0, 1.0) * 255));
}

// An object glows in its own colour. A glow of the colour's own hue is so many
// times it; another hue takes the colour over when it is the brighter of the
// two, as for a lamp that is black but for its glow.
void takeGlow(const Vector &glow, Vector *color, SurfaceMaterial *material) {
    const double brightest = *std::max_element(glow.cbegin(), glow.cend());
    if (!(brightest > 0))
        return;
    const double own = *std::max_element(color->cbegin(), color->cend());
    const double times = own > 0 ? brightest / own : 0;
    bool sameHue = own > 0;
    for (size_t i = 0; i < 3; ++i)
        sameHue = sameHue && std::abs(glow[i] - times * (*color)[i]) <= 0.01 * brightest;
    if (sameHue || brightest < own) {
        material->emission = float(std::min(times, double(SurfaceMaterial::maxEmission)));
    } else {
        *color = scaled(glow, 1 / brightest);
        material->emission = float(brightest);
    }
}

ShadingFound shadingBy(const PolyMesh &mesh, const QVector<QVector3D> &normals, const QVector<Shading> &tried) {
    // Beyond half a degree it is another normal, beyond ten it shows on a
    // surface, and beyond twenty it shows on a single edge.
    static const double same = std::cos(qDegreesToRadians(0.5)), shows = std::cos(qDegreesToRadians(10.0)), glares = std::cos(qDegreesToRadians(20.0));
    ShadingFound found;
    // Each face at a point is held against every other there, which for a file
    // that has them all meet in one would never end.
    std::vector<qint64> meeting(size_t(mesh.vertices.size()), 0);
    qint64 looks = 0;
    for (const Face face : mesh.faces)
        for (const int vertex : face)
            looks += 2 * meeting[size_t(vertex)]++ + 1;
    if (looks > 300 * 1000 * 1000)
        return {tried.value(0), false};
    double least = -1;
    for (const Shading shading : tried) {
        const QVector<QVector<QVector3D>> corners = cornerNormals(mesh, shading);
        // A file may have them all point inwards. Both sides are drawn here, so
        // that is the same surface.
        double along = 0;
        qsizetype at = 0;
        for (const auto &face : corners)
            for (const QVector3D &normal : face)
                along += double(QVector3D::dotProduct(normal, normals[at++]));
        const double way = along < 0 ? -1 : 1;
        double off = 0;
        qsizetype met = 0, seen = 0, glaring = 0;
        bool all = true;
        at = 0;
        for (qsizetype f = 0; f < corners.size(); ++f) {
            // One with no area has no direction of its own, and isn't seen.
            const bool flat = faceNormal(mesh, int(f)).isNull();
            for (const QVector3D &normal : corners[f]) {
                const double dot = way * double(QVector3D::dotProduct(normal, normals[at++]));
                if (flat)
                    continue;
                ++met;
                off += 1 - dot;
                all = all && dot > same;
                seen += dot < shows;
                glaring += dot < glares;
            }
        }
        // A better one has to be better by more than rounding.
        if (least >= 0 && off >= least - 1e-6 * double(met))
            continue;
        least = off;
        found = {shading, seen * 200 <= met && glaring < 8};
        if (all)
            break;
    }
    return found;
}

bool looksLikeNormals(const QImage &pixels) {
    const QImage small = pixels.scaled(32, 32, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                             .convertToFormat(QImage::Format_RGB32);
    qint64 red = 0, green = 0, blue = 0;
    for (int y = 0; y < small.height(); ++y) {
        const QRgb *line = reinterpret_cast<const QRgb *>(small.constScanLine(y));
        for (int x = 0; x < small.width(); ++x)
            red += qRed(line[x]), green += qGreen(line[x]), blue += qBlue(line[x]);
    }
    const double count = std::max(1, small.width() * small.height());
    return blue / count > 180 && std::abs(red / count - 128) < 40 && std::abs(green / count - 128) < 40;
}

QImage strengthened(const QImage &normals, double strength) {
    QImage image = normals.convertToFormat(QImage::Format_RGB32);
    for (int y = 0; y < image.height(); ++y) {
        QRgb *line = reinterpret_cast<QRgb *>(image.scanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            const auto part = [](int value) { return value / 127.5 - 1; };
            Vector n{part(qRed(line[x])) * strength, part(qGreen(line[x])) * strength, part(qBlue(line[x]))};
            const double length = std::sqrt(dot(n, n));
            n = length > 0 ? scaled(n, 1 / length) : Vector{0, 0, 1};
            const auto held = [](double value) { return qRound((value + 1) * 127.5); };
            line[x] = qRgb(held(n[0]), held(n[1]), held(n[2]));
        }
    }
    return image;
}

bool wearLooks(SceneObject *object, const QVector<ImportedLook> &looks, const QVector<int> &ofFaces, int own) {
    if (own >= 0) {
        object->color = looks[own].color;
        object->material = looks[own].material;
    }
    QVector<int> worn(looks.size(), 0), places;
    for (const int look : ofFaces)
        ++worn[look];
    for (int i = 0; i < looks.size(); ++i)
        if (i != own && worn[i] > 0)
            places << i;
    const bool fits = places.size() <= maxMaterialParts;
    if (!fits) {
        std::stable_sort(places.begin(), places.end(), [&](int a, int b) { return worn[a] > worn[b]; });
        places.resize(maxMaterialParts);
        std::sort(places.begin(), places.end());
    }
    if (places.isEmpty())
        return true;
    QVector<int> partOf(looks.size(), 0);
    for (const int place : std::as_const(places)) {
        // Shorter than a name may be, to leave room for the number.
        QString name = looks[place].name.trimmed().left(90).trimmed();
        if (name.isEmpty())
            name = QStringLiteral("Material %1").arg(place + 1);
        QString free = name;
        for (int n = 2; partNamed(object->parts, free) >= 0; ++n)
            free = QStringLiteral("%1 %2").arg(name).arg(n);
        object->parts << MaterialPart{free, looks[place].color, looks[place].material};
        partOf[place] = int(object->parts.size());
    }
    Attribute wears{materialAttribute, AttributeOn::Face, AttributeType::Whole, {}};
    wears.values.reserve(ofFaces.size());
    for (const int look : ofFaces)
        wears.values << float(partOf[look]);
    object->mesh.attributes << wears;
    return fits;
}

QString crowdedObjects(const QStringList &names) {
    return QStringLiteral("An object has at most %1 materials beside its own; the least used of these were left out, and their faces have the object's own: %2.")
        .arg(maxMaterialParts)
        .arg(namedShort(names));
}

void balanceLights(QVector<SceneObject> *objects, const QVector<QPair<int, double>> &intensities) {
    QHash<QString, double> brightest;
    for (const auto &[row, intensity] : intensities) {
        double &most = brightest[objects->at(row).kind];
        most = std::max(most, intensity);
    }
    for (const auto &[row, intensity] : intensities) {
        SceneObject &light = (*objects)[row];
        const double most = brightest.value(light.kind);
        light.strength = most > 0 ? float(initialStrength(light.kind) * intensity / most) : 0;
    }
}

void noteTexture(QStringList *textures, const QString &said) {
    if (textures->size() < mostNamed && !textures->contains(said))
        *textures << said;
}

QString unreadTextures(const QStringList &textures) {
    const qsizetype more = textures.size() - 5;
    return QString("Textures that can't be read were left out: %1.")
        .arg(textures.mid(0, 5).join(", ")
             + (more > 0 ? QString(" and %1%2 more").arg(more).arg(textures.size() < mostNamed ? "" : " or") : QString()));
}
