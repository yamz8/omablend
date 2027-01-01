import QtQuick
import QtQuick3D as Q3D
import Omablend

// An object of several materials: a Model for each, with the faces that wear
// it (see materialparts.h). The object's own Model holds these and draws
// nothing itself.
Q3D.Repeater3D {
    id: worn

    // Backend's itemParts; empty for an object of one material.
    property var parts: []
    property var mesh
    property string shading: "auto"
    property string kind: ""
    property vector3d objectScale: Qt.vector3d(1, 1, 1)
    property string viewMode: "solid"
    property bool glassClear: false
    property bool glowOff: false
    // False for the views that show no images, but for the holes in them.
    property bool textured: true
    property bool castsShadows: true
    // A material to draw all of it with in place of its own.
    property Q3D.Material instead: null
    // The scene's varyPictures.
    property var drawn: null
    // A render's BehindGlass, and how many panes this is seen through.
    property var behind: null
    property int glassLevel: -1

    model: parts ?? []
    delegate: Q3D.Model {
        id: piece
        required property var modelData
        readonly property var texture: worn.textured || modelData.texture.alpha ? modelData.texture : ({})
        castsShadows: worn.castsShadows && own.shades
        readonly property bool inLayer: worn.glassLevel >= 0 && own.clear
        layers: inLayer ? worn.behind.own(worn.glassLevel) : Q3D.ContentLayer.Layer0
        GlassStandIn { behind: worn.behind; level: piece.inLayer ? worn.glassLevel : -1; geometry: piece.geometry; worn: own }
        geometry: MeshGeometry {
            part: piece.modelData.part
            partCount: piece.modelData.count
            shading: worn.shading
            texture: piece.texture
            kind: worn.kind
            objectScale: worn.objectScale
            mesh: piece.modelData.vary.pictures ? undefined : worn.mesh
        }
        materials: worn.instead ?? own
        ObjectMaterial {
            id: own
            viewMode: worn.viewMode
            glassClear: worn.glassClear
            color: piece.modelData.color
            metallic: piece.modelData.metallic
            roughness: piece.modelData.roughness
            emission: worn.glowOff ? 0 : piece.modelData.emission
            transmission: piece.modelData.transmission
            ior: piece.modelData.ior
            clearcoat: piece.modelData.clearcoat
            clearcoatRoughness: piece.modelData.clearcoatRoughness
            texture: piece.texture
        }
        VariedSurface {
            look: own
            vary: piece.modelData.vary
            part: piece.modelData.part
            partCount: piece.modelData.count
            shading: worn.shading
            texture: piece.texture
            kind: worn.kind
            objectScale: worn.objectScale
            mesh: worn.mesh
            castsShadows: worn.castsShadows
            instead: worn.instead
            glowOff: worn.glowOff
            drawn: worn.drawn
            behind: worn.behind
            glassLevel: worn.glassLevel
        }
    }
}
