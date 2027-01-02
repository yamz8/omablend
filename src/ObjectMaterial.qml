import QtQuick
import QtQuick3D as Q3D
import Omablend

// An object's surface as the viewport draws it in each view mode:
//
// - "solid" shows colours plainly under the studio lights: the roughness
//   and the glow, but no metal, which with nothing around it to reflect
//   would only turn dark, and no texture but for the holes it cuts.
// - "material" shows the whole material, metal and texture included, lit
//   by the image the viewport lights the scene with.
// - "wireframe" draws no surface at all: fully see-through, it writes
//   nothing, and the object's edges stand in for it.
Q3D.PrincipledMaterial {
    id: material

    property string viewMode: "solid"
    property color color: "#b8bcc4"
    property real metallic: 0
    property real emission: 0
    property real transmission: 0
    property real ior: 1.5
    // Whether glass is seen through in the solid view as well, as a pane
    // that is mostly not there: look draws it so, to show what is behind it.
    property bool glassClear: false
    property real clearcoat: 0
    property real clearcoatRoughness: 0
    // The object's itemTexture (see textureMap() in texture.h): its pictures
    // as paths or builtins, "" for none, or empty for no texture. Its coordinates
    // are the geometry's (see MeshGeometry).
    property var texture: ({})
    // Pictures a vary was worked out into are shown in the solid view too,
    // where an ordinary image is not. Left unset, this material is unchanged.
    property bool showMaps: false

    // A material's baseColor is taken as sRGB and made linear, but its
    // emissiveFactor is used as it is; the glow is made linear here, so it
    // is the very colour of the object.
    function linear(c) { return c <= 0.04045 ? c / 12.92 : Math.pow((c + 0.055) / 1.055, 2.4) }

    readonly property bool hasTexture: texture !== undefined && texture.image !== undefined
    readonly property bool textured: viewMode !== "wireframe" && (viewMode === "material" || showMaps) && hasTexture
    // An image that lies once on its object isn't repeated past its edges.
    readonly property bool once: hasTexture && texture.once === true
    // What the clear parts of its pictures do: "cut", "soft" or "" for nothing.
    // Every view leaves out what isn't there, so that what is behind is seen
    // and can be clicked through it.
    readonly property string holes: hasTexture && viewMode !== "wireframe" ? texture.alpha || "" : ""
    // What isn't drawn with the solid things, so that a render has to see to it
    // that it is there behind glass (see BehindGlass.qml).
    readonly property bool clear: transmission > 0 || holes === "soft"
    // Whether it casts a shadow. One is all dark or not there (Quick 3D), and glass
    // that lets most of the light through is nearer to none, as traced. How dark a
    // picture on it is isn't known here, so glass with one casts it.
    readonly property bool shades: mapOf("image") !== "" || !(transmissionFactor * (0.2126 * linear(color.r) * linear(tint.r) + 0.7152 * linear(color.g) * linear(tint.g) + 0.0722 * linear(color.b) * linear(tint.b)) > 0.5)
    // Of many drawn in one go, each in a colour of its own that is laid over this
    // one: what those are taken together.
    property color tint: "white"
    // The picture that has the holes in its alpha, for what casts its shadow.
    readonly property Q3D.Texture holesMap: holes !== "" && colorImage.texture ? colorMap : null
    function mapOf(field) { return textured && texture[field] ? texture[field] : "" }

    baseColor: color
    metalness: viewMode === "material" ? metallic : 0
    // A picture of what glows has its own colours.
    emissiveFactor: glowImage.texture ? Qt.vector3d(emission, emission, emission)
                                 : Qt.vector3d(linear(color.r) * emission, linear(color.g) * emission, linear(color.b) * emission)
    // Glass shows what is behind it, a little bent. The traced render does
    // it in full.
    transmissionFactor: viewMode === "material" ? transmission : 0
    // At exactly 1, which bends nothing, Quick 3D (6.12) draws it black.
    indexOfRefraction: Math.max(1.001, ior)
    // The varnish on top, as the traced render has it. Quick 3D's material
    // has no sheen and no light under the skin, so those show only there.
    clearcoatAmount: viewMode === "material" ? clearcoat : 0
    clearcoatRoughnessAmount: clearcoatRoughness
    // What the varnish takes from the surface under it. Quick 3D (6.12) works
    // that out as 1 - cos^power where it should be (1 - cos)^5, so its own 5
    // blackens a surface that is hardly turned from the eye. These three bring
    // its curve to within 0.04 of the right one.
    clearcoatFresnelScaleBiasEnabled: true
    clearcoatFresnelPower: 0.14
    clearcoatFresnelScale: 2.3
    clearcoatFresnelBias: -0.2
    opacity: viewMode === "wireframe" ? 0 : viewMode === "solid" && glassClear ? 1 - 0.75 * transmission : 1
    // A plane is seen from below as well.
    cullMode: Q3D.Material.NoCulling

    // The colour image multiplies the colour, and is read as sRGB (Qt Quick
    // 3D makes a base colour map linear); the normal and roughness maps are
    // read as they are. Each repeats, or lies once, with mipmaps blended between levels
    // so a floor seen far off doesn't shimmer. Qt Quick 3D has no
    // anisotropic filtering to turn on.
    baseColorMap: colorImage.texture ? colorMap : null
    // What glows with an image glows as the image is, a screen its picture,
    // unless another says what does.
    emissiveMap: emission > 0 ? glowImage.texture ? glowMap : colorImage.texture && mapOf("image") !== "" ? colorMap : null : null
    // Tells the glow's pass, which can't see the image, that there is one (see
    // emission.augment). It is how much an occlusion map counts, so without one
    // it does nothing, and with one nothing that shows. What is cut out and gives
    // off nothing says so too, for its holes aren't seen there either.
    occlusionAmount: emissiveMap ? glowImage.texture ? 0.998 : 0.996 : holes === "cut" && emission <= 0 ? 0.994 : 1
    // What is cut out isn't there at all; what is soft is laid over what is
    // behind it. Quick 3D (6.12) leaves the holes out of the shadows, and out of
    // the depth it draws first, only with this way of drawing the depth, and has
    // a surface with an opacity map cast none, so what is clear is always in the
    // alpha of the colours.
    alphaMode: holes === "" ? Q3D.PrincipledMaterial.Default
             : holes === "cut" ? Q3D.PrincipledMaterial.Mask : Q3D.PrincipledMaterial.Blend
    alphaCutoff: holes === "cut" ? texture.cutoff : 0.5
    depthDrawMode: holes === "" ? Q3D.Material.OpaqueOnlyDepthDraw : Q3D.Material.OpaquePrePassDepthDraw
    metalnessMap: metallicImage.texture ? metallicTexture : null
    metalnessChannel: Q3D.Material.R
    // Darkens the light from all around, as glTF has it, and no lamp's.
    occlusionMap: occlusionImage.texture ? occlusionTexture : null
    occlusionChannel: Q3D.Material.R
    normalMap: normalImage.texture ? normalTexture : null
    roughnessMap: roughnessImage.texture ? roughnessTexture : null
    roughnessChannel: Q3D.Material.R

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
    SharedImage { id: glowImage; source: material.emission > 0 ? material.mapOf("emission") : "" }
    SceneMap { id: colorMap; textureData: colorImage.texture }
    SceneMap { id: metallicTexture; textureData: metallicImage.texture }
    SceneMap { id: occlusionTexture; textureData: occlusionImage.texture }
    SceneMap { id: glowMap; textureData: glowImage.texture }
    SceneMap { id: normalTexture; textureData: normalImage.texture }
    SceneMap { id: roughnessTexture; textureData: roughnessImage.texture }
}
