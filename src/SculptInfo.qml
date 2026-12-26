import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Sculpt mode in the side panel: the brush with its size and strength, the axes
// it works across, what to know of this object before sculpting it, and its mesh
// made anew, finer or coarser.
ColumnLayout {
    id: info

    property Item keyHome
    // The viewport's SculptTool, and what the brushes are called.
    property var sculpt
    property Brushes brushes
    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
    // Why the mesh couldn't be made anew, until something is tried again.
    property string trouble: ""

    spacing: 6
    onVisibleChanged: trouble = ""

    // The language is an argument so that a binding follows it.
    function number(n, decimals, language) {
        void language
        return Number(n || 0).toLocaleString(Qt.locale(), "f", decimals)
    }
    // The digits that say it to two figures, for a size of any scale.
    function decimalsOf(n) { return n > 0 ? Math.max(0, Math.min(6, 1 - Math.floor(Math.log10(n) + 1e-9))) : 2 }
    function parse(text) {
        try {
            return Number.fromLocaleString(Qt.locale(), text.trim())
        } catch (error) {
            return text.trim() === "" ? NaN : Number(text.trim())
        }
    }
    function tell(why) {
        trouble = why === "" ? ""
            : why === "fine" ? qsTr("That is too small: it would take too many faces.")
            : why === "coarse" ? qsTr("That is too large: the shape would be lost.")
            : why === "flat" ? qsTr("Its scale is 0 along an axis, which leaves nothing to sculpt: give it a scale first")
            : why === "few" ? qsTr("It has no more faces than that.")
            : qsTr("It is an open sheet, and only a solid can be remeshed. Give it a thickness first.")
    }

    component BrushRow: RowLayout {
        id: row
        property string name
        property string title
        property real value
        property real from: 0
        property real to: 1
        property int decimals: 0
        signal changed(real value)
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
            objectName: row.name + "Slider"
            Layout.fillWidth: true
            Layout.minimumWidth: 40
            implicitHeight: 28
            from: row.from
            to: row.to
            value: row.value
            focusPolicy: Qt.NoFocus
            onPressedChanged: {
                info.keyHome.forceActiveFocus()
                if (!pressed)
                    value = Qt.binding(() => row.value)
            }
            onMoved: row.changed(value)
        }
        PropertyField {
            objectName: row.name + "Field"
            Layout.preferredWidth: 56
            keyHome: info.keyHome
            horizontalAlignment: TextInput.AlignRight
            shown: info.number(row.value, row.decimals, translator.language)
            onCommit: (id, text) => {
                const value = info.parse(text)
                if (isFinite(value))
                    row.changed(value)
                text = shown
            }
        }
    }

    Label {
        objectName: "sculptBrush"
        text: info.sculpt ? qsTr("Sculpting: %1").arg(info.brushes.of(info.sculpt.working).name) : ""
        font.pixelSize: 12
        color: info.muted
    }
    BrushRow {
        name: "brushSize"
        title: qsTr("Size")
        from: 4
        to: 200
        value: info.sculpt ? info.sculpt.size : 0
        onChanged: value => info.sculpt.size = Math.round(value)
    }
    BrushRow {
        name: "brushStrength"
        title: qsTr("Strength")
        decimals: 2
        // The grab brush goes with the pointer, neither more nor less.
        visible: info.sculpt && info.sculpt.working !== "grab"
        value: info.sculpt ? info.sculpt.strength : 0
        onChanged: value => info.sculpt.strength = value
    }
    RowLayout {
        Layout.fillWidth: true
        spacing: 6
        Label {
            Layout.preferredWidth: 76
            text: qsTr("Mirror")
            elide: Text.ElideRight
            font.pixelSize: 12
        }
        Repeater {
            model: ["x", "y", "z"]
            delegate: PanelButton {
                required property string modelData
                objectName: "mirror_" + modelData
                Layout.preferredWidth: 32
                keyHome: info.keyHome
                text: modelData.toUpperCase()
                on: info.sculpt ? info.sculpt.mirror.includes(modelData) : false
                Accessible.name: qsTr("Mirror") + " " + text
                Accessible.checked: on
                onActivated: info.sculpt.mirror = on ? info.sculpt.mirror.replace(modelData, "") : info.sculpt.mirror + modelData
            }
        }
        Item { Layout.fillWidth: true }
    }

    // Where the strokes go, of an object that has shapes.
    RowLayout {
        Layout.fillWidth: true
        visible: into.shapes.length > 0
        spacing: 6
        Label {
            Layout.preferredWidth: 76
            text: qsTr("Sculpt")
            elide: Text.ElideRight
            font.pixelSize: 12
        }
        ComboBox {
            id: into
            objectName: "sculptShape"
            readonly property var shapes: backend.sculpting && backend.selected.shapes ? backend.selected.shapes.map(shape => shape.name) : []
            Layout.fillWidth: true
            Layout.minimumWidth: 60
            implicitHeight: 28
            focusPolicy: Qt.TabFocus
            font.pixelSize: 12
            // The window reads this to keep its single keys off.
            readonly property bool holdsKeys: true
            model: [qsTr("The mesh itself")].concat(shapes)
            currentIndex: backend.sculptShape === "" ? 0 : shapes.indexOf(backend.sculptShape) + 1
            onActivated: index => {
                backend.sculptShape = index > 0 ? shapes[index - 1] : ""
                currentIndex = Qt.binding(() => backend.sculptShape === "" ? 0 : shapes.indexOf(backend.sculptShape) + 1)
                info.keyHome.forceActiveFocus()
            }
            Keys.onEscapePressed: info.keyHome.forceActiveFocus()
            Accessible.name: qsTr("Sculpt")
        }
    }

    Repeater {
        model: info.sculpt ? info.sculpt.notes : []
        delegate: Label {
            required property string modelData
            objectName: "sculptNote_" + modelData
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            wrapMode: Text.Wrap
            font.pixelSize: 12
            color: theme.accent
            text: modelData === "modifiers" ? qsTr("Its modifiers are hidden while you sculpt, and work on the new shape afterwards.")
                : modelData === "skin" ? qsTr("It is shown as it is before its bones move it.")
                : modelData === "curve" ? qsTr("The first stroke makes a plain mesh of this curve.")
                : modelData === "text" ? qsTr("The first stroke makes a plain mesh of these words.")
                : modelData === "blend" ? qsTr("The first stroke makes a plain mesh of these parts.")
                : modelData === "parts" ? qsTr("It is shown in its first material while you sculpt.")
                : modelData === "shapes" ? (backend.sculptShape === "" ? qsTr("Its shapes are hidden: strokes change the mesh they all start from.")
                    : qsTr("All of \"%1\" shows, and strokes go into it alone.").arg(backend.sculptShape))
                    + " " + qsTr("Remesh and Simplify carry the shapes over to the new points.")
                : modelData === "flat" ? qsTr("Its scale is 0 along an axis, which leaves nothing to sculpt: give it a scale first")
                : qsTr("Its texture is hidden while you sculpt.")
        }
    }

    RowLayout {
        Layout.fillWidth: true
        Layout.topMargin: 4
        spacing: 6
        Label {
            objectName: "sculptFaces"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            elide: Text.ElideRight
            text: qsTr("%1 faces").arg(info.number(info.sculpt ? info.sculpt.faceCount : 0, 0, translator.language))
            font.pixelSize: 12
            color: info.muted
        }
        PanelButton {
            objectName: "clearMask"
            visible: info.sculpt ? info.sculpt.masked : false
            keyHome: info.keyHome
            text: qsTr("Clear the mask")
            onActivated: info.sculpt.clearMask()
        }
    }
    component MakeAnew: RowLayout {
        id: anew
        property string name
        property string title
        property string button
        property string shown
        property string tip
        signal wanted(real value)
        Layout.fillWidth: true
        spacing: 6
        // What is typed stays until the mesh is another one.
        property string typed: ""
        function go() {
            const value = info.parse(typed === "" ? shown : typed)
            info.keyHome.forceActiveFocus()
            if (isFinite(value))
                wanted(value)
        }
        Label {
            Layout.fillWidth: true
            text: anew.title
            elide: Text.ElideRight
            font.pixelSize: 12
        }
        PropertyField {
            objectName: anew.name + "Field"
            Layout.preferredWidth: 72
            keyHome: info.keyHome
            horizontalAlignment: TextInput.AlignRight
            shown: anew.typed === "" ? anew.shown : anew.typed
            onCommit: (id, text) => anew.typed = text
            Accessible.name: anew.title
        }
        PanelButton {
            objectName: anew.name + "Button"
            Layout.preferredWidth: 76
            keyHome: info.keyHome
            text: anew.button
            ToolTip.text: anew.tip
            ToolTip.visible: hovered
            ToolTip.delay: 500
            onActivated: anew.go()
        }
    }
    MakeAnew {
        id: remesh
        name: "remesh"
        title: qsTr("Face size")
        button: qsTr("Remesh")
        tip: qsTr("Make its faces anew, all about this size")
        shown: info.sculpt ? info.number(info.sculpt.usualSize, info.decimalsOf(info.sculpt.usualSize), translator.language) : ""
        onWanted: value => info.tell(info.sculpt.remesh(value))
    }
    MakeAnew {
        id: simplify
        name: "simplify"
        title: qsTr("Faces")
        button: qsTr("Simplify")
        tip: qsTr("Keep the shape with only this many faces")
        shown: info.sculpt ? String(Math.max(4, Math.round(info.sculpt.faceCount / 2))) : ""
        onWanted: value => { typed = ""; info.tell(info.sculpt.simplify(Math.round(value))) }
    }
    Label {
        objectName: "sculptTrouble"
        Layout.fillWidth: true
        visible: text !== ""
        horizontalAlignment: Text.AlignLeft
        wrapMode: Text.Wrap
        text: info.trouble
        font.pixelSize: 12
        color: theme.colors.red
    }
}
