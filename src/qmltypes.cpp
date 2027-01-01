#include "qmltypes.h"

#include <qqml.h>

#include "editblocks.h"
#include "falljob.h"
#include "hairgeometry.h"
#include "envprobe.h"
#include "lensrender.h"
#include "objectgroups.h"
#include "objecttree.h"
#include "orbitcamera.h"
#include "panoramatexture.h"
#include "sceneimagetexture.h"
#include "shownparticles.h"
#include "studioprobe.h"
#include "tracedview.h"
#include "meshgeometry.h"
#include "sculpttool.h"
#include "transformtool.h"
#include "variantboard.h"
#include "viewportgeometry.h"
#include "windowmemory.h"

void registerQmlTypes() {
    qmlRegisterType<MeshGeometry>("Omablend", 1, 0, "MeshGeometry");
    qmlRegisterType<GlyphList>("Omablend", 1, 0, "GlyphList");
    qmlRegisterType<GroundGridGeometry>("Omablend", 1, 0, "GroundGridGeometry");
    qmlRegisterType<AxisLineGeometry>("Omablend", 1, 0, "AxisLineGeometry");
    qmlRegisterType<SelectionBoxGeometry>("Omablend", 1, 0, "SelectionBoxGeometry");
    qmlRegisterType<EditOverlayGeometry>("Omablend", 1, 0, "EditOverlayGeometry");
    qmlRegisterType<EditBlocks>("Omablend", 1, 0, "EditBlocks");
    qmlRegisterType<MeshWireGeometry>("Omablend", 1, 0, "MeshWireGeometry");
    qmlRegisterType<StudioProbe>("Omablend", 1, 0, "StudioProbe");
    qmlRegisterType<EnvironmentProbe>("Omablend", 1, 0, "EnvironmentProbe");
    qmlRegisterType<DimmedProbe>("Omablend", 1, 0, "DimmedProbe");
    qmlRegisterType<GizmoGeometry>("Omablend", 1, 0, "GizmoGeometry");
    qmlRegisterType<ObjectGroups>("Omablend", 1, 0, "ObjectGroups");
    qmlRegisterType<HairGeometry>("Omablend", 1, 0, "HairGeometry");
    qmlRegisterType<ShownParticles>("Omablend", 1, 0, "ShownParticles");
    qmlRegisterType<GrainGeometry>("Omablend", 1, 0, "GrainGeometry");
    qmlRegisterType<ShownHair>("Omablend", 1, 0, "ShownHair");
    qmlRegisterType<ObjectTree>("Omablend", 1, 0, "ObjectTree");
    qmlRegisterType<StagedObjects>("Omablend", 1, 0, "StagedObjects");
    qmlRegisterAnonymousType<ObjectGroup>("Omablend", 1);
    qmlRegisterAnonymousType<InstanceTable>("Omablend", 1);
    qmlRegisterType<OrbitCamera>("Omablend", 1, 0, "OrbitCamera");
    qmlRegisterType<SculptTool>("Omablend", 1, 0, "SculptTool");
    qmlRegisterType<TransformTool>("Omablend", 1, 0, "TransformTool");
    qmlRegisterType<TracedView>("Omablend", 1, 0, "TracedView");
    qmlRegisterType<LensRender>("Omablend", 1, 0, "LensRender");
    qmlRegisterType<VariantBoard>("Omablend", 1, 0, "VariantBoard");
    qmlRegisterType<PanoramaTexture>("Omablend", 1, 0, "PanoramaTexture");
    qmlRegisterType<FallJob>("Omablend", 1, 0, "FallJob");
    qmlRegisterType<WindowMemory>("Omablend", 1, 0, "WindowMemory");
    qmlRegisterType<SceneImageTexture>("Omablend", 1, 0, "SceneImageTexture");
    qmlRegisterType<SharedImage>("Omablend", 1, 0, "SharedImage");
}
