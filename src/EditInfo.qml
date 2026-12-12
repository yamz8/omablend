import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Edit mode in the side panel: how much of the edited mesh is selected, as
// vertices, edges and faces, and how to select more.
ColumnLayout {
    id: info

    readonly property var counts: backend.editCounts
    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)

    spacing: 4

    // Counts in the language's own digits. The language is passed in so a
    // binding that calls this reads it, and re-renders on a switch.
    function number(n, language) {
        return Number(n || 0).toLocaleString(Qt.locale(), 'f', 0)
    }

    Label {
        text: qsTr("Editing the mesh")
        font.pixelSize: 12
        color: info.muted
    }

    GridLayout {
        Layout.fillWidth: true
        columns: 2
        columnSpacing: 12
        rowSpacing: 2

        Repeater {
            model: [
                { name: "Vertices", mode: "vertex", label: qsTr("Vertices"), selected: info.counts.selectedVertices, total: info.counts.vertices },
                { name: "Edges", mode: "edge", label: qsTr("Edges"), selected: info.counts.selectedEdges, total: info.counts.edges },
                { name: "Faces", mode: "face", label: qsTr("Faces"), selected: info.counts.selectedFaces, total: info.counts.faces }
            ]
            delegate: RowLayout {
                id: line
                required property var modelData
                Layout.columnSpan: 2
                Layout.fillWidth: true
                spacing: 12
                Label {
                    Layout.fillWidth: true
                    text: line.modelData.label
                    // The mode in use reads strongest.
                    font.bold: backend.elementMode === line.modelData.mode
                }
                Label {
                    objectName: "editSelected" + line.modelData.name
                    text: qsTr("%1 of %2").arg(info.number(line.modelData.selected, translator.language))
                                                .arg(info.number(line.modelData.total, translator.language))
                    color: line.modelData.selected > 0 ? theme.foreground : info.muted
                }
            }
        }
    }

    Label {
        Layout.fillWidth: true
        horizontalAlignment: Text.AlignLeft
        wrapMode: Text.Wrap
        text: qsTr("Click to select, Shift+click to add. Tab goes back to the object.")
        font.pixelSize: 12
        color: info.muted
    }
}
