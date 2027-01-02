#pragma once

#include <QColor>
#include <QImage>
#include <QSize>
#include <QString>
#include <functional>
#include <memory>

#include "pathscene.h"
#include "pictureview.h"

namespace PathTrace {

// A traced picture that is worked on for a while, as the scene and the view
// change under it, keeping between one and the next what still holds: a
// shape's own tree for as long as the shape is the same, so that moving it is
// only a matter of saying where it is; the light from all around; and, for
// as long as neither changes, the paths traced so far.
//
// For one thread, which starts others while it traces. What takes a while
// asks stopped() as it goes and gives up soon after it says true.
class Session {
public:
    using Stopped = std::function<bool()>;

    // Tracing on so many threads at most.
    explicit Session(int threads);
    ~Session();

    // False when it was stopped, or when it can't, with problem() saying why.
    // Either way there is no scene until it is called again, which goes on
    // from the trees that were finished.
    bool setScene(const SceneCopy &scene, const Stopped &stopped);
    // The same, and uses it up: what bends has its number left and no points, so
    // they aren't held beside the trees they become, whether it was stopped or not.
    bool takeScene(SceneCopy *scene, const Stopped &stopped);
    // Whether the trees are here of all that has only its number left.
    bool holdsBends(const SceneCopy &scene) const;
    // Begins a picture. Needs a scene.
    void look(const Eye &eye, const QSize &size, const QColor &background, const PictureView &view = {}, bool halo = false, double haloTimes = 1);
    // Adds so many paths to each pixel. False when it was stopped: the next
    // call then finishes what that one began, whatever it asks for.
    bool add(int paths, const Stopped &stopped);
    // The paths that every pixel has.
    int samples() const;
    // The picture so far, cleaned, as Format_RGBA8888_Premultiplied; quick
    // for one that is soon replaced. Null when it was stopped.
    QImage picture(bool quick, const Stopped &stopped) const;
    // Lets go of what only making a picture needs, when no more are to come
    // for a while. The next one makes it again.
    void rest();
    QString problem() const;

private:
    struct Inside;
    std::unique_ptr<Inside> m;
};

} // namespace PathTrace
