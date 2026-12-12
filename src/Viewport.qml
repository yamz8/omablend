import QtQuick
import QtQuick3D as Q3D
import Omablend

// The 3D view of the scene: an orbit camera, the ground, the objects, and
// the modal grab, rotate and scale. QtQuick3D is imported under a name
// because its Material type would otherwise shadow Qt Quick Controls'
// Material.
//
// The math lives in C++ (OrbitCamera and TransformTool), and the Qt Quick 3D
// camera follows it, so picking and transforms work, and are tested, the same
// with or without a GPU. This file only draws and forwards input.
//
// The contract the window relies on is the properties and functions on the
// root below. The viewport writes no visible text of its own.
Item {
    id: viewport

    // The window turns the viewport's own shortcuts off while a text field
    // or a dialog has the keyboard.
    property bool keysEnabled: true
    // The transform being dragged out: "", "grab", "rotate", or "scale", and
    // the axis it is locked to: "", "x", "y", or "z".
    readonly property string mode: tool.mode
    readonly property string axis: tool.axis
    // Qt Quick 3D draws only on a scene graph built on Qt's RHI. On the
    // software renderer it draws nothing, and the window says why. Unknown,
    // before the scene graph starts, counts as able, so nothing flashes.
    readonly property bool canRender: GraphicsInfo.api !== GraphicsInfo.Software
                                      && GraphicsInfo.api !== GraphicsInfo.OpenVG

    // Where a new object lands, in scene coordinates: on the ground under
    // the pointer when it is over the viewport, else the middle of the view.
    function dropPoint() { return tool.dropPoint(pointer()) }
    function frameSelected() { tool.frameSelected() }
    function resetView() { orbit.reset() }

    function pointer() {
        return hover.hovered ? hover.point.position : Qt.point(width / 2, height / 2)
    }
    function begin(mode) { tool.begin(mode, hover.point.position, hover.hovered) }
    function extrude() { tool.extrude(hover.point.position, hover.hovered) }
    readonly property color editedColor: backend.selected.color !== undefined ? backend.selected.color : "#b8bcc4"
    readonly property bool darkObject: 0.299 * editedColor.r + 0.587 * editedColor.g + 0.114 * editedColor.b < 0.4

    function axisColor(axis) {
        return axis === "x" ? theme.colors.red : axis === "y" ? theme.colors.green
             : axis === "z" ? theme.colors.blue : theme.accent
    }

    // A transform belongs to the keyboard that started it: when a dialog
    // takes the keyboard, the object goes back to where it was.
    onKeysEnabledChanged: if (!keysEnabled) tool.cancel()

    OrbitCamera {
        id: orbit
        objectName: "orbit"
        viewWidth: viewport.width
        viewHeight: viewport.height
    }

    TransformTool {
        id: tool
        objectName: "tool"
        camera: orbit
        scene: backend
    }

    // The keyboard is free for a new action: no field or dialog has it, and
    // no transform is being dragged out.
    readonly property bool free: keysEnabled && tool.mode === ""

    // Tab enters and leaves edit mode for the selected object. It is on
    // whenever the keyboard is free, doing nothing with nothing selected,
    // so it never falls through to moving the focus.
    Shortcut { sequence: "Tab"; enabled: viewport.free; onActivated: backend.toggleEditing() }
    // Shift+Tab, which arrives as Backtab, does the same rather than move
    // the focus into the properties out of the blue.
    Shortcut { sequences: ["Shift+Tab", "Backtab"]; enabled: viewport.free; onActivated: backend.toggleEditing() }

    Shortcut { sequence: "G"; enabled: viewport.keysEnabled && backend.selectedId >= 0; onActivated: viewport.begin("grab") }
    Shortcut { sequence: "R"; enabled: viewport.keysEnabled && backend.selectedId >= 0; onActivated: viewport.begin("rotate") }
    Shortcut { sequence: "S"; enabled: viewport.keysEnabled && backend.selectedId >= 0; onActivated: viewport.begin("scale") }
    Shortcut { sequence: "X"; enabled: viewport.keysEnabled && tool.mode !== ""; onActivated: tool.toggleAxis("x") }
    Shortcut { sequence: "Y"; enabled: viewport.keysEnabled && tool.mode !== ""; onActivated: tool.toggleAxis("y") }
    Shortcut { sequence: "Z"; enabled: viewport.keysEnabled && tool.mode !== ""; onActivated: tool.toggleAxis("z") }
    Shortcut { sequence: "Return"; enabled: viewport.keysEnabled && tool.mode !== ""; onActivated: tool.confirm() }
    Shortcut { sequence: "Enter"; enabled: viewport.keysEnabled && tool.mode !== ""; onActivated: tool.confirm() }
    Shortcut { sequence: "Escape"; enabled: viewport.keysEnabled && tool.mode !== ""; onActivated: tool.cancel() }

    // The view keys stay off mid-transform, where the pointer's movement is
    // measured against the view it began in. The numpad's digits reach
    // these too: a shortcut matches a keypad key when nothing claims it with
    // the keypad modifier.
    // In edit mode the digits pick the element mode, so the views are on
    // Alt as well, which works in both.
    Shortcut { sequence: "1"; enabled: viewport.free && !backend.editing; onActivated: orbit.view("front") }
    Shortcut { sequence: "3"; enabled: viewport.free && !backend.editing; onActivated: orbit.view("right") }
    Shortcut { sequence: "7"; enabled: viewport.free && !backend.editing; onActivated: orbit.view("top") }
    Shortcut { sequence: "Alt+1"; enabled: viewport.free; onActivated: orbit.view("front") }
    Shortcut { sequence: "Alt+3"; enabled: viewport.free; onActivated: orbit.view("right") }
    Shortcut { sequence: "Alt+7"; enabled: viewport.free; onActivated: orbit.view("top") }
    Shortcut { sequence: "Home"; enabled: viewport.keysEnabled && tool.mode === ""; onActivated: orbit.reset() }
    Shortcut { sequence: "."; enabled: viewport.keysEnabled && tool.mode === ""; onActivated: tool.frameSelected() }

    // Edit mode's own keys. Each key has one shortcut on at a time: X and
    // Escape belong to a transform while one is under way, and the window's
    // Escape and Delete are off in edit mode.
    readonly property bool editKeys: free && backend.editing
    Shortcut { sequence: "1"; enabled: viewport.editKeys; onActivated: backend.setElementMode("vertex") }
    Shortcut { sequence: "2"; enabled: viewport.editKeys; onActivated: backend.setElementMode("edge") }
    Shortcut { sequence: "3"; enabled: viewport.editKeys; onActivated: backend.setElementMode("face") }
    Shortcut { sequence: "A"; enabled: viewport.editKeys; onActivated: backend.selectAllElements() }
    Shortcut { sequence: "Alt+A"; enabled: viewport.editKeys; onActivated: backend.clearElements() }
    Shortcut { sequence: "Escape"; enabled: viewport.editKeys; onActivated: backend.clearElements() }
    Shortcut { sequence: "E"; enabled: viewport.editKeys; onActivated: viewport.extrude() }
    Shortcut { sequence: "W"; enabled: viewport.editKeys; onActivated: backend.subdivideElements() }
    Shortcut { sequence: "X"; enabled: viewport.editKeys; onActivated: backend.deleteElements() }
    Shortcut { sequence: "Delete"; enabled: viewport.editKeys; onActivated: backend.deleteElements() }
    Shortcut { sequence: "Backspace"; enabled: viewport.editKeys; onActivated: backend.deleteElements() }

    Q3D.View3D {
        id: view
        anchors.fill: parent
        camera: sceneCamera
        environment: Q3D.SceneEnvironment {
            clearColor: theme.background
            backgroundMode: Q3D.SceneEnvironment.Color
            antialiasingMode: Q3D.SceneEnvironment.MSAA
            antialiasingQuality: Q3D.SceneEnvironment.High
        }

        Q3D.PerspectiveCamera {
            id: sceneCamera
            position: orbit.position
            rotation: orbit.rotation
            fieldOfView: orbit.fieldOfView
            clipNear: 0.05
            clipFar: 2000

            // A soft light from the eye, so the faces the key light misses
            // still show their shape rather than going flat.
            Q3D.DirectionalLight { brightness: 0.35 }
        }

        // The key light, from above and in front of the first view, with
        // ambient light so no face is ever black, on light themes or dark.
        Q3D.DirectionalLight {
            eulerRotation: Qt.vector3d(-50, 20, 0)
            brightness: 0.85
            ambientColor: Qt.rgba(0.3, 0.3, 0.32, 1)
        }

        Q3D.Model {
            geometry: GroundGridGeometry {
                foreground: theme.foreground
                background: theme.background
                xColor: theme.colors.red
                zColor: theme.colors.blue
            }
            materials: Q3D.PrincipledMaterial {
                lighting: Q3D.PrincipledMaterial.NoLighting
                vertexColorsEnabled: true
            }
        }

        Q3D.Repeater3D {
            model: backend
            delegate: Q3D.Model {
                required property var itemMesh
                required property vector3d itemPosition
                required property vector3d itemRotation
                required property vector3d itemScale
                required property color itemColor
                required property bool itemSelected

                geometry: MeshGeometry { mesh: itemMesh }
                position: itemPosition
                eulerRotation: itemRotation
                scale: itemScale
                materials: Q3D.PrincipledMaterial {
                    baseColor: itemColor
                    roughness: 0.6
                    // A plane is seen from below as well.
                    cullMode: Q3D.Material.NoCulling
                }

                // The selection: a box in the accent around the object,
                // which keeps its own color. In edit mode its edges and
                // vertices show instead.
                Q3D.Model {
                    visible: itemSelected && !backend.editing
                    geometry: SelectionBoxGeometry { mesh: itemMesh }
                    materials: Q3D.PrincipledMaterial {
                        lighting: Q3D.PrincipledMaterial.NoLighting
                        baseColor: theme.accent
                    }
                }
            }
        }

        // Edit mode over the edited object: the selected faces tinted, then
        // its edges and vertices, the selected ones in the accent.
        Q3D.Model {
            visible: backend.editing
            geometry: EditOverlayGeometry {
                part: "faces"
                scene: backend
                camera: orbit
                selectedColor: theme.accent
            }
            materials: Q3D.PrincipledMaterial {
                lighting: Q3D.PrincipledMaterial.NoLighting
                vertexColorsEnabled: true
                opacity: 0.3
                cullMode: Q3D.Material.NoCulling
            }
        }
        Q3D.Model {
            visible: backend.editing
            geometry: EditOverlayGeometry {
                part: "wire"
                scene: backend
                camera: orbit
                selectedColor: theme.accent
                // Dark lines on a light object and light ones on a dark
                // one, whatever the theme; the accent stands out from both.
                color: viewport.darkObject ? Qt.rgba(0.88, 0.88, 0.9, 1) : Qt.rgba(0.05, 0.05, 0.06, 1)
            }
            materials: Q3D.PrincipledMaterial {
                lighting: Q3D.PrincipledMaterial.NoLighting
                vertexColorsEnabled: true
                cullMode: Q3D.Material.NoCulling
            }
        }

        // The axis a transform is locked to, through where the object, or
        // the selected elements' centre, began.
        Q3D.Model {
            visible: tool.axis !== ""
            position: tool.origin
            geometry: AxisLineGeometry { direction: tool.axisDirection }
            materials: Q3D.PrincipledMaterial {
                lighting: Q3D.PrincipledMaterial.NoLighting
                baseColor: viewport.axisColor(tool.axis)
            }
        }
    }

    // Left click selects, or with Alt orbits; middle drag orbits; Shift pans
    // either. In edit mode Shift+click adds to the selection instead. While a transform is on, the pointer drives it with no button
    // held, a left click confirms it, and a right click cancels it.
    MouseArea {
        id: mouse
        objectName: "viewportMouse"
        anchors.fill: parent
        acceptedButtons: Qt.LeftButton | Qt.MiddleButton | Qt.RightButton
        hoverEnabled: true
        cursorShape: gesture !== "" ? Qt.ClosedHandCursor : tool.mode !== "" ? Qt.SizeAllCursor : Qt.ArrowCursor

        property string gesture: ""
        property point last

        HoverHandler { id: hover }

        onPressed: (event) => {
            if (tool.mode !== "") {
                if (event.button === Qt.LeftButton)
                    tool.confirm()
                else if (event.button === Qt.RightButton)
                    tool.cancel()
                return
            }
            const alt = (event.modifiers & Qt.AltModifier) !== 0
            if (event.button === Qt.MiddleButton || (event.button === Qt.LeftButton && alt)) {
                gesture = (event.modifiers & Qt.ShiftModifier) ? "pan" : "orbit"
                last = Qt.point(event.x, event.y)
            } else if (event.button === Qt.LeftButton) {
                // In edit mode a click picks the edited mesh's elements,
                // Shift adding or removing one; other objects stay put.
                if (backend.editing)
                    tool.pickElement(Qt.point(event.x, event.y), (event.modifiers & Qt.ShiftModifier) !== 0)
                else
                    tool.pick(Qt.point(event.x, event.y))
            }
        }
        onPositionChanged: (event) => {
            if (gesture === "orbit")
                orbit.orbit(event.x - last.x, event.y - last.y)
            else if (gesture === "pan")
                orbit.pan(event.x - last.x, event.y - last.y)
            else if (tool.mode !== "")
                tool.move(Qt.point(event.x, event.y), (event.modifiers & Qt.ControlModifier) !== 0)
            last = Qt.point(event.x, event.y)
        }
        onReleased: gesture = ""
        onCanceled: gesture = ""
        onWheel: (event) => {
            if (tool.mode === "")
                orbit.zoom(event.angleDelta.y / 120)
        }
    }
}
