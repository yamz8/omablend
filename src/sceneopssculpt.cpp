#include "sceneopsparts.h"

#include <QJsonArray>
#include <QJsonObject>
#include <algorithm>
#include <cmath>

#include "attributes.h"
#include "backend.h"
#include "look.h"
#include "modelling.h"
#include "remesh.h"
#include "sceneops.h"
#include "sculpt.h"
#include "sculptshown.h"

// The operations that sculpt. Whoever writes them sees no cursor, so a stroke
// says where it is in ways that can be read off a picture: by a side and how
// far right and up, just as `look` draws that side.

using namespace sceneops;

namespace {

const QString towardPlace = QStringLiteral("toward");

QStringList viewSides() {
    QStringList sides = sideNames();
    sides.removeAll("all");
    return sides;
}

QString placeText() { return "[x, y, z] in the scene, [\"front\", right, up] or [\"toward\", x, y, z]"; }

QVector3D numbersFrom(const QJsonArray &list, int first) {
    return {float(list[first].toDouble()), float(list[first + 1].toDouble()), first + 2 < list.size() ? float(list[first + 2].toDouble()) : 0.0f};
}

QString placeProblem(const QJsonValue &value) {
    const QJsonArray list = value.toArray();
    if (!list.isEmpty() && list[0].isString()) {
        const QString side = list[0].toString();
        const bool toward = side == towardPlace;
        if (!toward && !viewSides().contains(side))
            return QString("%1 is no side: %2 or toward.%3").arg(quoted(side), viewSides().join(", "), didYouMean(side, viewSides() + QStringList{towardPlace}));
        QJsonArray numbers = list;
        numbers.removeFirst();
        if (toward ? !vec3(numbers) || numbersFrom(numbers, 0).isNull() : numbers.size() != 2 || !vec3(QJsonArray{numbers[0], numbers[1], 0}))
            return toward ? QString("[\"toward\", x, y, z] takes a way out from the object's middle, three numbers not all 0")
                          : QString("[%1, right, up] takes two numbers, in scene units from the object's position").arg(quoted(side));
        return {};
    }
    return vec3(value) ? QString() : "a place is " + placeText();
}

// One place, or several in a list.
QJsonArray placesOf(const QJsonValue &at) {
    const QJsonArray list = at.toArray();
    return !list.isEmpty() && list[0].isArray() ? list : QJsonArray{list};
}

struct Surroundings {
    QVector3D middle;
    float across = 0; // From corner to corner of its box.
    explicit Surroundings(const PolyMesh &mesh) {
        QVector3D low = mesh.vertices.value(0), high = low;
        for (const QVector3D &p : mesh.vertices)
            for (int i = 0; i < 3; ++i) {
                low[i] = std::min(low[i], p[i]);
                high[i] = std::max(high[i], p[i]);
            }
        middle = (low + high) / 2;
        across = (high - low).length();
    }
};

// Lays a stroke's places on the surface, as a line for it to go along.
bool layStroke(const Sculptor &sculptor, const Shown &shown, const Surroundings &around, const QJsonArray &places, Stroke *stroke, QString *why) {
    const float radius = stroke->radius;
    const auto away = [&](qsizetype i, float distance) {
        *why = QString("at: %1 is %2 away from the surface").arg(places.size() > 1 ? QString("place %1").arg(i) : QString("the place"), number(std::round(double(distance) * 1000) / 1000));
        return false;
    };
    // As seen from a side: what is first met there, or beside its outline the
    // nearest to it.
    const auto fromSide = [&](const QString &side, float right, float up, float *missed) {
        const QQuaternion turn = lookRotation(side);
        const QVector3D way = shown.wayIn(turn.rotatedVector({0, 0, -1}));
        const QVector3D over = shown.wayIn(turn.rotatedVector({right, up, 0}));
        const QVector3D from = over + way * (QVector3D::dotProduct(around.middle - over, way) - around.across);
        if (const Sculptor::Hit hit = sculptor.first(from, way); hit.hits()) {
            *missed = 0;
            return hit.at;
        }
        const QVector3D beside = sculptor.nearest(from + way * around.across).at;
        const QVector3D off = beside - from;
        *missed = (off - way * QVector3D::dotProduct(off, way)).length();
        return beside;
    };
    const QString side = places[0].toArray()[0].toString();
    const bool oneSide = !side.isEmpty() && side != towardPlace
        && std::all_of(places.begin(), places.end(), [&](const QJsonValue &place) { return place.toArray()[0].toString() == side; });
    QVector<QVector3D> points;
    for (qsizetype i = 0; i < places.size(); ++i) {
        const QJsonArray place = places[i].toArray();
        const QString way = place[0].toString();
        if (way == towardPlace) {
            const QVector3D out = shown.wayIn(numbersFrom(place, 1)).normalized();
            // From outside, so that of several skins it is the outermost.
            const Sculptor::Hit hit = sculptor.first(around.middle + out * (around.across + 1), -out);
            points << (hit.hits() ? hit.at : sculptor.nearest(around.middle + out * around.across / 2).at);
        } else if (!way.isEmpty()) {
            float missed = 0;
            const QVector3D numbers = numbersFrom(place, 1);
            const QVector3D at = fromSide(way, numbers.x(), numbers.y(), &missed);
            if (missed > radius)
                return away(i, missed);
            points << (oneSide ? QVector3D(numbers.x(), numbers.y(), 0) : at);
        } else {
            const Sculptor::Hit hit = sculptor.nearest(shown.pointIn(vec(place)));
            if (hit.distance > std::max(radius, around.across / 4))
                return away(i, hit.distance);
            points << hit.at;
        }
    }
    stroke->pressure = pressuresThrough(points, stroke->pressure, radius / 4);
    if (!oneSide) {
        stroke->points = sculptor.along(points, radius);
        return true;
    }
    // A line seen from one side is a line as it is seen there, over whatever
    // stands out on its way.
    float missed = 0;
    for (const QVector3D &point : lineThrough(points, radius / 4))
        stroke->points << fromSide(side, point.x(), point.y(), &missed);
    return true;
}

bool sculptObject(Run &run, int id, const QJsonObject &op, QJsonObject *report, QStringList *notes, QString *error) {
    const SceneObject object = run.object(id);
    // Places are where they are seen, so its keys count.
    const Shown shown(run.shownObject(id));
    // Into a shape, it is the mesh with all of that and nothing of the others.
    const QString into = op.value("shape").toString();
    PolyMesh start = object.mesh;
    if (!into.isEmpty()) {
        QVector<float> only;
        for (const ShapeKey &shape : object.mesh.shapes)
            only << (shape.name == into ? 1 : 0);
        start = shapedBy(object.mesh, only);
    }
    const PolyMesh before = shown.sized(withoutShapes(start));
    const Surroundings around(before);
    Sculptor sculptor(before, shown.inward());
    sculptor.setMask(maskOf(object.mesh));
    int mirror = 0;
    for (const QChar axis : op.value("mirror").toString())
        mirror |= 1 << (axis.unicode() - 'x');
    const QJsonArray strokes = op.value("strokes").toArray();
    qsizetype reached = 0;
    for (qsizetype i = 0; i < strokes.size(); ++i) {
        const QJsonObject given = strokes[i].toObject();
        Stroke stroke;
        brushFromName(given.value("brush").toString(), &stroke.brush);
        stroke.radius = float(given.value("radius").toDouble());
        stroke.amount = float(given.value("amount").toDouble(double(usualAmount(stroke.brush, stroke.radius))));
        stroke.falloff = usualFalloff(stroke.brush);
        falloffFromName(given.value("falloff").toString(), &stroke.falloff);
        stroke.move = shown.wayIn(vec(given.value("move")));
        stroke.mirror = mirror;
        stroke.everywhere = given.value("at").isString();
        for (const QJsonValue &pressed : given.value("pressure").toArray())
            stroke.pressure << float(pressed.toDouble());
        const QString name = QString("strokes[%1] (%2)").arg(i).arg(brushName(stroke.brush));
        QString why;
        if (!stroke.everywhere && !layStroke(sculptor, shown, around, placesOf(given.value("at")), &stroke, &why)) {
            *error = QString("%1, %2").arg(name, why);
            return false;
        }
        // A brush no wider than the faces it is on moves a point or two, which
        // looks like a fault in the mesh and not like sculpting.
        const float spacing = sculptor.spacingAt(sculptor.nearest(stroke.everywhere ? around.middle : stroke.points[0]).face);
        const bool fine = stroke.everywhere && stroke.brush != Brush::Rough;
        if (!fine && spacing > stroke.radius * 0.8f) {
            *error = QString("%1: %2 is too coarse for it: its points are %3 apart there and the brush reaches %4. First {\"op\": \"remesh\", \"object\": %5, \"size\": %6}")
                         .arg(name, nameOf(object), QString::number(spacing, 'g', 2), QString::number(stroke.radius, 'g', 3), quoted(object.name),
                              QString::number(stroke.radius / 5, 'g', 1));
            return false;
        }
        if (!fine && spacing > stroke.radius * 0.4f)
            *notes << QString("%1: the points of %2 are %3 apart there, coarse for a radius of %4; a remesh to %5 would show it better")
                          .arg(name, nameOf(object), QString::number(spacing, 'g', 2), QString::number(stroke.radius, 'g', 3), QString::number(stroke.radius / 5, 'g', 1));
        const Sculptor::Result result = sculptor.apply(stroke);
        if (!result.ok()) {
            *error = name + ": " + result.error;
            return false;
        }
        if (!result.points)
            *notes << name + " reached nothing that is free to move";
        reached += result.points;
    }
    PolyMesh mesh = object.mesh;
    if (into.isEmpty()) {
        shown.putBack(&mesh, before, sculptor.mesh());
    } else {
        shown.putBack(&start, before, sculptor.mesh());
        QVector<QVector3D> moves(mesh.vertices.size());
        for (qsizetype i = 0; i < moves.size(); ++i)
            moves[i] = start.vertices[i] - mesh.vertices[i];
        const ShapeKey shape = shapeKeyOf(into, moves);
        if (!shapeNamed(mesh, into) && mesh.shapes.size() >= maxShapeKeys) {
            *error = QString("%1 has %2 shapes, the most a mesh can hold").arg(nameOf(object)).arg(maxShapeKeys);
            return false;
        }
        putShape(&mesh, shape);
        if (object.rig.shapes.value(into).value == 0 && object.rig.shapes.value(into).text.isEmpty() && !trackFor(object.tracks, {Channel::Shape, into}))
            *notes << QString("nothing of the shape \"%1\" shows yet: its weight is 0, which the shape operation sets").arg(into);
        report->insert("shape", into);
    }
    putMask(&mesh, sculptor.mask());
    report->insert("points", mesh.vertices.size());
    report->insert("moved", reached);
    return mesh == object.mesh || run.backend.setMesh(id, mesh);
}

bool remakeObject(Run &run, int id, const QJsonObject &op, QJsonObject *report, QString *error) {
    const SceneObject object = run.object(id);
    const bool fewer = op.value("op").toString() == "simplify";
    Remeshed made;
    const ShapeResult result = shapedAtScale(object, [&](const PolyMesh &mesh) {
        float size = float(op.value("size").toDouble());
        if (!fewer && !op.contains("size"))
            size = usualRemeshSize(mesh);
        made = fewer ? simplified(mesh, op.value("faces").toInt()) : remeshed(mesh, size);
        if (!fewer)
            report->insert("size", std::round(double(size) * 1e6) / 1e6);
        ShapeResult shape;
        shape.mesh = made.mesh;
        shape.error = made.error;
        return shape;
    });
    if (!result.ok()) {
        *error = quoted(object.name) + ": " + result.error;
        return false;
    }
    report->insert("faces", result.mesh.faces.size());
    if (!made.lost.isEmpty())
        report->insert("lost", QJsonArray::fromStringList(made.lost));
    return run.backend.setMesh(id, result.mesh);
}

} // namespace

namespace sceneops {

QString strokesProblem(const QJsonValue &value) {
    static const QStringList fields{"brush", "at", "radius", "amount", "falloff", "move", "pressure"};
    const QJsonArray strokes = value.toArray();
    if (strokes.isEmpty())
        return "strokes must be a list like [{\"brush\": \"draw\", \"at\": [\"front\", 0, 0.1], \"radius\": 0.1, \"amount\": 0.03}]";
    for (qsizetype i = 0; i < strokes.size(); ++i) {
        const QString where = QString("strokes[%1]").arg(i);
        const QJsonObject stroke = strokes[i].toObject();
        for (auto it = stroke.begin(); it != stroke.end(); ++it)
            if (!fields.contains(it.key()))
                return QString("%1 has an unknown field %2: a stroke takes %3.%4").arg(where, quoted(it.key()), fields.join(", "), didYouMean(it.key(), fields));
        Brush brush;
        if (const QString name = stroke.value("brush").toString(); !brushFromName(name, &brush))
            return QString("%1: brush must be one of %2, not %3.%4").arg(where, brushNames().join(", "), shown(stroke.value("brush")), didYouMean(name, brushNames()));
        const QString named = QString("%1 (%2)").arg(where, brushName(brush));
        const auto finite = [&](const char *field) { return vec3(QJsonArray{stroke.value(field), 0, 0}); };
        if (!finite("radius") || !(stroke.value("radius").toDouble() >= 0.00001))
            return named + " needs a radius above 0, in scene units";
        Falloff falloff;
        if (stroke.contains("falloff") && !falloffFromName(stroke.value("falloff").toString(), &falloff))
            return QString("%1: falloff must be one of %2, not %3").arg(named, falloffNames().join(", "), shown(stroke.value("falloff")));
        if ((brush == Brush::Grab) != stroke.contains("move") || (stroke.contains("move") && !vec3(stroke.value("move"))))
            return brush == Brush::Grab ? named + " needs move, [x, y, z]: how far and which way" : named + ": move is for grab; the others take an amount";
        if (stroke.contains("amount")) {
            const double amount = stroke.value("amount").toDouble();
            if (!finite("amount"))
                return named + ": amount must be a number";
            if (brush == Brush::Grab)
                return named + ": grab goes by move, and takes no amount";
            const double least = brush == Brush::Smooth || brush == Brush::Flatten ? 0 : -1;
            if (!movesByLength(brush) && (amount < least || amount > 1))
                return QString("%1: its amount is a share, %2 to 1, not %3").arg(named, number(least), number(amount));
        }
        const QJsonValue at = stroke.value("at");
        if (stroke.contains("pressure")) {
            const QJsonArray pressure = stroke.value("pressure").toArray();
            const bool fits = !at.isString() && pressure.size() == placesOf(at).size()
                && std::all_of(pressure.begin(), pressure.end(), [](const QJsonValue &one) { return one.isDouble() && one.toDouble() >= 0 && one.toDouble() <= 1; });
            if (!fits)
                return named + ": pressure is a list of numbers from 0 to 1, one for each place in at";
        }
        if (at.isString()) {
            if (at.toString() != "all")
                return QString("%1: at must be a place, a list of places or \"all\"; a place is %2").arg(named, placeText());
            if (brush != Brush::Inflate && brush != Brush::Smooth && brush != Brush::Rough && brush != Brush::Mask)
                return named + " needs a place: only inflate, smooth, rough and mask go over all of it";
            continue;
        }
        if (at.toArray().isEmpty())
            return QString("%1 needs at: %2, or a list of those for a line through them").arg(named, placeText());
        for (const QJsonValue &place : placesOf(at))
            if (const QString problem = placeProblem(place); !problem.isEmpty())
                return named + ": " + problem;
    }
    return {};
}

bool applySculpting(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error) {
    for (int id : ids) {
        const SceneObject &object = run.object(id);
        if (!object.hasMesh()) {
            *error = QString("%1 is %2, which has no shape to change").arg(nameOf(object), kindOf(object));
            return false;
        }
        if (Shown(object).flat() || (op.value("op").toString() == "sculpt" && Shown(run.shownObject(id)).flat())) {
            *error = QString("%1 has a scale of 0 along an axis, which leaves it no shape to work on").arg(nameOf(object));
            return false;
        }
    }
    if (op.contains("shape") && !isShapeName(op.value("shape").toString())) {
        *error = QString("a shape's name is at most %1 letters, and some that can be seen").arg(maxShapeName);
        return false;
    }
    outcome->ids = ids;
    const bool sculpting = op.value("op").toString() == "sculpt";
    QJsonArray reports;
    QStringList notes;
    // Objects that share a mesh are changed together by the first of them.
    QHash<QString, QJsonObject> done;
    for (int id : ids) {
        const QString mesh = run.object(id).meshId;
        if (!done.contains(mesh)) {
            QJsonObject report;
            if (sculpting ? !sculptObject(run, id, op, &report, &notes, error) : !remakeObject(run, id, op, &report, error))
                return false;
            done.insert(mesh, report);
        }
        reports << done.value(mesh);
    }
    outcome->extra.insert(sculpting ? "sculpted" : "remeshed", reports);
    if (!notes.isEmpty())
        outcome->extra.insert("notes", QJsonArray::fromStringList(notes));
    return true;
}

} // namespace sceneops
