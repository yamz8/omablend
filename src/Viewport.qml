import QtQuick
import QtQuick3D as Q3D
import Omablend

// The 3D view of the scene. QtQuick3D is imported under a name because its
// Material type would otherwise shadow Qt Quick Controls' Material.
//
// This is the foundation's placeholder: it draws the objects from a fixed
// camera so the window has something to show. The contract below is what the
// window relies on.
Item {
    id: viewport

    // The window turns the viewport's own shortcuts off while a text field
    // or a dialog has the keyboard.
    property bool keysEnabled: true
    // The transform being dragged out: "", "grab", "rotate", or "scale", and
    // the axis it is locked to: "", "x", "y", or "z".
    readonly property string mode: ""
    readonly property string axis: ""

    // Where a new object lands, in scene coordinates: on the ground under
    // the pointer when it is over the viewport, else the middle of the view.
    function dropPoint() { return Qt.vector3d(0, 0.5, 0) }
    function frameSelected() {}
    function resetView() {}

    Q3D.View3D {
        anchors.fill: parent
        environment: Q3D.SceneEnvironment {
            clearColor: theme.background
            backgroundMode: Q3D.SceneEnvironment.Color
            antialiasingMode: Q3D.SceneEnvironment.MSAA
        }

        Q3D.PerspectiveCamera {
            position: Qt.vector3d(4, 3.5, 6)
            eulerRotation: Qt.vector3d(-25, 33, 0)
            clipNear: 0.05
            clipFar: 500
        }
        Q3D.DirectionalLight { eulerRotation: Qt.vector3d(-45, -30, 0) }

        Q3D.Repeater3D {
            model: backend
            delegate: Q3D.Model {
                required property string itemKind
                required property vector3d itemPosition
                required property vector3d itemRotation
                required property vector3d itemScale
                required property color itemColor
                required property bool itemSelected

                geometry: PrimitiveGeometry { kind: itemKind }
                position: itemPosition
                eulerRotation: itemRotation
                scale: itemScale
                materials: Q3D.PrincipledMaterial {
                    baseColor: itemSelected ? theme.accent : itemColor
                    cullMode: Q3D.Material.NoCulling
                }
            }
        }
    }
}
