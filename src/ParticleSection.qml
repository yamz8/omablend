import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// What the active object gives off (see particles.h), in the properties panel,
// for one with a mesh: how many, how long they last, how fast and how large,
// and a way to add some and to take them off. Each change is one undo step.
ColumnLayout {
    id: section

    property Item keyHome
    readonly property var selected: backend.selected
    readonly property var sets: selected.particles || []
    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)

    visible: selected.particles !== undefined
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

    RowLayout {
        Layout.fillWidth: true
        spacing: 4
        Label {
            Layout.fillWidth: true
            text: qsTr("Particles")
            elide: Text.ElideRight
            font.pixelSize: 12
            color: section.muted
        }
        PanelButton {
            objectName: "addParticles"
            keyHome: section.keyHome
            text: qsTr("+ Particles")
            onActivated: backend.addParticles(section.selected.id)
        }
    }
    Repeater {
        model: section.sets.length
        delegate: ColumnLayout {
            id: card
            required property int index
            readonly property var set: section.sets[index] || ({})
            Layout.fillWidth: true
            spacing: 4
            RowLayout {
                Layout.fillWidth: true
                spacing: 4
                Label {
                    Layout.fillWidth: true
                    text: card.set.name || ""
                    elide: Text.ElideRight
                    font.pixelSize: 13
                    font.bold: true
                }
                PanelButton {
                    objectName: "particles" + card.index + "Remove"
                    keyHome: section.keyHome
                    text: "×"
                    Accessible.name: qsTr("Remove %1").arg(card.set.name || "")
                    onActivated: {
                        section.keyHome.forceActiveFocus()
                        backend.removeParticles(section.selected.id, card.index)
                    }
                }
            }
            Repeater {
                model: [
                    card.set.count > 0 ? {field: "count", title: qsTr("In all"), decimals: 0} : {field: "rate", title: qsTr("A second"), decimals: 0},
                    {field: "life", title: qsTr("Life (s)"), decimals: 2},
                    {field: "speed", title: qsTr("Speed"), decimals: 2},
                    {field: "size", title: qsTr("Size"), decimals: 3}
                ]
                delegate: RowLayout {
                    id: row
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 4
                    Label {
                        Layout.fillWidth: true
                        text: row.modelData.title
                        elide: Text.ElideRight
                        font.pixelSize: 12
                    }
                    PropertyField {
                        objectName: "particles" + card.index + "_" + row.modelData.field
                        Layout.preferredWidth: 84
                        keyHome: section.keyHome
                        horizontalAlignment: TextInput.AlignRight
                        shown: section.format(card.set[row.modelData.field], row.modelData.decimals, translator.language)
                        onCommit: (id, text) => {
                            const value = section.parse(text)
                            if (!isNaN(value))
                                backend.setParticleNumber(id, card.index, row.modelData.field, value)
                        }
                    }
                }
            }
        }
    }
}
