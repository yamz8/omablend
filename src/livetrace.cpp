#include "livetrace.h"

#include <QMetaObject>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <iterator>
#include <mutex>
#include <thread>

#ifdef Q_OS_LINUX
#include <sys/resource.h>
#endif

#include "pathscene.h"
#include "pathsession.h"
#include "pathtrace.h"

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
} // namespace

// What the window's thread and the tracing one both see. The mutex is only
// ever held to read or change a few pointers, never while tracing.
struct LiveTrace::Shared {
    std::mutex mutex;
    std::condition_variable changed;
    std::shared_ptr<const PathTrace::SceneCopy> scene;
    LiveView view;
    bool run = false, quit = false;
    // Goes up with every change, hold and stop, which is how what is being
    // traced learns that nobody wants it any more.
    std::atomic<quint64> turn{0};
    std::thread thread;

    using Tell = std::function<void(quint64 turn, const QImage &picture, int samples, const QString &problem)>;
    void work(const Tell &tell);
};

namespace {
// The picture being worked on: which scene and view it is of, and how far it
// has come. It outlives a hold, and goes on if they are still the same.
struct Progress {
    std::shared_ptr<const PathTrace::SceneCopy> scene;
    LiveView view;
    int made = 0; // So many of the steps.
    // Whether the session looks from the view at the size of the next step.
    bool looking = false;
    // The last one made. The window drops one that comes just after a hold,
    // so it is told of again when work goes on.
    QImage picture;
    PathTrace::Session session{mostThreads};

    bool done() const { return made == stepCount; }
    void startOver() {
        made = 0;
        looking = false;
        picture = QImage();
    }
    // Traces up to the next picture. False when stopped.
    bool next(const PathTrace::Session::Stopped &stopped) {
        const Step &step = steps[made];
        if (!looking) {
            const auto side = [&](int pixels) { return (pixels + step.smaller - 1) / step.smaller; };
            session.look({view.position, view.rotation, view.fieldOfView, view.parallelHeight, view.blur, view.focus},
                         {side(view.size.width()), side(view.size.height())}, view.background, view.picture, view.halo, 1.0 / step.smaller);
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
            progress->scene.reset();
            progress->startOver();
            if (progress->session.setScene(*wanted, stale))
                progress->scene = wanted;
            else if (!stale())
                tell(now, {}, 0, progress->session.problem());
        }
        if (progress->scene) {
            if (progress->view != from) {
                progress->startOver();
                progress->view = from;
            }
            const auto show = [&] { tell(now, progress->picture, steps[progress->made - 1].samples(), {}); };
            if (!progress->picture.isNull())
                show();
            while (!stale() && !progress->done())
                if (progress->next(stale))
                    show();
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

void LiveTrace::setScene(const QVector<SceneObject> &shown, const Environment &environment, const std::function<void(PathTrace::SceneCopy *)> &particles) {
    PathTrace::SceneCopy copy = PathTrace::SceneCopy::of(shown, environment);
    if (particles)
        particles(&copy);
    auto scene = std::make_shared<const PathTrace::SceneCopy>(std::move(copy));
    // What the window tells of may be only a new name. The scene is changed
    // on this thread alone, so it can be read here with no lock.
    if (m_hasScene && m_problem.isEmpty() && m_shared->scene->looksLike(*scene))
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
            m_shared->work([this](quint64 turn, const QImage &picture, int samples, const QString &problem) {
                QMetaObject::invokeMethod(this, [this, turn, picture, samples, problem] { take(turn, picture, samples, problem); }, Qt::QueuedConnection);
            });
        });
    if (changed && had)
        emit pictureChanged();
    update();
}

// A picture has come. One of a scene or view from before is dropped, and so
// is one no better than what is there, after a hold with no change.
void LiveTrace::take(quint64 turn, const QImage &picture, int samples, const QString &problem) {
    if (turn != m_shared->turn)
        return;
    m_problem = problem;
    if (!picture.isNull() && (m_picture.isNull() || samples > m_samples || picture.width() > m_picture.width())) {
        m_picture = picture;
        m_samples = samples;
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
LiveTrace::State LiveTrace::state() const { return m_state; }
QString LiveTrace::problem() const { return m_problem; }
