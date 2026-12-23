import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Work an earlier window never got to save (see recovery.h): bring it back,
// or discard it. Escape and a click outside do neither, and the next window
// asks again.
Popup {
    id: dialog

    property bool rightToLeft: false
    // The scene's file, empty for one that never had a file, and when the
    // copy was made.
    property string fileName
    property date when

    signal restoreChosen()
    signal discardChosen()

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
        if (choice === "restore")
            restoreChosen()
        else if (choice === "discard")
            discardChosen()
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
            text: qsTr("Bring back unsaved work?")
            font.pixelSize: 18
            font.bold: true
            wrapMode: Text.Wrap
        }
        Label {
            Layout.fillWidth: true
            Layout.maximumWidth: 460
            horizontalAlignment: Text.AlignLeft
            text: qsTr("Omablend closed before the changes to %1 were saved. A copy was kept, from %2.")
                .arg(dialog.fileName || qsTr("Untitled")).arg(dialog.when.toLocaleString(Qt.locale(), Locale.ShortFormat))
            wrapMode: Text.Wrap
            color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            Button {
                objectName: "discardCopyButton"
                text: qsTr("Discard")
                flat: true
                Material.roundedScale: theme.radius
                Keys.onReturnPressed: dialog.pick("discard")
                Keys.onEnterPressed: dialog.pick("discard")
                onClicked: dialog.pick("discard")
            }
            Item { Layout.fillWidth: true }
            Button {
                objectName: "restoreButton"
                focus: true
                highlighted: true
                Material.roundedScale: theme.radius
                Keys.onReturnPressed: dialog.pick("restore")
                Keys.onEnterPressed: dialog.pick("restore")
                onClicked: dialog.pick("restore")
                contentItem: Label {
                    text: qsTr("Bring back")
                    color: theme.accentForeground
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
            }
        }
    }
}
