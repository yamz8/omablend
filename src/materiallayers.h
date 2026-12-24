#pragma once

#include <QColor>
#include <QJsonObject>
#include <QStringList>
#include <QVariant>
#include <QVector>

// What a surface has beyond its plain colour, metal and glow: a clear coat on
// top, a sheen of fine fibres, and light that wanders about under the skin.
// They are part of an object's material (see SurfaceMaterial), optional in
// every way: a surface without them is written, drawn and described as it was
// before there were any.
//
// The coat is a layer of varnish with a glint of its own, over whatever the
// surface is: car paint, lacquered wood, a wet stone. The sheen is the soft
// light on the edges of cloth. Under the skin light goes in at one point and
// comes out at another, which is what makes wax, marble, milk and skin look
// soft: subsurface says how much of the matte colour does, the radius how far
// it goes between one turn and the next in scene units, and the subsurface
// colour how far each of red, green and blue goes of that, as red goes
// farthest in skin.
//
// The traced render (pathtrace.h) shows all three. The window and the plain
// render show the coat, which Quick 3D's material has; it has no sheen and no
// light under the skin, so there the surface looks as it would without.
//
// Each field is described once, in a table: the file, the operations, the
// window, describe and diff read it, so none of them forgets one.
struct MaterialLayers {
    static constexpr float defaultSheenRoughness = 0.5f, defaultSubsurfaceRadius = 0.1f;
    static constexpr float maxSubsurfaceRadius = 100;
    float clearcoat = 0;
    float clearcoatRoughness = 0;
    float sheen = 0;
    float sheenRoughness = defaultSheenRoughness;
    QColor sheenColor = QColor(255, 255, 255);
    float subsurface = 0;
    float subsurfaceRadius = defaultSubsurfaceRadius;
    QColor subsurfaceColor = QColor(255, 255, 255);

    bool operator==(const MaterialLayers &other) const {
        return clearcoat == other.clearcoat && clearcoatRoughness == other.clearcoatRoughness && sheen == other.sheen
            && sheenRoughness == other.sheenRoughness && sheenColor == other.sheenColor && subsurface == other.subsurface
            && subsurfaceRadius == other.subsurfaceRadius && subsurfaceColor == other.subsurfaceColor;
    }
    bool operator!=(const MaterialLayers &other) const { return !(*this == other); }
};

// A field that is a number in a range.
struct LayerNumber {
    QString name;
    float MaterialLayers::*value;
    float low, high;
    QString help; // As the operations' reference has it.
};
// A field that is an opaque colour.
struct LayerColor {
    QString name;
    QColor MaterialLayers::*value;
    QString help;
};
const QVector<LayerNumber> &layerNumbers();
const QVector<LayerColor> &layerColors();
// Every field's name, in the order they are described in.
const QStringList &layerFields();

// The fields that differ from the default, which is all that is ever written.
QJsonObject layersToJson(const MaterialLayers &layers);

// The fields an entry has, each checked, or false with the one at fault.
bool layersFromJson(const QJsonObject &entry, MaterialLayers *layers, QString *field);

// One field set, a number held to its range; false for a field that isn't one
// or a value of the wrong kind.
bool setLayer(MaterialLayers *layers, const QString &field, const QVariant &value);

// "clearcoat 1  clearcoatRoughness 0.1", for a line of text.
QString layersText(const MaterialLayers &layers);
