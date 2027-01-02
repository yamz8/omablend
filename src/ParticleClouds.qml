import QtQuick
import QtQuick3D as Q3D
import Omablend

// The particles of a scene (see particles.h and shownparticles.h), in every
// view that is drawn rather than traced. A scene without any has no node of
// it.
Q3D.Node {
    id: clouds

    // The ShownParticles of the view's scene.
    property ShownParticles from
    property string viewMode: "material"
    // Draws what glows in its plain colour.
    property bool glowOff: false
    // The scene's varyPictures.
    property var drawn: null
    // A render's BehindGlass, and its glassOrder's levels.
    property var behind: null
    property var levels: ({})

    component Grain: Q3D.CustomMaterial {
        property int kind: 0
        property real dullness: 0.5
        property real metal: 0
        property real clear: 1
        property real shining: clouds.glowOff ? 0 : 1
        shadingMode: Q3D.CustomMaterial.Shaded
        cullMode: Q3D.Material.NoCulling
        vertexShader: "qrc:/particles.vert"
        fragmentShader: "qrc:/particles.frag"
    }

    Q3D.Repeater3D {
        objectName: "particleGroups"
        model: clouds.from ? clouds.from.groups : []
        delegate: Q3D.Node {
            id: cloud
            required property var modelData
            required property int index
            readonly property string shape: modelData.shape
            readonly property bool copies: shape === "copies"
            readonly property bool seeThrough: modelData.transmission > 0
            // How many panes of glass it is seen through.
            readonly property int glassLevel: !!clouds.behind && clouds.behind.on ? clouds.levels[-1 - index] ?? -1 : -1

            // A grain that isn't solid casts no shadow, so it needs no more than to
            // be stood in for.
            Q3D.Model {
                visible: !cloud.copies && cloud.glassLevel > 0 && cloud.modelData.table.count > 0
                layers: visible ? clouds.behind.before(cloud.glassLevel) : 0
                castsShadows: false
                geometry: visible ? grains.geometry : null
                instancing: visible ? cloud.modelData.table : null
                materials: Q3D.CustomMaterial {
                    property int kind: cloud.shape === "puff" ? 2 : solid.kind
                    property bool cut: false
                    property Q3D.TextureInput holes: Q3D.TextureInput { enabled: false }
                    property Q3D.TextureInput seen: Q3D.TextureInput {
                        texture: Q3D.Texture { sourceItem: cloud.glassLevel > 0 ? clouds.behind.picture(cloud.glassLevel) : null }
                    }
                    shadingMode: Q3D.CustomMaterial.Shaded
                    cullMode: Q3D.Material.NoCulling
                    vertexShader: "qrc:/particles.vert"
                    fragmentShader: "qrc:/glassstandin.frag"
                }
            }
            Q3D.Model {
                id: grains
                layers: cloud.glassLevel >= 0 ? clouds.behind.own(cloud.glassLevel) : Q3D.ContentLayer.Layer0
                visible: !cloud.copies && cloud.modelData.table.count > 0
                castsShadows: cloud.shape !== "puff"
                geometry: GrainGeometry { shape: cloud.copies ? "" : cloud.shape; rough: cloud.modelData.rough }
                instancing: cloud.copies ? null : cloud.modelData.table
                materials: cloud.shape === "puff" ? puff : cloud.seeThrough ? clear : solid
            }
            Grain {
                id: solid
                kind: cloud.shape === "streak" ? 1 : 0
                dullness: cloud.modelData.roughness
                metal: cloud.modelData.metallic
            }
            // What is clear is mostly not there: drops too small to bend what
            // is behind them.
            Grain {
                id: clear
                kind: solid.kind
                dullness: cloud.modelData.roughness
                metal: cloud.modelData.metallic
                clear: 1 - 0.65 * cloud.modelData.transmission
                sourceBlend: Q3D.CustomMaterial.One
                destinationBlend: Q3D.CustomMaterial.OneMinusSrcAlpha
            }
            Grain {
                id: puff
                kind: 2
                fragmentShader: "qrc:/puffs.frag"
                sourceBlend: Q3D.CustomMaterial.One
                destinationBlend: Q3D.CustomMaterial.OneMinusSrcAlpha
            }

            // Copies of an object, a Model for each material it wears.
            Q3D.Repeater3D {
                readonly property var parts: cloud.modelData.object.parts ?? []
                model: !cloud.copies ? [] : parts.length ? parts : [cloud.modelData.object]
                delegate: Q3D.Model {
                    id: piece
                    required property var modelData
                    readonly property var of: cloud.modelData.object
                    visible: cloud.modelData.table.count > 0
                    castsShadows: copyMaterial.shades
                    readonly property bool inLayer: cloud.glassLevel >= 0 && copyMaterial.clear
                    layers: inLayer ? clouds.behind.own(cloud.glassLevel) : Q3D.ContentLayer.Layer0
                    GlassStandIn { behind: clouds.behind; level: piece.inLayer ? cloud.glassLevel : -1; geometry: piece.geometry; worn: copyMaterial; instancing: cloud.modelData.table }
                    geometry: MeshGeometry {
                        part: piece.modelData.part ?? -1
                        partCount: piece.modelData.count ?? 0
                        shading: piece.of.shading ?? "auto"
                        texture: piece.modelData.texture ?? ({})
                        kind: piece.of.kind ?? ""
                        objectScale: piece.of.objectScale ?? Qt.vector3d(1, 1, 1)
                        mesh: piece.varies ? undefined : piece.of.mesh
                    }
                    readonly property bool varies: modelData.vary?.pictures === true
                    VariedSurface {
                        look: copyMaterial
                        vary: piece.modelData.vary ?? ({})
                        part: piece.modelData.part ?? -1
                        partCount: piece.modelData.count ?? 0
                        shading: piece.of.shading ?? "auto"
                        texture: piece.modelData.texture ?? ({})
                        kind: piece.of.kind ?? ""
                        objectScale: piece.of.objectScale ?? Qt.vector3d(1, 1, 1)
                        mesh: piece.of.mesh
                        instancing: cloud.modelData.table
                        glowOff: clouds.glowOff
                        drawn: clouds.drawn
                        behind: clouds.behind
                        glassLevel: cloud.glassLevel
                    }
                    instancing: cloud.modelData.table
                    materials: ObjectMaterial {
                        id: copyMaterial
                        viewMode: clouds.viewMode
                        tint: cloud.modelData.tint
                        color: cloud.modelData.tinted ? "white" : piece.modelData.color ?? "white"
                        metallic: piece.modelData.metallic ?? 0
                        roughness: piece.modelData.roughness ?? 0.5
                        emission: clouds.glowOff ? 0 : (piece.modelData.emission ?? 0) + cloud.modelData.glow
                        transmission: piece.modelData.transmission ?? 0
                        ior: piece.modelData.ior ?? 1.5
                        clearcoat: piece.modelData.clearcoat ?? 0
                        clearcoatRoughness: piece.modelData.clearcoatRoughness ?? 0
                        texture: piece.modelData.texture ?? ({})
                    }
                }
            }
        }
    }
}
