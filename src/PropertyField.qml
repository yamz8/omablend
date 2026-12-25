import QtQuick
import QtQuick.Controls

// A field in the properties panel. It shows `shown` while it doesn't have the
// keyboard, and hands what the user typed to `commit` on Return or when it
// loses the keyboard; Escape puts the old text back. Its text is set rather
// than bound, so a value that changes underneath (a translation switch, the
// viewport dragging the object) never overwrites what the user is typing.
TextField {
    id: field

    // What the field shows while nobody is typing in it.
    property string shown
    // Where the keyboard goes when editing ends.
    property Item keyHome
    // The object being edited, taken when the field gets the keyboard: a click
    // in the list or the viewport can move the selection while the field
    // still has it, and the edit belongs to the object it started on.
    property int editId: -1
    // What of it the field edits, for one whose place on the panel can come to
    // stand for something else while it is typed in; taken at the same time.
    property var subject
    property var editSubject
    // Every object selected then, for a field that edits them all.
    property var editIds: []
    // The text when editing started. Only a text the user changed commits, so
    // leaving a field untouched never makes an empty undo step or rounds the
    // value to the decimals it is shown with.
    property string startText

    // What a formula typed here, after "=", would set (see Backend::setFormula()),
    // or empty where none can be; and the formula it has. A field with one shows
    // what it comes to, and the formula itself while it is being edited.
    property string target
    property string formula
    // Whether a plain number typed replaces the formula by itself.
    property bool keepsTarget: false

    signal commit(int id, string text)

    implicitHeight: 32
    topPadding: 4
    bottomPadding: 4
    leftPadding: 8
    rightPadding: 8
    font.pixelSize: 13
    verticalAlignment: TextInput.AlignVCenter
    selectByMouse: true
    color: formula !== "" ? theme.accent : theme.foreground
    selectionColor: theme.accent
    selectedTextColor: theme.accentForeground
    // Shown while it is empty and nobody types: Material would lift its own
    // placeholder onto the border of a field this low.
    property string emptyText
    placeholderText: text === "" && !activeFocus ? emptyText : ""
    placeholderTextColor: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.5)

    // A compact box of its own: Material's field is 56 pixels tall, and the
    // whole panel has to fit a window at its minimum size.
    background: Rectangle {
        radius: Math.min(4, theme.radius)
        color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.06)
        border.width: 1
        border.color: field.activeFocus ? theme.accent : theme.colors.selection
    }

    Component.onCompleted: text = shown
    onShownChanged: if (!activeFocus) text = shown

    onActiveFocusChanged: {
        if (activeFocus) {
            editId = backend.selectedId
            editSubject = subject
            // A copy, so it stays the selection editing began with.
            editIds = Array.from(backend.selectedIds)
            if (formula !== "")
                text = "= " + formula
            startText = text
        } else {
            finish()
            editId = -1
            editIds = []
            text = shown
        }
    }
    onEditingFinished: finish()
    onAccepted: release()
    Keys.onEscapePressed: {
        text = startText
        release()
    }

    // Selecting another object while typing ends the edit on the one it
    // started on, so the field never shows one object's value for another.
    Connections {
        target: backend
        function onSelectionChanged() {
            if (field.activeFocus)
                field.release()
        }
    }

    function finish() {
        if (editId < 0 || text === startText)
            return
        const typed = text
        startText = typed
        if (target !== "" && typed.trim().startsWith("=")) {
            backend.setFormula(editId, target, typed.trim().slice(1))
            return
        }
        if (formula !== "" && !keepsTarget)
            backend.setFormula(editId, target, "")
        commit(editId, typed)
    }

    function release() {
        if (keyHome)
            keyHome.forceActiveFocus()
        else
            focus = false
    }
}
