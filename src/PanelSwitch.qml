import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// A switch in the panel. With no padding a Switch is as high as its text
// alone, which the knob's track is higher than, so one below another ran into
// it; this is as high as what it draws.
Switch {
    Layout.fillWidth: true
    padding: 0
    implicitHeight: Math.max(implicitContentHeight, indicator.height)
}
