import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The active object's modifiers in the properties panel, for an object with
// a mesh: a way to add a mirror, an array, a subdivision, a bevel, a wall, a boolean or a recipe, then a card for
// each, first to last, with a switch to turn it off and on, Apply (bake it,
// and those before it, into the mesh) and Remove, and its settings: a
// mirror's axes, an array's count and offset, a subdivision's levels, what a
// boolean does and with which object, a recipe's inputs, a bevel's width and
// edges, a wall's thickness and side. Every
// change is one undo step. Numbers are
// typed in the user's locale and commit on Return or on leaving the field,
// Up and Down nudging them first, Escape putting them back. Tab reaches
// every control; a button or switch holding the keyboard keeps the window's
// single keys off, takes Space or Return, and hands the keyboard back on
// Escape.
ColumnLayout {
    id: section

    property Item keyHome
    // A recipe's nodes are to be shown; see RecipeBoard.qml.
    signal nodesAsked(int index)
    readonly property var selected: backend.selected
    readonly property var modifiers: selected.modifiers !== undefined ? selected.modifiers : []
    // The cards are made from this count alone, so a change inside one
    // (a field committing) never makes them again under the keyboard.
    readonly property int modifierCount: modifiers.length
    // A subdivision's most levels, as the backend clamps them.
    readonly property int maxLevels: 4
    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)

    visible: selected.modifiers !== undefined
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

    // A small button the keyboard reaches by Tab alone: a click leaves the
    // keyboard where it was, or hands it back from a field, committing it.
    component PanelButton: Button {
        id: button
        // The window reads this to keep its single keys off.
        readonly property bool holdsKeys: true
        // Lit in the accent, for a switch that is on.
        property bool on: false
        property color tint: theme.foreground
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
            color: !button.enabled ? section.muted : button.on ? theme.accentForeground : button.tint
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

    // One of a modifier's numbers, by the name Backend has for it.
    component NumberRow: RowLayout {
        id: numberRow
        property int place
        property string field
        property string title
        property var value
        property int decimals: 3
        property real least: 0
        property real most: 1000
        // What Up and Down change it by, or 0 for a tenth of what it is.
        property real step: 0

        Layout.fillWidth: true
        spacing: 4
        Label {
            Layout.fillWidth: true
            text: numberRow.title
            elide: Text.ElideRight
            font.pixelSize: 12
        }
        PropertyField {
            objectName: "modifier" + numberRow.place + "_" + numberRow.field
            Layout.preferredWidth: 84
            keyHome: section.keyHome
            horizontalAlignment: TextInput.AlignRight
            shown: numberRow.value !== undefined ? section.format(numberRow.value, numberRow.decimals, translator.language) : ""
            onCommit: (id, text) => {
                const value = section.parse(text)
                if (!isNaN(value))
                    backend.setModifierNumber(id, numberRow.place, numberRow.field, value)
            }
            function nudge(by) {
                const typed = section.parse(text)
                const from = isNaN(typed) ? numberRow.value : typed
                const step = numberRow.step > 0 ? numberRow.step
                    : Math.max(0.001, Math.pow(10, Math.floor(Math.log10(Math.max(Math.abs(from), 0.01)))) / 10)
                text = section.format(Math.max(numberRow.least, Math.min(numberRow.most, from + by * step)),
                                      numberRow.decimals, translator.language)
            }
            Keys.onUpPressed: nudge(1)
            Keys.onDownPressed: nudge(-1)
        }
    }

    Label {
        Layout.fillWidth: true
        text: qsTr("Modifiers")
        elide: Text.ElideRight
        font.pixelSize: 12
        color: section.muted
    }
    // The add buttons, wrapping onto a second line where the panel is too
    // narrow for all three in the language shown.
    Flow {
        Layout.fillWidth: true
        spacing: 6
        PanelButton {
            objectName: "addMirror"
            text: qsTr("+ Mirror")
            onActivated: backend.addModifier(section.selected.id, "mirror")
        }
        PanelButton {
            objectName: "addArray"
            text: qsTr("+ Array")
            onActivated: backend.addModifier(section.selected.id, "array")
        }
        PanelButton {
            objectName: "addSubdivision"
            text: qsTr("+ Subdivision")
            onActivated: backend.addModifier(section.selected.id, "subdivision")
        }
        PanelButton {
            objectName: "addBevel"
            text: qsTr("+ Bevel")
            onActivated: backend.addModifier(section.selected.id, "bevel")
        }
        PanelButton {
            objectName: "addSolidify"
            text: qsTr("+ Thickness")
            onActivated: backend.addModifier(section.selected.id, "solidify")
        }
        // With the other selected objects; which of the three it does is
        // chosen on its card.
        PanelButton {
            objectName: "addBoolean"
            text: qsTr("+ Boolean")
            enabled: backend.selectedCount > 1
            onActivated: backend.cutSelected("difference")
        }
        // Following the other selected objects that are bones.
        PanelButton {
            objectName: "addSkin"
            text: qsTr("+ Skin")
            enabled: backend.selectedCount > 1
            onActivated: backend.skinSelected()
        }
        PanelButton {
            objectName: "addRecipe"
            text: qsTr("+ Recipe")
            onActivated: recipeMenu.popup(this, 0, height)
            Menu {
                id: recipeMenu
                objectName: "recipeMenu"
                onClosed: section.keyHome.forceActiveFocus()
                Repeater {
                    model: backend.builtinRecipes
                    delegate: MenuItem {
                        required property var modelData
                        objectName: "recipe_" + modelData.key
                        implicitHeight: 28
                        font.pixelSize: 12
                        text: modelData.name
                        onTriggered: backend.addBuiltinRecipe(section.selected.id, modelData.key)
                    }
                }
            }
        }
    }

    Repeater {
        objectName: "modifierCards"
        model: section.modifierCount
        delegate: Rectangle {
            id: card
            required property int index
            readonly property var modifier: section.modifiers[index] !== undefined ? section.modifiers[index] : ({})
            readonly property bool mirror: modifier.type === "mirror"
            readonly property bool array: modifier.type === "array"
            readonly property bool subdivision: modifier.type === "subdivision"
            readonly property bool combines: modifier.type === "boolean"
            readonly property bool recipe: modifier.type === "recipe"
            readonly property bool skin: modifier.type === "skin"
            readonly property bool bevel: modifier.type === "bevel"
            readonly property bool wall: modifier.type === "solidify"
            readonly property string trouble: modifier.trouble !== undefined ? modifier.trouble : ""
            objectName: "modifier" + index
            Layout.fillWidth: true
            implicitHeight: body.implicitHeight + 12
            radius: Math.min(6, theme.radius)
            color: "transparent"
            border.width: 1
            border.color: theme.colors.selection

            ColumnLayout {
                id: body
                anchors.fill: parent
                anchors.margins: 6
                spacing: 6
                opacity: card.modifier.enabled ? 1 : 0.7

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 4
                    PanelButton {
                        objectName: "modifier" + card.index + "Enabled"
                        Layout.preferredWidth: 26
                        leftPadding: 0
                        rightPadding: 0
                        on: card.modifier.enabled === true
                        text: on ? "✓" : ""
                        Accessible.name: qsTr("On")
                        onActivated: backend.setModifierEnabled(section.selected.id, card.index, !on)
                    }
                    Label {
                        Layout.fillWidth: true
                        Layout.leftMargin: 2
                        text: card.mirror ? qsTr("Mirror") : card.array ? qsTr("Array") : card.combines ? qsTr("Boolean") : card.skin ? qsTr("Skin") : card.recipe ? card.modifier.recipe : card.bevel ? qsTr("Bevel") : card.wall ? qsTr("Thickness") : qsTr("Subdivision")
                        elide: Text.ElideRight
                        font.pixelSize: 13
                        font.bold: true
                    }
                    PanelButton {
                        objectName: "modifier" + card.index + "Apply"
                        // Narrower than the other buttons, to leave the
                        // card's name room.
                        leftPadding: 6
                        rightPadding: 6
                        text: qsTr("Apply")
                        visible: !card.skin
                        enabled: card.modifier.enabled === true && (card.trouble === "" || card.modifier.narrow === true)
                        onActivated: {
                            section.keyHome.forceActiveFocus()
                            backend.applyModifier(section.selected.id, card.index)
                        }
                    }
                    PanelButton {
                        objectName: "modifier" + card.index + "Remove"
                        // Narrower than the other buttons, to leave the
                        // card's name room.
                        leftPadding: 6
                        rightPadding: 6
                        text: qsTr("Remove")
                        onActivated: {
                            section.keyHome.forceActiveFocus()
                            backend.removeModifier(section.selected.id, card.index)
                        }
                    }
                }

                // A bevel's width and which edges it takes: by how sharp they
                // are or, with a name, by that attribute of theirs.
                NumberRow {
                    visible: card.bevel
                    place: card.index
                    field: "width"
                    title: qsTr("Width")
                    value: card.modifier.width
                }
                NumberRow {
                    visible: card.bevel
                    place: card.index
                    field: "segments"
                    title: qsTr("Segments")
                    value: card.modifier.segments
                    decimals: 0
                    least: 1
                    most: 32
                    step: 1
                }
                NumberRow {
                    visible: card.bevel && card.modifier.marks === ""
                    place: card.index
                    field: "angle"
                    title: qsTr("Edges sharper than (°)")
                    value: card.modifier.angle
                    decimals: 1
                    most: 180
                    step: 5
                }
                RowLayout {
                    Layout.fillWidth: true
                    visible: card.bevel
                    spacing: 4
                    Label {
                        Layout.fillWidth: true
                        text: qsTr("Or marked by")
                        elide: Text.ElideRight
                        font.pixelSize: 12
                    }
                    PropertyField {
                        objectName: "modifier" + card.index + "_marks"
                        Layout.preferredWidth: 120
                        keyHome: section.keyHome
                        placeholderText: qsTr("Attribute")
                        shown: card.modifier.marks !== undefined ? card.modifier.marks : ""
                        onCommit: (id, text) => backend.setBevelMarks(id, card.index, text)
                    }
                }

                // A wall's thickness, and which side of the surface it is on.
                NumberRow {
                    visible: card.wall
                    place: card.index
                    field: "thickness"
                    title: qsTr("Thickness")
                    value: card.modifier.thickness
                }
                NumberRow {
                    visible: card.wall
                    place: card.index
                    field: "side"
                    title: qsTr("Side (-1 in, 1 out)")
                    value: card.modifier.side
                    decimals: 2
                    least: -1
                    step: 0.1
                    most: 1
                }
                RowLayout {
                    Layout.fillWidth: true
                    visible: card.wall
                    spacing: 4
                    Repeater {
                        model: [["rims", qsTr("Rims")], ["even", qsTr("Even corners")]]
                        delegate: PanelButton {
                            required property var modelData
                            objectName: "modifier" + card.index + "_" + modelData[0]
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            text: modelData[1]
                            on: card.modifier[modelData[0]] === true
                            onActivated: backend.setSolidifySwitch(section.selected.id, card.index, modelData[0], !on)
                        }
                    }
                }

                // How many bones a skin follows, and how a point between them goes.
                RowLayout {
                    Layout.fillWidth: true
                    visible: card.skin
                    spacing: 4
                    Label {
                        Layout.fillWidth: true
                        text: card.skin ? qsTr("Bones: %1").arg(card.modifier.bones) : ""
                        elide: Text.ElideRight
                        font.pixelSize: 12
                    }
                    PanelButton {
                        objectName: "modifier" + card.index + "Volume"
                        on: card.modifier.method === "volume"
                        text: qsTr("Keep volume")
                        onActivated: backend.setSkinMethod(section.selected.id, card.index, on ? "linear" : "volume")
                    }
                }

                Label {
                    objectName: "modifier" + card.index + "SkinHint"
                    Layout.fillWidth: true
                    visible: card.skin
                    text: qsTr("Dragging a bone bends the mesh and sets a key. Turn the skin off to move a bone in the mesh.")
                    wrapMode: Text.Wrap
                    font.pixelSize: 11
                    opacity: 0.7
                }

                // A mirror's axes, each a switch in its axis's colour.
                RowLayout {
                    Layout.fillWidth: true
                    visible: card.mirror
                    spacing: 4
                    Label {
                        Layout.preferredWidth: 56
                        text: qsTr("Axes")
                        elide: Text.ElideRight
                        font.pixelSize: 12
                    }
                    Repeater {
                        model: ["X", "Y", "Z"]
                        delegate: PanelButton {
                            required property string modelData
                            required property int index
                            objectName: "modifier" + card.index + "Axis" + modelData
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            text: modelData
                            font.bold: true
                            tint: [theme.colors.red, theme.colors.green, theme.colors.blue][index]
                            on: card.modifier.axes !== undefined && card.modifier.axes[index] === true
                            onActivated: backend.setMirrorAxis(section.selected.id, card.index, index, !on)
                        }
                    }
                }

                // An array's count, then its offset.
                RowLayout {
                    Layout.fillWidth: true
                    visible: card.array
                    spacing: 4
                    Label {
                        Layout.preferredWidth: 56
                        text: qsTr("Count")
                        elide: Text.ElideRight
                        font.pixelSize: 12
                    }
                    PropertyField {
                        id: countField
                        objectName: "modifier" + card.index + "Count"
                        Layout.preferredWidth: 56
                        keyHome: section.keyHome
                        horizontalAlignment: TextInput.AlignRight
                        shown: card.modifier.count !== undefined ? section.format(card.modifier.count, 0, translator.language) : ""
                        onCommit: (id, text) => {
                            const value = section.parse(text)
                            if (!isNaN(value))
                                backend.setArrayCount(id, card.index, Math.round(value))
                        }
                        // Up and Down nudge it, committed with the rest of
                        // the edit, so a run of presses is one step.
                        function nudge(by) {
                            const value = section.parse(text)
                            const from = isNaN(value) ? card.modifier.count : Math.round(value)
                            text = section.format(Math.max(1, Math.min(100, from + by)), 0, translator.language)
                        }
                        Keys.onUpPressed: nudge(1)
                        Keys.onDownPressed: nudge(-1)
                    }
                    Item { Layout.fillWidth: true }
                }
                VectorFields {
                    Layout.fillWidth: true
                    visible: card.array
                    namePrefix: "modifier" + card.index + "Offset"
                    title: qsTr("Offset")
                    value: card.modifier.offset
                    keyHome: section.keyHome
                    custom: true
                    nudgeStep: 0.1
                    onEdited: (id, axis, number) => {
                        const old = card.modifier.offset
                        backend.setArrayOffset(id, card.index, Qt.vector3d(axis === 0 ? number : old.x,
                                                                            axis === 1 ? number : old.y,
                                                                            axis === 2 ? number : old.z))
                    }
                }

                // What a boolean does, with which object, and what is wrong.
                RowLayout {
                    Layout.fillWidth: true
                    visible: card.combines
                    spacing: 4
                    Repeater {
                        model: [["difference", qsTr("Cut")], ["union", qsTr("Join")], ["intersection", qsTr("Overlap")]]
                        delegate: PanelButton {
                            required property var modelData
                            objectName: "modifier" + card.index + "How_" + modelData[0]
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            text: modelData[1]
                            on: card.modifier.how === modelData[0]
                            onActivated: backend.setBooleanHow(section.selected.id, card.index, modelData[0])
                        }
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    visible: card.combines
                    spacing: 4
                    // Selects it, to move or change it.
                    PanelButton {
                        objectName: "modifier" + card.index + "With"
                        Layout.fillWidth: true
                        text: card.modifier.withName !== undefined ? card.modifier.withName : ""
                        enabled: card.modifier.withId !== undefined && card.modifier.withId >= 0
                        Accessible.name: qsTr("Select %1").arg(text)
                        onActivated: {
                            section.keyHome.forceActiveFocus()
                            backend.select(card.modifier.withId)
                        }
                    }
                    PanelButton {
                        objectName: "modifier" + card.index + "Keep"
                        text: qsTr("Shown")
                        on: card.modifier.keep === true
                        onActivated: backend.setBooleanKeep(section.selected.id, card.index, !on)
                    }
                }
                // Whether the other's materials come with it.
                PanelButton {
                    objectName: "modifier" + card.index + "Brings"
                    visible: card.combines
                    text: qsTr("With its materials")
                    on: card.modifier.brings === true
                    onActivated: backend.setBooleanBrings(section.selected.id, card.index, !on)
                }
                // The board of what it is made by.
                PanelButton {
                    objectName: "modifier" + card.index + "Nodes"
                    visible: card.recipe
                    text: qsTr("Nodes")
                    onActivated: section.nodesAsked(card.index)
                }
                // A recipe's inputs, by name: a number, or the object it is
                // made with, which is the other one selected.
                Repeater {
                    model: card.recipe && card.modifier.inputs !== undefined ? card.modifier.inputs.length : 0
                    delegate: RowLayout {
                        id: inputRow
                        required property int index
                        readonly property var input: card.modifier.inputs !== undefined && card.modifier.inputs[index] !== undefined
                            ? card.modifier.inputs[index] : ({})
                        Layout.fillWidth: true
                        spacing: 4
                        Label {
                            Layout.fillWidth: true
                            text: inputRow.input.name !== undefined ? inputRow.input.name.replace(/_/g, " ") : ""
                            elide: Text.ElideRight
                            font.pixelSize: 12
                            HoverHandler { id: inputHover }
                            ToolTip.visible: inputHover.hovered && inputRow.input.about !== undefined && inputRow.input.about !== ""
                            ToolTip.text: inputRow.input.about !== undefined ? inputRow.input.about : ""
                            ToolTip.delay: 500
                        }
                        PropertyField {
                            objectName: "modifier" + card.index + "Input_" + inputRow.input.name
                            Layout.preferredWidth: 84
                            visible: inputRow.input.object !== true
                            keyHome: section.keyHome
                            horizontalAlignment: TextInput.AlignRight
                            target: "modifier." + card.index + "." + inputRow.input.name
                            formula: inputRow.input.formula || ""
                            keepsTarget: true
                            readonly property int decimals: inputRow.input.whole === true ? 0 : 3
                            shown: inputRow.input.value !== undefined ? section.format(inputRow.input.value, decimals, translator.language) : ""
                            onCommit: (id, text) => {
                                const value = section.parse(text)
                                if (!isNaN(value))
                                    backend.setRecipeNumber(id, card.index, inputRow.input.name, value)
                            }
                            // By one, or by a tenth of what it is.
                            function nudge(by) {
                                const typed = section.parse(text)
                                const from = isNaN(typed) ? inputRow.input.value : typed
                                const step = inputRow.input.whole ? 1 : Math.pow(10, Math.floor(Math.log10(Math.max(Math.abs(from), 0.01)))) / 10
                                text = section.format(Math.max(inputRow.input.least, Math.min(inputRow.input.most, from + by * step)),
                                                      decimals, translator.language)
                            }
                            Keys.onUpPressed: nudge(1)
                            Keys.onDownPressed: nudge(-1)
                        }
                        PanelButton {
                            objectName: "modifier" + card.index + "Input_" + inputRow.input.name + "Object"
                            Layout.preferredWidth: 120
                            visible: inputRow.input.object === true
                            text: inputRow.input.withName ? inputRow.input.withName : qsTr("Use selected")
                            Accessible.name: inputRow.input.withName ? qsTr("Select %1").arg(text) : text
                            enabled: inputRow.input.withId >= 0 || backend.selectedCount > 1
                            // Selects what it has, and with another object
                            // selected takes that one.
                            onActivated: {
                                section.keyHome.forceActiveFocus()
                                if (backend.selectedCount > 1)
                                    backend.useSelectedInRecipe(card.index, inputRow.input.name)
                                else
                                    backend.select(inputRow.input.withId)
                            }
                        }
                    }
                }
                Label {
                    objectName: "modifier" + card.index + "Trouble"
                    Layout.fillWidth: true
                    visible: card.trouble !== ""
                    wrapMode: Text.Wrap
                    font.pixelSize: 12
                    color: theme.colors.yellow
                    text: card.trouble
                }

                // A subdivision's levels.
                RowLayout {
                    Layout.fillWidth: true
                    visible: card.subdivision
                    spacing: 4
                    Label {
                        Layout.preferredWidth: 56
                        text: qsTr("Levels")
                        elide: Text.ElideRight
                        font.pixelSize: 12
                    }
                    PropertyField {
                        objectName: "modifier" + card.index + "Levels"
                        Layout.preferredWidth: 56
                        keyHome: section.keyHome
                        horizontalAlignment: TextInput.AlignRight
                        shown: card.modifier.levels !== undefined ? section.format(card.modifier.levels, 0, translator.language) : ""
                        onCommit: (id, text) => {
                            const value = section.parse(text)
                            if (!isNaN(value))
                                backend.setSubdivisionLevels(id, card.index, Math.round(value))
                        }
                        // Up and Down nudge them, as the array's count.
                        function nudge(by) {
                            const value = section.parse(text)
                            const from = isNaN(value) ? card.modifier.levels : Math.round(value)
                            text = section.format(Math.max(1, Math.min(section.maxLevels, from + by)), 0, translator.language)
                        }
                        Keys.onUpPressed: nudge(1)
                        Keys.onDownPressed: nudge(-1)
                    }
                    Item { Layout.fillWidth: true }
                }
            }
        }
    }

    // What the stack makes, and whether a limit cut it short.
    Label {
        objectName: "modifierResult"
        Layout.fillWidth: true
        visible: section.modifierCount > 0
        wrapMode: Text.Wrap
        font.pixelSize: 12
        color: section.selected.modifiersCut ? theme.colors.yellow : section.muted
        text: section.selected.overRoom ? qsTr("Left out: the whole scene has no more room for it.")
            : section.selected.modifiersCut
            ? qsTr("Cut short at %1 faces, to stay within %2, the most one object can have.")
                  .arg(section.format(section.selected.evaluatedFaces, 0, translator.language))
                  .arg(section.format(section.selected.evaluatedFaceLimit, 0, translator.language))
            : qsTr("Makes %1 vertices and %2 faces.").arg(section.format(section.selected.evaluatedVertices, 0, translator.language))
                  .arg(section.format(section.selected.evaluatedFaces, 0, translator.language))
    }
}
