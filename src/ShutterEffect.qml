import QtQuick
import QtQuick3D as Q3D

// Motion blur: adds up the light of the moments the shutter is open for, each
// of them a frame of the view (see lensrender.h, which has them drawn). It
// comes after the glow and before the picture is made of the light, so what is
// bright is smeared as brightly as it shines, and a pixel nothing goes through
// comes out as it does without this.
//
// The sum is kept from one frame to the next in 32 bits a channel. A frame that
// isn't a moment, as a window draws one now and then, has a share of 0 and adds
// nothing. Once here it stays, and what isn't blurred goes through it whole, as
// the first and only moment there is.
Q3D.Effect {
    id: shutter

    // How much of the picture this frame is, and whether it is the first of it.
    property real share: 1
    property bool first: true

    readonly property Q3D.TextureInput held: Q3D.TextureInput { texture: Q3D.Texture {} }
    readonly property Q3D.TextureInput now: Q3D.TextureInput { texture: Q3D.Texture {} }

    Q3D.Buffer {
        id: heldBuffer
        name: "shutterHeld"
        format: Q3D.Buffer.RGBA32F
        textureFilterOperation: Q3D.Buffer.Nearest
        textureCoordOperation: Q3D.Buffer.ClampToEdge
        bufferFlags: Q3D.Buffer.SceneLifetime
    }
    Q3D.Buffer {
        id: nowBuffer
        name: "shutterNow"
        format: Q3D.Buffer.RGBA32F
        textureFilterOperation: Q3D.Buffer.Nearest
        textureCoordOperation: Q3D.Buffer.ClampToEdge
    }

    // Whether the program hands on the sum or adds to it. It is one for both for
    // a reason, see glow.frag.
    property bool keeps: false
    Q3D.Shader { id: shutterShader; stage: Q3D.Shader.Fragment; shader: "qrc:/shutter.frag" }

    passes: [
        Q3D.Pass {
            shaders: [shutterShader]
            output: nowBuffer
            commands: [Q3D.SetUniformValue { target: "keeps"; value: false }, Q3D.BufferInput { buffer: heldBuffer; sampler: "held" }]
        },
        Q3D.Pass {
            shaders: [shutterShader]
            output: heldBuffer
            commands: [Q3D.SetUniformValue { target: "keeps"; value: true }, Q3D.BufferInput { buffer: nowBuffer; sampler: "now" }]
        },
        Q3D.Pass {
            shaders: [shutterShader]
            commands: [Q3D.SetUniformValue { target: "keeps"; value: true }, Q3D.BufferInput { buffer: nowBuffer; sampler: "now" }]
        }
    ]
}
