import QtQuick
import QtQuick.Controls

// Looking through the active camera: the render's frame, as wide as the
// render is, with what falls outside it dimmed, so it is plain what will be
// in the picture. It is drawn over the view and never part of a render.
Item {
    id: frame

    // The frame in the view's pixels, empty when not looking through.
    property rect area

    visible: area.width > 0 && area.height > 0

    readonly property color shade: Qt.rgba(theme.background.r, theme.background.g, theme.background.b, 0.55)

    Rectangle { x: 0; y: 0; width: parent.width; height: frame.area.y; color: frame.shade }
    Rectangle {
        x: 0; y: frame.area.y + frame.area.height
        width: parent.width; height: parent.height - y
        color: frame.shade
    }
    Rectangle { x: 0; y: frame.area.y; width: frame.area.x; height: frame.area.height; color: frame.shade }
    Rectangle {
        x: frame.area.x + frame.area.width; y: frame.area.y
        width: parent.width - x; height: frame.area.height
        color: frame.shade
    }

    Label {
        x: frame.area.x + 8
        y: frame.area.y + 6
        text: qsTr("Camera view · 0 goes back")
        font.pixelSize: 12
        color: theme.foreground
    }

    Rectangle {
        objectName: "cameraFrameBorder"
        x: frame.area.x
        y: frame.area.y
        width: frame.area.width
        height: frame.area.height
        color: "transparent"
        border.width: 1
        border.color: theme.foreground
    }
}
