import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The active object's numbers and the path it follows (see rig.h), in the
// properties panel. A number has a name, and any field that shows it can be
// driven takes a formula of such names after "=". With a curve selected as
// well, the object can be made to follow it. Each change is one undo step.
ColumnLayout {
    id: section

    property Item keyHome
    readonly property var selected: backend.selected
    readonly property var numbers: selected.numbers || []
    readonly property var follow: selected.follow
    readonly property bool follows: follow !== undefined
    readonly property bool canFollow: backend.selectedCount > 1 && backend.pathToFollow(backend.selectedIds) >= 0
    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)

    spacing: 6

    // The language is an argument so a binding that formats re-renders when
    // it changes, even though only Qt.locale() reads it.
    function format(number, language) {
        void language
        const whole = Math.round((number || 0) * 1000) / 1000
        return whole.toLocaleString(Qt.locale(), "f", Number.isInteger(whole) ? 0 : 3)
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

    Name { text: qsTr("Numbers") }
    Repeater {
        model: section.numbers.length
        delegate: RowLayout {
            id: numberRow
            required property int index
            readonly property var number: section.numbers[index] || ({})
            Layout.fillWidth: true
            spacing: 4
            Label {
                Layout.fillWidth: true
                text: numberRow.number.name || ""
                elide: Text.ElideRight
                font.pixelSize: 12
            }
            KeyMarker {
                channel: "number." + numberRow.number.name
                keyHome: section.keyHome
            }
            PropertyField {
                objectName: "number_" + numberRow.number.name
                Layout.preferredWidth: 120
                horizontalAlignment: TextInput.AlignRight
                keyHome: section.keyHome
                target: "number." + numberRow.number.name
                formula: numberRow.number.formula || ""
                keepsTarget: true
                shown: section.format(numberRow.number.value, translator.language)
                onCommit: (id, text) => {
                    const value = section.parse(text)
                    if (!isNaN(value))
                        backend.setNumber(id, numberRow.number.name, value)
                }
            }
            PanelButton {
                objectName: "removeNumber_" + numberRow.number.name
                keyHome: section.keyHome
                text: "×"
                Accessible.name: qsTr("Remove %1").arg(numberRow.number.name || "")
                onActivated: backend.setFormula(section.selected.id, "number." + numberRow.number.name, "")
            }
        }
    }
    PropertyField {
        id: added
        objectName: "addNumber"
        Layout.fillWidth: true
        keyHome: section.keyHome
        shown: ""
        placeholderText: qsTr("Add one: width = 2.1")
        onCommit: (id, typed) => {
            const parts = typed.match(/^\s*([^=\s]+)\s*=\s*(.+)$/)
            if (!parts)
                return
            const value = section.parse(parts[2])
            if (isNaN(value))
                backend.setFormula(id, "number." + parts[1], parts[2])
            else
                backend.setNumber(id, parts[1], value)
        }
    }

    Name {
        objectName: "followSummary"
        visible: section.follows
        text: !section.follows ? "" : section.follow.behind !== "" ? qsTr("Follows %1, behind %2").arg(section.follow.path).arg(section.follow.behind)
            : qsTr("Follows %1, %2 long").arg(section.follow.path).arg(section.format(section.follow.length, translator.language))
    }
    RowLayout {
        Layout.fillWidth: true
        visible: section.follows
        spacing: 4
        Label {
            Layout.fillWidth: true
            text: section.follows && section.follow.behind !== "" ? qsTr("Distance behind") : qsTr("Along it")
            elide: Text.ElideRight
            font.pixelSize: 12
        }
        KeyMarker {
            channel: "along"
            keyHome: section.keyHome
            visible: fits && section.follows && section.follow.behind === ""
        }
        PropertyField {
            objectName: "followAlong"
            Layout.preferredWidth: 120
            horizontalAlignment: TextInput.AlignRight
            keyHome: section.keyHome
            readonly property bool gap: section.follows && section.follow.behind !== ""
            target: gap ? "" : "along"
            formula: gap || !section.selected.drives ? "" : section.selected.drives["along"] || ""
            shown: !section.follows ? "" : section.format(gap ? section.follow.gap : section.follow.along, translator.language)
            onCommit: (id, text) => {
                const value = section.parse(text)
                if (isNaN(value))
                    return
                if (gap)
                    backend.setFollow(id, "gap", value)
                else
                    backend.setAlong(id, value)
            }
        }
    }
    Flow {
        Layout.fillWidth: true
        visible: section.follows || section.canFollow
        spacing: 6
        PanelButton {
            objectName: "followSelected"
            keyHome: section.keyHome
            visible: section.canFollow
            text: qsTr("Follow the curve")
            onActivated: backend.followSelected()
        }
        PanelButton {
            objectName: "followFace"
            keyHome: section.keyHome
            visible: section.follows
            text: qsTr("Turn with it")
            on: section.follows && section.follow.face
            onActivated: backend.setFollow(section.selected.id, "face", !on)
        }
        PanelButton {
            objectName: "stopFollowing"
            keyHome: section.keyHome
            visible: section.follows
            text: qsTr("Stop following")
            onActivated: backend.stopFollowing(section.selected.id)
        }
    }
    Label {
        objectName: "formulaTrouble"
        Layout.fillWidth: true
        visible: text !== ""
        horizontalAlignment: Text.AlignLeft
        wrapMode: Text.Wrap
        font.pixelSize: 12
        color: theme.colors.yellow
        text: backend.formulaTrouble
    }
}
