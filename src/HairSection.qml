import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// What grows on the active object (see hair.h), in the properties panel, for
// one with a mesh: how many strands and how long, and a way to have some grow
// and to take them off. Each change is one undo step.
ColumnLayout {
    id: section

    property Item keyHome
    readonly property var selected: backend.selected
    readonly property var hairs: selected.hairs || []
    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)

    visible: selected.hairs !== undefined
    spacing: 6

    // The language is an argument so a binding that formats re-renders when
    // it changes, even though only Qt.locale() reads it.
    function format(number, decimals, language) {
        void language
        return Number(number || 0).toLocaleString(Qt.locale(), "f", decimals)
    }
    function parse(text) {
        const trimmed = text.trim()
        if (trimmed === "")
            return NaN
        try {
            return Number.fromLocaleString(Qt.locale(), trimmed)
        } catch (error) {
            const number = Number(trimmed)
            return isFinite(number) ? number : NaN
        }
    }

    component NumberRow: RowLayout {
        id: numberRow
        property int place
        property string field
        property string title
        property real value
        property int decimals: 0

        Layout.fillWidth: true
        spacing: 4
        Label {
            Layout.fillWidth: true
            text: numberRow.title
            elide: Text.ElideRight
            font.pixelSize: 12
        }
        PropertyField {
            objectName: "hair" + numberRow.place + "_" + numberRow.field
            Layout.preferredWidth: 84
            keyHome: section.keyHome
            horizontalAlignment: TextInput.AlignRight
            shown: section.format(numberRow.value, numberRow.decimals, translator.language)
            onCommit: (id, text) => {
                const value = section.parse(text)
                if (!isNaN(value))
                    backend.setHairNumber(id, numberRow.place, numberRow.field, value)
            }
        }
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: 4
        Label {
            Layout.fillWidth: true
            text: qsTr("Hair")
            elide: Text.ElideRight
            font.pixelSize: 12
            color: section.muted
        }
        PanelButton {
            objectName: "addHair"
            keyHome: section.keyHome
            text: qsTr("+ Hair")
            onActivated: backend.addHair(section.selected.id)
        }
    }
    Repeater {
        model: section.hairs.length
        delegate: ColumnLayout {
            id: card
            required property int index
            readonly property var hair: section.hairs[index] || ({})
            Layout.fillWidth: true
            spacing: 4
            RowLayout {
                Layout.fillWidth: true
                spacing: 4
                Label {
                    Layout.fillWidth: true
                    text: card.hair.name || ""
                    elide: Text.ElideRight
                    font.pixelSize: 13
                    font.bold: true
                }
                PanelButton {
                    objectName: "hair" + card.index + "Remove"
                    keyHome: section.keyHome
                    text: "×"
                    Accessible.name: qsTr("Remove %1").arg(card.hair.name || "")
                    onActivated: {
                        section.keyHome.forceActiveFocus()
                        backend.removeHair(section.selected.id, card.index)
                    }
                }
            }
            NumberRow {
                place: card.index
                field: "strands"
                title: qsTr("Strands")
                value: card.hair.strands || 0
            }
            NumberRow {
                place: card.index
                field: "length"
                title: qsTr("Length")
                value: card.hair.length || 0
                decimals: 3
            }
        }
    }
}
