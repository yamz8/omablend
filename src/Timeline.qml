import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The timeline strip along the bottom of the window: play and loop, the
// current frame, the keys' ease and delete on the left; the ruler in the
// middle, where a press scrubs and the key markers below the numbers select
// and drag; the frame range and the frame rate on the right. It owns no
// scene state: it shows what its properties say and reports what the user
// asks for through its signals, so the window decides what each one does.
Item {
    id: timeline

    // The frame range, the frame rate and the frame shown.
    property int first: 1
    property int last: 250
    property int fps: 24
    property int frame: 1
    property bool playing: false
    property bool loop: true
    // Frames with a key on the selected objects, frames with a key only on
    // others (drawn dimmer, not selectable), and the keys selected here.
    property var keys: []
    property var otherKeys: []
    property var selectedKeys: []
    // The selected keys' ease when they share one ("smooth", "through" and so
    // on), lighting its button; "" when they differ or none is chosen.
    property string ease: ""
    // What each is called, and, for the status line, the one pointed at or
    // the selected keys' own: eight small curves say little by themselves.
    readonly property var eases: [
        { ease: "constant", tip: qsTr("Constant") },
        { ease: "linear", tip: qsTr("Linear") },
        { ease: "smooth", tip: qsTr("Smooth") },
        { ease: "through", tip: qsTr("Through, without stopping at the key") },
        { ease: "easeIn", tip: qsTr("Slow start") },
        { ease: "easeOut", tip: qsTr("Slow end") },
        { ease: "overshoot", tip: qsTr("Overshoot") },
        { ease: "bounce", tip: qsTr("Bounce") }
    ]
    // One that none of the buttons gives, as only an agent does so far: a curve
    // by its numbers, "[0.3, 0, 0.1, 1]", or a name with no button. It has a
    // button of its own while it is chosen, which shows it and does nothing.
    readonly property bool ownEase: hasSelectedKeys && ease !== "" && !eases.some(one => one.ease === ease)
    readonly property var otherEases: ({
        anticipate: qsTr("Draws back first"),
        anticipateOvershoot: qsTr("Draws back first, then overshoots"),
        elastic: qsTr("Swings past and back")
    })
    readonly property string ownTip: otherEases[ease] || qsTr("A curve of its own: %1").arg(ease.replace(/[\[\]]/g, ""))
    property string easePointed: ""
    readonly property string easeHint: {
        const shown = easePointed !== "" ? easePointed : hasSelectedKeys ? ease : ""
        if (ownEase && shown === ease)
            return qsTr("Between keys: %1").arg(ownTip)
        const found = eases.find(one => one.ease === shown)
        return found ? qsTr("Between keys: %1").arg(found.tip) : ""
    }
    // Where the keyboard goes when a field or a button is done with it.
    property Item keyHome

    signal frameRequested(int frame)
    signal playToggled()
    signal loopToggled()
    signal rangeEdited(int first, int last)
    signal fpsEdited(int fps)
    signal keySelectionRequested(var frames)
    signal keysMoveRequested(int delta, bool copy)
    signal keysDeleteRequested()
    signal easeRequested(string ease)
    signal retimeRequested()

    implicitHeight: 72
    // The built-in `enabled` turns every control and the ruler off; this
    // makes it show.
    opacity: enabled ? 1 : 0.45

    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
    readonly property bool hasSelectedKeys: (selectedKeys || []).length > 0

    // Frame and ruler coordinates, in this item's own coordinates. Time runs
    // left to right in every language, so these never mirror.
    function xOf(frame) { return ruler.mapToItem(timeline, ruler.xAt(frame), 0).x }
    function frameAt(x) { return ruler.frameAtX(ruler.mapFromItem(timeline, x, 0).x) }

    // Frame numbers in the user's digits but without a group separator: a
    // frame is a count, and "100.000" would read as a decimal in Danish.
    function label(number, language) {
        void language
        return Number(number).toLocaleString(Qt.locale(), "f", 0).split(Qt.locale().groupSeparator).join("")
    }

    // The user's locale first, then plain digits; NaN for anything else.
    function parse(text) {
        const trimmed = text.trim()
        if (trimmed === "")
            return NaN
        let number = NaN
        try {
            number = Number.fromLocaleString(Qt.locale(), trimmed)
        } catch (error) {
            number = Number(trimmed)
        }
        return isFinite(number) ? Math.round(number) : NaN
    }

    function contains(list, frame) {
        for (const k of list || [])
            if (Number(k) === frame)
                return true
        return false
    }

    // Hands the keyboard back: to keyHome, or with none, out of whichever
    // of this strip's controls has it.
    function release() {
        if (keyHome) {
            keyHome.forceActiveFocus()
            return
        }
        const holder = Window.activeFocusItem
        for (let item = holder; item; item = item.parent)
            if (item === timeline) {
                holder.focus = false
                return
            }
    }

    Rectangle {
        anchors.fill: parent
        color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.03)
    }
    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: 1
        color: theme.colors.selection
    }

    // A small square button with a drawn icon, reached by Tab alone: a click
    // leaves the keyboard where it was, or hands it back from a field. Not
    // checkable, so `on` stays bound to the property it shows.
    component IconButton: Button {
        id: button
        // The window reads this to keep its single keys off.
        readonly property bool holdsKeys: true
        property string glyph: ""
        property bool on: false
        property string tip

        focusPolicy: Qt.TabFocus
        implicitWidth: 26
        implicitHeight: 26
        // Material pads its buttons on each side by name, which a plain
        // `padding` doesn't reach; that leaves the icon no room at all.
        leftPadding: 0
        rightPadding: 0
        topPadding: 0
        bottomPadding: 0
        topInset: 0
        bottomInset: 0
        leftInset: 0
        rightInset: 0
        Accessible.name: tip
        ToolTip.text: tip
        ToolTip.visible: hovered && tip !== ""
        ToolTip.delay: 600
        contentItem: Canvas {
            id: drawing
            readonly property color ink: !button.enabled ? timeline.muted
                                       : button.on ? theme.accentForeground : theme.foreground
            onInkChanged: requestPaint()
            onWidthChanged: requestPaint()
            onHeightChanged: requestPaint()
            Connections {
                target: button
                function onGlyphChanged() { drawing.requestPaint() }
            }
            onPaint: {
                const g = getContext("2d")
                const w = width, h = height
                g.reset()
                g.strokeStyle = ink
                g.fillStyle = ink
                g.lineWidth = 1.5
                g.lineJoin = "round"
                g.lineCap = "round"
                const cx = w / 2, cy = h / 2
                g.beginPath()
                if (button.glyph === "play") {
                    g.moveTo(cx - 4, cy - 5.5); g.lineTo(cx + 5.5, cy); g.lineTo(cx - 4, cy + 5.5)
                    g.closePath()
                    g.fill()
                } else if (button.glyph === "pause") {
                    g.rect(cx - 4.5, cy - 5, 3, 10)
                    g.rect(cx + 1.5, cy - 5, 3, 10)
                    g.fill()
                } else if (button.glyph === "loop") {
                    // A circle of arrows: an arc and its arrowhead.
                    g.arc(cx, cy, 5.5, -Math.PI * 0.35, Math.PI * 1.45)
                    g.stroke()
                    g.beginPath()
                    const ax = cx + 5.5 * Math.cos(-Math.PI * 0.35), ay = cy + 5.5 * Math.sin(-Math.PI * 0.35)
                    g.moveTo(ax - 3.5, ay - 1.5); g.lineTo(ax + 0.5, ay + 0.5); g.lineTo(ax + 0.5, ay - 4)
                    g.stroke()
                } else if (button.glyph === "constant") {
                    g.moveTo(cx - 6, cy + 4); g.lineTo(cx, cy + 4); g.lineTo(cx, cy - 4); g.lineTo(cx + 6, cy - 4)
                    g.stroke()
                } else if (button.glyph === "linear") {
                    g.moveTo(cx - 6, cy + 4); g.lineTo(cx + 6, cy - 4)
                    g.stroke()
                } else if (button.glyph === "smooth") {
                    g.moveTo(cx - 6, cy + 4)
                    g.bezierCurveTo(cx - 1, cy + 4, cx + 1, cy - 4, cx + 6, cy - 4)
                    g.stroke()
                } else if (button.glyph === "through") {
                    // Past a key on the way, without stopping at it.
                    g.moveTo(cx - 6, cy + 5)
                    g.bezierCurveTo(cx - 3, cy + 4, cx - 3, cy + 1, cx, cy)
                    g.bezierCurveTo(cx + 3, cy - 1, cx + 3, cy - 4, cx + 6, cy - 5)
                    g.stroke()
                    g.beginPath()
                    g.arc(cx, cy, 2, 0, Math.PI * 2)
                    g.fill()
                } else if (button.glyph === "easeIn") {
                    g.moveTo(cx - 6, cy + 4)
                    g.quadraticCurveTo(cx + 2, cy + 4, cx + 6, cy - 4)
                    g.stroke()
                } else if (button.glyph === "easeOut") {
                    g.moveTo(cx - 6, cy + 4)
                    g.quadraticCurveTo(cx - 2, cy - 4, cx + 6, cy - 4)
                    g.stroke()
                } else if (button.glyph === "overshoot") {
                    g.moveTo(cx - 6, cy + 5)
                    g.bezierCurveTo(cx - 2, cy - 9, cx + 1, cy - 6, cx + 6, cy - 2)
                    g.stroke()
                } else if (button.glyph === "bounce") {
                    g.moveTo(cx - 6, cy + 5)
                    g.quadraticCurveTo(cx - 3, cy + 4, cx - 2, cy - 4)
                    g.quadraticCurveTo(cx + 0.5, cy + 3, cx + 3, cy - 4)
                    g.quadraticCurveTo(cx + 4.5, cy - 1, cx + 6, cy - 4)
                    g.stroke()
                } else if (button.glyph === "anticipate") {
                    g.moveTo(cx - 6, cy + 2)
                    g.bezierCurveTo(cx - 1, cy + 6, cx + 2, cy + 9, cx + 6, cy - 5)
                    g.stroke()
                } else if (button.glyph === "anticipateOvershoot") {
                    g.moveTo(cx - 6, cy + 3)
                    g.bezierCurveTo(cx, cy + 13, cx, cy - 13, cx + 6, cy - 3)
                    g.stroke()
                } else if (button.glyph === "elastic") {
                    g.moveTo(cx - 6, cy + 5)
                    g.bezierCurveTo(cx - 4, cy - 10, cx - 2.5, cy - 6, cx - 1, cy - 1)
                    g.bezierCurveTo(cx + 0.5, cy + 2, cx + 1.5, cy - 4, cx + 3, cy - 3)
                    g.lineTo(cx + 6, cy - 2.5)
                    g.stroke()
                } else if (button.glyph.startsWith("[")) {
                    // The curve itself, made as low as it takes to be seen whole.
                    const [x1, y1, x2, y2] = JSON.parse(button.glyph)
                    const at = (a, b, s) => 3 * (1 - s) * (1 - s) * s * a + 3 * (1 - s) * s * s * b + s * s * s
                    const spots = []
                    for (let i = 0; i <= 24; ++i)
                        spots.push([at(x1, x2, i / 24), at(y1, y2, i / 24)])
                    const low = Math.min(...spots.map(one => one[1])), high = Math.max(...spots.map(one => one[1]))
                    spots.forEach((one, i) => {
                        const x = cx - 6 + 12 * one[0], y = cy + 5 - 10 * (one[1] - low) / (high - low)
                        i === 0 ? g.moveTo(x, y) : g.lineTo(x, y)
                    })
                    g.stroke()
                } else if (button.glyph === "retime") {
                    // Two frames with the time between them pulled out.
                    g.moveTo(cx - 6, cy - 5); g.lineTo(cx - 6, cy + 5)
                    g.moveTo(cx + 6, cy - 5); g.lineTo(cx + 6, cy + 5)
                    g.moveTo(cx - 3.5, cy); g.lineTo(cx + 3.5, cy)
                    g.moveTo(cx - 1.5, cy - 2); g.lineTo(cx - 3.5, cy); g.lineTo(cx - 1.5, cy + 2)
                    g.moveTo(cx + 1.5, cy - 2); g.lineTo(cx + 3.5, cy); g.lineTo(cx + 1.5, cy + 2)
                    g.stroke()
                } else if (button.glyph === "delete") {
                    // A key's diamond, struck through.
                    g.moveTo(cx, cy - 5); g.lineTo(cx + 5, cy); g.lineTo(cx, cy + 5); g.lineTo(cx - 5, cy)
                    g.closePath()
                    g.stroke()
                    g.beginPath()
                    g.moveTo(cx - 6, cy + 6); g.lineTo(cx + 6, cy - 6)
                    g.stroke()
                }
            }
        }
        background: Rectangle {
            radius: Math.min(4, theme.radius)
            color: button.on ? theme.accent
                : Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, button.down ? 0.14 : 0.06)
            border.width: 1
            border.color: button.activeFocus ? theme.accent : theme.colors.selection
        }
        onClicked: {
            if (!activeFocus)
                timeline.release()
        }
        Keys.onReturnPressed: clicked()
        Keys.onEnterPressed: clicked()
        Keys.onEscapePressed: timeline.release()
    }

    // A whole number between minimum and maximum. It shows `value` while it
    // doesn't have the keyboard; Return or leaving it hands a changed text,
    // clamped, to `committed`; Up and Down nudge what is typed; Escape puts
    // the old text back.
    component NumberField: TextField {
        id: field
        property int value
        property int minimum: 0
        property int maximum: 2147483647
        property string startText
        signal committed(int number)

        implicitWidth: 54
        implicitHeight: 26
        topPadding: 2
        bottomPadding: 2
        leftPadding: 6
        rightPadding: 6
        font.pixelSize: 12
        horizontalAlignment: TextInput.AlignHCenter
        verticalAlignment: TextInput.AlignVCenter
        inputMethodHints: Qt.ImhFormattedNumbersOnly
        selectByMouse: true
        color: theme.foreground
        selectionColor: theme.accent
        selectedTextColor: theme.accentForeground
        background: Rectangle {
            radius: Math.min(4, theme.radius)
            color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.06)
            border.width: 1
            border.color: field.activeFocus ? theme.accent : theme.colors.selection
        }

        readonly property string shown: timeline.label(value, translator.language)
        Component.onCompleted: text = shown
        onShownChanged: if (!activeFocus) text = shown
        onActiveFocusChanged: {
            if (activeFocus) {
                startText = text
                selectAll()
            } else {
                finish()
                text = shown
            }
        }
        onEditingFinished: finish()
        onAccepted: timeline.release()
        Keys.onEscapePressed: {
            text = startText
            timeline.release()
        }
        Keys.onUpPressed: nudge(1)
        Keys.onDownPressed: nudge(-1)

        function clamped(number) { return Math.max(minimum, Math.min(maximum, number)) }
        function nudge(direction) {
            const typed = timeline.parse(text)
            text = timeline.label(clamped((isNaN(typed) ? value : typed) + direction), translator.language)
        }
        function finish() {
            if (text === startText)
                return
            const typed = timeline.parse(text)
            startText = text
            if (!isNaN(typed))
                committed(clamped(typed))
        }
    }

    component Caption: Label {
        font.pixelSize: 12
        color: timeline.muted
    }

    // Right-to-left languages mirror the blocks around the ruler, not the
    // ruler itself.
    RowLayout {
        id: row
        anchors.fill: parent
        anchors.leftMargin: 10
        anchors.rightMargin: 10
        anchors.topMargin: 8
        anchors.bottomMargin: 8
        spacing: 12

        ColumnLayout {
            Layout.alignment: Qt.AlignVCenter
            Layout.fillWidth: false
            spacing: 4

            RowLayout {
                spacing: 4
                IconButton {
                    objectName: "timelinePlay"
                    glyph: timeline.playing ? "pause" : "play"
                    tip: timeline.playing ? qsTr("Pause") : qsTr("Play")
                    onClicked: timeline.playToggled()
                }
                IconButton {
                    objectName: "timelineLoop"
                    glyph: "loop"
                    on: timeline.loop
                    tip: qsTr("Loop")
                    onClicked: timeline.loopToggled()
                }
                NumberField {
                    objectName: "timelineFrame"
                    Layout.fillWidth: true
                    value: timeline.frame
                    minimum: timeline.first
                    maximum: Math.max(timeline.first, timeline.last)
                    onCommitted: number => timeline.frameRequested(number)
                }
                IconButton {
                    objectName: "timelineRetime"
                    glyph: "retime"
                    tip: qsTr("Retime")
                    onClicked: timeline.retimeRequested()
                }
                IconButton {
                    objectName: "timelineDeleteKeys"
                    glyph: "delete"
                    tip: qsTr("Delete the selected keys")
                    enabled: timeline.hasSelectedKeys
                    onClicked: timeline.keysDeleteRequested()
                }
            }

            // How the selected keys go on to the next, narrower so that a small
            // window has room for the ruler.
            RowLayout {
                spacing: 2
                Repeater {
                    id: easeButtons
                    model: timeline.eases
                    delegate: IconButton {
                        required property var modelData
                        objectName: "timelineEase-" + modelData.ease
                        // Narrower beside a ninth, so that the ruler stays where
                        // it is as a key is pressed to be dragged.
                        implicitWidth: timeline.ownEase ? 17 : 20
                        glyph: modelData.ease
                        tip: modelData.tip
                        enabled: timeline.hasSelectedKeys
                        on: timeline.hasSelectedKeys && timeline.ease === modelData.ease
                        onClicked: timeline.easeRequested(modelData.ease)
                        onHoveredChanged: timeline.easePointed = hovered ? modelData.ease
                            : timeline.easePointed === modelData.ease ? "" : timeline.easePointed
                    }
                }
                IconButton {
                    objectName: "timelineEase-own"
                    visible: timeline.ownEase
                    implicitWidth: 17
                    glyph: timeline.ownEase ? timeline.ease : ""
                    tip: timeline.ownEase ? timeline.ownTip : ""
                    on: true
                }
            }
        }

        Item {
            id: ruler
            objectName: "timelineRuler"
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumWidth: 80
            LayoutMirroring.enabled: false
            LayoutMirroring.childrenInherit: true

            // The numbers' band, where a press scrubs, and below it the keys'.
            readonly property real scrubHeight: 24
            readonly property real laneTop: scrubHeight + 2
            readonly property int span: Math.max(1, timeline.last - timeline.first)
            // Room at each end for half the widest number, so a label or the
            // playhead's box at the first or last frame is never cut.
            readonly property real pad: Math.ceil(widest.advanceWidth / 2) + 6
            readonly property real perFrame: Math.max(1, width - 2 * pad) / span

            function xAt(frame) { return pad + (frame - timeline.first) * perFrame }
            function frameAtX(x) {
                const frame = timeline.first + Math.round((x - pad) / perFrame)
                return Math.max(timeline.first, Math.min(Math.max(timeline.first, timeline.last), frame))
            }

            // The widest number the range can show: as many digits as its
            // longest end, in the widest digit.
            TextMetrics {
                id: widest
                font.pixelSize: 11
                text: timeline.label(Number("8".repeat(String(Math.max(Math.abs(timeline.first), Math.abs(timeline.last))).length)),
                                     translator.language)
            }

            // A labelled frame every labelStep frames, 1, 2 or 5 times a power
            // of ten, the first far enough apart that no two numbers touch.
            readonly property int labelStep: niceStep((widest.advanceWidth + 14) / perFrame)
            // Finer ticks between, as many as stay a few pixels apart.
            readonly property int tickStep: {
                for (const parts of [10, 5, 2]) {
                    const step = labelStep / parts
                    if (Number.isInteger(step) && step * perFrame >= 6)
                        return step
                }
                return labelStep
            }
            function niceStep(frames) {
                for (let power = 1; ; power *= 10)
                    for (const m of [1, 2, 5])
                        if (m * power >= frames)
                            return m * power
            }
            function stepsIn(step) {
                return Math.max(0, Math.floor(timeline.last / step) - Math.ceil(timeline.first / step) + 1)
            }

            // The keys' lane.
            Rectangle {
                x: 0
                y: ruler.laneTop
                width: ruler.width
                height: ruler.height - y
                radius: Math.min(4, theme.radius)
                color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.04)
                border.width: 1
                border.color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.08)
            }

            Repeater {
                model: ruler.stepsIn(ruler.tickStep)
                delegate: Rectangle {
                    required property int index
                    readonly property int at: (Math.ceil(timeline.first / ruler.tickStep) + index) * ruler.tickStep
                    readonly property bool major: at % ruler.labelStep === 0
                    x: Math.round(ruler.xAt(at))
                    y: major ? 15 : 19
                    width: 1
                    height: major ? ruler.height - y : ruler.scrubHeight - y
                    color: major ? Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.14)
                                 : Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.22)
                }
            }
            Repeater {
                model: ruler.stepsIn(ruler.labelStep)
                delegate: Text {
                    required property int index
                    readonly property int at: (Math.ceil(timeline.first / ruler.labelStep) + index) * ruler.labelStep
                    objectName: "rulerLabel"
                    x: Math.round(ruler.xAt(at) - width / 2)
                    y: 0
                    text: timeline.label(at, translator.language)
                    font.pixelSize: 11
                    color: timeline.muted
                    // A number half under the playhead's box would read as
                    // part of it.
                    visible: !playhead.visible
                             || Math.abs(ruler.xAt(at) - playhead.x) >= (width + handle.width) / 2 + 3
                }
            }

            // Keys on other objects, behind and dimmer, then the selected
            // objects' own. While keys are dragged they show where they
            // would land, over a ghost of where they are.
            Repeater {
                model: (timeline.otherKeys || []).map(Number)
                    .filter(k => k >= timeline.first && k <= timeline.last && !timeline.contains(timeline.keys, k))
                delegate: Rectangle {
                    required property int modelData
                    objectName: "otherKeyMarker"
                    readonly property int frame: modelData
                    x: ruler.xAt(frame) - width / 2
                    y: ruler.laneTop + (ruler.height - ruler.laneTop) / 2 - height / 2
                    width: 7
                    height: 7
                    rotation: 45
                    antialiasing: true
                    color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.3)
                }
            }
            Repeater {
                model: (timeline.keys || []).map(Number)
                    .filter((k, i, all) => k >= timeline.first && k <= timeline.last && all.indexOf(k) === i)
                delegate: Item {
                    id: marker
                    required property int modelData
                    objectName: "keyMarker"
                    readonly property int frame: modelData
                    readonly property bool selected: timeline.contains(timeline.selectedKeys, frame)
                    readonly property bool moving: ruler.dragging && timeline.contains(ruler.dragSet, frame)
                    x: ruler.xAt(frame + (moving ? ruler.dragDelta : 0)) - width / 2
                    y: ruler.laneTop + (ruler.height - ruler.laneTop) / 2 - height / 2
                    width: 10
                    height: 10
                    z: selected ? 2 : 1

                    Rectangle {
                        visible: marker.moving
                        x: ruler.xAt(marker.frame) - width / 2 - marker.x
                        width: 10
                        height: 10
                        rotation: 45
                        antialiasing: true
                        color: "transparent"
                        border.width: 1
                        border.color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.4)
                    }
                    Rectangle {
                        anchors.fill: parent
                        rotation: 45
                        antialiasing: true
                        color: marker.selected || marker.moving ? theme.accent : theme.foreground
                        border.width: 1
                        border.color: theme.background
                    }
                }
            }

            // How far a drag moves the keys, by the pointer.
            Label {
                visible: ruler.dragging
                x: Math.max(0, Math.min(ruler.width - width, ruler.pointerX + 8))
                y: ruler.laneTop - height - 1
                text: (ruler.dragDelta > 0 ? "+" : "") + timeline.label(ruler.dragDelta, translator.language)
                font.pixelSize: 11
                color: theme.accent
            }

            // The playhead: a line through the ruler under a box with the
            // frame's number; the ruler's numbers beside it make way.
            Item {
                id: playhead
                objectName: "playhead"
                visible: timeline.frame >= timeline.first && timeline.frame <= timeline.last
                x: Math.round(ruler.xAt(timeline.frame))
                y: 0
                width: 1
                height: ruler.height
                z: 3

                Rectangle {
                    x: 0
                    y: 0
                    width: 1
                    height: parent.height
                    color: theme.accent
                }
                Rectangle {
                    id: handle
                    objectName: "playheadHandle"
                    x: -width / 2 + 0.5
                    y: 0
                    width: Math.max(18, current.implicitWidth + 8)
                    height: 16
                    radius: Math.min(3, theme.radius)
                    color: theme.accent
                    Text {
                        id: current
                        anchors.centerIn: parent
                        text: timeline.label(timeline.frame, translator.language)
                        font.pixelSize: 11
                        font.bold: true
                        color: theme.accentForeground
                    }
                }
            }

            // A press in the numbers' band scrubs, live while dragging. In the
            // keys' lane it selects the key under it (Shift adds or, on a
            // selected key, takes away) and dragging moves the selected keys
            // by whole frames, reported once on release, copied with Ctrl
            // held then; a press on no key clears the selection.
            property string gesture: ""
            property int lastScrub: -1
            property int pressKey: -1
            property bool pressShift: false
            property bool pressWasSelected: false
            property real pressX: 0
            property real pointerX: 0
            property bool dragging: false
            property int dragDelta: 0
            property var dragSet: []

            function keyNear(x) {
                let best = null, distance = 7
                for (const k of (timeline.keys || []).map(Number)) {
                    if (k < timeline.first || k > timeline.last)
                        continue
                    const d = Math.abs(xAt(k) - x)
                    if (d <= distance) {
                        best = k
                        distance = d
                    }
                }
                return best
            }
            function scrubTo(x) {
                const frame = frameAtX(x)
                if (frame !== lastScrub) {
                    lastScrub = frame
                    timeline.frameRequested(frame)
                }
            }
            // Keys never move before frame 0.
            function clampedDelta(delta) {
                let lowest = Infinity
                for (const k of dragSet)
                    lowest = Math.min(lowest, Number(k))
                return lowest === Infinity ? delta : Math.max(-lowest, delta)
            }
            function reset() {
                gesture = ""
                dragging = false
                dragDelta = 0
                dragSet = []
                pressKey = -1
            }

            MouseArea {
                anchors.fill: parent
                preventStealing: true
                onPressed: mouse => {
                    timeline.release()
                    ruler.pointerX = mouse.x
                    if (mouse.y < ruler.scrubHeight) {
                        ruler.gesture = "scrub"
                        ruler.lastScrub = -1
                        ruler.scrubTo(mouse.x)
                        return
                    }
                    const key = ruler.keyNear(mouse.x)
                    if (key === null) {
                        ruler.gesture = ""
                        timeline.keySelectionRequested([])
                        return
                    }
                    const selected = (timeline.selectedKeys || []).map(Number)
                    ruler.gesture = "key"
                    ruler.pressKey = key
                    ruler.pressX = mouse.x
                    ruler.pressShift = (mouse.modifiers & Qt.ShiftModifier) !== 0
                    ruler.pressWasSelected = selected.includes(key)
                    if (ruler.pressWasSelected) {
                        ruler.dragSet = selected
                    } else {
                        ruler.dragSet = ruler.pressShift ? selected.concat([key]) : [key]
                        timeline.keySelectionRequested(ruler.dragSet)
                    }
                }
                onPositionChanged: mouse => {
                    ruler.pointerX = mouse.x
                    if (ruler.gesture === "scrub") {
                        ruler.scrubTo(mouse.x)
                    } else if (ruler.gesture === "key") {
                        if (!ruler.dragging && Math.abs(mouse.x - ruler.pressX) < 4)
                            return
                        ruler.dragging = true
                        ruler.dragDelta = ruler.clampedDelta(Math.round((mouse.x - ruler.pressX) / ruler.perFrame))
                    }
                }
                onReleased: mouse => {
                    if (ruler.gesture === "key") {
                        if (ruler.dragging) {
                            if (ruler.dragDelta !== 0)
                                timeline.keysMoveRequested(ruler.dragDelta, (mouse.modifiers & Qt.ControlModifier) !== 0)
                        } else if (ruler.pressWasSelected) {
                            // A click, not a drag, on a selected key: Shift
                            // takes it out, otherwise it becomes the only one.
                            const selected = (timeline.selectedKeys || []).map(Number)
                            if (ruler.pressShift)
                                timeline.keySelectionRequested(selected.filter(k => k !== ruler.pressKey))
                            else if (selected.length > 1)
                                timeline.keySelectionRequested([ruler.pressKey])
                        }
                    }
                    ruler.reset()
                }
                onCanceled: ruler.reset()
            }
        }

        GridLayout {
            id: fields
            Layout.alignment: Qt.AlignVCenter
            columns: 4
            rowSpacing: 4
            columnSpacing: 6

            Caption { text: qsTr("Start") }
            NumberField {
                objectName: "timelineFirst"
                value: timeline.first
                minimum: 0
                // A start past the end takes the end along.
                onCommitted: number => timeline.rangeEdited(number, Math.max(number, timeline.last))
            }
            Caption { text: qsTr("End") }
            NumberField {
                objectName: "timelineLast"
                value: timeline.last
                minimum: timeline.first
                onCommitted: number => timeline.rangeEdited(timeline.first, number)
            }
            Caption { text: qsTr("FPS") }
            NumberField {
                objectName: "timelineFps"
                value: timeline.fps
                minimum: 1
                maximum: 120
                onCommitted: number => timeline.fpsEdited(number)
            }
        }
    }
}
