#pragma once

#include <QString>

// The surface an area light shines from: a flat rectangle, width across (its
// own X) and height up (its Y), or a disc as wide as width. It shines from
// its front alone, the way it looks, and evenly, so the softness of its
// shadows and the shape of its reflection come from its size. The whole
// light is the same whatever the size: a larger one is paler, not stronger.
struct LightPanel {
    static constexpr float minSize = 0.001f, maxSize = 1000;

    float width = 1, height = 1;
    bool disc = false;

    float tall() const { return disc ? width : height; }
    float area() const { return disc ? 3.14159265f / 4 * width * width : width * height; }
    bool operator==(const LightPanel &other) const {
        return width == other.width && height == other.height && disc == other.disc;
    }
    bool operator!=(const LightPanel &other) const { return !(*this == other); }
};

// "rectangle" and "disc", as the file and the operations name the shapes.
inline QString panelShapeName(bool disc) { return disc ? QStringLiteral("disc") : QStringLiteral("rectangle"); }
inline bool panelShapeFrom(const QString &name, bool *disc) {
    *disc = name == QLatin1String("disc");
    return *disc || name == QLatin1String("rectangle");
}
