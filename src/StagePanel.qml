import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The properties a light, a camera or a bone has instead of a mesh's. A light's
// strength, a spot's cone and whether it casts shadows, going to every
// selected light; a camera's field of view, whether renders come from it,
// and the render's own settings, which belong to the scene and are saved
// with it. Its colour is the panel's colour, the light's own.
ColumnLayout {
    id: stage

    property Item keyHome
    readonly property var selected: backend.selected
    readonly property bool light: selected.kind === "sun" || selected.kind === "point" || selected.kind === "spot"
                                  || selected.kind === "area"
    readonly property bool camera: selected.kind === "camera"
    readonly property bool parallel: camera && selected.parallelHeight > 0
    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)

    readonly property bool bone: selected.kind === "bone"

    visible: light || camera || bone
    spacing: 10

    // Numbers as the transform fields write and read them: in the user's
    // locale, then the C locale, NaN for anything else.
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

    component Caption: Label {
        font.pixelSize: 12
        color: stage.muted
    }

    // A caption with a key marker for the channel the field below it is.
    component KeyedCaption: RowLayout {
        id: keyedCaption
        property alias text: captionLabel.text
        property string channel
        Layout.fillWidth: true
        spacing: 4
        Caption {
            id: captionLabel
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
        }
        KeyMarker {
            Layout.preferredHeight: 14
            channel: keyedCaption.channel
            keyHome: stage.keyHome
        }
    }

    // How long a bone is.
    ColumnLayout {
        Layout.fillWidth: true
        visible: stage.bone
        spacing: 4
        Caption { text: qsTr("Length") }
        PropertyField {
            id: boneLengthField
            objectName: "boneLengthField"
            Layout.fillWidth: true
            keyHome: stage.keyHome
            shown: stage.bone ? stage.format(stage.selected.length, 3, translator.language) : ""
            onCommit: (id, text) => {
                const number = stage.parse(text)
                if (!isNaN(number))
                    backend.setBoneLength(boneLengthField.editIds, number)
            }
        }
    }

    // The light: strength, and for a spot its cone, side by side.
    RowLayout {
        Layout.fillWidth: true
        visible: stage.light
        spacing: 8
        ColumnLayout {
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            spacing: 4
            KeyedCaption { text: qsTr("Strength"); channel: "strength" }
            PropertyField {
                id: strengthField
                objectName: "strengthField"
                Layout.fillWidth: true
                keyHome: stage.keyHome
                shown: stage.light ? stage.format(stage.selected.strength, 2, translator.language) : ""
                onCommit: (id, text) => {
                    const number = stage.parse(text)
                    if (!isNaN(number))
                        backend.setStrength(strengthField.editIds, number)
                }
            }
        }
        ColumnLayout {
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            spacing: 4
            visible: stage.selected.kind === "spot"
            Caption { text: qsTr("Cone (degrees)") }
            PropertyField {
                id: angleField
                objectName: "spotAngleField"
                Layout.fillWidth: true
                keyHome: stage.keyHome
                shown: stage.light ? stage.format(stage.selected.spotAngle, 1, translator.language) : ""
                onCommit: (id, text) => {
                    const number = stage.parse(text)
                    if (!isNaN(number))
                        backend.setSpotAngle(angleField.editIds, number)
                }
            }
        }
    }
    // An area light: what it shines from.
    RowLayout {
        Layout.fillWidth: true
        visible: stage.selected.kind === "area"
        spacing: 8
        ColumnLayout {
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            spacing: 4
            Caption { text: stage.selected.panelDisc === true ? qsTr("Diameter") : qsTr("Width") }
            PropertyField {
                id: panelWidthField
                objectName: "panelWidthField"
                Layout.fillWidth: true
                keyHome: stage.keyHome
                shown: stage.light ? stage.format(stage.selected.panelWidth, 2, translator.language) : ""
                onCommit: (id, text) => {
                    const number = stage.parse(text)
                    if (!isNaN(number))
                        backend.setPanelWidth(panelWidthField.editIds, number)
                }
            }
        }
        ColumnLayout {
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            spacing: 4
            visible: stage.selected.panelDisc !== true
            Caption { text: qsTr("Height") }
            PropertyField {
                id: panelHeightField
                objectName: "panelHeightField"
                Layout.fillWidth: true
                keyHome: stage.keyHome
                shown: stage.light ? stage.format(stage.selected.panelHeight, 2, translator.language) : ""
                onCommit: (id, text) => {
                    const number = stage.parse(text)
                    if (!isNaN(number))
                        backend.setPanelHeight(panelHeightField.editIds, number)
                }
            }
        }
    }
    PanelSwitch {
        objectName: "panelDiscSwitch"
        visible: stage.selected.kind === "area"
        text: qsTr("Round")
        checked: stage.selected.panelDisc === true
        onToggled: {
            stage.keyHome.forceActiveFocus()
            backend.setPanelDisc(backend.selectedIds, checked)
        }
    }
    PanelSwitch {
        objectName: "shadowSwitch"
        visible: stage.light
        text: qsTr("Casts shadows")
        checked: stage.light && stage.selected.castsShadow === true
        // The keyboard goes back to the viewport, so a key after a click
        // reaches the scene rather than the switch.
        onToggled: {
            stage.keyHome.forceActiveFocus()
            backend.setCastsShadow(backend.selectedIds, checked)
        }
    }

    // The camera: how wide it sees, and whether renders come from it.
    PanelSwitch {
        objectName: "perspectiveSwitch"
        visible: stage.camera
        text: qsTr("Perspective")
        checked: stage.camera && !stage.parallel
        onToggled: {
            stage.keyHome.forceActiveFocus()
            backend.setParallel(backend.selectedIds, !checked)
        }
    }
    // Without it, how many scene units it shows from top to bottom.
    ColumnLayout {
        Layout.fillWidth: true
        visible: stage.camera && stage.parallel
        spacing: 4
        KeyedCaption { text: qsTr("Height in view"); channel: "height" }
        PropertyField {
            id: parallelHeightField
            objectName: "parallelHeightField"
            Layout.fillWidth: true
            keyHome: stage.keyHome
            shown: stage.parallel ? stage.format(stage.selected.parallelHeight, 3, translator.language) : ""
            onCommit: (id, text) => {
                const number = stage.parse(text)
                if (!isNaN(number) && number > 0)
                    backend.setParallelHeight(parallelHeightField.editIds, number)
            }
        }
    }
    ColumnLayout {
        Layout.fillWidth: true
        visible: stage.camera && !stage.parallel
        spacing: 4
        KeyedCaption { text: qsTr("Field of view (degrees)"); channel: "fov" }
        PropertyField {
            id: fovField
            objectName: "fieldOfViewField"
            Layout.fillWidth: true
            keyHome: stage.keyHome
            shown: stage.camera ? stage.format(stage.selected.fieldOfView, 1, translator.language) : ""
            onCommit: (id, text) => {
                const number = stage.parse(text)
                if (!isNaN(number))
                    backend.setFieldOfView(fovField.editIds, number)
            }
        }
    }
    // Depth of field (see depthoffield.h): the lens's width, 0 for none,
    // and the distance that is sharp, side by side. A focus never set reads
    // as automatic: the render focuses on what is in the middle.
    RowLayout {
        Layout.fillWidth: true
        visible: stage.camera
        spacing: 8
        ColumnLayout {
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            spacing: 4
            KeyedCaption { text: qsTr("Blur"); channel: "blur" }
            PropertyField {
                id: blurField
                objectName: "blurField"
                Layout.fillWidth: true
                keyHome: stage.keyHome
                shown: stage.camera ? stage.format(stage.selected.blur, 2, translator.language) : ""
                onCommit: (id, text) => {
                    const number = stage.parse(text)
                    if (!isNaN(number))
                        backend.setBlur(blurField.editIds, number)
                }
            }
        }
        ColumnLayout {
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            spacing: 4
            KeyedCaption {
                text: stage.selected.focus > 0 ? qsTr("Focus distance") : qsTr("Focus (automatic)")
                channel: "focus"
            }
            PropertyField {
                id: focusField
                objectName: "focusField"
                Layout.fillWidth: true
                keyHome: stage.keyHome
                shown: stage.camera && stage.selected.focus > 0 ? stage.format(stage.selected.focus, 2, translator.language) : ""
                onCommit: (id, text) => {
                    const number = stage.parse(text)
                    if (!isNaN(number))
                        backend.setFocus(focusField.editIds, number)
                }
            }
        }
    }
    // Focusing on another object: that object selected, then the camera
    // added to the selection, so the camera is the one the panel shows.
    Button {
        id: focusOnButton
        objectName: "focusOnButton"
        readonly property int target: {
            const ids = backend.selectedIds
            for (let i = 0; i < ids.length; ++i)
                if (ids[i] !== backend.selectedId)
                    return ids[i]
            return -1
        }
        Layout.fillWidth: true
        visible: stage.camera && target >= 0
        flat: true
        Material.roundedScale: theme.radius
        text: target >= 0 ? qsTr("Focus on %1").arg(backend.get(target).name || "") : ""
        onClicked: {
            stage.keyHome.forceActiveFocus()
            backend.focusOn(backend.selectedId, target)
        }
    }
    Caption {
        objectName: "focusOnHint"
        Layout.fillWidth: true
        visible: stage.camera && focusOnButton.target < 0
        horizontalAlignment: Text.AlignLeft
        wrapMode: Text.Wrap
        text: qsTr("To focus on an object, select it, then Shift-click the camera.")
    }
    RowLayout {
        Layout.fillWidth: true
        visible: stage.camera
        spacing: 8
        Label {
            objectName: "activeCameraLabel"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            wrapMode: Text.Wrap
            font.pixelSize: 12
            text: stage.selected.activeCamera ? qsTr("Renders come from this camera. 0 looks through it.")
                                              : qsTr("Another camera renders. Ctrl+0 makes this one the camera.")
            color: stage.selected.activeCamera ? theme.accent : stage.muted
        }
        // A key here is a cut to this camera at this frame.
        KeyMarker {
            channel: "active"
            keyHome: stage.keyHome
        }
        Button {
            objectName: "makeActiveButton"
            visible: !stage.selected.activeCamera
            flat: true
            Material.roundedScale: theme.radius
            text: qsTr("Use")
            onClicked: {
                stage.keyHome.forceActiveFocus()
                backend.useCamera(backend.selectedId)
            }
        }
    }

    // The render, the scene's: its size and background.
    Rectangle {
        Layout.fillWidth: true
        Layout.topMargin: 4
        visible: stage.camera
        implicitHeight: 1
        color: theme.colors.selection
    }
    Label {
        visible: stage.camera
        text: qsTr("Render")
        font.bold: true
    }
    // Pixels, as plain digits: 1920 rather than 1,920.
    RowLayout {
        Layout.fillWidth: true
        visible: stage.camera
        spacing: 8
        ColumnLayout {
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            spacing: 4
            Caption { text: qsTr("Width") }
            PropertyField {
                objectName: "renderWidthField"
                Layout.fillWidth: true
                keyHome: stage.keyHome
                shown: String(backend.renderWidth)
                onCommit: (id, text) => {
                    const number = Math.round(stage.parse(text))
                    if (!isNaN(number))
                        backend.setRenderSize(number, backend.renderHeight)
                }
            }
        }
        ColumnLayout {
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            spacing: 4
            Caption { text: qsTr("Height") }
            PropertyField {
                objectName: "renderHeightField"
                Layout.fillWidth: true
                keyHome: stage.keyHome
                shown: String(backend.renderHeight)
                onCommit: (id, text) => {
                    const number = Math.round(stage.parse(text))
                    if (!isNaN(number))
                        backend.setRenderSize(backend.renderWidth, number)
                }
            }
        }
    }
    ColumnLayout {
        Layout.fillWidth: true
        visible: stage.camera
        spacing: 4
        Caption { text: qsTr("Background") }
        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            // The background as it renders: a checkerboard when there is
            // none, the colour otherwise.
            Rectangle {
                Layout.preferredWidth: 32
                Layout.preferredHeight: 32
                radius: Math.min(4, theme.radius)
                color: backend.renderTransparent ? "transparent" : backend.renderBackground
                border.width: 1
                border.color: theme.colors.selection
                clip: true
                Grid {
                    anchors.fill: parent
                    anchors.margins: 1
                    visible: backend.renderTransparent
                    columns: 4
                    Repeater {
                        model: 16
                        delegate: Rectangle {
                            required property int index
                            width: 7.5
                            height: 7.5
                            color: (index + Math.floor(index / 4)) % 2 ? "#cccccc" : "#ffffff"
                        }
                    }
                }
            }
            PropertyField {
                id: backgroundField
                objectName: "renderBackgroundField"
                Layout.fillWidth: true
                keyHome: stage.keyHome
                enabled: !backend.renderTransparent
                shown: String(backend.renderBackground)
                onCommit: (id, text) => {
                    const color = stage.hexColor(text)
                    if (color !== null)
                        backend.setRenderBackground(color)
                }
            }
        }
        PanelSwitch {
            objectName: "transparentSwitch"
            text: qsTr("Transparent")
            checked: backend.renderTransparent
            onToggled: {
                stage.keyHome.forceActiveFocus()
                backend.setRenderTransparent(checked)
            }
        }
        // How the light becomes a picture (see pictureview.h).
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            ColumnLayout {
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                spacing: 4
                Caption { text: qsTr("Exposure (stops)"); Layout.fillWidth: true; elide: Text.ElideRight }
                PropertyField {
                    objectName: "exposureField"
                    Layout.fillWidth: true
                    keyHome: stage.keyHome
                    shown: stage.format(backend.pictureView.exposure, 2, translator.language)
                    onCommit: (id, text) => {
                        const number = stage.parse(text)
                        if (!isNaN(number))
                            backend.setPictureView({exposure: number})
                    }
                }
            }
            ColumnLayout {
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                spacing: 4
                Caption { text: qsTr("White balance (K)"); Layout.fillWidth: true; elide: Text.ElideRight }
                PropertyField {
                    objectName: "whiteBalanceField"
                    Layout.fillWidth: true
                    keyHome: stage.keyHome
                    shown: String(Math.round(backend.pictureView.whiteBalance))
                    onCommit: (id, text) => {
                        const number = stage.parse(text)
                        if (!isNaN(number))
                            backend.setPictureView({whiteBalance: number})
                    }
                }
            }
        }
        PanelSwitch {
            objectName: "filmicSwitch"
            text: qsTr("Soft highlights (filmic)")
            checked: backend.pictureView.filmic === true
            onToggled: {
                stage.keyHome.forceActiveFocus()
                backend.setPictureView({view: checked ? "filmic" : "standard"})
            }
        }
        PanelSwitch {
            objectName: "haloSwitch"
            text: qsTr("Halo round what glows")
            checked: backend.halo
            onToggled: {
                stage.keyHome.forceActiveFocus()
                backend.halo = checked
            }
        }
        // How long the shutter is open (see pathmotion.h).
        Caption { text: qsTr("Motion blur (0 to 1)"); Layout.fillWidth: true; elide: Text.ElideRight }
        PropertyField {
            objectName: "shutterField"
            Layout.fillWidth: true
            keyHome: stage.keyHome
            shown: stage.format(backend.shutter, 2, translator.language)
            onCommit: (id, text) => {
                const number = stage.parse(text)
                if (!isNaN(number))
                    backend.setShutter(number)
            }
        }
        Caption {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: qsTr("F12 renders the active camera's view to a PNG.")
        }
    }

    // What lights the scene all round: the scene's, as the render is.
    EnvironmentSection {
        Layout.fillWidth: true
        keyHome: stage.keyHome
    }

    // A hex colour with or without its #, six digits or three, or null.
    function hexColor(text) {
        let hex = text.trim().replace(/^#/, "")
        if (/^[0-9a-fA-F]{3}$/.test(hex))
            hex = hex[0] + hex[0] + hex[1] + hex[1] + hex[2] + hex[2]
        if (!/^[0-9a-fA-F]{6}$/.test(hex))
            return null
        const channel = at => parseInt(hex.substr(at, 2), 16) / 255
        return Qt.rgba(channel(0), channel(2), channel(4), 1)
    }
}
