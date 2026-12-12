import QtQuick
import QtQuick3D as Q3D

// An object's surface as the viewport draws it in each view mode:
//
// - "solid" shows colours plainly under the studio lights: the roughness
//   and the glow, but no metal, which with nothing around it to reflect
//   would only turn dark.
// - "material" shows the whole material, metal included, lit by the image
//   the viewport lights the scene with.
// - "wireframe" draws no surface at all: fully see-through, it writes
//   nothing, and the object's edges stand in for it.
Q3D.PrincipledMaterial {
    id: material

    property string viewMode: "solid"
    property color color: "#b8bcc4"
    property real metallic: 0
    property real emission: 0

    // A material's baseColor is taken as sRGB and made linear, but its
    // emissiveFactor is used as it is; the glow is made linear here, so it
    // is the very colour of the object.
    function linear(c) { return c <= 0.04045 ? c / 12.92 : Math.pow((c + 0.055) / 1.055, 2.4) }

    baseColor: color
    metalness: viewMode === "material" ? metallic : 0
    emissiveFactor: Qt.vector3d(linear(color.r) * emission, linear(color.g) * emission, linear(color.b) * emission)
    opacity: viewMode === "wireframe" ? 0 : 1
    // A plane is seen from below as well.
    cullMode: Q3D.Material.NoCulling
}
