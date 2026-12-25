import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

// The menu M opens, to put the selection in a collection: a new one, none,
// or one there is. A right click on a folder opens it with what can be done
// with that one. Chosen with Up, Down and Return, a digit, or a click.
Popup {
    id: menu

    property bool rightToLeft: false
    property int current: 0
    property string title
    // Each {text, depth, act}.
    property var entries: []

    // One is to be named in the list.
    signal renameAsked(string key)

    // From the moment it starts to open until it starts to close, as in the
    // add menu.
    property bool active: false
    onAboutToShow: active = true
    onAboutToHide: active = false

    // What was chosen is done once the menu is gone: until then it has the
    // keyboard, which naming a collection takes.
    property Item keyHome
    property var pending: null
    onClosed: {
        const act = pending
        pending = null
        if (keyHome)
            keyHome.forceActiveFocus()
        if (act)
            act()
    }

    parent: Overlay.overlay
    modal: true
    dim: false
    focus: true
    padding: 6
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    background: Rectangle {
        color: theme.background
        border.color: theme.colors.selection
        radius: theme.radius
    }

    function openToMove(point) {
        const ids = backend.selectedIds
        const made = [{ text: qsTr("New collection"), depth: 0, act: () => menu.renameAsked(backend.collectSelected()) }]
        const all = backend.collections
        if (all.length > 0)
            made.push({ text: qsTr("No collection"), depth: 0, act: () => backend.setCollection(ids, "") })
        for (const one of all)
            made.push({ text: one.name, depth: one.depth, act: () => backend.setCollection(ids, one.key) })
        title = qsTr("Put in a collection")
        show(made, point)
    }

    function openFor(key, point) {
        const one = backend.collections.find(c => c.key === key)
        if (!one)
            return
        title = one.name
        show([
            { text: qsTr("Rename"), depth: 0, act: () => menu.renameAsked(key) },
            { text: qsTr("New collection inside"), depth: 0, act: () => menu.renameAsked(backend.addCollection("", key)) },
            { text: qsTr("Remove, keeping what is in it"), depth: 0, act: () => backend.removeCollection(key) },
            { text: qsTr("Remove with everything in it"), depth: 0, act: () => backend.removeCollection(key, true) }
        ], point)
    }

    // What the selection is to keep: of one object, how it now is, and of
    // two, how the other stands to the active one.
    function openToKeep(point) {
        const ids = backend.selectedIds
        const active = backend.selectedId
        const made = []
        const one = (text, kind, id, other, axis) => made.push({ text: text, depth: 0, act: () => backend.keepRule(kind, id, other, axis) })
        if (ids.length === 2) {
            const other = ids[0] === active ? ids[1] : ids[0]
            const name = backend.selected.name
            title = qsTr("Keep %1").arg(backend.get(other).name)
            one(qsTr("Resting on %1").arg(name), "restsOn", other, active, "")
            one(qsTr("Touching %1").arg(name), "touches", other, active, "")
            one(qsTr("Clear of %1").arg(name), "apart", other, active, "")
            one(qsTr("As far from %1 as now").arg(name), "gap", other, active, "")
        } else if (ids.length === 1) {
            title = qsTr("Keep %1").arg(backend.selected.name)
            const staged = ["sun", "point", "spot", "area", "camera", "bone"].includes(backend.selected.kind)
            one(qsTr("Where it is"), "place", active, -1, "")
            if (!staged) {
                one(qsTr("On the floor"), "onFloor", active, -1, "")
                one(qsTr("Clear of everything"), "apart", active, -1, "")
                one(qsTr("Its top at this height"), "top", active, -1, "")
                one(qsTr("This size along X"), "size", active, -1, "x")
                one(qsTr("This size along Y"), "size", active, -1, "y")
                one(qsTr("This size along Z"), "size", active, -1, "z")
                one(qsTr("In the camera's view"), "inView", active, -1, "")
            }
        } else {
            return
        }
        show(made, point)
    }

    // At a point in the window when one is given, else in the middle; kept
    // inside the window either way.
    function show(made, point) {
        entries = made
        current = 0
        const w = implicitWidth, h = implicitHeight
        const x = point ? point.x : (parent.width - w) / 2
        const y = point ? point.y : (parent.height - h) / 2
        menu.x = Math.max(8, Math.min(x, parent.width - w - 8))
        menu.y = Math.max(8, Math.min(y, parent.height - h - 8))
        open()
    }

    function choose(index) {
        if (index < 0 || index >= entries.length)
            return
        pending = entries[index].act
        close()
    }

    Shortcut { sequence: "Up"; enabled: menu.active; onActivated: menu.current = (menu.current + menu.entries.length - 1) % menu.entries.length }
    Shortcut { sequence: "Down"; enabled: menu.active; onActivated: menu.current = (menu.current + 1) % menu.entries.length }
    Shortcut { sequence: "Return"; enabled: menu.active; onActivated: menu.choose(menu.current) }
    Shortcut { sequence: "Enter"; enabled: menu.active; onActivated: menu.choose(menu.current) }
    Shortcut { sequence: "Space"; enabled: menu.active; onActivated: menu.choose(menu.current) }
    Repeater {
        model: 9
        delegate: Item {
            required property int index
            Shortcut { sequence: String(index + 1); enabled: menu.active; onActivated: menu.choose(index) }
        }
    }

    contentItem: Item {
        implicitWidth: 260
        implicitHeight: heading.height + rows.height
        LayoutMirroring.enabled: menu.rightToLeft
        LayoutMirroring.childrenInherit: true

        Label {
            id: heading
            anchors.left: parent.left
            anchors.right: parent.right
            padding: 8
            topPadding: 4
            horizontalAlignment: Text.AlignLeft
            elide: Text.ElideRight
            text: menu.title
            font.pixelSize: 12
            color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
        }
        ListView {
            id: rows
            anchors.top: heading.bottom
            width: parent.width
            // A great many collections scroll.
            height: Math.min(menu.entries.length * 32, 12 * 32)
            clip: true
            model: menu.entries
            currentIndex: menu.current
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}
            delegate: Rectangle {
                id: entry
                required property var modelData
                required property int index
                readonly property bool chosen: menu.current === index
                readonly property color ink: chosen ? theme.accentForeground : theme.foreground
                objectName: "collectionEntry" + index
                width: rows.width
                height: 32
                radius: Math.min(4, theme.radius)
                color: chosen ? theme.accent : "transparent"

                Label {
                    id: digit
                    anchors.left: parent.left
                    anchors.leftMargin: 10
                    anchors.verticalCenter: parent.verticalCenter
                    width: 16
                    text: entry.index < 9 ? entry.index + 1 : ""
                    font.pixelSize: 12
                    color: Qt.rgba(entry.ink.r, entry.ink.g, entry.ink.b, 0.65)
                }
                Label {
                    anchors.left: digit.right
                    anchors.right: parent.right
                    anchors.leftMargin: 8 + Math.min(entry.modelData.depth, 6) * 14
                    anchors.rightMargin: 10
                    anchors.verticalCenter: parent.verticalCenter
                    horizontalAlignment: Text.AlignLeft
                    elide: Text.ElideRight
                    text: entry.modelData.text
                    color: entry.ink
                }
                HoverHandler {
                    onHoveredChanged: if (hovered) menu.current = entry.index
                }
                TapHandler {
                    onTapped: menu.choose(entry.index)
                }
            }
        }
    }
}
