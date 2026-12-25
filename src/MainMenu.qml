import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The one menu: the scene's file, its pictures, undo and the window's own
// things, each with its key beside it; and, where the toolbar is too narrow for
// them all, the brushes of sculpt mode in another of these. Like the toolbar it runs the key's own
// Shortcut, so nothing here can come to differ from what the key does.
Popup {
    id: menu

    property bool rightToLeft: false
    property Item keyHome
    property int current: 0
    // [{name, key, shortcut, can}], and {} for a line between two groups.
    property var entries: []

    // From the moment it starts to open until it starts to close, as in the
    // other menus.
    property bool active: false
    onAboutToShow: active = true
    onAboutToHide: active = false
    // Unless what was chosen opened something that has the keyboard.
    signal left()
    onClosed: left()

    parent: Overlay.overlay
    modal: true
    dim: false
    focus: true
    padding: 6
    margins: 4
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    background: Rectangle {
        color: theme.background
        border.color: theme.colors.selection
        radius: theme.radius
    }

    // Under `item`, or in the corner where it would be when it is hidden.
    function openUnder(item) {
        const at = item && item.visible ? item.mapToItem(null, rightToLeft ? item.width - width : 0, item.height + 2)
                                        : Qt.point(rightToLeft ? parent.width - width - 6 : 6, 6)
        x = Math.round(at.x)
        y = Math.round(at.y)
        current = 0
        open()
    }
    function step(by) {
        for (let at = current + by, tries = 0; tries < entries.length; ++tries, at += by) {
            at = (at + entries.length) % entries.length
            if (entries[at].name !== undefined && entries[at].can) {
                current = at
                return
            }
        }
    }
    function choose(index) {
        const entry = entries[index]
        if (!entry || entry.name === undefined || !entry.can)
            return
        close()
        keyHome.forceActiveFocus()
        if (entry.shortcut.enabled)
            entry.shortcut.activated()
    }

    Shortcut { sequence: "Up"; enabled: menu.active; onActivated: menu.step(-1) }
    Shortcut { sequence: "Down"; enabled: menu.active; onActivated: menu.step(1) }
    Shortcut { sequence: "Return"; enabled: menu.active; onActivated: menu.choose(menu.current) }
    Shortcut { sequence: "Enter"; enabled: menu.active; onActivated: menu.choose(menu.current) }
    Shortcut { sequence: "Space"; enabled: menu.active; onActivated: menu.choose(menu.current) }
    Shortcut { sequence: "F10"; enabled: menu.active; onActivated: menu.close() }

    ColumnLayout {
        spacing: 0
        // A popup is not an Item and doesn't inherit the window's
        // mirroring, so its content opts in.
        LayoutMirroring.enabled: menu.rightToLeft
        LayoutMirroring.childrenInherit: true

        Repeater {
            model: menu.entries
            delegate: Rectangle {
                id: entry
                required property var modelData
                required property int index
                readonly property bool line: modelData.name === undefined
                readonly property bool lit: !line && menu.current === index && modelData.can
                objectName: line ? "" : "menu_" + modelData.key
                Layout.fillWidth: true
                implicitWidth: line ? 0 : row.implicitWidth + 20
                implicitHeight: line ? 9 : 26
                radius: Math.min(4, theme.radius)
                color: lit ? theme.accent : "transparent"
                Accessible.role: line ? Accessible.Separator : Accessible.MenuItem
                Accessible.name: line ? "" : modelData.name

                Rectangle {
                    visible: entry.line
                    anchors.verticalCenter: parent.verticalCenter
                    width: parent.width
                    height: 1
                    color: theme.colors.selection
                }
                RowLayout {
                    id: row
                    visible: !entry.line
                    opacity: entry.line || entry.modelData.can ? 1 : 0.4
                    anchors.fill: parent
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10
                    spacing: 28
                    Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignLeft
                        text: entry.modelData.name || ""
                        font.pixelSize: 13
                        color: entry.lit ? theme.accentForeground : theme.foreground
                    }
                    Label {
                        text: entry.modelData.key || ""
                        font.pixelSize: 12
                        color: entry.lit ? Qt.rgba(theme.accentForeground.r, theme.accentForeground.g, theme.accentForeground.b, 0.75)
                                         : Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
                    }
                }
                HoverHandler { onHoveredChanged: if (hovered && !entry.line) menu.current = entry.index }
                TapHandler { onTapped: menu.choose(entry.index) }
            }
        }
    }
}
