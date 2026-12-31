import QtQuick
import QtQuick3D as Q3D
import Omablend

// What `omablend look` draws each tile of its sheet with, one view at a
// time in one offscreen window (see cli_look.cpp and look.h). The views
// from the sides, from above and the three-quarter view show the objects
// as the viewport's solid view does: their colours under the studio key
// light and a soft light from the eye, whatever the scene's own lights, so
// every shape reads even in a scene with no light at all, but glass is drawn
// see-through, so what is behind it shows. Their background
// is clear: the grid, the labels and the captions are drawn behind and over
// the picture afterwards, flat, so they line up with the numbers look
// prints. The camera's view is the render's own, RenderScene, as `render`
// would draw it.
//
// The command line sets the eye: a place, a turn and either a vertical
// field of view (perspective) or how many pixels a scene unit spans
// (orthographic).
Item {
    id: look

    // The Backend.
    property var objects
    // Its pictures of what varies, under a name of their own: what draws them has
    // a `look` too, which would be meant by look.objects there.
    readonly property var varyPictures: objects ? objects.varyPictures : null
    // "orthographic", "perspective", or "camera" for the render's view.
    property string view: "orthographic"
    property vector3d eyePosition: Qt.vector3d(0, 0, 10)
    property quaternion eyeRotation: Qt.quaternion(1, 0, 0, 0)
    property real fieldOfView: 50
    property real pixelsPerUnit: 100
    property real clipFar: 1000
    // Whether the camera's view is wanted at all: the render's studio image,
    // shadows and glow cost the start their time, so they are only made
    // for a sheet that shows the camera.
    property bool withCamera: false
    // The part of the camera's view that is shown.
    property rect region: Qt.rect(0, 0, 1, 1)
    // Each object's colour by its row, as look shades it (lookShade() in
    // look.h); an object past the list's end keeps its own.
    property var colors: []
    // Outlined in the colours of a change: each {"how", "now": {"center",
    // "size"}}, as changeItems() gives them (see changepicture.h).
    property var marks: []

    ObjectGroups {
        id: objectGroups
        objectName: "groups"
        scene: look.objects ?? null
        colors: look.colors
    }

    ShownHair {
        id: shownHair
        scene: look.objects ?? null
    }
    ShownParticles {
        id: shownParticles
        scene: look.objects ?? null
    }

    Q3D.View3D {
        id: solid
        anchors.fill: parent
        visible: look.view !== "camera"
        camera: look.view === "orthographic" ? orthographic : perspective
        environment: Q3D.SceneEnvironment {
            backgroundMode: Q3D.SceneEnvironment.Transparent
            clearColor: "transparent"
            antialiasingMode: Q3D.SceneEnvironment.MSAA
            antialiasingQuality: Q3D.SceneEnvironment.High
        }

        Q3D.OrthographicCamera {
            id: orthographic
            position: look.eyePosition
            rotation: look.eyeRotation
            horizontalMagnification: look.pixelsPerUnit
            verticalMagnification: look.pixelsPerUnit
            clipNear: 0.01
            clipFar: look.clipFar
            // The viewport's soft light from the eye.
            Q3D.DirectionalLight { brightness: 0.35 }
        }
        Q3D.PerspectiveCamera {
            id: perspective
            position: look.eyePosition
            rotation: look.eyeRotation
            fieldOfView: look.fieldOfView
            fieldOfViewOrientation: Q3D.PerspectiveCamera.Vertical
            clipNear: 0.05
            clipFar: look.clipFar
            Q3D.DirectionalLight { brightness: 0.35 }
        }
        StudioLight {}

        Q3D.Repeater3D {
            model: look.marks
            delegate: Q3D.Model {
                required property var modelData
                readonly property var box: modelData.now
                visible: !!box
                castsShadows: false
                position: box ? box.center : Qt.vector3d(0, 0, 0)
                scale: box ? box.size.times(1.02).plus(Qt.vector3d(0.01, 0.01, 0.01)) : Qt.vector3d(1, 1, 1)
                geometry: SelectionBoxGeometry { unit: true }
                materials: Q3D.PrincipledMaterial {
                    lighting: Q3D.PrincipledMaterial.NoLighting
                    baseColor: modelData.how === "added" ? "#9ece6a" : "#e0af68"
                }
            }
        }
        GroupedObjects { groups: objectGroups; drawn: varyPictures }
        HairStrands { from: shownHair; pixels: look.height * Screen.devicePixelRatio }
        ParticleClouds { from: shownParticles; viewMode: "solid"; drawn: varyPictures }
        Q3D.Repeater3D {
            model: objectGroups.singles
            delegate: Q3D.Model {
                required property string itemKind
                required property var itemMesh
                required property vector3d itemPosition
                required property vector3d itemRotation
                required property vector3d itemScale
                required property color itemColor
                required property bool itemVisible
                required property real itemRoughness
                required property real itemEmission
                required property real itemTransmission
                required property real itemIor
                required property string itemShading
                required property var itemTexture
                required property var itemParts
                required property var itemVary
                // The plain views show no image, but the holes one cuts.
                readonly property var holed: itemTexture.alpha ? itemTexture : ({})

                visible: itemVisible && itemKind !== "sun" && itemKind !== "point" && itemKind !== "spot" && itemKind !== "area"
                         && itemKind !== "camera" && itemKind !== "bone"
                readonly property bool byLetter: letters.active && !itemParts.length && !itemTexture.image && itemEmission <= 0 && !itemVary.pictures
                GlyphList { id: letters; mesh: itemMesh }
                Q3D.Repeater3D {
                    model: byLetter ? letters : 0
                    delegate: Q3D.Model {
                        required property var glyphMesh
                        required property var glyphPlaces
                        geometry: MeshGeometry {
                            mesh: glyphMesh
                            shading: itemShading
                            texture: holed
                            kind: itemKind
                            objectScale: itemScale
                        }
                        instancing: glyphPlaces
                        materials: plainMaterial
                    }
                }
                geometry: MeshGeometry { 
                    mesh: itemParts.length || byLetter || itemVary.pictures ? undefined : itemMesh
                    shading: itemShading
                    texture: holed
                    kind: itemKind
                    objectScale: itemScale
                }
                ObjectParts {
                    parts: itemParts
                    mesh: itemMesh
                    shading: itemShading
                    textured: false
                    kind: itemKind
                    objectScale: itemScale
                    glassClear: true
                    drawn: varyPictures
                }
                VariedSurface {
                    look: plainMaterial
                    vary: itemParts.length ? {} : itemVary
                    mesh: itemMesh
                    shading: itemShading
                    texture: holed
                    kind: itemKind
                    objectScale: itemScale
                    drawn: varyPictures
                }
                position: itemPosition
                eulerRotation: itemRotation
                scale: itemScale
                materials: ObjectMaterial {
                    id: plainMaterial
                    viewMode: "solid"
                    color: itemVary.setColor ? itemVary.color : itemColor
                    roughness: itemVary.setRough ? itemVary.roughness : itemRoughness
                    emission: itemVary.setGlow ? itemVary.emission : itemEmission
                    transmission: itemTransmission
                    glassClear: true
                    ior: itemIor
                    texture: holed
                }
            }
        }
    }

    Loader {
        anchors.fill: parent
        active: look.withCamera
        visible: look.view === "camera"
        sourceComponent: Component {
            RenderScene {
                objects: look.objects
                region: look.region
            }
        }
    }
}
