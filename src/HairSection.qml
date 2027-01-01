import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// What grows on the active object (see hair.h), in the properties panel, for
// one with a mesh: how many strands, how long, in which colours and in what wind, and a way to
// have some grow and to take them off. Each change is one undo step.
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
        // It belongs to the row above, and is set in under it.
        property bool detail: false

        Layout.fillWidth: true
        spacing: 4
        Label {
            Layout.fillWidth: true
            Layout.leftMargin: numberRow.detail ? 10 : 0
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

    // One of its colours, as a swatch and a field for its hex.
    component ColorRow: RowLayout {
        id: colorRow
        property int place
        property string field
        property string title
        // Empty where it has none of its own; `seen` is what grows there then,
        // and `without` says so in the field. Emptying the field takes it away.
        property string value
        property color seen: "transparent"
        property string without
        property bool detail: false

        Layout.fillWidth: true
        spacing: 4
        Label {
            Layout.fillWidth: true
            Layout.leftMargin: colorRow.detail ? 10 : 0
            text: colorRow.title
            elide: Text.ElideRight
            font.pixelSize: 12
        }
        Rectangle {
            objectName: "hair" + colorRow.place + "_" + colorRow.field + "Swatch"
            Layout.preferredWidth: 24
            Layout.preferredHeight: 24
            radius: Math.min(4, theme.radius)
            color: colorRow.value !== "" ? colorRow.value : colorRow.seen
            border.width: 1
            border.color: theme.colors.selection
        }
        PropertyField {
            objectName: "hair" + colorRow.place + "_" + colorRow.field
            Layout.preferredWidth: 104
            keyHome: section.keyHome
            shown: colorRow.value
            emptyText: colorRow.without
            // A hex colour with or without its #; anything else is ignored.
            onCommit: (id, text) => {
                const typed = text.trim().replace(/^#/, "")
                if (/^([0-9a-fA-F]{3}|[0-9a-fA-F]{6})$/.test(typed))
                    backend.setHairColor(id, colorRow.place, colorRow.field, "#" + typed)
                else if (text.trim() === "")
                    backend.setHairColor(id, colorRow.place, colorRow.field, "")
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
            ColorRow {
                place: card.index
                field: "color"
                title: qsTr("Color")
                value: card.hair.color || ""
            }
            ColorRow {
                place: card.index
                field: "tipColor"
                title: qsTr("Tip")
                value: card.hair.tipColor || ""
                seen: card.hair.color || "transparent"
                without: qsTr("As the root")
            }
            NumberRow {
                place: card.index
                field: "shades"
                title: qsTr("Light and dark")
                value: card.hair.shades || 0
                decimals: 2
            }
            // Some of the strands in a colour of their own, with its settings
            // under it once there is one.
            ColorRow {
                id: others
                place: card.index
                field: "otherColor"
                title: qsTr("Some others")
                value: card.hair.otherColor || ""
                without: qsTr("None")
            }
            ColorRow {
                place: card.index
                field: "otherTip"
                title: qsTr("Tip")
                detail: true
                visible: others.value !== ""
                value: card.hair.otherTip || ""
                seen: others.value !== "" ? others.value : "transparent"
                without: qsTr("As the root")
            }
            NumberRow {
                place: card.index
                field: "otherShare"
                title: qsTr("Share of them")
                detail: true
                visible: others.value !== ""
                value: card.hair.otherShare || 0
                decimals: 2
            }
            // How fast the air goes, and which way and how evenly once it does.
            NumberRow {
                place: card.index
                field: "wind"
                title: qsTr("Wind")
                value: card.hair.wind || 0
                decimals: 1
            }
            NumberRow {
                place: card.index
                field: "windWay"
                title: qsTr("Way, X to Z (°)")
                detail: true
                visible: card.hair.wind > 0
                value: card.hair.windWay || 0
            }
            NumberRow {
                place: card.index
                field: "gust"
                title: qsTr("Gusts")
                detail: true
                visible: card.hair.wind > 0
                value: card.hair.gust || 0
                decimals: 2
            }
        }
    }
}
