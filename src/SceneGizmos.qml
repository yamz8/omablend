import QtQuick
import QtQuick3D as Q3D
import Omablend

// The lights, cameras and bones in the viewport, each drawn as its gizmo (see
// lights.h): a wire ball with rays for a point light, the same with the
// way it shines for a sun, a cone for a spot, and a frustum as wide as the
// render for a camera. Each keeps its size on screen, as picking expects,
// in the theme's foreground (an area light is drawn as its own surface,
// as large as it is), and the selected ones in the accent as their
// selection boxes are: the active one full, the others toned toward the
// background. The camera being looked through isn't drawn: it is the eye.
// A bone is as large as it is, and drawn in front of the shape it is inside.
Q3D.Node {
    id: gizmos

    // The OrbitCamera.
    property var camera
    property real aspect: 16 / 9
    // The colour to draw for one to be seen: see Viewport.qml's ink().
    property var ink: color => color

    // The camera's arguments are only there so a binding that calls this
    // follows the view as it moves.
    function size(kind, point, position, fieldOfView, viewHeight, parallelHeight) {
        void parallelHeight
        void position
        void fieldOfView
        void viewHeight
        if (kind === "area")
            return Qt.vector3d(1, 1, 1) // Its own surface, as it is.
        const s = camera.unitsPerPixel(point) * 32 // gizmoPixels in lights.h
        return Qt.vector3d(s, s, s)
    }

    Q3D.Repeater3D {
        model: StagedObjects { scene: backend }
        delegate: Q3D.Model {
            required property string itemKind
            required property vector3d itemPosition
            required property vector3d itemRotation
            required property bool itemVisible
            required property bool itemSelected
            required property bool itemActive
            required property bool itemActiveCamera
            required property real itemSpotAngle
            required property real itemPanelWidth
            required property real itemPanelHeight
            required property bool itemPanelDisc
            required property real itemFieldOfView
            required property real itemParallelHeight
            required property real itemLength
            required property vector3d itemScale

            readonly property bool staged: itemKind === "sun" || itemKind === "point" || itemKind === "spot"
                                           || itemKind === "area"
                                           || itemKind === "camera" || bone
            readonly property bool bone: itemKind === "bone"
            readonly property color shade: gizmos.ink(!itemSelected ? theme.foreground
                : itemActive ? theme.accent
                : Qt.tint(theme.accent, Qt.rgba(theme.background.r, theme.background.g, theme.background.b, 0.45)))
            visible: staged && itemVisible && !(itemActiveCamera && gizmos.camera.lookingThrough)
            position: itemPosition
            eulerRotation: itemRotation
            scale: bone ? itemScale.times(itemLength) : gizmos.size(itemKind, itemPosition, gizmos.camera.position, gizmos.camera.fieldOfView, gizmos.camera.viewHeight, gizmos.camera.parallelHeight)
            castsShadows: false
            receivesShadows: false
            geometry: GizmoGeometry {
                kind: staged ? itemKind : ""
                spotAngle: itemSpotAngle
                panelWidth: itemPanelWidth
                panelHeight: itemPanelHeight
                panelDisc: itemPanelDisc
                fieldOfView: itemFieldOfView
                parallel: itemParallelHeight > 0
                aspect: gizmos.aspect
            }
            materials: bone ? infront : plain
            id: gizmo
            Q3D.PrincipledMaterial {
                id: plain
                lighting: Q3D.PrincipledMaterial.NoLighting
                baseColor: gizmo.shade
            }
            // Half way to the eye it is in front of what it is inside, and
            // looks the same.
            Q3D.CustomMaterial {
                id: infront
                shadingMode: Q3D.CustomMaterial.Unshaded
                cullMode: Q3D.Material.NoCulling
                vertexShader: "qrc:/editfaces.vert"
                fragmentShader: "qrc:/editoverlay.frag"
                property matrix4x4 toScene: gizmo.sceneTransform
                property vector4d lineColor: {
                    const linear = c => c <= 0.04045 ? c / 12.92 : Math.pow((c + 0.055) / 1.055, 2.4)
                    return Qt.vector4d(linear(gizmo.shade.r), linear(gizmo.shade.g), linear(gizmo.shade.b), 1)
                }
                property real lift: 0.5 // boneLift in picking.cpp
                property real pointSize: 1
            }
        }
    }
}
