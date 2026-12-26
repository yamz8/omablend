#include "particlescene.h"

#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QSet>

#include <algorithm>
#include <cmath>

#include "attributes.h"
#include "backend.h"
#include "cuts.h"
#include "materialparts.h"
#include "modifiers.h"
#include "picking.h"
#include "rig.h"
#include "shownscene.h"
#include "skin.h"

using namespace particlesim;

namespace {
Vec toVec(const QVector3D &v) { return {double(v.x()), double(v.y()), double(v.z())}; }
QVector3D fromFloats(const float (&f)[3]) { return {f[0], f[1], f[2]}; }
physics::Quat toQuat(const QVector3D &turn) {
    const QQuaternion q = QQuaternion::fromEulerAngles(turn);
    return {double(q.scalar()), double(q.x()), double(q.y()), double(q.z())};
}

int rowWithKey(const QVector<SceneObject> &objects, const QString &key) {
    for (int row = 0; row < objects.size(); ++row)
        if (objects[row].key == key)
            return row;
    return -1;
}

// The rows whose shape may change with the frame, by bones, shapes or what
// cuts them.
QVector<bool> reshaped(const QVector<SceneObject> &objects, const QVector<bool> &animated) {
    QVector<bool> rows = bentRows(objects, animated);
    if (!hasCuts(objects))
        return rows;
    for (bool more = true; more;) {
        more = false;
        for (int row = 0; row < objects.size(); ++row) {
            if (rows[row])
                continue;
            for (const QString &key : cutBy(objects[row]))
                if (const int other = rowWithKey(objects, key); other >= 0 && (animated[other] || rows[other]))
                    rows[row] = more = true;
        }
    }
    return rows;
}

bool sizeChanges(const QVector<SceneObject> &objects, const QVector<int> &parents, int row) {
    for (int steps = 0; row >= 0 && steps <= objects.size(); row = parents[row], ++steps)
        if (trackFor(objects[row].tracks, Channel::Scale) || objects[row].rig.drivesChannel(Channel::Scale))
            return true;
    return false;
}

// The objects a set goes by, where a change of them may change it: those it
// leaves and hits, and, where one of those moves, all that has to do with how
// anything does.
QVector<int> rowsThatCount(const QVector<SceneObject> &objects, const QVector<int> &involved, bool moves) {
    QSet<int> rows(involved.cbegin(), involved.cend());
    const bool cuts = hasCuts(objects);
    if (moves || cuts) {
        // A formula may read what others lend it, so then all count.
        const bool formulas = std::any_of(objects.cbegin(), objects.cend(), [](const SceneObject &one) { return !one.rig.drives.isEmpty(); });
        const QVector<RigNode> nodes = rigNodes(objects, false);
        QVector<int> ahead;
        for (int row = 0; row < objects.size(); ++row)
            if (formulas || objects[row].isBone() || hasRig(objects[row]) || (moves && changesWithFrame(objects[row])))
                rows.insert(row);
        for (const int row : std::as_const(rows))
            ahead << row;
        while (!ahead.isEmpty()) {
            const int row = ahead.takeLast();
            const RigNode &node = nodes[row];
            QVector<int> next{node.parent, node.path, node.behind, node.target, node.pole};
            next += node.limb;
            for (const RigNumber &number : objects[row].rig.numbers)
                if (number.read)
                    next << rowWithKey(objects, number.read->object) << (number.read->other.isEmpty() ? -1 : rowWithKey(objects, number.read->other));
            for (const Modifier &modifier : objects[row].modifiers)
                for (const QString &key : modifier.uses())
                    next << rowWithKey(objects, key);
            for (const int other : std::as_const(next))
                if (other >= 0 && !rows.contains(other)) {
                    rows.insert(other);
                    ahead << other;
                }
        }
    }
    QVector<int> sorted(rows.cbegin(), rows.cend());
    std::sort(sorted.begin(), sorted.end());
    return sorted;
}

QStringList partNames(const SceneObject &object) {
    QStringList names;
    for (const MaterialPart &part : object.parts)
        names << part.name;
    return names;
}

bool goesAlike(const SceneObject &a, const SceneObject &b) {
    return a.key == b.key && a.parent == b.parent && a.kind == b.kind && a.position == b.position && a.rotation == b.rotation && a.scale == b.scale
        && a.tracks == b.tracks && a.rig == b.rig && a.modifiers == b.modifiers && partNames(a) == partNames(b) && a.length == b.length && a.mesh == b.mesh;
}

Way wayOf(const Particles &one, double radius) {
    Way way;
    way.used = true;
    way.life = double(one.life), way.lifeSpread = double(one.lifeSpread);
    way.speed = double(one.speed), way.speedSpread = double(one.speedSpread);
    way.normal = one.direction.isNull();
    way.direction = toVec(one.direction);
    way.cone = double(one.ownCone()) * M_PI / 180;
    way.inherit = double(one.inherit);
    way.gravity = {0, -9.81 * double(one.gravity), 0};
    way.wind = toVec(one.wind);
    way.drag = double(one.ownDrag());
    // Air that doesn't take them along needn't be asked how it swirls.
    way.turbulence = way.drag > 0 ? double(one.turbulence) : 0;
    way.turbulenceSize = double(one.turbulenceSize);
    way.onHit = one.onHit == Particles::Hit::Die ? Hit::Die : one.onHit == Particles::Hit::Stick ? Hit::Stick : Hit::Bounce;
    way.bounce = double(one.bounce), way.friction = double(one.friction);
    way.radius = radius, way.radiusSpread = double(one.sizeSpread);
    way.spin = double(one.ownSpin());
    way.many = one.born == Particles::Born::Trail ? one.rate : one.count;
    return way;
}

// What an object is from side to side, in its own space with its scale.
struct Extent {
    QVector3D low, high;
    bool any = false;
};
Extent extentOf(const SceneObject &object) {
    Extent extent;
    const PolyMesh mesh = evaluatedMesh(object);
    for (const QVector3D &p : mesh.vertices) {
        if (!extent.any)
            extent = {p, p, true};
        for (int a = 0; a < 3; ++a)
            extent.low[a] = std::min(extent.low[a], p[a]), extent.high[a] = std::max(extent.high[a], p[a]);
    }
    return extent;
}

double radiusOf(const Particles &one, const QVector<SceneObject> &shown) {
    switch (one.look) {
    case Particles::Look::Ball:
    case Particles::Look::Streak: return double(one.ownSize()) / 2;
    case Particles::Look::Puff: return double(one.ownSize()) / 4;
    case Particles::Look::Flake:
    case Particles::Look::Square: return double(one.ownSize()) / 50;
    case Particles::Look::Copies: break;
    }
    // Half as far off as it is thin, as it comes to lie on its flat side.
    const int row = rowWithKey(shown, one.copies);
    const Extent extent = row >= 0 && shown[row].hasMesh() ? extentOf(shown[row]) : Extent();
    const QVector3D size = (extent.high - extent.low) * shown.value(row).scale;
    return extent.any ? double(std::min({std::abs(size.x()), std::abs(size.y()), std::abs(size.z())})) / 2 * double(one.ownSize()) : 0;
}

// What was worked out for a set.
struct Kept {
    QString key;  // The object's lasting id, and the set's name.
    QString name;
    Particles settings;
    int fps = 0, first = 0;
    QVector<SceneObject> objects; // What counts, as it was stored.
    QVector<double> radii;
    std::shared_ptr<Sim> sim;
    int from = 0;
    quint64 asked = 0;
    // What was found wrong as it was made, and as it went.
    QStringList troubles;
    std::shared_ptr<QString> bending;
};
std::vector<std::shared_ptr<Kept>> &store() {
    static std::vector<std::shared_ptr<Kept>> all;
    return all;
}
quint64 &clockOf() {
    static quint64 ticks = 0;
    return ticks;
}

QVector<double> radiiOf(const Particles &set, const QVector<SceneObject> &objects) {
    QVector<double> radii{radiusOf(set, objects)};
    for (const Particles &child : set.children)
        radii << radiusOf(child, objects);
    return radii;
}

// How thickly each triangle gives them off, by paint and by material.
void paint(const SceneObject &object, const PolyMesh &mesh, const Particles &set, const std::vector<int> &faces, Setup *setup, QStringList *troubles) {
    const std::vector<std::array<int, 3>> &triangles = setup->things[0].triangles;
    std::vector<double> &thick = setup->thick;
    thick.assign(triangles.size(), 1);
    if (!set.part.isEmpty()) {
        const QVector<MaterialPart> parts = shownParts(object);
        const int part = partNamed(parts, set.part) + 1;
        if (part < 1) {
            *troubles << QStringLiteral("its part names a material \"%1\" that the object doesn't have, so none come").arg(set.part);
            thick.assign(triangles.size(), 0);
            return;
        }
        const QVector<int> of = partOfFaces(mesh, parts.size());
        bool any = false;
        for (size_t i = 0; i < triangles.size(); ++i)
            if (of.value(faces[i]) != part)
                thick[i] = 0;
            else
                any = true;
        if (!any)
            *troubles << QStringLiteral("no face wears the material \"%1\", so none come").arg(set.part);
    }
    if (set.where.isEmpty())
        return;
    const Attribute *one = attributeNamed(mesh, set.where);
    if (!one || one->on == AttributeOn::Edge || !(one->type == AttributeType::Number || one->type == AttributeType::Flag || one->type == AttributeType::Whole)) {
        *troubles << (one ? QStringLiteral("its where names \"%1\", which isn't a Number attribute on points, corners or faces, so none come").arg(set.where)
                          : QStringLiteral("its where names an attribute \"%1\" that the surface doesn't have, so none come").arg(set.where));
        thick.assign(triangles.size(), 0);
        return;
    }
    std::vector<int> firsts;
    if (one->on == AttributeOn::Corner) {
        int at = 0;
        for (const Face &face : mesh.faces)
            firsts.push_back(at), at += int(face.size());
    }
    setup->cornersThick.assign(triangles.size(), {});
    bool any = false;
    for (size_t i = 0; i < triangles.size(); ++i) {
        double sum = 0;
        for (size_t c = 0; c < 3; ++c) {
            const int vertex = triangles[i][c], face = faces[i];
            const qsizetype at = one->on == AttributeOn::Face ? face
                : one->on == AttributeOn::Point ? vertex : firsts[size_t(face)] + mesh.faces.at(face).indexOf(vertex);
            const float value = one->values.value(at);
            setup->cornersThick[i][c] = std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : 0;
            sum += double(setup->cornersThick[i][c]) / 3;
        }
        thick[i] *= sum;
        any |= thick[i] > 0;
    }
    if (!any && troubles->isEmpty())
        *troubles << QStringLiteral("its attribute \"%1\" is 0 everywhere, so none come").arg(set.where);
}

std::shared_ptr<Kept> made(const QVector<SceneObject> &stored, int row, const Particles &set, const Timing &timing) {
    auto kept = std::make_shared<Kept>();
    kept->key = stored[row].key, kept->name = set.name, kept->settings = set;
    kept->fps = timing.fps, kept->first = timing.first;
    kept->from = set.from == Particles::unset ? timing.first : set.from;
    kept->bending = std::make_shared<QString>();

    QVector<int> things{row};
    Setup setup;
    for (const QString &key : set.over) {
        const int other = rowWithKey(stored, key);
        if (other < 0 || !stored[other].hasMesh()) {
            kept->troubles << (other < 0 ? QStringLiteral("something it should hit is gone") : QStringLiteral("%1 has no surface to hit").arg(stored[other].name));
            continue;
        }
        if (!things.contains(other))
            things << other;
        setup.over.push_back(int(things.indexOf(other)));
    }
    const QVector<bool> animated = animatedRows(stored), bent = reshaped(stored, animated);
    const QVector<int> parents = parentRows(stored);
    for (const int one : std::as_const(things))
        setup.moves = setup.moves || animated[one] || bent[one];
    for (const int one : rowsThatCount(stored, things, setup.moves))
        kept->objects << stored[one];

    // What it all is as they begin. The list is shared by every frame asked for
    // later, as the rigs in it are looked up there.
    struct Course {
        QVector<SceneObject> objects;
        QVector<AnimatedNode> nodes;
        QVector<int> things;
        std::vector<Thing::Goes> goes;
        std::vector<FaceList> faces;
        std::vector<std::shared_ptr<const std::vector<Vec>>> last;
        bool bends = false;
    };
    auto course = std::make_shared<Course>();
    course->objects = stored;
    course->things = things;
    const QVector<SceneObject> begin = shownScene(stored, kept->from);
    std::vector<int> faces;
    for (const int one : std::as_const(things)) {
        const SceneObject &object = begin[one];
        Thing thing;
        thing.goes = bent[one] || (animated[one] && sizeChanges(stored, parents, one)) ? Thing::Bends : animated[one] ? Thing::Moves : Thing::Still;
        const PolyMesh mesh = evaluatedMesh(object);
        const QVector3D scale = object.scale;
        const bool mirrored = scale.x() * scale.y() * scale.z() < 0;
        for (const QVector3D &p : mesh.vertices)
            thing.points.push_back(toVec(p * scale));
        for (int f = 0; f < int(mesh.faces.size()); ++f)
            for (const std::array<int, 3> &t : faceTriangles(mesh, f)) {
                thing.triangles.push_back(mirrored ? std::array<int, 3>{t[0], t[2], t[1]} : t);
                if (one == row)
                    faces.push_back(f);
            }
        course->goes.push_back(thing.goes);
        course->faces.push_back(mesh.faces);
        course->last.push_back(nullptr);
        course->bends = course->bends || thing.goes == Thing::Bends;
        setup.things.push_back(std::move(thing));
        if (one == row)
            paint(object, mesh, set, faces, &setup, &kept->troubles);
    }
    if (setup.moves)
        course->nodes = animatedNodes(course->objects);
    kept->radii = radiiOf(set, stored);

    setup.emitFrom = set.emitFrom == Particles::Emit::Point ? Emit::Point : set.emitFrom == Particles::Emit::Volume ? Emit::Volume : Emit::Surface;
    setup.frameSeconds = 1.0 / timing.fps;
    setup.seed = std::uint64_t(set.seed);
    setup.most = maxParticles;
    if (std::none_of(setup.thick.begin(), setup.thick.end(), [](double thick) { return thick > 0; }) && setup.emitFrom == Emit::Surface) {
        if (kept->troubles.isEmpty())
            kept->troubles << QStringLiteral("it has no surface for them to leave, so none come");
        setup.rate = 0, setup.count = 0;
        setup.lasting = 0;
    } else {
        setup.rate = set.count > 0 ? 0 : set.rate;
        setup.count = set.count;
        setup.lasting = set.to != Particles::unset ? double(set.to - kept->from) / timing.fps : set.count > 0 ? 0 : -1;
    }
    setup.ways[Own] = wayOf(set, kept->radii[0]);
    for (qsizetype i = 0; i < set.children.size(); ++i)
        setup.ways[int(set.children[i].born)] = wayOf(set.children[i], kept->radii[i + 1]);

    setup.at = [course, start = kept->from, begin, trouble = kept->bending](int frame) {
        auto stances = std::make_shared<Stances>(size_t(course->things.size()));
        QVector<SceneObject> shown;
        QVector<Pose> poses;
        if (course->nodes.isEmpty() || frame == 0)
            shown = begin;
        else if (course->bends)
            shown = shownScene(course->objects, start + frame);
        else
            poses = posesAt(course->nodes, start + frame);
        for (qsizetype i = 0; i < course->things.size(); ++i) {
            const int row = course->things[i];
            Stance &stance = (*stances)[size_t(i)];
            stance.place = {toVec(shown.isEmpty() ? poses[row].position : shown[row].position), toQuat(shown.isEmpty() ? poses[row].rotation : shown[row].rotation)};
            if (course->goes[size_t(i)] != Thing::Bends)
                continue;
            const SceneObject &object = shown[row];
            const PolyMesh mesh = evaluatedMesh(object);
            if (!(mesh.faces == course->faces[size_t(i)]) && course->last[size_t(i)]) {
                if (trouble->isEmpty())
                    *trouble = QStringLiteral("%1 has other faces at frame %2 than before, as a live boolean gives it, so for the particles it stays as it was").arg(object.name).arg(start + frame);
                stance.points = course->last[size_t(i)];
                continue;
            }
            const QMatrix4x4 place = objectTransform(object);
            auto points = std::make_shared<std::vector<Vec>>();
            points->reserve(size_t(mesh.vertices.size()));
            for (const QVector3D &p : mesh.vertices)
                points->push_back(toVec(place.map(p)));
            stance.points = course->last[size_t(i)] = points;
        }
        return std::shared_ptr<const Stances>(stances);
    };
    kept->sim = std::make_shared<Sim>(std::move(setup), particleMemory / 4);
    return kept;
}

// That for a set, made anew where what it goes by is another.
std::shared_ptr<Kept> keptFor(const QVector<SceneObject> &stored, int row, const Particles &set, const Timing &timing) {
    std::vector<std::shared_ptr<Kept>> &all = store();
    const auto holds = [&](const Kept &one) {
        if (one.key != stored[row].key || one.name != set.name || one.fps != timing.fps || (set.from == Particles::unset && one.first != timing.first)
            || !one.settings.sameMotion(set))
            return false;
        // The set may have come to hit, or be moved by, others than then.
        QVector<int> things{row};
        for (const QString &key : set.over)
            if (const int other = rowWithKey(stored, key); other >= 0 && stored[other].hasMesh() && !things.contains(other))
                things << other;
        const QVector<bool> animated = animatedRows(stored), bent = bentRows(stored, animated);
        bool moves = false;
        for (const int other : std::as_const(things))
            moves = moves || animated[other] || bent[other];
        if (!moves && hasCuts(stored)) {
            const QVector<bool> cut = reshaped(stored, animated);
            for (const int other : std::as_const(things))
                moves = moves || cut[other];
        }
        const QVector<int> rows = rowsThatCount(stored, things, moves);
        if (rows.size() != one.objects.size())
            return false;
        for (qsizetype i = 0; i < rows.size(); ++i)
            if (!goesAlike(stored[rows[i]], one.objects[i]))
                return false;
        return set.over.isEmpty() || one.radii == radiiOf(set, stored);
    };
    std::shared_ptr<Kept> found;
    for (const auto &one : all)
        if (holds(*one)) {
            found = one;
            break;
        }
    if (!found) {
        // The one before it of the same set is of no more use.
        all.erase(std::remove_if(all.begin(), all.end(), [&](const auto &one) { return one->key == stored[row].key && one->name == set.name; }), all.end());
        found = made(stored, row, set, timing);
        all.push_back(found);
        // Each may keep as much as the others, and those asked for longest ago
        // go first where there are many.
        while (all.size() > 64)
            all.erase(std::min_element(all.begin(), all.end(), [](const auto &a, const auto &b) { return a->asked < b->asked; }));
        for (const auto &one : all)
            one->sim->allow(particleMemory / std::max<size_t>(4, all.size()));
    }
    found->asked = ++clockOf();
    return found;
}

float mixed(const QVector<float> &shares, float age) {
    if (shares.isEmpty())
        return 1;
    const float at = std::clamp(age, 0.0f, 1.0f) * float(shares.size() - 1);
    const int i = std::min(int(at), int(shares.size()) - 1), j = std::min(i + 1, int(shares.size()) - 1);
    return shares[i] + (shares[j] - shares[i]) * (at - float(i));
}

void linear(const QColor &color, float (&rgb)[3]) {
    const auto one = [](float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); };
    rgb[0] = one(color.redF()), rgb[1] = one(color.greenF()), rgb[2] = one(color.blueF());
}

float ageOf(const ParticleCloud &cloud, const Grain &grain) { return float(std::clamp((cloud.time - grain.born) / double(grain.life), 0.0, 1.0)); }

QVector3D axisOf(const ParticleCloud &cloud, const Grain &grain) {
    const double z = 2 * chance(std::uint64_t(cloud.seed), grain.id, ForAxis) - 1, a = 2 * M_PI * chance(std::uint64_t(cloud.seed), grain.id, ForAxis2);
    const double r = std::sqrt(std::max(0.0, 1 - z * z));
    return {float(r * std::cos(a)), float(r * std::sin(a)), float(z)};
}
} // namespace

GrainLook lookOf(const ParticleCloud &cloud, const Grain &grain) {
    const Particles &set = cloud.look;
    const float age = ageOf(cloud, grain);
    GrainLook look;
    look.speed = fromFloats(grain.speed);
    look.place = fromFloats(grain.place) + look.speed * cloud.ahead;
    look.size = set.ownSize() * mixed(set.sizeOverLife, age) * (1 + set.sizeSpread * float(2 * chance(std::uint64_t(cloud.seed), grain.id, ForSize) - 1));
    if (!set.colorOverLife.isEmpty()) {
        const float at = age * float(set.colorOverLife.size() - 1);
        const int i = std::min(int(at), int(set.colorOverLife.size()) - 1), j = std::min(i + 1, int(set.colorOverLife.size()) - 1);
        float other[3];
        linear(set.colorOverLife[i], look.rgb);
        linear(set.colorOverLife[j], other);
        for (int c = 0; c < 3; ++c)
            look.rgb[c] += (other[c] - look.rgb[c]) * (at - float(i));
    } else if (!set.colors.isEmpty()) {
        linear(set.colors[std::min(int(chance(std::uint64_t(cloud.seed), grain.id, ForColor) * double(set.colors.size())), int(set.colors.size()) - 1)], look.rgb);
    } else {
        linear(set.ownColor(), look.rgb);
    }
    look.glow = set.glow * mixed(set.glowOverLife, age);
    look.opacity = std::min(0.99f, set.opacity * mixed(set.opacityOverLife, age));
    return look;
}

QQuaternion turnOf(const ParticleCloud &cloud, const Grain &grain) {
    const Particles &set = cloud.look;
    const auto phase = float(chance(std::uint64_t(cloud.seed), grain.id, ForPhase));
    const QVector3D up = fromFloats(grain.up);
    QQuaternion free;
    if (set.ahead) {
        const QVector3D way = fromFloats(grain.speed);
        // One that stands still faces somewhere all the same.
        const QVector3D to = way.length() > 1e-4f ? way.normalized() : QVector3D(std::cos(6.2831853f * phase), 0, std::sin(6.2831853f * phase));
        const QVector3D over = std::abs(to.y()) > 0.999f ? QVector3D(0, 0, 1) : QVector3D(0, 1, 0);
        free = QQuaternion::fromDirection(to, over);
        if (set.ownSpin() > 0)
            free *= QQuaternion::fromAxisAndAngle(0, 0, 1, 360 * (phase + grain.turned));
    } else {
        // Any way round to begin with, and on about an axis of its own.
        free = QQuaternion::fromAxisAndAngle(axisOf(cloud, grain), 360 * (grain.turned + set.ownSpin() * cloud.ahead))
            * QQuaternion::fromAxisAndAngle(0, 1, 0, 360 * phase);
    }
    if (grain.lies <= 0)
        return free;
    // Down on what it came upon, still as it was seen from above.
    const QVector3D side = free.rotatedVector({1, 0, 0});
    const bool turned = QVector3D::dotProduct(free.rotatedVector({0, 1, 0}), up) < 0;
    const QVector3D across = side - up * QVector3D::dotProduct(side, up);
    const QVector3D x = across.length() > 1e-3f ? across.normalized() : QVector3D::crossProduct(std::abs(up.x()) < 0.7f ? QVector3D(1, 0, 0) : QVector3D(0, 0, 1), up).normalized();
    const QVector3D y = turned && !set.ahead ? -up : up;
    const QQuaternion flat = QQuaternion::fromAxes(x, y, QVector3D::crossProduct(x, y));
    const float s = grain.lies * grain.lies * (3 - 2 * grain.lies);
    return QQuaternion::slerp(free, flat, s);
}

QVector3D spinOf(const ParticleCloud &cloud, const Grain &grain) {
    if (cloud.look.ahead || grain.lies > 0)
        return {};
    return axisOf(cloud, grain) * (cloud.look.ownSpin() * float(2 * M_PI));
}

float streakOf(const ParticleCloud &cloud, const Grain &grain, const GrainLook &look) {
    // Not back to before it was born.
    return look.speed.length() * float(std::min(double(cloud.look.streak), std::max(0.0, cloud.time - grain.born)));
}

bool hasParticles(const QVector<SceneObject> &objects) {
    return std::any_of(objects.cbegin(), objects.cend(), [](const SceneObject &object) { return !object.particles.isEmpty(); });
}

bool particleClouds(const QVector<SceneObject> &stored, const QVector<SceneObject> &shown, const Timing &timing, double frame,
                    std::vector<ParticleCloud> *clouds, const std::function<bool()> &enough) {
    clouds->clear();
    for (int row = 0; row < stored.size() && row < shown.size(); ++row) {
        const SceneObject &object = stored[row];
        if (object.particles.isEmpty() || !particlesSeen(shown[row]) || !object.hasMesh())
            continue;
        for (int set = 0; set < object.particles.size(); ++set) {
            const Particles &one = object.particles[set];
            const auto kept = keptFor(stored, row, one, timing);
            const double at = frame - kept->from;
            const int whole = int(std::floor(at + 1e-6));
            const auto state = kept->sim->at(whole, enough);
            if (!state)
                return false;
            if (enough && enough())
                return false;
            const auto add = [&](const Particles &look) {
                if (state->grains[int(look.born)].empty())
                    return;
                ParticleCloud cloud;
                cloud.row = row, cloud.set = set, cloud.look = look, cloud.seed = one.seed, cloud.state = state;
                cloud.ahead = float((at - whole) / timing.fps);
                cloud.time = double(whole) / timing.fps + double(cloud.ahead);
                if (look.look == Particles::Look::Copies) {
                    cloud.copied = rowWithKey(shown, look.copies);
                    // What isn't there can't be copied.
                    if (cloud.copied < 0 || !shown[cloud.copied].hasMesh())
                        return;
                    const Extent extent = extentOf(shown[cloud.copied]);
                    cloud.middle = (extent.low + extent.high) / 2;
                    cloud.scale = shown[cloud.copied].scale;
                }
                clouds->push_back(std::move(cloud));
            };
            add(one);
            for (const Particles &child : one.children)
                add(child);
        }
    }
    return true;
}

void mostOf(const ParticleCloud &cloud, QVector3D *low, QVector3D *high) {
    const std::vector<Grain> &grains = cloud.grains();
    std::vector<float> along(grains.size());
    const size_t off = grains.size() / 50;
    for (int axis = 0; axis < 3 && !grains.empty(); ++axis) {
        std::transform(grains.begin(), grains.end(), along.begin(), [&](const Grain &grain) { return grain.place[axis]; });
        std::nth_element(along.begin(), along.begin() + std::ptrdiff_t(off), along.end());
        (*low)[axis] = along[off];
        std::nth_element(along.begin(), along.end() - 1 - std::ptrdiff_t(off), along.end());
        (*high)[axis] = along[along.size() - 1 - off];
    }
}

QStringList particleTroubles(const QVector<SceneObject> &stored, int row, int set, const Timing &timing) {
    const Particles &one = stored[row].particles[set];
    const auto kept = keptFor(stored, row, one, timing);
    QStringList troubles = kept->troubles;
    if (!kept->bending->isEmpty())
        troubles << *kept->bending;
    const auto look = [&](const Particles &which, const QString &whose) {
        if (which.look == Particles::Look::Copies) {
            const int other = rowWithKey(stored, which.copies);
            if (other < 0 || !stored[other].hasMesh())
                troubles << whose + QStringLiteral("the object they are copies of is gone, so none are seen");
            else if (other == row && !onlyEmits(stored[row]))
                troubles << whose + QStringLiteral("they are copies of the object they leave");
        }
        if (which.drag == 0 && (!which.wind.isNull() || which.turbulence > 0))
            troubles << whose + QStringLiteral("with a drag of 0 the air doesn't take them along, so wind and turbulence do nothing");
    };
    look(one, {});
    for (const Particles &child : one.children) {
        look(child, bornName(child.born) + ": ");
        if (child.born == Particles::Born::Splash && one.over.isEmpty())
            troubles << QStringLiteral("it splashes where it hits, but hits nothing: say what with over");
    }
    return troubles;
}

ParticleReport particleReport(const QVector<SceneObject> &stored, int row, int set, const Timing &timing, double frame) {
    const auto kept = keptFor(stored, row, stored[row].particles[set], timing);
    const auto state = kept->sim->at(int(std::floor(frame - kept->from + 1e-6)));
    ParticleReport report;
    report.alive = state->alive(), report.born = state->born, report.hits = state->hit, report.crowded = state->crowded;
    bool any = false;
    double sum = 0;
    for (int kind = 0; kind < kinds; ++kind) {
        report.of[kind] = qint64(state->grains[kind].size());
        for (const Grain &grain : state->grains[kind]) {
            const QVector3D p = fromFloats(grain.place);
            if (!any)
                report.low = report.high = p;
            any = true;
            for (int a = 0; a < 3; ++a)
                report.low[a] = std::min(report.low[a], p[a]), report.high[a] = std::max(report.high[a], p[a]);
            const double speed = double(fromFloats(grain.speed).length());
            sum += speed;
            report.fastest = std::max(report.fastest, speed);
            report.resting += grain.on || grain.lies > 0;
        }
    }
    report.speed = report.alive ? sum / double(report.alive) : 0;
    return report;
}

namespace {
double three(double value) { return QString::number(value, 'g', 4).toDouble(); }
QJsonArray three(const QVector3D &v) { return {three(double(v.x())), three(double(v.y())), three(double(v.z()))}; }
QString words(const QVector3D &v) {
    return QString("[%1, %2, %3]").arg(QString::number(three(double(v.x()))), QString::number(three(double(v.y()))), QString::number(three(double(v.z()))));
}
} // namespace

QJsonObject reportToJson(const ParticleReport &report) {
    QJsonObject json{{"alive", report.alive}, {"born", report.born}};
    if (report.alive > 0) {
        json["low"] = three(report.low), json["high"] = three(report.high);
        json["speed"] = three(report.speed), json["fastest"] = three(report.fastest);
    }
    if (report.hits > 0)
        json["hits"] = report.hits;
    if (report.resting > 0)
        json["resting"] = report.resting;
    for (const Kind kind : {Splash, Burst, Trail})
        if (report.of[kind] > 0)
            json[bornName(Particles::Born(kind))] = report.of[kind];
    if (report.crowded)
        json["crowded"] = true;
    return json;
}

QString reportWords(const ParticleReport &report, double frame) {
    if (report.alive == 0)
        return QStringLiteral("none alive at frame %1, %2 born").arg(QString::number(frame), QString::number(report.born));
    QString text = QStringLiteral("%1 alive at frame %2").arg(QString::number(report.alive), QString::number(frame));
    QStringList of;
    for (const Kind kind : {Splash, Burst, Trail})
        if (report.of[kind] > 0)
            of << QStringLiteral("%1 of a %2").arg(QString::number(report.of[kind]), bornName(Particles::Born(kind)));
    if (!of.isEmpty())
        text += " (" + of.join(", ") + ")";
    text += QStringLiteral(" between %1 and %2, at %3 units a second and %4 at most").arg(words(report.low), words(report.high),
                                                                                        QString::number(three(report.speed)), QString::number(three(report.fastest)));
    if (report.hits > 0)
        text += QStringLiteral(", %1 hits so far").arg(report.hits);
    if (report.resting > 0)
        text += QStringLiteral(", %1 lying").arg(report.resting);
    if (report.crowded)
        text += QStringLiteral(", and some were left out as there were more than %1").arg(maxParticles);
    return text;
}

std::size_t particleMemoryTaken() {
    std::size_t sum = 0;
    for (const auto &one : store())
        sum += one->sim->bytes();
    return sum;
}

void forgetParticles() { store().clear(); }
