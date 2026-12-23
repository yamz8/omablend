#include "shapeops.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QQuaternion>
#include <QtMath>
#include <cmath>

#include "modelling.h"
#include "objimport.h"
#include "picking.h"

namespace {
bool isPoints(const QJsonValue &value, int numbers, int atLeast) {
    const QJsonArray list = value.toArray();
    if (!value.isArray() || list.size() < atLeast)
        return false;
    for (const QJsonValue &point : list) {
        const QJsonArray at = point.toArray();
        if (at.size() != numbers)
            return false;
        for (const QJsonValue &n : at)
            if (!n.isDouble() || !std::isfinite(n.toDouble()) || std::abs(n.toDouble()) > 1e6)
                return false;
    }
    return true;
}

QVector<QPointF> points2(const QJsonValue &value) {
    QVector<QPointF> points;
    for (const QJsonValue &point : value.toArray())
        points << QPointF(point.toArray()[0].toDouble(), point.toArray()[1].toDouble());
    return points;
}

QVector<QVector3D> points3(const QJsonValue &value) {
    QVector<QVector3D> points;
    for (const QJsonValue &point : value.toArray()) {
        const QJsonArray at = point.toArray();
        points << QVector3D(float(at[0].toDouble()), float(at[1].toDouble()), float(at[2].toDouble()));
    }
    return points;
}

float number(const QJsonObject &op, const char *field, double otherwise) { return float(op.value(field).toDouble(otherwise)); }

QString quoted(const QString &name) { return "\"" + name + "\""; }

bool chosenFaces(const SceneObject &object, const QJsonValue &value, QSet<int> *faces, QString *error) {
    if (value.isArray()) {
        for (const QJsonValue &face : value.toArray()) {
            if (face.toInt() >= object.mesh.faces.size()) {
                *error = QString("%1 has %2 faces, 0 to %3, and %4 isn't one of them")
                             .arg(quoted(object.name))
                             .arg(object.mesh.faces.size())
                             .arg(object.mesh.faces.size() - 1)
                             .arg(face.toInt());
                return false;
            }
            faces->insert(face.toInt());
        }
        return true;
    }
    const QString side = value.toString("top");
    *faces = facesToward(object, side);
    if (faces->isEmpty()) {
        *error = QString("%1 has no face within 20 degrees of the %2").arg(quoted(object.name), side);
        return false;
    }
    return true;
}

bool chosenEdges(const SceneObject &object, const QJsonValue &value, QSet<MeshEdge> *edges, QString *error) {
    if (value.isArray()) {
        const QVector<MeshEdge> all = meshEdges(object.mesh);
        for (const QJsonValue &pair : value.toArray()) {
            const MeshEdge edge = makeEdge(pair.toArray()[0].toInt(), pair.toArray()[1].toInt());
            if (!all.contains(edge)) {
                *error = QString("%1 has no edge between vertices %2 and %3").arg(quoted(object.name)).arg(edge.a).arg(edge.b);
                return false;
            }
            edges->insert(edge);
        }
        return true;
    }
    const QString which = value.toString("sharp");
    if (which == "sharp") {
        *edges = sharpEdges(object);
        if (edges->isEmpty())
            *error = QString("%1 has no edges sharper than 30 degrees to bevel").arg(quoted(object.name));
        return !edges->isEmpty();
    }
    if (which == "all") {
        for (const MeshEdge &edge : meshEdges(object.mesh))
            edges->insert(edge);
        return true;
    }
    // The edges round a side.
    const QSet<int> faces = facesToward(object, which);
    if (faces.isEmpty()) {
        *error = QString("%1 has no face within 20 degrees of the %2").arg(quoted(object.name), which);
        return false;
    }
    *edges = edgesOf(object.mesh, faces) & sharpEdges(object);
    if (edges->isEmpty())
        *error = QString("nothing round %1's %2 is sharper than 30 degrees").arg(quoted(object.name), which);
    return !edges->isEmpty();
}

// A round section, for a sweep given a radius: a pipe, a cable, a rail.
QVector<QPointF> circle(double radius, int segments) {
    QVector<QPointF> points;
    for (int i = 0; i < segments; ++i) {
        const double angle = 2 * M_PI * i / segments;
        points << QPointF(radius * std::cos(angle), radius * std::sin(angle));
    }
    return points;
}
} // namespace

bool isPoints2(const QJsonValue &value, int atLeast) { return isPoints(value, 2, atLeast); }
bool isPoints3(const QJsonValue &value, int atLeast) { return isPoints(value, 3, atLeast); }

std::optional<PolyMesh> shapeFrom(const QJsonObject &op, QString *error) {
    const QString name = op.value("op").toString();
    ShapeResult result;
    if (name == "lathe") {
        result = lathe(points2(op.value("profile")), op.value("segments").toInt(32), number(op, "degrees", 360));
    } else if (name == "extrude") {
        QVector<QVector<QPointF>> holes;
        for (const QJsonValue &hole : op.value("holes").toArray())
            holes << points2(hole);
        result = extrudeProfile(points2(op.value("outline")), holes, number(op, "depth", 1));
    } else {
        const QVector<QPointF> profile = op.contains("radius") ? circle(op.value("radius").toDouble(), op.value("segments").toInt(16))
                                                               : points2(op.value("profile"));
        QVector<float> scales;
        for (const QJsonValue &scale : op.value("scales").toArray())
            scales << float(scale.toDouble());
        result = sweep(profile, points3(op.value("path")), op.value("closed").toBool(), number(op, "twist", 0), scales);
    }
    if (!result.ok()) {
        *error = result.error;
        return std::nullopt;
    }
    return result.mesh;
}

bool changeShape(Backend &backend, const SceneObject &object, const QJsonObject &op, QString *error) {
    const QString name = op.value("op").toString();
    ShapeResult result;
    if (name == "bevel") {
        QSet<MeshEdge> edges;
        if (!chosenEdges(object, op.value("edges"), &edges, error))
            return false;
        result = shapedAtScale(object, [&](const PolyMesh &mesh) {
            return bevelEdges(mesh, edges, number(op, "width", 0.05), op.value("segments").toInt(1));
        });
    } else {
        QSet<int> faces;
        if (!chosenFaces(object, op.value("faces"), &faces, error))
            return false;
        const float amount = number(op, "amount", 0);
        if (name == "inset") {
            result = shapedAtScale(object, [&](const PolyMesh &mesh) { return insetFaces(mesh, faces, amount); });
        } else {
            result = shapedAtScale(object, [&](const PolyMesh &mesh) {
                ShapeResult lifted;
                const Extrusion extrusion = extrudeFaces(mesh, faces);
                if (extrusion.normal.isNull()) {
                    lifted.error = "its chosen faces face every way at once, so there is no one way to extrude them";
                    return lifted;
                }
                lifted.mesh = extrusion.mesh;
                for (int vertex : verticesOf(extrusion.mesh, extrusion.faces))
                    lifted.mesh.vertices[vertex] += extrusion.normal.normalized() * amount;
                return lifted;
            });
        }
    }
    if (!result.ok()) {
        *error = quoted(object.name) + ": " + result.error;
        return false;
    }
    return backend.setMesh(object.id, result.mesh);
}

bool combineObjects(Backend &backend, const SceneObject &object, const QVector<SceneObject> &others, const QString &how,
                    QString *error) {
    BooleanKind kind = BooleanKind::Difference;
    booleanFromName(how, &kind);
    if (!isClosedMesh(object.mesh)) {
        *error = QString("%1 has an open border, so it has no inside to cut or join; a boolean needs solids").arg(quoted(object.name));
        return false;
    }
    for (const SceneObject &other : others) {
        if (!isClosedMesh(evaluatedMesh(other))) {
            *error = QString("%1 has an open border, so it has no inside to cut or join; a boolean needs solids").arg(quoted(other.name));
            return false;
        }
    }
    const ShapeResult result = combined(object, others, kind);
    if (!result.ok()) {
        *error = quoted(object.name) + ": " + result.error;
        return false;
    }
    return backend.setMesh(object.id, result.mesh);
}

bool importInto(Backend &backend, const QJsonObject &op, QVector<int> *ids, QStringList *leftOut, QString *error) {
    const QString file = op.value("file").toString();
    const QString path = QDir::cleanPath(QDir(backend.imageFolder()).absoluteFilePath(file));
    ObjImport model = readModel(path);
    if (!model.ok()) {
        // The Backend has the sentence for every way reading can fail.
        Backend speaker;
        speaker.importModel(path);
        *error = speaker.error();
        if (error->endsWith('.'))
            error->chop(1);
        return false;
    }
    *leftOut = model.leftOut;
    // Moved, turned and sized as one thing, about the file's own origin.
    const auto vector = [&](const char *field) {
        const QJsonArray v = op.value(field).toArray();
        return QVector3D(float(v[0].toDouble()), float(v[1].toDouble()), float(v[2].toDouble()));
    };
    const float scale = number(op, "scale", 1);
    const QQuaternion turn = QQuaternion::fromEulerAngles(vector("rotation"));
    const bool turned = op.contains("rotation");
    for (SceneObject &object : model.objects) {
        object.position = vector("position") + turn.rotatedVector(object.position * scale);
        if (turned)
            object.rotation = tidyAngles((turn * QQuaternion::fromEulerAngles(object.rotation)).toEulerAngles());
        if (object.hasMesh())
            object.scale *= scale;
    }
    const int before = backend.count();
    backend.addObjects(model.objects);
    for (int row = before; row < backend.count(); ++row)
        *ids << backend.storedObjects()[row].id;
    if (op.contains("name")) {
        const QString name = op.value("name").toString().trimmed();
        for (int i = 0; i < ids->size(); ++i)
            backend.rename(ids->at(i), ids->size() == 1 ? name : name + ' ' + backend.storedObjects()[before + i].name);
    }
    return true;
}
