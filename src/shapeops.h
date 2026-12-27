#pragma once

#include <QJsonObject>
#include <optional>

#include "backend.h"

// The modelling operations of `omablend edit` that make or change a shape:
// lathe, extrude, sweep and import make objects, and bevel, inset,
// extrudeFaces and boolean change them. sceneops.cpp declares their fields
// beside every other operation's and checks them; here they are done.

// The mesh a lathe, extrude or sweep operation describes, or nothing, with
// why in *error. *note gets what was done that the operation didn't say, if
// anything.
std::optional<PolyMesh> shapeFrom(const QJsonObject &op, QString *error, QString *note);
// A bevel, inset or extrudeFaces operation on one object.
bool changeShape(Backend &backend, const SceneObject &object, const QJsonObject &op, QString *error);
// A divide operation on one object; note gets how many faces it made of how many.
bool divideObject(Backend &backend, const SceneObject &object, const QJsonObject &op, QString *note, QString *error);
// The operation with its faces, the top when it names none, as their numbers, by
// which they are still known once it has changed the shape round them.
bool numberFaces(const SceneObject &object, QJsonObject *op, QString *error);
// An attribute operation on one object: sets a named value on some or all of
// its points, edges, faces or corners, or removes it.
bool changeAttribute(Backend &backend, const SceneObject &object, const QJsonObject &op, QString *error);
// A sharpen operation on one object: marks edges as sharp or unmarks them; count
// gets how many are marked then.
bool sharpenObject(Backend &backend, const SceneObject &object, const QJsonObject &op, int *count, QString *error);
// A paint operation on one object: one of its materials made, changed, worn by
// some faces, renamed or removed.
bool paintObject(Backend &backend, const SceneObject &object, const QJsonObject &op, QString *error);
// An unwrap operation on one object; report gets how it came out.
bool unwrapObject(Backend &backend, const SceneObject &object, const QJsonObject &op, QJsonObject *report, QString *error);
// Joins objects into the first, or cuts it by them.
bool combineObjects(Backend &backend, const SceneObject &object, const QVector<SceneObject> &others, const QString &how, const QString &wears,
                    QString *error);
// The ids of the objects a file added.
bool importInto(Backend &backend, const QJsonObject &op, QVector<int> *ids, QStringList *leftOut, QString *error);

// The shapes of the fields only these take: why is what would be accepted.
bool isPoints2(const QJsonValue &value, int atLeast);
bool isPoints3(const QJsonValue &value, int atLeast);
