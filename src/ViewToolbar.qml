import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The slim row over the viewport: the menu, then what is done most, then how
// the scene is drawn. It is there to be found and to teach the keys: each button
// runs the very Shortcut that its key does, and says which in its tooltip. F10
// brings the keyboard here, the arrows move along it, and Escape goes back.
//
// Between the tools and the view there is room left for brushes to come.
Rectangle {
    id: bar

    property Item keyHome
    // The window's and the viewport's own Shortcuts, by what they do.
    property var keys: ({})
    // The Viewport, which knows how it is drawn and what is being dragged out.
    property Item view

    signal menuAsked()

    implicitHeight: 36
    color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.03)
    Rectangle {
        anchors.bottom: parent.bottom
        width: parent.width
        height: 1
        color: theme.colors.selection
    }

    readonly property var buttons: {
        const all = [menuButton, addButton, grabButton, rotateButton, scaleButton, editButton]
        for (let i = 0; i < views.count; ++i)
            all.push(views.itemAt(i))
        return all
    }
    readonly property Item menuItem: menuButton

    function takeKeyboard() { menuButton.forceActiveFocus(Qt.TabFocusReason) }
    // To the next button that can be pressed; it stops at the ends.
    function step(from, by) {
        for (let at = buttons.indexOf(from) + by; at >= 0 && at < buttons.length; at += by) {
            if (buttons[at] && buttons[at].enabled) {
                buttons[at].forceActiveFocus(Qt.TabFocusReason)
                return
            }
        }
    }
    // Runs what the key runs, on the same terms: the keyboard goes back to the
    // viewport first, which is where the key would have been pressed.
    function run(shortcut) {
        keyHome.forceActiveFocus()
        if (shortcut.enabled)
            shortcut.activated()
    }

    component Tool: Button {
        id: tool
        property string glyph
        property string tip
        // The key as it is written in the help.
        property string keyText
        property bool on: false
        readonly property bool holdsKeys: true

        signal pressedHere()

        focusPolicy: Qt.TabFocus
        implicitWidth: 28
        implicitHeight: 26
        Layout.alignment: Qt.AlignVCenter
        leftPadding: 0
        rightPadding: 0
        topPadding: 0
        bottomPadding: 0
        topInset: 0
        bottomInset: 0
        leftInset: 0
        rightInset: 0
        Accessible.name: tip
        Accessible.checked: on
        ToolTip.text: tip + "   " + keyText
        ToolTip.visible: hovered || visualFocus
        ToolTip.delay: visualFocus ? 0 : 500
        contentItem: Item {
            ToolMark {
                anchors.centerIn: parent
                glyph: tool.glyph
                color: tool.on ? theme.accent : theme.foreground
                opacity: !tool.enabled ? 0.3 : tool.on || tool.hovered || tool.activeFocus ? 1 : 0.75
            }
        }
        background: Rectangle {
            radius: Math.min(4, theme.radius)
            color: tool.on ? Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.16)
                : Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, tool.down ? 0.14 : tool.hovered ? 0.08 : 0)
            border.width: tool.activeFocus ? 1 : 0
            border.color: theme.accent
        }
        onClicked: pressedHere()
        Keys.onReturnPressed: clicked()
        Keys.onEnterPressed: clicked()
        Keys.onEscapePressed: bar.keyHome.forceActiveFocus()
        Keys.onLeftPressed: bar.step(tool, mirrored ? 1 : -1)
        Keys.onRightPressed: bar.step(tool, mirrored ? -1 : 1)
    }
    component Gap: Rectangle {
        Layout.alignment: Qt.AlignVCenter
        Layout.leftMargin: 5
        Layout.rightMargin: 5
        implicitWidth: 1
        implicitHeight: 16
        color: theme.colors.selection
    }

    readonly property bool grips: backend.selectedId >= 0 && (!backend.editing || backend.hasElements)
    readonly property bool editable: backend.selected.meshUsers !== undefined || backend.text.string !== undefined

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 6
        anchors.rightMargin: 6
        anchors.bottomMargin: 1
        spacing: 2

        Tool {
            id: menuButton
            objectName: "toolMenu"
            glyph: "menu"
            tip: qsTr("Menu")
            keyText: "F10"
            onPressedHere: bar.menuAsked()
        }
        Gap {}
        Tool {
            id: addButton
            objectName: "toolAdd"
            glyph: "add"
            tip: qsTr("Add an object")
            keyText: "Space"
            enabled: !backend.editing
            onPressedHere: bar.run(bar.keys.add)
        }
        Gap {}
        Tool {
            id: grabButton
            objectName: "toolGrab"
            glyph: "grab"
            tip: qsTr("Move the selection")
            keyText: "G"
            enabled: bar.grips
            on: bar.view.mode === "grab"
            onPressedHere: bar.run(bar.view.grabKey)
        }
        Tool {
            id: rotateButton
            objectName: "toolRotate"
            glyph: "rotate"
            tip: qsTr("Rotate the selection")
            keyText: "R"
            enabled: bar.grips
            on: bar.view.mode === "rotate"
            onPressedHere: bar.run(bar.view.rotateKey)
        }
        Tool {
            id: scaleButton
            objectName: "toolScale"
            glyph: "scale"
            tip: qsTr("Scale the selection")
            keyText: "S"
            enabled: bar.grips
            on: bar.view.mode === "scale"
            onPressedHere: bar.run(bar.view.scaleKey)
        }
        Gap {}
        Tool {
            id: editButton
            objectName: "toolEdit"
            glyph: "edit"
            tip: backend.editing ? qsTr("Back to the objects") : qsTr("Edit the active object's mesh or curve")
            keyText: "Tab"
            enabled: backend.editing || bar.editable
            on: backend.editing
            onPressedHere: bar.run(bar.view.editKey)
        }

        Item { Layout.fillWidth: true }

        Repeater {
            id: views
            model: bar.view.viewModes
            delegate: Tool {
                required property string modelData
                objectName: "toolView_" + modelData
                glyph: modelData
                tip: modelData === "wireframe" ? qsTr("Wireframe") : modelData === "material" ? qsTr("Material preview")
                    : modelData === "traced" ? qsTr("Traced") : qsTr("Solid")
                keyText: "Z"
                on: bar.view.viewMode === modelData
                onPressedHere: {
                    bar.keyHome.forceActiveFocus()
                    bar.view.viewMode = modelData
                }
            }
        }
    }
}
