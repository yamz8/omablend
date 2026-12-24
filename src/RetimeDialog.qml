import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Changing when things happen: everything from a frame on later or earlier, or
// a range of frames slower or faster with what follows carried along. What it
// can't do it says here and stays open; what it did, the window says.
Popup {
    id: dialog

    property bool rightToLeft: false
    // The frames it starts with, filled in by openAt().
    property bool stretching: false
    property string problem: ""

    signal done(string text)

    parent: Overlay.overlay
    anchors.centerIn: parent
    modal: true
    dim: false
    focus: true
    padding: 20
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    background: Rectangle {
        color: theme.background
        border.color: theme.colors.selection
        radius: theme.radius
    }

    // As UnsavedDialog's: on from when it starts to open until it starts to
    // close, so no key meant for it reaches the window.
    property bool active: false
    onAboutToShow: active = true
    onAboutToHide: active = false
    onOpened: stretching ? percent.forceActiveFocus() : shift.forceActiveFocus()

    // From the frame shown, or over the keys chosen in the timeline when there
    // are two or more, which is a stretch.
    function openAt(frame, keys) {
        const chosen = (keys || []).map(Number)
        problem = ""
        stretching = chosen.length > 1
        from.text = String(stretching ? Math.min(...chosen) : frame)
        to.text = String(stretching ? Math.max(...chosen) : backend.lastFrame)
        shift.text = String(Math.max(1, Math.round(backend.fps / 2)))
        percent.text = "120"
        onlySelected.checked = false
        hold.checked = false
        open()
    }

    function apply() {
        const amount = stretching ? percent.number() / 100 : shift.number()
        if (isNaN(amount) || isNaN(from.number()) || (stretching && isNaN(to.number()))) {
            problem = qsTr("Type a whole number in every field")
            return
        }
        const result = backend.retimeKeys(stretching ? "stretch" : "shift", from.number(), stretching ? to.number() : -1,
                                          amount, onlySelected.checked, hold.checked)
        problem = result.ok ? "" : result.text
        if (!result.ok)
            return
        close()
        done(result.text)
    }

    component WholeField: TextField {
        implicitWidth: 72
        implicitHeight: 32
        topPadding: 4
        bottomPadding: 4
        font.pixelSize: 13
        horizontalAlignment: TextInput.AlignHCenter
        inputMethodHints: Qt.ImhFormattedNumbersOnly
        selectByMouse: true
        maximumLength: 8
        background: Rectangle {
            radius: Math.min(4, theme.radius)
            color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.06)
            border.width: 1
            border.color: parent.activeFocus ? theme.accent : theme.colors.selection
        }
        onActiveFocusChanged: if (activeFocus) selectAll()
        Keys.onReturnPressed: dialog.apply()
        Keys.onEnterPressed: dialog.apply()
        // What is typed, or NaN when it is no whole number.
        function number() { return /^\s*[+-]?\d+\s*$/.test(text) ? parseInt(text) : NaN }
    }
    component Word: Label {
        font.pixelSize: 13
        horizontalAlignment: Text.AlignLeft
    }

    contentItem: ColumnLayout {
        spacing: 12
        LayoutMirroring.enabled: dialog.rightToLeft
        LayoutMirroring.childrenInherit: true

        Label {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            text: qsTr("Retime")
            font.pixelSize: 18
            font.bold: true
        }
        RowLayout {
            RadioButton {
                objectName: "retimeShift"
                checked: !dialog.stretching
                text: qsTr("Later or earlier")
                onClicked: dialog.stretching = false
            }
            RadioButton {
                objectName: "retimeStretch"
                checked: dialog.stretching
                text: qsTr("Slower or faster")
                onClicked: dialog.stretching = true
            }
        }
        GridLayout {
            columns: 2
            columnSpacing: 12
            rowSpacing: 8

            Word { text: qsTr("From frame") }
            WholeField { id: from; objectName: "retimeFrom" }

            Word { visible: dialog.stretching; text: qsTr("To frame") }
            WholeField { id: to; objectName: "retimeTo"; visible: dialog.stretching }

            Word { visible: !dialog.stretching; text: qsTr("Frames later; less than 0 is earlier") }
            WholeField { id: shift; objectName: "retimeAmount"; visible: !dialog.stretching }

            Word { visible: dialog.stretching; text: qsTr("Percent of the time it takes now; 200 is half as fast") }
            WholeField { id: percent; objectName: "retimePercent"; visible: dialog.stretching }
        }
        CheckBox {
            id: onlySelected
            objectName: "retimeSelected"
            enabled: backend.selectedCount > 0
            text: qsTr("Only the selected objects")
        }
        CheckBox {
            id: hold
            objectName: "retimeHold"
            visible: !dialog.stretching
            text: qsTr("Stop what is under way there, instead of slowing it")
        }
        Label {
            objectName: "retimeProblem"
            Layout.fillWidth: true
            Layout.maximumWidth: 420
            visible: dialog.problem !== ""
            horizontalAlignment: Text.AlignLeft
            wrapMode: Text.Wrap
            text: dialog.problem
            color: theme.accent
        }
        Button {
            objectName: "retimeButton"
            Layout.alignment: Qt.AlignRight
            highlighted: true
            Material.roundedScale: theme.radius
            onClicked: dialog.apply()
            Keys.onReturnPressed: dialog.apply()
            Keys.onEnterPressed: dialog.apply()
            contentItem: Label {
                text: qsTr("Retime")
                color: theme.accentForeground
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
        }
    }
}
