import QtQuick
import QtQuick3D as Q3D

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
    // A little light from everywhere, so a face no light reaches is dark
    // rather than black, as the world in a render is.
    property color ambient: Qt.rgba(0.05, 0.05, 0.055, 1)

    Q3D.DirectionalLight {
        brightness: 0
        ambientColor: lights.ambient
    }

    Q3D.Repeater3D {
        model: lights.scene
        delegate: Q3D.Node {
            id: light
            required property string itemKind
            required property vector3d itemPosition
            required property vector3d itemRotation
            required property color itemColor
            required property bool itemVisible
            required property real itemStrength
            required property real itemSpotAngle
            required property bool itemCastsShadow

            readonly property bool shadowed: lights.shadows && itemCastsShadow
            readonly property int quality: lights.fine ? Q3D.Light.ShadowMapQualityVeryHigh : Q3D.Light.ShadowMapQualityHigh

            position: itemPosition
            eulerRotation: itemRotation

            Q3D.Loader3D {
                active: light.itemVisible && (light.itemKind === "sun" || light.itemKind === "point" || light.itemKind === "spot")
                sourceComponent: light.itemKind === "sun" ? sun : light.itemKind === "spot" ? spot : point
            }

            // Shadows are tuned to a scene a few units across: Qt Quick
            // 3D's defaults assume centimetres, and its default bias alone
            // is larger than a whole object here, which hides every shadow.
            Component {
                id: sun
                Q3D.DirectionalLight {
                    color: light.itemColor
                    brightness: light.itemStrength
                    castsShadow: light.shadowed
                    shadowMapQuality: light.quality
                    shadowFactor: 75
                    shadowBias: 0.03
                    shadowMapFar: 60
                    pcfFactor: 0.03
                    softShadowQuality: Q3D.Light.PCF16
                }
            }
            // Qt Quick 3D scales the quadratic fade by 1/10000, so this is
            // a fall off of 1 / (1 + d²) with the distance d in scene units.
            Component {
                id: point
                Q3D.PointLight {
                    color: light.itemColor
                    brightness: light.itemStrength
                    constantFade: 1
                    linearFade: 0
                    quadraticFade: 10000
                    castsShadow: light.shadowed
                    shadowMapQuality: light.quality
                    shadowFactor: 75
                    shadowBias: 0.03
                    shadowMapFar: 60
                    pcfFactor: 0.03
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
                    quadraticFade: 10000
                    coneAngle: light.itemSpotAngle
                    innerConeAngle: light.itemSpotAngle * 0.75
                    castsShadow: light.shadowed
                    shadowMapQuality: light.quality
                    shadowFactor: 75
                    // A spot's shadow map measures depth on another scale than a
                    // sun's or a point light's: at their 0.03 the whole cone
                    // shadows itself and nothing casts. 1.5 holds from a spot
                    // right over an object to one ten units off.
                    shadowBias: 1.5
                    shadowMapFar: 60
                    pcfFactor: 0.03
                    softShadowQuality: Q3D.Light.PCF16
                }
            }
        }
    }
}
