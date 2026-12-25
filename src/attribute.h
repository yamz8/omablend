#pragma once

#include <QString>
#include <QVector>

// What an attribute's values belong to. A corner is a face's own hold on a
// vertex, so that two faces can say different things there, as they do where
// a texture has a seam.
enum class AttributeOn { Point, Edge, Face, Corner };
// Whole numbers and flags are never blended: halfway between material 1 and
// material 3 isn't material 2.
enum class AttributeType { Number, Whole, Flag, Vector2, Vector3, Color };
// Every whole number up to here is one a float holds exactly.
constexpr int mostWhole = 16777216;

// Named values kept with a mesh: texture coordinates, a crease, a weight, a
// painted colour. There is one value for each of what it is on, `width()`
// numbers each: points and faces in their order, corners face by face, and
// edges in the order of meshEdges(). What nothing was said of is 0.
struct Attribute {
    QString name;
    AttributeOn on = AttributeOn::Point;
    AttributeType type = AttributeType::Number;
    QVector<float> values;

    int width() const {
        switch (type) {
        case AttributeType::Vector2: return 2;
        case AttributeType::Vector3: return 3;
        case AttributeType::Color: return 4;
        default: return 1;
        }
    }
    bool blends() const { return type != AttributeType::Whole && type != AttributeType::Flag; }
    // Whether the two hold the same sort of thing under the same name.
    bool isLike(const Attribute &other) const { return name == other.name && on == other.on && type == other.type; }
    bool operator==(const Attribute &other) const { return isLike(other) && values == other.values; }
    bool operator!=(const Attribute &other) const { return !(*this == other); }
};
