import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The slim line at the bottom: the mode, the file and whether it has unsaved
// changes, how many objects there are and how many are selected when that is
// more than one, and either what went wrong or, while
// a transform is being dragged out, the keys that steer it. In edit mode it
// names the element mode and lists edit mode's keys. It names the view mode
// beside the mode, and says when an import is being read or left faces out.
Rectangle {
    id: status

    // The viewport's transform ("", "grab", "rotate", "scale") and the axis
    // it is locked to ("", "x", "y", "z").
    property string mode
    property string axis
    // The exact amount typed so far, if any.
    property string typed
    // How wide an inset or a bevel is, and a bevel's segments or a cut's loops.
    property real shapeAmount: 0
    property int shapePieces: 1
    // The viewport's view mode: "solid", "wireframe", "material" or
    // "traced", and how far the last has come (a TracedView).
    property string viewMode: "solid"
    property var traced: null
    // The viewport's SculptTool, and what its brushes are called.
    property var sculpt: null
    property Brushes brushes
    // What a key action just did ("Key set at frame 12"), for a moment;
    // the window clears it.
    property string message: ""
    // Said quietly while there is nothing else to say: a key's ease.
    property string hint: ""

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
            return axis === "" ? qsTr("Moving freely") : axis === "normal" ? qsTr("Moving along the normal")
                 : qsTr("Moving along %1").arg(along)
        if (mode === "rotate")
            return axis === "" ? qsTr("Rotating freely") : axis === "normal" ? qsTr("Rotating around the normal")
                 : qsTr("Rotating around %1").arg(along)
        if (mode === "scale")
            return axis === "" ? qsTr("Scaling evenly") : axis === "normal" ? qsTr("Scaling along the normal")
                 : qsTr("Scaling along %1").arg(along)
        if (mode === "size")
            return qsTr("Changing the thickness")
        if (mode === "tilt")
            return qsTr("Twisting")
        const wide = shapeAmount.toLocaleString(Qt.locale(), "f", 3)
        if (mode === "inset")
            return qsTr("Insetting by %1").arg(typed || wide)
        if (mode === "bevel")
            return qsTr("Bevelling by %1, %Ln segments", "", shapePieces).arg(typed || wide)
        if (mode === "cut")
            return qsTr("Cutting %Ln loops", "", shapePieces)
        return ""
    }

    readonly property bool shaping: mode === "inset" || mode === "bevel" || mode === "cut"
    readonly property string shapeHint: mode === "inset" ? qsTr("Type an exact amount · Return confirms · Escape cancels")
        : mode === "bevel" ? qsTr("Type an exact amount · ↑ ↓ change the segments · Return confirms · Escape cancels")
        : qsTr("Type how many, or ↑ ↓ · Move to slide · Return confirms · Escape cancels")

    readonly property bool curved: backend.curve.points !== undefined
    readonly property string modeText: {
        if (!backend.editing)
            return qsTr("Object mode")
        if (backend.sculpting)
            return qsTr("Sculpt mode: %1").arg(sculpt && brushes ? brushes.of(sculpt.working).name : "")
        if (curved)
            return qsTr("Edit mode: curve")
        if (backend.elementMode === "edge")
            return qsTr("Edit mode: edges")
        if (backend.elementMode === "face")
            return qsTr("Edit mode: faces")
        return qsTr("Edit mode: vertices")
    }
    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
    readonly property string viewText: viewMode === "wireframe" ? qsTr("Wireframe")
                                     : viewMode === "material" ? qsTr("Material preview")
                                     : viewMode === "traced" ? tracedText : qsTr("Solid")
    readonly property string tracedText: !traced || (!traced.shown && !traced.failed) ? qsTr("Traced: starting")
                                       : traced.failed ? qsTr("Traced: this scene can't be traced")
                                       : traced.samples < traced.wanted ? qsTr("Traced: %1 of %2").arg(traced.samples).arg(traced.wanted)
                                       : qsTr("Traced")
    // What is still worth saying when nothing has gone wrong: an import
    // under way, which holds the keys, or what the last one left out.
    // A light shines only in the material preview, so one selected in
    // another view says where to look, or it seems to do nothing.
    readonly property bool lightUnseen: (viewMode === "solid" || viewMode === "wireframe")
                                        && ["sun", "point", "spot", "area"].includes(backend.selected.kind)
    // A key action's message is the newest thing to say, so it comes first.
    readonly property string adjustText: !sculpt || sculpt.adjusting === "" ? ""
        : sculpt.adjusting === "size" ? qsTr("Brush size %1 · Click or Return keeps it · Escape puts it back").arg(Number(sculpt.size).toLocaleString(Qt.locale(), "f", 0))
        : qsTr("Brush strength %1 · Click or Return keeps it · Escape puts it back").arg(Number(sculpt.strength).toLocaleString(Qt.locale(), "f", 2))
    readonly property string noticeText: adjustText !== "" ? adjustText : backend.importing ? qsTr("Reading the file…")
                                       : message !== "" ? message
                                       : backend.notice !== "" ? backend.notice
                                       : lightUnseen ? qsTr("Lights shine in the material preview: Z changes the view") : ""

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 12
        anchors.rightMargin: 12
        spacing: 16

        Label {
            objectName: "statusMode"
            text: status.modeText
            font.pixelSize: 12
            font.bold: backend.editing
            color: backend.editing ? theme.accent : status.muted
        }
        Label {
            objectName: "statusView"
            text: status.viewText
            font.pixelSize: 12
            color: status.muted
        }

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
        Label {
            objectName: "statusSelected"
            visible: status.mode === "" && backend.selectedCount > 1
            text: qsTr("%Ln selected", "", backend.selectedCount)
            font.pixelSize: 12
            color: theme.accent
        }

        // While a transform is under way its keys matter most; otherwise the
        // last error, if any.
        Label {
            objectName: "statusHint"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            visible: status.mode !== ""
            text: status.transformText + (status.typed === "" || status.shaping ? "" : ": " + status.typed + (status.mode === "rotate" || status.mode === "tilt" ? "°" : status.mode === "scale" || status.mode === "size" ? "×" : ""))
                + "  ·  " + (status.shaping ? status.shapeHint : status.mode === "size" || status.mode === "tilt" ? qsTr("Type an exact amount · Return confirms · Escape cancels") : qsTr("X, Y or Z locks an axis · Type an exact amount · Ctrl snaps · Return confirms · Escape cancels"))
            elide: Text.ElideRight
            font.pixelSize: 12
            color: theme.accent
        }
        Label {
            objectName: "statusError"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            visible: status.mode === "" && backend.error !== "" && !backend.importing
            text: backend.error
            elide: Text.ElideRight
            font.pixelSize: 12
            color: theme.colors.red
        }
        Label {
            objectName: "statusNotice"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            visible: status.mode === "" && (backend.error === "" || backend.importing) && status.noticeText !== ""
            text: status.noticeText
            elide: Text.ElideRight
            font.pixelSize: 12
            color: theme.accent
        }
        // Edit mode's keys, while there is nothing more pressing to say.
        Label {
            objectName: "statusEditHint"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            visible: status.mode === "" && (backend.error === "" || backend.importing) && status.noticeText === "" && backend.editing
            text: backend.sculpting ? qsTr("Drag to sculpt · Ctrl turns the brush round · Shift smooths · F size · Shift+F strength · Tab done")
                : status.curved ? qsTr("Drag points and handles · Ctrl+click adds a point · E extend · W split · V corner · C close · Tab done")
                : qsTr("1 2 3 vertices, edges, faces · A all · E extrude · W subdivide · X delete · Tab done")
            elide: Text.ElideRight
            font.pixelSize: 12
            color: status.muted
        }
        Label {
            objectName: "statusQuiet"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            visible: status.mode === "" && (backend.error === "" || backend.importing) && status.noticeText === "" && !backend.editing
            text: status.hint
            elide: Text.ElideRight
            font.pixelSize: 12
            color: status.muted
        }
        Label {
            visible: status.mode === ""
            text: qsTr("? for shortcuts")
            font.pixelSize: 12
            color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
        }
    }
}
