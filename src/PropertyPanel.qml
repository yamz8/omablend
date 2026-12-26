import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The active object's properties: its name, its transform as X/Y/Z fields,
// its color, as swatches from the theme and a hex field, its material, and
// its modifiers.
// With several objects selected it says how many: the name and transform
// are the active object's, and a color or material goes to all of them. Under
// the name, the object it is parented to, when it has one. In edit mode what is selected
// of its mesh comes first. With nothing selected it says so.
Item {
    id: panel

    property Item keyHome
    signal nodesAsked(int index)
    // For sculpt mode: the viewport's SculptTool, and what its brushes are called.
    property var sculpt
    property Brushes brushes
    readonly property var selected: backend.selected
    // Of the material chosen in the list, or the object's own.
    readonly property color shownColor: backend.materialPart !== "" ? backend.selectedMaterial.color : selected.color || "transparent"
    readonly property bool hasSelection: selected.id !== undefined
    // A material slider is held; the window's single keys wait.
    readonly property bool materialDragging: materialSection.dragging
    // A light or a camera has no scale, and a camera no colour; StagePanel
    // shows what they have instead.
    readonly property bool staged: selected.kind === "sun" || selected.kind === "point" || selected.kind === "spot" || selected.kind === "area"
                                   || selected.kind === "camera"
    // The height the properties want, so the panel can give the list the rest.
    implicitHeight: hasSelection ? form.implicitHeight : empty.implicitHeight + 32

    // Puts the keyboard in the words of a text; false for anything else.
    function editText() {
        if (!textSection.isText)
            return false
        textSection.edit()
        return true
    }

    // F2: put the keyboard in the name field with the name selected.
    function rename() {
        if (!hasSelection)
            return
        nameField.forceActiveFocus()
        nameField.selectAll()
    }

    Label {
        id: empty
        objectName: "noSelection"
        anchors.centerIn: parent
        width: parent.width - 32
        visible: !panel.hasSelection
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        text: qsTr("Nothing is selected. Click an object or press ↓.")
        color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
    }

    ColumnLayout {
        id: form
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        visible: panel.hasSelection
        spacing: 10

        EditInfo {
            objectName: "editInfo"
            Layout.fillWidth: true
            Layout.bottomMargin: 6
            visible: backend.editing && !backend.sculpting && !curveSection.isCurve
        }
        SculptInfo {
            objectName: "sculptInfo"
            Layout.fillWidth: true
            Layout.bottomMargin: 6
            visible: backend.sculpting
            keyHome: panel.keyHome
            sculpt: panel.sculpt
            brushes: panel.brushes
        }
        CurveSection {
            id: curveSection
            objectName: "curveSection"
            Layout.fillWidth: true
            Layout.bottomMargin: 6
            keyHome: panel.keyHome
        }
        TextSection {
            id: textSection
            objectName: "textSection"
            Layout.fillWidth: true
            Layout.bottomMargin: 6
            keyHome: panel.keyHome
        }
        BlendSection {
            objectName: "blendSection"
            Layout.fillWidth: true
            Layout.bottomMargin: 6
            keyHome: panel.keyHome
        }

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 2
            visible: backend.selectedCount > 1
            Label {
                objectName: "selectionCount"
                Layout.fillWidth: true
                text: qsTr("%Ln objects selected", "", backend.selectedCount)
                font.bold: true
            }
            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                wrapMode: Text.Wrap
                text: qsTr("Name and transform edit %1. A color goes to all of them, a material to those with a surface.").arg(panel.hasSelection ? panel.selected.name : "")
                font.pixelSize: 12
                color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 4
            Label {
                text: qsTr("Name")
                font.pixelSize: 12
                color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
            }
            PropertyField {
                id: nameField
                objectName: "nameField"
                Layout.fillWidth: true
                keyHome: panel.keyHome
                shown: panel.hasSelection ? panel.selected.name : ""
                onCommit: (id, text) => backend.rename(id, text)
            }
        }

        // The object it is parented to, if any, and a way to unlink it.
        // Nothing shows for an object with no parent.
        RowLayout {
            objectName: "parentRow"
            Layout.fillWidth: true
            visible: panel.hasSelection && panel.selected.parentName !== ""
            spacing: 8
            Label {
                objectName: "parentLabel"
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                elide: Text.ElideRight
                font.pixelSize: 12
                text: qsTr("Parent: %1").arg(panel.hasSelection ? panel.selected.parentName : "")
                color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
            }
            Button {
                objectName: "clearParentButton"
                flat: true
                Material.roundedScale: theme.radius
                Layout.preferredHeight: 32
                topInset: 0
                bottomInset: 0
                text: qsTr("Clear")
                onClicked: {
                    panel.keyHome.forceActiveFocus()
                    backend.clearParent([panel.selected.id])
                }
            }
        }

        // Says whom else a change of the shape, the color or the material
        // reaches, above all of them, and offers to part the selection.
        RowLayout {
            id: sharing
            objectName: "sharing"
            readonly property var source: backend.selectedMaterial
            readonly property int others: Math.max(source.meshUsers || 0, source.materialUsers || 0) - 1
            Layout.fillWidth: true
            visible: panel.hasSelection && others > 0
            spacing: 8
            Label {
                objectName: "sharingText"
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                wrapMode: Text.Wrap
                font.pixelSize: 12
                color: theme.accent
                text: sharing.source.materialUsers === sharing.source.meshUsers
                    ? qsTr("Shares its shape and material with %n others.", "", sharing.others)
                    : sharing.source.meshUsers > 1 ? qsTr("Shares its shape with %n others.", "", sharing.source.meshUsers - 1)
                    : qsTr("Shares its material with %n others.", "", sharing.source.materialUsers - 1)
            }
            Button {
                objectName: "makeOwn"
                flat: true
                Material.roundedScale: theme.radius
                Layout.preferredHeight: 32
                topInset: 0
                bottomInset: 0
                font.pixelSize: 12
                leftPadding: 8
                rightPadding: 8
                text: qsTr("Make its own")
                onClicked: {
                    panel.keyHome.forceActiveFocus()
                    backend.unlinkSelected()
                }
            }
        }

        // The selection's keys, all of them, taken away; each object keeps
        // the pose it shows now.
        RowLayout {
            objectName: "animationRow"
            Layout.fillWidth: true
            visible: panel.hasSelection && backend.keyFrames.length > 0 && !backend.editing
            spacing: 8
            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                elide: Text.ElideRight
                font.pixelSize: 12
                text: qsTr("Keyed on %Ln frames", "", backend.keyFrames.length)
                color: theme.accent
            }
            Button {
                objectName: "clearAnimationButton"
                flat: true
                Material.roundedScale: theme.radius
                Layout.preferredHeight: 32
                topInset: 0
                bottomInset: 0
                // Small and tight, so the count beside it is never cut short.
                font.pixelSize: 12
                leftPadding: 8
                rightPadding: 8
                text: qsTr("Clear animation")
                onClicked: {
                    panel.keyHome.forceActiveFocus()
                    backend.clearAnimation()
                }
            }
        }

        VectorFields {
            Layout.fillWidth: true
            which: "position"
            channel: "position"
            nudgeStep: 0.1
            title: qsTr("Position")
            value: panel.selected.position
            keyHome: panel.keyHome
        }
        VectorFields {
            Layout.fillWidth: true
            which: "rotation"
            channel: "rotation"
            nudgeStep: 5
            title: qsTr("Rotation (degrees)")
            value: panel.selected.rotation
            keyHome: panel.keyHome
        }
        StagePanel {
            objectName: "stagePanel"
            Layout.fillWidth: true
            keyHome: panel.keyHome
        }
        VectorFields {
            Layout.fillWidth: true
            visible: !panel.staged
            which: "scale"
            channel: "scale"
            nudgeStep: 0.1
            title: qsTr("Scale")
            value: panel.selected.scale
            keyHome: panel.keyHome
        }

        // Whether it is shown, which H and the list's eye change: keyed, it
        // can appear and disappear over time.
        RowLayout {
            objectName: "visibilityRow"
            Layout.fillWidth: true
            visible: visibilityKey.fits
            spacing: 4
            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                text: panel.selected.visible === false ? qsTr("Hidden") : qsTr("Shown")
                font.pixelSize: 12
                color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
            }
            KeyMarker {
                id: visibilityKey
                Layout.preferredHeight: 14
                channel: "visible"
                keyHome: panel.keyHome
            }
        }

        MaterialList {
            objectName: "materialListSection"
            Layout.fillWidth: true
            keyHome: panel.keyHome
        }

        ColumnLayout {
            Layout.fillWidth: true
            visible: panel.selected.kind !== "camera" && panel.selected.kind !== "bone"
            spacing: 6
            RowLayout {
                Layout.fillWidth: true
                spacing: 4
                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    text: qsTr("Color")
                    font.pixelSize: 12
                    color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
                }
                KeyMarker {
                    Layout.preferredHeight: 14
                    channel: "color"
                    keyHome: panel.keyHome
                    visible: fits && backend.materialPart === ""
                }
            }

            // The theme's own colors, so a scene made on one theme suits it.
            // A swatch sets the color it shows now; switching themes later
            // doesn't repaint the scene.
            Flow {
                Layout.fillWidth: true
                spacing: 6
                Repeater {
                    model: [theme.colors.red, theme.colors.orange, theme.colors.yellow, theme.colors.green,
                        theme.colors.cyan, theme.colors.blue, theme.colors.magenta, theme.foreground]
                    delegate: Rectangle {
                        id: swatch
                        required property color modelData
                        required property int index
                        readonly property bool current: panel.hasSelection && Qt.colorEqual(panel.shownColor, modelData)
                        objectName: "swatch" + index
                        width: 22
                        height: 22
                        radius: Math.min(4, theme.radius)
                        color: modelData
                        border.width: current ? 2 : 1
                        border.color: current ? theme.foreground : theme.colors.selection

                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                panel.keyHome.forceActiveFocus()
                                backend.setColors(backend.selectedIds, swatch.modelData)
                            }
                        }
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                Rectangle {
                    Layout.preferredWidth: 32
                    Layout.preferredHeight: 32
                    radius: Math.min(4, theme.radius)
                    color: panel.hasSelection ? panel.shownColor : "transparent"
                    border.width: 1
                    border.color: theme.colors.selection
                }
                PropertyField {
                    id: colorField
                    objectName: "colorField"
                    Layout.fillWidth: true
                    keyHome: panel.keyHome
                    shown: panel.hasSelection ? String(panel.shownColor) : ""
                    onCommit: (id, text) => panel.applyColor(colorField.editIds, text)
                }
            }
        }

        MaterialSection {
            id: materialSection
            objectName: "materialSection"
            Layout.fillWidth: true
            Layout.topMargin: 4
            keyHome: panel.keyHome
        }

        ModifierSection {
            onNodesAsked: index => panel.nodesAsked(index)
            objectName: "modifierSection"
            Layout.fillWidth: true
            Layout.topMargin: 4
            keyHome: panel.keyHome
        }

        HairSection {
            objectName: "hairSection"
            Layout.fillWidth: true
            Layout.topMargin: 4
            keyHome: panel.keyHome
        }

        ParticleSection {
            objectName: "particleSection"
            Layout.fillWidth: true
            Layout.topMargin: 4
            keyHome: panel.keyHome
        }

        RigSection {
            objectName: "rigSection"
            Layout.fillWidth: true
            Layout.topMargin: 4
            keyHome: panel.keyHome
        }

        TextureSection {
            objectName: "textureSection"
            Layout.fillWidth: true
            Layout.topMargin: 4
            keyHome: panel.keyHome
        }
    }

    // A hex color with or without its #, six digits or three. Anything else
    // is ignored and the field shows the color it had.
    function applyColor(ids, text) {
        let hex = text.trim().replace(/^#/, "")
        if (/^[0-9a-fA-F]{3}$/.test(hex))
            hex = hex[0] + hex[0] + hex[1] + hex[1] + hex[2] + hex[2]
        if (!/^[0-9a-fA-F]{6}$/.test(hex))
            return
        const channel = at => parseInt(hex.substr(at, 2), 16) / 255
        backend.setColors(ids, Qt.rgba(channel(0), channel(2), channel(4), 1))
    }
}
