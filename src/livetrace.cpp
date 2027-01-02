#include "livetrace.h"

#include <QMetaObject>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <functional>
#include <iterator>
#include <mutex>
#include <new>
#include <thread>

#ifdef Q_OS_LINUX
#include <sys/resource.h>
#endif

#include "pathmotion.h"
#include "pathscene.h"
#include "pathsession.h"
#include "pathtrace.h"
#include "shownscene.h"

namespace {
constexpr int wantedSamples = 256;
constexpr int mostThreads = 4;

// The pictures that are made, one after the other. At full size, cleaning one
// takes as long as three or four paths at each of its pixels do. So the first
// ones are small, where both are quick, and have the paths to look calm,
// which is worth more than being sharp but ragged. The second is scaled up
// here, as only the first is given smaller than the view.
struct Step {
    int smaller; // So many times narrower and lower.
    int paths;   // At each pixel, those of the step before of that size too.
    // What that is at each pixel of the view.
    int samples() const { return std::max(1, paths / (smaller * smaller)); }
};
constexpr Step steps[] = {{4, 4}, {2, 4}, {1, 4}, {1, 16}, {1, 64}, {1, wantedSamples}};
constexpr int stepCount = int(std::size(steps));
// So many of them are made of what stands still while it isn't known yet how it
// moves: more would only be thrown away. Blurred ones begin with the step at the
// view's own size, if there is one of that size already.
constexpr int mostSharp = stepCount - 1, fullSize = 2;
// How things go is taken up at once where it was found out in so many
// milliseconds: then tracing them takes about as long as without. But the first
// picture is broken off for it only as soon after it was begun. Where it took
// longer there is a sharp picture of the view's own size first, as soon as if
// nothing moved.
constexpr std::chrono::milliseconds quickly{100}, soon{20};
// How long it may take to find that all bends as it did. To begin anew takes far
// longer, and it is known at once where it doesn't.
constexpr std::chrono::milliseconds worthAsking{300};
// What may bend with more points than this takes longer to find out about, on
// every processor there is, and longer still to make trees of. So that waits until
// there is a picture at all, which would come later for it and is of the frame
// standing still anyway.
constexpr qsizetype manyPoints = 50000;

// A scene as the window told of it.
struct Given {
    PathTrace::SceneCopy scene;
    LiveMotion motion;
};
} // namespace

// What the window's thread and the tracing one both see. The mutex is only
// ever held to read or change a few pointers, never while tracing.
struct LiveTrace::Shared {
    std::mutex mutex;
    std::condition_variable changed;
    std::shared_ptr<const Given> scene;
    LiveView view;
    bool run = false, quit = false;
    // Goes up with every change, hold and stop, which is how what is being
    // traced learns that nobody wants it any more.
    std::atomic<quint64> turn{0};
    std::thread thread;

    using Tell = std::function<void(quint64 turn, const QImage &picture, int samples, bool blurred, const QString &problem)>;
    void work(const Tell &tell);
};

namespace {
// Finds out how the things of a scene go while the shutter is open, on a thread
// of its own. It has its own list of the objects, as they keep what is worked
// out of them, and its end is told through finished.
struct Following {
    std::shared_ptr<const Given> of;
    PathTrace::SceneCopy scene;
    PathTrace::Eye eye;
    PathTrace::BendMemory memory;
    std::chrono::steady_clock::duration took{};
    bool whole = false; // And not stopped on the way, or out of memory.
    bool bends = false; // Whether anything does.
    std::atomic<bool> done{false};
    std::thread thread;

    Following(std::shared_ptr<const Given> given, const std::function<bool()> &stopped, const std::function<void()> &finished) : of(std::move(given)), scene(of->scene) {
        thread = std::thread([this, stopped, finished] {
            const auto begun = std::chrono::steady_clock::now();
            try {
                const LiveMotion &motion = of->motion;
                PathTrace::addMotion(&scene, &eye, motion.stored, motion.camera, motion.frame, motion.shutter, PathTrace::mostBent, stopped, &memory);
                whole = !stopped();
            } catch (const std::bad_alloc &) {
                scene = of->scene, eye = {}, memory = {};
                whole = true;
            }
            bends = std::any_of(scene.bodies.cbegin(), scene.bodies.cend(), [](const auto &body) { return body.isBending(); });
            took = std::chrono::steady_clock::now() - begun;
            done = true;
            finished();
        });
    }
    ~Following() { thread.join(); }
};
bool movesThings(const PathTrace::SceneCopy &scene) {
    return std::any_of(scene.bodies.cbegin(), scene.bodies.cend(), [](const auto &body) { return !body.during.isEmpty() || body.isBending(); })
        || std::any_of(scene.lamps.cbegin(), scene.lamps.cend(), [](const auto &lamp) { return !lamp.during.isEmpty(); });
}
// How many points there are on what may bend.
qsizetype pointsToFollow(const Given &given) {
    const QVector<bool> animated = animatedRows(given.motion.stored);
    qsizetype points = 0;
    for (const PathTrace::SceneCopy::Body &body : given.scene.bodies)
        if (const int row = body.row; row >= 0 && row < animated.size()
            && ((body.strands && (animated[row] || hairSways(given.motion.stored[row]))) || !given.motion.stored[row].modifiers.isEmpty() || given.motion.stored[row].hasShapes()))
            points += body.strands ? qsizetype(body.strands->count) * body.strands->each : body.mesh.vertices.size();
    return points;
}

// The picture being worked on: which scene and view it is of, and how far it
// has come. It outlives a hold, and goes on if they are still the same.
struct Progress {
    std::shared_ptr<const Given> scene;
    LiveView view;
    // How its things go is known, and is in the session if any do; and the
    // camera at times while the shutter is open, with its own field of view.
    bool followed = false, moves = false;
    QVector<PathTrace::Eye> during;
    std::unique_ptr<Following> following;
    // How the things bend that the session has the trees of.
    std::shared_ptr<const PathTrace::KnownBends> known;
    bool many = false; // Whether it has manyPoints.
    std::chrono::steady_clock::time_point begun; // When it got the scene.
    int made = 0; // So many of the steps.
    // Whether the session looks from the view at the size of the next step.
    bool looking = false;
    // The last one made. The window drops one that comes just after a hold,
    // so it is told of again when work goes on.
    QImage picture;
    PathTrace::Session session{mostThreads};

    bool done() const { return followed && made == stepCount; }
    bool waits() const { return !followed && made >= mostSharp; }
    bool heard() const { return following && following->done; }
    // Whether what is being traced is to be broken off for it.
    bool breaksOff() const {
        if (!heard())
            return false;
        if (made > fullSize || !following->whole || following->of != scene)
            return true;
        return !(many && following->bends) && following->took < quickly && (made > 0 || std::chrono::steady_clock::now() - begun < soon);
    }
    void startOver() {
        made = 0;
        looking = false;
        picture = QImage();
    }
    PathTrace::Eye eye() const {
        PathTrace::Eye eye{view.position, view.rotation, view.fieldOfView, view.parallelHeight, view.blur, view.focus};
        eye.during = during;
        constexpr float half = float(M_PI) / 360;
        for (PathTrace::Eye &then : eye.during) {
            then.fieldOfView = std::atan(std::tan(then.fieldOfView * half) * view.around) / half;
            then.parallelHeight *= view.around;
        }
        return eye;
    }
    // Takes the session to a scene, standing still unless all that bends in it does
    // as it did in the one before. False when stopped, or when it can't be traced.
    bool begin(const std::shared_ptr<const Given> &next, const PathTrace::Session::Stopped &stopped) {
        scene.reset();
        startOver();
        followed = !next->motion.isSet(), moves = false;
        during.clear();
        if (known && !followed && beginAsKnown(*next, stopped)) {
            scene = next;
            return true;
        }
        if (stopped())
            return false;
        known.reset();
        if (!session.setScene(next->scene, stopped))
            return false;
        scene = next;
        many = !followed && pointsToFollow(*next) > manyPoints;
        begun = std::chrono::steady_clock::now();
        return true;
    }
    // Most edits are to something else than what bends. Then the trees of that are
    // right as they are, and the picture is blurred from the first. It is soon
    // known, or else it is left.
    bool beginAsKnown(const Given &next, const PathTrace::Session::Stopped &stopped) {
        const auto asked = std::chrono::steady_clock::now();
        const auto enough = [&] { return stopped() || std::chrono::steady_clock::now() - asked > worthAsking; };
        PathTrace::SceneCopy found = next.scene;
        PathTrace::Eye way;
        PathTrace::BendMemory memory{known, true, false};
        const LiveMotion &motion = next.motion;
        PathTrace::addMotion(&found, &way, motion.stored, motion.camera, motion.frame, motion.shutter, PathTrace::mostBent, enough, &memory);
        if (!memory.same || !memory.known || enough() || !session.holdsBends(found) || !session.setScene(found, stopped))
            return false;
        during = way.during;
        followed = true, moves = movesThings(found) || !during.isEmpty();
        return true;
    }
    // Takes what was found out about how the scene's things go, or has it found
    // out: only ever one at a time, so what was stopped ends first. False when
    // stopped, or when the scene can't be traced any more.
    bool follow(const PathTrace::Session::Stopped &stopped, const std::function<void()> &finished) {
        if (followed || (following && !following->done))
            return true;
        std::unique_ptr<Following> found = std::move(following);
        if (!found || !found->whole || found->of != scene) {
            if (many && made == 0)
                return true;
            following = std::make_unique<Following>(scene, stopped, finished);
            return true;
        }
        followed = true;
        const bool things = movesThings(found->scene);
        if (!things && found->eye.during.isEmpty())
            return true;
        const std::shared_ptr<const Given> of = scene;
        // The points at every time are the session's from here on, and gone
        // from here with what was found.
        known.reset();
        if (things && !session.takeScene(&found->scene, stopped)) {
            scene.reset();
            if (stopped()) {
                if (std::none_of(found->scene.bodies.cbegin(), found->scene.bodies.cend(), [](const auto &body) { return body.isSpent(); }))
                    following = std::move(found); // For the same scene from another place.
                return false;
            }
            if (!begin(of, stopped))
                return false;
            followed = true; // There is no memory for more than the frame.
            return true;
        }
        known = found->memory.known;
        during = found->eye.during;
        moves = true;
        const int from = std::min(made, fullSize);
        startOver();
        made = from;
        return true;
    }
    // Traces up to the next picture. False when stopped.
    bool next(const PathTrace::Session::Stopped &stopped) {
        const Step &step = steps[made];
        if (!looking) {
            const auto side = [&](int pixels) { return (pixels + step.smaller - 1) / step.smaller; };
            session.look(eye(), {side(view.size.width()), side(view.size.height())}, view.background, view.picture, view.halo, 1.0 / step.smaller);
            looking = true;
        }
        while (session.samples() < step.paths)
            if (!session.add(std::min({std::max(1, session.samples()), 16, step.paths - session.samples()}), stopped))
                return false;
        QImage image = session.picture(step.paths < wantedSamples, stopped);
        if (image.isNull())
            return false;
        if (made > 0 && image.size() != view.size)
            image = image.scaled(view.size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        picture = image;
        if (++made < stepCount)
            looking = steps[made].smaller == step.smaller;
        return true;
    }
};
} // namespace

void LiveTrace::Shared::work(const Tell &tell) {
#ifdef Q_OS_LINUX
    // Here it is this thread's own, and that of those it starts.
    setpriority(PRIO_PROCESS, 0, 19);
#endif
    std::unique_ptr<Progress> progress;
    std::unique_lock lock(mutex);
    while (!quit) {
        const quint64 now = turn;
        const auto stale = [&] { return turn != now; };
        if (!run) {
            if (!scene && progress) {
                // Stopped: its memory goes, without the window waiting.
                lock.unlock();
                progress.reset();
                lock.lock();
                continue;
            }
            changed.wait(lock, stale);
            continue;
        }
        if (changed.wait_for(lock, std::chrono::milliseconds(startDelay), stale))
            continue;
        const auto wanted = scene;
        const LiveView from = view;
        lock.unlock();

        if (!progress)
            progress = std::make_unique<Progress>();
        if (progress->scene != wanted) {
            if (!progress->begin(wanted, stale) && !stale())
                tell(now, {}, 0, false, progress->session.problem());
        }
        if (progress->scene) {
            if (progress->view != from) {
                progress->startOver();
                progress->view = from;
            }
            const auto show = [&] { tell(now, progress->picture, steps[progress->made - 1].samples(), progress->moves, {}); };
            if (!progress->picture.isNull())
                show();
            while (!stale() && !progress->done()) {
                const auto finished = [this] {
                    // Taken so that it can't fall between the look and the wait.
                    { std::lock_guard heard(mutex); }
                    changed.notify_all();
                };
                if (progress->heard() && !progress->breaksOff()) {
                    if (progress->next(stale))
                        show();
                    continue;
                }
                if (!progress->follow([this, now] { return turn != now; }, finished)) {
                    if (!stale())
                        tell(now, {}, 0, false, progress->session.problem());
                    break;
                }
                if (progress->waits()) {
                    lock.lock();
                    changed.wait(lock, [&] { return stale() || progress->heard(); });
                    lock.unlock();
                } else if (!progress->done() && progress->next([&] { return stale() || progress->breaksOff(); })) {
                    show();
                }
            }
            if (progress->done())
                progress->session.rest();
        }
        lock.lock();
        changed.wait(lock, stale);
    }
}

LiveTrace::LiveTrace(QObject *parent) : QObject(parent), m_shared(std::make_shared<Shared>()) {}

LiveTrace::~LiveTrace() {
    {
        std::lock_guard lock(m_shared->mutex);
        m_shared->quit = true;
        ++m_shared->turn;
    }
    m_shared->changed.notify_all();
    if (m_shared->thread.joinable())
        m_shared->thread.join();
}

bool LiveTrace::available() { return PathTrace::available(); }

void LiveTrace::setScene(const QVector<SceneObject> &shown, const Environment &environment, const std::function<void(PathTrace::SceneCopy *)> &particles, LiveMotion motion) {
    PathTrace::SceneCopy copy = PathTrace::SceneCopy::of(shown, environment);
    if (particles)
        particles(&copy);
    if (!motion.isSet())
        motion = {};
    motion.stored.detach(); // An object keeps its mesh as it is made, with no lock.
    auto scene = std::make_shared<const Given>(Given{std::move(copy), std::move(motion)});
    // What the window tells of may be only a new name. The scene is changed
    // on this thread alone, so it can be read here with no lock.
    if (m_hasScene && m_problem.isEmpty() && m_shared->scene->scene.looksLike(scene->scene) && m_shared->scene->motion == scene->motion)
        return;
    {
        std::lock_guard lock(m_shared->mutex);
        m_shared->scene.swap(scene);
    }
    m_hasScene = true;
    restart(true);
}

void LiveTrace::setView(const LiveView &view) {
    if (view == m_view)
        return;
    m_view = view;
    restart(true);
}

void LiveTrace::hold() {
    if (m_held)
        return;
    m_held = true;
    restart(false);
}

void LiveTrace::resume() {
    if (!m_held)
        return;
    m_held = false;
    restart(false);
}

void LiveTrace::stop() {
    {
        std::lock_guard lock(m_shared->mutex);
        m_shared->scene.reset();
    }
    m_hasScene = false;
    m_held = false;
    restart(true);
}

// Has the tracing thread look again at what there is to do. A change makes
// what was traced a picture of something else.
void LiveTrace::restart(bool changed) {
    const bool had = !m_picture.isNull();
    if (changed) {
        m_picture = QImage();
        m_samples = 0;
        m_blurred = false;
        m_problem.clear();
    }
    const bool run = available() && m_hasScene && !m_held && !m_view.size.isEmpty() && m_problem.isEmpty() && m_samples < wantedSamples;
    {
        std::lock_guard lock(m_shared->mutex);
        ++m_shared->turn;
        m_shared->view = m_view;
        m_shared->run = run;
    }
    m_shared->changed.notify_all();
    if (run && !m_shared->thread.joinable())
        m_shared->thread = std::thread([this] {
            // This is there for as long as the thread is: see ~LiveTrace().
            m_shared->work([this](quint64 turn, const QImage &picture, int samples, bool blurred, const QString &problem) {
                QMetaObject::invokeMethod(this, [this, turn, picture, samples, blurred, problem] { take(turn, picture, samples, blurred, problem); }, Qt::QueuedConnection);
            });
        });
    if (changed && had)
        emit pictureChanged();
    update();
}

// A picture has come. One of a scene or view from before is dropped, and so
// is one no better than what is there, after a hold with no change. A blurred
// one is better than any sharp one.
void LiveTrace::take(quint64 turn, const QImage &picture, int samples, bool blurred, const QString &problem) {
    if (turn != m_shared->turn)
        return;
    m_problem = problem;
    if (!picture.isNull() && (m_picture.isNull() || (blurred != m_blurred ? blurred : samples > m_samples || picture.width() > m_picture.width()))) {
        m_picture = picture;
        m_samples = samples;
        m_blurred = blurred;
        emit pictureChanged();
    }
    update();
}

void LiveTrace::update() {
    const State now = !m_problem.isEmpty()                             ? Failed
        : !available() || !m_hasScene || m_view.size.isEmpty()         ? Off
        : m_held                                                       ? Held
        : m_picture.isNull()                                           ? Preparing
        : m_samples < wantedSamples                                    ? Refining
                                                                       : Done;
    if (now == m_state)
        return;
    m_state = now;
    emit stateChanged();
}

QImage LiveTrace::picture() const { return m_picture; }
int LiveTrace::samples() const { return m_samples; }
int LiveTrace::wanted() const { return wantedSamples; }
bool LiveTrace::blurred() const { return m_blurred; }
LiveTrace::State LiveTrace::state() const { return m_state; }
QString LiveTrace::problem() const { return m_problem; }
