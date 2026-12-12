#include "qmltypes.h"

#include <qqml.h>

#include "primitivegeometry.h"

void registerQmlTypes() { qmlRegisterType<PrimitiveGeometry>("Omablend", 1, 0, "PrimitiveGeometry"); }
