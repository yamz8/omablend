import QtQuick
import QtQuick.Controls
import Omablend 1.0

// The scene's objects, one row each: a mark for its kind, its name, and an
// eye that hides or shows it. Every selected row is highlighted, and the
// active one also has the accent bar and a bold name. A click selects one
// object; Shift+click or Ctrl+click adds or removes one. A child of another
// object has a quiet hook before its name. A hidden object's
// row is dimmed, and stays selectable. An empty scene says how to start one.
//
// Collections are folders. The arrow opens and closes one, a click selects
// what is in it, a double click names it, its eye hides all in it, and rows
// are dragged into it, or out of it onto what is in none.
ListView {
    id: list

    property Item keyHome

    clip: true
    spacing: 2
    model: ObjectTree {
        id: tree
        scene: backend
    }
    boundsBehavior: Flickable.StopAtBounds
    ScrollBar.vertical: ScrollBar {}

    // The properties below take the height a light's, or a camera's and the
    // render's, need once it is selected, after the row has come into view:
    // it is brought back as the list shrinks.
    readonly property int activeRow: tree.activeRow
    onActiveRowChanged: if (activeRow >= 0) positionViewAtIndex(activeRow, ListView.Contain)
    onHeightChanged: {
        if (backend.selectedId >= 0 && activeRow >= 0 && activeRow < count)
            positionViewAtIndex(activeRow, ListView.Contain)
    }

    signal menuAsked(point at)
    signal folderMenuAsked(string key, point at)

    function step(by) { tree.step(by) }

    // The folder being named, or "".
    property string renaming: ""
    function rename(key) {
        const at = tree.reveal(key)
        if (at < 0)
            return
        positionViewAtIndex(at, ListView.Contain)
        renaming = key
    }

    // What is dragged to a folder: objects by id, or one folder by key.
    property var carriedIds: []
    property string carriedKey: ""
    readonly property bool carrying: carriedIds.length > 0 || carriedKey !== ""
    // The folder it would go in, "" for none; null while over nothing.
    property var target: null
    property real carryY: 0
    function aim(y) {
        carryY = y
        const over = y >= 0 && y <= height ? itemAt(width / 2, y + contentY) : null
        // Below the last row is outside every folder, and so is just past
        // the end of a list that has no room left under it.
        const past = y > contentHeight - (contentY - originY) && y < height + 48
        target = over ? over.itemKey : past ? "" : target !== null && y >= 0 && y <= height ? target : null
    }
    function drop() {
        const key = target
        if (key !== null && carriedKey !== "")
            backend.moveCollection(carriedKey, key)
        else if (key !== null)
            backend.setCollection(carriedIds, key)
        letGo()
    }
    function letGo() {
        carriedIds = []
        carriedKey = ""
        target = null
    }
    // Held near an edge, the list goes on past it.
    Timer {
        interval: 16
        repeat: true
        running: list.carrying && list.contentHeight > list.height && (list.carryY < 20 || list.carryY > list.height - 20)
        onTriggered: {
            const by = list.carryY < 20 ? -6 : 6
            list.contentY = Math.max(list.originY, Math.min(list.contentY + by, list.originY + list.contentHeight - list.height))
            list.aim(list.carryY)
        }
    }

    delegate: Rectangle {
        id: row
        required property int index
        required property int itemId
        required property string itemName
        required property string itemKind
        required property bool itemSelected
        required property bool itemActive
        required property bool itemVisible
        required property int itemParent
        required property int itemDepth
        required property string itemKey
        required property bool itemOpen
        required property int itemCount
        required property bool itemWithheld

        readonly property bool folder: itemKind === "collection"
        readonly property bool shows: itemVisible && !itemWithheld
        readonly property bool targeted: folder && list.carrying && list.target === itemKey && list.carriedKey !== itemKey
        // Deep ones stop going further in, so a name has room.
        readonly property real indent: Math.min(itemDepth, 6) * 14
        objectName: "row" + index
        width: list.width
        height: 32
        radius: Math.min(4, theme.radius)
        border.width: targeted ? 1 : 0
        border.color: theme.accent
        color: itemSelected ? theme.colors.selection : hover.hovered ? Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.06) : "transparent"

        // A bar on the leading edge marks the active object in the accent,
        // which mirroring moves to the right in a right-to-left language.
        Rectangle {
            anchors.left: parent.left
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            anchors.margins: 6
            width: 3
            radius: 1.5
            visible: row.itemActive
            color: theme.accent
        }
        // The folder's arrow, above the row's own click.
        Label {
            id: arrow
            objectName: "arrow" + row.index
            z: 1
            visible: row.folder
            x: LayoutMirroring.enabled ? row.width - width - row.indent : row.indent
            width: 20
            height: parent.height
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            text: row.itemOpen ? "▾" : LayoutMirroring.enabled ? "◂" : "▸"
            color: theme.foreground
            opacity: 0.6
            MouseArea {
                anchors.fill: parent
                cursorShape: Qt.PointingHandCursor
                onClicked: tree.toggle(row.itemKey)
            }
        }
        KindMark {
            id: mark
            anchors.left: parent.left
            anchors.leftMargin: row.indent + (row.folder ? 20 : 16)
            anchors.verticalCenter: parent.verticalCenter
            kind: row.itemKind
            color: row.itemActive ? theme.accent : theme.foreground
            opacity: row.shows ? 1 : 0.4
        }
        // A child has a small hook before its name; the list keeps the
        // scene's order, so the hook only says that it has a parent.
        Label {
            id: link
            objectName: "link" + row.index
            anchors.left: mark.right
            anchors.leftMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            visible: row.itemParent >= 0
            // Pointing the way the row reads, as mirroring turns the row.
            text: LayoutMirroring.enabled ? "↲" : "↳"
            font.pixelSize: 12
            color: theme.foreground
            opacity: 0.4
        }
        Label {
            id: name
            visible: !naming.active
            anchors.left: link.visible ? link.right : mark.right
            anchors.right: held.visible ? held.left : eye.left
            anchors.leftMargin: link.visible ? 4 : 10
            anchors.rightMargin: 6
            anchors.verticalCenter: parent.verticalCenter
            text: row.itemName
            elide: Text.ElideRight
            color: theme.foreground
            font.bold: row.itemActive
            opacity: row.shows ? 1 : 0.45
        }
        Label {
            id: held
            visible: row.folder && !naming.active
            anchors.right: eye.left
            anchors.rightMargin: 6
            anchors.verticalCenter: parent.verticalCenter
            text: row.itemCount
            font.pixelSize: 12
            color: theme.foreground
            opacity: 0.5
        }
        Loader {
            id: naming
            z: 1
            anchors.left: mark.right
            anchors.right: eye.left
            anchors.leftMargin: 6
            anchors.rightMargin: 6
            anchors.verticalCenter: parent.verticalCenter
            active: row.folder && list.renaming === row.itemKey
            sourceComponent: Rectangle {
                implicitHeight: 24
                radius: Math.min(4, theme.radius)
                color: theme.background
                border.color: theme.accent
                TextInput {
                    id: input
                    objectName: "folderName"
                    anchors.fill: parent
                    anchors.margins: 4
                    clip: true
                    text: row.itemName
                    color: theme.foreground
                    selectionColor: theme.accent
                    selectedTextColor: theme.accentForeground
                    selectByMouse: true
                    font: name.font
                    // Once: leaving the field, as Return does too, ends it.
                    function end(keep) {
                        if (list.renaming !== row.itemKey)
                            return
                        const key = row.itemKey, typed = text
                        list.renaming = ""
                        if (list.keyHome)
                            list.keyHome.forceActiveFocus()
                        if (keep)
                            backend.renameCollection(key, typed)
                    }
                    Component.onCompleted: {
                        forceActiveFocus()
                        selectAll()
                    }
                    onAccepted: end(true)
                    onActiveFocusChanged: if (!activeFocus) end(true)
                    Keys.onEscapePressed: end(false)
                }
            }
        }

        HoverHandler {
            id: hover
            cursorShape: Qt.PointingHandCursor
        }
        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            // With no folder to drag to, a drag scrolls the list.
            preventStealing: backend.collections.length > 0
            property real pressedAt: 0
            onPressed: (mouse) => pressedAt = mouse.y
            onPositionChanged: (mouse) => {
                if (!(pressedButtons & Qt.LeftButton) || !preventStealing)
                    return
                if (!list.carrying && Math.abs(mouse.y - pressedAt) > 10) {
                    if (row.folder)
                        list.carriedKey = row.itemKey
                    else
                        list.carriedIds = row.itemSelected ? backend.selectedIds : [row.itemId]
                }
                if (list.carrying)
                    list.aim(mapToItem(list, mouse.x, mouse.y).y)
            }
            onReleased: if (list.carrying) { list.drop(); dropped = true }
            onCanceled: list.letGo()
            // A drag ends with a click on the row it began on.
            property bool dropped: false
            onDoubleClicked: if (row.folder) list.rename(row.itemKey)
            onClicked: (mouse) => {
                if (dropped) {
                    dropped = false
                    return
                }
                // A click in the list ends any typing, so the window's keys
                // work on what was clicked.
                if (list.keyHome)
                    list.keyHome.forceActiveFocus()
                const adds = mouse.modifiers & (Qt.ShiftModifier | Qt.ControlModifier)
                if (mouse.button === Qt.RightButton) {
                    if (!row.folder && !row.itemSelected)
                        backend.select(row.itemId)
                    const at = mapToItem(null, mouse.x, mouse.y)
                    if (row.folder)
                        list.folderMenuAsked(row.itemKey, at)
                    else if (!backend.editing)
                        list.menuAsked(at)
                } else if (row.folder)
                    backend.selectCollection(row.itemKey, !!adds)
                else if (adds)
                    backend.toggleSelected(row.itemId)
                else
                    backend.select(row.itemId)
            }
        }

        // The eye: open while the object shows, shut while it is hidden. It
        // sits above the row's own click, so it never selects.
        Item {
            id: eye
            objectName: "eye" + row.index
            anchors.right: parent.right
            anchors.rightMargin: 6
            anchors.verticalCenter: parent.verticalCenter
            width: 24
            height: 24

            Canvas {
                id: eyeMark
                anchors.centerIn: parent
                width: 16
                height: 16
                // Hidden rows always show their shut eye; shown rows are quieter
                // until hovered or selected, so the list stays calm. Not so
                // quiet that the mark disappears: 0.25 of the foreground was
                // about 2:1 on the panel. 0.7 stays at least 3:1 even on a
                // light theme whose ink is already muted, and the shut eye is
                // fully inked, so the two still read apart. A row its
                // collection hides has no say, and is no fainter than that.
                opacity: row.itemWithheld ? 0.7 : !row.itemVisible ? 1 : (hover.hovered || row.itemSelected) ? 1 : 0.7
                objectName: "eyeMark" + row.index
                readonly property bool open: row.itemVisible
                readonly property color ink: theme.foreground
                onOpenChanged: requestPaint()
                onInkChanged: requestPaint()
                onPaint: {
                    const g = getContext("2d")
                    const w = width, h = height
                    g.reset()
                    g.strokeStyle = ink
                    g.fillStyle = ink
                    g.lineWidth = 1.5
                    g.lineCap = "round"
                    g.beginPath()
                    if (open) {
                        // An almond with its pupil.
                        g.moveTo(w * .06, h * .5)
                        g.quadraticCurveTo(w * .5, h * .02, w * .94, h * .5)
                        g.quadraticCurveTo(w * .5, h * .98, w * .06, h * .5)
                        g.stroke()
                        g.beginPath()
                        g.arc(w / 2, h / 2, w * .14, 0, Math.PI * 2)
                        g.fill()
                    } else {
                        // A closed lid with its lashes.
                        g.moveTo(w * .06, h * .42)
                        g.quadraticCurveTo(w * .5, h * .9, w * .94, h * .42)
                        g.moveTo(w * .5, h * .66); g.lineTo(w * .5, h * .86)
                        g.moveTo(w * .24, h * .6); g.lineTo(w * .14, h * .78)
                        g.moveTo(w * .76, h * .6); g.lineTo(w * .86, h * .78)
                        g.stroke()
                    }
                }
            }
            MouseArea {
                anchors.fill: parent
                cursorShape: row.itemWithheld ? Qt.ArrowCursor : Qt.PointingHandCursor
                onClicked: {
                    if (list.keyHome)
                        list.keyHome.forceActiveFocus()
                    if (row.itemWithheld)
                        return
                    if (row.folder)
                        backend.setCollectionVisible(row.itemKey, !row.itemVisible)
                    else
                        backend.setVisible(row.itemId, !row.itemVisible)
                }
            }
        }
    }

    // Dropped now, what is dragged would be in no folder.
    Rectangle {
        objectName: "outside"
        z: 2
        visible: list.carrying && list.target === ""
        y: Math.min(list.height, list.contentHeight - (list.contentY - list.originY)) - 2
        width: parent.width
        height: 2
        color: theme.accent
    }

    Label {
        objectName: "emptyList"
        anchors.centerIn: parent
        width: parent.width - 32
        visible: list.count === 0
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        text: qsTr("The scene is empty. Press Space to add an object.")
        color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
    }
}
