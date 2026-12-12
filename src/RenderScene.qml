import QtQuick
import QtQuick3D as Q3D
import Omablend

// The scene as it renders: from the active camera, at the render's size and
// background, with shadows, ambient occlusion and antialiasing finer than
// the viewport's, and nothing but the scene's own objects and lights. No
// grid, gizmo, selection or overlay is ever part of it, and hidden objects
// aren't drawn. It reads only the scene it is given, never the theme or the
// language, so the window and the command line render the same picture.
//
// The window and the command line size it and grab it; see Main.qml and
// offscreenrender.cpp.
Q3D.View3D {
    id: view

    // The Backend. (A View3D has a scene of its own.)
    property var objects
    readonly property var cameraObject: objects ? objects.activeCamera : ({})
    readonly property bool hasCamera: cameraObject.id !== undefined

    camera: renderCamera
    environment: Q3D.SceneEnvironment {
        clearColor: view.objects ? view.objects.renderBackground : "#404040"
        backgroundMode: view.objects && view.objects.renderTransparent ? Q3D.SceneEnvironment.Transparent
                                                                   : Q3D.SceneEnvironment.Color
        // Multisampling is done in the one frame the render takes;
        // progressive and temporal antialiasing would need several.
        antialiasingMode: Q3D.SceneEnvironment.MSAA
        antialiasingQuality: Q3D.SceneEnvironment.VeryHigh
        // Ambient occlusion darkens creases and where objects meet the
        // ground. Its distance isn't in scene units: below about 1 it does
        // nothing at this scene's scale, and above about 10 it rings
        // objects with dark halos.
        aoStrength: 70
        aoDistance: 5
        aoSoftness: 50
        aoSampleRate: 4
        aoDither: false
    }

    Q3D.PerspectiveCamera {
        id: renderCamera
        position: view.hasCamera ? view.cameraObject.position : Qt.vector3d(0, 1.5, 6)
        eulerRotation: view.hasCamera ? view.cameraObject.rotation : Qt.vector3d(0, 0, 0)
        fieldOfView: view.hasCamera ? view.cameraObject.fieldOfView : 50
        fieldOfViewOrientation: Q3D.PerspectiveCamera.Vertical
        clipNear: 0.05
        clipFar: 500

        // The studio lighting's soft light from the eye, as in the
        // viewport, for a scene with no lights of its own.
        Q3D.DirectionalLight {
            visible: !view.sceneLit
            brightness: 0.35
        }
    }

    // A scene with lights of its own is lit by them alone (see
    // Backend::sceneLit()); one without gets the viewport's studio lighting,
    // its key light casting shadows.
    readonly property bool sceneLit: objects ? objects.sceneLit : false
    SceneLights {
        visible: view.sceneLit
        scene: view.objects
        fine: true
    }
    Q3D.DirectionalLight {
        visible: !view.sceneLit
        eulerRotation: Qt.vector3d(-50, 20, 0)
        brightness: 0.85
        ambientColor: Qt.rgba(0.3, 0.3, 0.32, 1)
        castsShadow: true
        shadowMapQuality: Q3D.Light.ShadowMapQualityVeryHigh
        shadowFactor: 60
        shadowBias: 0.03
        shadowMapFar: 60
        pcfFactor: 0.03
        softShadowQuality: Q3D.Light.PCF16
    }

    Q3D.Repeater3D {
        model: view.objects
        delegate: Q3D.Model {
            required property var itemMesh
            required property vector3d itemPosition
            required property vector3d itemRotation
            required property vector3d itemScale
            required property color itemColor
            required property bool itemVisible

            // A light's or camera's mesh is empty, so it draws nothing.
            visible: itemVisible
            geometry: MeshGeometry { mesh: itemMesh }
            position: itemPosition
            eulerRotation: itemRotation
            scale: itemScale
            // The viewport's material, so a render looks like the scene.
            materials: Q3D.PrincipledMaterial {
                baseColor: itemColor
                roughness: 0.6
                cullMode: Q3D.Material.NoCulling
            }
        }
    }
}
