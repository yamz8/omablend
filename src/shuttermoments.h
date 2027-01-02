#pragma once

#include <QRectF>
#include <QSize>
#include <QString>
#include <QVector>

#include <functional>
#include <map>
#include <memory>

#include "backend.h"
#include "course.h"

// Motion blur in the plain render: the scene at moments spread evenly over the
// time the shutter is open, each drawn as a still is, and the light of all of
// them added up (see lensrender.h and ShutterEffect.qml). So what turns, bends,
// passes behind something or is seen by a camera that moves is smeared as it
// went, and not along one straight line.
//
// The shutter is the traced render's, and so is the rule for what moves in it
// (see pathmotion.h): places, turns, sizes, the camera and its lens go on, and
// so do the shapes that bones, recipes and shape keys make; colours, lights'
// strengths and what is seen are the frame's, and what jumps is held on the
// frame's side of the jump. Particles go straight on from where they are at the
// frame, as fast as they go there.
class ShutterMoments {
public:
    // stored is the scene as it is stored, shown as it shows at the frame.
    // Once stopped, asked while it is made, says true, it is made no further and
    // of no use. Finding the leaps of a shape takes making it many times, and may
    // be left to findLeaps().
    enum Leaps { Found, Later };
    ShutterMoments(const QVector<SceneObject> &stored, const QVector<SceneObject> &shown, double frame, double shutter,
                   const std::function<bool()> &stopped = {}, Leaps leaps = Found);
    // To be called before at() where it was left.
    void findLeaps(const std::function<bool()> &stopped);

    // The scene at a time with no shape held at a leap, and with none worked out.
    QVector<SceneObject> unheld(double time);
    // Told of every such scene that what is found out goes by, if it is set.
    std::function<void(double time, const QVector<SceneObject> &scene)> told;

    // The scene at a time from 0, the opening, to 1, the closing.
    QVector<SceneObject> at(double time);

    // Whether what is made of an object, or what grows on it, may be another at
    // some time than at the frame: hair hangs down however its object turns.
    bool mayBend(int row) const { return m_reshaped[row] || (m_courses.count(row) && !m_stored[row].hairs.isEmpty()); }

    // How far anything in the picture goes in it from the opening to the
    // closing, in pixels, along its way: as far as something seen goes the
    // farthest. camera is the row of the one looked through, and size that of
    // the whole picture, of which region is drawn.
    double farthest(const Timing &timing, int camera, const QSize &size, const QRectF &region);

private:
    // From when to when an object's shape goes on from the frame's without a
    // jump.
    struct Span {
        double from = 0, to = 1;
    };

    QVector<SceneObject> m_stored, m_shown;
    double m_frame, m_shutter;
    Shutter::Times m_times;
    std::map<int, Shutter::Course> m_courses; // Of the rows that go anywhere.
    std::map<int, Span> m_spans;              // Of those with a shape that jumps.
    QVector<bool> m_reshaped;                 // Whose shape is another at some time.
    QVector<int> m_mayLeap;                   // Those of them whose shape may jump.
    // Scenes with shapes that were worked out to find leaps, until at() is asked
    // for their times, as it mostly is.
    std::map<double, QVector<SceneObject>> m_made;
};

// How many moments make a smear that long look smooth, and 0 for one too short
// to see, which is then a still. Copies of a sharp edge lie a pixel and a half
// apart, until there would be more of them than mostMoments.
constexpr int fewestMoments = 8, mostMoments = 128;
int momentsFor(double pixels);
// Whether that is fewer than such a smear should have: its copies may be told
// apart then.
bool momentsLimited(double pixels);
