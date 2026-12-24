import QtQuick
import QtQuick3D as Q3D

// Makes the picture of the frame's light: exposure, white balance and the
// filmic curve, as Backend.pictureView has them (see pictureview.h). The last
// of a StudioEnvironment's effects, after the glow, as film has it.
Q3D.Effect {
    id: develop

    property var picture: ({})
    // Stops on top of the picture's own: a render measures a frame darker, to
    // see what is too bright in it.
    property real offset: 0
    // What is drawn where there is nothing, and whether anything is.
    property color background: "#404040"
    property bool backed: false

    readonly property real gain: Math.pow(2, offset)
    function linear(c) { return c <= 0.04045 ? c / 12.92 : Math.pow((c + 0.055) / 1.055, 2.4) }

    property vector3d balanceRed: (picture.red ?? Qt.vector3d(1, 0, 0)).times(gain)
    property vector3d balanceGreen: (picture.green ?? Qt.vector3d(0, 1, 0)).times(gain)
    property vector3d balanceBlue: (picture.blue ?? Qt.vector3d(0, 0, 1)).times(gain)
    property real filmic: picture.filmic === true ? 1 : 0
    property vector4d backing: Qt.vector4d(linear(background.r), linear(background.g), linear(background.b), backed ? 1 : 0)

    passes: Q3D.Pass {
        shaders: [Q3D.Shader { stage: Q3D.Shader.Fragment; shader: "qrc:/develop.frag" }]
    }
}
