import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The slim line at the bottom: the file and whether it has unsaved changes,
// how many objects there are, and either what went wrong or, while a
// transform is being dragged out, the keys that steer it.
Rectangle {
    id: status

    // The viewport's transform ("", "grab", "rotate", "scale") and the axis
    // it is locked to ("", "x", "y", "z").
    property string mode
    property string axis

    implicitHeight: 28
    color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.05)

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: 1
        color: theme.colors.selection
    }

    // Whole sentences per transform, so each language can order the words
    // its own way.
    readonly property string transformText: {
        const along = axis.toUpperCase()
        if (mode === "grab")
            return axis === "" ? qsTr("Moving freely") : qsTr("Moving along %1").arg(along)
        if (mode === "rotate")
            return axis === "" ? qsTr("Rotating freely") : qsTr("Rotating around %1").arg(along)
        if (mode === "scale")
            return axis === "" ? qsTr("Scaling evenly") : qsTr("Scaling along %1").arg(along)
        return ""
    }

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 12
        anchors.rightMargin: 12
        spacing: 16

        // During a transform the line is all about it.
        Label {
            objectName: "statusFile"
            visible: status.mode === ""
            Layout.maximumWidth: status.width / 3
            text: (backend.fileName || qsTr("Untitled")) + (backend.dirty ? " ●" : "")
            elide: Text.ElideMiddle
            font.pixelSize: 12
        }
        Label {
            objectName: "statusCount"
            visible: status.mode === ""
            text: qsTr("%Ln objects", "", backend.count)
            font.pixelSize: 12
            color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
        }

        // While a transform is under way its keys matter most; otherwise the
        // last error, if any.
        Label {
            objectName: "statusHint"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            visible: status.mode !== ""
            text: status.transformText + "  ·  " + qsTr("X, Y or Z locks an axis · Ctrl snaps · Return confirms · Escape cancels")
            elide: Text.ElideRight
            font.pixelSize: 12
            color: theme.accent
        }
        Label {
            objectName: "statusError"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            visible: status.mode === "" && backend.error !== ""
            text: backend.error
            elide: Text.ElideRight
            font.pixelSize: 12
            color: theme.colors.red
        }
        Item {
            Layout.fillWidth: true
            visible: status.mode === "" && backend.error === ""
        }
        Label {
            visible: status.mode === ""
            text: qsTr("? for shortcuts")
            font.pixelSize: 12
            color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
        }
    }
}
