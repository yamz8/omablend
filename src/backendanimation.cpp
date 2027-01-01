#include "backendparts.h"

#include <QJsonDocument>
#include <QPointF>
#include <QQmlEngine>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

#include "backend.h"
#include "cuts.h"
#include "depthoffield.h"
#include "meshes.h"
#include "particlescene.h"
#include "sceneimage.h"
#include "shownscene.h"

// Backend's animation: the frame, playback and keys.

using namespace backendparts;

// Animation: what the views are told of, the keys, the frame and playback.

// Tells the views of every object whose shown pose, material or visibility
// differs from what they were last told: after a frame changes, and after
// any change to the scene, which may move objects it didn't touch (those a
// keyed parent carries). Only the roles a track drives, a run of rows at a
// time, and the mesh only where the frame makes another of it. With nothing animated before or after, the
// views have heard of every change from changed(), and nothing is done.
void Backend::syncShown() {
    const QVector<SceneObject> &shown = objects();
    if (!m_announcedValid && m_shownIsStored)
        return;
    if (m_announcedValid && m_announcedAll)
        return;
    const QVector<SceneObject> &told = m_announcedValid ? m_announced : m_objects;
    // Rows that came or went were told of as they did; the rest are matched
    // by id, which is quick when nothing moved.
    bool aligned = told.size() == shown.size();
    for (qsizetype row = 0; aligned && row < shown.size(); ++row)
        aligned = told[row].id == shown[row].id;
    QHash<int, int> toldRow;
    if (!aligned)
        for (int row = 0; row < told.size(); ++row)
            toldRow.insert(told[row].id, row);
    QList<int> rows, cut;
    for (int row = 0; row < shown.size(); ++row) {
        const int at = aligned ? row : toldRow.value(shown[row].id, -1);
        if (at >= 0 && !sameShown(told[at], shown[row]))
            rows << row;
        // One joined to it wears its own colour while they look alike.
        const bool recoloured = at >= 0 && told[at].color != shown[row].color
            && std::any_of(shown[row].modifiers.cbegin(), shown[row].modifiers.cend(), [](const Modifier &m) { return m.bringsLooks(); });
        if (at >= 0 && (recoloured || !sameMade(told[at], shown[row])))
            cut << row;
    }
    // Kept before telling anyone, as what they do on hearing may ask again.
    const QVector<SceneObject> now = shown;
    const bool animatedNow = !m_shownIsStored;
    m_announced = animatedNow ? now : QVector<SceneObject>();
    m_announcedValid = animatedNow;
    m_announcedAll = true;
    if (rows.isEmpty() && cut.isEmpty())
        return;
    bool active = false;
    m_announcing = true;
    // What cuts these moved as the frame did, or they did.
    for (int row : std::as_const(cut)) {
        emit dataChanged(index(row), index(row), {MeshRole, PartsRole, ShadingRole});
        active |= row < count() && m_objects[row].id == m_selectedId;
    }
    for (qsizetype i = 0; i < rows.size();) {
        qsizetype j = i;
        while (j + 1 < rows.size() && rows[j + 1] == rows[j] + 1)
            ++j;
        emit dataChanged(index(rows[i]), index(rows[j]), shownRoles);
        for (qsizetype k = i; k <= j; ++k)
            active |= rows[k] < count() && m_objects[rows[k]].id == m_selectedId;
        i = j + 1;
    }
    m_announcing = false;
    if (active)
        emit selectedChanged();
}

// After the model is reset the views read every object afresh, so that is
// what they were last told.
void Backend::resetAnnounced() {
    m_shownValid = false;
    const QVector<SceneObject> &shown = objects();
    m_announcedValid = !m_shownIsStored;
    m_announced = m_announcedValid ? shown : QVector<SceneObject>();
}

bool Backend::animated() const { return known().animated(); }

// Works out the timeline's keys and the active object's channels again,
// telling of them only when the tracks, the selection or the frame moved.
void Backend::updateKeys() {
    if (m_batch)
        return;
    // A drag of what isn't keyed changes no keys.
    if (m_keysSeen && !m_dragIds.isEmpty() && !m_pendingDrag && m_frame == m_seenFrame && m_selected == m_seenSelected
        && m_selectedId == m_seenActive)
        return;
    QVector<QVector<Track>> tracks;
    tracks.reserve(m_objects.size());
    for (const SceneObject &object : std::as_const(m_objects))
        tracks << object.tracks;
    const bool keysMoved = !m_keysSeen || tracks != m_seenTracks || m_selected != m_seenSelected
                        || m_selectedId != m_seenActive;
    if (keysMoved) {
        m_keysSeen = true;
        m_seenTracks = tracks;
        m_seenSelected = m_selected;
        m_seenActive = m_selectedId;
        QVector<int> mine, others;
        for (const SceneObject &object : std::as_const(m_objects))
            (m_selected.contains(object.id) ? mine : others) += ::keyFrames(object.tracks);
        auto tidy = [](QVector<int> frames) {
            std::sort(frames.begin(), frames.end());
            frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
            return frames;
        };
        mine = tidy(mine);
        others = tidy(others);
        others.removeIf([&](int frame) { return std::binary_search(mine.cbegin(), mine.cend(), frame); });
        m_keyFrames = mine;
        m_otherKeyFrames = others;
        emit keysChanged();
    }
    if (!keysMoved && m_frame == m_seenFrame)
        return;
    m_seenFrame = m_frame;
    bool keyed = false;
    QVariantMap channels;
    for (const SceneObject &object : std::as_const(m_objects)) {
        if (!m_selected.contains(object.id))
            continue;
        for (const Track &track : object.tracks)
            keyed |= hasKey(object.tracks, track.of(), m_frame);
        if (object.id != m_selectedId)
            continue;
        QVector<Keyed> all;
        for (int c = int(Channel::Position); c <= int(Channel::Along); ++c)
            all << Channel(c);
        for (auto it = object.rig.numbers.cbegin(); it != object.rig.numbers.cend(); ++it)
            all << Keyed(Channel::Number, it.key());
        for (const ShapeKey &shape : object.mesh.shapes)
            all << Keyed(Channel::Shape, shape.name);
        for (const Keyed &channel : std::as_const(all)) {
            if (!canKey(object, channel) || (channel == Channel::Along && !object.rig.follow.isSet()))
                continue;
            const bool track = trackFor(object.tracks, channel);
            channels.insert(keyedName(channel), hasKey(object.tracks, channel, m_frame) ? QStringLiteral("keyed")
                                                  : track                                   ? QStringLiteral("animated")
                                                                                            : QString());
        }
    }
    if (keyed == m_keyedAtFrame && channels == m_channelKeys)
        return;
    m_keyedAtFrame = keyed;
    m_channelKeys = channels;
    emit frameKeysChanged();
}

void Backend::setCurrentFrame(int frame) {
    frame = std::clamp(frame, Timing::minFrame, Timing::maxFrame);
    if (frame == m_frame)
        return;
    showFrame(frame);
    // Moved by hand while playing, playback goes on from here.
    if (m_playing)
        anchorPlayback();
}

// Shows another frame: nothing stored changes, so there is no step and the
// scene is no more or less saved than it was.
void Backend::showFrame(int frame) {
    if (frame == m_frame)
        return;
    // A drag was made at its own frame; it ends there as its own step.
    finishDrag();
    m_frame = frame;
    m_shownValid = false;
    syncShown();
    updateStudioKey();
    emit currentFrameChanged();
    updateKeys();
}

void Backend::showMoment(const QVector<SceneObject> &shown, double ahead) {
    if (!m_inMoment) {
        finishDrag();
        m_shownAtFrame = objects();
        m_inMoment = true;
    }
    m_momentAhead = ahead;
    m_shown = shown;
    m_shownValid = true;
    m_shownIsStored = false;
    m_announcedAll = false;
    syncShown();
    emit momentChanged();
}

QObject *Backend::renderScene() {
    if (!(m_render.shutter > 0) || !(isAnimated(m_objects) || hasParticles(m_objects) || hairSways(m_objects))) {
        // QML takes ownership of objects returned by an invokable unless
        // told otherwise. The window's scene lives on the stack in main().
        QQmlEngine::setObjectOwnership(this, QQmlEngine::CppOwnership);
        return this;
    }
    m_renderCopies.push_back(std::make_unique<Backend>());
    Backend *copy = m_renderCopies.back().get();
    copy->startFrom(*this);
    copy->setCurrentFrame(m_frame);
    copy->lookFrom(m_lookFrom);
    QQmlEngine::setObjectOwnership(copy, QQmlEngine::CppOwnership);
    return copy;
}

void Backend::endRenderScene(QObject *scene) {
    // Whoever still shows it lets go of it first.
    for (auto it = m_renderCopies.begin(); it != m_renderCopies.end(); ++it)
        if (it->get() == scene) {
            it->release()->deleteLater();
            m_renderCopies.erase(it);
            return;
        }
}

void Backend::endMoments() {
    if (!m_inMoment)
        return;
    // Made already, and what a recipe makes takes a while.
    m_shown = std::exchange(m_shownAtFrame, {});
    m_shownValid = true;
    m_announcedAll = false;
    syncShown();
    m_inMoment = false;
    // Where nothing is animated it is the stored list again.
    m_shownValid = false;
    emit momentChanged();
}

void Backend::setTiming(const Timing &timing) {
    const Timing next = clamped(timing);
    if (next == m_timing)
        return;
    finishDrag();
    const Snapshot before = snapshot();
    restoreTiming(next);
    record(before);
}

void Backend::restoreTiming(const Timing &timing) {
    if (timing == m_timing)
        return;
    m_timing = timing;
    if (setHairRate(&m_objects, timing.fps)) {
        m_shownValid = false;
        syncShown();
    }
    if (m_playing)
        anchorPlayback();
    emit timingChanged();
}

void Backend::setFirstFrame(int first) {
    Timing next = m_timing;
    next.first = first;
    setTiming(next);
}

void Backend::setLastFrame(int last) {
    Timing next = m_timing;
    next.last = last;
    setTiming(next);
}

void Backend::setFps(int fps) {
    Timing next = m_timing;
    next.fps = fps;
    setTiming(next);
}

void Backend::setFrameRange(int first, int last) {
    Timing next = m_timing;
    next.first = first;
    next.last = last;
    setTiming(next);
}

void Backend::setLoop(bool loop) {
    if (loop == m_loop)
        return;
    m_loop = loop;
    emit loopChanged();
}

void Backend::setPlaying(bool playing) {
    // Edit mode holds the frame still.
    if (playing && m_editing)
        playing = false;
    if (playing == m_playing)
        return;
    if (playing) {
        finishDrag();
        m_playing = true;
        if (m_frame < m_timing.first || m_frame >= m_timing.last)
            showFrame(m_timing.first);
        anchorPlayback();
        m_playTimer.start();
    } else {
        m_playing = false;
        m_playTimer.stop();
    }
    emit playingChanged();
}

void Backend::setClock(std::function<qint64()> clock) {
    m_clock = std::move(clock);
    if (m_playing)
        anchorPlayback();
}

qint64 Backend::now() const { return m_clock ? m_clock() : m_wallClock.elapsed(); }

void Backend::anchorPlayback() {
    m_playStartTime = now();
    m_playStartFrame = m_frame;
}

// The frame is worked out from the time since playback started, not counted
// a tick at a time, so a slow tick drops frames rather than slowing down.
void Backend::tick() {
    if (!m_playing)
        return;
    const double seconds = double(now() - m_playStartTime) / 1000;
    const double at = frameAtTime(m_timing, timeAtFrame(m_timing, m_playStartFrame) + seconds);
    qint64 frame = qint64(std::floor(at + 1e-9));
    if (frame > m_timing.last) {
        if (!m_loop) {
            showFrame(m_timing.last);
            setPlaying(false);
            return;
        }
        frame = m_timing.first + (frame - m_timing.first) % frameCount(m_timing);
    }
    showFrame(int(std::clamp<qint64>(frame, Timing::minFrame, Timing::maxFrame)));
}

// One change to the tracks of every selected object, as one step: edit()
// changes the stored object and says whether it did.
bool Backend::editSelectedTracks(const std::function<bool(SceneObject &object)> &edit) {
    finishDrag();
    QVector<SceneObject> scene = m_objects;
    QList<int> rows;
    for (int row = 0; row < count(); ++row)
        if (m_selected.contains(scene[row].id) && edit(scene[row])) {
            forgetGround(&scene[row]);
            rows << row;
        }
    if (rows.isEmpty())
        return false;
    const Snapshot before = snapshot();
    writeScene(scene, rows);
    record(before);
    return true;
}

bool Backend::insertKey(const QString &channel) {
    QVector<Keyed> channels{Channel::Position, Channel::Rotation, Channel::Scale};
    if (!channel.isEmpty()) {
        Keyed named;
        if (!keyedFromName(channel, &named))
            return false;
        channels = {named};
    }
    return editSelectedTracks([&](SceneObject &object) {
        // The object's own pose is what it shows taken back through its
        // parent's carry, exactly, with no matrices in between.
        const Pose own = ownPose(object, m_frame);
        bool any = false;
        for (const Keyed &c : std::as_const(channels)) {
            if (!canKey(object, c))
                continue;
            // A light's or a camera's scale is never used.
            if (channel.isEmpty() && c == Channel::Scale && !object.hasScale())
                continue;
            QVector3D value = c.channel == Channel::Number ? QVector3D(float(objects()[rowOf(object.id)].rig.numbers.value(c.number).value), 0, 0)
                : c.channel == Channel::Shape ? QVector3D(float(shapeAt(object, c.number, m_frame)), 0, 0)
                                                   : channelValue(own, c.channel);
            // One with perspective has no height to key.
            if (c == Channel::Height && value.x() <= 0)
                continue;
            // A camera with no focus set keys the one it renders with.
            if (c == Channel::Focus && value.x() < minFocus)
                value.setX(float(autoFocus(objects(), objects()[rowOf(object.id)])));
            any |= setKey(&object.tracks, c, m_frame, value, easeFor(object.tracks, c, m_frame));
        }
        return any;
    });
}

bool Backend::removeKey(const QString &channel) {
    Keyed named;
    if (!channel.isEmpty() && !keyedFromName(channel, &named))
        return false;
    return editSelectedTracks([&](SceneObject &object) {
        return channel.isEmpty() ? removeKeysAt(&object.tracks, m_frame) : ::removeKey(&object.tracks, named, m_frame);
    });
}

bool Backend::moveKeys(const QList<int> &frames, int delta) {
    return editSelectedTracks([&](SceneObject &object) {
        if (!shiftKeys(&object.tracks, frames, delta, false))
            return false;
        // What the ground made of them comes along, and what they were before that.
        shiftKeys(&object.ground.flat, frames, delta, false);
        shiftKeys(&object.ground.made, frames, delta, false);
        return true;
    });
}

bool Backend::copyKeys(const QList<int> &frames, int delta) {
    return editSelectedTracks([&](SceneObject &object) { return shiftKeys(&object.tracks, frames, delta, true); });
}

bool Backend::deleteKeys(const QList<int> &frames) {
    return editSelectedTracks([&](SceneObject &object) {
        bool any = false;
        for (int frame : frames)
            any |= removeKeysAt(&object.tracks, frame);
        return any;
    });
}

// As the window says an ease: a name, or a curve's four numbers in brackets.
static bool easeFromText(const QString &text, Ease *ease) {
    if (!text.startsWith('['))
        return easeFromName(text, ease);
    const QJsonDocument list = QJsonDocument::fromJson(text.toUtf8());
    return list.isArray() && easeFromJson(list.array(), ease);
}

static bool easeKeys(SceneObject *object, const QList<int> &frames, const Ease &ease) {
    bool any = false;
    for (int frame : frames)
        any |= setEase(&object->tracks, frame, ease);
    return any;
}

bool Backend::setKeyEase(const QList<int> &frames, const QString &ease) {
    Ease value;
    return easeFromText(ease, &value) && editSelectedTracks([&](SceneObject &object) { return easeKeys(&object, frames, value); });
}

void Backend::previewKeyEase(const QList<int> &frames, const QString &ease) {
    Ease value;
    if (!easeFromText(ease, &value))
        return;
    const QSet<int> wanted(frames.cbegin(), frames.cend());
    QSet<int> ids;
    for (const SceneObject &object : std::as_const(m_objects))
        if (m_selected.contains(object.id)
            && std::any_of(object.tracks.cbegin(), object.tracks.cend(), [&](const Track &track) {
                   return std::any_of(track.keys.cbegin(), track.keys.cend(), [&](const Key &key) { return wanted.contains(key.frame); });
               }))
            ids << object.id;
    if (ids.isEmpty())
        return;
    beginDrag(ids, false, true);
    // From how the drag found them each time, so that pulling it back to there
    // leaves nothing to undo.
    m_pending = m_dragStart.objects;
    for (SceneObject &object : m_pending)
        if (ids.contains(object.id))
            easeKeys(&object, frames, value);
    m_shownValid = false;
    updateDirty();
}

void Backend::commitKeyEase() { finishDrag(); }

void Backend::cancelKeyEase() { cancelDrag(); }

QVariantMap Backend::easeCurve(const QString &text) const {
    Ease ease;
    easeFromText(text, &ease);
    // Fine enough for the swings of elastic and the corners of bounce.
    constexpr int steps = 96;
    QVariantList points;
    for (int i = 0; i < steps; ++i)
        points << QPointF(double(i) / steps, ease.shareAt(double(i) / steps));
    // The next key itself, which one that holds goes to in a leap.
    if (ease == Ease::Constant)
        points << QPointF(1, 0);
    points << QPointF(1, 1);
    // By way of their text, which has a float's own few digits.
    const Ease near = curveNear(ease);
    return {{"points", points}, {"handles", easeToJson(near).toArray().toVariantList()}};
}

bool Backend::retime(const QList<int> &ids, const Retime &how, bool keepLast, RetimeReport *report, RetimeProblem *problem) {
    finishDrag();
    QList<int> rows;
    QVector<QVector<Track>> tracks, was;
    bool whole = true;
    for (int row = 0; row < count(); ++row) {
        const SceneObject &object = m_objects.at(row);
        whole = whole && (ids.isEmpty() || object.tracks.isEmpty() || ids.contains(object.id));
        if (ids.isEmpty() && !object.tracks.isEmpty())
            rows << row;
    }
    for (int id : ids)
        if (const int row = rowOf(id); row >= 0)
            rows << row;
    for (int row : std::as_const(rows))
        tracks << m_objects.at(row).tracks;
    was = tracks;
    if (!::retime(&tracks, how, report, problem))
        return false;
    Timing timing = m_timing;
    if (!keepLast)
        timing.last = retimedLast(m_timing, how, whole, was, tracks);
    if (tracks == was && timing == m_timing)
        return true;
    QVector<SceneObject> scene = m_objects;
    for (qsizetype i = 0; i < rows.size(); ++i) {
        SceneObject &object = scene[rows[i]];
        object.tracks = tracks[i];
        if (!object.ground.isSet())
            continue;
        // What the ground made of them comes along, and what they were before that.
        // Where that can't be, as with a key in the way that is there no more, it is
        // no longer theirs.
        QVector<QVector<Track>> memory{object.ground.flat, object.ground.made};
        RetimeReport unsaid;
        RetimeProblem why;
        const auto cut = [&](int which) {
            // A move that was under way at an edge, by where, as that is stretched or held.
            QSet<QPair<int, QPair<int, int>>> edges;
            for (const RetimeNote &note : std::as_const(unsaid.longer))
                if (note.object == which)
                    edges << qMakePair(int(note.channel.channel), qMakePair(note.first, note.last));
            for (const RetimeHeld &note : std::as_const(unsaid.held))
                if (note.object == which)
                    edges << qMakePair(int(note.channel.channel), qMakePair(note.frame, note.under ? -2 : -1));
            return edges;
        };
        // The ground adds keys, and with one of those at the edge the one motion waits
        // where the other goes on slowly: they are no longer the same but for the ground.
        if (::retime(&memory, how, &unsaid, &why) && cut(0) == cut(1)) {
            object.ground.flat = memory[0], object.ground.made = memory[1];
        } else if (why.kind != RetimeProblem::NoKeys) {
            object.ground = {};
            report->ungrounded << int(i);
        }
    }
    const Snapshot before = snapshot();
    writeScene(scene, rows);
    restoreTiming(timing);
    record(before);
    return true;
}

QVariantMap Backend::retimeKeys(const QString &what, int from, int to, double amount, bool selectedOnly, bool hold) {
    const auto say = [](bool ok, const QString &text) { return QVariantMap{{"ok", ok}, {"text", text}}; };
    const bool stretch = what == u"stretch";
    Retime how;
    how.from = from;
    how.stretch = stretch;
    if (stretch) {
        how.to = to;
        how.length = int(std::lround(std::clamp((to - from) * amount, 1.0, double(Timing::maxFrame))));
    } else {
        how.shift = int(std::lround(std::clamp(amount, -double(Timing::maxFrame), double(Timing::maxFrame))));
        how.hold = hold && how.shift > 0;
    }
    QList<int> ids;
    for (const SceneObject &object : std::as_const(m_objects))
        if (!object.tracks.isEmpty() && (!selectedOnly || m_selected.contains(object.id)))
            ids << object.id;
    if (ids.isEmpty())
        return say(false, selectedOnly ? tr("Nothing selected has keys") : tr("Nothing in the scene has keys"));
    if (stretch ? how.length == to - from : how.shift == 0)
        return say(false, tr("That would change nothing"));
    RetimeReport report;
    RetimeProblem problem;
    if (retime(ids, how, false, &report, &problem))
        return say(true, tr("%n keys moved; the last frame is %1", "", report.keys).arg(m_timing.last)
                             + (report.ungrounded.isEmpty() ? QString() : ". " + tr("%n objects can't be taken off the ground again", "", int(report.ungrounded.size()))));
    const int row = rowOf(ids.value(problem.object, -1));
    const QString name = row < 0 ? QString() : m_objects.at(row).name;
    switch (problem.kind) {
    case RetimeProblem::BadRange: return say(false, tr("The last frame has to be after the first"));
    case RetimeProblem::Collision: return say(false, tr("%1 has a key in the way at frame %2").arg(name).arg(problem.frames.value(0)));
    case RetimeProblem::OutOfRange: return say(false, tr("A key of %1 would go to frame %2, where there is none").arg(name).arg(problem.frames.value(0)));
    case RetimeProblem::TooMany: return say(false, tr("%1 would have more keys than an object can").arg(name));
    default: return say(false, tr("There are no keys there"));
    }
}

QString Backend::keyEase(const QList<int> &frames) const {
    const QSet<int> wanted(frames.cbegin(), frames.cend());
    bool found = false;
    Ease shared = Ease::Smooth;
    for (const SceneObject &object : m_objects) {
        if (!m_selected.contains(object.id))
            continue;
        for (const Track &track : object.tracks)
            for (const Key &key : track.keys) {
                if (!wanted.contains(key.frame))
                    continue;
                if (found && key.ease != shared)
                    return {};
                found = true;
                shared = key.ease;
            }
    }
    return found ? easeName(shared) : QString();
}

bool Backend::nextKey() {
    int best = -1;
    for (const SceneObject &object : std::as_const(m_objects))
        if (m_selected.contains(object.id))
            if (const int frame = nextKeyFrame(object.tracks, m_frame); frame >= 0 && (best < 0 || frame < best))
                best = frame;
    if (best < 0)
        return false;
    setCurrentFrame(best);
    return true;
}

bool Backend::previousKey() {
    int best = -1;
    for (const SceneObject &object : std::as_const(m_objects))
        if (m_selected.contains(object.id))
            if (const int frame = previousKeyFrame(object.tracks, m_frame); frame > best)
                best = frame;
    if (best < 0)
        return false;
    setCurrentFrame(best);
    return true;
}

bool Backend::clearAnimation() {
    finishDrag();
    QVector<SceneObject> scene = m_objects;
    QList<int> rows;
    QSet<int> placed;
    for (int row = 0; row < count(); ++row) {
        SceneObject &object = scene[row];
        if (!m_selected.contains(object.id) || object.tracks.isEmpty())
            continue;
        setPose(&object, ownPose(object, m_frame));
        object.tracks.clear();
        forgetGround(&object);
        rows << row;
        placed.insert(object.id);
    }
    if (rows.isEmpty())
        return false;
    // The new rest poses carry the descendants, as a rest move does.
    carryDescendants(&scene, m_objects, placed);
    const Snapshot before = snapshot();
    writeScene(scene, rows);
    record(before);
    return true;
}

namespace {

// The channel a name names, if the object can have it.
bool fittingChannel(const SceneObject &object, const QString &name, Keyed *channel) {
    return keyedFromName(name, channel) && canKey(object, *channel);
}

} // namespace

bool Backend::setKeyAt(int id, const QString &channel, int frame, const QVector3D &value, const QJsonValue &ease) {
    const int row = rowOf(id);
    Keyed named;
    Ease how = Ease::Smooth;
    const bool own = !ease.isUndefined() && !ease.isNull() && ease != QJsonValue(QString());
    if (row < 0 || !fittingChannel(m_objects[row], channel, &named) || (own && !easeFromJson(ease, &how)))
        return false;
    if (!own)
        how = easeFor(m_objects[row].tracks, named, frame);
    finishDrag();
    SceneObject object = m_objects[row];
    if (!::setKey(&object.tracks, named, frame, value, how))
        return false;
    // A camera with keys for a height has no perspective, before the first
    // of them and without them too.
    if (named == Channel::Height && object.parallelHeight <= 0)
        object.parallelHeight = value.x();
    const Snapshot before = snapshot();
    m_objects[row] = object;
    changed(row);
    record(before);
    return true;
}

bool Backend::removeKeyAt(int id, const QString &channel, int frame) {
    const int row = rowOf(id);
    Keyed named;
    if (row < 0 || !fittingChannel(m_objects[row], channel, &named))
        return false;
    finishDrag();
    SceneObject object = m_objects[row];
    if (!::removeKey(&object.tracks, named, frame))
        return false;
    forgetGround(&object);
    const Snapshot before = snapshot();
    m_objects[row] = object;
    changed(row);
    record(before);
    return true;
}

bool Backend::setRestValue(int id, const QString &channel, const QVector3D &value) {
    const int row = rowOf(id);
    Keyed keyed;
    if (row < 0 || !fittingChannel(m_objects[row], channel, &keyed) || keyed.channel == Channel::Number || keyed.channel == Channel::Shape)
        return false;
    const Channel named = keyed.channel;
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(value[i]))
            return false;
    // A light's or a camera's scale is never used, and stays as it is.
    if (named == Channel::Scale && !m_objects[row].hasScale())
        return false;
    finishDrag();
    SceneObject object = m_objects[row];
    Pose pose = restPose(object);
    setChannelValue(&pose, named, value);
    setPose(&object, pose);
    if (object.sameContent(m_objects[row]))
        return false;
    const bool places = named == Channel::Position || named == Channel::Rotation || named == Channel::Scale;
    if (!places || known().childrenOf(id).isEmpty()) {
        const Snapshot before = snapshot();
        putRows({{row, object}});
        record(before);
        return true;
    }
    QVector<SceneObject> scene = m_objects;
    scene[row] = object;
    carryDescendants(&scene, m_objects, {id});
    const Snapshot before = snapshot();
    writeScene(scene, {row});
    record(before);
    return true;
}
