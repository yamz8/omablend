#include "curveops.h"

#include <QJsonArray>

#include "curve.h"
#include "meshes.h"

namespace {
const QStringList wholeFields{"points", "closed", "radius", "sides", "steps", "profile"};
const QStringList pointFields{"at", "corner", "smooth", "in", "out", "size", "tilt"};

// The fields the operation gives put over those the curve has, a profile
// taking the place of a radius and a radius that of a profile.
QJsonObject withFields(QJsonObject curve, const QJsonObject &op) {
    if (op.contains("profile"))
        curve.remove("radius"), curve.remove("sides");
    if (op.contains("radius") || op.contains("sides"))
        curve.remove("profile");
    for (const QString &field : wholeFields)
        if (op.contains(field))
            curve.insert(field, op.value(field));
    return curve;
}
} // namespace

std::optional<PolyMesh> curveFrom(const QJsonObject &op, QString *error) {
    Curve curve;
    if (!curveFromJson(withFields({}, op), &curve, error))
        return std::nullopt;
    return curveMesh(curve);
}

bool isCurvePoints(const QJsonValue &value, QString *why) {
    Curve curve;
    return curveFromJson(QJsonObject{{"points", value}}, &curve, why);
}

bool changeCurve(Backend &backend, const SceneObject &object, const QJsonObject &op, QString *error) {
    const auto fail = [&](const QString &why) {
        *error = '"' + object.name + "\": " + why;
        return false;
    };
    if (!object.mesh.curve)
        return fail("it isn't a curve, or was changed into a plain mesh; make one with the curve operation");
    Curve curve = *object.mesh.curve;
    const auto numbered = [&](const char *field, int *point) {
        const int count = int(curve.points.size()), given = op.value(field).toInt();
        *point = given < 0 ? given + count : given;
        if (*point >= 0 && *point < count)
            return true;
        return fail(QString("it has %1 points, 0 to %2 or -1 for the last, and %3 isn't one of them").arg(count).arg(count - 1).arg(given));
    };
    int point = -1;
    if (op.contains("insertAfter")) {
        if (!numbered("insertAfter", &point))
            return false;
        if (point == curve.points.size() - 1 && !curve.closed) {
            // Past the end there is no path to halve, so it has to be told where.
            if (!op.contains("at"))
                return fail("a point after the last needs at, [x, y, z]");
            curve.points << curve.points.last();
            curve.points.last().handles = CurvePoint::Smooth;
        } else {
            curve = withPointAfter(curve, point);
        }
        ++point;
    } else if (op.contains("point") && !numbered("point", &point)) {
        return false;
    }
    QJsonObject json = curveToJson(curve);
    if (point >= 0) {
        QJsonArray points = json.value("points").toArray();
        if (op.value("remove").toBool()) {
            points.removeAt(point);
        } else {
            QJsonObject entry = points[point].isObject() ? points[point].toObject() : QJsonObject{{"at", points[point]}};
            // One way of going through a point takes the place of another.
            if (op.contains("corner") || op.contains("smooth"))
                entry.remove("in"), entry.remove("out");
            if (op.contains("in") || op.contains("out") || op.contains("smooth"))
                entry.remove("corner");
            for (const QString &field : pointFields)
                if (op.contains(field) && field != "smooth")
                    entry.insert(field, op.value(field));
            points[point] = entry;
        }
        json.insert("points", points);
    }
    QString why;
    if (!curveFromJson(withFields(json, op), &curve, &why))
        return fail(why);
    return backend.setCurve(object.id, curve) || fail("that makes no shape");
}
