#pragma once

#include <QJsonArray>
#include <QString>

#include "meshedit.h"
#include "meshes.h"

// Attributes (see attribute.h) as a scene file and an operation write them:
//   {"name": "uv", "on": "corner", "type": "vector2", "values": [[0, 0], ...]}
// with a value for each point, face, or corner of each face in turn. One on
// edges names those it says something of, as pairs of vertices:
//   {"name": "crease", "on": "edge", "type": "number", "edges": [[0, 1]], "values": [1]}
QJsonArray attributesToJson(const PolyMesh &mesh);

// One value, or false with why it isn't one of this type.
bool attributeValueFromJson(const QJsonValue &value, AttributeType type, float *out, QString *why);

// Gives the mesh the attributes listed, replacing any of the same name.
// False, with a sentence in English saying what is wrong, when one doesn't
// fit it.
bool attributesFromJson(const QJsonValue &list, PolyMesh *mesh, QString *why);
bool attributeFromJson(const QJsonValue &value, PolyMesh *mesh, QString *why);

// An edge as two vertex numbers, and its place among a mesh's meshEdges();
// -1, with why, when it has no such edge.
qsizetype edgeFromJson(const QJsonValue &value, const QVector<MeshEdge> &edges, QString *why);
