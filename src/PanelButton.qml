import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

// A small button in the properties panel, lit while `on`. It is reached by Tab
// alone, as the modifiers' are: a click leaves the keyboard with the viewport.
Button {
    id: button
    // Where the keyboard goes after a click or Escape.
    property Item keyHome
    readonly property bool holdsKeys: true
    property bool on: false
    signal activated()
    focusPolicy: Qt.TabFocus
    implicitHeight: 26
    leftPadding: 8
    rightPadding: 8
    topPadding: 0
    bottomPadding: 0
    topInset: 0
    bottomInset: 0
    font.pixelSize: 12
    contentItem: Label {
        text: button.text
        font: button.font
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
        color: button.on ? theme.accentForeground : theme.foreground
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
            keyHome.forceActiveFocus()
        activated()
    }
    Keys.onReturnPressed: clicked()
    Keys.onEnterPressed: clicked()
    Keys.onEscapePressed: keyHome.forceActiveFocus()
}
