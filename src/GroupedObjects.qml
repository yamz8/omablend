import QtQuick
import QtQuick3D as Q3D
import Omablend

// The objects of a scene that look alike, each kind of them drawn in one go
// (see objectgroups.h). What stands alone is the view's own to draw, from
// groups.singles.
Q3D.Node {
    id: grouped

    property ObjectGroups groups
    property string viewMode: "solid"
    // Draws what glows in its plain colour.
    property bool glowOff: false
    // A material to draw every surface with in place of its own.
    property Q3D.Material instead: null

    Q3D.Repeater3D {
        objectName: "objectGroups"
        model: grouped.groups.groups
        delegate: Q3D.Node {
            id: group
            required property var modelData
            readonly property bool surface: grouped.viewMode !== "wireframe"

            ObjectMaterial {
                id: groupMaterial
                viewMode: grouped.viewMode
                color: group.modelData.color
                metallic: group.modelData.metallic
                roughness: group.modelData.roughness
                emission: grouped.glowOff ? 0 : group.modelData.emission
                ior: group.modelData.ior
                clearcoat: group.modelData.clearcoat
                clearcoatRoughness: group.modelData.clearcoatRoughness
                texture: group.modelData.texture
            }
            Q3D.Model {
                visible: group.surface && group.modelData.near.count > 0
                geometry: MeshGeometry {
                    mesh: group.modelData.mesh
                    shading: group.modelData.shading
                    texture: group.modelData.texture
                    kind: group.modelData.kind
                    objectScale: group.modelData.objectScale
                }
                instancing: group.modelData.near
                materials: grouped.instead ?? groupMaterial
            }
            Q3D.Model {
                visible: group.surface && group.modelData.middle.count > 0
                geometry: group.modelData.middleShape
                instancing: group.modelData.middle
                materials: grouped.instead ?? groupMaterial
            }
            Q3D.Model {
                visible: group.surface && group.modelData.far.count > 0
                geometry: group.modelData.farShape
                instancing: group.modelData.far
                materials: grouped.instead ?? groupMaterial
            }
            Q3D.Model {
                visible: group.surface && group.modelData.tiny.count > 0
                geometry: group.modelData.tinyShape
                instancing: group.modelData.tiny
                materials: grouped.instead ?? groupMaterial
            }
            Q3D.Model {
                visible: !group.surface && group.modelData.near.count > 0
                // Made only to be seen: it takes a while for a large mesh.
                geometry: MeshWireGeometry { mesh: group.surface ? undefined : group.modelData.mesh }
                instancing: group.modelData.near
                materials: Q3D.PrincipledMaterial {
                    lighting: Q3D.PrincipledMaterial.NoLighting
                    baseColor: "white"
                }
            }
        }
    }
}
