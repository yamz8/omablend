import QtQuick
import QtQuick3D as Q3D
import Omablend

// The hair, fur and grass of a scene (see hair.h and hairgeometry.h), in every
// view that is drawn rather than traced. A scene without any has no node of it.
Q3D.Node {
    id: hairs

    // The ShownHair of the view's scene.
    property ShownHair from
    // The most strands of each that are drawn.
    property int most: 40000
    // How high the view is, in real pixels: a strand is drawn no thinner than
    // can be seen.
    property real pixels: 1080

    Q3D.Repeater3D {
        objectName: "hairs"
        model: hairs.from ? hairs.from.rows : null
        delegate: Q3D.Model {
            required property int index
            required property vector3d hairPosition
            required property vector3d hairRotation
            required property vector3d hairScale
            required property color hairColor
            required property color hairTip
            required property real hairRoughness
            required property color hairOtherColor
            required property color hairOtherTip
            required property vector3d hairShades

            position: hairPosition
            eulerRotation: hairRotation
            scale: hairScale
            geometry: HairGeometry { rows: hairs.from.rows; row: index; most: hairs.most }
            materials: Q3D.CustomMaterial {
                property color rootColor: hairColor
                property color tipColor: hairTip
                property color otherRoot: hairOtherColor
                property color otherTip: hairOtherTip
                // The share of strands in the other colours, and what a strand's
                // colour is multiplied by at the darkest, and by how much more.
                property vector3d shades: hairShades
                property real dullness: hairRoughness
                property real viewPixels: hairs.pixels
                shadingMode: Q3D.CustomMaterial.Shaded
                cullMode: Q3D.Material.NoCulling
                vertexShader: "qrc:/hair.vert"
                fragmentShader: "qrc:/hair.frag"
            }
        }
    }
}
