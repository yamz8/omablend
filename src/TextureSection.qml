import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The texture in the properties panel: which image is on the surface (none,
// a builtin pattern, or a file chosen through the desktop's file dialog),
// and once there is one, how big a tile is and how it is turned, its
// other pictures, and what the clear parts of one do. Like the material it shows the active mesh's
// and edits every selected mesh's, each change one undo step. An image that
// can't be read is named with why, as the object is drawn without it. It
// comes after the modifiers, so the keyboard's Tab reaches the material and
// the modifiers as before.
ColumnLayout {
    id: section

    property Item keyHome
    readonly property var selected: backend.selectedMaterial
    readonly property var texture: selected.texture !== undefined ? selected.texture : ({})
    readonly property bool textured: ["image", "normal", "roughness", "metallic", "occlusion", "emission", "opacity"].some(field => !!texture[field])
    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)

    visible: selected.id !== undefined
    spacing: 6

    // The builtins, in the order offered; their names are translated, the
    // values are what the file says after "builtin:".
    readonly property var builtins: [
        { value: "wood", name: qsTr("Wood") },
        { value: "planks", name: qsTr("Planks") },
        { value: "brick", name: qsTr("Brick") },
        { value: "tile", name: qsTr("Tile") },
        { value: "concrete", name: qsTr("Concrete") },
        { value: "fabric", name: qsTr("Fabric") },
        { value: "checker", name: qsTr("Checker") }
    ]
    readonly property var choices: [{ value: "", name: qsTr("None") }].concat(builtins)
        .concat([{ value: "file", name: qsTr("Image file…") }])

    // How the image lies (see texturefit.h).
    readonly property var fits: [
        { value: "keep", name: qsTr("Tiles, in proportion") },
        { value: "stretch", name: qsTr("Square tiles") },
        { value: "face", name: qsTr("Once, broad side") },
        { value: "front", name: qsTr("Once, front") },
        { value: "top", name: qsTr("Once, top") },
        { value: "side", name: qsTr("Once, side") }
    ]

    function fileName(path) {
        const at = path.lastIndexOf("/")
        return at < 0 ? path : path.slice(at + 1)
    }
    // What a map shows: its file's name, "Built-in" for a builtin's own, or
    // "None".
    function mapText(field, language) {
        void language
        const path = texture[field] || ""
        if (path === "")
            return (field === "normal" || field === "roughness") && texture.builtin ? qsTr("Built-in") : qsTr("None")
        return path.startsWith("builtin:") ? qsTr("Built-in") : fileName(path)
    }
    // Why the first image that can't be read can't, in words.
    function problem(language) {
        void language
        const field = texture.missing || ""
        if (field === "")
            return ""
        const status = texture[field + "Status"]
        const why = status === "unreadable" ? qsTr("can't be read") : status === "too large" ? qsTr("is too large")
                                                                       : qsTr("is missing")
        return qsTr("%1 %2; the object is drawn without it.").arg(fileName(texture[field] || "")).arg(why)
    }
    function ok(field) {
        const status = texture[field + "Status"]
        return status === undefined || status === "ok"
    }

    // What the clear parts of a picture do (see SceneTexture::alpha).
    readonly property var alphas: [
        { value: "solid", name: qsTr("Solid") },
        { value: "cut", name: qsTr("Cut out") },
        { value: "soft", name: qsTr("See-through") }
    ]

    // The language is an argument so a binding that formats re-renders when
    // it changes, even though only Qt.locale() reads it.
    function format(number, language, decimals) {
        void language
        return Number(number || 0).toLocaleString(Qt.locale(), "f", decimals === undefined ? 2 : decimals)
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

    // A small button the keyboard reaches by Tab alone, as the modifiers'.
    component PanelButton: Button {
        id: button
        readonly property bool holdsKeys: true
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
            color: button.enabled ? theme.foreground : section.muted
        }
        background: Rectangle {
            radius: Math.min(4, theme.radius)
            color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, button.down ? 0.14 : 0.06)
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

    Label {
        text: qsTr("Texture")
        font.pixelSize: 12
        color: section.muted
    }

    // The image: none, a builtin, or a file. A file chosen shows its name.
    RowLayout {
        Layout.fillWidth: true
        spacing: 6

        Label {
            Layout.preferredWidth: 76
            text: qsTr("Image")
            elide: Text.ElideRight
            font.pixelSize: 12
        }
        ComboBox {
            id: imageChoice
            objectName: "textureChoice"
            Layout.fillWidth: true
            Layout.minimumWidth: 60
            implicitHeight: 28
            focusPolicy: Qt.TabFocus
            font.pixelSize: 12
            // The window reads this to keep its single keys off.
            readonly property bool holdsKeys: true
            model: section.choices
            textRole: "name"
            valueRole: "value"
            readonly property string chosen: !section.textured ? ""
                : section.texture.builtin ? section.texture.builtin : "file"
            currentIndex: Math.max(0, section.choices.findIndex(choice => choice.value === chosen))
            displayText: chosen === "file" ? section.mapText("image", translator.language) : currentText
            onActivated: index => {
                const value = section.choices[index].value
                // Put back what is shown until the change comes back.
                currentIndex = Qt.binding(() => Math.max(0, section.choices.findIndex(choice => choice.value === chosen)))
                if (value === "file")
                    backend.chooseTextureImage("image")
                else
                    backend.setTextureField(backend.selectedIds, "image", value === "" ? "" : "builtin:" + value)
                section.keyHome.forceActiveFocus()
            }
            Keys.onEscapePressed: section.keyHome.forceActiveFocus()
        }
        PanelButton {
            objectName: "textureFile"
            visible: imageChoice.chosen === "file"
            text: qsTr("Choose…")
            onActivated: backend.chooseTextureImage("image")
        }
    }

    // Whether the image is repeated in tiles, or lies once over a side.
    RowLayout {
        Layout.fillWidth: true
        visible: section.textured
        spacing: 6

        Label {
            Layout.preferredWidth: 76
            text: qsTr("Fit")
            elide: Text.ElideRight
            font.pixelSize: 12
        }
        ComboBox {
            id: fitChoice
            objectName: "textureFit"
            Layout.fillWidth: true
            Layout.minimumWidth: 60
            implicitHeight: 28
            focusPolicy: Qt.TabFocus
            font.pixelSize: 12
            readonly property bool holdsKeys: true
            model: section.fits
            textRole: "name"
            valueRole: "value"
            currentIndex: Math.max(0, section.fits.findIndex(fit => fit.value === section.texture.fit))
            onActivated: index => {
                currentIndex = Qt.binding(() => Math.max(0, section.fits.findIndex(fit => fit.value === section.texture.fit)))
                backend.setTextureField(backend.selectedIds, "fit", section.fits[index].value)
                section.keyHome.forceActiveFocus()
            }
            Keys.onEscapePressed: section.keyHome.forceActiveFocus()
        }
    }

    // How big a tile is, in scene units, and how it is turned, in degrees.
    RowLayout {
        Layout.fillWidth: true
        visible: section.textured
        spacing: 6

        Label {
            Layout.preferredWidth: 76
            visible: section.texture.once !== true
            text: qsTr("Tile size")
            elide: Text.ElideRight
            font.pixelSize: 12
        }
        PropertyField {
            id: sizeField
            objectName: "textureSize"
            visible: section.texture.once !== true
            Layout.fillWidth: true
            Layout.minimumWidth: 40
            keyHome: section.keyHome
            horizontalAlignment: TextInput.AlignRight
            shown: section.format(section.texture.size, translator.language)
            onCommit: (id, text) => {
                const value = section.parse(text)
                if (!isNaN(value) && value > 0)
                    backend.setTextureField(sizeField.editIds, "size", value)
            }
        }
        Label {
            text: qsTr("Turn")
            elide: Text.ElideRight
            font.pixelSize: 12
        }
        PropertyField {
            id: rotationField
            objectName: "textureRotation"
            Layout.preferredWidth: 48
            keyHome: section.keyHome
            horizontalAlignment: TextInput.AlignRight
            shown: section.format(section.texture.rotation, translator.language, 0)
            onCommit: (id, text) => {
                const value = section.parse(text)
                if (!isNaN(value))
                    backend.setTextureField(rotationField.editIds, "rotation", value)
            }
        }
    }

    // A map: its name, a button to choose a file, and one to take it off
    // (back to the builtin's own, or none).
    component MapRow: RowLayout {
        id: row
        property string field
        property string title

        Layout.fillWidth: true
        visible: section.textured
        spacing: 6

        Label {
            Layout.preferredWidth: 76
            text: row.title
            elide: Text.ElideRight
            font.pixelSize: 12
        }
        Label {
            objectName: row.field + "MapName"
            Layout.fillWidth: true
            Layout.minimumWidth: 30
            text: section.mapText(row.field, translator.language)
            elide: Text.ElideMiddle
            font.pixelSize: 12
            color: section.ok(row.field) ? theme.foreground : theme.colors.red
        }
        PanelButton {
            objectName: row.field + "MapChoose"
            text: qsTr("Choose…")
            onActivated: backend.chooseTextureImage(row.field)
        }
        PanelButton {
            objectName: row.field + "MapClear"
            visible: (section.texture[row.field] || "") !== ""
            text: "×"
            Accessible.name: qsTr("Remove")
            onActivated: backend.setTextureField(backend.selectedIds, row.field, "")
        }
    }

    MapRow {
        field: "normal"
        title: qsTr("Normal")
    }
    MapRow {
        field: "roughness"
        title: qsTr("Roughness")
    }
    MapRow {
        field: "metallic"
        title: qsTr("Metallic")
    }
    MapRow {
        field: "occlusion"
        title: qsTr("Occlusion")
    }
    MapRow {
        field: "emission"
        title: qsTr("Emission")
    }
    MapRow {
        field: "opacity"
        title: qsTr("Opacity")
    }

    // What the picture's clear parts do, and for those cut out, how solid it
    // has to be for the surface to be there.
    RowLayout {
        Layout.fillWidth: true
        visible: (section.texture.image || "") !== "" && !section.texture.builtin || (section.texture.opacity || "") !== ""
        spacing: 6

        Label {
            Layout.preferredWidth: 76
            text: qsTr("Clear parts")
            elide: Text.ElideRight
            font.pixelSize: 12
        }
        ComboBox {
            id: alphaChoice
            objectName: "textureAlpha"
            Layout.fillWidth: true
            Layout.minimumWidth: 60
            implicitHeight: 28
            focusPolicy: Qt.TabFocus
            font.pixelSize: 12
            readonly property bool holdsKeys: true
            model: section.alphas
            textRole: "name"
            valueRole: "value"
            currentIndex: Math.max(0, section.alphas.findIndex(alpha => alpha.value === section.texture.alpha))
            onActivated: index => {
                currentIndex = Qt.binding(() => Math.max(0, section.alphas.findIndex(alpha => alpha.value === section.texture.alpha)))
                backend.setTextureField(backend.selectedIds, "alpha", section.alphas[index].value)
                section.keyHome.forceActiveFocus()
            }
            Keys.onEscapePressed: section.keyHome.forceActiveFocus()
        }
        PropertyField {
            id: cutoffField
            objectName: "textureCutoff"
            visible: section.texture.alpha === "cut"
            Layout.preferredWidth: 48
            keyHome: section.keyHome
            horizontalAlignment: TextInput.AlignRight
            shown: section.format(section.texture.cutoff, translator.language)
            onCommit: (id, text) => {
                const value = section.parse(text)
                if (!isNaN(value))
                    backend.setTextureField(cutoffField.editIds, "cutoff", value)
            }
        }
    }

    // A file that can't be read, said in words as well as in red.
    Label {
        Layout.fillWidth: true
        visible: text !== ""
        text: section.textured ? section.problem(translator.language) : ""
        wrapMode: Text.WordWrap
        font.pixelSize: 11
        color: theme.colors.red
    }
}
