import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The slim row over the viewport: the menu, then what is done most, then how
// the scene is drawn. It is there to be found and to teach the keys: each button
// runs the very Shortcut that its key does, and says which in its tooltip. F10
// brings the keyboard here, the arrows move along it, and Escape goes back.
//
// In sculpt mode the brushes take the place of adding, moving, turning and
// scaling: all of them where there is room, and else the one in hand, which opens
// the list of them.
Rectangle {
    id: bar

    property Item keyHome
    // The window's and the viewport's own Shortcuts, by what they do.
    property var keys: ({})
    // The Viewport, which knows how it is drawn and what is being dragged out.
    property Item view

    // What the brushes are called.
    property Brushes brushes

    signal menuAsked()
    signal brushesAsked()

    implicitHeight: 36
    color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.03)
    Rectangle {
        anchors.bottom: parent.bottom
        width: parent.width
        height: 1
        color: theme.colors.selection
    }

    readonly property var buttons: {
        const all = [menuButton]
        if (!sculpting)
            all.push(addButton, grabButton, rotateButton, scaleButton)
        else if (!roomy)
            all.push(brushButton)
        else
            for (let i = 0; i < brushTools.count; ++i)
                all.push(brushTools.itemAt(i))
        all.push(editButton, sculptButton)
        for (let i = 0; i < views.count; ++i)
            all.push(views.itemAt(i))
        return all
    }
    readonly property Item menuItem: menuButton
    readonly property Item brushItem: brushButton
    readonly property bool sculpting: backend.sculpting
    // Every brush, the menu, the two modes and the ways of drawing, side by side.
    readonly property bool roomy: width >= 560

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
        // A little narrower where the window is at its smallest, or the last
        // would lie over the panel.
        implicitWidth: bar.width < 400 ? 25 : 28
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
            id: brushButton
            objectName: "toolBrush"
            visible: bar.sculpting && !bar.roomy
            glyph: bar.view.sculpt.working
            tip: bar.brushes.of(bar.view.sculpt.brush).name
            keyText: bar.brushes.of(bar.view.sculpt.brush).key
            on: true
            onPressedHere: bar.brushesAsked()
        }
        Repeater {
            id: brushTools
            model: bar.brushes.list
            delegate: Tool {
                required property var modelData
                objectName: "toolBrush_" + modelData.brush
                visible: bar.sculpting && bar.roomy
                glyph: modelData.brush
                tip: modelData.name + ": " + modelData.tip
                keyText: modelData.key
                on: bar.view.sculpt.working === modelData.brush
                onPressedHere: bar.run(bar.view.brushKey(modelData.brush))
            }
        }
        Tool {
            id: addButton
            objectName: "toolAdd"
            glyph: "add"
            tip: qsTr("Add an object")
            keyText: "Space"
            visible: !bar.sculpting
            enabled: !backend.editing
            onPressedHere: bar.run(bar.keys.add)
        }
        Gap { visible: !bar.sculpting }
        Tool {
            id: grabButton
            objectName: "toolGrab"
            glyph: "grab"
            tip: qsTr("Move the selection")
            keyText: "G"
            visible: !bar.sculpting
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
            visible: !bar.sculpting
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
            visible: !bar.sculpting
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
            on: backend.editing && !bar.sculpting
            onPressedHere: bar.run(bar.view.editKey)
        }
        Tool {
            id: sculptButton
            objectName: "toolSculpt"
            glyph: "sculpt"
            tip: bar.sculpting ? qsTr("Back to the objects") : qsTr("Sculpt the active object with brushes")
            keyText: "Ctrl+Tab"
            enabled: bar.sculpting || bar.editable
            on: bar.sculpting
            onPressedHere: bar.run(bar.view.sculptKey)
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
