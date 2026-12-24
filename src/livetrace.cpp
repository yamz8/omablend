#include "livetrace.h"

#include <QMetaObject>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

#ifdef Q_OS_LINUX
#include <sys/resource.h>
#endif

#include "pathscene.h"
#include "pathtrace.h"

namespace {
constexpr int wantedSamples = 256;
constexpr int mostThreads = 4;
constexpr int coarseness = 4; // The first picture is this many times smaller.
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
};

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

void LiveTrace::setScene(const QVector<SceneObject> &shown, const Environment &environment) {
    auto scene = std::make_shared<const PathTrace::SceneCopy>(PathTrace::SceneCopy::of(shown, environment));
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
        m_shared->thread = std::thread([this, shared = m_shared.get()] {
#ifdef Q_OS_LINUX
            // Here it is this thread's own, and that of those it starts.
            setpriority(PRIO_PROCESS, 0, 19);
#endif
            std::unique_lock lock(shared->mutex);
            while (!shared->quit) {
                const quint64 turn = shared->turn;
                const auto stale = [&] { return shared->turn != turn; };
                if (!shared->run) {
                    shared->changed.wait(lock, stale);
                    continue;
                }
                if (shared->changed.wait_for(lock, std::chrono::milliseconds(startDelay), stale))
                    continue;
                const auto scene = shared->scene;
                const LiveView view = shared->view;
                lock.unlock();

                const PathTrace::Eye eye{view.position, view.rotation, view.fieldOfView, view.blur, view.focus};
                PathTrace::Settings settings;
                settings.background = view.background;
                settings.transparent = view.background.alpha() < 255;
                settings.threads = mostThreads;
                settings.stopped = stale;
                for (int step = 0, samples = 1; samples <= wantedSamples && !stale(); samples *= step++ ? 4 : 1) {
                    const int smaller = step ? 1 : coarseness;
                    settings.size = {(view.size.width() + smaller - 1) / smaller, (view.size.height() + smaller - 1) / smaller};
                    settings.samples = samples;
                    PathTrace::Result result = PathTrace::render(*scene, eye, settings);
                    if (stale())
                        break;
                    const QImage picture = result.image.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
                    QMetaObject::invokeMethod(
                        this, [this, turn, picture, samples, problem = result.problem] { take(turn, picture, samples, problem); },
                        Qt::QueuedConnection);
                    if (!result.problem.isEmpty())
                        break;
                }
                lock.lock();
                shared->changed.wait(lock, stale);
            }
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
