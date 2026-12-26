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
    property var look
    property var vary: ({})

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
    // A material to draw it with in place of its own.
    property Q3D.Material instead: null
    // How many of what it draws may stand behind one another and all be seen, which
    // is the case only for copies that are see-through.
    property int layers: 1
    // The view's VariedPicture.
    property var picture: null

    model: vary && vary.steps !== undefined ? 1 : 0
    delegate: Q3D.Node {
        id: surface
        readonly property size pixels: varied.picture?.pixels ?? Qt.size(0, 0)
        // Held for as long as this is there.
        property var counted: null
        Component.onCompleted: {
            counted = varied.picture
            if (counted)
                ++counted.varying
        }
        Component.onDestruction: {
            if (counted)
                --counted.varying
        }
        readonly property int strips: Math.max(1, Math.min(256, Math.ceil((varied.vary.load ?? 0) * varied.layers * surface.pixels.width * surface.pixels.height)))
        readonly property MeshGeometry made: MeshGeometry {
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
        Q3D.Repeater3D {
            model: surface.strips
            delegate: Q3D.Model {
                id: drawn
                required property int index
                // One is enough, and throws the shadow of them all.
                castsShadows: varied.castsShadows && index === 0
                geometry: varied.shape ?? surface.made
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
                    points: varied.shape ? null : surface.made.points
                    glowOff: varied.glowOff
                    copies: varied.instancing !== null
                    ownStands: varied.ownStands
                    larger: varied.picture?.larger ?? 1
                    strip: drawn.index
                    strips: surface.strips
                    stripTall: Math.max(1, Math.ceil(surface.pixels.height / surface.strips))
                }
            }
        }
    }
}
