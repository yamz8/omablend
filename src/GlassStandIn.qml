import QtQuick
import QtQuick3D as Q3D

// A piece of glass, or a surface with soft holes, in the pictures it isn't drawn
// in itself (see BehindGlass.qml): in those of what is before it its own picture
// stands in for it, and in all of them it casts its shadow.
Q3D.Node {
    id: standIn

    // The render's BehindGlass.
    property var behind: null
    property int level: -1
    property Q3D.Geometry geometry: null
    // The ObjectMaterial it wears.
    property var worn: null
    // Of many drawn in one go, where each is.
    property Q3D.Instancing instancing: null
    readonly property Q3D.Texture holes: worn ? worn.holesMap : null
    readonly property bool shown: !!behind && behind.on && level >= 0 && geometry !== null

    Q3D.Model {
        visible: standIn.shown && standIn.level > 0
        layers: visible ? standIn.behind.before(standIn.level) : 0
        geometry: visible ? standIn.geometry : null
        instancing: visible ? standIn.instancing : null
        castsShadows: false
        materials: Q3D.CustomMaterial {
            property Q3D.TextureInput seen: Q3D.TextureInput {
                texture: Q3D.Texture { sourceItem: standIn.shown && standIn.level > 0 ? standIn.behind.picture(standIn.level) : null }
            }
            property bool cut: standIn.holes !== null
            property Q3D.TextureInput holes: Q3D.TextureInput { texture: standIn.holes; enabled: standIn.holes !== null }
            shadingMode: Q3D.CustomMaterial.Shaded
            cullMode: Q3D.Material.NoCulling
            depthDrawMode: standIn.holes ? Q3D.Material.OpaquePrePassDepthDraw : Q3D.Material.OpaqueOnlyDepthDraw
            vertexShader: standIn.instancing ? "qrc:/manystandin.vert" : "qrc:/glassstandin.vert"
            fragmentShader: "qrc:/glassstandin.frag"
        }
    }
    Q3D.Model {
        // Scaled to nothing, its shader couldn't tell the eye from a light.
        readonly property bool flat: !(Math.min(Math.abs(sceneScale.x), Math.abs(sceneScale.y), Math.abs(sceneScale.z)) > 1e-6)
        visible: standIn.shown && !flat && (!standIn.worn || standIn.worn.shades)
        layers: visible ? standIn.behind.before(standIn.level) | standIn.behind.after(standIn.level) : 0
        geometry: visible ? standIn.geometry : null
        instancing: visible ? standIn.instancing : null
        materials: Q3D.CustomMaterial {
            property vector3d eye: standIn.shown ? standIn.behind.eye : Qt.vector3d(0, 0, 0)
            property vector3d ahead: standIn.shown ? standIn.behind.ahead : Qt.vector3d(0, 0, -1)
            property real cutoff: standIn.holes ? standIn.worn.alphaCutoff : -1
            property Q3D.TextureInput holes: Q3D.TextureInput { texture: standIn.holes; enabled: standIn.holes !== null }
            shadingMode: Q3D.CustomMaterial.Shaded
            cullMode: Q3D.Material.NoCulling
            // Only so do holes come to be in a shadow (Quick 3D 6.12).
            depthDrawMode: standIn.holes ? Q3D.Material.OpaquePrePassDepthDraw : Q3D.Material.OpaqueOnlyDepthDraw
            vertexShader: standIn.instancing ? "qrc:/manyghost.vert" : "qrc:/glassghost.vert"
            fragmentShader: "qrc:/glassghost.frag"
        }
    }
}
