import QtQuick
import QtQuick3D as Q3D

// The built-in studio's key light, from above and in front of the first
// view. In the solid and wireframe views it comes with ambient light, so no
// face is ever black on light themes or dark. In the material preview, and
// so in a render, it is a little brighter with no ambient light of its own,
// as the studio image lights every side already. The viewport and the
// render both use it, so the two match.
Q3D.DirectionalLight {
    // How the shadows suit the scene's size, a Backend's shadowFit (see
    // shadowfit.h).
    property var fit: ({scale: 1, sun: 1})
    readonly property real unit: fit.scale
    // How dark a shadow is, from as always to wholly (see RenderScene.qml).
    property real shutIn: 0
    // How much farther off than the camera the eye is (see ParallelCamera.qml).
    property real eyeBack: 0
    readonly property real edge: fit.scale * fit.sun
    // The material preview's (and the render's) version of it.
    property bool preview: false
    // A render casts its shadows; the viewport doesn't need to.
    property bool shadows: false
    // The studio environment's strength and turn about Y (environment.h),
    // in the material preview and the render; 1 and 0 as it always was.
    property real strength: 1
    property real turn: 0

    eulerRotation: Qt.vector3d(-50, 20 + (preview ? turn : 0), 0)
    brightness: preview ? 0.9 * strength : 0.85
    ambientColor: preview ? Qt.rgba(0, 0, 0, 1) : Qt.rgba(0.3, 0.3, 0.32, 1)
    castsShadow: shadows
    // Tuned to a scene a few units across, as SceneLights' are.
    shadowMapQuality: Q3D.Light.ShadowMapQualityVeryHigh
    shadowFactor: 60 + 40 * shutIn
    shadowBias: 0.03 * edge
    shadowMapFar: 60 * unit + eyeBack
    // Less than the bias, as a sun's in SceneLights is, and why.
    pcfFactor: 0.012 * edge
    softShadowQuality: Q3D.Light.PCF16
}
