import QtQuick
import QtQuick3D as Q3D

// The eye of a render: the scene's active camera with or without perspective,
// whole, for a part of the picture, or for one point on its lens. Each picture
// that makes up a render has one, all alike but for the layers they see.
Q3D.Node {
    id: eye

    // The RenderScene.
    property var view
    // What the cameras see. (This node itself shows nothing.)
    property int sees: Q3D.ContentLayer.LayerAll
    readonly property alias plain: renderCamera
    readonly property alias parallel: parallelCamera
    readonly property Q3D.Camera chosen: view.parallelHeight > 0 ? parallelCamera.eye : view.lensOn || view.inPart ? lensCamera : renderCamera

    Q3D.PerspectiveCamera {
        id: renderCamera
        layers: eye.sees
        position: eye.view.hasCamera ? eye.view.cameraObject.position : Qt.vector3d(0, 1.5, 6)
        eulerRotation: eye.view.hasCamera ? eye.view.cameraObject.rotation : Qt.vector3d(0, 0, 0)
        fieldOfView: eye.view.hasCamera ? eye.view.cameraObject.fieldOfView : 50
        fieldOfViewOrientation: Q3D.PerspectiveCamera.Vertical
        clipNear: 0.05 * eye.view.unit
        clipFar: 500 * eye.view.unit
    }
    ParallelCamera {
        id: parallelCamera
        sees: eye.sees
        position: renderCamera.position
        eulerRotation: renderCamera.eulerRotation
        fit: eye.view.fit
        height: eye.view.parallelHeight > 0 ? eye.view.parallelHeight * eye.view.region.height : 1
        pixels: Math.max(1, eye.view.height)
        middle: Qt.vector2d((2 * eye.view.region.x + eye.view.region.width - 1) / 2 * eye.view.parallelHeight * eye.view.wholeAspect,
                            (1 - 2 * eye.view.region.y - eye.view.region.height) / 2 * eye.view.parallelHeight)
        shift: eye.view.lensOn ? eye.view.lensShift : Qt.vector2d(0, 0)
        focus: eye.view.lensFocus
        creases: true
    }
    // The eye on the lens: placed and turned as the camera, moved across
    // its view, and its frustum's window at the near plane slid back by as
    // much as the move comes to there at the focus's distance, so what lies
    // at lensFocus is drawn where the plain camera draws it.
    Q3D.Node {
        position: renderCamera.position
        eulerRotation: renderCamera.eulerRotation
        Q3D.FrustumCamera {
            id: lensCamera
            layers: eye.sees
            readonly property real halfHeight: clipNear * Math.tan(renderCamera.fieldOfView * Math.PI / 360)
            readonly property real halfWidth: halfHeight * eye.view.width / Math.max(1, eye.view.height) * eye.view.region.height / eye.view.region.width
            readonly property real slide: clipNear / Math.max(0.001, eye.view.lensFocus)
            position: Qt.vector3d(eye.view.lensShift.x, eye.view.lensShift.y, 0)
            left: halfWidth * (2 * eye.view.region.x - 1) - eye.view.lensShift.x * slide
            right: halfWidth * (2 * (eye.view.region.x + eye.view.region.width) - 1) - eye.view.lensShift.x * slide
            bottom: halfHeight * (1 - 2 * (eye.view.region.y + eye.view.region.height)) - eye.view.lensShift.y * slide
            top: halfHeight * (1 - 2 * eye.view.region.y) - eye.view.lensShift.y * slide
            clipNear: renderCamera.clipNear
            clipFar: renderCamera.clipFar
        }
    }
}
