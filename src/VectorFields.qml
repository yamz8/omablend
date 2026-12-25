import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// One of the selected object's transforms (position, rotation, or scale) as
// three number fields, X, Y and Z. Numbers are written and read in the
// user's locale, and a change goes to the backend as one setTransform(), a
// single undo step. With `custom` set it goes to `edited` instead, for a
// vector that isn't a transform (an array's offset), and a nudgeStep above
// zero lets Up and Down nudge the number being typed, committed with it.
ColumnLayout {
    id: vector

    // "position", "rotation", or "scale": the key in backend.selected.
    property string which
    property string title
    property var value
    property Item keyHome
    // The fields' objectNames start with this: positionX, positionY, ...
    property string namePrefix: which
    property bool custom: false
    property real nudgeStep: 0
    // The animation channel the vector is, for a key marker beside its
    // title; none for a vector that isn't one.
    property string channel: ""

    // A number typed into the field for axis (0 to 2), when `custom`.
    signal edited(int id, int axis, real number)

    spacing: 4

    RowLayout {
        Layout.fillWidth: true
        spacing: 4
        Label {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            text: vector.title
            font.pixelSize: 12
            color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
        }
        KeyMarker {
            // The caption's height stays the label's.
            Layout.preferredHeight: 14
            channel: vector.channel
            keyHome: vector.keyHome
            visible: vector.channel !== "" && fits
        }
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: 6

        Repeater {
            model: ["X", "Y", "Z"]
            delegate: RowLayout {
                id: axisRow
                required property string modelData
                required property int index
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                spacing: 4

                Label {
                    text: axisRow.modelData
                    font.pixelSize: 12
                    font.bold: true
                    // The axes in the colors 3D tools give them.
                    color: [theme.colors.red, theme.colors.green, theme.colors.blue][axisRow.index]
                }
                PropertyField {
                    id: axisField
                    objectName: vector.namePrefix + axisRow.modelData
                    Layout.fillWidth: true
                    Layout.minimumWidth: 40
                    keyHome: vector.keyHome
                    target: vector.channel === "" ? "" : vector.channel + "." + axisRow.modelData.toLowerCase()
                    formula: target !== "" && backend.selected.drives ? backend.selected.drives[target] || "" : ""
                    shown: vector.value === undefined ? ""
                        : vector.format(vector.component(vector.value, axisRow.index), translator.language)
                    onCommit: (id, text) => vector.apply(id, axisRow.index, text)
                    Keys.onUpPressed: event => vector.nudge(axisField, 1, event)
                    Keys.onDownPressed: event => vector.nudge(axisField, -1, event)
                }
            }
        }
    }

    function component(v, axis) {
        return axis === 0 ? v.x : axis === 1 ? v.y : v.z
    }

    // The language is an argument so a binding that formats re-renders when
    // it changes, even though only Qt.locale() reads it.
    function format(number, language) {
        void language
        // A negative zero would show as "-0.00".
        return Number(number || 0).toLocaleString(Qt.locale(), "f", 2)
    }

    // The user's locale first ("1,5" in Danish), then the C locale, so a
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

    function nudge(field, direction, event) {
        if (nudgeStep <= 0) {
            event.accepted = false
            return
        }
        const from = parse(field.text)
        // A formula being typed, say, is left as it is.
        if (isNaN(from))
            return
        field.text = format(Math.round((from + direction * nudgeStep) * 100) / 100, translator.language)
    }

    function apply(id, axis, text) {
        const number = parse(text)
        if (custom) {
            if (!isNaN(number))
                edited(id, axis, number)
            return
        }
        const object = backend.get(id)
        if (isNaN(number) || object.id === undefined)
            return
        const old = object[which]
        const changed = Qt.vector3d(axis === 0 ? number : old.x, axis === 1 ? number : old.y, axis === 2 ? number : old.z)
        backend.typeTransform(id, which === "position" ? changed : object.position,
                              which === "rotation" ? changed : object.rotation,
                              which === "scale" ? changed : object.scale)
    }
}
