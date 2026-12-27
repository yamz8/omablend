#include "sceneopsplace.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

#include "attributes.h"
#include "faceplace.h"
#include "formula.h"
#include "modelling.h"
#include "modifiers.h"
#include "picking.h"

namespace sceneops {
namespace {

const QStringList &placeFields() {
    static const QStringList names{"where", "inside", "near", "within", "space"};
    return names;
}

bool isReference(const QJsonValue &value) {
    return (value.isString() && !value.toString().trimmed().isEmpty())
        || (value.isDouble() && value.toDouble() == std::floor(value.toDouble()) && std::abs(value.toDouble()) < 1e9);
}

// The painted numbers a formula can name, each with what it is on every face:
// its own, or the mean over the face's points or corners.
QHash<QString, QVector<float>> paintedNumbers(const PolyMesh &mesh, const QStringList &wanted) {
    QHash<QString, QVector<float>> found;
    for (const Attribute &attribute : mesh.attributes) {
        if (!wanted.contains(attribute.name) || attribute.width() != 1 || attribute.on == AttributeOn::Edge)
            continue;
        QVector<float> each(mesh.faces.size());
        qsizetype corner = 0;
        for (qsizetype f = 0; f < mesh.faces.size(); ++f) {
            const Face face = mesh.faces.at(f);
            float sum = 0;
            for (qsizetype c = 0; c < face.size(); ++c)
                sum += attribute.on == AttributeOn::Face ? attribute.values[f] : attribute.on == AttributeOn::Point ? attribute.values[face[c]] : attribute.values[corner + c];
            each[f] = sum / float(face.size());
            corner += face.size();
        }
        found.insert(attribute.name, each);
    }
    return found;
}

QStringList paintedNames(const PolyMesh &mesh) {
    QStringList names;
    for (const Attribute &attribute : mesh.attributes)
        if (attribute.width() == 1 && attribute.on != AttributeOn::Edge)
            names << attribute.name;
    return names;
}

QString lying(const QVector<FaceSpot> &spots) {
    QStringList ranges;
    for (const char *name : {"x", "y", "z", "height", "up"}) {
        double least = std::numeric_limits<double>::infinity(), most = -least, value = 0;
        for (const FaceSpot &spot : spots) {
            spot.named(name, &value);
            least = std::min(least, value), most = std::max(most, value);
        }
        ranges << QString("%1 %2 to %3").arg(QLatin1String(name), number(std::round(least * 1000) / 1000), number(std::round(most * 1000) / 1000));
    }
    return ranges.join(", ");
}

} // namespace

QString placeProblem(const QJsonObject &place) {
    for (const QString &key : place.keys())
        if (!placeFields().contains(key))
            return QString("has no %1: a place takes %2").arg(quoted(key), placeFields().join(", "));
    if (!place.contains("where") && !place.contains("inside") && !place.contains("near"))
        return "needs where (a formula, like \"y > 2\" or \"up > 0.7\"), inside (a closed object) or near (an object or a point) to say which";
    if (place.contains("where")) {
        Formula formula;
        QString why;
        if (!place.value("where").isString())
            return "where must be a formula, like \"y > 2\" or \"up > 0.7\", not " + shown(place.value("where"));
        if (!Formula::read(place.value("where").toString(), &formula, &why))
            return "where: " + why;
    }
    if (place.contains("inside") && !isReference(place.value("inside")))
        return "inside must be a closed object, by its index or its name, not " + shown(place.value("inside"));
    if (place.contains("near") && !isReference(place.value("near")) && !vec3(place.value("near")))
        return "near must be an object, by its index or its name, or a point [x, y, z], not " + shown(place.value("near"));
    if (place.contains("near") != place.contains("within"))
        return place.contains("near") ? "near needs within, how far from it, in scene units" : "within is how far from near: give near, an object or a point";
    if (const QJsonValue within = place.value("within"); place.contains("within") && (!within.isDouble() || !(within.toDouble() >= 0 && within.toDouble() <= 1e6)))
        return "within must be a number from 0 to 1000000, not " + shown(within);
    if (place.contains("space") && place.value("space") != "scene" && place.value("space") != "object")
        return "space must be scene or object, not " + shown(place.value("space"));
    return {};
}

bool withPlaceFound(const Run &run, int id, QJsonObject *op, QString *note, bool *none, QString *error) {
    *none = false;
    const QString field = op->value("faces").isObject() ? "faces" : "edges";
    if (!op->value(field).isObject())
        return true;
    const QJsonObject place = op->value(field).toObject();
    const SceneObject object = run.object(id);
    const auto fail = [&](const QString &why) {
        *error = field + ": " + why;
        return false;
    };

    // Everything is looked at in one space: the scene's, or the object's own
    // axes with its lengths as the scene has them.
    const QMatrix4x4 standing = objectTransform(object);
    QMatrix4x4 into = standing, fromScene;
    if (place.value("space") == "object") {
        into.setToIdentity();
        into.scale(object.scale);
        QMatrix4x4 still;
        still.translate(object.position);
        still.rotate(QQuaternion::fromEulerAngles(object.rotation));
        fromScene = still.inverted();
    }
    const QVector<FaceSpot> spots = faceSpots(object.mesh, into, fromScene.mapVector({0, 1, 0}));

    FaceRule rule;
    Formula formula;
    QVector<const QVector<float> *> painted;
    QHash<QString, QVector<float>> numbers;
    int nothing = -1; // The face the formula has no number for.
    if (place.contains("where")) {
        QString why;
        if (!Formula::read(place.value("where").toString(), &formula, &why))
            return fail("where: " + why);
        numbers = paintedNumbers(object.mesh, formula.names());
        for (const QString &name : formula.names()) {
            const auto own = numbers.constFind(name);
            painted << (FaceSpot::names().contains(name) || own == numbers.cend() ? nullptr : &*own);
            if (!painted.last() && !FaceSpot::names().contains(name)) {
                const QStringList others = paintedNames(object.mesh);
                return fail(QString("where: there is no %1.%2 It can use %3%4").arg(quoted(name), didYouMean(name, FaceSpot::names() + others), FaceSpot::names().join(", "),
                                    others.isEmpty() ? QString() : ", and what is painted on " + nameOf(object) + ": " + others.join(", ")));
            }
        }
        rule.where = [&](const FaceSpot &spot) {
            QVector<double> values(formula.names().size());
            for (qsizetype i = 0; i < values.size(); ++i)
                if (painted[i])
                    values[i] = double(painted[i]->at(int(spot.index)));
                else
                    spot.named(formula.names()[i], &values[i]);
            const double value = formula.value(values.constData());
            if (!std::isfinite(value) && nothing < 0)
                nothing = int(spot.index);
            return value != 0;
        };
    }
    const auto other = [&](const char *name, int *with) {
        *with = run.resolve(place.value(name), field + "." + name, error);
        if (*with == id)
            fail(QString("%1 is %2 itself: name another object").arg(QLatin1String(name), nameOf(object)));
        return *with >= 0 && *with != id;
    };
    std::optional<ShapeNear> inside, near;
    if (place.contains("inside")) {
        int with = -1;
        if (!other("inside", &with))
            return false;
        const SceneObject solid = run.object(with);
        if (!solid.hasMesh())
            return fail(QString("inside: %1 is %2, which has no inside: use near").arg(nameOf(solid), kindOf(solid)));
        inside.emplace(evaluatedMesh(solid), fromScene * objectTransform(solid));
        if (!inside->closed())
            return fail(QString("inside: %1 is open, so it has no inside: name a closed shape, such as a cube put round them, or use near").arg(nameOf(solid)));
        rule.inside = &*inside;
    }
    std::optional<QVector3D> point;
    const float distance = float(place.value("within").toDouble());
    if (place.contains("near")) {
        QVector3D at;
        if (vec3(place.value("near"), &at)) {
            point = at;
        } else {
            int with = -1;
            if (!other("near", &with))
                return false;
            const SceneObject thing = run.object(with);
            if (thing.hasMesh())
                near.emplace(evaluatedMesh(thing), fromScene * objectTransform(thing));
            if (!near || near->isEmpty())
                near.reset(), point = fromScene.map(thing.position);
        }
        if (near) {
            rule.near = &*near;
            rule.distance = distance;
        } else {
            const auto formulaHolds = rule.where;
            rule.where = [=](const FaceSpot &spot) { return (spot.at - *point).length() <= distance && (!formulaHolds || formulaHolds(spot)); };
        }
    }

    const QSet<int> chosen = facesWhere(spots, rule);
    if (nothing >= 0)
        return fail(QString("where: it gives no number for face %1, as when something is divided by 0 or the root taken of what is below it").arg(nothing));
    const QString space = place.value("space") == "object" ? "along its own axes, from its own middle" : "in the scene";
    if (chosen.isEmpty()) {
        *none = true;
        return fail(QString("none of %1's %2 faces is there. Their middles are, %3: %4").arg(nameOf(object)).arg(spots.size()).arg(space, lying(spots)));
    }
    const bool modified = std::any_of(object.modifiers.cbegin(), object.modifiers.cend(), [](const Modifier &one) { return one.enabled; });
    *note = QString("%1: chose %2 of %3 faces%4").arg(nameOf(object)).arg(chosen.size()).arg(spots.size()).arg(modified ? ", its own, before its modifiers" : "");
    QJsonArray list;
    if (field == "faces") {
        QVector<int> ordered(chosen.cbegin(), chosen.cend());
        std::sort(ordered.begin(), ordered.end());
        for (int face : std::as_const(ordered))
            list << face;
    } else {
        QVector<MeshEdge> ordered;
        for (const MeshEdge &edge : edgesOf(object.mesh, chosen) & sharpEdges(object))
            ordered << edge;
        if (ordered.isEmpty()) {
            *none = true;
            return fail(QString("nothing round the %1 faces of %2 there is sharper than 30 degrees").arg(chosen.size()).arg(nameOf(object)));
        }
        std::sort(ordered.begin(), ordered.end(), [](const MeshEdge &a, const MeshEdge &b) { return a.a != b.a ? a.a < b.a : a.b < b.b; });
        for (const MeshEdge &edge : std::as_const(ordered))
            list << QJsonArray{edge.a, edge.b};
        *note += QString(", with %1 sharp edges round them").arg(ordered.size());
    }
    op->insert(field, list);
    return true;
}

} // namespace sceneops
