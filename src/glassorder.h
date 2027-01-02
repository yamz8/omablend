#pragma once

#include <QHash>
#include <QVector>
#include <QVector3D>

struct SceneObject;

// What is seen through which glass. Quick 3D has glass bend a picture of the
// solid things alone, so a bottle behind a window wasn't there, nor a leaf whose
// picture has soft edges. A render draws what is behind glass first, as a
// picture of its own for each step back, which then stands in for it (see
// BehindGlass.qml).
struct GlassOrder {
    // More steps than this are as good as never seen, and each is one more
    // picture to draw.
    static constexpr int most = 4;
    // Above this many it is drawn as it was: every two are compared.
    static constexpr int mostObjects = 1500;
    // How many pictures there are to draw first; 0 when there is nothing but solid things
    // behind glass.
    int deepest = 0;
    // How many panes each object that is glass or soft, or has a part that is, is
    // seen through, by its id: 0 for what is in front.
    QHash<int, int> levels;
};
// What else isn't solid, as smoke: all of it at once, in a box of the scene.
struct SoftCloud {
    int id = 0; // Another than any object's.
    QVector3D low, high;
    bool glass = false; // Things of glass, which hide the glass behind them as a pane does.
};
// What of an object is glass or soft: whether anything is, whether any of that is
// glass, and the box round it along the object's own axes.
struct ClearBox {
    bool any = false, glass = false;
    QVector3D low, high;
};
ClearBox clearBox(const SceneObject &object);
// As the camera has it, its picture being `aspect` times as wide as high.
GlassOrder glassOrder(const QVector<SceneObject> &shown, const SceneObject &camera, double aspect, const QVector<SoftCloud> &clouds = {});
