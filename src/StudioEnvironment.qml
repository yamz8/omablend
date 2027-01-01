import QtQuick
import QtQuick3D as Q3D
import QtQuick3D.Helpers as Helpers
import Omablend

// What the material preview and the render share around the objects and
// lights: the environment that lights the scene and that metal reflects
// (the studio image, a sky or a panorama: see environment.h), and the glow
// around what is emissive. The viewport turns both on in the material
// preview only; a render always has them. See Viewport.qml's sceneLights
// for the rule on which lights are used, and EnvironmentSun.qml for the
// sky's sun.
Helpers.ExtendedSceneEnvironment {
    id: environment

    // The environment image and the glow are on.
    property bool preview: true
    // The scene's own lights are on, and the studio's key light isn't (see
    // studiokey.h): the studio image is dimmer, so they set the mood and
    // the image is mostly there for reflections. A sky or a panorama keeps
    // its strength, as the scene's own light.
    property bool sceneLit: false
    // The scene's environment, as Backend.environment has it; the studio
    // when not given.
    property var setting: ({})
    // The background when the environment isn't shown behind the scene: the
    // owner's colour, or clear.
    property bool transparent: false
    // That colour, and how the light is made into a picture: a Backend's
    // pictureView, or nothing for the light as it is. Without one the frame
    // is drawn just as it was before there was a choice.
    property color background: "#404040"
    property var picture: ({plain: true})
    property real exposureOffset: 0
    // Glass bends what is behind it, so it must have the background there to
    // bend; it is then drawn as the colour the view turns into the right one.
    property bool glass: false
    property color glassBackground: background
    // What a room lets in of the light, for a render (see roomlight.h).
    property real roomLight: 1
    readonly property bool backdrop: preview && (setting.visible ?? false)
    // The owner's behind, a BackdropEffect, draws what is behind the scene:
    // an image, which the probe has too softly, or a sky a room dims, as
    // Quick 3D draws what is seen of a probe by the light it gives.
    readonly property bool backdropLaid: backdrop && !transparent && !studioLit && behind !== null
                                         && (kind === "image" || roomLight !== 1)
    readonly property bool developed: preview && (picture.plain === false || exposureOffset !== 0)
    readonly property bool laidUnder: developed && !transparent && !backdrop && !glass
    // Quick 3D reads this colour by a curve that is only near sRGB's own, and
    // too low in the dark: #101010 came out as #0c0c0c. So each channel that it
    // would get wrong is given as the one it takes for the right light.
    clearColor: cleared(developed && glass ? glassBackground : background)
    function cleared(c) {
        const read = x => x * (x * (x * 0.305306011 + 0.682171111) + 0.012522878)
        const level = light => Math.round(255 * (light <= 0.0031308 ? light * 12.92 : 1.055 * Math.pow(light, 1 / 2.4) - 0.055))
        const right = x => {
            if (level(read(x)) === Math.round(255 * x))
                return x
            const light = x <= 0.04045 ? x / 12.92 : Math.pow((x + 0.055) / 1.055, 2.4)
            let low = 0, high = 1
            for (let i = 0; i < 24; ++i) {
                const middle = (low + high) / 2
                if (read(middle) < light)
                    low = middle
                else
                    high = middle
            }
            return high
        }
        return Qt.rgba(right(c.r), right(c.g), right(c.b), c.a)
    }

    readonly property string kind: setting.kind ?? "studio"
    readonly property real strength: setting.strength ?? 1
    readonly property real rotation: setting.rotation ?? 0
    readonly property real sunHeight: setting.sunHeight ?? 35
    // The studio lights the scene: asked for, or standing in for an image
    // that can't be read, so a scene is never left in the dark.
    readonly property bool studioLit: kind === "studio" || probe.source.toString() === ""
    // The sky's sun shines (see EnvironmentSun.qml).
    readonly property bool sunLit: preview && kind === "sky" && !studioLit
    // What is wrong with the image, or nothing.
    readonly property string problem: probe.problem

    property var probe: EnvironmentProbe {
        // The studio is baked already; an image only once there is one.
        kind: environment.preview ? environment.kind : "studio"
        image: environment.setting.image ?? ""
        sunHeight: environment.sunHeight
    }

    // How much of its light the probe gives; with glass it is in the probe itself,
    // as what is seen through glass doesn't heed the setting (see envprobe.h).
    readonly property real dimming: (studioLit ? (sceneLit ? 0.35 : 0.55) : 1) * strength * roomLight
    readonly property bool dimmed: preview && glass && dimmedProbe.source.toString() !== ""
    property var dimmedProbe: DimmedProbe {
        from: environment.preview && environment.glass ? (environment.studioLit ? environment.studio.source : environment.probe.source) : ""
        by: environment.dimming
    }
    property Q3D.Texture dimmedTexture: Q3D.Texture { source: environment.dimmedProbe.source }
    lightProbe: !preview ? null : dimmed ? dimmedTexture : studioLit ? studio : baked
    probeExposure: dimmed ? 1 : dimming
    // Turned about Y as an object turned by rotation is: Qt Quick 3D turns
    // the probe the other way to its nodes, as a probe of coloured sides
    // showed.
    probeOrientation: Qt.vector3d(0, -rotation, 0)
    // Shown behind the scene in place of the colour, but a clear
    // background stays clear.
    backgroundMode: transparent || laidUnder || (backdropLaid && !glass) ? Q3D.SceneEnvironment.Transparent
                  : backdrop ? Q3D.SceneEnvironment.SkyBox
                  : Q3D.SceneEnvironment.Color

    // The glow: an EmissionGlow's effect, which the View3D makes and hands
    // over, as its pass draws the View3D's own scene. Qt's own glow stays
    // off: it works from the finished picture, so it can't tell an
    // emissive object from a brightly lit one (see EmissionGlow.qml).
    property Q3D.Effect glow
    property Q3D.Effect behind: null
    // Adds up the moments of a picture with motion blur (see lensrender.h),
    // while the owner has it on.
    property bool shutterOn: false
    property Q3D.Effect shutter: null
    property Q3D.Effect develop: DevelopEffect {
        picture: environment.picture
        offset: environment.exposureOffset
        background: environment.background
        backed: environment.laidUnder
    }
    effects: (backdropLaid ? [behind] : [])
             .concat(preview && glow ? [glow] : []).concat(shutterOn && shutter ? [shutter] : []).concat(developed ? [develop] : [])

    // The studio, baked once and shipped already prefiltered: Qt Quick 3D
    // would otherwise spend over a second of every render's start making a
    // 512-pixel cube map of it on the GPU. See studioprobe.h for what the
    // image is and tools/bake-studio-probe.py for how it is made.
    property Q3D.Texture studio: Q3D.Texture {
        source: "qrc:/studio.ktx"
    }
    // A sky or an image, prefiltered the same way on the CPU and kept in
    // the user's cache (envprobe.h).
    property Q3D.Texture baked: Q3D.Texture {
        source: probe.source
    }
}
