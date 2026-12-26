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
    // As VariedSurface has it.
    property var picture: null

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
            readonly property string shape: modelData.shape
            readonly property bool copies: shape === "copies"
            readonly property bool seeThrough: modelData.transmission > 0

            Q3D.Model {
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
                    geometry: MeshGeometry {
                        part: piece.modelData.part ?? -1
                        partCount: piece.modelData.count ?? 0
                        shading: piece.of.shading ?? "auto"
                        texture: piece.modelData.texture ?? ({})
                        kind: piece.of.kind ?? ""
                        objectScale: piece.of.objectScale ?? Qt.vector3d(1, 1, 1)
                        mesh: piece.varies ? undefined : piece.of.mesh
                    }
                    readonly property bool varies: modelData.vary?.steps !== undefined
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
                        layers: copyMaterial.transmission > 0 || piece.modelData.texture?.alpha === "soft" ? Math.max(1, Math.min(32, cloud.modelData.table.count)) : 1
                        picture: clouds.picture
                    }
                    instancing: cloud.modelData.table
                    materials: ObjectMaterial {
                        id: copyMaterial
                        viewMode: clouds.viewMode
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
