#include "falljob.h"

#include <QThread>
#include <algorithm>
#include <new>
#include <tuple>

#include "clothpins.h"
#include "scenediff.h"
#include "scenemerge.h"
#include "sceneops.h"
#include "shownscene.h"

struct FallJob::Shared {
    std::atomic<bool> stopped = false;
    std::atomic<double> progress = 0;
    // As it was when it began, which the window goes on reading; and for the
    // thread the same in objects of its own, as one keeps what was worked out
    // from it and isn't to be read by two at once.
    SceneState before, own, after;
    Backend::Images images;
    QJsonArray results;
    QString error;
    QJsonObject trouble;
    bool ok = false;
};

namespace {
QHash<QString, const SceneObject *> byKey(const SceneState &state) {
    QHash<QString, const SceneObject *> found;
    for (const SceneObject &object : state.objects)
        found.insert(object.key, &object);
    return found;
}

QString parentKey(const SceneState &state, const SceneObject &object) {
    for (const SceneObject &one : state.objects)
        if (object.parent > 0 && one.id == object.parent)
            return one.key;
    return {};
}

// In whichever order they are kept, which says nothing.
bool sameTracks(QVector<Track> a, QVector<Track> b) {
    if (a.size() != b.size())
        return false;
    for (QVector<Track> *tracks : {&a, &b})
        std::sort(tracks->begin(), tracks->end(), [](const Track &one, const Track &other) { return std::tie(one.channel, one.number) < std::tie(other.channel, other.number); });
    return a == b;
}

// Whether it is, moves and is shaped the same, so that what falls falls alike.
bool goesAlike(const SceneState &aState, const SceneObject &a, const SceneState &bState, const SceneObject &b) {
    return a.position == b.position && a.rotation == b.rotation && a.scale == b.scale && a.kind == b.kind && sameTracks(a.tracks, b.tracks) && a.rig == b.rig && a.ground == b.ground
        && a.modifiers == b.modifiers && a.mesh == b.mesh && parentKey(aState, a) == parentKey(bState, b);
}

// All that says where one is, by its parents, what it follows and what its formulas
// read, and what says where those are.
QSet<QString> goesBy(const SceneState &state, const QHash<QString, const SceneObject *> &all, const QString &key) {
    QSet<QString> found;
    QStringList left{key};
    while (!left.isEmpty()) {
        const SceneObject *object = all.value(left.takeLast());
        if (!object)
            continue;
        QStringList next{parentKey(state, *object), object->rig.follow.path, object->rig.follow.behind, object->rig.reach.target, object->rig.reach.pole, object->rig.aim.target};
        for (const RigNumber &number : object->rig.numbers)
            if (number.read)
                next << number.read->object << number.read->other;
        for (const QString &one : std::as_const(next))
            if (!one.isEmpty() && one != key && !found.contains(one)) {
                found.insert(one);
                left << one;
            }
    }
    return found;
}

QStringList namesIn(const QJsonObject &op, const char *field) {
    QStringList keys;
    for (const QJsonValue &one : op.value(QLatin1String(field)).toArray())
        keys << one.toString().mid(1);
    return keys;
}
} // namespace

FallJob::FallJob(QObject *parent) : QObject(parent) {}

void FallJob::setScene(Backend *backend) {
    if (backend == m_backend)
        return;
    if (m_backend)
        m_backend->disconnect(this);
    stop();
    m_backend = backend;
    emit sceneChanged();
    if (!m_backend)
        return;
    connect(m_backend, &Backend::sceneTouched, this, &FallJob::followScene);
    connect(m_backend, &Backend::dragEnded, this, &FallJob::layIn, Qt::QueuedConnection);
    connect(m_backend, &Backend::editingChanged, this, &FallJob::layIn, Qt::QueuedConnection);
}

FallJob::~FallJob() {
    if (m_shared)
        m_shared->stopped = true;
    for (QThread *thread : std::as_const(m_threads)) {
        thread->disconnect(this);
        thread->wait();
        delete thread;
    }
}

void FallJob::setHeld(bool held) {
    if (held == m_held)
        return;
    m_held = held;
    emit heldChanged();
    // What let go of it may have more to say about the scene first.
    QMetaObject::invokeMethod(this, &FallJob::layIn, Qt::QueuedConnection);
}

bool FallJob::begin(const QVariantMap &choices) {
    if (m_state == "working" || m_state == "waiting")
        return false;
    m_choices = choices;
    const QString kind = choices.value("kind").toString();
    const QVector<SceneObject> &stored = m_backend->storedObjects();
    const auto keysOf = [&](const QVariant &ids) {
        QJsonArray keys;
        for (const QVariant &id : ids.toList())
            if (const int row = m_backend->rowOf(id.toInt()); row >= 0)
                keys << "#" + stored[row].key;
        return keys;
    };
    QJsonObject op{{"op", kind}, {"objects", keysOf(choices.value("ids"))}, {"made", choices.value("made").toString()}};
    if (op.value("objects").toArray().isEmpty())
        return false;
    const int from = choices.value("from", m_backend->firstFrame()).toInt();
    if (kind != "drape")
        op.insert("from", from), op.insert("to", choices.value("to", m_backend->lastFrame()).toInt());
    if (choices.contains("hits"))
        op.insert(kind == "simulate" ? "still" : "over", keysOf(choices.value("hits")));
    if (kind == "simulate")
        return start(op);
    if (choices.contains("detail"))
        op.insert("detail", choices.value("detail").toInt());
    const QVector3D wind = choices.value("wind").value<QVector3D>();
    if (kind == "cloth" && !wind.isNull())
        op.insert("wind", QJsonArray{wind.x(), wind.y(), wind.z()});
    const QVariant pins = choices.value("pins");
    // Asked for as text first, as a text can be made a list of too.
    const QString where = pins.typeId() == QMetaType::QString ? pins.toString() : QString();
    if (const QVariantList points = pins.toList(); where.isEmpty() && !points.isEmpty()) {
        op.insert("pins", QJsonArray::fromVariantList(points));
    } else if (!where.isEmpty()) {
        // Where each is held, as the scene is at the frame it begins at.
        const QVector<SceneObject> shown = shownScene(stored, kind == "drape" ? m_backend->firstFrame() : from);
        QJsonObject each;
        for (const QVariant &id : choices.value("ids").toList())
            if (const int row = m_backend->rowOf(id.toInt()); row >= 0 && shown[row].hasMesh())
                each.insert("#" + shown[row].key, where == "corners" ? cornerPins(shown[row]) : edgePins(shown[row]));
        if (!each.isEmpty())
            op.insert("pins", each);
    }
    return start(op);
}

bool FallJob::start(const QJsonObject &op) {
    if (m_state == "working" || m_state == "waiting" || m_backend->dragging())
        return false;
    m_op = op;
    m_shared = std::make_shared<Shared>();
    m_shared->before = SceneState::of(*m_backend);
    m_shared->own = m_shared->before;
    m_shared->own.objects = {};
    m_shared->own.objects.reserve(m_shared->before.objects.size());
    for (const SceneObject &object : std::as_const(m_shared->before.objects))
        m_shared->own.objects.append(SceneObject(object));
    m_shared->images = m_backend->images();
    m_scene = m_backend->sceneNumber();
    m_progress = 0;
    m_result.clear();
    m_trouble.clear();
    m_stale = false;
    m_state = "working";
    emit changed();
    emit progressChanged();
    const auto go = [this, shared = m_shared] {
        // Stopped while the copy was being kept.
        if (shared == m_shared && !shared->stopped)
            work();
    };
    m_before ? m_before(go) : go();
    return true;
}

void FallJob::work() {
    QThread *thread = QThread::create([shared = m_shared, op = m_op, step = onStep, job = this] {
        const auto going = [&](double share) {
            if (step)
                step(share);
            // The window hears of a hundredth at a time.
            if (share >= shared->progress + 0.01) {
                shared->progress = share;
                QMetaObject::invokeMethod(job, [job, shared] {
                    if (shared != job->m_shared)
                        return;
                    job->m_progress = shared->progress;
                    emit job->progressChanged();
                }, Qt::QueuedConnection);
            }
            return !shared->stopped;
        };
        try {
            Backend copy;
            copy.keepNoHistory();
            copy.startWith(shared->own, shared->images);
            shared->own = {};
            OpsWork work{going, {}};
            int failedAt = -1;
            shared->ok = applyOps(copy, {op}, &shared->results, &shared->error, &failedAt, &work);
            shared->trouble = work.trouble;
            if (shared->ok)
                shared->after = SceneState::of(copy);
        } catch (const std::bad_alloc &) {
            shared->ok = false;
            shared->error = "There wasn't enough memory for it.";
            shared->trouble = {{"kind", "memory"}};
        }
    });
    m_threads << thread;
    connect(thread, &QThread::finished, this, [this, thread, shared = m_shared] {
        m_threads.removeOne(thread);
        thread->deleteLater();
        if (shared == m_shared && !shared->stopped)
            finished();
    });
    thread->start(QThread::LowPriority);
}

void FallJob::finished() {
    if (!m_shared->ok) {
        m_trouble = m_shared->trouble.toVariantMap();
        m_trouble.insert("text", m_shared->error);
        leave("failed");
        return;
    }
    m_result = m_shared->results.at(0).toObject().toVariantMap();
    m_state = "waiting";
    layIn();
    if (m_state == "waiting")
        emit changed();
}

void FallJob::layIn() {
    if (m_state != "waiting" || m_held || m_backend->dragging() || m_backend->editing())
        return;
    const SceneState &before = m_shared->before, now = SceneState::of(*m_backend);
    SceneState &after = m_shared->after;
    const QHash<QString, const SceneObject *> was = byKey(before), is = byKey(now);
    // All that the operation did something to, a linked copy among them.
    QSet<QString> done;
    QStringList others;
    for (const SceneObject &object : std::as_const(after.objects)) {
        const SceneObject *first = was.value(object.key);
        if (first && first->sameContent(object) && first->meshId == object.meshId)
            continue;
        done.insert(object.key);
        const SceneObject *here = is.value(object.key);
        if (!first || !here || !goesAlike(before, *first, now, *here))
            others << object.name;
    }
    const QStringList asked = namesIn(m_op, "objects");
    for (const QString &key : asked)
        if (!done.contains(key) && was.contains(key) && (!is.contains(key) || !goesAlike(before, *was[key], now, *is[key])))
            others << was[key]->name;
    const auto drop = [&](const QStringList &names) {
        m_trouble = {{"kind", "changed"}, {"names", names}};
        leave("dropped");
    };
    if (!others.isEmpty())
        return drop(others);

    // What it lands on, or when it is.
    const QStringList chosen = namesIn(m_op, m_op.value("op") == "simulate" ? "still" : "over");
    m_stale = !(before.timing == now.timing);
    const auto lands = [&](const SceneObject &object) {
        return !done.contains(object.key) && !asked.contains(object.key) && object.hasMesh() && (chosen.isEmpty() ? object.visible : chosen.contains(object.key));
    };
    for (const SceneObject &object : now.objects)
        if (lands(object) && !was.contains(object.key))
            m_stale = true;
    // One hidden since is no longer landed on, and one shown since is.
    for (const SceneObject &object : before.objects)
        if (const SceneObject *here = is.value(object.key); (lands(object) || (here && lands(*here))) && (!here || lands(object) != lands(*here) || !goesAlike(before, object, now, *here)))
            m_stale = true;
    // Nor need it have been changed itself to be elsewhere now.
    for (const SceneObject &object : before.objects)
        if (lands(object) || done.contains(object.key))
            for (const QString &key : goesBy(before, was, object.key))
                if (!done.contains(key) && was.contains(key) && (!is.contains(key) || !goesAlike(before, *was[key], now, *is[key])))
                    m_stale = true;

    if (!done.isEmpty()) {
        MergeOptions options;
        options.only = done;
        MergeResult merged = mergeScenes(before, now, after, options);
        const QHash<QString, const SceneObject *> made = byKey(after);
        QStringList broken;
        for (SceneObject &object : merged.scene.objects) {
            if (!done.contains(object.key))
                continue;
            // The material given meanwhile, with the folds as round as they came.
            object.material.shading = made[object.key]->material.shading;
        }
        // Never a part of it: keys without their shapes, or one of two.
        const QHash<QString, const SceneObject *> laid = byKey(merged.scene);
        for (const QString &key : std::as_const(done))
            if (!laid.contains(key) || !goesAlike(merged.scene, *laid[key], after, *made[key]))
                broken << made[key]->name;
        if (!broken.isEmpty())
            return drop(broken);
        m_backend->takeWork(merged.scene);
    }
    leave("done");
}

void FallJob::leave(const QString &state) {
    m_state = state;
    m_shared.reset();
    emit changed();
}

void FallJob::stop() {
    if (!m_shared)
        return;
    m_shared->stopped = true;
    leave({});
}

bool FallJob::again() {
    if (m_op.isEmpty() || m_scene != m_backend->sceneNumber())
        return false;
    // From the choices, as where a cloth is held goes by where it is now.
    return m_choices.isEmpty() ? start(m_op) : begin(QVariantMap(m_choices));
}

void FallJob::dismiss() {
    if (m_state != "working" && m_state != "waiting")
        leave({});
}

// Another scene has none of what this was about.
void FallJob::followScene() {
    if (m_state.isEmpty() || m_scene == m_backend->sceneNumber())
        return;
    stop();
    leave({});
}
