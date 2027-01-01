import QtQuick
import QtQuick3D as Q3D

// The glass behind other glass in a render. Quick 3D has glass bend a picture
// of the solid things alone, so other glass wasn't seen through it. Here what
// is farthest back (see glassorder.h) is drawn first, in a picture of its own;
// then what is before that, with the first picture standing in where that glass
// is; and so on to the front, which the render draws itself. A stand-in is solid,
// so it is bent along with the rest. Where no glass is behind other there is
// none of this, and the render is what it was.
Item {
    id: behind

    // The RenderScene, its environment, and how many pictures there are.
    property var view
    property var environment
    property int deepest: 0
    readonly property bool on: deepest > 0
    // Where the eye is, and a step ahead of it, as Quick 3D has them.
    property vector3d eye
    property vector3d ahead

    // Each picture, the render's being 0, has a layer that only it shows.
    function own(level) { return 1 << (10 + level) }
    function before(level) { let sum = 0; for (let k = 0; k < level; ++k) sum |= own(k); return sum }
    function after(level) { let sum = 0; for (let k = level + 1; k <= deepest; ++k) sum |= own(k); return sum }
    function picture(level) { return pictures.count >= level ? pictures.itemAt(level - 1) : null }

    // Beside the render, whose picture ends at its edges.
    x: 2 * width
    Repeater {
        id: pictures
        model: behind.deepest
        delegate: Q3D.View3D {
            id: picture
            required property int index
            width: behind.width
            height: behind.height
            importScene: behind.view.scene
            camera: eye.chosen
            // Written as sRGB, in half floats so that what is brighter than white
            // stays so, and made light again by the stand-in. With a tonemapMode
            // of none it would be light at once, but Quick 3D (6.12) then doesn't
            // heed probeExposure.
            environment: Q3D.SceneEnvironment {
                tonemapMode: Q3D.SceneEnvironment.TonemapModeLinear
                lightProbe: behind.environment.lightProbe
                probeExposure: behind.environment.probeExposure
                probeOrientation: behind.environment.probeOrientation
                backgroundMode: behind.environment.backgroundMode
                clearColor: behind.environment.clearColor
                antialiasingMode: behind.environment.antialiasingMode
                antialiasingQuality: behind.environment.antialiasingQuality
                aoStrength: behind.environment.aoStrength
                aoDistance: behind.environment.aoDistance
                aoSoftness: behind.environment.aoSoftness
                aoSampleRate: behind.environment.aoSampleRate
                aoDither: behind.environment.aoDither
            }
            RenderEye {
                id: eye
                parent: behind.view.scene
                view: behind.view
                sees: Q3D.ContentLayer.Layer0 | behind.own(picture.index + 1)
            }
            layer.enabled: true
            layer.format: ShaderEffectSource.RGBA16F
        }
    }
}
