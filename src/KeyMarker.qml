import QtQuick
import QtQuick.Controls

// A key's diamond beside a value in the properties panel, for one channel
// of the active object (backend.channelKeys): hollow with no track, an
// accent outline when the channel is animated but has no key at this frame,
// filled with the accent when it has one here. A click keys the channel here
// on every selected object, or takes the key away when there is one. It is
// shown only for a channel the object can have, and never takes the
// keyboard, which goes back to keyHome first so a field being typed in
// commits before the key is taken.
AbstractButton {
    id: marker

    // "position", "rotation", "scale", "color", "metallic", "roughness",
    // "emission", "strength", "fov", "height", "focus", "blur", "visible" or "active", or "number.width", "shape.smile" and the like.
    property string channel
    property Item keyHome

    readonly property bool fits: backend.channelKeys[channel] !== undefined
    readonly property string keyState: backend.channelKeys[channel] || ""
    readonly property bool keyed: keyState === "keyed"
    readonly property bool animated: keyState !== ""

    objectName: "keyMarker_" + channel
    visible: fits
    // Edit mode holds the frame still, as the timeline does.
    enabled: !backend.editing
    opacity: enabled ? 1 : 0.45
    focusPolicy: Qt.NoFocus
    implicitWidth: 18
    implicitHeight: 18
    padding: 0
    hoverEnabled: true

    readonly property string tip: keyed ? qsTr("Remove the key at frame %1").arg(backend.currentFrame)
                                        : qsTr("Set a key at frame %1").arg(backend.currentFrame)
    Accessible.name: tip
    ToolTip.text: tip
    ToolTip.visible: hovered
    ToolTip.delay: 600

    contentItem: Item {
        Rectangle {
            anchors.centerIn: parent
            width: 9
            height: 9
            rotation: 45
            antialiasing: true
            color: marker.keyed ? theme.accent
                 : marker.animated ? Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.25)
                 : marker.hovered ? Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.12)
                 : "transparent"
            border.width: marker.animated && !marker.keyed ? 1.5 : 1
            border.color: marker.animated ? theme.accent
                        : Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, marker.hovered ? 0.8 : 0.45)
        }
    }
    background: null

    onClicked: {
        if (keyHome)
            keyHome.forceActiveFocus()
        if (keyed)
            backend.removeKey(channel)
        else
            backend.insertKey(channel)
    }
}
