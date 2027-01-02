#include "sceneops.h"

#include "sceneroom.h"

#include <QColor>
#include <QHash>
#include <QJsonObject>
#include <QMatrix4x4>
#include <QRegularExpression>
#include <QSet>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

#include "curveops.h"
#include "modelling.h"
#include "textops.h"
#include "blend.h"
#include "blendops.h"
#include "agentcommands.h"
#include "backend.h"
#include "builtinimages.h"
#include "cuts.h"
#include "depthoffield.h"
#include "environment.h"
#include "lightlevel.h"
#include "picking.h"
#include "rig.h"
#include "sceneindex.h"
#include "sceneopsparts.h"
#include "sceneopsplace.h"
#include "shapeops.h"
#include "shownscene.h"

using namespace sceneops;

namespace sceneops {

QString quoted(const QString &text) { return "\"" + text + "\""; }

// "a mirror", "an array".
QString withArticle(const QString &word) { return (QString("aeiou").contains(word.left(1)) ? "an " : "a ") + word; }

// What an object is, for errors: a cube, a sun, a camera.
QString kindOf(const SceneObject &object) {
    if (object.isLight() && object.kind != "sun")
        return withArticle(object.kind) + " light";
    if (object.kind == importedKind)
        return "a mesh";
    return withArticle(object.kind);
}

QString nameOf(const SceneObject &object) { return quoted(object.name); }

QString noAngle(const SceneObject &camera) {
    return QString("%1 has a height of %2 and no perspective, so a field of view would do nothing: set its height, or give \"height\": 0 beside fov for perspective")
        .arg(nameOf(camera), number(camera.parallelHeight));
}

} // namespace sceneops

namespace {

// A height is a camera's or an area light's, each with its own range, and only a
// camera's has keys. Why it can't be so, or empty when it can.
QString heightRefused(const SceneObject &object, const QJsonObject &op) {
    const bool given = op.contains("height"), hasFrame = op.contains("frame");
    const double height = op.value("height").toDouble();
    if (object.kind == "area" && given) {
        if (height < LightPanel::minSize || height > LightPanel::maxSize)
            return QString("height of an area light must be from %1 to %2, not %3").arg(number(LightPanel::minSize), number(LightPanel::maxSize), number(height));
        if (hasFrame || op.value("rest").toBool())
            return QString("an area light's height has no keys: it is the same in every frame, so leave out %1").arg(hasFrame ? "frame" : "rest");
    }
    if (!object.isCamera())
        return {};
    if (given && height > 0 && height < minParallelHeight)
        return QString("height of a camera must be 0, for perspective, or from %1 to %2, not %3").arg(number(minParallelHeight), number(maxParallelHeight), number(height));
    if (op.contains("fov") && (given ? height > 0 : object.parallelHeight > 0))
        return given ? QString("give fov or height, not both: a camera with a height has no perspective, and so no field of view") : noAngle(object);
    if (given && height <= 0 && hasFrame)
        return QString("a camera is with or without perspective in all its frames, so no key can have a height of 0: cut to another camera instead, "
                       "with a key on its active channel");
    if (given && height <= 0 && trackFor(object.tracks, Channel::Height))
        return QString("%1 has keys on height, so it has no perspective: take them away first, with {\"op\": \"unkey\", \"object\": %1, \"channel\": \"height\"}")
            .arg(nameOf(object));
    return {};
}

// Why a field of set or add doesn't fit the object, or empty when it does.
QString misfit(const QString &field, const SceneObject &object) {
    static const QSet<QString> meshOnly{"metallic", "roughness", "emission", "transmission", "ior", "shading", "texture", "vary", "restOn", "onFloor", "onSurface", "lean", "modifiers"};
    static const QSet<QString> layers(layerFields().cbegin(), layerFields().cend());
    static const QSet<QString> lightOnly{"strength", "brightness", "shadows"};
    static const QSet<QString> cameraOnly{"fov", "active", "focus", "blur"};
    QString wants;
    if ((field == "scale" || field == "scaleBy") && !object.hasScale())
        wants = "objects with a mesh and bones";
    else if ((meshOnly.contains(field) || layers.contains(field)) && !object.hasMesh())
        wants = "objects with a mesh";
    else if (field == "length" && !object.isBone())
        wants = "bones";
    else if (lightOnly.contains(field) && !object.isLight())
        wants = "lights";
    else if (field == "angle" && object.kind != "spot")
        wants = "spot lights";
    else if ((field == "width" || field == "shape") && object.kind != "area")
        wants = "area lights";
    else if (field == "height" && object.kind != "area" && !object.isCamera())
        wants = "cameras and area lights";
    else if (cameraOnly.contains(field) && !object.isCamera())
        wants = "cameras";
    else if (field == "color" && (object.isCamera() || object.isBone()))
        wants = "objects with a mesh and lights";
    if (wants.isEmpty())
        return {};
    return QString("%1 is %2, and %3 is for %4").arg(nameOf(object), kindOf(object), field, wants);
}

// The object's world-space box, of its mesh as drawn (modifiers applied),
// or nothing for a light, a camera or an empty mesh.
std::optional<Box> worldBox(const SceneObject &object) {
    if (!object.hasMesh())
        return std::nullopt;
    const PolyMesh mesh = evaluatedMesh(object);
    if (mesh.vertices.isEmpty())
        return std::nullopt;
    const QMatrix4x4 transform = objectTransform(object);
    Box box{transform.map(mesh.vertices.first()), transform.map(mesh.vertices.first())};
    for (const QVector3D &vertex : mesh.vertices) {
        const QVector3D point = transform.map(vertex);
        for (int i = 0; i < 3; ++i) {
            box.min[i] = std::min(box.min[i], point[i]);
            box.max[i] = std::max(box.max[i], point[i]);
        }
    }
    return box;
}

void include(std::optional<Box> *all, const std::optional<Box> &one) {
    if (!one)
        return;
    if (!*all) {
        *all = one;
        return;
    }
    for (int i = 0; i < 3; ++i) {
        (*all)->min[i] = std::min((*all)->min[i], one->min[i]);
        (*all)->max[i] = std::max((*all)->max[i], one->max[i]);
    }
}

// The middle of the box round several objects as shown, or of their places
// when none has a mesh.
QVector3D centreOfAll(const Run &run, const QVector<int> &ids) {
    std::optional<Box> all;
    for (int id : ids)
        include(&all, worldBox(run.shownObject(id)));
    if (all)
        return (all->min + all->max) / 2;
    QVector3D sum;
    for (int id : ids)
        sum += run.shownObject(id).position;
    return sum / float(ids.size());
}

// The names a copy's name goes on with: "Leaf" with "Leaf 2" and "Leaf 3",
// "Leaf 5" with "Leaf 6", "Post_007" with "Post_008".
QString numberedOn(const QString &name, int i) {
    if (i <= 1)
        return name;
    static const QRegularExpression numbered("^(.*[\\s_.-])(\\d{1,8})$");
    const QRegularExpressionMatch match = numbered.match(name);
    if (!match.hasMatch())
        return QString("%1 %2").arg(name).arg(i);
    const QString digits = match.captured(2);
    return match.captured(1) + QString::number(digits.toInt() + i - 1).rightJustified(digits.size(), '0');
}

// To a ten-thousandth, which is as fine as anyone types, so a computed
// angle or height reads as a short number in the file.
float tidy(float value) {
    const float rounded = float(std::round(double(value) * 1e4) / 1e4);
    return rounded == 0 ? 0.0f : rounded;
}

QVector3D tidy(const QVector3D &v) { return {tidy(v.x()), tidy(v.y()), tidy(v.z())}; }

// The turn that points -Z from `from` towards `to`, with no roll: a pitch
// about X, then a heading about Y, as QQuaternion::fromEulerAngles() turns.
// Straight up or down every heading faces it, and it is the one given.
QVector3D lookRotation(const QVector3D &from, const QVector3D &to, float heading) {
    const QVector3D d = (to - from).normalized();
    const double pitch = qRadiansToDegrees(std::atan2(double(d.y()), std::hypot(double(d.x()), double(d.z()))));
    const double yaw = std::hypot(double(d.x()), double(d.z())) < 1e-6 ? double(heading)
                                                                       : qRadiansToDegrees(std::atan2(double(-d.x()), double(-d.z())));
    return tidy(QVector3D(float(pitch), float(yaw), 0));
}

QVector3D scaleOf(const QJsonValue &value) {
    if (value.isDouble())
        return QVector3D(1, 1, 1) * float(value.toDouble());
    QVector3D v;
    vec3(value, &v);
    return v;
}

} // namespace

namespace sceneops {

QVector3D centreOf(const SceneObject &object) {
    if (const auto box = worldBox(object))
        return (box->min + box->max) / 2;
    return object.position;
}

QVector3D vec(const QJsonValue &value) {
    QVector3D v;
    vec3(value, &v);
    return v;
}

} // namespace sceneops

namespace {

// Moves an object along Y so that the lowest point of it and of what it
// carries, as far as that is drawn, is at the top of the others, or of the
// floor when there are none.
bool stand(Run &run, int id, const QVector<int> &on, bool atFrame, bool direct, QString *error) {
    Backend &backend = run.backend;
    const auto placed = [&](int which) { return atFrame ? run.shownObject(which) : run.object(which); };
    std::optional<Box> box = worldBox(placed(id));
    if (!box) {
        *error = QString("%1 has an empty mesh, so it has no bottom to rest").arg(nameOf(run.object(id)));
        return false;
    }
    const QSet<int> carried = backend.descendantsOf({id});
    for (int child : carried)
        if (run.shownObject(child).visible)
            include(&box, worldBox(placed(child)));
    float top = 0;
    if (!on.isEmpty()) {
        std::optional<Box> under;
        for (int other : on)
            if (other != id && !carried.contains(other))
                include(&under, worldBox(run.shownObject(other)));
        if (!under) {
            *error = on.size() > 1 ? QString("restOn: nothing in the collection has a top %1 can rest on").arg(nameOf(run.object(id)))
                     : carried.contains(on.first())
                         ? QString("restOn: %1 is carried by %2, so it can't be rested on by it").arg(nameOf(run.object(on.first())), nameOf(run.object(id)))
                         : QString("restOn: %1 has an empty mesh, so it has no top to rest on").arg(nameOf(run.object(on.first())));
            return false;
        }
        top = under->max.y();
    }
    const SceneObject shown = placed(id);
    const QVector3D goal(shown.position.x(), tidy(shown.position.y() + top - box->min.y()), shown.position.z());
    if (direct)
        backend.setRestValue(id, "position", goal);
    else
        backend.setTransform(id, goal, shown.rotation, shown.scale);
    return true;
}

// The fields that set (and add) treat, in the order they are applied.
bool applySet(Run &run, const QVector<int> &ids, const QJsonObject &op, QString *error) {
    Backend &backend = run.backend;
    const bool hasFrame = op.contains("frame");
    const int frame = op.value("frame").toInt();
    const bool rest = op.value("rest").toBool();

    QString group;
    if (op.value("collection").isString() && (group = run.groupToFill(op.value("collection").toString(), "collection", error)).isEmpty())
        return false;
    int parentId = 0;
    if (op.contains("parent") && !op.value("parent").isNull() && (parentId = run.resolve(op.value("parent"), "parent", error)) < 0)
        return false;
    // The objects of a collection that a field names in place of one.
    const auto resolveMany = [&](const QString &field, QVector<int> *all) {
        if (!run.resolveAll({op.value(field)}, field, all, error))
            return false;
        if (all->isEmpty())
            *error = QString("%1: the collection %2 is empty").arg(field, quoted(op.value(field).toObject().value("collection").toString()));
        return !all->isEmpty();
    };
    int lookId = -1;
    QVector3D lookPoint;
    QVector<int> lookIds, focusIds, restOnIds;
    if (isCollectionRef(op.value("lookAt"))) {
        if (!resolveMany("lookAt", &lookIds))
            return false;
    } else if (op.contains("lookAt")) {
        if (!vec3(op.value("lookAt"), &lookPoint) && (lookId = run.resolve(op.value("lookAt"), "lookAt", error)) < 0)
            return false;
    }
    const auto lookTarget = [&] {
        return lookId >= 0 ? centreOf(run.shownObject(lookId)) : !lookIds.isEmpty() ? centreOfAll(run, lookIds) : lookPoint;
    };
    // What focus names, checked now; its distance is taken once the camera
    // has moved, as the operation may move it.
    int focusId = -1;
    QVector3D focusPoint;
    const QJsonValue focus = op.value("focus");
    if (isCollectionRef(focus)) {
        if (!resolveMany("focus", &focusIds))
            return false;
    } else if (op.contains("focus") && !focus.isDouble() && !vec3(focus, &focusPoint)) {
        const QJsonValue target = focus.isObject() ? focus.toObject().value("object") : focus;
        if ((focusId = run.resolve(target, "focus", error)) < 0)
            return false;
        if (ids.contains(focusId)) {
            *error = QString("focus: %1 can't focus on itself").arg(nameOf(run.object(focusId)));
            return false;
        }
    }
    int restOnId = -1;
    if (isCollectionRef(op.value("restOn"))) {
        if (!resolveMany("restOn", &restOnIds))
            return false;
    } else if (op.contains("restOn")) {
        if ((restOnId = run.resolve(op.value("restOn"), "restOn", error)) < 0)
            return false;
        if (!run.object(restOnId).hasMesh()) {
            *error = QString("restOn: %1 is %2, which has no surface to rest on")
                         .arg(nameOf(run.object(restOnId)), kindOf(run.object(restOnId)));
            return false;
        }
        restOnIds = {restOnId};
    }
    const bool onFloor = op.value("onFloor").toBool();
    QVector<int> surfaceIds;
    if (op.contains("onSurface")) {
        if (!resolveMany("onSurface", &surfaceIds))
            return false;
    } else if (op.contains("lean")) {
        *error = "lean goes with onSurface, which says what it is to stand on";
        return false;
    }
    const bool alone = op.value("alone").toBool();
    if (alone && hasFrame) {
        *error = "alone leaves the children of a pose as they are, and a key's children go where it takes them: leave out frame or alone";
        return false;
    }
    if (ids.size() > 1 && op.contains("name")) {
        *error = "name names one object: give it with \"object\"";
        return false;
    }
    if (ids.size() > 1 && op.contains("active")) {
        *error = "only one camera can be active: give it with \"object\"";
        return false;
    }

    // The strength each light's brightness comes to.
    QHash<int, float> brightnessStrength;
    // Everything is checked before anything is changed.
    for (int id : ids) {
        const SceneObject &object = run.object(id);
        for (auto it = op.begin(); it != op.end(); ++it)
            if (const QString why = misfit(it.key(), object); !why.isEmpty()) {
                *error = why;
                return false;
            }
        if (id == lookId || id == restOnId || id == parentId) {
            *error = QString("%1 can't %2 itself")
                         .arg(nameOf(object), id == lookId ? "look at" : id == restOnId ? "rest on" : "be the parent of");
            return false;
        }
        if (const QString why = heightRefused(object, op); !why.isEmpty()) {
            *error = why;
            return false;
        }
        QSet<int> checked;
        for (auto it = op.begin(); it != op.end(); ++it) {
            if (!channelFields().contains(it.key()) || (it.key() == "height" && !object.isCamera()))
                continue;
            const Channel channel = channelFields().value(it.key());
            if (const QString why = setRefused(object, channel); !why.isEmpty()) {
                *error = why;
                return false;
            }
            if (checked.contains(int(channel)))
                continue;
            checked.insert(int(channel));
            const bool keyed = trackFor(object.tracks, channel) != nullptr;
            const QString channelText = channelName(channel);
            if (keyed && !hasFrame && !rest) {
                *error = QString("%1 has keys on %2 (at %3), so say which you mean: add \"frame\": n to set a key "
                                 "there, or \"rest\": true to change the value under the keys")
                             .arg(nameOf(object), channelText,
                                  [&] {
                                      QStringList frames;
                                      for (const Key &key : trackFor(object.tracks, channel)->keys)
                                          frames << QString::number(key.frame);
                                      if (frames.size() > 8)
                                          frames = frames.mid(0, 8) << "...";
                                      return "frames " + frames.join(", ");
                                  }());
                return false;
            }
            if (!keyed && hasFrame) {
                *error = QString("%1 has no keys on %2, so \"frame\" has nothing to set a key in: leave \"frame\" "
                                 "out to set the value, or start keys with {\"op\": \"key\", \"object\": %3, "
                                 "\"channel\": \"%2\", \"frame\": %4}")
                             .arg(nameOf(object), channelText, nameOf(object))
                             .arg(frame);
                return false;
            }
        }
        if (op.contains("brightness")) {
            // The strength that gives the brightness asked for at the point
            // the light is turned to, from where it will stand.
            QVector3D from = object.position;
            if (op.contains("position"))
                from = vec(op.value("position"));
            if (op.contains("move"))
                from += vec(op.value("move"));
            double distance = 0;
            if (object.kind != "sun") {
                if (!op.contains("lookAt")) {
                    *error = QString("brightness on %1 needs lookAt in the same operation: the light it gives "
                                     "depends on how far away what it lights is")
                                 .arg(kindOf(object));
                    return false;
                }
                distance = (lookTarget() - from).length();
            }
            LightPanel panel = object.panel;
            panel.width = float(op.value("width").toDouble(panel.width));
            panel.height = float(op.value("height").toDouble(panel.height));
            if (op.contains("shape"))
                panelShapeFrom(op.value("shape").toString(), &panel.disc);
            const double strength =
                LightLevel::strengthFor(object.kind, op.value("brightness").toDouble(), distance, panel);
            if (strength > maxStrength) {
                *error = QString("brightness %1 at %2 units away needs a strength of %3, more than %4: move the "
                                 "light closer, or ask for less")
                             .arg(op.value("brightness").toDouble())
                             .arg(distance, 0, 'f', 1)
                             .arg(strength, 0, 'f', 0)
                             .arg(maxStrength);
                return false;
            }
            brightnessStrength.insert(id, float(tidy(float(strength))));
        }
        if (op.contains("parent") && parentId > 0 && backend.descendantsOf({id}).contains(parentId)) {
            *error = QString("%1 can't be parented to %2, which is one of its own children: that would make a loop")
                         .arg(nameOf(object), nameOf(run.object(parentId)));
            return false;
        }
    }

    backend.setCurrentFrame(hasFrame ? frame : run.first());
    // A value given with no frame is the stored one, exactly; in a scene
    // with keys the window's setters would take it back through any
    // animated parent's carry at the frame shown, so it goes in directly.
    const bool direct = !hasFrame && (rest || backend.animated());

    // Where each object goes, worked out for all of them before any moves,
    // so a parent and its child in one list each end where asked.
    const bool moves = op.contains("position") || op.contains("move") || op.contains("rotation") || op.contains("rotate")
                    || op.contains("scale") || op.contains("scaleBy") || op.contains("lookAt") || op.contains("restOn")
                    || op.contains("onSurface") || onFloor;
    struct Place {
        int id;
        QVector3D position, rotation, scale;
    };
    QVector<Place> places;
    if (moves) {
        for (int id : ids) {
            const SceneObject &base = hasFrame ? run.shownObject(id) : run.object(id);
            Place place{id, base.position, base.rotation, base.scale};
            if (op.contains("position"))
                place.position = vec(op.value("position"));
            if (op.contains("move"))
                place.position += vec(op.value("move"));
            if (op.contains("rotation"))
                place.rotation = vec(op.value("rotation"));
            if (op.contains("rotate"))
                place.rotation += vec(op.value("rotate"));
            if (op.contains("scale"))
                place.scale = scaleOf(op.value("scale"));
            if (op.contains("scaleBy"))
                place.scale *= scaleOf(op.value("scaleBy"));
            if (op.contains("lookAt")) {
                const QVector3D point = lookTarget();
                if ((point - place.position).length() < 1e-6f) {
                    *error = QString("%1 is at the point it is to look at, so it has no way to face").arg(nameOf(run.object(id)));
                    return false;
                }
                place.rotation = lookRotation(place.position, point, hasFrame ? base.rotation.y() : 0);
            }
            places << place;
        }
        // One object at a time, parents before their children: a parent's
        // move carries its children, and each child then goes where it was
        // asked to, worked out before anything moved, so nothing is carried
        // twice. setTransform() keys typed turns as typed, where a drag of
        // several would key each nearest the track's own.
        auto depth = [&](int id) {
            int levels = 0;
            for (int up = backend.parentOf(id); up > 0 && levels <= run.stored().size(); up = backend.parentOf(up))
                ++levels;
            return levels;
        };
        std::stable_sort(places.begin(), places.end(), [&](const Place &a, const Place &b) { return depth(a.id) < depth(b.id); });
        // Only the channels the operation names are written; the others
        // keep what an earlier parent's move carried them to.
        const bool movesPosition = op.contains("position") || op.contains("move");
        const bool turns = op.contains("rotation") || op.contains("rotate") || op.contains("lookAt");
        const bool scales = op.contains("scale") || op.contains("scaleBy");
        // Left alone, the children are let go of while it moves.
        QList<QPair<int, int>> letGo;
        if (alone)
            for (const SceneObject &object : run.stored())
                if (ids.contains(object.parent) && !ids.contains(object.id))
                    letGo << qMakePair(object.id, object.parent);
        for (const auto &[child, parent] : std::as_const(letGo))
            backend.clearParent({child});
        for (const Place &place : std::as_const(places)) {
            if (direct) {
                if (movesPosition)
                    backend.setRestValue(place.id, "position", place.position);
                if (turns)
                    backend.setRestValue(place.id, "rotation", place.rotation);
                if (scales)
                    backend.setRestValue(place.id, "scale", place.scale);
            } else if (op.contains("lookAt")) {
                // The one turn that is worked out here rather than given, and
                // its keys must not take the long way round to it.
                backend.aim(place.id, movesPosition ? place.position : run.shownObject(place.id).position, place.rotation);
                if (scales)
                    backend.setTransform(place.id, run.shownObject(place.id).position, run.shownObject(place.id).rotation, place.scale);
            } else {
                const SceneObject shown = run.shownObject(place.id);
                backend.setTransform(place.id, movesPosition ? place.position : shown.position,
                                     turns ? place.rotation : shown.rotation, scales ? place.scale : shown.scale);
            }
        }
        // Once all are where they go, each is stood on its lowest point, or on
        // that of what it carries.
        if (op.contains("restOn") || onFloor)
            for (const Place &place : std::as_const(places))
                if (!stand(run, place.id, onFloor ? QVector<int>() : restOnIds, hasFrame, direct, error))
                    return false;
        if (op.contains("onSurface")) {
            QVector<int> standing;
            for (const Place &place : std::as_const(places))
                standing << place.id;
            if (!standOnSurface(run, standing, surfaceIds, isCollectionRef(op.value("onSurface")), op.value("lean").toDouble(), hasFrame, direct, error))
                return false;
        }
        for (const auto &[child, parent] : std::as_const(letGo))
            backend.setParent({child}, parent);
    }

    // The other channels, each object on its own: a key at the frame, the
    // rest value, or the value as the window's setters set it.
    for (int id : ids) {
        auto channel = [&](const QString &field, const QString &name, const QVector3D &restValue,
                           const std::function<void()> &set) {
            if (!op.contains(field))
                return;
            Channel c;
            channelFromName(name, &c);
            if (rest && trackFor(run.object(id).tracks, c))
                backend.setRestValue(id, name, restValue);
            else
                set();
        };
        QColor rgb;
        color(op.value("color"), &rgb);
        channel("color", "color", colorValue(rgb), [&] { backend.setColors({id}, rgb); });
        for (const QString field : {"metallic", "roughness", "emission"}) {
            const double value = op.value(field).toDouble();
            channel(field, field, {float(value), 0, 0}, [&] { backend.setMaterial({id}, field, value); });
        }
        // Glass and the layers have no channel to key.
        for (const QString field : {"transmission", "ior"})
            if (op.contains(field))
                backend.setMaterial({id}, field, op.value(field).toDouble());
        for (const LayerNumber &layer : layerNumbers())
            if (op.contains(layer.name))
                backend.setMaterial({id}, layer.name, op.value(layer.name).toDouble());
        for (const LayerColor &layer : layerColors())
            if (QColor read; color(op.value(layer.name), &read))
                backend.setMaterialColor({id}, layer.name, read);
        const double strength = op.value("strength").toDouble();
        channel("strength", "strength", {float(strength), 0, 0}, [&] { backend.setStrength({id}, strength); });
        const float lit = brightnessStrength.value(id);
        channel("brightness", "strength", {lit, 0, 0}, [&] { backend.setStrength({id}, lit); });
        const double height = op.value("height").toDouble();
        if (run.object(id).isCamera())
            channel("height", "height", {float(height), 0, 0}, [&] { backend.setParallelHeight({id}, height); });
        const double fov = op.value("fov").toDouble();
        channel("fov", "fov", {float(fov), 0, 0}, [&] { backend.setFieldOfView({id}, fov); });
        // Focus before blur, so a blur turned on doesn't pick a focus of
        // its own.
        if (op.contains("focus")) {
            double distance = focus.toDouble();
            if (!focus.isDouble()) {
                const QVector3D point = focusId >= 0 ? centreOfBounds(run.shownObject(focusId))
                                      : !focusIds.isEmpty() ? centreOfAll(run, focusIds) : focusPoint;
                distance = depthAlong(run.shownObject(id), point);
                if (distance < minFocus || distance > maxFocus) {
                    const QString what = focusId >= 0 ? nameOf(run.object(focusId))
                                       : !focusIds.isEmpty() ? QString("the middle of the collection") : QString("the point");
                    *error = distance < minFocus
                                 ? QString("focus: %1 is not in front of %2, so it can't be focused on").arg(what, nameOf(run.object(id)))
                                 : QString("focus: %1 is %2 ahead of %3, past the farthest focus, %4")
                                       .arg(what, number(distance), nameOf(run.object(id)), number(maxFocus));
                    return false;
                }
            }
            channel("focus", "focus", {float(distance), 0, 0}, [&] { backend.setFocus({id}, distance); });
        }
        const double blur = op.value("blur").toDouble();
        channel("blur", "blur", {float(blur), 0, 0}, [&] { backend.setBlur({id}, blur); });
        const bool visible = op.value("visible").toBool();
        channel("visible", "visible", {visible ? 1.0f : 0.0f, 0, 0}, [&] { backend.setVisible(id, visible); });
    }

    // A value equal to what is shown at the frame changes nothing in the
    // setters, but "frame" promises a key there.
    if (hasFrame) {
        for (int id : ids) {
            QSet<int> done;
            for (auto it = op.begin(); it != op.end(); ++it) {
                if (!channelFields().contains(it.key()) || (it.key() == "height" && !run.object(id).isCamera()))
                    continue;
                const Channel c = channelFields().value(it.key());
                const SceneObject object = run.object(id);
                if (done.contains(int(c)) || hasKey(object.tracks, c, frame))
                    continue;
                done.insert(int(c));
                backend.setKeyAt(id, channelName(c), frame, channelValue(ownPose(object, frame), c));
            }
            for (auto it = op.begin(); op.contains("ease") && it != op.end(); ++it) {
                const SceneObject object = run.object(id);
                if (!channelFields().contains(it.key()) || (it.key() == "height" && !object.isCamera()))
                    continue;
                const Channel c = channelFields().value(it.key());
                if (const Track *track = trackFor(object.tracks, c))
                    for (const Key &key : track->keys)
                        if (key.frame == frame)
                            backend.setKeyAt(id, channelName(c), frame, key.value, op.value("ease"));
            }
        }
    }

    // Settings no key holds.
    QList<int> list(ids.cbegin(), ids.cend());
    if (op.contains("shading"))
        backend.setShading(list, op.value("shading").toString());
    // Paths relative to the scene's folder, as the file has them.
    if (op.contains("texture"))
        backend.setTexture(list, newTexture(op.value("texture"), backend.imageFolder()).toVariant());
    if (op.contains("vary"))
        backend.setVary(list, op.value("vary"));
    if (op.contains("length"))
        backend.setBoneLength(list, op.value("length").toDouble());
    if (op.contains("angle"))
        backend.setSpotAngle(list, op.value("angle").toDouble());
    if (op.contains("shape"))
        backend.setPanelDisc(list, op.value("shape").toString() == "disc");
    if (op.contains("width"))
        backend.setPanelWidth(list, op.value("width").toDouble());
    if (op.contains("height"))
        backend.setPanelHeight(list, op.value("height").toDouble());
    if (op.contains("shadows"))
        backend.setCastsShadow(list, op.value("shadows").toBool());
    if (op.contains("name"))
        backend.rename(ids.first(), op.value("name").toString().trimmed());
    // At a frame it was a key, set above.
    if (op.contains("active") && !hasFrame)
        backend.setActiveCamera(ids.first());
    if (op.contains("collection"))
        backend.setCollection(list, group);
    if (op.contains("parent")) {
        if (parentId > 0)
            backend.setParent(list, parentId);
        else
            backend.clearParent(list);
    }
    backend.setCurrentFrame(run.first());
    if (op.contains("position") && !hasFrame)
        for (int id : ids)
            if (*error = setUndone(run.object(id), vec(op.value("position"))); !error->isEmpty())
                return false;
    return true;
}

bool applyAdd(Run &run, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    const QString made = op.value("op").toString();
    const QString kind = makesShape(made) ? importedKind : op.value("kind").toString();
    int id = -1;
    if (makesShape(made)) {
        QString note;
        const std::optional<PolyMesh> mesh = made == "curve" ? curveFrom(op, error) : made == "text" ? textFrom(op, error) : made == "blend" ? blendFrom(op, error, &note) : shapeFrom(op, error, &note);
        if (!mesh)
            return false;
        if (!note.isEmpty())
            outcome->extra.insert(made == "blend" ? "chosen" : "closed", note);
        id = backend.addMesh(*mesh);
        // Named after what made it until it is given a name.
        backend.rename(id, made.left(1).toUpper() + made.mid(1));
    } else if (kind == importedKind) {
        PolyMesh mesh;
        parseMesh(op.value("mesh"), &mesh, error);
        id = backend.addMesh(mesh);
    } else {
        id = backend.add(kind);
    }
    if (id < 0) {
        *error = QString("%1 couldn't be added").arg(withArticle(kind));
        return false;
    }
    outcome->ids << id;
    // Its own fields, then the modifiers (an array's default step is the
    // object's width as scaled), then resting it on something, which takes
    // the shape the modifiers make.
    QJsonObject fields = op, resting;
    for (const char *field : {"op", "kind", "mesh", "modifiers"})
        fields.remove(field);
    if (makesShape(made))
        for (const char *field : {"profile", "segments", "degrees", "thickness", "outline", "holes", "depth", "path", "radius", "closed", "twist", "scales", "points", "sides", "steps", "parts", "soft", "detail"})
            fields.remove(field);
    if (made == "text")
        for (const QString &field : textFields())
            fields.remove(field);
    if (isBoneKind(kind))
        placeBone(&fields);
    for (const char *field : {"restOn", "onFloor", "onSurface", "lean"})
        if (fields.contains(field))
            resting.insert(field, fields.take(field));
    if (!fields.isEmpty() && !applySet(run, {id}, fields, error))
        return false;
    const QJsonArray modifiers = op.value("modifiers").toArray();
    if (!modifiers.isEmpty() && !run.object(id).hasMesh()) {
        *error = misfit("modifiers", run.object(id));
        return false;
    }
    for (const QJsonValue &modifier : modifiers)
        if (addModifier(run, id, modifier.toObject(), error) < 0)
            return false;
    reportTroubles(run, {id}, outcome);
    if (op.contains("texture"))
        reportMissingImages(run, {id}, outcome);
    return resting.isEmpty() || applySet(run, {id}, resting, error);
}

bool applyDuplicate(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    const int count = op.contains("count") ? op.value("count").toInt() : 1;
    const QVector3D offset = op.contains("offset") ? vec(op.value("offset")) : QVector3D();
    if (ids.size() > 1 && op.contains("name")) {
        *error = "name names one copy: duplicate one object at a time to name its copies";
        return false;
    }
    // Backend::duplicate() nudges a copy aside so it shows in the window;
    // here it goes exactly where the offset says, its keys with it.
    const QVector3D nudge(0.5f, 0, 0.5f);
    QVector<QHash<QString, QString>> copies(count); // Of each round, by their originals.
    QSet<QString> taken;
    for (const SceneObject &object : run.stored())
        taken.insert(object.name);
    for (int id : ids) {
        int next = 2;
        for (int i = 1; i <= count; ++i) {
            const int copy = op.value("linked").toBool() ? backend.duplicateLinked(id) : backend.duplicate(id);
            if (copy < 0) {
                *error = QString("%1 couldn't be copied").arg(nameOf(run.object(id)));
                return false;
            }
            const QVector3D shift = offset * float(i) - nudge;
            const SceneObject object = run.object(copy);
            backend.setRestValue(copy, "position", object.position + shift);
            if (const Track *track = trackFor(object.tracks, Channel::Position))
                for (const Key &key : track->keys)
                    backend.setKeyAt(copy, "position", key.frame, key.value + shift, easeToJson(key.ease));
            if (object.ground.isSet())
                backend.editRigs({copy}, [&](SceneObject &one) {
                    one.ground.move(shift);
                    return true;
                });
            if (op.contains("name")) {
                const QString name = op.value("name").toString().trimmed();
                backend.rename(copy, numberedOn(name, i));
            } else if (const QString name = run.object(id).name; numberedOn(name, 2) != name + " 2") {
                // A copy of "Leaf 2" is "Leaf 3", or the next that is free.
                while (taken.contains(numberedOn(name, next)))
                    ++next;
                taken.insert(numberedOn(name, next));
                backend.rename(copy, numberedOn(name, next));
            }
            outcome->ids << copy;
            copies[i - 1].insert(run.object(id).key, run.object(copy).key);
        }
    }
    // A copy is cut by the copy of what cuts its original, where that was
    // copied too.
    for (int copy : std::as_const(outcome->ids)) {
        const SceneObject object = run.object(copy);
        if (object.parent > 0 || object.rig.follow.isSet() || object.rig.reach.isSet() || object.rig.aim.isSet() || object.rig.reads())
            for (const QHash<QString, QString> &made : std::as_const(copies)) {
                if (std::find(made.cbegin(), made.cend(), object.key) == made.cend())
                    continue;
                if (const QString key = object.parent > 0 ? made.value(run.object(object.parent).key) : QString(); !key.isEmpty())
                    backend.setParent({copy}, backend.withKey(key));
                backend.editRigs({copy}, [&](SceneObject &one) {
                    exchangePaths(&one.rig, made);
                    return true;
                });
            }
        // It was put on the ground with the copies of what its original was with.
        if (object.ground.isSet())
            for (const QHash<QString, QString> &made : std::as_const(copies))
                if (const QString from = made.key(object.key); !from.isEmpty())
                    backend.editRigs({copy}, [&](SceneObject &one) {
                        one.ground.goWith(run.object(backend.withKey(from)).ground.with, made);
                        return true;
                    });
        // What it gives off hits, and is made of, the copies too.
        if (!object.particles.isEmpty())
            for (const QHash<QString, QString> &made : std::as_const(copies))
                if (std::find(made.cbegin(), made.cend(), object.key) != made.cend())
                    backend.editRigs({copy}, [&](SceneObject &one) {
                        exchangeParticles(&one.particles, made);
                        return true;
                    });
        const QVector<Modifier> modifiers = object.modifiers;
        // Most are made with no other object, and looking for thousands of copies among
        // as many rounds takes minutes.
        if (std::none_of(modifiers.cbegin(), modifiers.cend(), [](const Modifier &one) { return !one.uses().isEmpty(); }))
            continue;
        for (const QHash<QString, QString> &made : std::as_const(copies)) {
            if (std::find(made.cbegin(), made.cend(), run.object(copy).key) == made.cend())
                continue;
            for (int i = 0; i < modifiers.size(); ++i)
                if (const QString key = made.value(modifiers[i].with); modifiers[i].type == Modifier::Boolean && !key.isEmpty())
                    backend.setBooleanWith(copy, i, backend.withKey(key));
            for (int i = 0; i < modifiers.size(); ++i)
                for (auto it = modifiers[i].objects.cbegin(); it != modifiers[i].objects.cend(); ++it)
                    if (const QString key = made.value(it.value()); !key.isEmpty())
                        backend.setRecipeObject(copy, i, it.key(), backend.withKey(key));
            // A character copied with its bones follows the new ones.
            for (Modifier modifier : modifiers)
                if (modifier.type == Modifier::Skin) {
                    const QVector<SkinBone> had = modifier.bones;
                    modifier.exchange(made);
                    if (!(modifier.bones == had))
                        backend.setSkin(copy, nullptr, modifier.bones, modifier.method);
                }
        }
    }
    return true;
}

// Tells which of the objects were curves, text or blends before an operation and
// are plain meshes after it, as they can't be bent or reworded any more.
class CurveWatch {
public:
    CurveWatch(const Run &run, const QVector<int> &ids, Outcome *outcome) : m_run(run), m_outcome(outcome) {
        for (int id : ids)
            if (run.object(id).mesh.curve)
                m_curves << id;
            else if (run.object(id).mesh.text)
                m_texts << id;
            else if (run.object(id).mesh.blend)
                m_blends << id;
    }
    ~CurveWatch() {
        QJsonArray plain;
        for (int id : std::as_const(m_curves))
            if (m_run.rowOf(id) >= 0 && !m_run.object(id).mesh.curve)
                plain << m_run.object(id).name;
        if (!plain.isEmpty())
            m_outcome->extra.insert("noLongerCurve", plain);
        plain = {};
        for (int id : std::as_const(m_texts))
            if (m_run.rowOf(id) >= 0 && !m_run.object(id).mesh.text)
                plain << m_run.object(id).name;
        if (!plain.isEmpty())
            m_outcome->extra.insert("noLongerText", plain);
        plain = {};
        for (int id : std::as_const(m_blends))
            if (m_run.rowOf(id) >= 0 && !m_run.object(id).mesh.blend)
                plain << m_run.object(id).name;
        if (!plain.isEmpty())
            m_outcome->extra.insert("noLongerBlend", plain);
    }
    CurveWatch(const CurveWatch &) = delete;
    CurveWatch &operator=(const CurveWatch &) = delete;

private:
    const Run &m_run;
    Outcome *m_outcome;
    QVector<int> m_curves, m_texts, m_blends;
};

bool applyOne(Run &run, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    const QString name = op.value("op").toString();
    // A blend that names an object changes that one.
    if (name == "add" || (makesShape(name) && !(name == "blend" && (op.contains("object") || op.contains("objects")))))
        return applyAdd(run, op, outcome, error);
    if (name == "import") {
        const int parent = op.contains("parent") ? run.resolve(op.value("parent"), "parent", error) : -1;
        if (op.contains("parent") && parent < 0)
            return false;
        QString group;
        if (op.contains("collection") && (group = run.groupToFill(op.value("collection").toString(), "collection", error)).isEmpty())
            return false;
        QStringList leftOut;
        if (!importInto(backend, op, &outcome->ids, &leftOut, error))
            return false;
        if (parent >= 0) {
            // Those the file has under another of its own stay there.
            QList<int> tops;
            for (int id : std::as_const(outcome->ids))
                if (backend.parentOf(id) < 0)
                    tops << id;
            backend.setParent(tops, parent);
        }
        if (!group.isEmpty())
            backend.setCollection(QList<int>(outcome->ids.cbegin(), outcome->ids.cend()), group);
        if (!leftOut.isEmpty())
            outcome->extra.insert("leftOut", QJsonArray::fromStringList(leftOut));
        return true;
    }
    if (name == "skeleton")
        return applySkeleton(run, op, outcome, error);
    if (name == "particles")
        return applyParticles(run, op, outcome, error);
    if (name == "hair")
        return applyHair(run, op, outcome, error);
    if (name == "skin") {
        QVector<int> ids;
        if (!run.targets(op, &ids, error))
            return false;
        const CurveWatch watch(run, ids, outcome);
        return applySkin(run, op, outcome, error);
    }
    if (name == "pose")
        return applyPose(run, op, outcome, error);
    if (name == "scene")
        return applyScene(run, op, outcome, error);
    if (name == "recipe")
        return applyRecipeOp(run, op, outcome, error);
    if (name == "rule")
        return applyRule(run, op, outcome, error);
    if (name == "collection")
        return applyCollection(run, op, outcome, error);
    if (name == "retime")
        return applyRetime(run, op, outcome, error);
    QVector<int> ids;
    if (!run.targets(op, &ids, error))
        return false;
    if (ids.size() > 1 && name == "boolean") {
        *error = "object: a boolean cuts one object at a time, and this names several";
        return false;
    }
    if (name == "set") {
        outcome->ids = ids;
        // Of a collection with nothing in it.
        if (!ids.isEmpty() && !applySet(run, ids, op, error))
            return false;
        if (op.contains("parent"))
            reportLostAims(run, outcome);
        if (op.contains("texture"))
            reportMissingImages(run, ids, outcome);
        return true;
    }
    const CurveWatch watch(run, ids, outcome);
    if (name == "sculpt" || name == "remesh" || name == "simplify")
        return applySculpting(run, ids, op, outcome, error);
    if (name == "bevel" || name == "editCurve" || name == "editText" || name == "blend" || name == "inset" || name == "extrudeFaces" || name == "divide" || name == "boolean" || name == "attribute" || name == "sharpen" || name == "unwrap" || name == "paint") {
        for (int id : std::as_const(ids))
            if (!run.object(id).hasMesh()) {
                *error = QString("%1 is %2, which has no shape to change").arg(nameOf(run.object(id)), kindOf(run.object(id)));
                return false;
            }
        // Faces chosen by place are looked up on each object as it stands,
        // before any of them is changed. Of several some may have none there.
        QHash<int, QJsonObject> own;
        QJsonArray notes;
        const auto opFor = [&](int id) { return own.value(id, op); };
        if (op.value("faces").isObject() || op.value("edges").isObject()) {
            QVector<int> some;
            QSet<QString> seen;
            for (int id : std::as_const(ids)) {
                // The first with a mesh speaks for all that share it.
                if (name != "paint" && seen.contains(run.object(id).meshId)) {
                    some << id;
                    continue;
                }
                QJsonObject found = op;
                QString note;
                bool none = false;
                if (!withPlaceFound(run, id, &found, &note, &none, error)) {
                    if (!none)
                        return false;
                    notes << nameOf(run.object(id)) + ": none of its faces is there, so it stays as it was";
                    continue;
                }
                own.insert(id, found);
                seen.insert(run.object(id).meshId);
                some << id;
                notes << note;
            }
            if (some.isEmpty())
                return false;
            ids = some;
        }
        outcome->ids = ids;
        const auto tell = qScopeGuard([&] {
            if (!notes.isEmpty())
                outcome->extra.insert("notes", notes);
        });
        // Objects that share a mesh are changed together by the first of them.
        // Each on its own: they may share a mesh and not their materials.
        if (name == "paint") {
            QJsonArray parted;
            for (int id : std::as_const(ids)) {
                const QString mesh = run.object(id).meshId;
                if (!paintObject(backend, run.object(id), opFor(id), error))
                    return false;
                if (run.object(id).meshId != mesh)
                    parted << run.object(id).name;
            }
            if (!parted.isEmpty())
                outcome->extra.insert("noLongerShares", parted);
            return true;
        }
        QHash<QString, QJsonObject> done;
        if (name == "unwrap") {
            QJsonArray reports;
            for (int id : std::as_const(ids)) {
                const SceneObject object = run.object(id);
                if (!done.contains(object.meshId)) {
                    QJsonObject report;
                    if (!unwrapObject(backend, object, op, &report, error))
                        return false;
                    done.insert(object.meshId, report);
                }
                reports << done.value(object.meshId);
            }
            outcome->extra.insert("unwrapped", reports);
            return true;
        }
        if (name == "sharpen") {
            QJsonArray counts, troubles;
            QHash<QString, int> marked;
            for (int id : std::as_const(ids)) {
                const SceneObject object = run.object(id);
                if (!marked.contains(object.meshId)) {
                    int count = 0;
                    if (!sharpenObject(backend, object, opFor(id), &count, error))
                        return false;
                    marked.insert(object.meshId, count);
                }
                counts << marked.value(object.meshId);
                if (object.material.shading == Shading::Flat && !op.contains("clear"))
                    troubles << nameOf(object) + " is shaded flat, where every edge is sharp already: set its shading to smooth to have only the marked ones so";
            }
            outcome->extra.insert("sharpEdges", counts);
            if (!troubles.isEmpty())
                outcome->extra.insert("trouble", troubles);
            return true;
        }
        if (name == "divide") {
            for (int id : std::as_const(ids)) {
                const SceneObject object = run.object(id);
                if (!std::exchange(done[object.meshId], QJsonObject{{"done", true}}).isEmpty())
                    continue;
                QString note;
                if (!divideObject(backend, object, opFor(id), &note, error))
                    return false;
                notes << note;
            }
            return true;
        }
        if (name != "boolean") {
            const bool wears = (name == "inset" || name == "extrudeFaces") && op.contains("material");
            if (wears) {
                // By their numbers, as what is round them may face that way too.
                QHash<QString, QJsonObject> ofMesh;
                for (int id : std::as_const(ids)) {
                    const QString mesh = run.object(id).meshId;
                    if (!ofMesh.contains(mesh)) {
                        QJsonObject numbered = opFor(id);
                        if (!numberFaces(run.object(id), &numbered, error))
                            return false;
                        ofMesh.insert(mesh, numbered);
                    }
                    own.insert(id, ofMesh.value(mesh));
                }
            }
            for (int id : std::as_const(ids)) {
                const SceneObject object = run.object(id);
                if (std::exchange(done[object.meshId], QJsonObject{{"done", true}}).isEmpty()
                    && !(name == "attribute" ? changeAttribute : name == "editCurve" ? changeCurve : name == "editText" ? changeText : name == "blend" ? changeBlend : changeShape)(backend, object, opFor(id), error))
                    return false;
            }
            if (wears) {
                const QString material = op.value("material").toString();
                QJsonArray parted;
                for (int id : std::as_const(ids)) {
                    const SceneObject before = run.object(id);
                    const QVector<MaterialPart> had = shownParts(before);
                    if (!material.isEmpty() && std::none_of(had.cbegin(), had.cend(), [&](const MaterialPart &part) { return part.name == material; }))
                        notes << QString("%1: %2 is a new material and starts plain: give it its color and the rest with paint").arg(nameOf(before), quoted(material));
                    if (!paintObject(backend, before, {{"material", op.value("material")}, {"faces", opFor(id).value("faces")}}, error))
                        return false;
                    if (run.object(id).meshId != before.meshId)
                        parted << before.name;
                }
                if (!parted.isEmpty())
                    outcome->extra.insert("noLongerShares", parted);
            }
            if (name == "editText" || (name == "blend" && !RoughBlends::keepSkin()))
                reportTroubles(run, ids, outcome);
            return true;
        }
        QVector<int> others;
        if (!run.resolveAll(op.value("with").toArray(), "with", &others, error))
            return false;
        QVector<SceneObject> solids;
        for (int other : std::as_const(others)) {
            if (ids.contains(other) || !run.object(other).hasMesh()) {
                *error = QString("with: %1 is %2").arg(nameOf(run.object(other)), ids.contains(other) ? QString("the object itself") : kindOf(run.object(other)) + ", which has no shape");
                return false;
            }
            solids << run.object(other);
        }
        const int object = ids.first();
        if (op.value("live").toBool()) {
            for (int other : std::as_const(others)) {
                if (!canCutBy(run, object, other, error))
                    return false;
                QJsonObject fields{{"type", "boolean"}, {"with", '#' + run.object(other).key},
                                         {"how", op.value("how").toString("difference")}, {"keep", op.value("keep").toBool()}};
                if (op.contains("wears"))
                    fields.insert("wears", op.value("wears"));
                if (addModifier(run, object, fields, error) < 0)
                    return false;
                backend.hangOn(other, object);
            }
            reportTroubles(run, ids, outcome);
            return true;
        }
        const QString how = op.value("how").toString("difference");
        BooleanKind kind = BooleanKind::Difference;
        booleanFromName(how, &kind);
        if (!modifiersCanStay(run.object(object), kind)) {
            // It is cut as it is seen, so what its modifiers make is baked.
            const QVector<Modifier> modifiers = run.object(object).modifiers;
            const int last = lastToBake(run.object(object));
            if (!applyModifierOp(run, {object}, {{"index", last}, {"apply", true}}, outcome, error))
                return false;
            outcome->extra.remove("modifiers");
            QJsonArray baked;
            for (int i = 0; i <= last; ++i)
                if (modifiers[i].enabled)
                    baked << modifierTypeName(modifiers[i].type);
            outcome->extra.insert("modifiersApplied", baked);
        }
        const QString mesh = run.object(object).meshId;
        const int shared = backend.meshUsers(object);
        if (!combineObjects(backend, SceneObject(run.object(object)), solids, how, op.value("wears").toString(), error))
            return false;
        if (shared > 1 && run.object(object).meshId != mesh)
            outcome->extra.insert("noLongerShares", QJsonArray{run.object(object).name});
        if (!op.value("keep").toBool())
            for (int other : std::as_const(others))
                backend.remove(other);
        return true;
    }
    if (name == "remove") {
        for (int id : ids)
            outcome->removed << QJsonObject{{"index", run.rowOf(id)}, {"name", run.object(id).name}};
        for (int id : ids)
            backend.remove(id);
        return true;
    }
    if (name == "link" || name == "unlink") {
        const QString share = op.value("share").toString("both");
        const int to = name == "link" ? run.resolve(op.value("to"), "to", error) : -1;
        if (name == "link" && to < 0)
            return false;
        for (int id : QVector<int>(ids) + (to > 0 ? QVector<int>{to} : QVector<int>()))
            if (!run.object(id).hasMesh()) {
                *error = QString("%1 is %2, which has no mesh or material to share").arg(nameOf(run.object(id)), kindOf(run.object(id)));
                return false;
            }
        const QList<int> list(ids.cbegin(), ids.cend());
        if (to > 0)
            backend.link(list, to, share != "material", share != "mesh");
        else
            backend.unlink(list, share != "material", share != "mesh");
        outcome->ids = ids;
        return true;
    }
    if (name == "duplicate")
        return applyDuplicate(run, ids, op, outcome, error);
    if (name == "parent") {
        const int parent = run.resolve(op.value("parent"), "parent", error);
        if (parent < 0)
            return false;
        for (int id : ids) {
            if (id == parent || backend.descendantsOf({id}).contains(parent)) {
                *error = id == parent ? QString("%1 can't be its own parent").arg(nameOf(run.object(id)))
                                      : QString("%1 can't be parented to %2, which is one of its own children: that would make a loop")
                                            .arg(nameOf(run.object(id)), nameOf(run.object(parent)));
                return false;
            }
        }
        backend.setParent(QList<int>(ids.cbegin(), ids.cend()), parent);
        outcome->ids = ids;
        reportLostAims(run, outcome);
        return true;
    }
    if (name == "unparent") {
        backend.clearParent(QList<int>(ids.cbegin(), ids.cend()));
        outcome->ids = ids;
        return true;
    }
    if (name == "modifier")
        return applyModifierOp(run, ids, op, outcome, error);
    if (name == "number" || name == "drive")
        return applyFormulas(run, ids, op, outcome, error);
    if (name == "shape")
        return applyShapeOp(run, ids, op, outcome, error);
    if (name == "reach")
        return applyReachOp(run, ids, op, outcome, error);
    if (name == "aim")
        return applyAimOp(run, ids, op, outcome, error);
    if (name == "follow")
        return applyFollow(run, ids, op, outcome, error);
    if (name == "key")
        return applyKey(run, ids, op, outcome, error);
    if (name == "unkey")
        return applyUnkey(run, ids, op, outcome, error);
    if (name == "walk")
        return applyWalk(run, ids, op, outcome, error);
    if (name == "ground")
        return applyGround(run, ids, op, outcome, error);
    if (name == "simulate")
        return applySimulate(run, ids, op, outcome, error);
    if (name == "drape")
        return applyDrape(run, ids, op, outcome, error);
    if (name == "cloth")
        return applyCloth(run, ids, op, outcome, error);
    if (name == "clearAnimation")
        return applyClear(run, ids, op, outcome, error);
    *error = "there is no operation " + quoted(name);
    return false;
}

// How many objects the operation changed beyond those it names, for sharing
// their mesh or their material.
int alsoChanged(const Run &run, const QJsonObject &op, const QVector<int> &ids) {
    static const QStringList shapes{"bevel", "inset", "extrudeFaces", "divide", "boolean", "attribute", "sharpen", "unwrap", "sculpt", "shape", "remesh", "simplify", "drape", "cloth"};
    static const QStringList looks = QStringList{"color", "metallic", "roughness", "emission", "transmission", "ior", "shading", "texture", "vary"} + layerFields();
    const QString name = op.value("op").toString();
    const bool mesh = shapes.contains(name);
    // A key is the object's own, whatever material it has.
    const bool material = (name == "set" && !op.contains("frame")
                           && std::any_of(looks.begin(), looks.end(), [&](const QString &field) { return op.contains(field); }))
                       || (name == "paint" && !op.value("material").isNull());
    if (!mesh && !material)
        return 0;
    QSet<QString> seen;
    int users = 0, named = 0;
    for (int id : ids) {
        if (run.rowOf(id) < 0 || !run.object(id).hasMesh())
            continue;
        const QString &shared = mesh ? run.object(id).meshId : run.object(id).materialId;
        ++named;
        if (seen.contains(shared))
            continue;
        seen.insert(shared);
        users += mesh ? run.backend.meshUsers(id) : run.backend.materialUsers(id);
    }
    return users - named;
}

QString opLabel(int index, const QJsonValue &op) {
    const QString name = op.toObject().value("op").toString();
    return name.isEmpty() || !specFor(name) ? QString("Operation %1").arg(index) : QString("Operation %1 (%2)").arg(index).arg(name);
}

QString sentence(const QString &text) {
    if (text.isEmpty())
        return text;
    // Not capitalised: it follows "Operation n (op): ", and it often
    // begins with a field's name, which is spelled as it is typed.
    QString result = text;
    if (!result.endsWith('.') && !result.endsWith('?'))
        result += '.';
    return result;
}

} // namespace

QStringList cutShort(const QVector<SceneObject> &objects) {
    QStringList sentences;
    for (const SceneObject &object : objects) {
        bool cut = false;
        if (isLeftOut(object))
            sentences << noRoomText(object, object.name);
        else if (!object.modifiers.isEmpty())
            evaluatedMesh(object, &cut);
        if (cut)
            sentences << QString("%1's modifiers stop short: they would make more than %2 faces. Use fewer levels or copies, or a lighter mesh.")
                             .arg(object.name)
                             .arg(maxEvaluatedFaces);
    }
    return sentences;
}

namespace {
bool changesPart(const QJsonObject &op) { return op.value("op").toString() == "blend" && op.contains("object") && op.contains("part"); }
} // namespace

namespace {
// Whether an operation may have what formulas read go by them in turn, or take away
// what they read.
bool changesReading(const QJsonObject &op) {
    static const QSet<QString> all{"number", "drive", "aim", "reach", "follow", "parent", "unparent", "duplicate", "remove", "boolean", "skeleton"};
    // A plain number goes by nothing. One that is a formula may, and one taken away
    // may leave its name to an object above.
    if (const QString name = op.value("op").toString(); (name == "number" || name == "drive") && !op.contains("reads")) {
        const QJsonObject given = op.value(name + "s").toObject();
        return std::any_of(given.begin(), given.end(), [](const QJsonValue &one) { return !one.isDouble(); });
    }
    return all.contains(op.value("op").toString()) || op.contains("parent") || op.value("modifiers").isArray();
}
bool removesObjects(const QJsonObject &op) { return op.value("op").toString() == "remove" || op.value("op").toString() == "boolean"; }
} // namespace

bool applyOps(Backend &backend, const QJsonArray &ops, QJsonArray *results, QString *error, int *failedAt, OpsWork *work) {
    *failedAt = -1;
    // The whole batch's shape first, so a typo in the last operation is
    // found before the first is applied.
    QVector<QJsonObject> checked;
    for (qsizetype i = 0; i < ops.size(); ++i) {
        if (!ops[i].isObject()) {
            *failedAt = int(i);
            *error = QString("Operation %1 is %2, but an operation is an object like {\"op\": \"add\", \"kind\": \"cube\"}.")
                         .arg(i)
                         .arg(shown(ops[i]));
            return false;
        }
        QJsonObject op = ops[i].toObject();
        QString why;
        if (!checkShape(&op, &why)) {
            *failedAt = int(i);
            *error = opLabel(int(i), ops[i]) + ": " + sentence(why);
            return false;
        }
        checked << op;
    }

    Run run{backend, work};
    backend.setCurrentFrame(backend.firstFrame());
    backend.beginBatch();
    const auto done = qScopeGuard([&] { backend.endBatch(); });
    QVector<Outcome> outcomes;
    QHash<int, QString> lastName;
    std::optional<QString> round; // Who already read whom in a circle, once asked.
    const auto anyReads = [&run] {
        return std::any_of(run.stored().cbegin(), run.stored().cend(), [](const SceneObject &object) { return object.rig.reads(); });
    };
    for (qsizetype i = 0; i < checked.size(); ++i) {
        Outcome outcome;
        QString why;
        // Few operations can't take shapes along; one that would leave a mesh
        // without them says so, as work is easily lost and not missed for long.
        QHash<int, QVector<ShapeKey>> shapes;
        if (const QString name = checked[i].value("op").toString(); name != "shape" && name != "link")
            for (const SceneObject &object : run.stored())
                if (!object.mesh.shapes.isEmpty())
                    shapes.insert(object.id, object.mesh.shapes);
        // What a cloth did before goes when it falls anew.
        const bool falls = checked[i].value("op").toString() == "cloth" || checked[i].value("op").toString() == "drape";
        const auto keptShapes = [&] {
            for (auto it = shapes.cbegin(); it != shapes.cend(); ++it)
                if (run.rowOf(it.key()) >= 0)
                    for (const ShapeKey &shape : *it)
                        if (const SceneObject &object = run.object(it.key()); !shapeNamed(object.mesh, shape.name) && !(falls && isFrameShape(shape.name))) {
                            why = QString("%1 has a shape \"%2\", which this can't take along: remove its shapes first with the shape operation, or do this before making them")
                                      .arg(nameOf(object), shape.name);
                            run.because("shapes", {object.name});
                            return false;
                        }
            return true;
        };
        // Of many parts of one blend changed one after another only the last
        // makes its skin, which else would take most of the time.
        std::optional<RoughBlends> later;
        if (i + 1 < checked.size() && changesPart(checked[i]) && changesPart(checked[i + 1]) && checked[i].value("object") == checked[i + 1].value("object"))
            later.emplace(0);
        const bool rereads = changesReading(checked[i]), read = rereads && anyReads();
        if (read && !round)
            round = readCircle(run.stored());
        const QVector<SceneObject> had = read && removesObjects(checked[i]) ? run.stored() : QVector<SceneObject>();
        // Whichever operation closes it, a circle is refused as it is made. One that a
        // file came with can be worked on until it is gone.
        const auto noCircle = [&] {
            if (!rereads || !anyReads())
                return true;
            const QString now = readCircle(run.stored());
            if (!now.isEmpty() && now != round.value_or(QString())) {
                why = now;
                return false;
            }
            round = now;
            return true;
        };
        const bool applied = applyOne(run, checked[i], &outcome, &why);
        later.reset();
        if (!applied || !keptShapes() || !noCircle()) {
            *failedAt = int(i);
            *error = opLabel(int(i), ops[i]) + ": " + sentence(why);
            return false;
        }
        if (!run.said.isEmpty()) {
            QJsonArray said = outcome.extra.value("said").toArray();
            for (const QString &one : std::exchange(run.said, {}))
                said << one;
            outcome.extra.insert("said", said);
        }
        if (const int others = alsoChanged(run, checked[i], outcome.ids); others > 0)
            outcome.extra.insert("alsoChanged", others);
        if (const QStringList kept = keptReads(had, run.stored()); !kept.isEmpty())
            outcome.extra.insert("keptNumbers", QJsonArray::fromStringList(kept));
        for (int id : std::as_const(outcome.ids))
            if (run.rowOf(id) >= 0)
                lastName.insert(id, run.object(id).name);
        outcomes << outcome;
    }

    // The objects by their places once the whole batch is done.
    *results = {};
    for (qsizetype i = 0; i < outcomes.size(); ++i) {
        const Outcome &outcome = outcomes[i];
        QJsonArray objects = outcome.removed;
        for (int id : outcome.ids) {
            const int row = run.rowOf(id);
            objects << QJsonObject{{"index", row >= 0 ? QJsonValue(row) : QJsonValue()},
                                   {"name", row >= 0 ? run.object(id).name : lastName.value(id)},
                                   {"id", row >= 0 ? QJsonValue(run.object(id).key) : QJsonValue()}};
        }
        QJsonObject result{{"op", checked[i].value("op")}, {"objects", objects}};
        if (!outcome.removed.isEmpty())
            result.insert("removed", true);
        for (auto it = outcome.extra.begin(); it != outcome.extra.end(); ++it)
            result.insert(it.key(), it.value());
        *results << result;
    }
    return true;
}
