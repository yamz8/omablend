import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The fields of the node chosen on the recipe board, each as it is typed: a
// number or a formula, three of them for x, y and z, the node it is made of, or
// one of a few words. One left empty is what it is by itself.
ColumnLayout {
    id: sheet

    property var board
    property Item keyHome
    readonly property var node: board.node || ({"fields": [], "name": "", "kind": "", "knows": []})

    spacing: 6

    RowLayout {
        Layout.fillWidth: true
        spacing: 4
        PropertyField {
            objectName: "recipeNodeName"
            Layout.fillWidth: true
            keyHome: sheet.keyHome
            shown: sheet.node.name
            subject: sheet.board.subject(sheet.node.name)
            onCommit: (id, text) => sheet.board.change({"do": "rename", "node": editSubject.name, "to": text.trim().replace(/\s+/g, "_")}, editSubject)
        }
        PanelButton {
            objectName: "recipeNodeRemove"
            keyHome: sheet.keyHome
            text: "×"
            Accessible.name: qsTr("Remove %1").arg(sheet.node.name)
            onActivated: sheet.board.change({"do": "remove", "node": sheet.node.name})
        }
    }
    Label {
        Layout.fillWidth: true
        horizontalAlignment: Text.AlignLeft
        wrapMode: Text.Wrap
        font.pixelSize: 12
        color: sheet.board.muted
        text: sheet.node.kind + ": " + (sheet.node.about || "")
    }
    Flow {
        Layout.fillWidth: true
        visible: sheet.node.makes === "mesh"
        spacing: 6
        PanelButton {
            objectName: "recipeNodeShow"
            keyHome: sheet.keyHome
            text: qsTr("Show this alone")
            on: sheet.node.shown === true && sheet.node.result !== true
            onActivated: backend.setRecipeShows(backend.selectedId, sheet.board.index, on ? sheet.board.graph.result : sheet.node.name)
        }
        PanelButton {
            objectName: "recipeNodeResult"
            keyHome: sheet.keyHome
            text: qsTr("Make it the result")
            on: sheet.node.result === true
            onActivated: sheet.board.change({"do": "result", "node": sheet.node.name})
        }
    }

    Repeater {
        model: sheet.node.fields.length
        delegate: ColumnLayout {
            id: row
            required property int index
            readonly property var field: sheet.node.fields[index] || ({"texts": [], "choices": [], "takes": "", "name": ""})
            Layout.fillWidth: true
            spacing: 2

            function set(texts) { sheet.board.change({"do": "field", "node": sheet.node.name, "field": field.name, "texts": texts}) }

            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                text: row.field.name
                font.pixelSize: 12
                opacity: row.field.given ? 1 : 0.6
                HoverHandler { id: over }
                ToolTip.visible: over.hovered
                ToolTip.text: row.field.about || ""
                ToolTip.delay: 300
            }
            PanelButton {
                id: choose
                objectName: "recipeChoose_" + row.field.name
                Layout.fillWidth: true
                visible: row.field.takes === "link" || row.field.takes === "word"
                keyHome: sheet.keyHome
                text: row.field.texts[0] || qsTr("Choose")
                onActivated: {
                    choices.wanted = true
                    choices.popup(choose, 0, choose.height)
                }
                Menu {
                    id: choices
                    // Made when first asked for: a large recipe has hundreds.
                    property bool wanted: false
                    height: Math.min(implicitHeight, 320)
                    Repeater {
                        model: choices.wanted ? row.field.choices : []
                        delegate: MenuItem {
                            required property string modelData
                            objectName: "recipeChoice_" + modelData
                            text: modelData
                            height: 28
                            font.pixelSize: 12
                            onTriggered: row.set([modelData])
                        }
                    }
                }
            }
            PanelButton {
                objectName: "recipeField_" + row.field.name + "_flag"
                visible: row.field.takes === "flag"
                keyHome: sheet.keyHome
                on: row.field.texts[0] === "true"
                text: on ? qsTr("Yes") : qsTr("No")
                onActivated: row.set([on ? "false" : "true"])
            }
            Repeater {
                model: ["number", "links", "points"].includes(row.field.takes) ? row.field.texts.length : 0
                delegate: PropertyField {
                    required property int index
                    objectName: "recipeField_" + row.field.name + (row.field.texts.length > 1 ? "_" + "xyz"[index] : "")
                    Layout.fillWidth: true
                    keyHome: sheet.keyHome
                    shown: row.field.texts[index] || ""
                    leftPadding: row.field.texts.length > 1 ? 22 : 8
                    Label {
                        visible: row.field.texts.length > 1
                        x: 8
                        anchors.verticalCenter: parent.verticalCenter
                        text: "xyz"[index] || ""
                        font.pixelSize: 12
                        color: sheet.board.muted
                    }
                    opacity: row.field.given || activeFocus ? 1 : 0.6
                    subject: sheet.board.subject(sheet.node.name)
                    // One of its texts, the others as they are by then. Emptied, the
                    // whole field goes back to what it is by itself.
                    onCommit: (id, text) => sheet.board.change({"do": "field", "node": editSubject.name, "field": row.field.name,
                                                                "at": index, "text": text}, editSubject)
                }
            }
        }
    }
    Label {
        Layout.fillWidth: true
        visible: sheet.node.knows !== undefined && sheet.node.knows.length > 0
        horizontalAlignment: Text.AlignLeft
        wrapMode: Text.Wrap
        font.pixelSize: 12
        color: sheet.board.muted
        text: qsTr("Formulas here can also use %1.").arg((sheet.node.knows || []).join(", "))
    }
}
