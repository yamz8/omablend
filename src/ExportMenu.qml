import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The menu Ctrl+E opens: the formats the scene exports to, chosen with Up,
// Down and Return, a digit, or a click, as in the add menu. It opens in the
// middle of the window.
Popup {
    id: menu

    property bool rightToLeft: false
    property int current: 0

    // The chosen format, "obj", "glb", "stl", "usda", "usdc" or "usdz", for the window to export.
    signal chosen(string format)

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
    x: Math.round((parent.width - width) / 2)
    y: Math.round((parent.height - height) / 2)

    background: Rectangle {
        color: theme.background
        border.color: theme.colors.selection
        radius: theme.radius
    }

    // Format names are names, the same in every language; what each is for
    // is translated.
    readonly property var formats: [
        { format: "obj", name: "OBJ", detail: qsTr("Wavefront, with an .mtl for the colors") },
        { format: "glb", name: "glTF", detail: qsTr("One .glb, each object keeping its transform") },
        { format: "stl", name: "STL", detail: qsTr("One solid for 3D printing, Z up") },
        { format: "usda", name: "USD", detail: qsTr("One .usda, its images in a folder beside it") },
        { format: "usdc", name: "USDC", detail: qsTr("One .usdc, the same USD in less space") },
        { format: "usdz", name: "USDZ", detail: qsTr("The same USD with its images in one file") }
    ]

    function openMenu() {
        current = 0
        open()
    }

    function choose(index) {
        if (index < 0 || index >= formats.length)
            return
        const format = formats[index].format
        close()
        chosen(format)
    }

    // Each key is its own Shortcut, enabled only while the menu is open, so
    // none of them collides with the window's own Up and Down.
    Shortcut { sequence: "Up"; enabled: menu.active; onActivated: menu.current = (menu.current + menu.formats.length - 1) % menu.formats.length }
    Shortcut { sequence: "Down"; enabled: menu.active; onActivated: menu.current = (menu.current + 1) % menu.formats.length }
    Shortcut { sequence: "Return"; enabled: menu.active; onActivated: menu.choose(menu.current) }
    Shortcut { sequence: "Enter"; enabled: menu.active; onActivated: menu.choose(menu.current) }
    Shortcut { sequence: "Space"; enabled: menu.active; onActivated: menu.choose(menu.current) }
    Shortcut { sequence: "1"; enabled: menu.active; onActivated: menu.choose(0) }
    Shortcut { sequence: "2"; enabled: menu.active; onActivated: menu.choose(1) }
    Shortcut { sequence: "3"; enabled: menu.active; onActivated: menu.choose(2) }
    Shortcut { sequence: "4"; enabled: menu.active; onActivated: menu.choose(3) }
    Shortcut { sequence: "5"; enabled: menu.active; onActivated: menu.choose(4) }
    Shortcut { sequence: "6"; enabled: menu.active; onActivated: menu.choose(5) }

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
            text: qsTr("Export")
            font.pixelSize: 12
            color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
        }

        Repeater {
            model: menu.formats
            delegate: Rectangle {
                id: entry
                required property var modelData
                required property int index
                readonly property bool current: menu.current === index
                readonly property color muted: current ? Qt.rgba(theme.accentForeground.r, theme.accentForeground.g, theme.accentForeground.b, 0.75)
                                                       : Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
                objectName: "export_" + modelData.format
                Layout.fillWidth: true
                implicitWidth: entryRow.implicitWidth + 24
                implicitHeight: 32
                radius: Math.min(4, theme.radius)
                color: current ? theme.accent : "transparent"

                RowLayout {
                    id: entryRow
                    anchors.fill: parent
                    anchors.leftMargin: 10
                    anchors.rightMargin: 14
                    spacing: 10
                    Label {
                        text: entry.index + 1
                        font.pixelSize: 12
                        color: entry.muted
                    }
                    Label {
                        Layout.minimumWidth: 36
                        horizontalAlignment: Text.AlignLeft
                        text: entry.modelData.name
                        font.bold: true
                        color: entry.current ? theme.accentForeground : theme.foreground
                    }
                    Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignLeft
                        text: entry.modelData.detail
                        font.pixelSize: 12
                        color: entry.muted
                    }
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
