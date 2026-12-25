import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The active object's words in the properties panel, for one made from text:
// the words themselves, shown in the scene as they are typed, their font, size
// and thickness, and how the lines are set. Typing is one undo step however
// long it goes on, and so is each other change.
ColumnLayout {
    id: section

    property Item keyHome
    readonly property var text: backend.text
    readonly property bool isText: text.string !== undefined
    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)

    visible: isText
    spacing: 6

    // Puts the keyboard in the words, all of them selected.
    function edit() {
        words.forceActiveFocus()
        words.selectAll()
    }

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

    component Name: Label {
        Layout.fillWidth: true
        horizontalAlignment: Text.AlignLeft
        elide: Text.ElideRight
        font.pixelSize: 12
        color: section.muted
    }

    // One number of the text: its name over its field.
    component Value: ColumnLayout {
        id: value
        required property string field
        required property string title
        property int decimals: 2
        property real step: 0.1
        Layout.fillWidth: true
        Layout.preferredWidth: 1
        spacing: 4
        Name { text: value.title }
        PropertyField {
            objectName: "text_" + value.field
            Layout.fillWidth: true
            keyHome: section.keyHome
            shown: section.format(section.text[value.field], value.decimals, translator.language)
            onCommit: (id, text) => {
                const number = section.parse(text)
                if (!isNaN(number))
                    backend.setTextValue(id, value.field, number)
            }
            function nudge(by) {
                const number = section.parse(text)
                if (!isNaN(number))
                    text = section.format(number + by * value.step, value.decimals, translator.language)
            }
            Keys.onUpPressed: nudge(1)
            Keys.onDownPressed: nudge(-1)
        }
    }

    component Toggle: PanelButton {
        required property string field
        required property var value
        objectName: "text_" + field + "_" + value
        keyHome: section.keyHome
        on: section.text[field] === value
    }

    Name { text: qsTr("Text") }
    TextArea {
        id: words
        objectName: "textWords"
        readonly property bool holdsKeys: true
        // The object being typed at, from when the keyboard comes until it goes.
        property int editId: -1
        readonly property string shown: section.text.string || ""
        function release() { section.keyHome.forceActiveFocus() }

        Layout.fillWidth: true
        Layout.minimumHeight: 56
        topPadding: 6
        bottomPadding: 6
        leftPadding: 8
        rightPadding: 8
        font.pixelSize: 13
        wrapMode: TextArea.Wrap
        selectByMouse: true
        textFormat: TextEdit.PlainText
        color: theme.foreground
        selectionColor: theme.accent
        selectedTextColor: theme.accentForeground
        background: Rectangle {
            radius: Math.min(4, theme.radius)
            color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.06)
            border.width: 1
            border.color: words.activeFocus ? theme.accent : theme.colors.selection
        }
        Component.onCompleted: text = shown
        onShownChanged: if (!activeFocus) text = shown
        onTextChanged: if (activeFocus && editId >= 0) backend.previewText(editId, text)
        onActiveFocusChanged: {
            if (activeFocus) {
                editId = backend.selectedId
            } else {
                backend.commitTransform(editId)
                editId = -1
                text = shown
            }
        }
        // Return starts a line, so leaving is Escape, which takes the typing
        // back, or Ctrl+Return or Tab, which keep it.
        Keys.onPressed: event => {
            if (event.key === Qt.Key_Escape) {
                backend.cancelTransform(editId)
                release()
            } else if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && (event.modifiers & Qt.ControlModifier)) {
                release()
            } else if (event.key === Qt.Key_Tab || event.key === Qt.Key_Backtab) {
                nextItemInFocusChain(event.key === Qt.Key_Tab).forceActiveFocus(Qt.TabFocusReason)
            } else {
                return
            }
            event.accepted = true
        }
        // Selecting something else ends the typing on what it started on.
        Connections {
            target: backend
            function onSelectionChanged() {
                if (words.activeFocus && backend.selectedId !== words.editId)
                    words.release()
            }
        }
    }

    Name { text: qsTr("Font") }
    PropertyField {
        objectName: "text_font"
        Layout.fillWidth: true
        keyHome: section.keyHome
        shown: section.text.font || ""
        placeholderText: qsTr("Omablend's own")
        onCommit: (id, text) => backend.setTextValue(id, "font", text)
    }
    Label {
        objectName: "textFontMissing"
        Layout.fillWidth: true
        horizontalAlignment: Text.AlignLeft
        visible: section.text.fontMissing === true
        wrapMode: Text.Wrap
        font.pixelSize: 12
        color: theme.colors.orange
        text: qsTr("This font isn't installed, so Omablend's own is shown.")
    }
    RowLayout {
        spacing: 6
        Toggle { field: "bold"; value: true; text: qsTr("Bold"); onActivated: backend.setTextValue(backend.selectedId, "bold", !on) }
        Toggle { field: "italic"; value: true; text: qsTr("Italic"); onActivated: backend.setTextValue(backend.selectedId, "italic", !on) }
    }
    RowLayout {
        spacing: 6
        Toggle { field: "align"; value: "left"; text: qsTr("Left"); onActivated: backend.setTextValue(backend.selectedId, "align", value) }
        Toggle { field: "align"; value: "center"; text: qsTr("Center"); onActivated: backend.setTextValue(backend.selectedId, "align", value) }
        Toggle { field: "align"; value: "right"; text: qsTr("Right"); onActivated: backend.setTextValue(backend.selectedId, "align", value) }
    }
    RowLayout {
        Layout.fillWidth: true
        spacing: 6
        Value { field: "size"; title: qsTr("Size"); decimals: 3 }
        Value { field: "depth"; title: qsTr("Thickness"); decimals: 3; step: 0.01 }
        Value { field: "steps"; title: qsTr("Steps"); decimals: 0; step: 1 }
    }
    RowLayout {
        Layout.fillWidth: true
        spacing: 6
        Value { field: "lineSpacing"; title: qsTr("Line gap") }
        Value { field: "letterSpacing"; title: qsTr("Letter gap"); step: 0.01 }
        Value { field: "width"; title: qsTr("Longest line") }
    }
    PanelButton {
        objectName: "textToMesh"
        keyHome: section.keyHome
        text: qsTr("Make a mesh of it")
        onActivated: backend.textToMesh(backend.selectedId)
    }
}
