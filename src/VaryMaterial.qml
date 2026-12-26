import QtQuick
import QtQuick3D as Q3D
import Omablend

// ObjectMaterial for a surface that varies by itself (see vary.h): it takes the
// same, and `vary` besides, and looks the same but for what its layers change.
// Quick 3D's own material can't be told to work a formula out at each place, so
// this one has a shader of its own (vary.frag), one for all of them: what differs
// between two is a picture of numbers.
Q3D.CustomMaterial {
    id: material

    property string viewMode: "solid"
    property color color: "#b8bcc4"
    property real metallic: 0
    property real roughness: 0
    property real emission: 0
    property real transmission: 0
    property real ior: 1.5
    property bool glassClear: false
    property real clearcoat: 0
    property real clearcoatRoughness: 0
    property var texture: ({})
    // The object's itemVary (varyMap() in vary.h), and what its MeshGeometry has of
    // each corner, or null.
    property var vary: ({})
    property var points: null
    // The glow is left out, but nothing else.
    property bool glowOff: false
    // Drawn many at once, by a list of instances, and whether each instance says
    // how its object stands, as ObjectGroups' do.
    property bool copies: false
    property bool ownStands: false
    // How much larger than it is the scene is drawn (see shadowfit.h).
    property real larger: 1
    // Which of how many strips of the picture it draws, each so many pixels tall.
    property int strip: 0
    property int strips: 1
    property real stripTall: 1

    readonly property bool hasTexture: texture !== undefined && texture.image !== undefined
    readonly property bool textured: viewMode === "material" && hasTexture
    readonly property bool once: hasTexture && texture.once === true
    readonly property string holes: hasTexture && viewMode !== "wireframe" ? texture.alpha || "" : ""
    function linear(c) { return c <= 0.04045 ? c / 12.92 : Math.pow((c + 0.055) / 1.055, 2.4) }
    function mapOf(field) { return textured && texture[field] ? texture[field] : "" }

    // From here on what the shader reads, by these names.
    property color own: color
    property real gone: viewMode === "wireframe" ? 1 : 0
    property real cutoff: holes === "cut" ? texture.cutoff : 0.5
    property real metalAmount: metallic
    property real metalShown: viewMode === "material" ? 1 : 0
    property real roughAmount: roughness
    property real glowAmount: emission
    property real glowShown: glowOff ? 0 : 1
    // What the glow's pass is told (see emission.augment), which can't work out what
    // varies: the most there is, and that the picture says where it is.
    property vector4d glowSaid: {
        const most = glowOff ? 0 : Math.max(emission, vary.mostGlow ?? 0)
        if (most <= 0)
            return Qt.vector4d(0, 0, 0, 1)
        if (hasGlow > 0.5 || vary.glows)
            return Qt.vector4d(most, most, most, 0.5)
        if (hasColor > 0.5 || vary.colors || copies)
            return Qt.vector4d(most, most, most, 0)
        return Qt.vector4d(linear(own.r) * most, linear(own.g) * most, linear(own.b) * most, 1)
    }
    // How much of it there is to see, as ObjectMaterial's opacity.
    property real there: viewMode === "solid" && glassClear ? 1 - 0.75 * transmission : 1
    property real glass: viewMode === "material" ? transmission : 0
    property real bends: ior
    property real coat: viewMode === "material" ? clearcoat : 0
    property real coatRough: clearcoatRoughness
    property real hasColor: colorImage.texture ? 1 : 0
    property real hasGlow: glowImage.texture ? 1 : 0
    property real hasMetal: metallicImage.texture ? 1 : 0
    property real hasRough: roughnessImage.texture ? 1 : 0
    property real hasOcclusion: occlusionImage.texture ? 1 : 0
    property real hasNormal: normalImage.texture ? 1 : 0
    property real hasBumps: vary.bumps ? 1 : 0
    property real hasPoints: points ? 1 : 0
    property real stepCount: vary.count ?? 0
    property real eachItsOwn: copies && ownStands ? 1 : 0
    property vector3d standScale: vary.scale ?? Qt.vector3d(1, 1, 1)
    property vector3d standUp: vary.up ?? Qt.vector3d(0, 1, 0)
    property real standNumber: vary.number ?? 0
    property real standLow: vary.low ?? 0
    property real standTall: vary.high > vary.low ? 1 / (vary.high - vary.low) : 0
    property real drawnLarger: larger
    property Q3D.TextureInput stepsTex: Q3D.TextureInput { texture: Numbers { textureData: VarySteps { steps: material.vary.steps ?? "" } } }
    property Q3D.TextureInput pointsTex: Q3D.TextureInput { enabled: material.hasPoints > 0; texture: Numbers { textureData: material.points } }
    property Q3D.TextureInput colorTex: Q3D.TextureInput { texture: colorMap; enabled: material.hasColor > 0 }
    property Q3D.TextureInput glowTex: Q3D.TextureInput { texture: glowMap; enabled: material.hasGlow > 0 }
    property Q3D.TextureInput metalTex: Q3D.TextureInput { texture: metallicTexture; enabled: material.hasMetal > 0 }
    property Q3D.TextureInput roughTex: Q3D.TextureInput { texture: roughnessTexture; enabled: material.hasRough > 0 }
    property Q3D.TextureInput occlusionTex: Q3D.TextureInput { texture: occlusionTexture; enabled: material.hasOcclusion > 0 }
    property Q3D.TextureInput normalTex: Q3D.TextureInput { texture: normalTexture; enabled: material.hasNormal > 0 }

    cullMode: Q3D.Material.NoCulling
    shadingMode: Q3D.CustomMaterial.Shaded
    readonly property bool soft: holes === "soft" || there < 1
    // As ObjectMaterial's Blend has it: the colours by the alpha, and the alpha whole.
    sourceBlend: soft ? Q3D.CustomMaterial.SrcAlpha : Q3D.CustomMaterial.NoBlend
    destinationBlend: soft ? Q3D.CustomMaterial.OneMinusSrcAlpha : Q3D.CustomMaterial.NoBlend
    sourceAlphaBlend: soft ? Q3D.CustomMaterial.One : Q3D.CustomMaterial.NoBlend
    destinationAlphaBlend: soft ? Q3D.CustomMaterial.OneMinusSrcAlpha : Q3D.CustomMaterial.NoBlend
    // Of copies, how far away each is is drawn first, so that the steps are run for
    // what is in front and for nothing behind it: a thousand of them are one draw,
    // which the graphics card can't be called away from. It can between the triangles
    // of a single thing, whose shadow is then thrown without this shader, which is
    // half the time of a wall. What is seen through has to show what is behind it.
    depthDrawMode: holes === "" && (!copies || glass > 0) ? Q3D.Material.OpaqueOnlyDepthDraw : Q3D.Material.OpaquePrePassDepthDraw
    vertexShader: copies ? "qrc:/varycopies.vert" : "qrc:/vary.vert"
    fragmentShader: "qrc:/vary" + holes + (coat > 0 ? "coat" : "") + (glass > 0 ? "glass" : "") + ".frag"

    component Numbers: Q3D.Texture {
        minFilter: Q3D.Texture.Nearest
        magFilter: Q3D.Texture.Nearest
        mipFilter: Q3D.Texture.None
        tilingModeHorizontal: Q3D.Texture.ClampToEdge
        tilingModeVertical: Q3D.Texture.ClampToEdge
    }
    component SceneMap: Q3D.Texture {
        generateMipmaps: true
        mipFilter: Q3D.Texture.Linear
        minFilter: Q3D.Texture.Linear
        magFilter: Q3D.Texture.Linear
        tilingModeHorizontal: material.once ? Q3D.Texture.ClampToEdge : Q3D.Texture.Repeat
        tilingModeVertical: material.once ? Q3D.Texture.ClampToEdge : Q3D.Texture.Repeat
    }

    SharedImage {
        id: colorImage
        holes: material.holes === "" ? "" : material.texture.opacity || material.texture.image || ""
        byAlpha: material.holes !== "" && !material.texture.opacity
        source: material.mapOf("image")
    }
    SharedImage { id: normalImage; source: material.mapOf("normal") }
    SharedImage { id: roughnessImage; grey: true; source: material.mapOf("roughness") }
    SharedImage { id: metallicImage; grey: true; source: material.mapOf("metallic") }
    SharedImage { id: occlusionImage; grey: true; source: material.mapOf("occlusion") }
    SharedImage { id: glowImage; source: material.emission > 0 || material.vary.glows ? material.mapOf("emission") : "" }
    SceneMap { id: colorMap; textureData: colorImage.texture }
    SceneMap { id: metallicTexture; textureData: metallicImage.texture }
    SceneMap { id: occlusionTexture; textureData: occlusionImage.texture }
    SceneMap { id: glowMap; textureData: glowImage.texture }
    SceneMap { id: normalTexture; textureData: normalImage.texture }
    SceneMap { id: roughnessTexture; textureData: roughnessImage.texture }
}
