#include "motionlens.h"

#include <QHash>
#include <QJsonObject>
#include <QSet>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <optional>

#include "depthoffield.h"
#include "describeparts.h"
#include "modifiers.h"
#include "picking.h"
#include "rig.h"
#include "shownscene.h"

using describing::clean;

namespace {

// Nearer the eye than this nothing is drawn.
constexpr double nearest = 0.01;

struct LensChannel {
    const char *name;
    Channel channel;
    float Pose::*value;
};
const LensChannel channels[] = {{"fov", Channel::FieldOfView, &Pose::fieldOfView},
                                {"height", Channel::Height, &Pose::parallelHeight},
                                {"focus", Channel::Focus, &Pose::focus},
                                {"blur", Channel::Blur, &Pose::blur}};

QString num(double value) { return QString::number(value, 'g', 3); }
QString percent(double share) { return QString::number(100 * share, 'g', 2) + '%'; }

// How large things are in the picture, as a power, so that the same step is as
// much of a zoom wherever it begins.
double zoomOf(const Pose &pose) {
    const double wide = pose.parallelHeight > 0 ? double(pose.parallelHeight) : 2 * std::tan(qDegreesToRadians(double(pose.fieldOfView)) / 2);
    return -std::log(std::max(wide, 1e-6));
}

bool heldBefore(const SceneObject &camera, std::initializer_list<Channel> which, int frame) {
    for (const Channel channel : which)
        if (const Track *track = trackFor(camera.tracks, channel))
            for (qsizetype k = 1; k < track->keys.size(); ++k)
                if (track->keys[k].frame == frame && track->keys[k - 1].ease == Ease::Constant)
                    return true;
    return false;
}

struct Extent {
    int row = -1;
    double middle = 0, near = 0, far = 0;
    bool inPicture = false;
    // A floor is at every distance, and its being sharp somewhere says nothing.
    bool compact() const { return far - near < 0.5 * middle; }
};

// How far along the view an object is, at its middle and at its ends.
std::optional<Extent> extentOf(const SceneObject &camera, const SceneObject &object, int row) {
    Extent extent;
    extent.row = row;
    QVector3D middle = object.position;
    extent.near = std::numeric_limits<double>::infinity(), extent.far = -extent.near;
    if (object.hasMesh()) {
        const PolyMesh mesh = evaluatedMesh(object);
        if (mesh.vertices.isEmpty())
            return std::nullopt;
        const QMatrix4x4 place = objectTransform(object);
        describing::Box box;
        for (const QVector3D &vertex : mesh.vertices) {
            const QVector3D at = place.map(vertex);
            box.add(at);
            const double depth = depthAlong(camera, at);
            extent.near = std::min(extent.near, depth), extent.far = std::max(extent.far, depth);
        }
        middle = box.center();
    }
    extent.middle = depthAlong(camera, middle);
    if (!object.hasMesh())
        extent.near = extent.far = extent.middle;
    const QVector3D seen = QQuaternion::fromEulerAngles(camera.rotation).inverted().rotatedVector(middle - camera.position);
    const double half = camera.parallelHeight > 0 ? 0.5 * double(camera.parallelHeight) : std::tan(qDegreesToRadians(double(camera.fieldOfView)) / 2) * extent.middle;
    // As wide as most pictures are.
    extent.inPicture = extent.middle > nearest && std::abs(double(seen.y())) < half && std::abs(double(seen.x())) < 1.78 * half;
    return extent;
}

struct Look {
    int frame = 0;
    bool sharp = false;     // What it looks at is.
    bool elsewhere = false; // Something else that is seen is.
    bool anything = false;  // There is something to see at all.
    double focus = 0, circle = 0, depth = 0;
    double blur = 0;
    int subject = -1;
};

// The nearest thing in the middle of the picture, and how far off it is.
std::pair<int, double> inTheMiddle(const QVector<SceneObject> &shown, const SceneObject &camera) {
    const Ray ray{camera.position, QQuaternion::fromEulerAngles(camera.rotation).rotatedVector({0, 0, -1})};
    std::pair<int, double> found{-1, 0};
    for (int row = 0; row < shown.size(); ++row) {
        if (!shown[row].hasMesh() || !shown[row].visible || shown[row].mesh.isEmpty())
            continue;
        if (const double away = double(rayHitsObject(ray, shown[row])); away > nearest && (found.first < 0 || away < found.second))
            found = {row, away};
    }
    return found;
}

} // namespace

LensSeen lensSeen(const QVector<SceneObject> &stored, int first, int last, int fps) {
    LensSeen seen;
    QVector<int> cameras;
    bool blurs = false;
    for (int row = 0; row < stored.size(); ++row)
        if (stored[row].isCamera()) {
            cameras << row;
            const Track *blur = trackFor(stored[row].tracks, Channel::Blur);
            blurs |= stored[row].blur > 0 || (blur && !blur->keys.isEmpty()) || !stored[row].rig.drives.isEmpty();
        }
    const int count = last - first + 1;
    if (cameras.isEmpty() || count < 2)
        return seen;

    // Which camera each frame is seen from, and how each camera's lens is.
    int still = -1;
    for (int row : std::as_const(cameras))
        if (stored[row].activeCamera)
            still = row;
    QVector<int> from(count);
    QHash<int, QVector<Pose>> lens;
    for (int i = 0; i < count; ++i) {
        const int cut = cameraAt(stored, first + i);
        from[i] = cut >= 0 ? cut : still;
        const QVector<Pose> poses = shownPoses(stored, first + i);
        for (int row : std::as_const(cameras))
            lens[row] << poses[row];
    }

    for (int row : std::as_const(cameras)) {
        const QVector<Pose> &poses = std::as_const(lens)[row];
        const SceneObject &camera = stored[row];
        QJsonObject entry{{"index", row}, {"name", camera.name}, {"id", camera.key}};
        bool changes = false;
        for (const LensChannel &one : channels) {
            int begins = -1, ends = -1, fastestAt = first;
            double fastest = 0;
            for (int i = 1; i < count; ++i) {
                const double step = std::abs(double(poses[i].*one.value - poses[i - 1].*one.value));
                if (step <= 1e-5 * std::max(1e-3, std::abs(double(poses[i].*one.value))))
                    continue;
                begins = begins < 0 ? first + i - 1 : begins, ends = first + i;
                if (step > fastest * (1 + 1e-6))
                    fastest = step, fastestAt = first + i;
            }
            if (begins < 0)
                continue;
            changes = true;
            entry.insert(QLatin1String(one.name), QJsonObject{{"frames", QJsonArray{begins, ends}},
                                                              {"from", describing::typed(poses.first().*one.value)},
                                                              {"to", describing::typed(poses.last().*one.value)},
                                                              {"fastest", QJsonObject{{"perFrame", clean(fastest)}, {"frame", fastestAt}}}});
        }
        if (changes)
            seen.moves << entry;
        if (!changes)
            continue;

        // Another zoom or focus from one frame to the next, among steps that are
        // small. Only where this is the camera looked through at both.
        const auto jumps = [&](const char *code, std::initializer_list<Channel> which, double least, const std::function<double(int)> &stepAt, const std::function<QString(int)> &says) {
            LensFault fault{row, "jumps", code, 0, 0, 0, 0, 0, {}, "give it more frames, or the key before it the ease constant when it is meant"};
            const auto step = [&](int i) { return i < 1 || i >= count ? 0.0 : stepAt(i); };
            for (int i = 1; i < count; ++i) {
                const double size = std::abs(step(i));
                if (size < least || from[i] != row || from[i - 1] != row || heldBefore(camera, which, first + i))
                    continue;
                // There and back again is one jump, told at the first of its steps.
                const bool back = std::abs(step(i) + step(i + 1)) < 0.4 * size;
                const double around = std::max(std::abs(step(i - 1)), std::abs(step(back ? i + 2 : i + 1)));
                if (size < 3 * around)
                    continue;
                if (size > fault.amount) {
                    fault.amount = size, fault.worst = first + i;
                    fault.text = says(i) + (back ? " and back" : "");
                }
                fault.from = fault.from ? fault.from : first + i, fault.to = first + i;
                i += back;
            }
            if (!fault.text.isEmpty()) {
                fault.weight = 50 + 35 * std::min(1.0, fault.amount / (10 * least));
                seen.faults << fault;
            }
        };
        jumps("zoom", {Channel::FieldOfView, Channel::Height}, 0.05, [&](int i) { return zoomOf(poses[i]) - zoomOf(poses[i - 1]); }, [&](int i) {
            const double times = std::exp(zoomOf(poses[i]) - zoomOf(poses[i - 1]));
            const bool level = poses[i].parallelHeight > 0;
            return QString("zooms %1 %2 times from one frame to the next, %3 %4 to %5 at %6").arg(times > 1 ? "in" : "out", num(times > 1 ? times : 1 / times), level ? "height" : "fov",
                       num(double(level ? poses[i - 1].parallelHeight : poses[i - 1].fieldOfView)), num(double(level ? poses[i].parallelHeight : poses[i].fieldOfView))).arg(first + i);
        });
        // A focus of 0 is what is in the middle, wherever that is.
        const auto refocus = [&](int i) {
            if (poses[i].blur <= 0 || poses[i].focus <= 0 || poses[i - 1].focus <= 0)
                return 0.0;
            SceneObject then = camera;
            then.fieldOfView = poses[i].fieldOfView, then.parallelHeight = poses[i].parallelHeight, then.blur = poses[i].blur;
            return std::copysign(circleOfConfusion(then, double(poses[i].focus), double(poses[i - 1].focus)), double(poses[i].focus - poses[i - 1].focus));
        };
        jumps("focus", {Channel::Focus}, focusedCircle, refocus, [&](int i) {
            return QString("focuses elsewhere from one frame to the next, %1 to %2 at %3").arg(num(double(poses[i - 1].focus)), num(double(poses[i].focus))).arg(first + i);
        });
    }

    if (!blurs)
        return seen;
    // What is sharp takes the shapes themselves, so of many or large ones fewer
    // frames are looked at. The same few on any computer.
    qint64 points = 1;
    for (const SceneObject &object : stored)
        points += object.mesh.vertices.size();
    const int most = int(std::clamp<qint64>(30000000 / points, 12, 160));
    seen.every = (count + most - 1) / most;
    QVector<QVector<Look>> shots;
    QHash<QString, int> rowOf;
    for (int row = 0; row < stored.size(); ++row)
        rowOf.insert(stored[row].key, row);
    int begun = -2;
    QVector<int> of;                 // The camera of each shot.
    QVector<QSet<int>> had;          // What it had in its middle,
    QVector<QVector<QSet<int>>> all; // and what else was sharp in each look.
    for (int i = 0; i < count; ++i) {
        // A shot is as long as one camera is looked through.
        const bool fresh = from[i] != begun;
        begun = from[i];
        if (fresh)
            shots << QVector<Look>(), of << from[i], had << QSet<int>(), all << QVector<QSet<int>>();
        if (from[i] < 0 || i % seen.every)
            continue;
        const Pose &pose = std::as_const(lens)[from[i]][i];
        // Without a focus of its own it is on what is in the middle.
        if (pose.blur <= 0 || pose.focus <= 0)
            continue;
        const QVector<SceneObject> shown = shownScene(stored, first + i);
        const SceneObject &camera = shown[from[i]];
        Look look;
        look.frame = first + i, look.focus = double(camera.focus), look.blur = double(camera.blur);
        const auto circle = [&](double depth) { return circleOfConfusion(camera, look.focus, std::max(depth, nearest)); };
        const auto [middle, away] = inTheMiddle(shown, camera);
        if (middle >= 0) {
            had.last() << middle;
            look.subject = middle, look.depth = away, look.circle = circle(away);
            look.sharp = look.circle < focusedCircle;
        }
        QSet<int> sharp;
        for (int row = 0; row < shown.size(); ++row) {
            const bool aimed = camera.rig.aim.isSet() && rowOf.value(camera.rig.aim.target, -1) == row;
            if (row == from[i] || !(aimed || (shown[row].hasMesh() && shown[row].visible)))
                continue;
            const auto extent = extentOf(camera, shown[row], row);
            if (!extent)
                continue;
            look.anything |= extent->inPicture;
            const bool on = circle(extent->middle) < focusedCircle || (extent->compact() && extent->near <= look.focus && extent->far >= look.focus);
            if (aimed && extent->middle > nearest) {
                look.subject = row, look.depth = extent->middle, look.circle = circle(extent->middle);
                look.sharp |= on;
            } else if (on && extent->inPicture && extent->compact()) {
                sharp << row;
            }
        }
        shots.last() << look;
        all.last() << sharp;
    }

    for (int shot = 0; shot < shots.size(); ++shot) {
        QVector<Look> &looks = shots[shot];
        for (int i = 0; i < looks.size(); ++i) {
            looks[i].sharp |= std::as_const(all)[shot][i].intersects(had[shot]);
            looks[i].elsewhere = !std::as_const(all)[shot][i].isEmpty();
        }
        // The focus as it was when what is looked at was last sharp, or else is
        // next. Where it never is, the shot is of something else.
        const auto wentElsewhere = [&](int at) {
            for (int way : {-1, 1})
                for (int i = at + way; i >= 0 && i < looks.size(); i += way)
                    if (std::as_const(looks)[i].sharp)
                        return std::abs(std::as_const(looks)[i].focus - std::as_const(looks)[at].focus) > 0.05 * std::as_const(looks)[at].focus;
            return true;
        };
        const auto soft = [&](int at) {
            const Look &look = std::as_const(looks)[at];
            return !look.sharp && look.anything && !(look.elsewhere && wentElsewhere(at));
        };
        for (int i = 0; i < looks.size();) {
            if (!soft(i)) {
                ++i;
                continue;
            }
            const int begins = i;
            int worst = i, moving = 0;
            while (i < looks.size() && soft(i)) {
                if (looks[i].circle > looks[worst].circle)
                    worst = i;
                moving += i > 0 && (std::abs(looks[i].focus - looks[i - 1].focus) > 1e-4 * looks[i].focus || std::abs(looks[i].blur - looks[i - 1].blur) > 1e-4 * looks[i].blur);
                ++i;
            }
            // Half a second is a moment, and where the lens is on its way from one
            // thing to the next, or in or out of a blur, three seconds are.
            const Look &bad = std::as_const(looks)[worst];
            const int length = looks[i - 1].frame - looks[begins].frame + seen.every;
            const double seconds = 2 * moving > i - begins ? 3 : 0.5;
            if (length < seconds * fps)
                continue;
            LensFault fault{of[shot], "focus", "leaves", looks[begins].frame, looks[i - 1].frame, bad.frame, bad.circle, 0, {}, {}};
            fault.weight = 44 + 30 * std::min(1.0, bad.circle / 0.1);
            if (bad.subject >= 0) {
                fault.text = stored[bad.subject].name
                             + QString(" [%1] is what it looks at, and is blurred over %2 of the picture's height at %3: it is %4 ahead and the focus at %5")
                                   .arg(bad.subject).arg(percent(bad.circle)).arg(bad.frame).arg(num(bad.depth), num(bad.focus));
                fault.mend = QString("key focus along with it, %1 at %2, or give less blur").arg(num(bad.depth)).arg(bad.frame);
            } else {
                fault.text = QString("nothing it sees is sharp, with the focus at %1 at %2").arg(num(bad.focus)).arg(bad.frame);
                fault.mend = "focus on what the shot is of, or give less blur";
            }
            seen.faults << fault;
        }
    }
    return seen;
}
