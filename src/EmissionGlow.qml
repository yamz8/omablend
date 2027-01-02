import QtQuick
import QtQuick3D as Q3D
import QtQuick3D.Helpers as Helpers

// The glow around what is emissive, and only that: a lit surface never
// glows, however bright its light makes it, and an emissive one glows in
// its own colour in proportion to its emission, gently at 1 and strongly by
// 5.
//
// Qt's own glow (ExtendedSceneEnvironment's) works from the finished
// picture, where a white cube under a strong lamp is as bright as a red
// ball glowing at 2.5, so no threshold could tell them apart. Here a pass
// of its own draws the scene once more with every opaque object giving
// only its emission (black where it has none, so it still hides what is
// behind it), and the effect blurs that at a half, a quarter and an eighth
// of the size and lays the three over the picture. Where nothing glows the
// picture is left exactly as it was.
//
// Put it in the View3D and give its effect to StudioEnvironment's glow.
Q3D.Node {
    id: glow

    readonly property alias effect: glowEffect
    // How much of the emission comes back as glow, and how it is shared
    // between the close, the middle and the wide halo.
    property real intensity: 1.2
    property real nearWeight: 0.4
    property real midWeight: 0.5
    property real farWeight: 0.5
    // How many times as finely as the finished picture this is drawn, for a
    // part of it: the halo is as wide there as it is in the whole.
    property real times: 1
    // Something in the scene has holes that what is behind it is seen through.
    property bool holes: false

    // The blurred emission at one size, in half floats.
    component GlowBuffer: Q3D.Buffer {
        format: Q3D.Buffer.RGBA16F
        textureFilterOperation: Q3D.Buffer.Linear
        textureCoordOperation: Q3D.Buffer.ClampToEdge
    }

    Q3D.RenderPass {
        id: emissionPass
        clearColor: "black"
        materialMode: Q3D.RenderPass.AugmentMaterial
        augmentShader: "qrc:/emission.augment"
        commands: [
            Q3D.ColorAttachment { name: "EMISSION"; target: emissionTexture },
            Q3D.DepthStencilAttachment {},
            // The scene's own objects, which are on the layer everything is on
            // unless it says otherwise. Quick 3D (6.12) takes the colour of an
            // unlit custom material, as the grid's, for light it gives off.
            Q3D.RenderablesFilter { renderableTypes: Q3D.RenderablesFilter.Opaque; layerMask: Q3D.ContentLayer.Layer0 }
        ]
    }
    // Half floats, so an emission past 1 stays as strong as it is.
    Q3D.RenderPassTexture { id: emissionTexture; format: Q3D.RenderPassTexture.RGBA16F }

    Helpers.RenderOutputProvider {
        id: emissionOutput
        textureSource: Helpers.RenderOutputProvider.UserPassTexture
        renderPass: emissionPass
    }

    Q3D.Effect {
        id: glowEffect

        property Q3D.TextureInput emission: Q3D.TextureInput {
            texture: Q3D.Texture { textureProvider: emissionOutput }
        }
        // Where the composite reads the blurred sizes; BufferInput fills them.
        readonly property Q3D.TextureInput glowNear: Q3D.TextureInput { texture: Q3D.Texture {} }
        readonly property Q3D.TextureInput glowMid: Q3D.TextureInput { texture: Q3D.Texture {} }
        readonly property Q3D.TextureInput glowFar: Q3D.TextureInput { texture: Q3D.Texture {} }
        property vector2d blurDirection: Qt.vector2d(1, 0)
        property real intensity: glow.intensity
        property real nearWeight: glow.nearWeight
        property real midWeight: glow.midWeight
        property real farWeight: glow.farWeight
        property real times: glow.times
        property real holes: glow.holes ? 1 : 0

        GlowBuffer { id: half; name: "half"; sizeMultiplier: 0.5 / glow.times }
        GlowBuffer { id: nearAcross; name: "nearAcross"; sizeMultiplier: 0.5 / glow.times }
        GlowBuffer { id: near; name: "near"; sizeMultiplier: 0.5 / glow.times }
        GlowBuffer { id: midAcross; name: "midAcross"; sizeMultiplier: 0.25 / glow.times }
        GlowBuffer { id: mid; name: "mid"; sizeMultiplier: 0.25 / glow.times }
        GlowBuffer { id: farAcross; name: "farAcross"; sizeMultiplier: 0.125 / glow.times }
        GlowBuffer { id: far; name: "far"; sizeMultiplier: 0.125 / glow.times }

        // Which of its steps the program does: 0 makes the picture smaller, 1
        // blurs it and 2 lays it over. They are one program for a reason, see
        // glow.frag.
        property real part: 0
        Q3D.Shader { id: glowShader; stage: Q3D.Shader.Fragment; shader: "qrc:/glow.frag" }

        // Each size is blurred across, then down, and the next is made from
        // the one before, so the wide halo costs little.
        passes: [
            Q3D.Pass { shaders: [glowShader]; output: half; commands: Q3D.SetUniformValue { target: "part"; value: 0 } },
            Q3D.Pass {
                shaders: [glowShader]
                output: nearAcross
                commands: [Q3D.BufferInput { buffer: half }, Q3D.SetUniformValue { target: "part"; value: 1 }, Q3D.SetUniformValue { target: "blurDirection"; value: Qt.vector2d(1, 0) }]
            },
            Q3D.Pass {
                shaders: [glowShader]
                output: near
                commands: [Q3D.BufferInput { buffer: nearAcross }, Q3D.SetUniformValue { target: "part"; value: 1 }, Q3D.SetUniformValue { target: "blurDirection"; value: Qt.vector2d(0, 1) }]
            },
            Q3D.Pass {
                shaders: [glowShader]
                output: midAcross
                commands: [Q3D.BufferInput { buffer: near }, Q3D.SetUniformValue { target: "part"; value: 1 }, Q3D.SetUniformValue { target: "blurDirection"; value: Qt.vector2d(1, 0) }]
            },
            Q3D.Pass {
                shaders: [glowShader]
                output: mid
                commands: [Q3D.BufferInput { buffer: midAcross }, Q3D.SetUniformValue { target: "part"; value: 1 }, Q3D.SetUniformValue { target: "blurDirection"; value: Qt.vector2d(0, 1) }]
            },
            Q3D.Pass {
                shaders: [glowShader]
                output: farAcross
                commands: [Q3D.BufferInput { buffer: mid }, Q3D.SetUniformValue { target: "part"; value: 1 }, Q3D.SetUniformValue { target: "blurDirection"; value: Qt.vector2d(1, 0) }]
            },
            Q3D.Pass {
                shaders: [glowShader]
                output: far
                commands: [Q3D.BufferInput { buffer: farAcross }, Q3D.SetUniformValue { target: "part"; value: 1 }, Q3D.SetUniformValue { target: "blurDirection"; value: Qt.vector2d(0, 1) }]
            },
            Q3D.Pass {
                shaders: [glowShader]
                commands: [Q3D.SetUniformValue { target: "part"; value: 2 },
                           Q3D.BufferInput { buffer: near; sampler: "glowNear" },
                           Q3D.BufferInput { buffer: mid; sampler: "glowMid" },
                           Q3D.BufferInput { buffer: far; sampler: "glowFar" }]
            }
        ]
    }
}
