import QtQuick
import QtQuick3D as Q3D

// A piece of glass in the pictures it isn't drawn in itself (see
// BehindGlass.qml): in those of what is before it its own picture stands in for
// it, and in those of what is behind it there is only its shadow.
Q3D.Node {
    id: standIn

    // The render's BehindGlass.
    property var behind: null
    property int level: -1
    property Q3D.Geometry geometry: null
    readonly property bool shown: behind !== null && behind.on && level >= 0 && geometry !== null

    Q3D.Model {
        visible: standIn.shown && standIn.level > 0
        layers: visible ? standIn.behind.before(standIn.level) : 0
        geometry: visible ? standIn.geometry : null
        materials: Q3D.CustomMaterial {
            property Q3D.TextureInput seen: Q3D.TextureInput {
                texture: Q3D.Texture { sourceItem: standIn.shown && standIn.level > 0 ? standIn.behind.picture(standIn.level) : null }
            }
            shadingMode: Q3D.CustomMaterial.Shaded
            cullMode: Q3D.Material.NoCulling
            vertexShader: "qrc:/glassstandin.vert"
            fragmentShader: "qrc:/glassstandin.frag"
        }
    }
    Q3D.Model {
        visible: standIn.shown && standIn.level < standIn.behind.deepest
        layers: visible ? standIn.behind.after(standIn.level) : 0
        geometry: visible ? standIn.geometry : null
        materials: Q3D.CustomMaterial {
            property vector3d eye: standIn.shown ? standIn.behind.eye : Qt.vector3d(0, 0, 0)
            property vector3d ahead: standIn.shown ? standIn.behind.ahead : Qt.vector3d(0, 0, -1)
            shadingMode: Q3D.CustomMaterial.Shaded
            cullMode: Q3D.Material.NoCulling
            vertexShader: "qrc:/glassghost.vert"
            fragmentShader: "qrc:/glassghost.frag"
        }
    }
}
