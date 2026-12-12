import QtQuick
import QtQuick3D as Q3D
import QtQuick3D.Helpers as Helpers
import Omablend

// What the material preview and the render share around the objects and
// lights: the studio image that lights the scene and that metal reflects,
// and the glow around what is emissive. The viewport turns both on in the
// material preview only; a render always has them. See Viewport.qml's
// sceneLights for the rule on which lights are used.
Helpers.ExtendedSceneEnvironment {
    // The studio image and the glow are on.
    property bool preview: true
    // The scene's own lights are on: the studio image is dimmer, so they set
    // the mood and the image is mostly there for reflections.
    property bool sceneLit: false

    lightProbe: preview ? studio : null
    probeExposure: sceneLit ? 0.35 : 0.55

    // What is brighter than white glows: an emissive object, whose glow
    // adds to the light on it, and not a white wall in plain light or a
    // white background. Bloom is off, as it would make the whole picture
    // glow a little, and the glow keeps to the finer levels, so it hugs the
    // object rather than washing over the scene.
    glowEnabled: preview
    glowQualityHigh: true
    glowUseBicubicUpscale: true
    glowHDRMinimumValue: 1.5
    glowHDRScale: 2
    glowStrength: 1
    glowIntensity: 0.6
    glowBloom: 0
    glowBlendMode: Helpers.ExtendedSceneEnvironment.GlowBlendMode.Additive
    glowLevel: Helpers.ExtendedSceneEnvironment.GlowLevel.One | Helpers.ExtendedSceneEnvironment.GlowLevel.Two
               | Helpers.ExtendedSceneEnvironment.GlowLevel.Three

    // The studio, made in code: see studioprobe.h.
    property Q3D.Texture studio: Q3D.Texture {
        textureData: StudioProbe {}
    }
}
