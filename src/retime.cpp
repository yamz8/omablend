#include "retime.h"

#include <algorithm>
#include <cmath>
#include <utility>

double Retime::moved(double frame) const {
    if (frame < from || (to >= 0 && !stretch && frame > to))
        return frame;
    if (!stretch)
        return frame + shift;
    return frame <= to ? from + (frame - from) * length / (double(to) - from) : frame + follows();
}

double Retime::was(double frame) const {
    if (!stretch)
        return frame < double(from) + shift || (to >= 0 && frame > double(to) + shift) ? frame : frame - shift;
    if (frame <= from)
        return frame;
    return frame <= double(from) + length ? from + (frame - from) * (double(to) - from) / length : frame - follows();
}

namespace {

// A run of this many keys, one on every frame, is a recording.
constexpr int recording = 4;

class TrackRetimer {
public:
    TrackRetimer(const Track &track, int object, const Retime &how, RetimeReport *report, RetimeProblem *problem)
        : m_track(track), m_keys(track.keys), m_how(how), m_object(object), m_report(report), m_problem(problem) {}

    // The track as it becomes, or false with the problem said.
    bool run(Track *result, bool *touched);

private:
    // A key as it goes into the new track; a filler is one that was worked
    // out rather than moved there.
    struct Placed {
        Key key;
        int was = 0;
    };

    bool fail(RetimeProblem::Kind kind, const QVector<int> &frames) {
        *m_problem = {kind, m_object, m_track.of(), frames};
        return false;
    }
    int landing(int frame) const { return int(std::lround(m_how.moved(frame))); }
    QVector3D valueWas(double frame) const {
        QVector3D value;
        valueAt(m_track, frame, &value);
        return value;
    }
    void record(qsizetype first, qsizetype last, QVector<Placed> *into);
    void put(qsizetype first, qsizetype last, QVector<Placed> *into);
    bool hold(QVector<Placed> *staying, QVector<Placed> *moving);
    void noteLonger(qsizetype first, qsizetype end);

    const Track &m_track;
    const QVector<Key> &m_keys;
    const Retime &m_how;
    int m_object;
    RetimeReport *m_report;
    RetimeProblem *m_problem;
    int m_recordedBefore = 0, m_recordedAfter = 0;
};

// The keys first to last, one on every frame, recorded anew over the frames
// they now have.
void TrackRetimer::record(qsizetype first, qsizetype last, QVector<Placed> *into) {
    const int start = landing(m_keys[first].frame), end = landing(m_keys[last].frame);
    const auto standsStill = [&](double from, double until) {
        for (qsizetype i = first; i < last; ++i)
            if (m_keys[i].ease == Ease::Constant && m_keys[i].frame < until && m_keys[i].frame + 1 > from)
                return true;
        return false;
    };
    for (int frame = start; frame <= end; ++frame) {
        const double at = std::clamp(m_how.was(frame), double(m_keys[first].frame), double(m_keys[last].frame));
        const double next = std::clamp(m_how.was(frame + 1), at, double(m_keys[last].frame));
        Key key{frame, frame == end ? m_keys[last].value : valueWas(at), Ease::Linear};
        // A jump from one frame to the next, as at a cut, is still one.
        if (frame == end)
            key.ease = m_keys[last].ease;
        else if (standsStill(at, next))
            key.ease = Ease::Constant;
        *into << Placed{key, int(std::lround(at))};
    }
    m_recordedBefore += int(last - first + 1);
    m_recordedAfter += end - start + 1;
}

// The keys first to last where they go, the recordings among them anew.
void TrackRetimer::put(qsizetype first, qsizetype last, QVector<Placed> *into) {
    const bool scaled = m_how.stretch && m_how.length != m_how.to - m_how.from;
    for (qsizetype i = first; i <= last;) {
        qsizetype end = i;
        while (scaled && end < last && m_keys[end + 1].frame == m_keys[end].frame + 1)
            ++end;
        if (end - i + 1 >= recording) {
            record(i, end, into);
        } else {
            for (qsizetype k = i; k <= end; ++k) {
                Key key = m_keys[k];
                key.frame = landing(key.frame);
                *into << Placed{key, m_keys[k].frame};
            }
        }
        i = end + 1;
    }
}

// Tells of the moves that have another length now, though what they are among
// hasn't: those with a key on either side of an edge.
void TrackRetimer::noteLonger(qsizetype first, qsizetype end) {
    const auto part = [&](qsizetype i) { return i < first ? 0 : i < end ? 1 : 2; };
    for (qsizetype i = 0; i + 1 < m_keys.size(); ++i) {
        const Key &a = m_keys[i], &b = m_keys[i + 1];
        // What stands still does so for as long as it is let.
        if (part(i) == part(i + 1) || a.value == b.value || a.ease == Ease::Constant)
            continue;
        const RetimeNote note{m_object, m_track.of(), a.frame, b.frame, landing(a.frame), landing(b.frame)};
        if (note.newLast - note.newFirst != b.frame - a.frame)
            m_report->longer << note;
    }
}

// Time put in at `from`: what comes to an end there waits, and with `hold` so
// does what is under way. Whether anything was stopped.
bool TrackRetimer::hold(QVector<Placed> *staying, QVector<Placed> *moving) {
    if (staying->isEmpty() || moving->isEmpty())
        return false;
    const int from = m_how.from, shift = m_how.shift;
    const Key before = staying->last().key;
    const Placed next = moving->first();
    if (before.ease == Ease::Constant || before.value == next.key.value)
        return false;
    if (next.was == from) {
        *staying << Placed{Key{from, next.key.value, Ease::Constant}, from};
        // With a key on every frame it was going on, not come to an end.
        const bool under = before.frame == from - 1 && moving->size() > 1 && (*moving)[1].was == from + 1
                        && (*moving)[1].key.value != next.key.value;
        m_report->held << RetimeHeld{m_object, m_track.of(), from, from + shift, under};
        return true;
    }
    if (!m_how.hold)
        return false;
    const QVector3D value = valueWas(from);
    if (before.ease != Ease::Linear) {
        // A part of an ease is seldom an ease itself, so it is kept frame by frame.
        staying->last().key.ease = Ease::Linear;
        for (int frame = before.frame + 1; frame < from; ++frame)
            *staying << Placed{Key{frame, valueWas(frame), Ease::Linear}, frame};
    }
    *staying << Placed{Key{from, value, Ease::Constant}, from};
    QVector<Placed> rest{Placed{Key{from + shift, value, Ease::Linear}, from}};
    if (before.ease != Ease::Linear)
        for (int frame = from + 1; frame < next.was; ++frame)
            rest << Placed{Key{frame + shift, valueWas(frame), Ease::Linear}, frame};
    *moving = rest + *moving;
    m_report->held << RetimeHeld{m_object, m_track.of(), from, from + shift, true};
    return true;
}

bool TrackRetimer::run(Track *result, bool *touched) {
    // The keys before it, those it is about, and those after.
    const auto at = [&](int frame) {
        return std::lower_bound(m_keys.cbegin(), m_keys.cend(), frame, [](const Key &k, int f) { return k.frame < f; }) - m_keys.cbegin();
    };
    const qsizetype first = at(m_how.from), end = m_how.to < 0 ? m_keys.size() : at(m_how.to + 1);
    QVector<Placed> before, about, after;
    for (qsizetype i = 0; i < first; ++i)
        before << Placed{m_keys[i], m_keys[i].frame};
    if (end > first)
        put(first, end - 1, &about);
    for (qsizetype i = end; i < m_keys.size(); ++i) {
        Key key = m_keys[i];
        key.frame += m_how.follows();
        after << Placed{key, m_keys[i].frame};
    }

    QVector<int> inTheWay;
    // Two that a squeeze puts on one frame: the later one is where it was
    // going, unless the first of all is what the rest starts from.
    for (qsizetype i = 1; i < about.size();) {
        if (about[i].key.frame > about[i - 1].key.frame) {
            ++i;
            continue;
        }
        const qsizetype lost = i == 1 && about.size() > 2 ? i : i - 1;
        inTheWay << about[lost].was;
        about.removeAt(lost);
    }
    if (!about.isEmpty()) {
        const int low = about.first().key.frame, high = about.last().key.frame;
        const auto passed = [&](QVector<Placed> *side, const auto &isPassed) {
            side->removeIf([&](const Placed &one) {
                if (!isPassed(one.key.frame))
                    return false;
                inTheWay << one.was;
                return true;
            });
        };
        passed(&before, [&](int frame) { return frame >= low; });
        passed(&after, [&](int frame) { return frame <= high; });
    }
    if (!inTheWay.isEmpty()) {
        std::sort(inTheWay.begin(), inTheWay.end());
        if (!m_how.replace)
            return fail(RetimeProblem::Collision, inTheWay);
        m_report->replaced << RetimeLost{m_object, m_track.of(), inTheWay};
    }
    const bool putsIn = !m_how.stretch && m_how.to < 0 && m_how.shift > 0;
    if (!(putsIn && hold(&before, &about)) && inTheWay.isEmpty())
        noteLonger(first, end);
    if (m_recordedBefore)
        m_report->recorded << RetimeRecorded{m_object, m_track.of(), m_recordedBefore, m_recordedAfter};

    const QVector<Placed> all = before + about + after;
    if (all.size() > maxKeysPerTrack)
        return fail(RetimeProblem::TooMany, {int(all.size())});
    result->channel = m_track.channel;
    result->number = m_track.number;
    result->keys.clear();
    for (const Placed &one : all) {
        if (one.key.frame < Timing::minFrame || one.key.frame > Timing::maxFrame)
            return fail(RetimeProblem::OutOfRange, {one.key.frame});
        result->keys << one.key;
        m_report->keys += one.key.frame != one.was;
    }
    *touched = !about.isEmpty() || (m_how.follows() != 0 && !after.isEmpty());
    return true;
}

} // namespace

bool retime(QVector<QVector<Track>> *objects, const Retime &how, RetimeReport *report, RetimeProblem *problem) {
    *report = {};
    *problem = {};
    if (how.from < Timing::minFrame || how.from > Timing::maxFrame || how.to > Timing::maxFrame
        || (how.to >= 0 && how.to < how.from) || (how.stretch && (how.to <= how.from || how.length < 1 || how.length > Timing::maxFrame))
        || std::abs(how.shift) > Timing::maxFrame) {
        problem->kind = RetimeProblem::BadRange;
        return false;
    }
    QVector<QVector<Track>> result = *objects;
    bool any = false;
    for (int row = 0; row < result.size(); ++row) {
        for (Track &track : result[row]) {
            const Track was = track;
            bool touched = false;
            if (!TrackRetimer(was, row, how, report, problem).run(&track, &touched))
                return false;
            any |= touched;
        }
        if (result[row] != (*objects)[row])
            report->objects << row;
    }
    if (!any) {
        problem->kind = RetimeProblem::NoKeys;
        return false;
    }
    *objects = result;
    return true;
}

int retimedLast(const Timing &timing, const Retime &how, bool wholeScene, const QVector<QVector<Track>> &before,
                const QVector<QVector<Track>> &after) {
    int last = timing.last;
    const bool carries = how.stretch ? how.ripple || how.to >= timing.last : how.to < 0;
    if (wholeScene && carries && timing.last >= how.from)
        last = int(std::lround(how.moved(timing.last)));
    // The latest key among those that play in the scene as it was.
    int latest = -1;
    for (int row = 0; row < before.size() && row < after.size(); ++row)
        for (const Track &track : after[row])
            for (const Key &key : track.keys)
                if (key.frame > latest && how.was(key.frame) <= timing.last)
                    latest = key.frame;
    last = std::max(last, latest);
    return std::clamp(last, timing.first, Timing::maxFrame);
}
