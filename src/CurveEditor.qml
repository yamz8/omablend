import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Shapes

// How the selected keys go on to the next, as a curve with two handles to pull:
// time runs to the right and the way there upwards, from the one key in the
// lower corner of the square to the next in the upper. A handle keeps to the
// time between the keys but may leave the square up and down, which draws back
// first or goes too far. Below it are the ready ones, to take or to start from.
// The scene follows a pull; letting go makes it one step, and Escape before
// that puts everything back.
//
// The window goes on beside it, so that a pull can be seen between the keys:
// frames, playback and the view are the person's while it is open. It is about
// the keys chosen on the timeline and stays for as long as there are any, so
// choosing others has it show those, and selecting another object closes it.
Popup {
    id: editor

    property bool rightToLeft: false
    // The frames of the keys it changes, and the ease they share, "" when they
    // go on differently.
    property var frames: []
    property string ease: ""
    // Every ease with a name: { ease, tip }.
    property var ready: []

    // While a handle is pulled, its numbers are held here, and what the keys
    // have is what they had.
    property bool pulling: false
    property var pulled: [0, 0, 1, 1]
    readonly property string shownEase: pulling ? "[" + pulled.join(", ") + "]" : ease
    readonly property var curve: backend.easeCurve(shownEase)
    readonly property var numbers: pulling ? pulled : curve.handles

    // Whether something else in the window has a use for Escape just now: a
    // move under way in the view, a name being typed, a menu.
    property bool escapeTaken: false
    // Where the keyboard goes when it closes, if it had it.
    property Item keyHome

    // As RetimeDialog's.
    property bool active: false
    onAboutToShow: active = true
    onAboutToHide: {
        active = false
        letGo()
        if (activeFocus && keyHome)
            keyHome.forceActiveFocus()
    }
    onOpened: first.forceActiveFocus()
    onFramesChanged: {
        // A pull is of the keys it began with: it ends there, whole.
        letGo()
        // Keys moved along the timeline are away for a moment.
        Qt.callLater(leaveWithoutKeys)
    }
    function leaveWithoutKeys() { if (active && frames.length === 0) close() }
    Connections {
        target: backend
        function onEditingChanged() { if (backend.editing) editor.close() }
    }

    parent: Overlay.overlay
    modal: false
    focus: true
    padding: 12
    // Escape in the middle of a pull is about the pull. The popup's own Escape
    // needs the keyboard in it, which may be in the view by now.
    closePolicy: Popup.NoAutoClose
    Shortcut {
        sequence: "Escape"
        enabled: editor.active && (editor.pulling || !editor.escapeTaken)
        onActivated: editor.pulling ? editor.putBack() : editor.close()
    }

    background: Rectangle {
        color: theme.background
        border.color: theme.colors.selection
        radius: theme.radius
    }

    // Over the button that opened it and clear of the strip that is in, and
    // inside the window however that is made larger or smaller.
    property Item from
    property Item strip
    function openOver(button) {
        from = button
        place()
        open()
    }
    function place() {
        if (!from || !parent)
            return
        const middle = from.mapToItem(parent, from.width / 2, 0).x, top = (strip || from).mapToItem(parent, 0, 0).y
        x = Math.round(Math.max(8, Math.min(middle - implicitWidth / 2, parent.width - implicitWidth - 8)))
        y = Math.round(Math.max(8, Math.min(top - implicitHeight - 8, parent.height - implicitHeight - 8)))
    }
    Connections {
        target: editor.active ? editor.parent : null
        // The button is moved after the window has its new size.
        function onWidthChanged() { Qt.callLater(editor.place) }
        function onHeightChanged() { Qt.callLater(editor.place) }
    }

    function pull(which, x, y) {
        if (!active || frames.length === 0)
            return
        const now = numbers.slice()
        now[2 * which] = Math.max(0, Math.min(1, x))
        now[2 * which + 1] = y
        pulled = now
        pulling = true
        backend.previewKeyEase(frames, shownEase)
    }
    function letGo() {
        if (!pulling)
            return
        backend.commitKeyEase()
        pulling = false
        first.stop()
        second.stop()
    }
    function putBack() {
        if (!pulling)
            return
        backend.cancelKeyEase()
        pulling = false
        first.stop()
        second.stop()
    }

    // A handle: pulled with the pointer, or with the arrows once Tab is on it.
    component Handle: Item {
        id: handle
        // The window reads this to keep its single keys off.
        readonly property bool holdsKeys: true
        // 0 for the one of the key left, 1 for that of the key reached.
        required property int which
        readonly property real along: editor.numbers[2 * which]
        readonly property real up: editor.numbers[2 * which + 1]
        // Where the pointer took hold, and the numbers then; pulling is over
        // for this press once Escape has put it back.
        property bool held: false
        property point start
        property var before: [0, 0]
        function stop() { held = false }

        // To two decimals, which is finer than a pixel here and stays short
        // in the file. One that isn't moved keeps what it had.
        function rounded(number, was) { return number === was ? was : Math.round(number * 100) / 100 }
        function moveTo(x, y) { editor.pull(which, rounded(x, along), rounded(y, up)) }

        // One that is far out waits at the edge.
        x: Math.max(0, Math.min(plot.width, plot.xAt(along))) - width / 2
        y: Math.max(0, Math.min(plot.height, plot.yAt(up))) - height / 2
        width: 22
        height: 22
        z: activeFocus ? 2 : 1
        activeFocusOnTab: true
        Accessible.role: Accessible.Slider
        Accessible.focusable: true
        Accessible.name: (which === 0 ? qsTr("First handle: %1 of the time, %2 of the way")
                                      : qsTr("Second handle: %1 of the time, %2 of the way")).arg(along).arg(up)

        Rectangle {
            anchors.centerIn: parent
            width: handle.activeFocus ? 14 : 11
            height: width
            radius: width / 2
            color: theme.accent
            border.width: handle.activeFocus ? 2 : 1
            border.color: handle.activeFocus ? theme.foreground : theme.background
        }
        MouseArea {
            anchors.fill: parent
            preventStealing: true
            cursorShape: Qt.PointingHandCursor
            onPressed: mouse => {
                handle.forceActiveFocus()
                handle.start = mapToItem(plot, mouse.x, mouse.y)
                handle.before = [handle.along, handle.up]
                handle.held = true
            }
            onPositionChanged: mouse => {
                if (!handle.held)
                    return
                const now = mapToItem(plot, mouse.x, mouse.y)
                handle.moveTo(handle.before[0] + (now.x - handle.start.x) / plot.unit, handle.before[1] - (now.y - handle.start.y) / plot.unit)
            }
            onReleased: {
                handle.held = false
                editor.letGo()
            }
            onCanceled: {
                handle.held = false
                editor.putBack()
            }
        }
        // An arrow held down is one pull, let go with the key.
        Keys.onPressed: event => {
            const step = event.modifiers & Qt.ShiftModifier ? 0.1 : 0.01
            const way = { [Qt.Key_Left]: [-step, 0], [Qt.Key_Right]: [step, 0], [Qt.Key_Up]: [0, step], [Qt.Key_Down]: [0, -step] }[event.key]
            if (!way)
                return
            event.accepted = true
            // Put back with Escape while the key was down.
            if (held || (event.isAutoRepeat && !editor.pulling))
                return
            moveTo(along + way[0], up + way[1])
        }
        Keys.onReleased: event => {
            if (!event.isAutoRepeat && !held && [Qt.Key_Left, Qt.Key_Right, Qt.Key_Up, Qt.Key_Down].includes(event.key)) {
                event.accepted = true
                editor.letGo()
            }
        }
        onActiveFocusChanged: if (!activeFocus && !held) editor.letGo()
    }

    contentItem: ColumnLayout {
        spacing: 8
        LayoutMirroring.enabled: editor.rightToLeft
        LayoutMirroring.childrenInherit: true

        // Time runs to the right in every language.
        Item {
            id: plot
            objectName: "curvePlot"
            Layout.alignment: Qt.AlignHCenter
            Layout.margins: 8
            implicitWidth: 224
            implicitHeight: 224
            LayoutMirroring.enabled: false
            LayoutMirroring.childrenInherit: true

            // How far down and up it shows: the square with room to pull, and
            // more when the curve goes farther. It holds still during a pull.
            property real low: -0.3
            property real high: 1.3
            readonly property real unit: height / (high - low)
            function xAt(along) { return width / 2 + (along - 0.5) * unit }
            function yAt(up) { return (high - up) * unit }
            function fit() {
                if (editor.pulling)
                    return
                const ups = editor.curve.points.map(one => one.y).concat([editor.numbers[1], editor.numbers[3]])
                low = Math.max(-2, Math.min(-0.3, Math.min(...ups) - 0.1))
                high = Math.min(3, Math.max(1.3, Math.max(...ups) + 0.1))
            }
            Component.onCompleted: fit()
            Connections {
                target: editor
                function onCurveChanged() { plot.fit() }
                function onPullingChanged() { plot.fit() }
            }

            // The square from the one key to the next.
            Rectangle {
                x: Math.round(plot.xAt(0))
                y: Math.round(plot.yAt(1))
                width: Math.round(plot.unit)
                height: width
                color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.05)
                border.width: 1
                border.color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.25)
            }
            Shape {
                anchors.fill: parent
                clip: true
                preferredRendererType: Shape.CurveRenderer
                ShapePath {
                    strokeColor: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.5)
                    strokeWidth: 1
                    fillColor: "transparent"
                    PathMove { x: plot.xAt(0); y: plot.yAt(0) }
                    PathLine { x: plot.xAt(first.along); y: plot.yAt(first.up) }
                    PathMove { x: plot.xAt(1); y: plot.yAt(1) }
                    PathLine { x: plot.xAt(second.along); y: plot.yAt(second.up) }
                }
                ShapePath {
                    strokeColor: theme.foreground
                    strokeWidth: 2
                    fillColor: "transparent"
                    joinStyle: ShapePath.RoundJoin
                    capStyle: ShapePath.RoundCap
                    PathPolyline { path: editor.curve.points.map(one => Qt.point(plot.xAt(one.x), plot.yAt(one.y))) }
                }
            }
            Handle { id: first; objectName: "curveHandle1"; which: 0 }
            Handle { id: second; objectName: "curveHandle2"; which: 1 }
        }

        Label {
            objectName: "curveName"
            Layout.fillWidth: true
            Layout.preferredWidth: 0
            horizontalAlignment: Text.AlignHCenter
            elide: Text.ElideRight
            font.pixelSize: 12
            text: {
                const named = editor.ready.find(one => one.ease === editor.shownEase)
                return named ? named.tip : editor.shownEase === "" ? qsTr("The keys go on in different ways") : editor.numbers.join(", ")
            }
        }

        RowLayout {
            Layout.alignment: Qt.AlignHCenter
            spacing: 2
            Repeater {
                model: editor.ready
                delegate: MarkButton {
                    required property var modelData
                    objectName: "curveReady-" + modelData.ease
                    implicitWidth: 22
                    glyph: modelData.ease
                    tip: modelData.tip
                    on: editor.shownEase === modelData.ease
                    onClicked: backend.setKeyEase(editor.frames, modelData.ease)
                }
            }
        }
    }
}
