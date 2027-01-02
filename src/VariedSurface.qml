import QtQuick
import QtQuick3D as Q3D
import Omablend

// A surface whose vary has been worked out into pictures (see varypictures.h),
// drawn by ObjectMaterial in place of the Model that holds this. None when
// there are no pictures yet: that Model draws the plain material, and the last
// pictures stay until the new ones are ready. The card only looks the pictures
// up. It does not run the formulas.
Q3D.Repeater3D {
    id: varied

    property var look
    property var vary: ({})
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
    property bool castsShadows: true
    property bool glowOff: false
    property Q3D.Material instead: null
    // The scene's varyPictures, which holds the coordinates the pictures use.
    property var drawn: null
    // A render's BehindGlass, and how many panes this is seen through.
    property var behind: null
    property int glassLevel: -1

    readonly property int revision: drawn ? drawn.revision : 0
    model: vary && vary.pictures ? 1 : 0
    delegate: Q3D.Model {
        id: surface
        castsShadows: varied.castsShadows && own.shades
        readonly property bool inLayer: varied.glassLevel >= 0 && own.clear
        layers: inLayer ? varied.behind.own(varied.glassLevel) : Q3D.ContentLayer.Layer0
        GlassStandIn { behind: varied.behind; level: surface.inLayer ? varied.glassLevel : -1; geometry: surface.geometry; worn: own; instancing: varied.instancing }
        instancing: varied.instancing
        geometry: varied.shape ?? made
        materials: varied.instead ?? own
        MeshGeometry {
            id: made
            part: varied.part
            partCount: varied.partCount
            shading: varied.shading
            texture: varied.vary.texture
            kind: varied.kind
            objectScale: varied.objectScale
            brushes: varied.brushes
            // The revision is read so a new picture's coordinates arrive with it.
            layout: varied.drawn && varied.revision >= 0 ? varied.drawn.coordinates(varied.vary.share) : ""
            mesh: varied.shape ? undefined : varied.mesh
        }
        ObjectMaterial {
            id: own
            viewMode: varied.look.viewMode
            showMaps: true
            glassClear: varied.look.glassClear ?? false
            color: varied.vary.color ?? varied.look.color
            tint: varied.look.tint ?? "white"
            metallic: varied.vary.metallic ?? varied.look.metallic
            roughness: varied.vary.roughness ?? varied.look.roughness
            emission: varied.glowOff ? 0 : (varied.vary.emission ?? varied.look.emission)
            transmission: varied.look.transmission ?? 0
            ior: varied.look.ior ?? 1.5
            clearcoat: varied.look.clearcoat ?? 0
            clearcoatRoughness: varied.look.clearcoatRoughness ?? 0
            texture: varied.vary.texture
        }
    }
}
