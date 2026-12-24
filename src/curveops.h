#pragma once

#include <QJsonObject>
#include <optional>

#include "backend.h"

// The operations of `omablend edit` on curves (see curve.h): `curve` makes an
// object from one, and `editCurve` changes the one an object was made from.

// The mesh a curve operation describes, or nothing, with why in *error.
std::optional<PolyMesh> curveFrom(const QJsonObject &op, QString *error);
// Changes an object's curve, all of it or a point.
bool changeCurve(Backend &backend, const SceneObject &object, const QJsonObject &op, QString *error);
// Whether a list of points is one a curve can go through; why is what is wrong.
bool isCurvePoints(const QJsonValue &value, QString *why);
