#pragma once

#include <QJsonObject>
#include <optional>

#include "backend.h"

// The `blend` operation of `omablend edit` (see blend.h): it makes an object of
// parts that flow into one another, or, given an object that is one, changes
// one of its parts, adds one, takes one away, or changes all of it.

// The fields a part has, as the operation takes them for the one it names.
const QStringList &blendPartFields();
// What is wrong with which fields are given together, or empty.
QString blendProblem(const QJsonObject &op);
// The mesh a blend operation describes, or nothing, with why in *error. *note
// gets the softness and the detail it chose itself, if it did.
std::optional<PolyMesh> blendFrom(const QJsonObject &op, QString *error, QString *note);
// Changes an object's blend.
bool changeBlend(Backend &backend, const SceneObject &object, const QJsonObject &op, QString *error);
// What the parts that show nothing are, in a sentence, or empty.
QString blendTrouble(const Blend &blend);
