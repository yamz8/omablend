import QtQuick
import QtQuick.Controls

// The scene's objects, one row each: a mark for its kind and its name, the
// selected one highlighted. A click selects; an empty scene says how to
// start one.
ListView {
    id: list

    property Item keyHome

    clip: true
    spacing: 2
    model: backend
    boundsBehavior: Flickable.StopAtBounds
    ScrollBar.vertical: ScrollBar {}

    delegate: Rectangle {
        id: row
        required property int index
        required property int itemId
        required property string itemName
        required property string itemKind
        required property bool itemSelected

        objectName: "row" + index
        width: list.width
        height: 32
        radius: Math.min(4, theme.radius)
        color: itemSelected ? theme.colors.selection : hover.hovered ? Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.06) : "transparent"

        // The selected row stays in view when the arrows walk past the bottom.
        onItemSelectedChanged: if (itemSelected) list.positionViewAtIndex(index, ListView.Contain)

        // A bar on the leading edge marks the selection in the accent, which
        // mirroring moves to the right in a right-to-left language.
        Rectangle {
            anchors.left: parent.left
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            anchors.margins: 6
            width: 3
            radius: 1.5
            visible: row.itemSelected
            color: theme.accent
        }
        KindMark {
            id: mark
            anchors.left: parent.left
            anchors.leftMargin: 16
            anchors.verticalCenter: parent.verticalCenter
            kind: row.itemKind
            color: row.itemSelected ? theme.accent : theme.foreground
        }
        Label {
            anchors.left: mark.right
            anchors.right: parent.right
            anchors.leftMargin: 10
            anchors.rightMargin: 10
            anchors.verticalCenter: parent.verticalCenter
            text: row.itemName
            elide: Text.ElideRight
            color: theme.foreground
            font.bold: row.itemSelected
        }

        HoverHandler {
            id: hover
            cursorShape: Qt.PointingHandCursor
        }
        TapHandler {
            onTapped: {
                // A click in the list ends any typing, so the window's keys
                // work on what was clicked.
                if (list.keyHome)
                    list.keyHome.forceActiveFocus()
                backend.select(row.itemId)
            }
        }
    }

    Label {
        objectName: "emptyList"
        anchors.centerIn: parent
        width: parent.width - 32
        visible: list.count === 0
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        text: qsTr("The scene is empty. Press Space to add an object.")
        color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
    }
}
