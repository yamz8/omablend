import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// One of the selected object's transforms (position, rotation, or scale) as
// three number fields, X, Y and Z. Numbers are written and read in the
// user's locale, and a change goes to the backend as one setTransform(), a
// single undo step.
ColumnLayout {
    id: vector

    // "position", "rotation", or "scale": the key in backend.selected.
    property string which
    property string title
    property var value
    property Item keyHome
    // The fields' objectNames start with this: positionX, positionY, ...
    property string namePrefix: which

    spacing: 4

    Label {
        text: vector.title
        font.pixelSize: 12
        color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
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
                    objectName: vector.namePrefix + axisRow.modelData
                    Layout.fillWidth: true
                    Layout.minimumWidth: 40
                    keyHome: vector.keyHome
                    shown: vector.value === undefined ? ""
                        : vector.format(vector.component(vector.value, axisRow.index), translator.language)
                    onCommit: (id, text) => vector.apply(id, axisRow.index, text)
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

    function apply(id, axis, text) {
        const number = parse(text)
        const object = backend.get(id)
        if (isNaN(number) || object.id === undefined)
            return
        const old = object[which]
        const changed = Qt.vector3d(axis === 0 ? number : old.x, axis === 1 ? number : old.y, axis === 2 ? number : old.z)
        backend.setTransform(id, which === "position" ? changed : object.position,
                             which === "rotation" ? changed : object.rotation,
                             which === "scale" ? changed : object.scale)
    }
}
