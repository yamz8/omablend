#pragma once

#include <QJsonObject>
#include <optional>

#include "backend.h"

// The operations of `omablend edit` on text (see text.h): `text` makes an
// object from words, and `editText` changes the words or how they look.

// The fields that say what a text is, as both operations and the file have them.
const QStringList &textFields();
// The mesh a text operation describes, or nothing, with why in *error.
std::optional<PolyMesh> textFrom(const QJsonObject &op, QString *error);
// Changes an object's text: the fields given, the others staying as they are.
bool changeText(Backend &backend, const SceneObject &object, const QJsonObject &op, QString *error);
