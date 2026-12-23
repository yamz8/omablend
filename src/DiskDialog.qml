import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The scene's file was changed by another program while the scene here has
// work that isn't saved: load the file's, keep this one, or decide later.
// Anything but a choice (Escape, a click outside) decides nothing, which
// loses nothing: a save then asks again.
Popup {
    id: dialog

    property bool rightToLeft: false
    property string fileName

    signal loadChosen()
    signal keepChosen()

    property string choice

    parent: Overlay.overlay
    anchors.centerIn: parent
    modal: true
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

    // As UnsavedDialog's: on from when it starts to open until it starts to
    // close, so no key meant for it reaches the window.
    property bool active: false
    onAboutToShow: {
        choice = ""
        active = true
    }
    onAboutToHide: active = false
    onClosed: {
        if (choice === "load")
            loadChosen()
        else if (choice === "keep")
            keepChosen()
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
            Layout.maximumWidth: 460
            horizontalAlignment: Text.AlignLeft
            text: qsTr("%1 was changed by another program").arg(dialog.fileName)
            font.pixelSize: 18
            font.bold: true
            wrapMode: Text.Wrap
        }
        Label {
            Layout.fillWidth: true
            Layout.maximumWidth: 460
            horizontalAlignment: Text.AlignLeft
            text: qsTr("You have changes here that aren't saved. Load the file's version, and Ctrl+Z brings yours back; or keep yours, and the next save replaces the file's.")
            wrapMode: Text.Wrap
            color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            Button {
                objectName: "keepButton"
                text: qsTr("Keep mine")
                flat: true
                Material.roundedScale: theme.radius
                Keys.onReturnPressed: dialog.pick("keep")
                Keys.onEnterPressed: dialog.pick("keep")
                onClicked: dialog.pick("keep")
            }
            Item { Layout.fillWidth: true }
            Button {
                objectName: "laterButton"
                text: qsTr("Later")
                flat: true
                Material.roundedScale: theme.radius
                Keys.onReturnPressed: dialog.pick("")
                Keys.onEnterPressed: dialog.pick("")
                onClicked: dialog.pick("")
            }
            Button {
                objectName: "loadButton"
                // The keyboard starts here: loading can be undone.
                focus: true
                highlighted: true
                Material.roundedScale: theme.radius
                Keys.onReturnPressed: dialog.pick("load")
                Keys.onEnterPressed: dialog.pick("load")
                onClicked: dialog.pick("load")
                contentItem: Label {
                    text: qsTr("Load the file's")
                    color: theme.accentForeground
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
            }
        }
    }
}
