import QtQuick
import QtQuick3D as Q3D
import Omablend

// Draws what is behind the scene in a render as fine as it is: see
// backdrop.frag. It comes before the glow, so a halo lies over it.
Q3D.Effect {
    id: backdrop

    // The panorama as PanoramaTexture takes it, and how strong it is.
    property string source: ""
    property real strength: 1
    // Its turn about Y in degrees, as the environment's.
    property real turn: 0
    // The frame has a background of its own already.
    property real covered: 0

    // The camera: its turn, its angle up and down, the picture's shape, and
    // for a frame through a point on its lens where that is, over the
    // distance that is sharp.
    property vector3d rotation
    property real fieldOfView: 50
    property real aspect: 1
    property vector2d shift: Qt.vector2d(0, 0)
    // The part of the picture that is drawn, as RenderScene.qml has it; the
    // shape above is the whole picture's.
    property rect region: Qt.rect(0, 0, 1, 1)

    readonly property matrix4x4 turned: {
        const m = Qt.matrix4x4()
        m.rotate(-turn, Qt.vector3d(0, 1, 0))
        m.rotate(rotation.y, Qt.vector3d(0, 1, 0))
        m.rotate(rotation.x, Qt.vector3d(1, 0, 0))
        m.rotate(rotation.z, Qt.vector3d(0, 0, 1))
        return m
    }
    readonly property real tangent: Math.tan(fieldOfView * Math.PI / 360)
    // From the picture's middle to its edges, and to the middle of the part.
    readonly property vector2d reach: Qt.vector2d(tangent * aspect, tangent)
    readonly property vector2d middle: Qt.vector2d((2 * region.x + region.width - 1) * reach.x, (1 - 2 * region.y - region.height) * reach.y)
    property vector3d across: turned.times(Qt.vector4d(reach.x * region.width, 0, 0, 0)).toVector3d()
    property vector3d upward: turned.times(Qt.vector4d(0, reach.y * region.height, 0, 0)).toVector3d()
    property vector3d ahead: turned.times(Qt.vector4d(middle.x - shift.x, middle.y - shift.y, -1, 0)).toVector3d()
    property Q3D.TextureInput panorama: Q3D.TextureInput {
        texture: Q3D.Texture {
            textureData: PanoramaTexture { source: backdrop.source }
            tilingModeHorizontal: Q3D.Texture.Repeat
            tilingModeVertical: Q3D.Texture.ClampToEdge
            minFilter: Q3D.Texture.Linear
            magFilter: Q3D.Texture.Linear
        }
    }

    passes: Q3D.Pass {
        shaders: [Q3D.Shader { stage: Q3D.Shader.Fragment; shader: "qrc:/backdrop.frag" }]
    }
}
