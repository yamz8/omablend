import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Asks the person's Omarchy agent to work on the scene: a line for what to
// do, and what it will be told is selected. Return sends it, Escape doesn't.
Popup {
    id: dialog

    property bool rightToLeft: false

    signal asked(string request)

    property string request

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
        request = ""
        field.clear()
        active = true
    }
    onOpened: field.forceActiveFocus()
    onAboutToHide: active = false
    onClosed: if (request !== "") asked(request)

    function send() {
        if (field.text.trim() === "")
            return
        request = field.text.trim()
        close()
    }

    contentItem: ColumnLayout {
        spacing: 16
        LayoutMirroring.enabled: dialog.rightToLeft
        LayoutMirroring.childrenInherit: true

        Label {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            text: qsTr("Ask your agent")
            font.pixelSize: 18
            font.bold: true
        }
        TextField {
            id: field
            objectName: "askField"
            Layout.fillWidth: true
            Layout.preferredWidth: 460
            focus: true
            maximumLength: 2000
            // An example of what to write, inside the field: Material's own
            // placeholder moves up and would read as the field's title.
            Label {
                anchors.fill: parent
                leftPadding: field.leftPadding
                rightPadding: field.rightPadding
                visible: field.text === "" && field.preeditText === ""
                verticalAlignment: Text.AlignVCenter
                horizontalAlignment: Text.AlignLeft
                text: backend.selectedCount > 0 ? qsTr("Make this twice as tall") : qsTr("Add a table with four chairs")
                elide: Text.ElideRight
                color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.4)
            }
            Keys.onReturnPressed: dialog.send()
            Keys.onEnterPressed: dialog.send()
        }
        Label {
            objectName: "askAbout"
            Layout.fillWidth: true
            Layout.maximumWidth: 460
            horizontalAlignment: Text.AlignLeft
            text: (backend.selectedCount === 0 ? qsTr("Nothing is selected, so it is about the whole scene.")
                 : backend.selectedCount === 1 ? qsTr("It is told that %1 is selected.").arg(backend.selected.name)
                 : qsTr("It is told which %Ln objects are selected.", "", backend.selectedCount))
                + " " + qsTr("Its changes appear here, and Ctrl+Z takes them back.")
            wrapMode: Text.Wrap
            color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
        }
        Button {
            objectName: "askButton"
            Layout.alignment: Qt.AlignRight
            enabled: field.text.trim() !== ""
            highlighted: true
            Material.roundedScale: theme.radius
            onClicked: dialog.send()
            Keys.onReturnPressed: dialog.send()
            Keys.onEnterPressed: dialog.send()
            contentItem: Label {
                text: qsTr("Ask")
                color: parent.enabled ? theme.accentForeground
                     : Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.4)
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
        }
    }
}
