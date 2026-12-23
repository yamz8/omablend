import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The material in the properties panel: metallic, roughness and emission
// as a slider each with its number beside it, and the shading as a choice
// of three. They show the active object's material (or, when that is a
// light or a camera, the first selected mesh's) and edit every selected
// mesh's: lights and cameras have no surface, and with nothing but them
// selected the section isn't shown. A slider's drag is one undo step
// however far it goes; a number is typed in the user's locale and commits
// on Return or on leaving the field, Up and Down nudging it first, Escape
// putting it back. The shading takes Left and Right, or 1, 2 and 3, once
// Tab has brought the keyboard to it.
ColumnLayout {
    id: section

    property Item keyHome
    readonly property var selected: backend.selectedMaterial
    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
    // A slider is being dragged. The window's single keys wait meanwhile,
    // as they do for a field, and Escape takes the drag back.
    readonly property bool dragging: metallicRow.pressed || roughnessRow.pressed || emissionRow.pressed || transmissionRow.pressed

    visible: selected.id !== undefined
    spacing: 6

    Shortcut {
        sequence: "Escape"
        enabled: section.dragging
        onActivated: {
            for (const row of [metallicRow, roughnessRow, emissionRow, transmissionRow])
                row.cancel()
        }
    }

    // The language is an argument so a binding that formats re-renders when
    // it changes, even though only Qt.locale() reads it.
    function format(number, language) {
        void language
        return Number(number || 0).toLocaleString(Qt.locale(), "f", 2)
    }

    // The user's locale first ("0,5" in Danish), then the C locale, so a
    // number pasted with a point still reads. NaN for anything else.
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

    Label {
        text: qsTr("Material")
        font.pixelSize: 12
        color: section.muted
    }

    // One of the material's numbers: its name, a slider, and the number.
    component MaterialRow: RowLayout {
        id: row

        // "metallic", "roughness" or "emission": the key in section.selected.
        property string field
        property string title
        // The slider's end. The field takes more where the value may go
        // further, as emission does.
        property real to: 1
        readonly property real value: section.selected[field] !== undefined ? section.selected[field] : 0
        readonly property bool pressed: slider.pressed
        function cancel() {
            if (!slider.pressed || slider.cancelled)
                return
            slider.cancelled = true
            backend.cancelMaterial()
            slider.value = Qt.binding(() => row.value)
        }

        Layout.fillWidth: true
        spacing: 6

        Label {
            Layout.preferredWidth: 76
            text: row.title
            elide: Text.ElideRight
            font.pixelSize: 12
        }
        Slider {
            id: slider
            objectName: row.field + "Slider"
            Layout.fillWidth: true
            Layout.minimumWidth: 40
            implicitHeight: 28
            from: 0
            to: row.to
            stepSize: 0.01
            snapMode: Slider.SnapAlways
            value: row.value
            // The keyboard reaches the number beside it instead: a slider
            // holding the keyboard would leave the window's single keys live.
            focusPolicy: Qt.NoFocus

            // The objects the drag edits, taken as it starts, as a field
            // takes them when it gets the keyboard.
            property var dragIds: []
            // Escape took the drag back; the rest of it, to the release,
            // changes nothing.
            property bool cancelled: false
            onPressedChanged: {
                if (pressed) {
                    // A field being typed in commits first, as for a swatch.
                    section.keyHome.forceActiveFocus()
                    cancelled = false
                    dragIds = Array.from(backend.selectedIds)
                    backend.previewMaterial(dragIds, row.field, value)
                } else {
                    if (!cancelled)
                        backend.commitMaterial()
                    dragIds = []
                    value = Qt.binding(() => row.value)
                }
            }
            onMoved: if (pressed && !cancelled) backend.previewMaterial(dragIds, row.field, value)
        }
        PropertyField {
            id: number
            objectName: row.field + "Field"
            Layout.preferredWidth: 56
            keyHome: section.keyHome
            horizontalAlignment: TextInput.AlignRight
            shown: section.format(row.value, translator.language)
            onCommit: (id, text) => {
                const value = section.parse(text)
                if (!isNaN(value))
                    backend.setMaterial(number.editIds, row.field, value)
            }
            // Up and Down nudge the number, committed with the rest of the
            // edit, so a run of presses is one step.
            function nudge(by) {
                const value = section.parse(text)
                const from = isNaN(value) ? row.value : value
                text = section.format(Math.max(0, Math.round((from + by) * 100) / 100), translator.language)
            }
            Keys.onUpPressed: nudge(0.05)
            Keys.onDownPressed: nudge(-0.05)
        }
        // Only when the material shown is the active object's: the key
        // marks are its channels, not those of the mesh shown for a light.
        KeyMarker {
            channel: row.field
            keyHome: section.keyHome
            visible: fits && section.selected.id === backend.selectedId
        }
    }

    MaterialRow {
        id: metallicRow
        field: "metallic"
        title: qsTr("Metallic")
    }
    MaterialRow {
        id: roughnessRow
        field: "roughness"
        title: qsTr("Roughness")
    }
    MaterialRow {
        id: emissionRow
        field: "emission"
        title: qsTr("Emission")
        to: 5
    }
    MaterialRow {
        id: transmissionRow
        field: "transmission"
        title: qsTr("Glass")
    }

    RowLayout {
        Layout.fillWidth: true
        Layout.topMargin: 2
        spacing: 6

        Label {
            Layout.preferredWidth: 76
            text: qsTr("Shading")
            elide: Text.ElideRight
            font.pixelSize: 12
        }

        // Three choices side by side, the current one in the accent. A
        // click picks one; with the keyboard here (Tab reaches it from the
        // number above), Left and Right step through them and 1, 2 and 3
        // pick one, while the window's own single keys wait, as they do for
        // a field. Escape or Return hands the keyboard back.
        FocusScope {
            id: shading
            objectName: "shadingChoice"
            Layout.fillWidth: true
            implicitHeight: 28
            activeFocusOnTab: true
            // The window reads this to keep its single keys off.
            readonly property bool holdsKeys: true
            readonly property var choices: [
                { value: "auto", name: qsTr("Auto") },
                { value: "flat", name: qsTr("Flat") },
                { value: "smooth", name: qsTr("Smooth") }
            ]
            readonly property string current: section.selected.shading !== undefined ? section.selected.shading : "auto"
            readonly property int currentIndex: Math.max(0, choices.findIndex(choice => choice.value === current))

            function choose(index) {
                if (index >= 0 && index < choices.length)
                    backend.setShading(backend.selectedIds, choices[index].value)
            }

            Keys.onLeftPressed: choose(currentIndex - 1)
            Keys.onRightPressed: choose(currentIndex + 1)
            Keys.onPressed: event => {
                if (event.key >= Qt.Key_1 && event.key <= Qt.Key_3) {
                    choose(event.key - Qt.Key_1)
                    event.accepted = true
                } else if (event.key === Qt.Key_Escape || event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                    section.keyHome.forceActiveFocus()
                    event.accepted = true
                }
            }

            Rectangle {
                anchors.fill: parent
                radius: Math.min(4, theme.radius)
                color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.06)
                border.width: 1
                border.color: shading.activeFocus ? theme.accent : theme.colors.selection

                RowLayout {
                    anchors.fill: parent
                    anchors.margins: 2
                    spacing: 2

                    Repeater {
                        model: shading.choices
                        delegate: Rectangle {
                            id: choice
                            required property var modelData
                            required property int index
                            readonly property bool current: shading.currentIndex === index
                            objectName: "shading_" + modelData.value
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            Layout.preferredWidth: 1
                            radius: Math.min(3, theme.radius)
                            color: current ? theme.accent : "transparent"

                            Label {
                                anchors.fill: parent
                                anchors.leftMargin: 2
                                anchors.rightMargin: 2
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                                text: choice.modelData.name
                                elide: Text.ElideRight
                                font.pixelSize: 12
                                color: choice.current ? theme.accentForeground : theme.foreground
                            }
                            TapHandler {
                                onTapped: {
                                    section.keyHome.forceActiveFocus()
                                    shading.choose(choice.index)
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
