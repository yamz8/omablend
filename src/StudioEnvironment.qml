import QtQuick
import QtQuick3D as Q3D
import QtQuick3D.Helpers as Helpers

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

    // The glow: an EmissionGlow's effect, which the View3D makes and hands
    // over, as its pass draws the View3D's own scene. Qt's own glow stays
    // off: it works from the finished picture, so it can't tell an
    // emissive object from a brightly lit one (see EmissionGlow.qml).
    property Q3D.Effect glow
    effects: preview && glow ? [glow] : []

    // The studio, baked once and shipped already prefiltered: Qt Quick 3D
    // would otherwise spend over a second of every render's start making a
    // 512-pixel cube map of it on the GPU. See studioprobe.h for what the
    // image is and tools/bake-studio-probe.py for how it is made.
    property Q3D.Texture studio: Q3D.Texture {
        source: "qrc:/studio.ktx"
    }
}
