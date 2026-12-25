import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The menu Space opens: the kinds of object there are, the primitives and
// then, in a group of their own, the lights and the camera, chosen with Up,
// Down and Return, a digit (the tenth is 0), the curve's C, the text's T, the
// area light's A or the bone's B, or a click. It opens where the pointer is, or in the middle of the window.
Popup {
    id: menu

    property bool rightToLeft: false
    property int current: 0
    // Every kind in the order offered: the primitives, then the rest.
    readonly property var allKinds: backend.kinds.concat(["curve", "text"], backend.lightAndCameraKinds, ["bone"])
    // Those that came later are on letters, so that the rest keep their digits.
    readonly property var letters: ({curve: "C", text: "T", area: "A", bone: "B"})
    readonly property var digits: allKinds.filter(kind => letters[kind] === undefined)
    readonly property int curveAt: backend.kinds.length
    function keyOf(number) {
        const kind = allKinds[number]
        return letters[kind] ?? String((digits.indexOf(kind) + 1) % 10)
    }
    // A digit's kind, 0 being the tenth.
    function chooseDigit(digit) { choose(allKinds.indexOf(digits[(digit + 9) % 10])) }

    // The rows close up in a window too short for them, so the last is never out of it.
    readonly property real around: implicitHeight - allKinds.length * rowHeight
    property real rowHeight: 32

    // The chosen kind, for the window to add.
    signal chosen(string kind)

    // From the moment it starts to open until it starts to close. `opened`
    // waits for the opening animation, and a key pressed meanwhile would
    // reach the window, or the viewport, instead.
    property bool active: false
    onAboutToShow: active = true
    onAboutToHide: active = false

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

    // At a point in the window when one is given, else in the middle; kept
    // inside the window either way.
    function openAt(point) {
        current = 0
        rowHeight = Math.max(20, Math.min(32, Math.floor((parent.height - 16 - around) / allKinds.length)))
        const w = implicitWidth, h = implicitHeight
        const area = parent
        const x = point ? point.x : (area.width - w) / 2
        const y = point ? point.y : (area.height - h) / 2
        menu.x = Math.max(8, Math.min(x, area.width - w - 8))
        menu.y = Math.max(8, Math.min(y, area.height - h - 8))
        open()
    }

    function choose(index) {
        if (index < 0 || index >= allKinds.length)
            return
        const kind = allKinds[index]
        close()
        chosen(kind)
    }

    function kindName(kind) {
        const names = {
            cube: qsTr("Cube"),
            sphere: qsTr("Sphere"),
            cylinder: qsTr("Cylinder"),
            cone: qsTr("Cone"),
            torus: qsTr("Torus"),
            plane: qsTr("Plane"),
            curve: qsTr("Curve"),
            text: qsTr("Text"),
            sun: qsTr("Sun"),
            point: qsTr("Point light"),
            spot: qsTr("Spot light"),
            area: qsTr("Area light"),
            camera: qsTr("Camera"),
            bone: qsTr("Bone")
        }
        return names[kind] || kind
    }

    // Each key is its own Shortcut, enabled only while the menu is open, so
    // none of them collides with the window's own Up and Down.
    Shortcut { sequence: "Up"; enabled: menu.active; onActivated: menu.current = (menu.current + menu.allKinds.length - 1) % menu.allKinds.length }
    Shortcut { sequence: "Down"; enabled: menu.active; onActivated: menu.current = (menu.current + 1) % menu.allKinds.length }
    Shortcut { sequence: "Return"; enabled: menu.active; onActivated: menu.choose(menu.current) }
    Shortcut { sequence: "Enter"; enabled: menu.active; onActivated: menu.choose(menu.current) }
    Shortcut { sequence: "Space"; enabled: menu.active; onActivated: menu.choose(menu.current) }
    Shortcut { sequence: "1"; enabled: menu.active; onActivated: menu.chooseDigit(1) }
    Shortcut { sequence: "2"; enabled: menu.active; onActivated: menu.chooseDigit(2) }
    Shortcut { sequence: "3"; enabled: menu.active; onActivated: menu.chooseDigit(3) }
    Shortcut { sequence: "4"; enabled: menu.active; onActivated: menu.chooseDigit(4) }
    Shortcut { sequence: "5"; enabled: menu.active; onActivated: menu.chooseDigit(5) }
    Shortcut { sequence: "6"; enabled: menu.active; onActivated: menu.chooseDigit(6) }
    Shortcut { sequence: "7"; enabled: menu.active; onActivated: menu.chooseDigit(7) }
    Shortcut { sequence: "8"; enabled: menu.active; onActivated: menu.chooseDigit(8) }
    Shortcut { sequence: "9"; enabled: menu.active; onActivated: menu.chooseDigit(9) }
    Shortcut { sequence: "0"; enabled: menu.active; onActivated: menu.chooseDigit(0) }
    Shortcut { sequence: "C"; enabled: menu.active; onActivated: menu.choose(menu.curveAt) }
    Shortcut { sequence: "T"; enabled: menu.active; onActivated: menu.choose(menu.curveAt + 1) }
    Shortcut { sequence: "A"; enabled: menu.active; onActivated: menu.choose(menu.allKinds.indexOf("area")) }
    Shortcut { sequence: "B"; enabled: menu.active; onActivated: menu.choose(menu.allKinds.indexOf("bone")) }

    ColumnLayout {
        spacing: 2
        // A popup is not an Item and doesn't inherit the window's
        // mirroring, so its content opts in.
        LayoutMirroring.enabled: menu.rightToLeft
        LayoutMirroring.childrenInherit: true

        Label {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            Layout.leftMargin: 8
            Layout.rightMargin: 8
            Layout.topMargin: 4
            Layout.bottomMargin: 4
            text: qsTr("Add")
            font.pixelSize: 12
            color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
        }

        Repeater {
            model: backend.kinds.concat(["curve", "text"])
            delegate: Entry {}
        }

        // The lights and the camera, under a line of their own.
        Rectangle {
            Layout.fillWidth: true
            Layout.topMargin: 4
            Layout.bottomMargin: 2
            implicitHeight: 1
            color: theme.colors.selection
        }
        Label {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            Layout.leftMargin: 8
            Layout.rightMargin: 8
            Layout.bottomMargin: 2
            text: qsTr("Lights and camera")
            font.pixelSize: 12
            color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
        }
        Repeater {
            model: backend.lightAndCameraKinds
            delegate: Entry { offset: menu.curveAt + 2 }
        }

        // What shapes a character.
        Rectangle {
            Layout.fillWidth: true
            Layout.topMargin: 4
            Layout.bottomMargin: 2
            implicitHeight: 1
            color: theme.colors.selection
        }
        Repeater {
            model: ["bone"]
            delegate: Entry { offset: menu.allKinds.length - 1 }
        }
    }

    // One kind: its digit, its mark and its name. offset is where its list
    // starts among all the kinds.
    component Entry: Rectangle {
        id: entry
        required property string modelData
        required property int index
        property int offset: 0
        readonly property int number: offset + index
        readonly property bool current: menu.current === number
        objectName: "add_" + modelData
        Layout.fillWidth: true
        implicitWidth: entryRow.implicitWidth + 24
        implicitHeight: menu.rowHeight
        radius: Math.min(4, theme.radius)
        color: current ? theme.accent : "transparent"

        RowLayout {
            id: entryRow
            anchors.fill: parent
            anchors.leftMargin: 10
            anchors.rightMargin: 14
            spacing: 10
            Label {
                text: menu.keyOf(entry.number)
                font.pixelSize: 12
                color: entry.current ? theme.accentForeground : Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
            }
            KindMark {
                kind: entry.modelData
                color: entry.current ? theme.accentForeground : theme.foreground
            }
            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                Layout.minimumWidth: 110
                text: menu.kindName(entry.modelData)
                color: entry.current ? theme.accentForeground : theme.foreground
            }
        }
        HoverHandler {
            onHoveredChanged: if (hovered) menu.current = entry.number
        }
        TapHandler {
            onTapped: menu.choose(entry.number)
        }
    }
}
