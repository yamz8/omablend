import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The active object's parts in the properties panel, for one made of parts that
// flow into one another: how softly they do and how finely it is drawn, and
// each part by name with a softness of its own. Each change is one undo step.
ColumnLayout {
    id: section

    property Item keyHome
    readonly property var blend: backend.blend
    readonly property bool isBlend: blend.parts !== undefined
    readonly property var parts: blend.parts || []
    readonly property int most: 24
    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)

    visible: isBlend
    spacing: 6

    // The language is an argument so a binding that formats re-renders when
    // it changes, even though only Qt.locale() reads it.
    function format(number, language) {
        void language
        return Number(number || 0).toLocaleString(Qt.locale(), "f", 3)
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

    component Name: Label {
        Layout.fillWidth: true
        horizontalAlignment: Text.AlignLeft
        elide: Text.ElideRight
        font.pixelSize: 12
        color: section.muted
    }

    // A number of the whole, or of one part.
    component Value: PropertyField {
        id: value
        property string part
        property string field: "soft"
        property real number
        keyHome: section.keyHome
        // What is typed goes to the part it was typed for, though another has
        // come to its place by then.
        subject: part
        shown: section.format(number, translator.language)
        onCommit: (id, text) => {
            const number = section.parse(text)
            if (!isNaN(number))
                backend.setBlendValue(id, value.editSubject, value.field, number)
        }
        function nudge(by) {
            const number = section.parse(text)
            if (!isNaN(number))
                text = section.format(Math.max(0, number + by * 0.01), translator.language)
        }
        Keys.onUpPressed: nudge(1)
        Keys.onDownPressed: nudge(-1)
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: 6
        ColumnLayout {
            Layout.preferredWidth: 1
            spacing: 4
            Name { text: qsTr("Softness") }
            Value { objectName: "blend_soft"; Layout.fillWidth: true; number: section.blend.soft || 0 }
        }
        ColumnLayout {
            Layout.preferredWidth: 1
            spacing: 4
            Name { text: qsTr("Detail") }
            Value { objectName: "blend_detail"; Layout.fillWidth: true; field: "detail"; number: section.blend.detail || 0 }
        }
    }
    Name { text: qsTr("Parts and how soft each is") }
    Repeater {
        // By place, so that a field stays when its number changes.
        model: section.isBlend ? Math.min(section.parts.length, section.most) : 0
        delegate: RowLayout {
            id: row
            required property int index
            readonly property var part: section.parts[index] || {}
            Layout.fillWidth: true
            spacing: 6
            Label {
                objectName: "blendPart_" + row.index
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                horizontalAlignment: Text.AlignLeft
                elide: Text.ElideRight
                font.pixelSize: 12
                color: row.part.hidden ? theme.colors.orange : theme.foreground
                text: row.part.hidden ? qsTr("%1 (can't be seen)").arg(row.part.name || "")
                    : row.part.cut ? qsTr("%1 (cuts)").arg(row.part.name || "") : row.part.name || ""
            }
            Value {
                objectName: "blendSoft_" + row.index
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                part: row.part.name || ""
                number: row.part.soft || 0
            }
        }
    }
    Name {
        visible: section.parts.length > section.most
        text: qsTr("and %1 more").arg(section.parts.length - section.most)
    }
    PanelButton {
        objectName: "blendToMesh"
        keyHome: section.keyHome
        text: qsTr("Make a mesh of it")
        onActivated: backend.blendToMesh(backend.selectedId)
    }
}
