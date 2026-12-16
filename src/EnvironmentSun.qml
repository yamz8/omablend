import QtQuick
import QtQuick3D as Q3D
import Omablend

// The sky environment's sun: a directional light from where its disc is in
// the sky, warm and dim when low, with a shadow, as a sky with no shadow
// looks wrong. It is the environment's own, so it shines whatever the
// scene's lights are, and they add to it (a scene's own sun is a second
// sun). The viewport's material preview and the render both use it.
Q3D.DirectionalLight {
    // The StudioEnvironment it belongs to.
    required property var environment
    // A render casts its shadows; the viewport doesn't need to.
    property bool shadows: true

    visible: environment.sunLit
    // At the studio key light's bearing at rotation 0 (SkyModel in
    // envprobe.h), turned with the sky.
    eulerRotation: Qt.vector3d(-environment.sunHeight, 20 + environment.rotation, 0)
    color: probe.sunColor
    brightness: probe.sunBrightness * environment.strength
    ambientColor: Qt.rgba(0, 0, 0, 1)
    castsShadow: shadows
    // Tuned to a scene a few units across, as StudioLight's are, but with
    // more bias: the lower the sun, the more a floor shadows itself, which
    // shows as speckle. This clears it down to a few degrees, and shadows
    // still start at what casts them.
    shadowMapQuality: Q3D.Light.ShadowMapQualityVeryHigh
    shadowFactor: 75
    shadowBias: 0.12
    shadowMapFar: 60
    pcfFactor: 0.03
    softShadowQuality: Q3D.Light.PCF16

    // Only for its colour and brightness, which need no bake.
    property var probe: EnvironmentProbe {
        sunHeight: environment.sunHeight
    }
}
