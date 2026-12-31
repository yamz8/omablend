#include "shapeops.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QQuaternion>
#include <QtMath>
#include <algorithm>
#include <cmath>

#include "attributejson.h"
#include "attributes.h"
#include "facesteps.h"
#include "shownscene.h"
#include "smoothing.h"
#include "heldimages.h"
#include "importimages.h"
#include "modelling.h"
#include "objimport.h"
#include "materialparts.h"
#include "picking.h"
#include "sceneopsparts.h"
#include "shownscene.h"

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
            if (edgeNumber(all, edge) < 0) {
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
            *error = QString("%1 has no edges sharper than 30 degrees").arg(quoted(object.name));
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

namespace {
// Which ends of a lathe's open profile were closed, and how not to.
QString closedText(const QVector<QPointF> &ends) {
    QStringList discs;
    for (const QPointF &end : ends)
        discs << QString("at height %1 (radius %2)").arg(end.y()).arg(end.x());
    return QString("the profile ends off the axis, so it was closed with a flat disc %1, making it solid; give "
                   "\"thickness\" for an open shell with a wall that thick, or end the profile on the axis or where it begins")
        .arg(discs.join(" and one "));
}
} // namespace

std::optional<PolyMesh> shapeFrom(const QJsonObject &op, QString *error, QString *note) {
    const QString name = op.value("op").toString();
    ShapeResult result;
    if (name == "lathe") {
        const QVector<QPointF> profile = points2(op.value("profile"));
        const float thickness = number(op, "thickness", 0);
        result = lathe(profile, op.value("segments").toInt(32), number(op, "degrees", 360), thickness);
        if (const QVector<QPointF> ends = closedEnds(profile); thickness <= 0 && !ends.isEmpty())
            *note = closedText(ends);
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
        const auto lift = [&faces](const PolyMesh &mesh, float by) {
            ShapeResult lifted;
            const Extrusion extrusion = extrudeFaces(mesh, faces);
            if (extrusion.normal.isNull()) {
                lifted.error = "its chosen faces face every way at once, so there is no one way to extrude them: \"each\": true takes each the way it faces";
                return lifted;
            }
            lifted.mesh = extrusion.mesh;
            for (int vertex : verticesOf(extrusion.mesh, extrusion.faces))
                lifted.mesh.vertices[vertex] += extrusion.normal.normalized() * by;
            return lifted;
        };
        result = shapedAtScale(object, [&](const PolyMesh &mesh) {
            const float depth = number(op, "depth", 0);
            if (op.value("each").toBool())
                return name == "inset" ? raiseEach(mesh, faces, amount, depth, true) : raiseEach(mesh, faces, 0, amount);
            if (name != "inset")
                return lift(mesh, amount);
            const ShapeResult framed = insetFaces(mesh, faces, amount);
            return framed.ok() && depth != 0 ? lift(framed.mesh, depth) : framed;
        });
    }
    if (!result.ok()) {
        *error = quoted(object.name) + ": " + result.error;
        return false;
    }
    return backend.setMesh(object.id, result.mesh);
}

bool divideObject(Backend &backend, const SceneObject &object, const QJsonObject &op, QString *note, QString *error) {
    QSet<int> faces;
    if (!chosenFaces(object, op.contains("faces") ? op.value("faces") : QJsonValue("all"), &faces, error))
        return false;
    FaceGrid grid;
    grid.across = op.value("across").toInt(1), grid.up = op.value("up").toInt(1);
    grid.size = number(op, "size", 0);
    // shapedAtScale() hands over the mesh as large as it is shown.
    QMatrix4x4 into = objectTransform(object);
    const QVector3D size(std::abs(object.scale.x()), std::abs(object.scale.y()), std::abs(object.scale.z()));
    if (size.x() > 0 && size.y() > 0 && size.z() > 0)
        into.scale(QVector3D(1, 1, 1) / size);
    int left = 0;
    ShapeResult result = shapedAtScale(object, [&](const PolyMesh &mesh) { return divideFaces(mesh, faces, grid, into, maxEvaluatedFaces, &left); });
    if (result.ok() && left == faces.size())
        result.error = "none of those faces has four corners, and only such are cut into rows and columns";
    if (!result.ok()) {
        *error = quoted(object.name) + ": " + result.error;
        return false;
    }
    *note = QString("%1: cut %2 faces into %3").arg(quoted(object.name)).arg(faces.size() - left).arg(result.faces.size());
    if (left > 0)
        *note += QString("; %1 without four corners stayed whole").arg(left);
    return result.mesh.faces.size() == object.mesh.faces.size() || backend.setMesh(object.id, result.mesh);
}

bool numberFaces(const SceneObject &object, QJsonObject *op, QString *error) {
    QSet<int> faces;
    if (!chosenFaces(object, op->value("faces"), &faces, error))
        return false;
    QVector<int> ordered(faces.cbegin(), faces.cend());
    std::sort(ordered.begin(), ordered.end());
    QJsonArray numbers;
    for (int face : std::as_const(ordered))
        numbers << face;
    op->insert("faces", numbers);
    return true;
}

bool changeAttribute(Backend &backend, const SceneObject &object, const QJsonObject &op, QString *error) {
    const QString name = op.value("name").toString();
    PolyMesh mesh = object.mesh;
    const Attribute *old = attributeNamed(mesh, name);
    const auto fail = [&](const QString &why) {
        *error = quoted(object.name) + ": " + why;
        return false;
    };
    if (op.contains("remove")) {
        if (!old)
            return fail("it has no attribute " + quoted(name));
        mesh.attributes.removeIf([&](const Attribute &attribute) { return attribute.name == name; });
        return backend.setMesh(object.id, mesh);
    }
    // One it has already needn't be described again.
    if (!old && (!op.contains("on") || !op.contains("type")))
        return fail(QString("it has no attribute %1 yet, so on (point, edge, face or corner) and type (number, whole, flag, "
                            "vector2, vector3 or color) are needed to make it").arg(quoted(name)));
    QJsonObject entry{{"name", name},
                      {"on", op.contains("on") ? op.value("on") : QJsonValue(attributeOnName(old->on))},
                      {"type", op.contains("type") ? op.value("type") : QJsonValue(attributeTypeName(old->type))}};
    QString why;
    if (op.contains("values")) {
        entry.insert("values", op.value("values"));
        if (op.contains("edges"))
            entry.insert("edges", op.value("edges"));
        if (!attributeFromJson(entry, &mesh, &why))
            return fail(quoted(name) + ' ' + why);
        return backend.setMesh(object.id, mesh);
    }

    Attribute attribute{name, AttributeOn::Point, AttributeType::Number, {}};
    attributeOnFromName(entry.value("on").toString(), &attribute.on);
    attributeTypeFromName(entry.value("type").toString(), &attribute.type);
    if (old && !old->isLike(attribute))
        return fail(QString("%1 is a %2 on each %3 already: give values for all of it to replace it, or remove it first")
                        .arg(quoted(name), attributeTypeName(old->type), attributeOnName(old->on)));
    const int width = attribute.width();
    attribute.values = old ? old->values : QVector<float>(countOn(mesh, attribute.on) * width, 0);
    float value[4] = {};
    if (!attributeValueFromJson(op.value("value"), attribute.type, value, &why))
        return fail("value " + why);
    const auto put = [&](qsizetype at) { std::copy_n(value, width, attribute.values.data() + at * width); };

    if (op.contains("points")) {
        if (attribute.on != AttributeOn::Point)
            return fail("points are for an attribute on points");
        for (const QJsonValue &point : op.value("points").toArray()) {
            if (point.toDouble() >= double(mesh.vertices.size()))
                return fail(QString("it has %1 points, 0 to %2, and %3 isn't one of them")
                                .arg(mesh.vertices.size()).arg(mesh.vertices.size() - 1).arg(point.toDouble()));
            put(point.toInt());
        }
    } else if (op.contains("edges")) {
        if (attribute.on != AttributeOn::Edge)
            return fail("edges are for an attribute on edges");
        QSet<MeshEdge> edges;
        if (!chosenEdges(object, op.value("edges"), &edges, error))
            return false;
        const QVector<MeshEdge> all = meshEdges(mesh);
        for (const MeshEdge &edge : std::as_const(edges))
            put(edgeNumber(all, edge));
    } else {
        // Of the faces chosen, or of all of them: themselves, or their
        // corners, points or edges.
        QSet<int> faces;
        if (!chosenFaces(object, op.contains("faces") ? op.value("faces") : QJsonValue("all"), &faces, error))
            return false;
        const QVector<MeshEdge> all = attribute.on == AttributeOn::Edge ? meshEdges(mesh) : QVector<MeshEdge>();
        qsizetype corner = 0;
        for (int f = 0; f < mesh.faces.size(); ++f) {
            const Face face = std::as_const(mesh.faces)[f];
            if (faces.contains(f)) {
                if (attribute.on == AttributeOn::Face)
                    put(f);
                for (qsizetype c = 0; c < face.size(); ++c) {
                    if (attribute.on == AttributeOn::Corner)
                        put(corner + c);
                    else if (attribute.on == AttributeOn::Point)
                        put(face[c]);
                    else if (attribute.on == AttributeOn::Edge)
                        put(edgeNumber(all, makeEdge(face[c], face[(c + 1) % face.size()])));
                }
            }
            corner += face.size();
        }
    }
    // Counted first: writing to the list may move what old points at.
    const qsizetype place = old ? old - mesh.attributes.constData() : -1;
    if (place >= 0)
        mesh.attributes[place] = attribute;
    else
        mesh.attributes << attribute;
    return backend.setMesh(object.id, mesh);
}

bool sharpenObject(Backend &backend, const SceneObject &object, const QJsonObject &op, int *count, QString *error) {
    const PolyMesh &mesh = object.mesh;
    const bool clear = op.contains("clear");
    const Attribute *old = attributeNamed(mesh, sharpName);
    if (old && (old->on != AttributeOn::Edge || old->type != AttributeType::Flag)) {
        *error = QString("%1: its attribute \"sharp\" is a %2 on each %3, where edges are marked by a flag on each edge: remove it with "
                         "attribute first").arg(quoted(object.name), attributeTypeName(old->type), attributeOnName(old->on));
        return false;
    }
    QSet<MeshEdge> edges;
    if (op.contains("edges")) {
        if (!chosenEdges(object, op.value("edges"), &edges, error))
            return false;
    } else if (op.contains("angle")) {
        edges = sharpEdges(object, float(op.value("angle").toDouble()));
        if (edges.isEmpty() && !clear) {
            *error = QString("%1 has no edges where faces turn by more than %2 degrees").arg(quoted(object.name)).arg(op.value("angle").toDouble());
            return false;
        }
    } else if (op.contains("faces")) {
        QSet<int> faces;
        if (!chosenFaces(object, op.value("faces"), &faces, error))
            return false;
        edges = outlineOf(mesh, faces);
        if (edges.isEmpty()) {
            *error = quoted(object.name) + ": those faces have no outline, as no other face meets them: name some of the faces, or use edges or angle";
            return false;
        }
    } else {
        const QVector<MeshEdge> all = meshEdges(mesh);
        edges = QSet<MeshEdge>(all.cbegin(), all.cend());
    }
    const PolyMesh marked = withEdgesMarked(mesh, sharpName, edges, !clear);
    const QVector<float> *marks = sharpMarks(marked);
    *count = marks ? int(marks->count(1.0f)) : 0;
    return marked == mesh || backend.setMesh(object.id, marked);
}

bool paintObject(Backend &backend, const SceneObject &object, const QJsonObject &op, QString *error) {
    const QString name = op.value("material").toString();
    const auto fail = [&](const QString &why) {
        *error = quoted(object.name) + ": " + why;
        return false;
    };
    const QVector<MaterialPart> shown = shownParts(object);
    QStringList names;
    for (const MaterialPart &part : shown)
        names << part.name;
    // Where it is another object's, which is joined in and stays editable.
    const auto joinedFrom = [&]() -> QString {
        const QString key = cameFrom(object, name);
        const int row = key.isEmpty() ? -1 : backend.rowOf(backend.withKey(key));
        return row < 0 ? QString()
                       : quoted(name) + " comes from " + quoted(backend.storedObjects()[row].name) + ", which is joined to it: change it there, or apply the boolean first";
    };
    if (op.contains("remove")) {
        if (backend.removePart(object.id, name))
            return true;
        if (const QString joined = joinedFrom(); !joined.isEmpty())
            return fail(joined);
        if (names.contains(name))
            return fail(quoted(name) + " comes from its recipe, so it can be changed but not removed");
        return fail(names.isEmpty() ? QString("it has no material but its own") : QString("it has no material %1; it has %2").arg(quoted(name), names.join(", ")));
    }
    QSet<int> faces;
    if (op.contains("faces") && !chosenFaces(object, op.value("faces"), &faces, error))
        return false;
    if (const QString joined = joinedFrom(); !joined.isEmpty())
        return fail(joined);
    if (!name.isEmpty() && partNamed(object.parts, name) < 0 && object.parts.size() >= maxMaterialParts)
        return fail(QString("it has %1 materials, and that is the most one object can have").arg(maxMaterialParts));
    const QStringList layers = layerFields();
    const auto look = [&](MaterialPart &part) {
        SurfaceMaterial &m = part.material;
        for (const auto &[field, value] : {std::pair{"metallic", &m.metallic}, {"roughness", &m.roughness}, {"emission", &m.emission},
                                           {"transmission", &m.transmission}, {"ior", &m.ior}})
            if (op.contains(field))
                *value = float(op.value(field).toDouble());
        const auto color = [&](const QString &field) {
            QColor read;
            sceneops::color(op.value(field), &read);
            return read;
        };
        if (op.contains("color"))
            part.color = color("color");
        for (const QString &field : layers)
            if (op.contains(field))
                setLayer(&m.layers, field, op.value(field).isDouble() ? op.value(field).toVariant() : QVariant(color(field)));
        if (op.contains("texture")) {
            m.texture = SceneTexture();
            if (!op.value("texture").isNull())
                textureFromJson(newTexture(op.value("texture"), backend.imageFolder()), &m.texture);
            m.texture = absoluteTexture(m.texture, backend.imageFolder());
        }
        if (QString why; op.contains("vary"))
            MaterialVary::read(op.value("vary"), &m.vary, &why);
    };
    if (!backend.paint(object.id, name, look, QVector<int>(faces.cbegin(), faces.cend())))
        return fail("it couldn't be painted");
    if (!op.contains("rename"))
        return true;
    const QString to = op.value("rename").toString().trimmed();
    if (to != name && names.contains(to))
        return fail("it has a material " + quoted(to) + " already");
    return backend.renamePart(object.id, name, to) || fail(quoted(to) + " can't be its name: " + partNameProblem(to));
}

bool unwrapObject(Backend &backend, const SceneObject &object, const QJsonObject &op, QJsonObject *report, QString *error) {
    UnwrapOptions options;
    options.angle = number(op, "angle", options.angle);
    options.margin = number(op, "margin", options.margin);
    const Unwrapped result = unwrappedAtScale(object, options);
    if (!result.ok()) {
        *error = quoted(object.name) + ": " + result.error;
        return false;
    }
    const auto rounded = [](float value) { return std::round(double(value) * 1000) / 1000; };
    *report = {{"islands", result.islands}, {"coverage", rounded(result.coverage)}, {"stretch", rounded(result.stretch)}};
    return backend.setMesh(object.id, result.mesh);
}

bool combineObjects(Backend &backend, const SceneObject &object, const QVector<SceneObject> &others, const QString &how, const QString &wears,
                    QString *error) {
    BooleanKind kind = BooleanKind::Difference;
    booleanFromName(how, &kind);
    if (!isClosedMesh(modifiersCanStay(object, kind) ? object.mesh : evaluatedMesh(object))) {
        *error = QString("%1 has an open border, so it has no inside to cut or join; a boolean needs solids").arg(quoted(object.name));
        return false;
    }
    for (const SceneObject &other : others) {
        if (!isClosedMesh(evaluatedMesh(other))) {
            *error = QString("%1 has an open border, so it has no inside to cut or join; a boolean needs solids").arg(quoted(other.name));
            return false;
        }
    }
    Modifier::Wears worn = Modifier::Wears::Usual;
    wearsFromName(wears, &worn);
    QVector<MaterialPart> parts;
    const ShapeResult result = combined(object, others, kind, worn, &parts);
    if (!result.ok()) {
        *error = quoted(object.name) + ": " + result.error;
        return false;
    }
    return backend.setMesh(object.id, result.mesh, &parts);
}

static Track turnedTrack(const Track &track, const QQuaternion &turn) {
    Track out = track;
    if (track.keys.isEmpty())
        return out;
    const int first = track.keys.first().frame, last = track.keys.last().frame;
    if (last - first < maxKeysPerTrack) {
        out.keys.clear();
        for (int frame = first; frame <= last; ++frame) {
            QVector3D angles;
            valueAt(track, frame, &angles);
            out.keys << Key{frame, angles, Ease::Linear};
        }
    }
    QVector3D before = out.keys.first().value;
    for (Key &key : out.keys)
        key.value = before = nearestSameTurn(tidyAngles((turn * QQuaternion::fromEulerAngles(key.value)).toEulerAngles()), before);
    return out;
}

bool importInto(Backend &backend, const QJsonObject &op, QVector<int> *ids, QStringList *leftOut, QString *error) {
    const QString file = op.value("file").toString();
    const QString path = QDir::cleanPath(QDir(backend.imageFolder()).absoluteFilePath(file));
    ObjImport model = readModelWithImages(path, &backend.heldImages());
    if (!model.ok()) {
        // The Backend has the sentence for every way reading can fail.
        Backend speaker;
        speaker.importModel(path);
        *error = speaker.error();
        if (error->endsWith('.'))
            error->chop(1);
        return false;
    }
    *leftOut = backend.leftOutOf(model);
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
        if (object.hasScale())
            object.scale *= scale;
        for (Track &track : object.tracks) {
            // Angles that go straight from one to the next don't once they are
            // turned, so each frame between has a key.
            if (track.channel == Channel::Rotation && turned)
                track = turnedTrack(track, turn);
            for (Key &key : track.keys) {
                if (track.channel == Channel::Position)
                    key.value = vector("position") + turn.rotatedVector(key.value * scale);
                else if (track.channel == Channel::Scale)
                    key.value *= scale;
            }
        }
    }
    const int before = backend.count();
    backend.addObjects(model.objects, model.keyed ? &model.timing : nullptr);
    for (int row = before; row < backend.count(); ++row)
        *ids << backend.storedObjects()[row].id;
    if (op.contains("name")) {
        const QString name = op.value("name").toString().trimmed();
        for (int i = 0; i < ids->size(); ++i)
            backend.rename(ids->at(i), ids->size() == 1 ? name : name + ' ' + backend.storedObjects()[before + i].name);
    }
    return true;
}
