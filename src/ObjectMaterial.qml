import QtQuick
import QtQuick3D as Q3D
import Omablend

// An object's surface as the viewport draws it in each view mode:
//
// - "solid" shows colours plainly under the studio lights: the roughness
//   and the glow, but no metal, which with nothing around it to reflect
//   would only turn dark, and no texture.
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
    // The object's itemTexture: {"image", "normal", "roughness"} as paths
    // or builtins, "" for none, or empty for no texture. Its coordinates
    // are the geometry's (see MeshGeometry).
    property var texture: ({})

    // A material's baseColor is taken as sRGB and made linear, but its
    // emissiveFactor is used as it is; the glow is made linear here, so it
    // is the very colour of the object.
    function linear(c) { return c <= 0.04045 ? c / 12.92 : Math.pow((c + 0.055) / 1.055, 2.4) }

    readonly property bool textured: viewMode === "material" && texture !== undefined && texture.image !== undefined
    // An image that lies once on its object isn't repeated past its edges.
    readonly property bool once: textured && texture.once === true
    function mapOf(field) { return textured && texture[field] ? texture[field] : "" }

    baseColor: color
    metalness: viewMode === "material" ? metallic : 0
    emissiveFactor: Qt.vector3d(linear(color.r) * emission, linear(color.g) * emission, linear(color.b) * emission)
    // Glass shows what is behind it, a little bent. The traced render does
    // it in full.
    transmissionFactor: viewMode === "material" ? transmission : 0
    indexOfRefraction: ior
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
    // What glows with an image glows as the image is, a screen its picture.
    emissiveMap: colorImage.texture && emission > 0 ? colorMap : null
    // Does nothing on an opaque material but tell the glow's pass, which
    // can't see the image, that there is one (see emission.augment).
    alphaCutoff: emissiveMap ? 0.25 : 0.5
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

    SharedImage { id: colorImage; source: material.mapOf("image") }
    SharedImage { id: normalImage; source: material.mapOf("normal") }
    SharedImage { id: roughnessImage; source: material.mapOf("roughness") }
    SceneMap { id: colorMap; textureData: colorImage.texture }
    SceneMap { id: normalTexture; textureData: normalImage.texture }
    SceneMap { id: roughnessTexture; textureData: roughnessImage.texture }
}
