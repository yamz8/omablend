import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The active object's curve in the properties panel, for one made from a
// curve: how thick it is and how finely it is drawn, whether its ends are
// joined, and a way to make a plain mesh of it. In edit mode, how many of its
// points are chosen, and how thick and how turned it is at those. Each change
// is one undo step.
ColumnLayout {
    id: section

    property Item keyHome
    readonly property var curve: backend.curve
    readonly property bool isCurve: curve.points !== undefined
    readonly property int chosen: curve.chosen || 0
    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)

    visible: isCurve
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

    component Name: Label {
        Layout.fillWidth: true
        horizontalAlignment: Text.AlignLeft
        elide: Text.ElideRight
        font.pixelSize: 12
        color: section.muted
    }

    // One number of the curve: its name over its field.
    component Value: ColumnLayout {
        id: value
        required property string field
        required property string title
        required property int decimals
        property real step: 1
        Layout.fillWidth: true
        Layout.preferredWidth: 1
        spacing: 4
        Name { text: value.title }
        PropertyField {
            objectName: "curve_" + value.field
            Layout.fillWidth: true
            keyHome: section.keyHome
            shown: section.format(section.curve[value.field], value.decimals, translator.language)
            onCommit: (id, text) => {
                const number = section.parse(text)
                if (!isNaN(number))
                    backend.setCurveValue(id, value.field, number)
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

    // Reached by Tab alone, as the modifiers' are: a click leaves the
    // keyboard with the viewport.
    component PanelButton: Button {
        id: button
        readonly property bool holdsKeys: true
        property bool on: false
        signal activated()
        focusPolicy: Qt.TabFocus
        implicitHeight: 26
        leftPadding: 8
        rightPadding: 8
        topPadding: 0
        bottomPadding: 0
        topInset: 0
        bottomInset: 0
        font.pixelSize: 12
        contentItem: Label {
            text: button.text
            font: button.font
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
            color: button.on ? theme.accentForeground : theme.foreground
        }
        background: Rectangle {
            radius: Math.min(4, theme.radius)
            color: button.on ? theme.accent
                : Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, button.down ? 0.14 : 0.06)
            border.width: 1
            border.color: button.activeFocus ? theme.accent : theme.colors.selection
        }
        onClicked: {
            if (!activeFocus)
                section.keyHome.forceActiveFocus()
            activated()
        }
        Keys.onReturnPressed: clicked()
        Keys.onEnterPressed: clicked()
        Keys.onEscapePressed: section.keyHome.forceActiveFocus()
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: 8
        Name { text: qsTr("Curve") }
        Label {
            objectName: "curveSummary"
            text: qsTr("%Ln points, %1 long", "", section.curve.points || 0).arg(section.format(section.curve.length, 2, translator.language))
            font.pixelSize: 12
            color: section.muted
        }
    }
    RowLayout {
        Layout.fillWidth: true
        spacing: 6
        Value { visible: section.curve.own === false; field: "radius"; title: qsTr("Radius"); decimals: 3; step: 0.01 }
        Value { visible: section.curve.own === false; field: "sides"; title: qsTr("Sides"); decimals: 0 }
        Value { field: "steps"; title: qsTr("Steps"); decimals: 0 }
    }
    Name {
        visible: section.curve.own === true
        wrapMode: Text.Wrap
        text: qsTr("It has a section of its own rather than a circle.")
    }
    Label {
        objectName: "curveFolds"
        Layout.fillWidth: true
        horizontalAlignment: Text.AlignLeft
        visible: section.curve.folds === true
        wrapMode: Text.Wrap
        font.pixelSize: 12
        color: theme.colors.orange
        text: qsTr("It bends more tightly than it is thick, so its surface folds into itself.")
    }

    // The chosen points, in edit mode.
    ColumnLayout {
        objectName: "curvePoints"
        Layout.fillWidth: true
        visible: section.curve.chosen !== undefined
        spacing: 6
        Name {
            objectName: "curveChosen"
            wrapMode: Text.Wrap
            text: section.chosen > 0 ? qsTr("%Ln points selected", "", section.chosen)
                                     : qsTr("Click a point to select it, and drag it or its handles.")
        }
        RowLayout {
            Layout.fillWidth: true
            visible: section.chosen > 0
            spacing: 6
            Value { field: "size"; title: qsTr("Thickness"); decimals: 2; step: 0.1 }
            Value { field: "tilt"; title: qsTr("Twist (degrees)"); decimals: 1; step: 5 }
        }
    }

    Flow {
        Layout.fillWidth: true
        spacing: 6
        PanelButton {
            objectName: "curveCorner"
            visible: section.chosen > 0
            text: qsTr("Corner")
            on: section.curve.corner === true
            onActivated: backend.toggleCurveCorners()
        }
        PanelButton {
            objectName: "curveClosed"
            text: qsTr("Closed")
            on: section.curve.closed === true
            onActivated: backend.toggleCurveClosed()
        }
        PanelButton {
            objectName: "curveToMesh"
            text: qsTr("Make a mesh of it")
            onActivated: backend.curveToMesh(backend.selectedId)
        }
    }
}
