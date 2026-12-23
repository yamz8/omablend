#include "attributejson.h"

#include <QJsonObject>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>

#include "attributes.h"

namespace {
// The shortest decimal that reads back as the same float.
double shortest(float value) {
    char buffer[32];
    const auto result = std::to_chars(buffer, buffer + sizeof buffer, value);
    return QByteArray(buffer, result.ptr - buffer).toDouble();
}

QJsonValue valueToJson(const float *value, const Attribute &attribute) {
    if (attribute.type == AttributeType::Flag)
        return value[0] != 0;
    if (attribute.width() == 1)
        return shortest(value[0]);
    QJsonArray list;
    for (int i = 0; i < attribute.width(); ++i)
        list << shortest(value[i]);
    return list;
}

bool toFloat(const QJsonValue &value, float *out) {
    const double number = value.toDouble();
    if (!value.isDouble() || !std::isfinite(number) || std::abs(number) > double(std::numeric_limits<float>::max()))
        return false;
    *out = float(number);
    return true;
}
} // namespace

QJsonArray attributesToJson(const PolyMesh &mesh) {
    QJsonArray list;
    for (const Attribute &attribute : mesh.attributes) {
        QJsonObject entry{{"name", attribute.name}, {"on", attributeOnName(attribute.on)}, {"type", attributeTypeName(attribute.type)}};
        const int width = attribute.width();
        const float *at = attribute.values.constData();
        QJsonArray values;
        if (attribute.on == AttributeOn::Edge) {
            QJsonArray edges;
            for (const MeshEdge &edge : meshEdges(mesh)) {
                if (std::any_of(at, at + width, [](float value) { return value != 0; })) {
                    edges << QJsonArray{edge.a, edge.b};
                    values << valueToJson(at, attribute);
                }
                at += width;
            }
            entry.insert("edges", edges);
        } else {
            for (const float *end = at + attribute.values.size(); at != end; at += width)
                values << valueToJson(at, attribute);
        }
        entry.insert("values", values);
        list << entry;
    }
    return list;
}

bool attributeValueFromJson(const QJsonValue &value, AttributeType type, float *out, QString *why) {
    switch (type) {
    case AttributeType::Flag:
        *why = "must be true or false";
        *out = value.toBool() ? 1 : 0;
        return value.isBool();
    case AttributeType::Whole:
        // Every whole number up to here is one a float holds exactly.
        *why = "must be a whole number from -16777216 to 16777216";
        return toFloat(value, out) && *out == std::floor(*out) && std::abs(*out) <= 16777216;
    case AttributeType::Number:
        *why = "must be a number";
        return toFloat(value, out);
    default: break;
    }
    const int width = Attribute{{}, AttributeOn::Point, type, {}}.width();
    *why = QString("must be a list of %1 numbers").arg(width);
    const QJsonArray parts = value.toArray();
    if (!value.isArray() || parts.size() != width)
        return false;
    for (int i = 0; i < width; ++i)
        if (!toFloat(parts[i], out + i))
            return false;
    return true;
}

qsizetype edgeFromJson(const QJsonValue &value, const QVector<MeshEdge> &edges, QString *why) {
    const QJsonArray ends = value.toArray();
    *why = "must be two vertex numbers [a, b] with an edge between them";
    if (ends.size() != 2)
        return -1;
    for (const QJsonValue &end : ends)
        if (!end.isDouble() || end.toDouble() != std::floor(end.toDouble()) || end.toDouble() < 0
            || end.toDouble() > std::numeric_limits<int>::max())
            return -1;
    return edgeNumber(edges, makeEdge(ends[0].toInt(), ends[1].toInt()));
}

bool attributeFromJson(const QJsonValue &value, PolyMesh *mesh, QString *why) {
    const QJsonObject entry = value.toObject();
    Attribute attribute;
    attribute.name = entry.value("name").toString();
    if (!value.isObject() || attribute.name.isEmpty()) {
        *why = "needs a name";
        return false;
    }
    if (!attributeOnFromName(entry.value("on").toString(), &attribute.on)) {
        *why = "needs on: point, edge, face or corner";
        return false;
    }
    if (!attributeTypeFromName(entry.value("type").toString(), &attribute.type)) {
        *why = "needs type: number, whole, flag, vector2, vector3 or color";
        return false;
    }
    if (!entry.value("values").isArray()) {
        *why = "needs values, a list";
        return false;
    }
    const QJsonArray values = entry.value("values").toArray(), edges = entry.value("edges").toArray();
    const bool byEdge = attribute.on == AttributeOn::Edge;
    const qsizetype count = countOn(*mesh, attribute.on);
    const int width = attribute.width();
    if (byEdge != entry.contains("edges") || (byEdge && edges.size() != values.size())) {
        *why = byEdge ? "is on edges, so it needs edges, a list of [a, b] with one for each value" : "takes edges only when it is on edges";
        return false;
    }
    if (!byEdge && values.size() != count) {
        *why = QString("has %1 values, but the mesh has %2 %3s").arg(values.size()).arg(count).arg(attributeOnName(attribute.on));
        return false;
    }
    attribute.values.fill(0, count * width);
    const QVector<MeshEdge> all = byEdge ? meshEdges(*mesh) : QVector<MeshEdge>();
    for (qsizetype i = 0; i < values.size(); ++i) {
        QString wrong;
        qsizetype to = i;
        if (byEdge) {
            to = edgeFromJson(edges[i], all, &wrong);
            if (to < 0) {
                *why = QString("has edges[%1], which %2").arg(i).arg(wrong);
                return false;
            }
        }
        if (!attributeValueFromJson(values[i], attribute.type, attribute.values.data() + to * width, &wrong)) {
            *why = QString("has values[%1], which %2").arg(i).arg(wrong);
            return false;
        }
    }
    for (Attribute &old : mesh->attributes) {
        if (old.name == attribute.name) {
            old = attribute;
            return true;
        }
    }
    mesh->attributes << attribute;
    return true;
}

bool attributesFromJson(const QJsonValue &list, PolyMesh *mesh, QString *why) {
    if (!list.isArray()) {
        *why = "attributes must be a list";
        return false;
    }
    const QJsonArray entries = list.toArray();
    for (qsizetype i = 0; i < entries.size(); ++i) {
        QString wrong;
        if (attributeNamed(*mesh, entries[i].toObject().value("name").toString()))
            wrong = "has the name of one before it";
        else if (attributeFromJson(entries[i], mesh, &wrong))
            continue;
        *why = QString("attributes[%1] %2").arg(i).arg(wrong);
        return false;
    }
    return true;
}
