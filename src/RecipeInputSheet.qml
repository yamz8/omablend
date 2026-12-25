import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The inputs of the recipe on the board: the numbers a person changes on the
// object's card, each with what it starts as and its limits, and the objects it
// is made with. What an object has set for one is on its card.
ColumnLayout {
    id: sheet

    property var board
    property Item keyHome
    readonly property var inputs: board.graph.inputs || []

    spacing: 6

    function parse(text) {
        const number = Number(text.trim().replace(",", "."))
        return text.trim() === "" || !isFinite(number) ? NaN : number
    }

    Label {
        text: qsTr("Inputs")
        font.pixelSize: 12
        color: sheet.board.muted
    }
    Repeater {
        model: sheet.inputs.length
        delegate: ColumnLayout {
            id: row
            required property int index
            readonly property var input: sheet.inputs[index] || ({"name": ""})
            Layout.fillWidth: true
            spacing: 2

            function set(fields, on) { sheet.board.change({"do": "input", "node": on ? on.name : input.name, "fields": fields}, on) }

            component Limit: PropertyField {
                property string what
                objectName: "recipeInput_" + row.input.name + "_" + what
                Layout.fillWidth: true
                Layout.preferredWidth: 60
                horizontalAlignment: TextInput.AlignRight
                keyHome: sheet.keyHome
                subject: sheet.board.subject(row.input.name)
                shown: row.input[what] !== undefined ? String(Math.round(row.input[what] * 1e6) / 1e6) : ""
                onCommit: (id, text) => {
                    const value = sheet.parse(text)
                    if (!isNaN(value))
                        row.set({[what]: value}, editSubject)
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 4
                PropertyField {
                    objectName: "recipeInput_" + row.input.name
                    Layout.fillWidth: true
                    keyHome: sheet.keyHome
                    shown: row.input.name
                    subject: sheet.board.subject(row.input.name)
                    onCommit: (id, text) => sheet.board.change({"do": "rename", "node": editSubject.name, "to": text.trim().replace(/\s+/g, "_")}, editSubject)
                }
                PanelButton {
                    objectName: "recipeInput_" + row.input.name + "_whole"
                    visible: row.input.object !== true
                    keyHome: sheet.keyHome
                    text: qsTr("Whole")
                    on: row.input.whole === true
                    onActivated: row.set({"whole": !on})
                }
                PanelButton {
                    objectName: "recipeInput_" + row.input.name + "_remove"
                    keyHome: sheet.keyHome
                    text: "×"
                    Accessible.name: qsTr("Remove %1").arg(row.input.name)
                    onActivated: sheet.board.change({"do": "removeInput", "node": row.input.name})
                }
            }
            RowLayout {
                Layout.fillWidth: true
                visible: row.input.object !== true
                spacing: 4
                Limit { what: "least" }
                Label { text: "≤"; font.pixelSize: 12; color: sheet.board.muted }
                Limit { what: "value" }
                Label { text: "≤"; font.pixelSize: 12; color: sheet.board.muted }
                Limit { what: "most" }
            }
            Label {
                visible: row.input.object === true
                text: qsTr("another object")
                font.pixelSize: 12
                color: sheet.board.muted
            }
        }
    }
    PropertyField {
        objectName: "recipeAddInput"
        Layout.fillWidth: true
        keyHome: sheet.keyHome
        shown: ""
        placeholderText: qsTr("Add one: width = 2.1")
        subject: sheet.board.subject("")
        onCommit: (id, typed) => {
            const parts = typed.match(/^\s*([^=\s]+)\s*(?:=\s*(.+))?$/)
            const value = parts && parts[2] ? sheet.parse(parts[2]) : 1
            if (parts && !isNaN(value))
                sheet.board.change({"do": "input", "node": parts[1], "fields": {"value": value}}, editSubject)
        }
    }
    PanelButton {
        objectName: "recipeAddObject"
        keyHome: sheet.keyHome
        text: qsTr("Add an object to make it with")
        onActivated: {
            let name = "other"
            for (let at = 2; sheet.inputs.some(one => one.name === name) || sheet.board.nodes.some(one => one.name === name); ++at)
                name = "other_" + at
            sheet.board.change({"do": "input", "node": name, "fields": {"object": true}})
        }
    }
}
