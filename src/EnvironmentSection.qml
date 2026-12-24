import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import Omablend

// The scene's environment (environment.h), in the stage panel beside the
// render settings: what lights the scene all round and shows in metal, the
// studio, a sky or an image; its sun's height for a sky and its file for an
// image; its strength and turn; and whether it shows behind the scene.
// Each change is a step, undone as any other.
ColumnLayout {
    id: section

    property Item keyHome
    readonly property var environment: backend.environment
    readonly property string kind: environment.kind ?? "studio"
    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)

    spacing: 4

    // Numbers as StagePanel writes and reads them.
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
    function set(field, value) {
        section.keyHome.forceActiveFocus()
        const change = {}
        change[field] = value
        backend.setEnvironment(change)
    }

    component Caption: Label {
        font.pixelSize: 12
        color: section.muted
    }

    Rectangle {
        Layout.fillWidth: true
        Layout.topMargin: 4
        Layout.bottomMargin: 6
        implicitHeight: 1
        color: theme.colors.selection
    }
    Label {
        Layout.bottomMargin: 2
        text: qsTr("Environment")
        font.bold: true
    }

    // Studio, sky or image, side by side, the current one in the accent.
    // An image with none chosen yet asks for one first.
    Rectangle {
        objectName: "environmentKind"
        Layout.fillWidth: true
        implicitHeight: 28
        radius: Math.min(4, theme.radius)
        color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.06)
        border.width: 1
        border.color: theme.colors.selection

        RowLayout {
            anchors.fill: parent
            anchors.margins: 2
            spacing: 2
            Repeater {
                model: [
                    { value: "studio", name: qsTr("Studio") },
                    { value: "sky", name: qsTr("Sky") },
                    { value: "image", name: qsTr("Image") }
                ]
                delegate: Rectangle {
                    id: choice
                    required property var modelData
                    readonly property bool current: section.kind === modelData.value
                    objectName: "environment_" + modelData.value
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.preferredWidth: 1
                    radius: Math.min(3, theme.radius)
                    color: current ? theme.accent : "transparent"
                    Label {
                        anchors.fill: parent
                        anchors.leftMargin: 2
                        anchors.rightMargin: 2
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                        text: choice.modelData.name
                        elide: Text.ElideRight
                        font.pixelSize: 12
                        color: choice.current ? theme.accentForeground : theme.foreground
                    }
                    TapHandler {
                        onTapped: {
                            if (choice.modelData.value === "image" && !section.environment.image)
                                backend.chooseEnvironmentImage()
                            else
                                section.set("kind", choice.modelData.value)
                        }
                    }
                }
            }
        }
    }

    // The studio's key light, off by itself once the scene has light of its
    // own when the switch is on "auto" or the scene doesn't say.
    Switch {
        objectName: "studioKeySwitch"
        Layout.fillWidth: true
        visible: section.kind === "studio"
        padding: 0
        text: qsTr("Studio light")
        checked: backend.studioKey
        onToggled: section.set("key", checked ? "on" : "off")
    }

    // An image's file, and the button that picks another.
    RowLayout {
        Layout.fillWidth: true
        Layout.topMargin: 4
        visible: section.kind === "image"
        spacing: 6
        Label {
            objectName: "environmentImageName"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            elide: Text.ElideMiddle
            font.pixelSize: 12
            text: section.environment.imageName || qsTr("No image chosen")
        }
        Button {
            objectName: "environmentImageButton"
            flat: true
            Material.roundedScale: theme.radius
            text: qsTr("Choose…")
            onClicked: {
                section.keyHome.forceActiveFocus()
                backend.chooseEnvironmentImage()
            }
        }
    }
    // An image that can't be read: the studio stands in, and this says so.
    Label {
        objectName: "environmentProblem"
        Layout.fillWidth: true
        visible: section.kind === "image" && imageCheck.problem !== ""
        wrapMode: Text.Wrap
        font.pixelSize: 12
        color: theme.colors.red
        text: imageCheck.problem === "missing"
              ? qsTr("%1 can't be found, so the studio lights the scene instead.").arg(section.environment.imageName)
              : qsTr("%1 can't be read, so the studio lights the scene instead.").arg(section.environment.imageName)
        // Only for what is wrong; the bake it makes is kept for the views.
        EnvironmentProbe {
            id: imageCheck
            kind: section.kind === "image" ? "image" : "studio"
            image: section.environment.image ?? ""
        }
    }

    // A sky's sun: how high it stands.
    Caption {
        Layout.topMargin: 4
        visible: section.kind === "sky"
        text: qsTr("Sun height (degrees)")
    }
    PropertyField {
        objectName: "sunHeightField"
        Layout.fillWidth: true
        visible: section.kind === "sky"
        keyHome: section.keyHome
        shown: section.format(section.environment.sunHeight, 1, translator.language)
        onCommit: (id, text) => {
            const number = section.parse(text)
            if (!isNaN(number))
                backend.setEnvironment({ sunHeight: number })
        }
    }

    RowLayout {
        Layout.fillWidth: true
        Layout.topMargin: 4
        spacing: 8
        ColumnLayout {
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            spacing: 4
            Caption { text: qsTr("Strength") }
            PropertyField {
                objectName: "environmentStrengthField"
                Layout.fillWidth: true
                keyHome: section.keyHome
                shown: section.format(section.environment.strength, 2, translator.language)
                onCommit: (id, text) => {
                    const number = section.parse(text)
                    if (!isNaN(number))
                        backend.setEnvironment({ strength: number })
                }
            }
        }
        ColumnLayout {
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            spacing: 4
            Caption { text: qsTr("Turn (degrees)") }
            PropertyField {
                objectName: "environmentRotationField"
                Layout.fillWidth: true
                keyHome: section.keyHome
                shown: section.format(section.environment.rotation, 1, translator.language)
                onCommit: (id, text) => {
                    const number = section.parse(text)
                    if (!isNaN(number))
                        backend.setEnvironment({ rotation: number })
                }
            }
        }
    }
    Switch {
        objectName: "environmentVisibleSwitch"
        Layout.fillWidth: true
        Layout.topMargin: 6
        padding: 0
        text: qsTr("Show behind the scene")
        checked: section.environment.visible === true
        onToggled: section.set("visible", checked)
    }
    Caption {
        Layout.fillWidth: true
        Layout.topMargin: 6
        wrapMode: Text.Wrap
        text: qsTr("Seen in the material preview (Z) and in renders.")
    }
}
