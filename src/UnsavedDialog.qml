import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Asks before work is lost: Save, Discard, or Cancel. Anything but a choice
// (Escape, a click outside) is Cancel, which loses nothing.
Popup {
    id: dialog

    property bool rightToLeft: false
    property string fileName

    signal saveChosen()
    signal discardChosen()
    signal cancelled()

    // Which button ended it; nothing means it was dismissed.
    property string choice

    parent: Overlay.overlay
    anchors.centerIn: parent
    modal: true
    // Material dims with a light wash, which greys out a dark theme; this
    // one darkens with the theme's own background.
    Overlay.modal: Rectangle {
        color: Qt.rgba(theme.background.r, theme.background.g, theme.background.b, 0.7)
    }
    focus: true
    padding: 24
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    background: Rectangle {
        color: theme.background
        border.color: theme.colors.selection
        radius: theme.radius
    }

    // From the moment it starts to open until it starts to close. `opened`
    // waits for the opening animation, and a key pressed meanwhile would
    // reach the window instead.
    property bool active: false
    onAboutToShow: {
        choice = ""
        active = true
    }
    onAboutToHide: active = false
    onClosed: {
        if (choice === "save")
            saveChosen()
        else if (choice === "discard")
            discardChosen()
        else
            cancelled()
    }

    function pick(what) {
        choice = what
        close()
    }

    contentItem: ColumnLayout {
        spacing: 16
        LayoutMirroring.enabled: dialog.rightToLeft
        LayoutMirroring.childrenInherit: true

        Label {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            Layout.maximumWidth: 420
            text: qsTr("Save the changes to %1?").arg(dialog.fileName)
            font.pixelSize: 18
            font.bold: true
            wrapMode: Text.Wrap
        }
        Label {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            Layout.maximumWidth: 420
            text: qsTr("If you don't save, the changes are lost.")
            wrapMode: Text.Wrap
            color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            Button {
                id: discardButton
                objectName: "discardButton"
                text: qsTr("Discard")
                flat: true
                Material.roundedScale: theme.radius
                Keys.onReturnPressed: dialog.pick("discard")
                Keys.onEnterPressed: dialog.pick("discard")
                onClicked: dialog.pick("discard")
            }
            Item { Layout.fillWidth: true }
            Button {
                id: cancelButton
                objectName: "cancelButton"
                text: qsTr("Cancel")
                flat: true
                Material.roundedScale: theme.radius
                Keys.onReturnPressed: dialog.pick("")
                Keys.onEnterPressed: dialog.pick("")
                onClicked: dialog.pick("")
            }
            Button {
                id: saveButton
                objectName: "saveButton"
                // The keyboard starts here, so Return saves.
                focus: true
                highlighted: true
                Material.roundedScale: theme.radius
                Keys.onReturnPressed: dialog.pick("save")
                Keys.onEnterPressed: dialog.pick("save")
                onClicked: dialog.pick("save")
                // A highlighted button colors its caption by Material's own
                // rule; this one reads on any accent.
                contentItem: Label {
                    text: qsTr("Save")
                    color: theme.accentForeground
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
            }
        }
    }
}
