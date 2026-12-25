import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The materials of an object (see materialparts.h), above its colour in the
// properties panel: its own, and each its faces may wear besides. The one
// chosen here is what the colour, the material and the texture under it show
// and change. In edit mode the selected faces can be given the chosen one.
// Tab reaches the list, where Up and Down choose.
ColumnLayout {
    id: section

    property Item keyHome
    readonly property var selected: backend.selectedMaterial
    readonly property var parts: selected.parts || []
    readonly property string chosen: backend.materialPart
    readonly property var chosenPart: parts.find(part => part.name === chosen)
    readonly property int faces: backend.editing ? backend.editCounts.selectedFaces || 0 : 0
    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)

    visible: selected.id !== undefined && backend.selectedCount === 1
    spacing: 4

    // One that a joined object brings is changed there: a click selects it,
    // and the keys, which only look through the list, pass it by.
    function joined(index) {
        const part = index > 0 ? parts[index - 1] : undefined
        return part !== undefined && part.joinedId >= 0 ? part.joinedId : -1
    }
    function step(by) {
        let index = list.current + by
        while (index > 0 && index <= parts.length && joined(index) >= 0)
            index += by
        choose(index)
    }
    function choose(index) {
        if (index >= 0 && index <= parts.length)
            backend.materialPart = index === 0 ? "" : parts[index - 1].name
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: 4
        Label {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            text: qsTr("Materials")
            elide: Text.ElideRight
            font.pixelSize: 12
            color: section.muted
        }
        PanelButton {
            objectName: "addMaterial"
            keyHome: section.keyHome
            text: "+"
            Accessible.name: qsTr("Add a material")
            onActivated: backend.addMaterialPart()
        }
    }

    FocusScope {
        id: list
        objectName: "materialList"
        Layout.fillWidth: true
        implicitHeight: rows.implicitHeight + 4
        visible: section.parts.length > 0
        activeFocusOnTab: true
        // The window reads this to keep its single keys off.
        readonly property bool holdsKeys: true
        readonly property int current: section.parts.findIndex(part => part.name === section.chosen) + 1

        Keys.onUpPressed: section.step(-1)
        Keys.onDownPressed: section.step(1)
        Keys.onReturnPressed: section.keyHome.forceActiveFocus()
        Keys.onEnterPressed: section.keyHome.forceActiveFocus()
        Keys.onEscapePressed: section.keyHome.forceActiveFocus()

        Rectangle {
            anchors.fill: parent
            radius: Math.min(4, theme.radius)
            color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.06)
            border.width: 1
            border.color: list.activeFocus ? theme.accent : theme.colors.selection
        }
        Column {
            id: rows
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 2

            Repeater {
                model: section.parts.length + 1
                delegate: Rectangle {
                    id: row
                    required property int index
                    readonly property var part: index === 0 ? undefined : section.parts[index - 1]
                    readonly property bool current: list.current === index
                    objectName: "materialRow" + index
                    width: rows.width
                    height: 24
                    radius: Math.min(3, theme.radius)
                    color: current ? theme.accent : "transparent"

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 6
                        anchors.rightMargin: 6
                        spacing: 6
                        Rectangle {
                            Layout.preferredWidth: 14
                            Layout.preferredHeight: 14
                            radius: Math.min(3, theme.radius)
                            color: row.part ? row.part.color : section.selected.ownColor || "transparent"
                            border.width: 1
                            border.color: theme.colors.selection
                        }
                        Label {
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignLeft
                            text: row.part ? row.part.name : qsTr("The object's own")
                            elide: Text.ElideRight
                            font.pixelSize: 12
                            color: row.current ? theme.accentForeground : theme.foreground
                        }
                        // How many faces wear it.
                        Label {
                            text: Number(row.part ? row.part.faces : section.selected.ownFaces || 0).toLocaleString(Qt.locale(translator.language), "f", 0)
                            font.pixelSize: 11
                            opacity: 0.7
                            color: row.current ? theme.accentForeground : theme.foreground
                        }
                    }
                    TapHandler {
                        onTapped: {
                            section.keyHome.forceActiveFocus()
                            if (section.joined(row.index) >= 0)
                                backend.select(section.joined(row.index))
                            else
                                section.choose(row.index)
                        }
                    }
                }
            }
        }
    }

    RowLayout {
        Layout.fillWidth: true
        visible: section.chosenPart !== undefined && !section.chosenPart.fromRecipe
        spacing: 4
        PropertyField {
            objectName: "materialName"
            Layout.fillWidth: true
            keyHome: section.keyHome
            shown: section.chosen
            onCommit: (id, text) => backend.renamePart(id, section.chosen, text.trim())
        }
        PanelButton {
            objectName: "removeMaterial"
            keyHome: section.keyHome
            text: "×"
            Accessible.name: qsTr("Remove %1").arg(section.chosen)
            onActivated: backend.removePart(section.selected.id, section.chosen)
        }
    }

    PanelButton {
        objectName: "paintFaces"
        Layout.fillWidth: true
        visible: section.parts.length > 0 && section.faces > 0
        keyHome: section.keyHome
        text: qsTr("Give it to the selected faces")
        onActivated: backend.paintSelectedFaces()
    }
    Label {
        Layout.fillWidth: true
        visible: section.chosenPart !== undefined && section.chosenPart.faces === 0 && section.faces === 0
        horizontalAlignment: Text.AlignLeft
        wrapMode: Text.Wrap
        text: qsTr("No face wears it yet. Select some in edit mode to give it to them.")
        font.pixelSize: 11
        color: section.muted
    }
}
