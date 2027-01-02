import QtQuick
import QtQuick3D as Q3D
import Omablend

// The scene as it renders: from the active camera, at the render's size and
// background, with shadows, ambient occlusion, a glow around what is
// emissive, and antialiasing finer than the viewport's, and nothing but the
// scene's own objects and lights. No grid, gizmo, selection or overlay is
// ever part of it, and hidden objects aren't drawn. It reads only the scene
// it is given, never the theme or the language, so the window and the
// command line render the same picture.
//
// It is lit as the viewport's material preview is: each object's whole
// material (metal, roughness, glow and shading) under the studio image for
// reflections, with the scene's own lights once it has a visible one and
// the studio's key light otherwise. See Viewport.qml's sceneLights.
//
// The window and the command line size it and grab it; see Main.qml and
// offscreenrender.cpp.
Q3D.View3D {
    id: view

    // The Backend. (A View3D has a scene of its own.)
    property var objects
    readonly property var cameraObject: objects ? objects.activeCamera : ({})
    readonly property bool hasCamera: cameraObject.id !== undefined
    // Nothing glows: render draws the frame so a second time, to tell what
    // is bright because it glows from what is bright because it is lit.
    property bool glowOff: false
    // Nor is the environment shown behind it: render draws that same second
    // frame so, to tell the sky from the scene (exposure.h).
    property bool backdropOff: false
    // Stops on top of the scene's own exposure: render draws a frame that
    // came out too bright once more, darker, to see by how much it is.
    property real exposureOffset: 0

    // What the environment's light is multiplied by where the camera is, as it
    // is dim in a room (see roomlight.h). Whoever draws a frame asks for it
    // first, as it takes some rays to know.
    property real roomLight: 1
    // How shut in it is, from 0 to 1. A shadow is never quite dark, for the
    // light that the sky would send into it, so in a room it must be, or the
    // sun shines through the roof.
    property real shutIn: 0
    function lightRoom() {
        const found = objects ? objects.roomLight() : ({share: 1, shutIn: 0})
        roomLight = found.share
        shutIn = found.shutIn
    }
    Component.onCompleted: lightRoom()

    // Depth of field: LensRender (lensrender.h) draws the frame once for
    // each point on the lens, with the eye moved by lensShift (in scene
    // units, along the camera's own right and up) and the view sheared so
    // the plane lensFocus ahead stays where it was. Off, the camera is the
    // plain one.
    property bool lensOn: false
    property real lensFocus: 5
    property vector2d lensShift: Qt.vector2d(0, 0)
    // Motion blur: LensRender draws the frame at many moments while the shutter
    // is open, each a share of the picture (see ShutterEffect.qml), which is on
    // from the first such frame.
    property bool shutterOn: false
    property real shutterShare: 1
    property bool shutterFirst: true
    // The part of the picture drawn, all of it by default, as shares of it from
    // its top left corner (see pictureregion.h): the view is then that part's
    // own picture.
    property rect region: Qt.rect(0, 0, 1, 1)
    readonly property bool inPart: region.width < 1 || region.height < 1

    // A small scene is drawn larger, so its shadows are as fine as it is (see
    // shadowfit.h). The camera is scaled with it, so the picture is the same.
    readonly property var fit: objects ? objects.shadowFit : ({scale: 1, sun: 1, lamps: {}})
    readonly property real unit: fit.scale
    Binding { target: view.scene; property: "scale"; value: Qt.vector3d(view.unit, view.unit, view.unit) }

    // Smoke, or drops that are clear.
    readonly property bool softClouds: shownParticles.groups.some(group => group.shape === "puff" || group.shape !== "copies" && group.transmission > 0)
    // What is seen through which glass (see BehindGlass.qml).
    // It goes by where all of it and the camera are, so it is told of each frame, and
    // of each moment of one.
    property int moved: 0
    readonly property var glassOrder: moved >= 0 && objects && objects.showsGlass && objects.glassOrder ? objects.glassOrder(shownParticles.groups.map(group => group.softBox)) : ({deepest: 0, levels: {}})
    Connections {
        target: view.objects
        ignoreUnknownSignals: true
        function onCurrentFrameChanged() { ++view.moved }
        function onMomentChanged() { ++view.moved }
    }

    // Without perspective: how many scene units it shows from top to bottom.
    readonly property real parallelHeight: hasCamera ? cameraObject.parallelHeight || 0 : 0
    readonly property real eyeBack: parallelHeight > 0 ? renderEye.parallel.eyeBack : 0
    readonly property real wholeAspect: width / Math.max(1, height) * region.height / region.width

    camera: renderEye.chosen
    environment: StudioEnvironment {
        id: sceneEnvironment
        background: view.objects ? view.objects.renderBackground : "#404040"
        picture: view.objects ? view.objects.pictureView : ({plain: true})
        exposureOffset: view.exposureOffset
        roomLight: view.roomLight
        glass: view.objects ? view.objects.showsGlass : false
        glassBackground: glass && view.objects ? view.objects.beforeView(background) : background
        transparent: view.objects ? view.objects.renderTransparent : false
        // The environment shown behind the scene, unless backdropOff.
        setting: view.objects ? Object.assign({}, view.objects.environment, view.backdropOff ? {visible: false} : {}) : ({})
        // Multisampling is done in the one frame the render takes;
        // progressive and temporal antialiasing would need several.
        antialiasingMode: Q3D.SceneEnvironment.MSAA
        antialiasingQuality: Q3D.SceneEnvironment.VeryHigh
        // Ambient occlusion darkens creases and where objects meet the
        // ground. Its distance isn't in scene units: below about 1 it does
        // nothing at this scene's scale, and above about 10 it rings
        // objects with dark halos. It would draw a line round each puff of smoke
        // that is stood in for behind glass, so a scene with both has none, at
        // every frame, whether or not the one is behind the other there.
        aoStrength: glass && view.softClouds ? 0 : 70
        aoDistance: 5
        aoSoftness: 50
        aoSampleRate: 4
        aoDither: false
        // The material preview's studio image and glow.
        sceneLit: !view.studioKey
        glow: view.objects && !view.objects.halo ? null : emissionGlow.effect
        shutterOn: view.shutterOn
        shutter: ShutterEffect { share: view.shutterShare; first: view.shutterFirst }
        behind: BackdropEffect {
            source: !sceneEnvironment.backdropLaid ? "" : sceneEnvironment.kind === "sky" ? "sky:" + sceneEnvironment.sunHeight : sceneEnvironment.setting.image ?? ""
            strength: sceneEnvironment.strength
            turn: sceneEnvironment.rotation
            covered: sceneEnvironment.glass ? 1 : 0
            rotation: renderEye.plain.eulerRotation
            // All of what is behind is as far off as can be, so without
            // perspective it is the same everywhere in the picture.
            fieldOfView: view.parallelHeight > 0 ? 0 : renderEye.plain.fieldOfView
            aspect: view.wholeAspect
            region: view.region
            shift: view.lensOn ? Qt.vector2d(view.lensShift.x / view.lensFocus, view.lensShift.y / view.lensFocus) : Qt.vector2d(0, 0)
        }
    }
    // What makes the glow, from the objects' emission alone.
    EmissionGlow {
        id: emissionGlow
        holes: view.objects ? view.objects.showsHoles : false
        // Down to where its smallest picture has two pixels.
        times: !view.inPart ? 1 : Math.max(1, Math.min(1 / view.region.width, 1 / view.region.height, Math.min(view.width, view.height) / 16))
    }

    RenderEye {
        id: renderEye
        view: view
        // With glass behind glass, what this picture alone shows as well.
        sees: behindGlass.on ? Q3D.ContentLayer.Layer0 | behindGlass.own(0) : Q3D.ContentLayer.LayerAll
    }
    BehindGlass {
        id: behindGlass
        parent: view
        width: view.width
        height: view.height
        view: view
        environment: sceneEnvironment
        deepest: view.glassOrder.deepest
        eye: view.camera ? view.camera.scenePosition : Qt.vector3d(0, 0, 0)
        ahead: view.camera ? view.camera.forward : Qt.vector3d(0, 0, -1)
    }

    // A scene with lights of its own is lit by them (see
    // Backend::sceneLit()); one without gets the material preview's studio
    // key light, casting shadows. A sky or an image environment takes the
    // studio's place: the sky's sun shines whatever the scene's lights,
    // and they add to it and to the image. See studiokey.h for when the key
    // light shines.
    readonly property bool sceneLit: objects ? objects.sceneLit : false
    readonly property bool studioKey: objects ? objects.studioKey : true
    SceneLights {
        visible: view.sceneLit
        scene: view.objects
        fine: true
        eyeBack: view.eyeBack
        shutIn: view.shutIn
    }
    StudioLight {
        visible: view.studioKey && sceneEnvironment.studioLit
        preview: true
        shadows: true
        eyeBack: view.eyeBack
        strength: sceneEnvironment.strength
        turn: sceneEnvironment.rotation
        shutIn: view.shutIn
        fit: view.fit
    }
    EnvironmentSun {
        environment: sceneEnvironment
        shutIn: view.shutIn
        eyeBack: view.eyeBack
        fit: view.fit
    }

    // Every copy in full, however small: a render has the time.
    ObjectGroups {
        id: objectGroups
        objectName: "groups"
        parent: view
        scene: view.objects ?? null
    }
    GroupedObjects {
        groups: objectGroups
        viewMode: "material"
        glowOff: view.glowOff
        drawn: view.objects ? view.objects.varyPictures : null
    }
    ShownHair {
        id: shownHair
        parent: view
        scene: view.objects ?? null
    }
    HairStrands {
        from: shownHair
        pixels: view.height * Screen.devicePixelRatio
    }
    ShownParticles {
        id: shownParticles
        parent: view
        scene: view.objects ?? null
    }
    ParticleClouds {
        from: shownParticles
        glowOff: view.glowOff
        behind: behindGlass
        levels: view.glassOrder.levels
        drawn: view.objects ? view.objects.varyPictures : null
    }
    Q3D.Repeater3D {
        objectName: "renderObjects"
        model: objectGroups.singles
        delegate: Q3D.Model {
            id: thing
            required property int itemId
            required property string itemKind
            required property var itemMesh
            required property vector3d itemPosition
            required property vector3d itemRotation
            required property vector3d itemScale
            required property color itemColor
            required property bool itemVisible
            required property real itemMetallic
            required property real itemRoughness
            required property real itemEmission
            required property real itemTransmission
            required property real itemIor
            required property real itemClearcoat
            required property real itemClearcoatRoughness
            required property string itemShading
            required property var itemTexture
            required property var itemParts
            required property var itemVary

            // Lights and cameras have no surface: SceneLights makes the
            // lights, and the camera is the eye.
            visible: itemVisible && itemKind !== "sun" && itemKind !== "point" && itemKind !== "spot" && itemKind !== "area"
                     && itemKind !== "camera" && itemKind !== "bone"
            // How many panes of glass it is seen through, where that matters.
            readonly property int glassLevel: behindGlass.on ? view.glassOrder.levels[itemId] ?? -1 : -1
            readonly property bool inLayer: glassLevel >= 0 && plainMaterial.clear
            layers: inLayer ? behindGlass.own(glassLevel) : Q3D.ContentLayer.Layer0
            castsShadows: plainMaterial.shades
            GlassStandIn { behind: behindGlass; level: thing.inLayer ? thing.glassLevel : -1; geometry: thing.geometry; worn: plainMaterial }
            // A long text is its letters, each shape once: the same picture,
            // without a copy of every letter's points.
            readonly property bool byLetter: letters.active && !inLayer && !itemParts.length && !itemTexture.image && itemEmission <= 0 && !itemVary.pictures
            GlyphList { id: letters; mesh: itemMesh }
            Q3D.Repeater3D {
                model: byLetter ? letters : 0
                delegate: Q3D.Model {
                    required property var glyphMesh
                    required property var glyphPlaces
                    geometry: MeshGeometry {
                        mesh: glyphMesh
                        shading: itemShading
                        texture: itemTexture
                        kind: itemKind
                        objectScale: itemScale
                    }
                    instancing: glyphPlaces
                    materials: plainMaterial
                    castsShadows: plainMaterial.shades
                }
            }
            ObjectParts {
                parts: itemParts
                mesh: itemMesh
                shading: itemShading
                kind: itemKind
                objectScale: itemScale
                viewMode: "material"
                glowOff: view.glowOff
                drawn: view.objects ? view.objects.varyPictures : null
                behind: behindGlass
                glassLevel: thing.glassLevel
            }
            VariedSurface {
                look: plainMaterial
                vary: itemParts.length ? {} : itemVary
                mesh: itemMesh
                shading: itemShading
                texture: itemTexture
                kind: itemKind
                objectScale: itemScale
                glowOff: view.glowOff
                drawn: view.objects ? view.objects.varyPictures : null
                behind: behindGlass
                glassLevel: thing.glassLevel
            }
            geometry: MeshGeometry {
                mesh: itemParts.length || byLetter || itemVary.pictures ? undefined : itemMesh
                shading: itemShading
                texture: itemTexture
                kind: itemKind
                objectScale: itemScale
            }
            position: itemPosition
            eulerRotation: itemRotation
            scale: itemScale
            // The material preview's material, so a render looks like it.
            materials: ObjectMaterial {
                id: plainMaterial
                viewMode: "material"
                color: itemVary.setColor ? itemVary.color : itemColor
                metallic: itemVary.setMetal ? itemVary.metallic : itemMetallic
                roughness: itemVary.setRough ? itemVary.roughness : itemRoughness
                emission: view.glowOff ? 0 : itemVary.setGlow ? itemVary.emission : itemEmission
                transmission: itemTransmission
                ior: itemIor
                clearcoat: itemClearcoat
                clearcoatRoughness: itemClearcoatRoughness
                texture: itemTexture
            }
        }
    }
}
