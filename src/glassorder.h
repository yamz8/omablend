#pragma once

#include <QHash>
#include <QVector>

struct SceneObject;

// Which glass is seen through which. Quick 3D has glass bend a picture of the
// solid things alone, so a bottle behind a window wasn't there. A render draws
// what is behind other glass first, as a picture of its own for each step
// back, which then stands in for it (see BehindGlass.qml).
struct GlassOrder {
    // More steps than this are as good as never seen, and each is one more
    // picture to draw.
    static constexpr int most = 4;
    // Above this many it is drawn as it was: every two are compared.
    static constexpr int mostObjects = 1500;
    // How many pictures there are to draw first; 0 when no glass is behind other.
    int deepest = 0;
    // How many others each object that is glass, or has a part that is, is seen
    // through, by its id: 0 for what is in front.
    QHash<int, int> levels;
};
// As the camera has it, its picture being `aspect` times as wide as high.
GlassOrder glassOrder(const QVector<SceneObject> &shown, const SceneObject &camera, double aspect);
