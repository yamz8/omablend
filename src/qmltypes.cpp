#include "qmltypes.h"

#include <qqml.h>

#include "orbitcamera.h"
#include "primitivegeometry.h"
#include "transformtool.h"
#include "viewportgeometry.h"

void registerQmlTypes() {
    qmlRegisterType<PrimitiveGeometry>("Omablend", 1, 0, "PrimitiveGeometry");
    qmlRegisterType<GroundGridGeometry>("Omablend", 1, 0, "GroundGridGeometry");
    qmlRegisterType<AxisLineGeometry>("Omablend", 1, 0, "AxisLineGeometry");
    qmlRegisterType<SelectionBoxGeometry>("Omablend", 1, 0, "SelectionBoxGeometry");
    qmlRegisterType<OrbitCamera>("Omablend", 1, 0, "OrbitCamera");
    qmlRegisterType<TransformTool>("Omablend", 1, 0, "TransformTool");
}
