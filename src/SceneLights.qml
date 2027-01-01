import QtQuick
import QtQuick3D as Q3D
import Omablend

// The scene's own lights as Qt Quick 3D lights: a sun is a directional
// light, a point light a point light, a spot a spot light, each with its
// colour, strength and shadows. Hidden lights don't shine. The viewport and
// the render both use it, so what the viewport shows is what renders.
//
// Lights are only made for the objects that are lights, so the scene's
// meshes cost nothing here. Qt Quick 3D lights at most 15 lights at once.
Q3D.Node {
    id: lights

    // The Backend, whose rows are the objects.
    property var scene
    // Shadows are a light's own choice; the viewport may turn them all off.
    property bool shadows: true
    // A render draws them finer than the viewport needs to.
    property bool fine: false
    // How dark a shadow is, from as always to wholly (see RenderScene.qml).
    property real shutIn: 0
    // A little light from everywhere, so a face no light reaches is dark
    // rather than black, as the world in a render is.
    property color ambient: Qt.rgba(0.05 * (1 - shutIn), 0.05 * (1 - shutIn), 0.055 * (1 - shutIn), 1)
    // How the shadows suit the scene's size (see shadowfit.h). The view
    // these are in must be drawn at its scale.
    readonly property var fit: scene ? scene.shadowFit : ({scale: 1, sun: 1, lamps: {}})
    readonly property real unit: fit.scale
    // How much farther off than the camera the eye is (see ParallelCamera.qml).
    property real eyeBack: 0
    // Qt Quick 3D takes no more than 1000 for this and divides it by 10000,
    // so a light falls off as 1 / (1 + d² / 10) with the distance d in scene
    // units (see lightlevel.h).
    readonly property real fade: 1000 / (unit * unit)

    Q3D.DirectionalLight {
        brightness: 0
        ambientColor: lights.ambient
    }

    Q3D.Repeater3D {
        model: StagedObjects { scene: lights.scene ?? null }
        delegate: Q3D.Node {
            id: light
            required property int itemId
            required property string itemKind
            required property vector3d itemPosition
            required property vector3d itemRotation
            required property color itemColor
            required property bool itemVisible
            required property real itemStrength
            required property real itemSpotAngle
            required property bool itemCastsShadow
            required property real itemPanelWidth
            required property real itemPanelHeight
            required property bool itemPanelDisc

            readonly property bool shadowed: lights.shadows && itemCastsShadow
            readonly property int quality: lights.fine ? Q3D.Light.ShadowMapQualityVeryHigh : Q3D.Light.ShadowMapQualityHigh

            // The lengths of this light's shadows, in Qt Quick 3D's units.
            readonly property real reach: 60 * lights.unit
            readonly property real edge: 0.03 * lights.unit * (itemKind === "sun" ? lights.fit.sun : lights.fit.lamps[itemId] ?? 1)
            // How far a lamp's shadow is blurred, and how far behind another a
            // surface must be to be in it. A floor the light grazes falls away
            // within the blur, so where it falls faster than the margin allows,
            // it shadows itself: with the two alike that was past 45 degrees,
            // and a bulb drew a bright disc on the floor. This holds to 68.
            readonly property real softness: 0.6 * edge
            readonly property real margin: 1.5 * edge

            position: itemPosition
            eulerRotation: itemRotation

            Q3D.Loader3D {
                active: light.itemVisible && (light.itemKind === "sun" || light.itemKind === "point" || light.itemKind === "spot"
                                               || light.itemKind === "area")
                sourceComponent: light.itemKind === "sun" ? sun : light.itemKind === "spot" ? spot
                               : light.itemKind === "area" ? panel : point
            }

            // Shadows are tuned to a scene a few units across: Qt Quick
            // 3D's defaults assume centimetres, and its default bias alone
            // is larger than a whole object here, which hides every shadow.
            Component {
                id: sun
                Q3D.DirectionalLight {
                    readonly property real margin: lights.fit.sunMargin ?? 1
                    color: light.itemColor
                    brightness: light.itemStrength
                    castsShadow: light.shadowed
                    shadowMapQuality: light.quality
                    shadowFactor: 75 + 25 * lights.shutIn
                    shadowBias: light.edge * (lights.fine ? margin : 2 * margin - 1)
                    shadowMapFar: light.reach + lights.eyeBack
                    // Blurred by less than that margin, as a lamp's is: with
                    // the two alike, what turned more than 45 degrees from
                    // the sun lay partly in its own shadow, in bands where it
                    // was ribbed or bent. It is nearer a sun's own edge too.
                    // The viewport's picture is too coarse for so little.
                    pcfFactor: light.edge * (lights.fine ? 0.4 : 1)
                    softShadowQuality: Q3D.Light.PCF16
                    // What is near the camera has pictures of its own, finer
                    // than the one for all there is.
                    csmNumSplits: lights.fine ? 2 : 0
                }
            }
            Component {
                id: point
                Q3D.PointLight {
                    color: light.itemColor
                    brightness: light.itemStrength
                    constantFade: 1
                    linearFade: 0
                    quadraticFade: lights.fade
                    castsShadow: light.shadowed
                    shadowMapQuality: light.quality
                    shadowFactor: 75 + 25 * lights.shutIn
                    shadowBias: light.margin
                    shadowMapFar: light.reach
                    pcfFactor: light.softness
                    softShadowQuality: Q3D.Light.PCF16
                }
            }
            // A spot's cone is its angle edge to edge, as the gizmo draws
            // it, with a soft rim inside the last quarter.
            Component {
                id: spot
                Q3D.SpotLight {
                    color: light.itemColor
                    brightness: light.itemStrength
                    constantFade: 1
                    linearFade: 0
                    quadraticFade: lights.fade
                    coneAngle: light.itemSpotAngle
                    innerConeAngle: light.itemSpotAngle * 0.75
                    castsShadow: light.shadowed
                    shadowMapQuality: light.quality
                    shadowFactor: 75 + 25 * lights.shutIn
                    // Qt Quick 3D draws a spot's shadow map from one of its
                    // units ahead of the light but compares it with distances
                    // from the light itself, so that unit is added.
                    shadowBias: 1 + light.margin
                    shadowMapFar: light.reach
                    pcfFactor: light.softness
                    softShadowQuality: Q3D.Light.PCF16
                }
            }
            // An area light, as near as a light from a point can come to it
            // (see lightpanel.h): from its middle, over the half it faces and
            // weaker to the sides as a flat surface is; with the light its
            // size gives up close, which is that of a disc as large,
            // 5 x strength / (r² + d²); and with a softer shadow the larger
            // it is, though the same softness near what casts it as far
            // away. A traced render has it as it is.
            Component {
                id: panel
                Q3D.SpotLight {
                    readonly property real radius2: light.itemPanelWidth * light.itemPanelHeight
                                                    * (light.itemPanelDisc ? 0.25 : 1 / Math.PI)
                    color: light.itemColor
                    brightness: light.itemStrength * 0.5
                    constantFade: radius2 / 10
                    linearFade: 0
                    quadraticFade: lights.fade
                    // Not the whole half: its shadow map is a picture so wide.
                    coneAngle: 160
                    innerConeAngle: 50
                    castsShadow: light.shadowed
                    shadowMapQuality: light.quality
                    shadowFactor: 75 + 25 * lights.shutIn
                    shadowBias: 1 + 1.5 * pcfFactor
                    shadowMapFar: light.reach
                    pcfFactor: light.edge + 0.08 * Math.sqrt(radius2) * lights.unit
                    softShadowQuality: Q3D.Light.PCF64
                }
            }
        }
    }
}
