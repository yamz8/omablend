import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import Omablend

// The scene and its variants side by side (V), all seen from one eye that a
// drag in any of them turns. One is chosen with the arrows or a click; what
// it changed is listed beside them, each to be taken or left; Return takes it
// into the scene as one step. See variantboard.h.
Popup {
    id: view

    property bool rightToLeft: false
    property bool canRender: true
    // Says a rule in words; see RuleList.qml.
    property var ruleWords

    // As the help's: from when it starts to open until it starts to close.
    property bool active: false
    onAboutToShow: active = true
    onAboutToHide: active = false
    onClosed: board.close()

    signal took(string name, int ungrounded)

    property int current: 0
    property int row: 0
    // The lasting ids left out of a take, and what the last try came to.
    property var left: ({})
    property var asked: ({})
    readonly property var entry: board.entries[Math.min(current, board.entries.length - 1)] ?? null
    readonly property var items: entry ? entry.items : []
    readonly property var kept: items.filter(item => !left[item.key])
    readonly property bool asking: (asked.both ?? []).length > 0
    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)

    // False when there are none to compare.
    function show() {
        if (board.open() === 0)
            return false
        current = 0
        startOver()
        orbit.reset()
        looked = false
        open()
        frameAll()
        return true
    }
    // All of it in view, whatever the cells' shape, until the person turns
    // the view themself.
    property bool looked: false
    function frameAll() {
        if (active && !looked)
            orbit.frame(board.center, board.radius)
    }
    function startOver() {
        row = 0
        left = ({})
        asked = ({})
    }
    function choose(index) {
        if (index < 0 || index >= board.entries.length || index === current)
            return
        current = index
        startOver()
    }
    function toggle(index) {
        if (index < 0 || index >= items.length)
            return
        const now = Object.assign({}, left)
        now[items[index].key] = !now[items[index].key]
        left = now
        asked = ({})
    }
    function take(prefer) {
        if (!entry || !entry.ready || kept.length === 0 && items.length > 0)
            return
        // All of it is more than all of its objects: the scene's settings too.
        const all = kept.length === items.length
        const name = entry.name
        const result = board.take(Math.min(current, board.entries.length - 1), all ? [] : kept.map(item => item.key), prefer)
        asked = result
        if (result.ok) {
            close()
            took(name, result.ungrounded)
        }
    }

    parent: Overlay.overlay
    x: 0
    y: 0
    width: parent.width
    height: parent.height
    modal: true
    focus: true
    padding: 0
    closePolicy: Popup.CloseOnEscape
    background: Rectangle { color: theme.background }

    Shortcut { sequence: "V"; enabled: view.active; onActivated: view.close() }
    Shortcut { sequence: "Left"; enabled: view.active; onActivated: view.choose(view.current - 1) }
    Shortcut { sequence: "Right"; enabled: view.active; onActivated: view.choose(view.current + 1) }
    Shortcut { sequence: "Up"; enabled: view.active; onActivated: view.row = Math.max(0, view.row - 1) }
    Shortcut { sequence: "Down"; enabled: view.active; onActivated: view.row = Math.min(view.items.length - 1, view.row + 1) }
    Shortcut { sequence: "Space"; enabled: view.active; onActivated: view.toggle(view.row) }
    Shortcut { sequences: ["Return", "Enter"]; enabled: view.active && !view.asking; onActivated: view.take("") }
    Shortcut { sequence: "T"; enabled: view.active && view.asking; onActivated: view.take("variant") }
    Shortcut { sequence: "K"; enabled: view.active && view.asking; onActivated: view.take("scene") }

    VariantBoard {
        id: board
        objectName: "variantBoard"
        scene: backend
        // One that was changed meanwhile is asked about afresh.
        onEntriesChanged: {
            view.asked = ({})
            view.frameAll()
        }
    }
    ChangeWords { id: words }

    OrbitCamera {
        id: orbit
        viewWidth: grid.cellWidth
        viewHeight: grid.cellHeight
        onViewSizeChanged: view.frameAll()
    }

    contentItem: RowLayout {
        spacing: 0
        LayoutMirroring.enabled: view.rightToLeft
        LayoutMirroring.childrenInherit: true

        Item {
            id: grid
            Layout.fillWidth: true
            Layout.fillHeight: true
            // The same in every language, as the viewport is.
            LayoutMirroring.enabled: false
            LayoutMirroring.childrenInherit: true

            readonly property int cells: board.entries.length + 1
            readonly property int columns: cells <= 3 ? cells : Math.ceil(Math.sqrt(cells))
            readonly property int rows: Math.ceil(cells / columns)
            readonly property real cellWidth: width / columns
            readonly property real cellHeight: height / rows

            Repeater {
                model: grid.cells
                delegate: Item {
                    id: cell
                    required property int index
                    // The scene comes first, then the variants.
                    readonly property var entry: index === 0 ? null : board.entries[index - 1] ?? null
                    readonly property bool chosen: index > 0 && index - 1 === view.current
                    objectName: "variantCell" + index
                    x: index % grid.columns * grid.cellWidth
                    y: Math.floor(index / grid.columns) * grid.cellHeight
                    width: grid.cellWidth
                    height: grid.cellHeight

                    Loader {
                        anchors.fill: parent
                        // While it is closed these would follow every change to the scene, unseen.
                        active: view.visible && view.canRender && (cell.index === 0 || cell.entry !== null && cell.entry.ready)
                        sourceComponent: Component {
                            LookScene {
                                objects: cell.index === 0 ? backend : cell.entry?.scene ?? null
                                view: "perspective"
                                eyePosition: orbit.position
                                eyeRotation: orbit.rotation
                                fieldOfView: orbit.fieldOfView
                                clipFar: 2000
                                marks: cell.entry ? cell.entry.items : []
                            }
                        }
                    }
                    Rectangle {
                        anchors.fill: parent
                        color: "transparent"
                        border.width: cell.chosen ? 2 : 1
                        border.color: cell.chosen ? theme.accent : theme.colors.selection
                    }
                    Label {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.margins: 10
                        elide: Text.ElideRight
                        font.bold: true
                        color: cell.chosen ? theme.accent : theme.foreground
                        text: cell.index === 0 ? qsTr("The scene as it is") : cell.entry ? cell.entry.name : ""
                    }
                    Label {
                        anchors.centerIn: parent
                        width: parent.width - 40
                        visible: cell.entry !== null && !cell.entry.ready
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        color: view.muted
                        text: cell.entry && cell.entry.error !== "" ? qsTr("It can't be read") : qsTr("Opening…")
                    }
                    MouseArea {
                        anchors.fill: parent
                        acceptedButtons: Qt.LeftButton | Qt.MiddleButton
                        property point last
                        onPressed: event => {
                            last = Qt.point(event.x, event.y)
                            view.choose(cell.index - 1)
                        }
                        onPositionChanged: event => {
                            view.looked = true
                            if (event.modifiers & Qt.ShiftModifier)
                                orbit.pan(event.x - last.x, event.y - last.y)
                            else
                                orbit.orbit(event.x - last.x, event.y - last.y)
                            last = Qt.point(event.x, event.y)
                        }
                        onWheel: event => {
                            view.looked = true
                            orbit.zoom(event.angleDelta.y / 120)
                        }
                    }
                }
            }
        }

        Rectangle {
            Layout.preferredWidth: 1
            Layout.fillHeight: true
            color: theme.colors.selection
        }

        ColumnLayout {
            Layout.preferredWidth: 280
            Layout.maximumWidth: 280
            Layout.fillHeight: true
            Layout.margins: 12
            spacing: 8

            Label {
                objectName: "variantName"
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                elide: Text.ElideRight
                font.pixelSize: 16
                font.bold: true
                text: view.entry ? view.entry.name : ""
            }
            Label {
                Layout.fillWidth: true
                visible: text !== ""
                horizontalAlignment: Text.AlignLeft
                wrapMode: Text.Wrap
                color: view.muted
                text: view.entry ? view.entry.note : ""
            }
            Label {
                Layout.fillWidth: true
                visible: board.more > 0
                horizontalAlignment: Text.AlignLeft
                wrapMode: Text.Wrap
                font.pixelSize: 12
                color: view.muted
                text: qsTr("%Ln more variants aren't shown", "", board.more)
            }
            ListView {
                id: list
                objectName: "variantItems"
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                model: view.items
                currentIndex: view.row
                boundsBehavior: Flickable.StopAtBounds
                delegate: Rectangle {
                    id: line
                    required property var modelData
                    required property int index
                    readonly property bool out: view.left[modelData.key] === true
                    width: ListView.view.width
                    height: 28
                    radius: 3
                    color: index === view.row ? theme.colors.selection : "transparent"
                    Rectangle {
                        id: box
                        anchors.left: parent.left
                        anchors.leftMargin: 6
                        anchors.verticalCenter: parent.verticalCenter
                        width: 10
                        height: 10
                        radius: 2
                        border.width: 1
                        border.color: words.colorOf(line.modelData.how)
                        color: line.out ? "transparent" : words.colorOf(line.modelData.how)
                    }
                    Label {
                        id: name
                        anchors.left: box.right
                        anchors.leftMargin: 8
                        anchors.verticalCenter: parent.verticalCenter
                        width: Math.min(implicitWidth, parent.width * 0.5)
                        elide: Text.ElideRight
                        opacity: line.out ? 0.5 : 1
                        text: line.modelData.name
                    }
                    Label {
                        anchors.left: name.right
                        anchors.right: parent.right
                        anchors.leftMargin: 8
                        anchors.rightMargin: 4
                        anchors.verticalCenter: parent.verticalCenter
                        horizontalAlignment: Text.AlignLeft
                        elide: Text.ElideRight
                        font.pixelSize: 12
                        color: view.muted
                        text: words.deeds(line.modelData)
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            view.row = line.index
                            view.toggle(line.index)
                        }
                    }
                }
            }
            Label {
                objectName: "variantAnswer"
                Layout.fillWidth: true
                visible: text !== ""
                horizontalAlignment: Text.AlignLeft
                wrapMode: Text.Wrap
                color: theme.accent
                text: {
                    if (view.asking)
                        return qsTr("Both you and the variant changed: %1. Whose should it be?").arg(view.asked.both.slice(0, 8).join(", "))
                    if ((view.asked.rules ?? []).length > 0)
                        return qsTr("Taking it would break a rule that must hold: %1").arg(
                            backend.rules.filter(rule => view.asked.rules.includes(rule.key)).map(rule => view.ruleWords.says(rule)).join(", "))
                    return view.asked.ok === false ? qsTr("It couldn't be taken") : ""
                }
            }
            RowLayout {
                visible: view.asking
                spacing: 8
                Button {
                    objectName: "variantTheirs"
                    text: qsTr("T  The variant's")
                    onClicked: view.take("variant")
                }
                Button {
                    objectName: "variantMine"
                    text: qsTr("K  Keep mine")
                    onClicked: view.take("scene")
                }
            }
            Button {
                objectName: "variantTake"
                Layout.fillWidth: true
                visible: !view.asking
                highlighted: true
                enabled: view.entry !== null && view.entry.ready && (view.kept.length > 0 || view.items.length === 0)
                text: view.kept.length === view.items.length ? qsTr("Take all of it") : qsTr("Take %Ln objects", "", view.kept.length)
                onClicked: view.take("")
            }
            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                wrapMode: Text.Wrap
                font.pixelSize: 12
                color: view.muted
                text: qsTr("← → choose a variant, ↑ ↓ and Space what to take of it, Return takes it, Escape goes back.")
            }
        }
    }
}
