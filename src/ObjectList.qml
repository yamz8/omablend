import QtQuick
import QtQuick.Controls

// The scene's objects, one row each: a mark for its kind, its name, and an
// eye that hides or shows it. Every selected row is highlighted, and the
// active one also has the accent bar and a bold name. A click selects one
// object; Shift+click or Ctrl+click adds or removes one. A child of another
// object has a quiet hook before its name. A hidden object's
// row is dimmed, and stays selectable. An empty scene says how to start one.
ListView {
    id: list

    property Item keyHome

    clip: true
    spacing: 2
    model: backend
    boundsBehavior: Flickable.StopAtBounds
    ScrollBar.vertical: ScrollBar {}

    // The properties below take the height a light's, or a camera's and the
    // render's, need once it is selected, after the row has come into view:
    // it is brought back as the list shrinks.
    property int activeRow: -1
    onHeightChanged: {
        if (backend.selectedId >= 0 && activeRow >= 0 && activeRow < count)
            positionViewAtIndex(activeRow, ListView.Contain)
    }

    delegate: Rectangle {
        id: row
        required property int index
        required property int itemId
        required property string itemName
        required property string itemKind
        required property bool itemSelected
        required property bool itemActive
        required property bool itemVisible
        required property int itemParent

        objectName: "row" + index
        width: list.width
        height: 32
        radius: Math.min(4, theme.radius)
        color: itemSelected ? theme.colors.selection : hover.hovered ? Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.06) : "transparent"

        // The active row stays in view when the arrows walk past the bottom.
        onItemActiveChanged: if (itemActive) {
            list.activeRow = index
            list.positionViewAtIndex(index, ListView.Contain)
        }

        // A bar on the leading edge marks the active object in the accent,
        // which mirroring moves to the right in a right-to-left language.
        Rectangle {
            anchors.left: parent.left
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            anchors.margins: 6
            width: 3
            radius: 1.5
            visible: row.itemActive
            color: theme.accent
        }
        KindMark {
            id: mark
            anchors.left: parent.left
            anchors.leftMargin: 16
            anchors.verticalCenter: parent.verticalCenter
            kind: row.itemKind
            color: row.itemActive ? theme.accent : theme.foreground
            opacity: row.itemVisible ? 1 : 0.4
        }
        // A child has a small hook before its name; the list keeps the
        // scene's order, so the hook only says that it has a parent.
        Label {
            id: link
            objectName: "link" + row.index
            anchors.left: mark.right
            anchors.leftMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            visible: row.itemParent >= 0
            // Pointing the way the row reads, as mirroring turns the row.
            text: LayoutMirroring.enabled ? "↲" : "↳"
            font.pixelSize: 12
            color: theme.foreground
            opacity: 0.4
        }
        Label {
            anchors.left: link.visible ? link.right : mark.right
            anchors.right: eye.left
            anchors.leftMargin: link.visible ? 4 : 10
            anchors.rightMargin: 6
            anchors.verticalCenter: parent.verticalCenter
            text: row.itemName
            elide: Text.ElideRight
            color: theme.foreground
            font.bold: row.itemActive
            opacity: row.itemVisible ? 1 : 0.45
        }

        HoverHandler {
            id: hover
            cursorShape: Qt.PointingHandCursor
        }
        MouseArea {
            anchors.fill: parent
            onClicked: (mouse) => {
                // A click in the list ends any typing, so the window's keys
                // work on what was clicked.
                if (list.keyHome)
                    list.keyHome.forceActiveFocus()
                if (mouse.modifiers & (Qt.ShiftModifier | Qt.ControlModifier))
                    backend.toggleSelected(row.itemId)
                else
                    backend.select(row.itemId)
            }
        }

        // The eye: open while the object shows, shut while it is hidden. It
        // sits above the row's own click, so it never selects.
        Item {
            id: eye
            objectName: "eye" + row.index
            anchors.right: parent.right
            anchors.rightMargin: 6
            anchors.verticalCenter: parent.verticalCenter
            width: 24
            height: 24

            Canvas {
                id: eyeMark
                anchors.centerIn: parent
                width: 16
                height: 16
                // Hidden rows always show their shut eye; shown rows only
                // when hovered or selected, so the list stays quiet.
                opacity: !row.itemVisible ? 0.7 : (hover.hovered || row.itemSelected) ? 0.7 : 0.25
                readonly property bool open: row.itemVisible
                readonly property color ink: theme.foreground
                onOpenChanged: requestPaint()
                onInkChanged: requestPaint()
                onPaint: {
                    const g = getContext("2d")
                    const w = width, h = height
                    g.reset()
                    g.strokeStyle = ink
                    g.fillStyle = ink
                    g.lineWidth = 1.5
                    g.lineCap = "round"
                    g.beginPath()
                    if (open) {
                        // An almond with its pupil.
                        g.moveTo(w * .06, h * .5)
                        g.quadraticCurveTo(w * .5, h * .02, w * .94, h * .5)
                        g.quadraticCurveTo(w * .5, h * .98, w * .06, h * .5)
                        g.stroke()
                        g.beginPath()
                        g.arc(w / 2, h / 2, w * .14, 0, Math.PI * 2)
                        g.fill()
                    } else {
                        // A closed lid with its lashes.
                        g.moveTo(w * .06, h * .42)
                        g.quadraticCurveTo(w * .5, h * .9, w * .94, h * .42)
                        g.moveTo(w * .5, h * .66); g.lineTo(w * .5, h * .86)
                        g.moveTo(w * .24, h * .6); g.lineTo(w * .14, h * .78)
                        g.moveTo(w * .76, h * .6); g.lineTo(w * .86, h * .78)
                        g.stroke()
                    }
                }
            }
            MouseArea {
                anchors.fill: parent
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    if (list.keyHome)
                        list.keyHome.forceActiveFocus()
                    backend.setVisible(row.itemId, !row.itemVisible)
                }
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
