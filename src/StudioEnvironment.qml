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

    // What is well past white glows: an emissive object, whose glow adds
    // to the light on it, and not a white wall in plain light or a white
    // background. Bloom is off, as it would make the whole picture glow a
    // little, and the glow keeps to the finer levels, so it hugs the object
    // rather than washing over the scene.
    //
    // The glow is fed the scene before it is clipped to white, and an
    // object's brightest channel there is all it goes by: it can't tell an
    // emissive object from a lit one. Lit things reach about 1.2 in plain
    // sun, a grey floor 1.6 units under a lamp of strength 10 about 1.9,
    // and a wooden tabletop under one of strength 4 about 1.4 and of 6
    // about 1.9, while an object glowing at 2.5 in a strong colour reaches
    // 2 to 3, and the showcase's glow stick (2 in blue) 2.6 to 3.2. So the
    // glow starts at 1.9 and is whole by 2.5, a short ramp: a faint glow is
    // lifted a lot by the sRGB it is drawn in, so a lit surface a little
    // way into a long ramp still came out hazy. What is lit brighter than
    // that, as the tabletop under a lamp of 10 or a white object under one
    // of 4, is as bright as a glowing object and still glows, and a pale
    // colour glowing at about 1 no longer does.
    //
    // The glow is clipped to white and drawn in sRGB by itself, and was
    // added on top of the picture, so where both were bright the sum went
    // white: the core of a strongly glowing red ball, its halo, and the
    // floor around the showcase's glow stick. Screen blends it in instead,
    // which over a dark background shows most of the glow but over what is
    // already bright only lifts it part of the way to white, so a halo
    // keeps its colour. The object itself still pales as its glow grows,
    // as its other channels pass white too. The intensity keeps a glow at
    // 2 plainly visible; a lower one keeps the cores of strong glows more
    // coloured, but leaves the glow stick and the like with hardly a glow.
    glowEnabled: preview
    glowQualityHigh: true
    glowUseBicubicUpscale: true
    glowHDRMinimumValue: 1.9
    glowHDRScale: 0.6
    glowStrength: 1
    glowIntensity: 0.6
    glowBloom: 0
    glowBlendMode: Helpers.ExtendedSceneEnvironment.GlowBlendMode.Screen
    glowLevel: Helpers.ExtendedSceneEnvironment.GlowLevel.One | Helpers.ExtendedSceneEnvironment.GlowLevel.Two
               | Helpers.ExtendedSceneEnvironment.GlowLevel.Three

    // The studio, made in code: see studioprobe.h.
    property Q3D.Texture studio: Q3D.Texture {
        textureData: StudioProbe {}
    }
}
