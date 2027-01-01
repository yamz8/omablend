import QtQuick
import QtQuick.Shapes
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
    // A colour as a shader draws with it. Qt's own conversion for a material's
    // colour property is a rough one, and near black visibly darker.
    // What is drawn over the scene is to keep its colour, and the material
    // preview's view (see DevelopEffect.qml) is of the whole frame: a colour
    // it would change is given as the one it turns into the right one.
    function ink(color: color): color {
        void backend.pictureView
        return viewEnvironment.developed ? backend.beforeView(color) : color
    }
    function linearColor(chosen: color, opacity: real): vector4d {
        const color = ink(chosen)
        const linear = c => c <= 0.04045 ? c / 12.92 : Math.pow((c + 0.055) / 1.055, 2.4)
        return Qt.vector4d(linear(color.r), linear(color.g), linear(color.b), opacity)
    }

    // Edit mode's edges and vertices: see editoverlay.vert. Widths are on
    // screen, in logical pixels.
    component EditLineMaterial: Q3D.CustomMaterial {
        shadingMode: Q3D.CustomMaterial.Unshaded
        cullMode: Q3D.Material.NoCulling
        vertexShader: "qrc:/editoverlay.vert"
        fragmentShader: "qrc:/editoverlay.frag"
        property matrix4x4 toScene
        property vector4d lineColor
        property real edgeWidth
        property real vertexSize
        // How much of the way to the eye it is brought nearer.
        property real lift
        // The scene's units a pixel covers, for each unit from the eye.
        property real perPixel: viewport.perPixel
    }

    // The same for a part drawn compact, as plain lines and points: see
    // editfaces.vert.
    component EditPlainMaterial: Q3D.CustomMaterial {
        shadingMode: Q3D.CustomMaterial.Unshaded
        cullMode: Q3D.Material.NoCulling
        vertexShader: "qrc:/editfaces.vert"
        fragmentShader: "qrc:/editoverlay.frag"
        property matrix4x4 toScene
        property vector4d lineColor
        property real lift
        // In the screen's own pixels.
        property real pointSize: 1
    }

    // The same for a very large mesh's blocks, fading in: see editblock.vert.
    component EditBlockMaterial: EditPlainMaterial {
        vertexShader: "qrc:/editblock.vert"
        fragmentShader: "qrc:/editblock.frag"
        sourceBlend: Q3D.CustomMaterial.One
        destinationBlend: Q3D.CustomMaterial.OneMinusSrcAlpha
        toScene: editFaces.toScene
        lineColor: linearColor(viewport.wireframeColor, 1)
        // Between its vertices, in the scene.
        property real spacing
        property real from
        property real always: 0
        property real perPixel: viewport.perPixel
    }

    id: viewport

    // Pictures for a vary are worked out off this thread, sized to the view.
    Timer {
        id: varyView
        interval: 200
        onTriggered: backend.noteVaryView(viewport.width * Screen.devicePixelRatio, viewport.height * Screen.devicePixelRatio,
                                           orbit.position, orbit.rotation, orbit.fieldOfView, orbit.parallelHeight)
    }
    Connections {
        target: orbit
        function onChanged() { varyView.restart() }
    }
    Component.onCompleted: varyView.restart()
    onWidthChanged: varyView.restart()
    onHeightChanged: varyView.restart()

    // The scene's units a pixel covers, for each unit from the eye; without
    // perspective the shaders have all as far off as the view is high.
    readonly property real perPixel: (orbit.parallelHeight > 0 ? 1 : 2 * Math.tan(orbit.fieldOfView * Math.PI / 360)) / Math.max(1, orbit.viewHeight)

    // The window turns the viewport's own shortcuts off while a text field
    // or a dialog has the keyboard.
    property bool keysEnabled: true
    // The transform being dragged out: "", "grab", "rotate", or "scale", and
    // the axis it is locked to: "", "x", "y", or "z".
    readonly property string mode: tool.mode
    // For the toolbar, whose buttons run what these keys run.
    readonly property alias editKey: editShortcut
    readonly property alias grabKey: grabShortcut
    readonly property alias rotateKey: rotateShortcut
    readonly property alias scaleKey: scaleShortcut
    readonly property alias sculptKey: sculptShortcut
    // Counted first, so that a binding that asks before they are made asks again.
    function brushKey(brush) { return brushKeys.count > 0 ? brushKeys.objectAt(sculpt.brushes.indexOf(brush)) : null }
    readonly property alias sculpt: sculptTool
    // A stroke is being drawn, or the brush's size or strength dragged out.
    readonly property bool brushing: sculpt.stroking || sculpt.adjusting !== ""
    readonly property string axis: tool.axis
    readonly property string typed: tool.typed
    readonly property real shapeAmount: tool.amount
    readonly property int shapePieces: tool.pieces
    // A shaping tool found nothing it could work on: "inset", "bevel" or "cut",
    // or, for a curve, "extend" or "remove"; or a "brush" smaller than the faces,
    // or an object that is "flat", its scale being 0 along an axis.
    signal refused(string mode)
    // Edit mode was asked for on a text: its words are what there is to edit.
    signal wordsWanted()
    function toggleEditing() {
        if (backend.text.string !== undefined && !backend.editing)
            wordsWanted()
        else
            backend.toggleEditing()
    }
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
    function shape(mode) {
        if (!tool.shape(mode, hover.point.position, hover.hovered))
            refused(mode)
    }
    function extrude() {
        if (!tool.extrude(hover.point.position, hover.hovered) && curved)
            refused("extend")
    }
    function remove() {
        if (!backend.deleteElements() && curved && backend.hasElements)
            refused("remove")
    }
    readonly property color editedColor: backend.selected.color !== undefined ? backend.selected.color : "#b8bcc4"
    readonly property bool darkObject: 0.299 * editedColor.r + 0.587 * editedColor.g + 0.114 * editedColor.b < 0.4

    // How the scene is drawn: "solid", colours under neutral studio lights;
    // "wireframe", every edge and no surface; "material", the whole material
    // lit by an image of a studio; "traced", as a traced render, clearing up
    // while nothing changes, where this Omablend can trace. A setting of the
    // view, not the scene: never saved and never undone. Z goes to the next,
    // Shift+Z back.
    readonly property var viewModes: traced.available ? ["solid", "wireframe", "material", "traced"] : ["solid", "wireframe", "material"]
    property string viewMode: "solid"
    // What the 3D view itself draws: under the traced view the material
    // preview, until there is a picture.
    readonly property string drawMode: viewMode === "traced" ? "material" : viewMode
    readonly property alias tracedView: traced
    function cycleViewMode(step) {
        const at = viewModes.indexOf(viewMode)
        viewMode = viewModes[(at + step + viewModes.length) % viewModes.length]
    }

    // A line in the wireframe: the object's own colour, taken halfway to the
    // theme's foreground when it is too near the background to see, as a
    // light grey or yellow is on a light theme, so it keeps its hue.
    function wireColor(color) { return groups.wireColor(color) }

    // Which lights the view is lit by. The solid and wireframe views always
    // use the built-in studio lighting, so modelling looks the same whatever
    // the scene's lights are doing. The material preview uses the scene's own
    // lights once it has a visible one (Backend::sceneLit()), with the
    // studio image for reflections, and the studio lighting otherwise, so it
    // is never black. A render is lit as the material preview is (see
    // RenderScene.qml).
    readonly property bool sceneLights: backend.sceneLit && drawMode === "material"
    readonly property bool lookingThrough: orbit.lookingThrough
    readonly property real renderAspect: backend.renderWidth / backend.renderHeight

    // 0: looks through the active camera, or back out to the free view.
    function toggleCameraView() {
        if (orbit.lookingThrough)
            orbit.leave()
        else if (backend.lookThroughCamera())
            followCamera(true)
    }
    // Keeps the view on the active camera as it moves or changes, but not
    // while a transform is dragged out, which measures the pointer against
    // the view it began in; it catches up when the transform ends.
    function followCamera(start) {
        if ((!start && !orbit.lookingThrough) || tool.mode !== "")
            return
        const camera = backend.activeCamera
        if (camera.id === undefined)
            orbit.leave()
        else
            orbit.lookThrough(camera.position, camera.rotation, camera.fieldOfView, renderAspect, camera.parallelHeight)
    }
    // Ctrl+Alt+0: the active camera takes the free view's place and turning
    // (a camera is added there when the scene has none), and the view looks
    // through it.
    function placeCameraAtView() {
        if (!orbit.lookingThrough)
            backend.placeCamera(orbit.position, Qt.vector3d(orbit.pitch, orbit.yaw, 0))
        followCamera(true)
    }
    // Ctrl+0: the selected camera becomes the active one, looked through.
    function makeSelectedCameraActive() {
        if (backend.selected.kind !== "camera")
            return
        backend.useCamera(backend.selectedId)
        followCamera(true)
    }
    Connections {
        target: backend
        function onStageChanged() { viewport.followCamera(false) }
        function onRenderSettingsChanged() { viewport.followCamera(false) }
    }
    readonly property string toolMode: tool.mode
    onToolModeChanged: followCamera(false)

    function axisColor(axis) {
        return axis === "x" ? theme.colors.red : axis === "y" ? theme.colors.green
             : axis === "z" ? theme.colors.blue : theme.accent
    }

    // A transform belongs to the keyboard that started it: when a dialog
    // takes the keyboard, the object goes back to where it was.
    onKeysEnabledChanged: {
        if (!keysEnabled) {
            tool.cancel()
            sculpt.cancel()
        }
    }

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

    SculptTool {
        id: sculptTool
        objectName: "sculpt"
        anchors.fill: parent
        camera: orbit
        scene: backend
        onRefused: why => viewport.refused(why === "flat" ? "flat" : "brush")
    }

    // The keyboard is free for a new action: no field or dialog has it, no
    // transform is being dragged out, and no selection box.
    readonly property bool boxing: mouse.gesture === "box"
    readonly property bool free: keysEnabled && tool.mode === "" && !boxing && !brushing

    // Tab enters and leaves edit mode for the selected object. It is on
    // whenever the keyboard is free, doing nothing with nothing selected,
    // so it never falls through to moving the focus.
    Shortcut { id: editShortcut; sequence: "Tab"; enabled: viewport.free; onActivated: viewport.toggleEditing() }
    // Shift+Tab, which arrives as Backtab, does the same rather than move
    // the focus into the properties out of the blue.
    Shortcut { sequences: ["Shift+Tab", "Backtab"]; enabled: viewport.free; onActivated: viewport.toggleEditing() }

    // Sculpting is beside it: from the objects or from edit mode, and back to the
    // objects.
    Shortcut { id: sculptShortcut; sequence: "Ctrl+Tab"; enabled: viewport.free; onActivated: backend.toggleSculpting() }

    // The brushes, on the keys Blender has them where those are free here. The
    // letters are edit mode's and the transforms' otherwise.
    readonly property bool sculptKeys: free && backend.sculpting
    readonly property var brushSequences: ({draw: "X", inflate: "I", crease: "Shift+C", grab: "G", smooth: "S", flatten: "Shift+T", pinch: "P", rough: "R", mask: "M"})
    Instantiator {
        id: brushKeys
        model: sculpt.brushes
        delegate: Shortcut {
            required property string modelData
            sequence: viewport.brushSequences[modelData]
            enabled: viewport.sculptKeys
            onActivated: sculpt.brush = modelData
        }
    }
    Shortcut { sequence: "F"; enabled: viewport.sculptKeys; onActivated: sculpt.adjust("size", viewport.pointer()) }
    Shortcut { sequence: "Shift+F"; enabled: viewport.sculptKeys && sculpt.working !== "grab"; onActivated: sculpt.adjust("strength", viewport.pointer()) }
    Shortcut { sequences: ["Return", "Enter"]; enabled: viewport.keysEnabled && sculpt.adjusting !== ""; onActivated: sculpt.confirm() }
    Shortcut { sequences: ["Escape", StandardKey.Undo]; enabled: viewport.keysEnabled && viewport.brushing; onActivated: sculpt.cancel() }

    readonly property bool transforms: keysEnabled && !boxing && backend.selectedId >= 0 && !backend.sculpting
    Shortcut { id: grabShortcut; sequence: "G"; enabled: viewport.transforms; onActivated: viewport.begin("grab") }
    Shortcut { id: rotateShortcut; sequence: "R"; enabled: viewport.transforms; onActivated: viewport.begin("rotate") }
    Shortcut { id: scaleShortcut; sequence: "S"; enabled: viewport.transforms; onActivated: viewport.begin("scale") }
    Shortcut { sequence: "X"; enabled: viewport.keysEnabled && tool.mode !== ""; onActivated: tool.toggleAxis("x") }
    Shortcut { sequence: "Y"; enabled: viewport.keysEnabled && tool.mode !== ""; onActivated: tool.toggleAxis("y") }
    Shortcut { sequence: "Z"; enabled: viewport.keysEnabled && tool.mode !== ""; onActivated: tool.toggleAxis("z") }
    // An exact amount, typed: G X 2 moves two units along X. The keypad's
    // keys reach these as they do the digits below.
    Instantiator {
        model: ["0", "1", "2", "3", "4", "5", "6", "7", "8", "9", ".", ",", "-", "Backspace"]
        delegate: Shortcut {
            required property string modelData
            sequence: modelData
            enabled: viewport.keysEnabled && tool.mode !== ""
            onActivated: tool.type(modelData === "Backspace" ? "back" : modelData)
        }
    }
    Shortcut { sequence: "Return"; enabled: viewport.keysEnabled && tool.mode !== ""; onActivated: tool.confirm() }
    Shortcut { sequence: "Enter"; enabled: viewport.keysEnabled && tool.mode !== ""; onActivated: tool.confirm() }
    Shortcut { sequence: "Escape"; enabled: viewport.keysEnabled && tool.mode !== ""; onActivated: tool.cancel() }
    // Undo mid-transform takes back the transform, as Escape does; the
    // window's own undo is off until it ends, so one shortcut has the key.
    Shortcut { sequences: [StandardKey.Undo]; enabled: viewport.keysEnabled && tool.mode !== ""; onActivated: tool.cancel() }

    // Object mode's selection keys, on the same keys as edit mode's, which
    // has them for elements.
    readonly property bool objectKeys: free && !backend.editing
    Shortcut { sequence: "A"; enabled: viewport.objectKeys; onActivated: backend.selectAll() }
    Shortcut { sequence: "Alt+A"; enabled: viewport.objectKeys; onActivated: backend.select(-1) }

    // The view keys stay off mid-transform, where the pointer's movement is
    // measured against the view it began in. The numpad's digits reach
    // these too: a shortcut matches a keypad key when nothing claims it with
    // the keypad modifier.
    // In edit mode the digits pick the element mode, so the views are on
    // Alt as well, which works in both.
    Shortcut { sequence: "1"; enabled: viewport.free && !viewport.elements; onActivated: orbit.view("front") }
    Shortcut { sequence: "3"; enabled: viewport.free && !viewport.elements; onActivated: orbit.view("right") }
    Shortcut { sequence: "7"; enabled: viewport.free && !viewport.elements; onActivated: orbit.view("top") }
    Shortcut { sequence: "Alt+1"; enabled: viewport.free; onActivated: orbit.view("front") }
    Shortcut { sequence: "Alt+3"; enabled: viewport.free; onActivated: orbit.view("right") }
    Shortcut { sequence: "Alt+7"; enabled: viewport.free; onActivated: orbit.view("top") }
    Shortcut { sequence: "Home"; enabled: viewport.keysEnabled && tool.mode === "" && !viewport.brushing; onActivated: tool.frameAll() }
    // Z locks the axis while a transform is on, so it changes the view mode
    // only while the keyboard is free.
    Shortcut { sequence: "Z"; enabled: viewport.free; onActivated: viewport.cycleViewMode(1) }
    Shortcut { sequence: "Shift+Z"; enabled: viewport.free; onActivated: viewport.cycleViewMode(-1) }
    // The camera keys. 0 is no element mode, so it works in edit mode too;
    // the numpad's 0 reaches it as the other digits do.
    Shortcut { sequence: "0"; enabled: viewport.free; onActivated: viewport.toggleCameraView() }
    Shortcut { sequence: "Ctrl+0"; enabled: viewport.objectKeys; onActivated: viewport.makeSelectedCameraActive() }
    Shortcut { sequence: "Ctrl+Alt+0"; enabled: viewport.objectKeys; onActivated: viewport.placeCameraAtView() }
    Shortcut { sequence: "."; enabled: viewport.keysEnabled && tool.mode === "" && !viewport.brushing; onActivated: tool.frameSelected() }

    // Edit mode's plain edges and vertices: dark on a light object and light
    // on a dark one, whatever the theme; the accent, on what is selected,
    // stands out from both. In the wireframe there is no surface behind them,
    // only the background.
    readonly property color wireframeColor: viewMode === "wireframe" ? theme.foreground
        : darkObject ? Qt.rgba(0.88, 0.88, 0.9, 1) : Qt.rgba(0.05, 0.05, 0.06, 1)

    // Edit mode's own keys. Each key has one shortcut on at a time: X and
    // Escape belong to a transform while one is under way, and the window's
    // Escape and Delete are off in edit mode.
    // Sculpting is edit mode with no elements to choose.
    readonly property bool elements: backend.editing && !backend.sculpting
    readonly property bool editKeys: free && elements
    // A curve has points and handles to work on, and no faces or edges.
    readonly property bool curved: backend.curve.points !== undefined
    readonly property bool meshKeys: editKeys && !curved
    readonly property bool curveKeys: editKeys && curved
    Shortcut { sequence: "1"; enabled: viewport.meshKeys; onActivated: backend.setElementMode("vertex") }
    Shortcut { sequence: "2"; enabled: viewport.meshKeys; onActivated: backend.setElementMode("edge") }
    Shortcut { sequence: "3"; enabled: viewport.meshKeys; onActivated: backend.setElementMode("face") }
    Shortcut { sequence: "A"; enabled: viewport.editKeys; onActivated: backend.selectAllElements() }
    Shortcut { sequence: "Alt+A"; enabled: viewport.editKeys; onActivated: backend.clearElements() }
    Shortcut { sequence: "Escape"; enabled: viewport.editKeys; onActivated: backend.clearElements() }
    Shortcut { sequence: "E"; enabled: viewport.editKeys; onActivated: viewport.extrude() }
    Shortcut { sequence: "I"; enabled: viewport.meshKeys; onActivated: viewport.shape("inset") }
    Shortcut { sequence: "Ctrl+B"; enabled: viewport.meshKeys; onActivated: viewport.shape("bevel") }
    Shortcut { sequence: "Ctrl+R"; enabled: viewport.meshKeys; onActivated: viewport.shape("cut") }
    // On the keys Blender has them, but C, which closes a curve there with Alt.
    Shortcut { sequence: "V"; enabled: viewport.curveKeys; onActivated: backend.toggleCurveCorners() }
    Shortcut { sequence: "C"; enabled: viewport.curveKeys; onActivated: backend.toggleCurveClosed() }
    Shortcut { sequence: "Alt+S"; enabled: viewport.curveKeys; onActivated: viewport.begin("size") }
    Shortcut { sequence: "Ctrl+T"; enabled: viewport.curveKeys; onActivated: viewport.begin("tilt") }
    // More or fewer of a bevel's segments or a cut's loops, as the wheel does.
    readonly property bool counts: keysEnabled && (tool.mode === "bevel" || tool.mode === "cut")
    Shortcut { sequence: "Up"; enabled: viewport.counts; onActivated: tool.adjust(1) }
    Shortcut { sequence: "Down"; enabled: viewport.counts; onActivated: tool.adjust(-1) }
    Shortcut { sequence: "W"; enabled: viewport.editKeys; onActivated: backend.subdivideElements() }
    Shortcut { sequence: "M"; enabled: viewport.meshKeys; onActivated: backend.toggleSeams() }
    Shortcut { sequence: "Shift+M"; enabled: viewport.meshKeys; onActivated: backend.toggleSharp() }
    Shortcut { sequence: "U"; enabled: viewport.meshKeys; onActivated: backend.unwrap() }
    Shortcut { sequence: "X"; enabled: viewport.editKeys; onActivated: viewport.remove() }
    Shortcut { sequence: "Delete"; enabled: viewport.editKeys; onActivated: viewport.remove() }
    Shortcut { sequence: "Backspace"; enabled: viewport.editKeys; onActivated: viewport.remove() }

    ObjectGroups {
        id: groups
        objectName: "groups"
        scene: backend
        camera: orbit
        // What is out of view still casts its shadow into it.
        cull: !viewport.sceneLights
        apart: backend.editing ? backend.selectedId : -1
        wires: viewport.viewMode === "wireframe"
        background: theme.background
        foreground: theme.foreground
        accent: viewport.ink(theme.accent)
    }

    readonly property ObjectGroups objectGroups: groups

    // Under the 3D view, which is clear where it lets the picture through.
    ShownHair {
        id: shownHair
        scene: backend
    }
    ShownParticles {
        id: shownParticles
        objectName: "shownParticles"
        scene: backend
        patient: true
    }

    TracedView {
        id: traced
        objectName: "tracedView"
        anchors.fill: parent
        scene: backend
        camera: orbit
        on: viewport.viewMode === "traced"
        busy: tool.mode !== "" || sculpt.stroking || backend.playing
        background: theme.background
    }

    Q3D.View3D {
        id: view
        objectName: "sceneView"
        anchors.fill: parent
        camera: orbit.parallelHeight > 0 ? parallelCamera.eye : sceneCamera
        // Drawn at the scale that suits the scene's shadows, as a render is
        // (see shadowfit.h). Picking and transforms never see it.
        readonly property var fit: backend.shadowFit
        readonly property real unit: fit.scale
        readonly property real eyeBack: orbit.parallelHeight > 0 ? parallelCamera.eyeBack : 0
        Binding { target: view.scene; property: "scale"; value: Qt.vector3d(view.unit, view.unit, view.unit) }
        environment: StudioEnvironment {
            id: viewEnvironment
            background: theme.background
            // The traced picture is one already.
            picture: traced.shown ? ({plain: true}) : backend.pictureView
            glass: backend.showsGlass
            glassBackground: viewport.ink(theme.background)
            antialiasingMode: Q3D.SceneEnvironment.MSAA
            antialiasingQuality: Q3D.SceneEnvironment.High
            // The material preview lights the scene with the studio image
            // as well as the lights, metal reflects it, and what is
            // emissive glows, as in a render. The background stays the
            // theme's unless the environment is shown behind the scene.
            preview: viewport.drawMode === "material"
            setting: backend.environment
            sceneLit: !backend.studioKey
            // The traced picture has its own, where the scene asks for one.
            glow: traced.shown || !backend.halo ? null : (glowLoader.item as EmissionGlow)?.effect ?? null
            transparent: traced.shown
        }
        // The glow's own pass over the scene costs a frame its time, so it
        // is only there while the material preview shows it.
        Q3D.Loader3D {
            id: glowLoader
            active: viewport.drawMode === "material" && backend.halo
            sourceComponent: Component { EmissionGlow { holes: backend.showsHoles } }
        }

        // Draws an object's surface as a hole through to the traced picture.
        Q3D.CustomMaterial {
            id: cutout
            shadingMode: Q3D.CustomMaterial.Unshaded
            cullMode: Q3D.Material.NoCulling
            fragmentShader: "qrc:/cutout.frag"
        }

        Q3D.PerspectiveCamera {
            id: sceneCamera
            position: orbit.position
            rotation: orbit.rotation
            fieldOfView: orbit.fieldOfView
            clipNear: 0.05 * view.unit
            clipFar: 2000 * view.unit
        }
        // The same looking through a camera without perspective.
        ParallelCamera {
            id: parallelCamera
            position: orbit.position
            rotation: orbit.rotation
            height: orbit.parallelHeight > 0 ? orbit.parallelHeight : 1
            pixels: Math.max(1, orbit.viewHeight)
            reach: 2000
            fit: view.fit
        }
        Q3D.Node {
            rotation: orbit.rotation
            // A soft light from the eye, so the faces the key light misses
            // still show their shape rather than going flat. The material
            // preview has the studio image for that.
            Q3D.DirectionalLight { brightness: 0.35; visible: viewport.drawMode !== "material" }
        }

        // The studio's key light, unless the material preview is lit by the
        // scene's own lights (see sceneLights above).
        StudioLight {
            objectName: "studioLight"
            visible: viewport.drawMode !== "material" || (backend.studioKey && viewEnvironment.studioLit)
            preview: viewport.drawMode === "material"
            strength: viewEnvironment.strength
            eyeBack: view.eyeBack
            turn: viewEnvironment.rotation
            fit: view.fit
        }
        // A sky's sun, in the material preview.
        EnvironmentSun {
            objectName: "environmentSun"
            environment: viewEnvironment
            shadows: false
            fit: view.fit
        }
        SceneLights {
            objectName: "sceneLights"
            visible: viewport.sceneLights
            scene: backend
            eyeBack: view.eyeBack
        }

        Q3D.Model {
            objectName: "ground"
            // Not the scene's, so nothing the glow should see: EmissionGlow
            // draws Layer0 alone.
            layers: Q3D.ContentLayer.Layer1
            castsShadows: false
            geometry: GroundGridGeometry {
                foreground: viewport.ink(theme.foreground)
                background: viewport.ink(theme.background)
                xColor: viewport.ink(theme.colors.red)
                zColor: viewport.ink(theme.colors.blue)
            }
            // Pushed back along the line of sight, so a plane on the ground
            // hides it rather than fighting it: see grid.vert.
            materials: Q3D.CustomMaterial {
                objectName: "gridMaterial"
                shadingMode: Q3D.CustomMaterial.Unshaded
                vertexShader: "qrc:/grid.vert"
                fragmentShader: "qrc:/grid.frag"
                // Of the distance from the eye.
                property real groundStep: 0.003
            }
        }

        // The objects with a surface. Lights and cameras are rows too, but
        // have no mesh: their delegate is never shown, so no material,
        // wireframe or selection box is ever drawn for them; SceneGizmos
        // draws them instead.
        Q3D.Repeater3D {
            objectName: "meshObjects"
            model: groups.singles
            delegate: Q3D.Model {
                required property string itemKind
                required property var itemMesh
                required property vector3d itemPosition
                required property vector3d itemRotation
                required property vector3d itemScale
                required property color itemColor
                required property bool itemSelected
                required property bool itemActive
                required property bool itemVisible
                required property bool itemOutlined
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

                readonly property bool hasMesh: itemKind !== "sun" && itemKind !== "point" && itemKind !== "spot" && itemKind !== "area"
                                                && itemKind !== "camera" && itemKind !== "bone"

                // One that only cuts or joins another shows as its edges.
                // The brushes need a surface to lie on, in the wireframe too.
                readonly property bool sculpted: backend.sculpting && itemActive
                readonly property bool inLines: (viewport.viewMode === "wireframe" && !sculpted) || itemOutlined

                visible: (itemVisible || itemOutlined) && hasMesh
                castsShadows: !itemOutlined && objectMaterial.shades
                // A long text, when it isn't being sculpted or drawn as lines,
                // is its letters: the same picture, held once per shape.
                readonly property bool byLetter: letters.active && !itemParts.length && !sculpted && !inLines && !itemTexture.image && itemEmission <= 0 && !itemVary.pictures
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
                        materials: drawn
                        castsShadows: !itemOutlined && objectMaterial.shades
                    }
                }
                geometry: MeshGeometry {
                    id: surface
                    inBlocks: true
                    mesh: itemParts.length || byLetter || itemVary.pictures ? undefined : itemMesh
                    shading: itemShading
                    texture: itemTexture
                    kind: itemKind
                    objectScale: itemScale
                    brushes: sculpted ? sculpt : null
                }
                position: itemPosition
                eulerRotation: itemRotation
                scale: itemScale
                readonly property Q3D.Material drawn: traced.shown && !inLines ? cutout : objectMaterial
                materials: drawn
                // A very large mesh's surface, which the geometry above then
                // leaves to these.
                Q3D.Repeater3D {
                    model: surface.blocks
                    delegate: Q3D.Model {
                        required property var modelData
                        geometry: modelData
                        materials: drawn
                        castsShadows: objectMaterial.shades
                    }
                }
                ObjectParts {
                    parts: itemParts
                    mesh: itemMesh
                    shading: itemShading
                    kind: itemKind
                    objectScale: itemScale
                    viewMode: objectMaterial.viewMode
                    castsShadows: !itemOutlined
                    instead: traced.shown && !inLines ? cutout : null
                    drawn: backend.varyPictures
                }
                VariedSurface {
                    look: objectMaterial
                    vary: itemParts.length ? {} : itemVary
                    mesh: itemMesh
                    shading: itemShading
                    texture: itemTexture
                    kind: itemKind
                    objectScale: itemScale
                    brushes: sculpted ? sculpt : null
                    castsShadows: !itemOutlined
                    instead: traced.shown && !inLines ? cutout : null
                    drawn: backend.varyPictures
                }
                ObjectMaterial {
                    id: objectMaterial
                    viewMode: inLines ? "wireframe" : sculpted && viewport.drawMode === "wireframe" ? "solid" : viewport.drawMode
                    color: itemVary.setColor ? itemVary.color : itemColor
                    metallic: itemVary.setMetal ? itemVary.metallic : itemMetallic
                    roughness: itemVary.setRough ? itemVary.roughness : itemRoughness
                    emission: itemVary.setGlow ? itemVary.emission : itemEmission
                    transmission: itemTransmission
                    ior: itemIor
                    clearcoat: itemClearcoat
                    clearcoatRoughness: itemClearcoatRoughness
                    texture: itemTexture
                }

                // The wireframe: the mesh's edges, where the surface was.
                Q3D.Model {
                    objectName: "wire"
                    visible: inLines
                    castsShadows: false
                    // Made only to be seen: it takes a while for a large mesh.
                    geometry: MeshWireGeometry { mesh: inLines ? itemMesh : undefined }
                    materials: Q3D.PrincipledMaterial {
                        lighting: Q3D.PrincipledMaterial.NoLighting
                        baseColor: viewport.wireColor(itemColor)
                    }
                }

                // The selection: a box in the accent around each selected
                // object, which keeps its own color, the active one's full
                // and the others' toned down toward the background. In edit
                // mode its edges and vertices show instead.
                Q3D.Model {
                    visible: itemSelected && !backend.editing
                    castsShadows: false
                    // Not measured while it is hidden, as each step of an edit would do.
                    geometry: SelectionBoxGeometry { mesh: backend.editing ? undefined : itemMesh; objectScale: itemScale }
                    materials: Q3D.PrincipledMaterial {
                        lighting: Q3D.PrincipledMaterial.NoLighting
                        baseColor: viewport.ink(itemActive ? theme.accent
                            : Qt.tint(theme.accent, Qt.rgba(theme.background.r, theme.background.g, theme.background.b, 0.45)))
                    }
                }
            }
        }

        GroupedObjects {
            groups: viewport.objectGroups
            viewMode: viewport.drawMode
            instead: traced.shown ? cutout : null
            drawn: backend.varyPictures
        }
        // Fewer strands while something moves, as each step makes them anew.
        // The brushes and edit mode work on the skin, which they would hide.
        HairStrands {
            visible: !traced.shown && viewport.viewMode !== "wireframe" && !backend.sculpting && !backend.editing
            from: shownHair
            most: tool.mode !== "" || backend.playing ? 6000 : 40000
            pixels: view.height * Screen.devicePixelRatio
        }
        ParticleClouds {
            visible: !traced.shown && viewport.viewMode !== "wireframe" && !backend.sculpting && !backend.editing
            from: shownParticles
            viewMode: viewport.drawMode
            drawn: backend.varyPictures
        }
        // The selection's boxes round the objects among those.
        Q3D.Model {
            visible: groups.boxes.count > 0 && !backend.editing
            castsShadows: false
            geometry: SelectionBoxGeometry { unit: true }
            instancing: groups.boxes
            materials: Q3D.PrincipledMaterial {
                lighting: Q3D.PrincipledMaterial.NoLighting
                baseColor: "white"
            }
        }

        // What an agent changed (see ChangeCard.qml): each object's box in the
        // colour of what became of it, and where one was moved from in grey.
        // The boxes are of one frame and say nothing in another.
        Q3D.Repeater3D {
            id: changeBoxes
            objectName: "changeBoxes"
            readonly property var change: backend.change
            readonly property bool before: change.before === true
            model: change.items === undefined || backend.editing || backend.currentFrame !== change.frame ? [] : change.items
            delegate: Q3D.Node {
                id: changed
                required property var modelData
                readonly property var here: changeBoxes.before ? modelData.old : modelData.now
                readonly property var ghost: !changeBoxes.before && modelData.moved ? modelData.old : undefined
                Q3D.Repeater3D {
                    model: [changed.here, changed.ghost]
                    delegate: Q3D.Model {
                        required property var modelData
                        required property int index
                        visible: !!modelData
                        castsShadows: false
                        position: modelData ? modelData.center : Qt.vector3d(0, 0, 0)
                        // A little outside the object, and never flat.
                        scale: modelData ? modelData.size.times(1.02).plus(Qt.vector3d(0.01, 0.01, 0.01)) : Qt.vector3d(1, 1, 1)
                        geometry: SelectionBoxGeometry { unit: true }
                        materials: Q3D.PrincipledMaterial {
                            lighting: Q3D.PrincipledMaterial.NoLighting
                            baseColor: viewport.ink(index === 1 ? Qt.tint(theme.foreground, Qt.rgba(theme.background.r, theme.background.g, theme.background.b, 0.5))
                                : changed.modelData.how === "added" ? "#9ece6a" : changed.modelData.how === "removed" ? "#f7768e" : "#e0af68")
                        }
                    }
                }
            }
        }

        // Edit mode over the edited object: the selected faces tinted, then
        // its edges and vertices, the selected ones in the accent.
        Q3D.Model {
            visible: viewport.elements
            layers: Q3D.ContentLayer.Layer1
            castsShadows: false
            geometry: EditOverlayGeometry {
                id: editFaces
                part: "faces"
                scene: backend
            }
            materials: Q3D.CustomMaterial {
                shadingMode: Q3D.CustomMaterial.Unshaded
                cullMode: Q3D.Material.NoCulling
                // The shader gives its colour already multiplied by its opacity,
                // which leaves the picture as opaque as it was.
                sourceBlend: Q3D.CustomMaterial.One
                destinationBlend: Q3D.CustomMaterial.OneMinusSrcAlpha
                vertexShader: "qrc:/editfaces.vert"
                fragmentShader: "qrc:/editoverlay.frag"
                property matrix4x4 toScene: editFaces.toScene
                property vector4d lineColor: linearColor(theme.accent, 0.3)
                property real lift: 0.001
                property real pointSize: 1
            }
        }
        // Every edge and vertex, then what is chosen, wider and nearer so it
        // covers the plain ones. A part with a great many pieces draws its
        // vertices apart from its edges.
        Q3D.Repeater3D {
            model: ["wire", "wirePoints", "sharp", "seams", "chosen", "chosenPoints"]
            delegate: Q3D.Model {
                id: editPart
                required property string modelData
                readonly property bool points: modelData.endsWith("Points")
                readonly property bool chosen: modelData.startsWith("chosen")
                readonly property bool seams: modelData === "seams"
                // Wider than a seam, and under it, so that an edge that is
                // both shows both.
                readonly property bool sharp: modelData === "sharp"
                readonly property color partColor: chosen ? theme.accent
                    : seams ? theme.colors.red
                    : sharp ? theme.colors.cyan
                    : viewport.wireframeColor
                readonly property real vertexSize: chosen ? 7 : 5
                // A curve's points are inside what is made of it, so they are
                // brought well out in front.
                readonly property real lift: viewport.curved ? (chosen ? 0.51 : 0.5) : chosen ? 0.003 : seams ? 0.0025 : sharp ? 0.00225 : 0.002
                visible: viewport.elements
                layers: Q3D.ContentLayer.Layer1
                castsShadows: false
                geometry: EditOverlayGeometry {
                    id: partGeometry
                    part: editPart.modelData
                    scene: backend
                }
                materials: partGeometry.compact ? plain : wide
                EditLineMaterial {
                    id: wide
                    toScene: partGeometry.toScene
                    lineColor: linearColor(editPart.partColor, 1)
                    edgeWidth: editPart.sharp ? 6 : editPart.seams ? 3.5 : editPart.chosen ? 2.5 : 1.5
                    vertexSize: editPart.vertexSize
                    lift: editPart.lift
                }
                EditPlainMaterial {
                    id: plain
                    toScene: partGeometry.toScene
                    lineColor: linearColor(editPart.partColor, 1)
                    lift: editPart.points ? editPart.lift + 0.002 : editPart.lift
                    pointSize: editPart.vertexSize * Screen.devicePixelRatio
                }
            }
        }

        // The same edges and vertices of a very large mesh, in blocks.
        EditBlocks {
            id: editBlocks
            scene: backend
            camera: orbit
            always: viewport.viewMode === "wireframe"
        }
        Q3D.Repeater3D {
            model: editBlocks.blocks
            delegate: Q3D.Node {
                id: editBlock
                required property var modelData
                visible: viewport.elements
                Q3D.Model {
                    visible: editBlock.modelData.edgesShown
                    castsShadows: false
                    geometry: editBlock.modelData.edges
                    materials: EditBlockMaterial {
                        spacing: editBlock.modelData.spacing * editBlocks.meshScale
                        from: editBlocks.edgesFrom
                        always: editBlocks.always ? 1 : 0
                        lift: 0.002
                    }
                }
                Q3D.Model {
                    visible: editBlock.modelData.pointsShown
                    castsShadows: false
                    geometry: editBlock.modelData.points
                    materials: EditBlockMaterial {
                        spacing: editBlock.modelData.spacing * editBlocks.meshScale
                        from: editBlocks.pointsFrom
                        lift: 0.004
                        pointSize: 5 * Screen.devicePixelRatio
                    }
                }
            }
        }
        // The axis a transform is locked to, through where the object, or
        // the selected elements' centre, began.
        SceneGizmos {
            camera: orbit
            aspect: viewport.renderAspect
            ink: viewport.ink
        }

        Q3D.Model {
            visible: tool.axis !== ""
            castsShadows: false
            position: tool.origin
            geometry: AxisLineGeometry { direction: tool.axisDirection }
            materials: Q3D.PrincipledMaterial {
                lighting: Q3D.PrincipledMaterial.NoLighting
                baseColor: viewport.ink(viewport.axisColor(tool.axis))
            }
        }
    }

    // The brush's edge on the surface, light on dark so that it shows on any.
    Shape {
        objectName: "brushRing"
        visible: sculpt.ring.length > 0
        anchors.fill: parent
        opacity: sculpt.onSurface || sculpt.adjusting !== "" ? 1 : 0.45
        preferredRendererType: Shape.CurveRenderer
        ShapePath {
            strokeColor: Qt.rgba(0, 0, 0, 0.55)
            strokeWidth: 3.5
            fillColor: "transparent"
            joinStyle: ShapePath.RoundJoin
            PathPolyline { path: sculpt.ring }
        }
        ShapePath {
            strokeColor: "white"
            strokeWidth: 1.5
            fillColor: sculpt.adjusting === "strength" ? Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.7 * sculpt.strength) : "transparent"
            joinStyle: ShapePath.RoundJoin
            PathPolyline { path: sculpt.ring }
        }
    }

    // Looking through the camera, the render's frame.
    CameraFrame {
        objectName: "cameraFrame"
        anchors.fill: parent
        area: orbit.frameRect
    }

    // The box a left drag on empty space draws, in the view's pixels.
    Rectangle {
        objectName: "selectionBox"
        visible: mouse.gesture === "box" && mouse.boxDragged
        x: Math.min(mouse.boxFrom.x, mouse.boxTo.x)
        y: Math.min(mouse.boxFrom.y, mouse.boxTo.y)
        width: Math.abs(mouse.boxTo.x - mouse.boxFrom.x)
        height: Math.abs(mouse.boxTo.y - mouse.boxFrom.y)
        color: Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.12)
        border.width: 1
        border.color: theme.accent
    }

    // Left click selects an object, Shift+click adds or removes it, and a
    // left drag from empty space selects what a box takes in, Shift adding
    // it; a click on nothing clears the selection. Alt+left drag or middle
    // drag orbits; Shift pans either. In edit mode a click picks the mesh's
    // elements, Shift adding instead; a curve's points and handles are dragged
    // too, and Ctrl+click adds a point. In sculpt mode a left drag on the object is
    // a stroke of the brush, and beside it orbits. While a transform is on, the pointer
    // drives it with no button held, a left click confirms it, and a right
    // click cancels it.
    MouseArea {
        id: mouse
        objectName: "viewportMouse"
        anchors.fill: parent
        acceptedButtons: Qt.LeftButton | Qt.MiddleButton | Qt.RightButton
        hoverEnabled: true
        cursorShape: gesture === "box" || gesture === "stroke" ? Qt.CrossCursor : gesture !== "" ? Qt.ClosedHandCursor
                   : backend.sculpting ? Qt.CrossCursor : tool.mode !== "" ? Qt.SizeAllCursor : Qt.ArrowCursor

        property string gesture: ""
        property point last
        // A box from where the press was to the pointer, and whether it adds
        // to the selection. It counts as a box once it has moved a few
        // pixels; less is a click on nothing.
        property point boxFrom
        property point boxTo
        property bool boxExtend: false
        // Whether the point held has begun to move. Once it has, and Escape put
        // it back, it stays there until the button is pressed again.
        property bool pointDragged: false
        readonly property bool boxDragged: Math.abs(boxTo.x - boxFrom.x) > 3 || Math.abs(boxTo.y - boxFrom.y) > 3

        HoverHandler { id: hover }
        onExited: sculpt.leave()

        onPressed: (event) => {
            if (sculpt.adjusting !== "") {
                if (event.button === Qt.LeftButton)
                    sculpt.confirm()
                else if (event.button === Qt.RightButton)
                    sculpt.cancel()
                return
            }
            if (gesture === "stroke") {
                if (event.button === Qt.RightButton)
                    sculpt.cancel()
                return
            }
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
                const at = Qt.point(event.x, event.y)
                const shift = (event.modifiers & Qt.ShiftModifier) !== 0
                if (backend.sculpting) {
                    if (sculpt.press(at, (event.modifiers & Qt.ControlModifier) !== 0, shift, sculpt.pressure())) {
                        gesture = "stroke"
                    } else {
                        sculpt.bringUpToDate()
                        if (!sculpt.onSurface)
                            gesture = "orbit"
                        last = at
                    }
                } else if (viewport.curved && backend.editing) {
                    // A point or a handle is dragged with the button held.
                    // Ctrl puts another point under the pointer.
                    if ((event.modifiers & Qt.ControlModifier) !== 0)
                        tool.addCurvePoint(at)
                    else if (shift || !tool.isChosen(at))
                        tool.pickElement(at, shift)
                    if (!shift && tool.isChosen(at)) {
                        gesture = "point"
                        boxFrom = at
                        pointDragged = false
                    }
                } else if (backend.editing) {
                    tool.pickElement(at, shift)
                } else if (tool.objectAt(at) >= 0) {
                    tool.pick(at, shift)
                } else {
                    // Empty space: a box, or on release a click on nothing.
                    gesture = "box"
                    boxFrom = at
                    boxTo = at
                    boxExtend = shift
                }
            }
        }
        onPositionChanged: (event) => {
            if (sculpt.adjusting !== "")
                sculpt.adjustTo(Qt.point(event.x, event.y))
            else if (gesture === "stroke")
                sculpt.move(Qt.point(event.x, event.y), sculpt.pressure())
            else if (backend.sculpting)
                sculpt.hover(Qt.point(event.x, event.y), (event.modifiers & Qt.ShiftModifier) !== 0)
            if (gesture === "orbit")
                orbit.orbit(event.x - last.x, event.y - last.y)
            else if (gesture === "pan")
                orbit.pan(event.x - last.x, event.y - last.y)
            else if (gesture === "box")
                boxTo = Qt.point(event.x, event.y)
            else if (gesture === "point" && !pointDragged) {
                if (Math.abs(event.x - boxFrom.x) <= 3 && Math.abs(event.y - boxFrom.y) <= 3)
                    return // A click, so far.
                pointDragged = true
                tool.begin("grab", boxFrom)
            }
            if (tool.mode !== "")
                tool.move(Qt.point(event.x, event.y), (event.modifiers & Qt.ControlModifier) !== 0)
            last = Qt.point(event.x, event.y)
        }
        onReleased: (event) => {
            if (gesture === "stroke") {
                if (event.button !== Qt.LeftButton)
                    return
                sculpt.release()
            }
            if (gesture === "box") {
                boxTo = Qt.point(event.x, event.y)
                if (boxDragged)
                    tool.boxSelect(boxFrom, boxTo, boxExtend)
                else if (!boxExtend)
                    backend.select(-1)
            }
            if (gesture === "point" && event.button === Qt.LeftButton) {
                if (pointDragged)
                    tool.confirm()
                else
                    tool.pickElement(boxFrom, false) // Of several, the one clicked.
            }
            gesture = ""
        }
        onCanceled: {
            if (gesture === "point")
                tool.cancel()
            if (gesture === "stroke")
                sculpt.cancel()
            gesture = ""
        }
        onWheel: (event) => {
            if (viewport.brushing)
                return // The brush is measured against the view it began in.
            if (tool.mode === "")
                orbit.zoom(event.angleDelta.y / 120)
            else if (viewport.counts && event.angleDelta.y !== 0)
                tool.adjust(event.angleDelta.y > 0 ? 1 : -1)
        }
    }
}
