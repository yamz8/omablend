import QtQuick
import QtQuick3D as Q3D
import Omablend

// A surface that varies by itself (see vary.h), drawn by Models of its own in the
// place of the one that holds this: one, or where the picture is so large that
// one would keep the graphics card from all else for long, one for each strip of
// it. For a surface that doesn't vary there is none, and the Model that holds
// this draws it as ever.
Q3D.Repeater3D {
    id: varied

    // The ObjectMaterial it would have if nothing varied.
    property ObjectMaterial look
    property var vary: ({})
    readonly property bool varies: vary !== undefined && vary.steps !== undefined

    // What a MeshGeometry takes, or a finished shape in its place.
    property var mesh
    property string shading: "auto"
    property var texture: ({})
    property string kind: ""
    property vector3d objectScale: Qt.vector3d(1, 1, 1)
    property int part: -1
    property int partCount: 0
    property var brushes: null
    property Q3D.Geometry shape: null

    property Q3D.Instancing instancing: null
    // Whether the instances say how each object stands (see ObjectGroups).
    property bool ownStands: false
    property bool castsShadows: true
    property bool glowOff: false
    property real larger: 1
    // A material to draw it with in place of its own.
    property Q3D.Material instead: null
    // How many pixels the picture has across and down.
    property size pixels: Qt.size(0, 0)
    readonly property int strips: Math.max(1, Math.min(64, Math.ceil((vary.load ?? 0) * pixels.width * pixels.height)))

    model: varies ? strips : 0
    delegate: Q3D.Model {
        id: drawn
        required property int index
        castsShadows: varied.castsShadows
        MeshGeometry {
            id: made
            part: varied.part
            partCount: varied.partCount
            shading: varied.shading
            texture: varied.texture
            kind: varied.kind
            objectScale: varied.objectScale
            brushes: varied.brushes
            vary: varied.vary
            mesh: varied.shape ? undefined : varied.mesh
        }
        geometry: varied.shape ?? made
        instancing: varied.instancing
        materials: varied.instead ?? own
        VaryMaterial {
            id: own
            viewMode: varied.look.viewMode
            glassClear: varied.look.glassClear
            color: varied.look.color
            metallic: varied.look.metallic
            roughness: varied.look.roughness
            emission: varied.look.emission
            transmission: varied.look.transmission
            ior: varied.look.ior
            clearcoat: varied.look.clearcoat
            clearcoatRoughness: varied.look.clearcoatRoughness
            texture: varied.look.texture
            vary: varied.vary
            points: varied.shape ? null : made.points
            glowOff: varied.glowOff
            copies: varied.instancing !== null
            ownStands: varied.ownStands
            larger: varied.larger
            strip: drawn.index
            strips: varied.strips
            stripTall: Math.max(1, Math.ceil(varied.pixels.height / varied.strips))
        }
    }
}
