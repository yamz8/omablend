#include "motionreport.h"

#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <tuple>

#include "describe.h"
#include "motionlens.h"
#include "motionmeasure.h"
#include "rig.h"

// What of all that was measured looks wrong, and how wrong.

using namespace motion;
using describing::clean;

QStringList motionKinds() { return {"slides", "jumps", "jerks", "into", "hovers", "bends", "loops", "focus"}; }

namespace {

using V = QVector3D;
using Spans = QVector<QPair<int, int>>;

struct Fault {
    QString kind, code;
    // Rows. part is the bone of a body it is about, and with what it is about
    // besides, -1 for the ground, -2 for nothing.
    int row = -1, part = -1, with = -2, withPart = -1;
    Spans spans;
    int worst = 0; // The frame where it is worst.
    double amount = 0;
    std::optional<V> place;
    double weight = 0;
    QString text; // What follows the names and the frames.
    QString mend;
    QStringList also;
    QJsonObject more;
    QString key;
    bool accepted = false;
    std::optional<double> was;
};

QString num(double value) {
    // Small amounts keep two figures, as a scene may be a few centimetres across.
    int digits = 3;
    if (const double size = std::abs(value); size > 0 && size < 0.01)
        digits = std::min(7, int(std::ceil(-std::log10(size))) + 1);
    const QString text = QString::number(value, 'f', digits);
    return text.contains('.') ? QString(text).remove(QRegularExpression("\\.?0+$")).replace(QRegularExpression("^-0$"), "0") : text;
}
QString vecText(const V &v) { return num(clean(v.x())) + " " + num(clean(v.y())) + " " + num(clean(v.z())); }
QString degrees(double value) { return QString::number(value, 'f', value < 10 ? 1 : 0).remove(QRegularExpression("\\.0$")); }
QJsonArray vecJson(const V &v) { return {clean(v.x()), clean(v.y()), clean(v.z())}; }

// How far a value goes beyond what is bearable, from 0 to 1.
double share(double value, double worst) { return worst > 0 ? std::clamp(value / worst, 0.0, 1.0) : 1; }

// The turn from one to the other as a way to turn about, its length in degrees.
V turnBetween(const QQuaternion &from, const QQuaternion &to) {
    QQuaternion turned = (to * from.inverted()).normalized();
    if (turned.scalar() < 0)
        turned = -turned;
    const float sine = turned.vector().length();
    if (sine < 1e-7f)
        return {};
    return turned.vector() / sine * float(qRadiansToDegrees(2 * std::atan2(double(sine), double(turned.scalar()))));
}

// How far a step lies from any mix of the step before and the one after. A thing
// that starts, stops, bounces or turns sharply somewhere between two frames has
// a step that is such a mix; one that isn't there and then is hasn't.
float outOfPlace(const V &before, const V &step, const V &after) {
    const V way = after - before;
    const float square = way.lengthSquared();
    const float along = square > 0 ? std::clamp(V::dotProduct(step - before, way) / square, 0.0f, 1.0f) : 0;
    return (step - (before + way * along)).length();
}

class Judge {
public:
    Judge(const QVector<SceneObject> &stored, const Timing &timing, const MotionOptions &options, const Measured &seen, const QVector<bool> &told)
        : m_stored(stored), m_timing(timing), m_options(options), m_seen(seen), m_told(told), m_parents(parentRows(stored)), m_family(families(stored)) {
        m_at.fill(-1, stored.size());
        for (int i = 0; i < seen.rows.size(); ++i)
            m_at[seen.rows[i]] = i;
        m_bodyOf.fill(-1, stored.size());
        for (size_t i = 0; i < seen.bodies.size(); ++i)
            m_bodyOf[seen.bodies[i].row] = int(i);
        m_mover.fill(-1, qsizetype(seen.bodies.size()));
        for (int i = 0; i < seen.movers.size(); ++i)
            m_mover[seen.movers[i]] = i;
        m_familySize.fill(0, stored.size());
        describing::Box all;
        for (const FrameSeen &frame : seen.frames)
            for (const BodyAt &body : frame.bodies)
                if (body.visible)
                    all.add(body.box);
        for (const Body &body : seen.bodies)
            if (body.moves)
                m_familySize[m_family[body.row]] = std::max(m_familySize[m_family[body.row]], body.size);
        m_sceneSize = all.valid() ? all.size().length() : 1;
        const QVector<RigNode> nodes = rigNodes(stored);
        m_sources.resize(size_t(stored.size()));
        for (int row = 0; row < stored.size(); ++row) {
            const RigNode &node = nodes[row];
            for (int from : {node.parent, node.path, node.behind, node.target, node.pole})
                if (from >= 0)
                    m_sources[size_t(row)] << from;
            if (node.reads)
                for (int from : node.reads->leans[row])
                    m_sources[size_t(row)] << from;
            if (node.target >= 0)
                for (int bone : node.limb) {
                    m_sources[size_t(bone)] << node.target;
                    if (node.pole >= 0)
                        m_sources[size_t(bone)] << node.pole;
                    m_reachOf.insert(bone, node.target);
                    m_limbs[row] << bone;
                }
            if (node.target >= 0)
                m_reachOf.insert(row, node.target);
        }
    }

    void judge() {
        reaches();
        jumps();
        stops();
        trembles();
        contacts();
        into();
        folds();
        hovers();
        bends();
        loops();
        lens();
        accept();
        std::stable_sort(faults.begin(), faults.end(), [](const Fault &a, const Fault &b) { return a.weight > b.weight; });
    }

    LensSeen seenThrough;
    QVector<Fault> faults;
    QJsonArray cuts, touching, already, emerging;
    int soft = 0; // Pairs that are in each other as smoke is.
    int contactsLeftOut = 0;

    QJsonObject ref(int row) const { return {{"index", row}, {"name", m_stored[row].name}, {"id", m_stored[row].key}}; }

    QJsonArray moves() const {
        QJsonArray list;
        for (int i = 0; i < m_seen.rows.size(); ++i) {
            const int row = m_seen.rows[i];
            const std::vector<PoseAt> &poses = m_seen.poses[size_t(i)];
            double path = 0, turned = 0, fastest = 0, farthest = 0;
            int from = -1, to = -1, fastestAt = m_seen.first;
            bool sized = false, hidden = false;
            for (size_t f = 1; f < poses.size(); ++f) {
                const double step = double((poses[f].position - poses[f - 1].position).length()), turn = double(turnBetween(poses[f - 1].turn, poses[f].turn).length());
                const bool size = (poses[f].scale - poses[f - 1].scale).length() > 1e-5f * poses[f].scale.length();
                sized |= size;
                hidden |= poses[f].visible != poses[f - 1].visible;
                path += step;
                turned += turn;
                farthest = std::max(farthest, double((poses[f].position - poses[0].position).length()));
                if (step > fastest + 1e-9)
                    fastest = step, fastestAt = m_seen.first + int(f);
                if (step > 1e-6 * std::max(1.0, double(m_sceneSize)) || turn > 0.01 || size) {
                    if (from < 0)
                        from = m_seen.first + int(f) - 1;
                    to = m_seen.first + int(f);
                }
            }
            // One that only bends moves in its points alone.
            const int mover = m_bodyOf[row] >= 0 ? m_mover[m_bodyOf[row]] : -1;
            double stirred = 0;
            int stirredAt = m_seen.first;
            if (mover >= 0 && m_seen.bodies[size_t(m_bodyOf[row])].bends)
                for (size_t f = 0; f + 1 < m_seen.frames.size(); ++f)
                    if (const double step = double(m_seen.frames[f].bodies[mover].stirred) / m_seen.stride; step > 1e-6 * double(m_seen.bodies[size_t(m_bodyOf[row])].size)) {
                        const int frame = m_seen.frames[f].frame;
                        from = from < 0 ? frame : std::min(from, frame);
                        to = std::max(to, m_seen.frames[f + 1].frame);
                        if (step > stirred)
                            stirred = step, stirredAt = frame + m_seen.stride;
                    }
            if (from < 0 && !hidden)
                continue;
            QJsonObject entry = ref(row);
            entry.insert("kind", m_stored[row].kind);
            entry.insert("frames", from < 0 ? QJsonArray() : QJsonArray{from, to});
            entry.insert("from", vecJson(poses.front().position));
            entry.insert("to", vecJson(poses.back().position));
            entry.insert("goes", clean(path));
            entry.insert("farthest", clean(farthest));
            entry.insert("turns", clean(turned));
            entry.insert("fastest", QJsonObject{{"perFrame", clean(fastest)}, {"perSecond", clean(fastest * m_timing.fps)}, {"frame", fastestAt}});
            if (sized)
                entry.insert("changesSize", true);
            if (hidden)
                entry.insert("comesAndGoes", true);
            if (stirred > 0)
                entry.insert("bends", QJsonObject{{"perFrame", clean(stirred)}, {"frame", stirredAt}});
            // What it only goes along with tells an agent nothing new.
            entry.insert("byItself", !m_stored[row].tracks.isEmpty() || hasRig(m_stored[row]));
            entry.insert("family", m_family[row]);
            if (recorded(m_stored[row]))
                entry.insert("recorded", true);
            for (int above = m_parents[row], steps = 0; above >= 0 && steps < m_stored.size(); above = m_parents[above], ++steps)
                if (m_at[above] >= 0)
                    entry.insert("carried", true);
            list << entry;
        }
        return list;
    }

private:
    int frameAt(size_t looked) const { return m_seen.frames[looked].frame; }
    float sizeFor(int row) const {
        if (const int body = m_bodyOf[row]; body >= 0 && !m_stored[row].isBone())
            return m_seen.bodies[size_t(body)].size;
        const float family = m_familySize[m_family[row]];
        return family > 0 ? family : 0.5f * m_sceneSize;
    }
    // Keyed on one frame after the other, as what was simulated or worked out is.
    // Where it lies still or flies it may have few.
    static bool recorded(const SceneObject &object) {
        QVector<int> frames;
        for (const Channel channel : {Channel::Position, Channel::Rotation})
            if (const Track *track = trackFor(object.tracks, channel))
                for (const Key &key : track->keys)
                    frames << key.frame;
        std::sort(frames.begin(), frames.end());
        frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
        int run = 1, longest = 1;
        for (qsizetype k = 1; k < frames.size(); ++k) {
            run = frames[k] == frames[k - 1] + 1 ? run + 1 : 1;
            longest = std::max(longest, run);
        }
        return longest >= 4;
    }
    const BodyAt *bodyAt(int body, int frame) const {
        const int looked = std::clamp((frame - m_seen.first) / m_seen.stride, 0, int(m_seen.frames.size()) - 1), at = body < 0 ? -1 : m_mover[body];
        return at < 0 ? nullptr : &m_seen.frames[size_t(looked)].bodies[at];
    }
    // Whether something else that moves is at it about then, and may have hit it.
    bool isHit(int row, int frame) const {
        const int body = m_bodyOf[row];
        for (int at = frame - 1; body >= 0 && at <= frame + 1; ++at) {
            const BodyAt *own = bodyAt(body, std::clamp(at, m_seen.first, m_seen.last));
            if (!own || !own->visible)
                continue;
            for (int other : m_seen.movers) {
                const BodyAt *its = bodyAt(other, std::clamp(at, m_seen.first, m_seen.last));
                // What an animator keys next to something else isn't hit by it.
                if (other != body && (recorded(m_stored[row]) || recorded(m_stored[m_seen.bodies[size_t(other)].row])) && its->visible && m_family[m_seen.bodies[size_t(other)].row] != m_family[row]
                    && describing::boxGap(own->box, its->box) < 0.05f * m_seen.bodies[size_t(body)].size)
                    return true;
            }
        }
        return false;
    }
    bool followsBone(int row) const {
        for (int above = m_parents[row], steps = 0; above >= 0 && steps < m_stored.size(); above = m_parents[above], ++steps)
            if (m_stored[above].isBone())
                return true;
        return false;
    }
    int boneOf(int body, int part) const { return part < 0 || body < 0 ? -1 : m_seen.bodies[size_t(body)].bones.value(part, -1); }

    static void extend(Spans *spans, int from, int to, int gap) {
        if (!spans->isEmpty() && from <= spans->last().second + gap)
            spans->last().second = std::max(spans->last().second, to);
        else
            spans->append({from, to});
    }

    // ---- limbs that are too short ----

    void reaches() {
        QHash<QString, int> rowOf;
        for (int row = 0; row < m_stored.size(); ++row)
            rowOf.insert(m_stored[row].key, row);
        for (int row : m_seen.rows) {
            const RigReach &reach = m_stored[row].rig.reach;
            const int target = reach.isSet() && !reach.stretch ? rowOf.value(reach.target, -1) : -1;
            if (target < 0)
                continue;
            // What the target has moved and turned since rest is what the end does.
            const PoseAt rest{m_stored[target].position, m_stored[target].scale, QQuaternion::fromEulerAngles(m_stored[target].rotation), true};
            const std::vector<PoseAt> &own = m_seen.poses[size_t(m_at[row])];
            const std::vector<PoseAt> *its = m_at[target] >= 0 ? &m_seen.poses[size_t(m_at[target])] : nullptr;
            const float size = sizeFor(row);
            Fault fault;
            V goalThen; // Where it should be at the worst.
            QVector<int> &frames = m_short[row];
            for (size_t f = 0; f < own.size(); ++f) {
                const PoseAt &now = its ? (*its)[f] : rest;
                const V goal = now.position + (now.turn * rest.turn.inverted()).rotatedVector(m_stored[row].position - rest.position);
                const double off = double((goal - own[f].position).length());
                if (off < 0.004 * double(size))
                    continue;
                const int frame = m_seen.first + int(f);
                frames << frame;
                extend(&fault.spans, frame, frame, 1);
                if (off > fault.amount) {
                    fault.amount = off;
                    fault.worst = frame;
                    fault.place = own[f].position;
                    goalThen = goal;
                }
            }
            if (fault.spans.isEmpty())
                continue;
            fault.kind = "jerks";
            fault.code = "reach";
            fault.row = row;
            fault.with = target;
            fault.text = QString("stays %1 short of where %2 has it at %3, with its limb pulled straight, which snaps as it bends again")
                             .arg(num(clean(fault.amount)), m_stored[target].name).arg(fault.worst);
            fault.mend = "bring what the limb hangs from nearer there, or the target";
            // The bone the limb hangs from is above its first one.
            int top = -1;
            for (int bone : m_limbs.value(row))
                if (bone != row && (top < 0 || hangsFrom(m_parents, top, bone)))
                    top = bone;
            if (const int from = top < 0 ? -1 : m_parents[top]; from >= 0 && m_at[top] >= 0) {
                const V begins = m_seen.poses[size_t(m_at[top])][size_t(fault.worst - m_seen.first)].position;
                const V way = goalThen - begins;
                const double reaches = double(way.length()) - fault.amount, along = std::hypot(double(way.x()), double(way.z()));
                if (way.y() < 0 && reaches > along) {
                    const double lower = -double(way.y()) - std::sqrt(reaches * reaches - along * along);
                    fault.mend = QString("%1 lower by %2 at %3 would let it reach, or bring the target nearer").arg(m_stored[from].name, num(clean(lower))).arg(fault.worst);
                    fault.more.insert("lower", clean(lower));
                }
            }
            fault.weight = 46 + 30 * share(fault.amount, 0.05 * double(size));
            faults << fault;
        }
    }
    // Whether a bone is in a limb that was too short about then.
    bool pulledStraight(int row, int frame) const {
        for (auto it = m_short.cbegin(); it != m_short.cend(); ++it)
            if (m_limbs.value(it.key()).contains(row) && std::any_of(it->cbegin(), it->cend(), [&](int at) { return std::abs(at - frame) <= 2; }))
                return true;
        return false;
    }

    // ---- things that aren't there, and then are ----

    // Whether a key that holds still until the next one says that it jumps, on it
    // or on what it goes by.
    bool isCut(int row, int from, int to, int depth = 0) const {
        for (const Track &track : m_stored[row].tracks) {
            if (track.channel == Channel::Visible || track.channel == Channel::Active)
                continue;
            for (qsizetype k = 1; k < track.keys.size(); ++k)
                if (track.keys[k].frame > from && track.keys[k].frame <= to && track.keys[k - 1].ease == Ease::Constant)
                    return true;
        }
        if (depth > 8)
            return false;
        const QVector<int> &sources = m_sources[size_t(row)];
        return std::any_of(sources.cbegin(), sources.cend(), [&](int source) { return isCut(source, from, to, depth + 1); });
    }

    struct Jump {
        float amount = 0;
        V way;
        bool back = false; // It is back where it was the frame after.
    };
    // The steps where a value jumps. least is what can be seen at all.
    static std::map<int, Jump> jumpsOf(const std::vector<V> &steps, float least) {
        std::map<int, Jump> found;
        const int count = int(steps.size());
        const auto stepAt = [&](int i) { return i < 0 || i >= count ? V() : steps[size_t(i)]; };
        std::vector<float> off(steps.size(), 0);
        for (int i = 0; i < count; ++i)
            // At either end there is nothing to compare with but one side.
            off[size_t(i)] = i == 0 || i == count - 1 ? 0 : outOfPlace(stepAt(i - 1), stepAt(i), stepAt(i + 1));
        for (int i = 1; i + 1 < count; ++i) {
            const float speed = std::max(stepAt(i - 1).length(), stepAt(i + 1).length());
            if (off[size_t(i)] < least)
                continue;
            const auto calm = [&](int skip) {
                float most = 0;
                for (int j = std::max(1, i - 5); j <= std::min(count - 2, i + 5 + (skip != i)); ++j)
                    if (j != i && j != skip)
                        most = std::max(most, off[size_t(j)]);
                return most;
            };
            // There and back again: two steps against each other, among small ones.
            if (i + 2 < count) {
                const V there = stepAt(i), back = stepAt(i + 1);
                const float around = std::max(stepAt(i - 1).length(), stepAt(i + 2).length());
                if ((there + back).length() < 0.4f * std::min(there.length(), back.length()) && std::min(there.length(), back.length()) > 2.5f * around + least
                    && calm(i + 1) * 4 < off[size_t(i)]) {
                    found.insert({i, {there.length(), there, true}});
                    ++i;
                    continue;
                }
            }
            if (off[size_t(i)] > 0.8f * speed && calm(i) * 4 < off[size_t(i)])
                found.insert({i, {off[size_t(i)], stepAt(i), false}});
        }
        return found;
    }

    void jumps() {
        enum { Place, Turn, Size };
        std::vector<std::array<std::map<int, Jump>, 3>> all(size_t(m_seen.rows.size()));
        for (size_t i = 0; i < all.size(); ++i) {
            const std::vector<PoseAt> &poses = m_seen.poses[i];
            // A small part of something large jumps no more than all of it does.
            float size = sizeFor(m_seen.rows[qsizetype(i)]);
            bool simulated = recorded(m_stored[m_seen.rows[qsizetype(i)]]);
            for (int above = m_parents[m_seen.rows[qsizetype(i)]], step = 0; above >= 0 && step < m_stored.size(); above = m_parents[above], ++step) {
                size = std::max(size, sizeFor(above));
                simulated |= recorded(m_stored[above]);
            }
            std::vector<V> places, turns, sizes;
            for (size_t f = 1; f < poses.size(); ++f) {
                places.push_back(poses[f].position - poses[f - 1].position);
                turns.push_back(turnBetween(poses[f - 1].turn, poses[f].turn));
                V times;
                for (int c = 0; c < 3; ++c)
                    times[c] = std::log(std::max(1e-4f, std::abs(poses[f].scale[c]))) - std::log(std::max(1e-4f, std::abs(poses[f - 1].scale[c])));
                sizes.push_back(times);
            }
            // What was simulated is hit now and then, and that shows.
            const float hits = simulated ? 4 : 1;
            all[i] = {jumpsOf(places, 0.01f * size * hits), jumpsOf(turns, 6 * hits), jumpsOf(sizes, 0.06f)};
        }
        for (size_t i = 0; i < all.size(); ++i) {
            const int row = m_seen.rows[qsizetype(i)];
            // A light or a bone seen by nobody is judged as well: what they
            // carry and light is seen.
            for (int which = Place; which <= Size; ++which) {
                Fault fault;
                fault.kind = "jumps";
                fault.row = row;
                fault.code = which == Place ? "place" : which == Turn ? "turn" : "size";
                int others = 0;
                for (const auto &[step, jump] : all[i][size_t(which)]) {
                    const std::vector<PoseAt> &poses = m_seen.poses[i];
                    if (!poses[size_t(step)].visible || !poses[size_t(step) + 1].visible)
                        continue;
                    const QVector<int> &sources = m_sources[size_t(row)];
                    const bool passedOn = std::any_of(sources.cbegin(), sources.cend(), [&](int source) {
                        const int at = m_at[source];
                        return at >= 0 && (all[size_t(at)][Place].count(step) || all[size_t(at)][Turn].count(step) || all[size_t(at)][Size].count(step));
                    });
                    // Told once, of its place, when it jumps in more than one way.
                    if (passedOn || (which != Place && all[i][Place].count(step)))
                        continue;
                    const int frame = m_seen.first + step;
                    if (pulledStraight(row, frame) || isHit(row, frame))
                        continue;
                    if (isCut(row, frame, frame + 1) && !jump.back) {
                        cuts << QJsonObject{{"object", ref(row)}, {"frame", frame + 1}, {"what", fault.code}, {"amount", clean(jump.amount)}};
                        continue;
                    }
                    fault.spans.append({frame, frame + 1 + jump.back});
                    if (jump.amount <= fault.amount) {
                        ++others;
                        continue;
                    }
                    others += fault.amount > 0;
                    fault.amount = jump.amount;
                    fault.worst = frame + 1;
                    fault.place = poses[size_t(step) + 1].position;
                    const QString by = which == Place ? num(clean(jump.amount)) + (jump.back ? "" : " (by " + vecText(jump.way) + ")")
                        : which == Turn               ? degrees(jump.amount) + " degrees"
                                                      : num(clean(std::exp(jump.amount))) + " times";
                    fault.text = QString(which == Place ? "jumps %1 in one frame" : which == Turn ? "turns %1 in one frame" : "changes its size %1 in one frame").arg(by)
                        + (jump.back ? QString(", and is back at %1").arg(frame + 2) : QString());
                    fault.more = {{"by", vecJson(jump.way)}, {"back", jump.back}};
                    fault.mend = keysNear(row, frame, frame + 1);
                }
                if (fault.spans.isEmpty())
                    continue;
                if (others)
                    fault.text += QString(", and jumps in %1 other places").arg(others);
                fault.weight = 60 + 35 * (which == Place ? share(fault.amount, 0.3 * sizeFor(row)) : which == Turn ? share(fault.amount, 60) : share(fault.amount, 0.7));
                faults << fault;
            }
        }
    }

    // Which keys a move between two frames comes from.
    QString keysNear(int row, int from, int to) const {
        QStringList said;
        for (const Track &track : m_stored[row].tracks) {
            if (track.channel == Channel::Visible || track.channel == Channel::Active)
                continue;
            int before = -1, after = -1;
            for (const Key &key : track.keys) {
                if (key.frame <= from)
                    before = key.frame;
                if (key.frame >= to && after < 0)
                    after = key.frame;
            }
            if (before >= 0 && after >= 0 && said.size() < 3 && valuesDiffer(track, before, after))
                said << QString("%1 keys at %2 and %3").arg(keyedName(track.of())).arg(before).arg(after);
        }
        return said.isEmpty() ? QString() : "its " + said.join(", its ") + "; for a cut give the first the ease constant";
    }
    static bool valuesDiffer(const Track &track, int a, int b) {
        V one, other;
        valueAt(track, a, &one);
        valueAt(track, b, &other);
        return one != other;
    }

    // ---- moves that stop dead, or turn sharply, at a key ----

    void stops() {
        struct Stop {
            int row;
            QVector<int> frames;
            double lost = 0;
            bool place = false;
            V where;
        };
        std::map<int, QVector<Stop>> byFamily;
        for (int row : m_seen.rows) {
            const SceneObject &object = m_stored[row];
            if (recorded(object) || (!object.visible && object.hasMesh()))
                continue;
            for (const Channel channel : {Channel::Position, Channel::Rotation, Channel::Along}) {
                const Track *track = trackFor(object.tracks, channel);
                if (!track)
                    continue;
                const bool turns = channel == Channel::Rotation;
                const double least = turns ? 10 : 0.03 * double(sizeFor(row));
                Stop stop{row, {}, 0, !turns, {}};
                for (qsizetype k = 1; k + 1 < track->keys.size(); ++k) {
                    const Key &before = track->keys[k - 1], &key = track->keys[k], &after = track->keys[k + 1];
                    if (key.frame <= m_seen.first || key.frame >= m_seen.last)
                        continue;
                    const V in = key.value - before.value, out = after.value - key.value;
                    const double long1 = double(in.length()), long2 = double(out.length());
                    const int frames1 = key.frame - before.frame, frames2 = after.frame - key.frame;
                    if (long1 < least || long2 < least || frames1 < 3 || frames2 < 3)
                        continue;
                    const double speed1 = long1 / frames1, speed2 = long2 / frames2, bend = double(V::dotProduct(in, out)) / (long1 * long2);
                    // A curve of the key's own may come to rest as well.
                    const auto calm = [](const Ease &ease, double speed) { return ease.kind == Ease::Curve && !ease.passesKeys() && speed < 0.1; };
                    const bool rests = (before.ease == Ease::Smooth || before.ease == Ease::EaseOut || calm(before.ease, before.ease.endSpeed()))
                        && (key.ease == Ease::Smooth || key.ease == Ease::EaseIn || calm(key.ease, key.ease.startSpeed()));
                    if (rests && bend > 0.6 && std::min(speed1, speed2) > 0.25 * std::max(speed1, speed2)) {
                        stop.frames << key.frame;
                        if (const double lost = std::min(speed1, speed2); lost > stop.lost)
                            stop.lost = lost, stop.where = key.value;
                    }
                    if (before.ease == Ease::Linear && key.ease == Ease::Linear && !turns && channel == Channel::Position)
                        corner(row, key, in / float(frames1), out / float(frames2));
                }
                if (!stop.frames.isEmpty())
                    byFamily[m_family[row]] << stop;
            }
        }
        for (auto &[family, list] : byFamily) {
            // The one that is seen most: of those that go somewhere the fastest.
            std::stable_sort(list.begin(), list.end(), [](const Stop &a, const Stop &b) { return std::tie(a.place, a.lost) > std::tie(b.place, b.lost); });
            const Stop &worst = list.first();
            Fault fault;
            fault.kind = "jerks";
            fault.code = "stops";
            fault.row = worst.row;
            fault.amount = worst.lost;
            fault.worst = worst.frames.first();
            for (int frame : worst.frames)
                fault.spans.append({frame, frame});
            if (worst.place && !trackFor(m_stored[worst.row].tracks, Channel::Along))
                fault.place = worst.where;
            for (const Stop &other : list)
                if (other.row != worst.row && !fault.also.contains(m_stored[other.row].name))
                    fault.also << m_stored[other.row].name;
            fault.text = QString("comes to a stop for one frame and goes on the same way (%1 a frame before and after)")
                             .arg(worst.place ? num(clean(worst.lost)) : degrees(worst.lost) + " degrees");
            fault.mend = "keys with the ease through pass without stopping";
            fault.weight = (worst.place ? 48 : 34) + std::min<qsizetype>(10, 2 * worst.frames.size());
            faults << fault;
        }
    }

    void corner(int row, const Key &key, const V &in, const V &out) {
        const float fast = std::max(in.length(), out.length()), changed = (out - in).length();
        if (changed < 0.75f * fast || std::min(in.length(), out.length()) < 0.2f * fast)
            return;
        // What meets something there has a reason to turn.
        if (const int body = m_bodyOf[row]; body >= 0)
            for (const FrameSeen &frame : m_seen.frames)
                if (std::abs(frame.frame - key.frame) <= std::max(1, m_seen.stride)
                    && (std::any_of(frame.touches.begin(), frame.touches.end(), [&](const Touch &touch) { return touch.body == body; })
                        || std::any_of(frame.into.begin(), frame.into.end(), [&](const Into &into) { return into.a == body || into.b == body; })))
                    return;
        const auto same = std::find_if(faults.begin(), faults.end(), [&](const Fault &fault) { return fault.code == "corner" && fault.row == row; });
        if (same != faults.end()) {
            same->spans.append({key.frame, key.frame});
            if (changed <= same->amount)
                return;
        }
        Fault fault;
        Fault &one = same != faults.end() ? *same : fault;
        one.kind = "jerks";
        one.code = "corner";
        one.row = row;
        one.amount = changed;
        one.worst = key.frame;
        one.place = key.value;
        one.text = QString("changes its way or its speed from one frame to the next, by %1 a frame").arg(num(clean(changed)));
        one.mend = "keys with the ease through go round in a curve";
        one.weight = 36;
        if (same == faults.end()) {
            one.spans.append({key.frame, key.frame});
            faults << fault;
        }
    }

    void trembles() {
        QSet<int> found;
        for (int i = 0; i < m_seen.rows.size(); ++i) {
            const int row = m_seen.rows[i];
            const std::vector<PoseAt> &poses = m_seen.poses[size_t(i)];
            const float size = sizeFor(row);
            for (const bool turns : {false, true}) {
                const float least = turns ? 1.0f : 0.003f * size;
                Fault fault;
                int run = 0;
                double sum = 0;
                const auto finish = [&](int frame) {
                    if (run >= 7) {
                        fault.spans.append({frame - run, frame});
                        fault.amount = std::max(fault.amount, sum / run);
                        fault.worst = frame - run;
                    }
                    run = 0;
                    sum = 0;
                };
                V before;
                for (size_t f = 1; f < poses.size(); ++f) {
                    const V step = turns ? turnBetween(poses[f - 1].turn, poses[f].turn) : poses[f].position - poses[f - 1].position;
                    const bool against = V::dotProduct(step, before) < -0.3f * step.length() * before.length();
                    if (against && std::min(step.length(), before.length()) > least && poses[f].visible) {
                        ++run;
                        sum += double(step.length());
                    } else {
                        finish(m_seen.first + int(f) - 1);
                    }
                    before = step;
                }
                finish(m_seen.last);
                if (fault.spans.isEmpty())
                    continue;
                found << row;
                bool passedOn = false;
                for (int above = m_parents[row], steps = 0; above >= 0 && steps < m_stored.size(); above = m_parents[above], ++steps)
                    passedOn = passedOn || found.contains(above);
                if (passedOn)
                    break;
                fault.kind = "jerks";
                fault.code = "trembles";
                fault.row = row;
                fault.place = poses[size_t(fault.worst - m_seen.first)].position;
                fault.text = QString("trembles, %1 back and forth at every frame").arg(turns ? degrees(fault.amount) + " degrees" : num(clean(fault.amount)));
                fault.weight = 45 + 40 * share(fault.amount, turns ? 20 : 0.05 * double(size));
                faults << fault;
                break;
            }
        }
    }

    // ---- what stands on what, and slides over it ----

    struct Standing {
        int from = 0, to = 0;
        double slid = 0, most = 0, way = 0;
        int mostAt = 0;
        V by, place;
    };
    using Stood = std::tuple<int, int, int>; // Body, part, on.

    void contacts() {
        std::map<Stood, QVector<Standing>> all;
        // Of each, the slides of the step it is at, so that the first and last of
        // a stand can be left out: a foot lands and leaves at some speed.
        std::map<Stood, QVector<std::pair<int, const Slip *>>> slips;
        std::map<std::tuple<int, int, int>, float> least; // By body, part and frame.
        const int gap = m_seen.stride;
        for (const FrameSeen &frame : m_seen.frames) {
            for (const Touch &touch : frame.touches) {
                QVector<Standing> &stood = all[{touch.body, touch.part, touch.on}];
                if (stood.isEmpty() || frame.frame > stood.last().to + gap) {
                    stood << Standing();
                    stood.last().from = frame.frame;
                    stood.last().place = touch.place;
                }
                stood.last().to = frame.frame;
            }
            for (const Slip &slip : frame.slips) {
                slips[{slip.body, slip.part, slip.on}] << std::pair(frame.frame, &slip);
                float &length = least.try_emplace({slip.body, slip.part, frame.frame}, slip.length).first->second;
                length = std::min(length, slip.length);
            }
        }
        // A leg that goes through another's is told of as that, and not as sliding on it.
        std::map<std::pair<int, int>, QVector<int>> through;
        for (const FrameSeen &frame : m_seen.frames)
            for (const Into &one : frame.into)
                if (m_seen.bodies[size_t(one.a)].skinned && m_seen.bodies[size_t(one.b)].skinned)
                    through[{one.a, one.b}] << frame.frame;
        const auto goesThrough = [&](int body, int on, const Standing &one) {
            const auto found = through.find({std::min(body, on), std::max(body, on)});
            return found != through.end() && std::any_of(found->second.cbegin(), found->second.cend(), [&](int frame) { return frame >= one.from && frame <= one.to; });
        };
        std::map<std::pair<int, int>, QVector<Fault>> slides; // By body and what it slides on.
        std::vector<std::pair<std::tuple<int, int, int>, QJsonObject>> order; // By the rows.
        for (auto &[key, stood] : all) {
            const auto [body, part, on] = key;
            const Body &own = m_seen.bodies[size_t(body)];
            const bool foot = own.skinned || followsBone(own.row);
            const int bone = boneOf(body, part);
            const bool steps = !foot && stepping(own, stood);
            qsizetype at = 0;
            const QVector<std::pair<int, const Slip *>> &its = slips[key];
            Fault fault;
            for (Standing &one : stood) {
                QVector<std::pair<int, const Slip *>> here;
                for (; at < its.size() && its[at].first < one.to; ++at)
                    if (its[at].first >= one.from)
                        here << its[at];
                // Nothing slides over the one thing while it stands still on another.
                here.removeIf([&](const std::pair<int, const Slip *> &step) { return step.second->length > 1.01f * least[{body, part, step.first}] + 1e-6f; });
                if (foot) {
                    // It comes and goes at some speed: that is the end of a step, not a
                    // slide. Two frames at either end are taken for that, so a foot
                    // that slides right up to where it leaves is told of by a little less.
                    const auto swings = [&](const std::pair<int, const Slip *> &step) { return step.second->length > 0.002f * own.size; };
                    for (int step = 0; step < 2 && !here.isEmpty() && one.from > m_seen.first && swings(here.first()); ++step)
                        here.removeFirst();
                    for (int step = 0; step < 2 && !here.isEmpty() && one.to < m_seen.last && swings(here.last()); ++step)
                        here.removeLast();
                }
                for (const auto &[frame, slip] : here) {
                    one.slid += double(slip->length);
                    one.by += slip->way;
                    if (slip->length > one.most) {
                        one.most = double(slip->length);
                        one.mostAt = frame;
                        one.place = slip->place;
                    }
                }
            }
            const bool rolls = !own.bends && wheel(own, on, stood);
            // In a heap everything touches everything, which nobody reads: of what only
            // brushes by, and of all, no more is kept than this.
            const bool stands = std::any_of(stood.cbegin(), stood.cend(), [&](const Standing &one) {
                return own.skinned ? one.to - one.from >= 2 && standsOn(body, bone, one) && !goesThrough(body, on, one) : lowest(body, one) && !tips(own.row, one.from, one.to) && !isSoft(own.row);
            });
            const bool kept = order.size() < (rolls || stands ? 6000 : 3000);
            contactsLeftOut += !kept;
            QJsonArray spans;
            for (const Standing &one : stood) {
                QJsonObject span{{"frames", QJsonArray{one.from, one.to}}, {"slides", clean(one.slid)}, {"at", vecJson(one.place)}};
                if (one.slid > 0)
                    span.insert("by", vecJson(one.by));
                if (kept)
                    spans << span;
                // A sole that gives a little isn't seen to slide, nor one that
                // brushes the ground as it goes by.
                if (foot && own.skinned && (!standsOn(body, bone, one) || goesThrough(body, on, one)))
                    continue;
                if (!foot && !steps && !own.waits)
                    continue;
                if (gap > motion::mostApart || one.slid < 0.012 * double(own.size) || one.to - one.from < 2 * gap)
                    continue;
                fault.spans.append({one.from, one.to});
                if (one.slid <= fault.amount)
                    continue;
                fault.amount = one.slid;
                fault.worst = one.mostAt;
                fault.place = one.place;
                fault.text = QString("slides %1 while it stands there (by %2), most at %3").arg(num(clean(one.slid)), vecText(one.by)).arg(one.mostAt);
                fault.more = {{"by", vecJson(one.by)}, {"standing", QJsonArray{one.from, one.to}}};
            }
            QJsonObject entry{{"object", ref(own.row)}, {"on", on < 0 ? QJsonValue() : QJsonValue(ref(m_seen.bodies[size_t(on)].row))}, {"stands", spans}};
            if (bone >= 0)
                entry.insert("bone", ref(bone));
            if (rolls)
                entry.insert("rolls", true);
            if (recorded(m_stored[own.row]) && !steps)
                entry.insert("recorded", true);
            // Whoever reads of contacts asks for feet, wheels and what is put down, not
            // for sails that go round on their hub or an arm that brushes a box.
            if (!rolls && !stands)
                entry.insert("brushes", true);
            if (kept)
                order.emplace_back(std::tuple(own.row, bone, on < 0 ? -1 : m_seen.bodies[size_t(on)].row), entry);
            if (fault.spans.isEmpty() || rolls)
                continue;
            fault.kind = "slides";
            fault.code = "foot";
            fault.row = own.row;
            fault.part = bone;
            fault.with = on < 0 ? -1 : m_seen.bodies[size_t(on)].row;
            fault.weight = 45 + 45 * share(fault.amount, 0.15 * double(own.size)) + std::min<qsizetype>(5, fault.spans.size());
            const int target = targetOf(bone >= 0 ? bone : own.row);
            fault.mend = target >= 0 ? QString("it goes where %1 goes: give that the same place at both ends of the stand").arg(m_stored[target].name)
                : bone >= 0 ? QString("a reach to a target that stands still keeps it there")
                            : QString("key it so that it keeps its place there");
            if (own.waits) {
                fault.code = "left";
                fault.text = QString("stays where it is while that moves on under it, by %1").arg(num(clean(fault.amount)));
                fault.mend = QString("with %1 as its parent it goes along").arg(m_stored[fault.with].name);
            }
            slides[{body, on}] << fault;
        }
        std::stable_sort(order.begin(), order.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
        for (const auto &one : order)
            touching << one.second;
        // A sole and the toes that go on from it slide as one.
        for (auto &[key, list] : slides) {
            std::stable_sort(list.begin(), list.end(), [](const Fault &a, const Fault &b) { return a.amount > b.amount; });
            QVector<Fault> kept;
            for (const Fault &one : std::as_const(list)) {
                const auto goesWith = [&](const Fault &other) {
                    if (one.part < 0 || other.part < 0)
                        return false;
                    const bool near = hangsFrom(m_parents, one.part, other.part) || hangsFrom(m_parents, other.part, one.part);
                    return near && std::any_of(one.spans.cbegin(), one.spans.cend(), [&](const QPair<int, int> &a) {
                               return std::any_of(other.spans.cbegin(), other.spans.cend(), [&](const QPair<int, int> &b) { return a.first <= b.second && b.first <= a.second; });
                           });
                };
                const auto with = std::find_if(kept.begin(), kept.end(), goesWith);
                if (with == kept.end())
                    kept << one;
                else
                    with->also << m_stored[one.part].name;
            }
            faults << kept;
        }
    }

    // A foot or a hand can stand, and so can whatever is the lowest of a body; a
    // shin that goes along a box only brushes it.
    bool standsOn(int body, int bone, const Standing &one) const {
        const Body &own = m_seen.bodies[size_t(body)];
        const bool ends = std::none_of(own.bones.cbegin(), own.bones.cend(), [&](int other) { return other >= 0 && other != bone && m_parents[other] == bone; });
        return ends || lowest(body, one);
    }
    // Whether it touches there with its underside.
    bool lowest(int body, const Standing &one) const {
        const BodyAt *at = bodyAt(body, one.mostAt ? one.mostAt : one.from);
        return at && one.place.y() < at->box.min.y() + 0.08f * m_seen.bodies[size_t(body)].size;
    }

    // Whether it tips over meanwhile, by more than half a degree a frame, as a sail
    // does that goes by a door: what stands keeps its underside down.
    bool tips(int row, int from, int to) const {
        if (m_at[row] < 0)
            return false;
        const std::vector<PoseAt> &poses = m_seen.poses[size_t(m_at[row])];
        to = std::min(std::max(to, from + 1), m_seen.last);
        const V before = poses[size_t(from - m_seen.first)].turn.rotatedVector(V(0, 1, 0)), after = poses[size_t(to - m_seen.first)].turn.rotatedVector(V(0, 1, 0));
        return qRadiansToDegrees(std::acos(std::clamp(V::dotProduct(before, after), -1.0f, 1.0f))) > 0.5f * float(to - from);
    }

    // A thing that is put down and lifted while what it hangs from goes on, as the
    // leg of something made of solid parts.
    bool stepping(const Body &own, const QVector<Standing> &stood) const {
        const int parent = m_parents[own.row];
        if (own.bends || parent < 0 || m_at[parent] < 0)
            return false;
        return stood.size() > 1;
    }

    // Whether it rolls, and if it turns too much or too little for how far it goes, that is a fault.
    bool wheel(const Body &own, int on, const QVector<Standing> &stood) {
        const int at = m_at[own.row];
        if (at < 0)
            return false;
        const std::vector<PoseAt> &poses = m_seen.poses[size_t(at)];
        const int under = on < 0 ? -1 : m_seen.bodies[size_t(on)].row;
        const std::vector<PoseAt> *its = under >= 0 && m_at[under] >= 0 ? &m_seen.poses[size_t(m_at[under])] : nullptr;
        double turned = 0, rolled = 0, went = 0, slid = 0;
        Fault fault;
        for (const Standing &one : stood) {
            for (int frame = one.from; frame < one.to; ++frame) {
                const size_t f = size_t(frame - m_seen.first);
                V gone = poses[f + 1].position - poses[f].position;
                if (its)
                    gone -= (*its)[f + 1].position - (*its)[f].position;
                gone.setY(0);
                if (gone.length() < 1e-6f * own.size)
                    continue;
                went += double(gone.length());
                const V spin = turnBetween(poses[f].turn, poses[f + 1].turn);
                turned += double(spin.length());
                // Forward is a turn about the way across: up × ahead.
                rolled += double(V::dotProduct(spin, V::crossProduct(V(0, 1, 0), gone.normalized())));
            }
            slid += one.slid;
            fault.spans.append({one.from, one.to});
        }
        static const QRegularExpression named("wheel|tyre|tire(?!d)|hjul", QRegularExpression::CaseInsensitiveOption);
        const bool isWheel = m_stored[own.row].name.contains(named);
        const bool rolls = std::abs(rolled) > 45 && std::abs(rolled) > 0.6 * turned;
        if (went < 0.3 * double(own.size) || (!rolls && !isWheel))
            return rolls;
        if (m_seen.stride > motion::mostApart || recorded(m_stored[own.row]) || slid < 0.12 * went)
            return rolls;
        const Standing &worst = *std::max_element(stood.begin(), stood.end(), [](const Standing &a, const Standing &b) { return a.slid < b.slid; });
        const double radius = double(poses[size_t(worst.mostAt - m_seen.first)].position.y() - worst.place.y());
        fault.kind = "slides";
        fault.code = "wheel";
        fault.row = own.row;
        fault.with = under;
        fault.amount = slid;
        fault.worst = std::max(worst.mostAt, worst.from);
        fault.place = worst.place;
        fault.text = QString(rolls ? "slides %1 as it rolls %2" : "slides %1 as it goes %2").arg(num(clean(slid)), num(clean(went)));
        if (radius > 0.01 * double(own.size)) {
            const double wanted = qRadiansToDegrees(went / radius);
            fault.text += QString(": it turns %1 degrees where %2 would roll").arg(degrees(rolled), degrees(wanted));
            fault.more = {{"turns", clean(rolled)}, {"wouldRoll", clean(wanted)}};
        }
        fault.weight = 45 + 40 * share(slid / went, 1);
        faults << fault;
        return rolls;
    }

    // ---- what goes into what ----

    // The target that a hand or a foot goes to, or -1.
    int targetOf(int row) const { return m_reachOf.value(row, m_parents[row] >= 0 ? m_reachOf.value(m_parents[row], -1) : -1); }
    // What would part the two: how far the first is to move, and what moves it.
    void partThem(Fault *fault, const V &out) const {
        if (out.isNull())
            return;
        const int row = fault->part >= 0 ? fault->part : fault->row, target = targetOf(row);
        fault->mend = QString("moving %1 by %2 there would part them").arg(m_stored[row].name, vecText(out));
        if (target >= 0)
            fault->mend += QString("; it goes where %1 goes").arg(m_stored[target].name);
        fault->more.insert("out", vecJson(out));
    }

    // Whether a stretch of being in something is a thing that comes out of the
    // ground, or goes down into it: at one end of it, it is wholly under there.
    bool comesOut(int body, const std::function<std::optional<describing::Box>(int)> &ground, int from, int to) const {
        const float tolerance = m_seen.bodies[size_t(body)].tolerance;
        const auto under = [&](int frame) {
            const BodyAt *own = bodyAt(body, frame);
            const std::optional<describing::Box> over = ground(frame);
            if (!own || !own->visible || !own->box.valid())
                return false;
            // The ground at y = 0 has no end.
            return own->box.max.y() < (over ? over->max.y() : 0) + tolerance
                && (!over || (own->box.min.x() > over->min.x() - tolerance && own->box.max.x() < over->max.x() + tolerance
                              && own->box.min.z() > over->min.z() - tolerance && own->box.max.z() < over->max.z() + tolerance));
        };
        const auto end = [&](int inside, int outside) {
            const BodyAt *own = bodyAt(body, outside);
            return under(outside < m_seen.first || outside > m_seen.last || !own || !own->visible ? inside : outside);
        };
        return end(from, from - m_seen.stride) || end(to, to + m_seen.stride);
    }

    // Whether it grows or shrinks by much as it goes, as puffs of smoke do.
    bool isSoft(int row) const {
        if (m_at[row] < 0)
            return false;
        float least = std::numeric_limits<float>::max(), most = 0;
        for (const PoseAt &pose : m_seen.poses[size_t(m_at[row])])
            if (pose.visible)
                least = std::min(least, pose.scale.length()), most = std::max(most, pose.scale.length());
        return most > 1.3f * least;
    }

    // How large a body gets: a puff begins as next to nothing.
    float largest(int body) const {
        float most = 0;
        if (m_mover[body] >= 0)
            for (const FrameSeen &frame : m_seen.frames)
                if (const BodyAt &at = frame.bodies[m_mover[body]]; at.visible && at.box.valid())
                    most = std::max({most, at.box.size().x(), at.box.size().y(), at.box.size().z()});
        return most;
    }

    void into() {
        struct Pair {
            Spans spans;
            const Into *deepest = nullptr;
            int worst = 0;
            QVector<std::pair<int, const Into *>> all;
        };
        const auto smaller = [&](int a, int b) { return b < 0 ? m_seen.bodies[size_t(a)].size : std::min(m_seen.bodies[size_t(a)].size, m_seen.bodies[size_t(b)].size); };
        std::map<std::pair<int, int>, float> rest, first;
        for (const Into &one : m_seen.restInto)
            rest[{one.a, one.b}] = one.depth;
        std::map<std::pair<int, int>, int> times;
        for (const FrameSeen &frame : m_seen.frames)
            for (const Into &one : frame.into) {
                if (&frame == &m_seen.frames.front())
                    first[{one.a, one.b}] = one.depth;
                // Where it wasn't looked at as the motion begins, it is as made where it is first seen.
                else if (m_seen.notBegun.count({one.a, one.b}))
                    first.try_emplace({one.a, one.b}, one.depth);
                ++times[{one.a, one.b}];
            }
        // How deep is as it was made: as it is where the motion begins, and for
        // those that belong together as it is at rest.
        std::map<std::pair<int, int>, float> made, asMade;
        for (const auto &[pair, frames] : times) {
            const int rowA = m_seen.bodies[size_t(pair.first)].row, rowB = m_seen.bodies[size_t(pair.second)].row;
            const float begins = first.count(pair) ? first[pair] : 0, small = smaller(pair.first, pair.second);
            const bool kin = m_family[rowA] == m_family[rowB];
            float base = kin ? std::max(begins, rest.count(pair) ? rest[pair] : 0) : begins;
            // Parts that are joined turn in each other.
            const bool softA = isSoft(rowA), softB = isSoft(rowB);
            if (softA && softB)
                ++soft;
            if (softA && softB)
                base = std::numeric_limits<float>::max();
            else if (softA || softB)
                base += 0.3f * std::max(small, largest(softA ? pair.first : pair.second));
            else if (kin && base > 0 && (hangsFrom(m_parents, rowA, rowB) || hangsFrom(m_parents, rowB, rowA)))
                base = std::max(base * 1.5f, base + 0.15f * small);
            else if (base > 0)
                base = 1.25f * base + 0.05f * small;
            made[pair] = base;
            asMade[pair] = kin ? std::max(begins, rest.count(pair) ? rest[pair] : 0) : begins;
        }
        std::map<std::pair<int, int>, Pair> pairs;
        std::map<int, QVector<std::pair<int, float>>> under; // Below y = 0, by body.
        for (const FrameSeen &frame : m_seen.frames) {
            for (const Into &one : frame.into) {
                const std::pair<int, int> key(one.a, one.b);
                const float tolerance = std::max(2 * std::min(m_seen.bodies[size_t(one.a)].tolerance, m_seen.bodies[size_t(one.b)].tolerance), 0.008f * smaller(one.a, one.b));
                if (one.depth > made[key] + tolerance)
                    pairs[key].all << std::pair(frame.frame, &one);
            }
            if (m_seen.ground)
                for (int i = 0; i < m_seen.movers.size(); ++i) {
                    const Body &own = m_seen.bodies[size_t(m_seen.movers[i])];
                    const BodyAt &body = frame.bodies[i];
                    if (body.visible && body.box.valid() && m_told[own.row] && !m_stored[own.row].isBone())
                        if (const float depth = -body.box.min.y(); depth > std::max(2 * own.tolerance, 0.008f * own.size))
                            under[m_seen.movers[i]] << std::pair(frame.frame, depth);
                }
        }
        QSet<int> emerged;
        for (auto it = pairs.begin(); it != pairs.end();) {
            Pair &pair = it->second;
            const auto [a, b] = it->first;
            const auto boxOf = [&](int body) {
                return [this, body = body](int frame) -> std::optional<describing::Box> {
                    const BodyAt *at = bodyAt(body, frame);
                    return at ? at->box : m_seen.bodies[size_t(body)].still;
                };
            };
            Spans all;
            for (const auto &[frame, one] : std::as_const(pair.all))
                extend(&all, frame, frame, m_seen.stride);
            for (const auto &[from, to] : std::as_const(all)) {
                // The ground is wide, and stands still.
                const auto outOf = [&](int body, int ground) {
                    const Body &wide = m_seen.bodies[size_t(ground)];
                    return !wide.moves && std::max(wide.still.size().x(), wide.still.size().z()) > 2 * m_seen.bodies[size_t(body)].size && comesOut(body, boxOf(ground), from, to);
                };
                if (outOf(a, b) || outOf(b, a)) {
                    const int body = outOf(a, b) ? a : b;
                    if (!emerged.contains(body))
                        emerging << QJsonObject{{"object", ref(m_seen.bodies[size_t(body)].row)}, {"from", ref(m_seen.bodies[size_t(body == a ? b : a)].row)}, {"frames", QJsonArray{from, to}}};
                    emerged << body;
                    continue;
                }
                // What was simulated is pushed out again within a frame or two.
                const auto brief = [&](int body) { return recorded(m_stored[m_seen.bodies[size_t(body)].row]) && to - from <= 1; };
                float most = 0;
                for (const auto &[frame, one] : std::as_const(pair.all))
                    if (frame >= from && frame <= to)
                        most = std::max(most, one->depth);
                if ((brief(a) || brief(b)) && most < 0.06f * smaller(a, b))
                    continue;
                pair.spans.append({from, to});
                for (const auto &[frame, one] : std::as_const(pair.all))
                    if (frame >= from && frame <= to && (!pair.deepest || one->depth > pair.deepest->depth))
                        pair.deepest = one, pair.worst = frame;
            }
            it = pair.spans.isEmpty() ? pairs.erase(it) : std::next(it);
        }
        for (const auto &[pair, frames] : times)
            if (!pairs.count(pair) && frames > 0 && made[pair] > 0 && !(isSoft(m_seen.bodies[size_t(pair.first)].row) && isSoft(m_seen.bodies[size_t(pair.second)].row)))
                already << QJsonObject{{"a", ref(m_seen.bodies[size_t(pair.first)].row)}, {"b", ref(m_seen.bodies[size_t(pair.second)].row)}};
        QSet<int> intoFloor;
        for (const auto &[key, pair] : pairs) {
            // What hangs from the other, or moves, or else the smaller, is what goes into the other.
            const Body &a = m_seen.bodies[size_t(key.first)], &b = m_seen.bodies[size_t(key.second)];
            const bool hangs = hangsFrom(m_parents, a.row, b.row), carries = hangsFrom(m_parents, b.row, a.row);
            const bool swap = hangs || carries ? carries : a.moves != b.moves ? b.moves : b.size < a.size;
            const Body &one = swap ? b : a, &other = swap ? a : b;
            const float base = made[key];
            Fault fault;
            fault.kind = "into";
            fault.code = "pair";
            fault.row = one.row;
            fault.part = boneOf(swap ? key.second : key.first, swap ? pair.deepest->partB : pair.deepest->partA);
            fault.with = other.row;
            fault.withPart = boneOf(swap ? key.first : key.second, swap ? pair.deepest->partA : pair.deepest->partB);
            fault.spans = pair.spans;
            fault.worst = pair.worst;
            fault.amount = double(pair.deepest->depth);
            fault.place = pair.deepest->place;
            fault.text = QString("%1 deep at %2").arg(num(clean(fault.amount))).arg(pair.worst);
            if (asMade[key] > 0)
                fault.text += QString(", where they were made %1 deep").arg(num(clean(double(asMade[key]))));
            fault.weight = 48 + 42 * share(fault.amount - double(base), 0.12 * double(smaller(key.first, key.second))) * (base > 0 ? 0.6 : 1);
            partThem(&fault, swap ? -pair.deepest->out : pair.deepest->out);
            if (!other.moves && other.size > 2 * one.size)
                intoFloor << one.row;
            faults << fault;
        }
        // What is in what lies on the ground needn't be told again as below it.
        std::map<int, QVector<Fault>> below;
        for (const auto &[body, list] : under) {
            const Body &own = m_seen.bodies[size_t(body)];
            // One that begins under the floor and stays there was put there.
            const float most = std::max_element(list.begin(), list.end(), [](const auto &a, const auto &b) { return a.second < b.second; })->second;
            const bool stays = size_t(list.size()) == m_seen.frames.size() && list.first().second > 0.8f * most;
            if (intoFloor.contains(own.row) || stays)
                continue;
            Fault fault;
            fault.kind = "into";
            fault.code = "floor";
            fault.row = own.row;
            fault.with = -1;
            Spans all;
            for (const auto &[frame, depth] : list)
                extend(&all, frame, frame, m_seen.stride);
            for (const auto &[from, to] : std::as_const(all)) {
                if (comesOut(body, [](int) { return std::nullopt; }, from, to)) {
                    if (!emerged.contains(body))
                        emerging << QJsonObject{{"object", ref(own.row)}, {"from", QJsonValue()}, {"frames", QJsonArray{from, to}}};
                    emerged << body;
                    continue;
                }
                float most = 0;
                for (const auto &[frame, depth] : list)
                    if (frame >= from && frame <= to)
                        most = std::max(most, depth);
                if (recorded(m_stored[own.row]) && to - from <= 1 && most < 0.06f * own.size)
                    continue;
                fault.spans.append({from, to});
                for (const auto &[frame, depth] : list)
                    if (frame >= from && frame <= to && double(depth) > fault.amount)
                        fault.amount = double(depth), fault.worst = frame;
            }
            if (fault.spans.isEmpty())
                continue;
            const BodyAt *deepest = bodyAt(body, fault.worst);
            const describing::Box &box = deepest->box;
            fault.place = V(box.center().x(), box.min.y(), box.center().z());
            fault.text = QString("%1 deep at %2").arg(num(clean(fault.amount))).arg(fault.worst);
            partThem(&fault, V(0, float(fault.amount), 0));
            fault.weight = 50 + 42 * share(fault.amount, 0.12 * double(own.size));
            faults << fault;
        }
    }

    void folds() {
        std::map<std::tuple<int, int, int>, float> rest;
        for (const Fold &one : m_seen.restFolds)
            rest[{one.body, one.partA, one.partB}] = one.depth;
        std::map<std::tuple<int, int, int>, Fault> found;
        for (const FrameSeen &frame : m_seen.frames)
            for (const Fold &one : frame.folds) {
                const Body &own = m_seen.bodies[size_t(one.body)];
                const std::tuple<int, int, int> key(one.body, one.partA, one.partB);
                if (one.depth < (rest.count(key) ? 1.25f * rest[key] : 0) + 0.008f * own.size)
                    continue;
                Fault &fault = found[key];
                fault.row = own.row;
                fault.part = boneOf(one.body, one.partB);
                fault.withPart = boneOf(one.body, one.partA);
                extend(&fault.spans, frame.frame, frame.frame, m_seen.stride);
                if (double(one.depth) <= fault.amount)
                    continue;
                fault.amount = double(one.depth);
                fault.worst = frame.frame;
                fault.place = one.place;
                partThem(&fault, -one.out);
            }
        // A forearm in the belly has the hand in it as well: one is told of.
        QVector<Fault> list;
        for (auto &[key, fault] : found)
            list << fault;
        std::stable_sort(list.begin(), list.end(), [](const Fault &a, const Fault &b) { return a.amount > b.amount; });
        QVector<Fault> kept;
        for (Fault &one : list) {
            const auto linked = [&](int a, int b) { return a == b || m_parents[a] == b || m_parents[b] == a; };
            const auto with = std::find_if(kept.begin(), kept.end(), [&](const Fault &other) {
                return other.row == one.row
                    && ((linked(other.part, one.part) && linked(other.withPart, one.withPart)) || (linked(other.part, one.withPart) && linked(other.withPart, one.part)));
            });
            if (with != kept.end())
                continue;
            one.kind = "into";
            one.code = "itself";
            one.with = one.row;
            one.text = QString("%1 deep at %2").arg(num(clean(one.amount))).arg(one.worst);
            one.weight = 44 + 40 * share(one.amount, 0.06 * double(sizeFor(one.row)));
            kept << one;
        }
        faults << kept;
    }

    // ---- what stands on air ----

    void hovers() {
        // A body and all that belongs to it stands if any of it does.
        std::map<int, QVector<std::pair<int, const Gap *>>> gaps;
        for (const FrameSeen &frame : m_seen.frames) {
            QSet<int> held;
            for (const Touch &touch : frame.touches)
                held << m_family[m_seen.bodies[size_t(touch.body)].row];
            for (const Into &one : frame.into) {
                const int rowA = m_seen.bodies[size_t(one.a)].row, rowB = one.b < 0 ? -1 : m_seen.bodies[size_t(one.b)].row;
                if (rowB < 0 || m_family[rowA] != m_family[rowB] || !m_seen.bodies[size_t(one.a)].moves || !m_seen.bodies[size_t(one.b)].moves) {
                    held << m_family[rowA];
                    if (rowB >= 0)
                        held << m_family[rowB];
                }
            }
            std::map<int, const Gap *> least;
            for (const Gap &gap : frame.gaps) {
                const int family = m_family[m_seen.bodies[size_t(gap.body)].row];
                if (held.contains(family))
                    continue;
                const Gap *&one = least[family];
                if (!one || gap.gap < one->gap)
                    one = &gap;
            }
            for (const auto &[family, gap] : least)
                gaps[family] << std::pair(frame.frame, gap);
        }
        const int enough = std::max(6, m_timing.fps / 3);
        for (const auto &[family, list] : gaps) {
            const float size = m_familySize[family];
            Fault fault;
            // Something in the air rises and falls; what keeps one small height
            // for a while was meant to stand.
            for (qsizetype i = 0; i < list.size();) {
                qsizetype j = i;
                const float height = list[i].second->gap;
                const auto keeps = [&](qsizetype k) {
                    const float gap = list[k].second->gap;
                    return gap > 0 && gap < 0.05f * size && std::abs(gap - height) < std::max(0.15f * height, 0.004f * size);
                };
                while (j < list.size() && keeps(j) && (j == i || list[j].first - list[j - 1].first <= m_seen.stride))
                    ++j;
                if (j > i && list[j - 1].first - list[i].first + 1 >= enough) {
                    extend(&fault.spans, list[i].first, list[j - 1].first, m_seen.stride);
                    for (qsizetype k = i; k < j; ++k)
                        if (const Gap *gap = list[k].second; double(gap->gap) > fault.amount) {
                            fault.amount = double(gap->gap);
                            fault.worst = list[k].first;
                            fault.row = m_seen.bodies[size_t(gap->body)].row;
                            fault.with = gap->over < 0 ? -1 : m_seen.bodies[size_t(gap->over)].row;
                        }
                }
                i = std::max(i + 1, j);
            }
            if (fault.spans.isEmpty())
                continue;
            fault.kind = "hovers";
            const BodyAt &body = m_seen.frames[size_t((fault.worst - m_seen.first) / m_seen.stride)].bodies[m_mover[m_bodyOf[fault.row]]];
            fault.place = V(body.box.center().x(), body.box.min.y(), body.box.center().z());
            fault.text = QString("%1 over it at %2, and touches nothing").arg(num(clean(fault.amount))).arg(fault.worst);
            fault.weight = 46 + 25 * share(fault.amount, 0.05 * double(size));
            faults << fault;
        }
    }

    // ---- what bends ----

    void bends() {
        std::map<std::pair<int, int>, Fault> joints;
        std::map<int, Fault> stretched;
        for (const FrameSeen &frame : m_seen.frames) {
            for (const Joint &one : frame.joints) {
                if (one.share > 0.55f)
                    continue;
                Fault &fault = joints[{one.body, one.part}];
                extend(&fault.spans, frame.frame, frame.frame, m_seen.stride);
                const double lost = 1 - double(one.share);
                if (lost <= fault.amount)
                    continue;
                fault.amount = lost;
                fault.worst = frame.frame;
                fault.place = one.place;
            }
            for (const Stretch &one : frame.stretches) {
                if (one.times < 2.5f || one.count < 3)
                    continue;
                Fault &fault = stretched[one.body];
                extend(&fault.spans, frame.frame, frame.frame, m_seen.stride);
                if (double(one.times) <= fault.amount)
                    continue;
                fault.amount = double(one.times);
                fault.worst = frame.frame;
                fault.place = one.place;
                fault.part = boneOf(one.body, one.part);
                fault.more = {{"edges", one.count}};
            }
        }
        for (auto &[key, fault] : joints) {
            const SceneObject &object = m_stored[m_seen.bodies[size_t(key.first)].row];
            const bool linear = std::any_of(object.modifiers.cbegin(), object.modifiers.cend(), [](const Modifier &one) {
                return one.enabled && one.type == Modifier::Skin && one.method == SkinMethod::Linear;
            });
            fault.kind = "bends";
            fault.code = "room";
            fault.row = m_seen.bodies[size_t(key.first)].row;
            fault.part = boneOf(key.first, key.second);
            fault.text = QString("loses %1% of its volume where that joint is, at %2").arg(int(std::lround(100 * std::min(1.0, fault.amount)))).arg(fault.worst);
            fault.mend = linear ? "skin it again with \"method\": \"volume\", or bend and twist it less" : "bend and twist it less, or share the turn with the bone above";
            fault.weight = 38 + 40 * share(fault.amount - 0.4, 0.5);
            faults << fault;
        }
        for (auto &[body, fault] : stretched) {
            fault.kind = "bends";
            fault.code = "stretch";
            fault.row = m_seen.bodies[size_t(body)].row;
            fault.text = QString("is stretched to %1 times its length there at %2").arg(num(clean(fault.amount))).arg(fault.worst);
            fault.mend = "look at the weights there: points that one bone should hold are held by another";
            fault.weight = 40 + 40 * share(fault.amount - 2.5, 4);
            faults << fault;
        }
    }

    // ---- ends that don't meet ----

    void loops() {
        const int count = m_seen.count();
        if (count < 6)
            return;
        struct End {
            int row = -1;
            double off = 0, turned = 0, sized = 0, jolt = 0, jolted = 0;
            bool goes = false, meets = false;
        };
        std::map<int, QVector<End>> groups;
        QHash<int, int> bonesIn;
        for (int row : m_seen.rows)
            if (m_stored[row].isBone())
                ++bonesIn[m_family[row]];
        // Who walks on goes on with all that is his: how far that is, is told by the
        // bone that has none above it.
        QHash<int, V> travel;
        for (int row : m_seen.rows)
            if (m_stored[row].isBone() && bonesIn.value(m_family[row]) >= 3 && !travel.contains(m_family[row]) && hasSkinnedChild(row)) {
                const std::vector<PoseAt> &poses = m_seen.poses[size_t(m_at[row])];
                V gone = poses.back().position - poses.front().position;
                travel.insert(m_family[row], gone.length() > 0.1f * sizeFor(row) ? gone : V());
            }
        for (int i = 0; i < m_seen.rows.size(); ++i) {
            const int row = m_seen.rows[i];
            if (m_stored[row].hasMesh() && m_seen.bodies.size() && m_bodyOf[row] >= 0 && m_seen.bodies[size_t(m_bodyOf[row])].skinned)
                continue;
            // Of things that go along with others, those are told of.
            if (m_stored[row].tracks.isEmpty() && !hasRig(m_stored[row]))
                continue;
            if (!m_options.loop && recorded(m_stored[row]))
                continue;
            const std::vector<PoseAt> &poses = m_seen.poses[size_t(i)];
            const double size = double(sizeFor(row));
            double range = 0, swing = 0;
            for (const PoseAt &pose : poses) {
                range = std::max(range, double((pose.position - poses.front().position).length()));
                swing = std::max(swing, double(turnBetween(poses.front().turn, pose.turn).length()));
            }
            if (range < 0.01 * size && swing < 2)
                continue;
            const PoseAt &first = poses.front(), &last = poses.back(), &second = poses[1], &before = poses[poses.size() - 2];
            const V gone = last.position - first.position - travel.value(m_family[row]);
            const V turned = turnBetween(first.turn, last.turn);
            const V leaves = second.position - first.position, comes = last.position - before.position;
            const V spins = turnBetween(first.turn, second.turn), spun = turnBetween(before.turn, last.turn);
            End end;
            end.row = row;
            // The frame after the last may be the first as well as the last itself.
            end.off = double(std::min(gone.length(), (gone + comes).length()));
            end.turned = double(std::min(turned.length(), (turned + spun).length()));
            end.sized = double((last.scale - first.scale).length()) / std::max(1e-6, double(first.scale.length()));
            end.jolt = double((leaves - comes).length());
            end.jolted = double((spins - spun).length());
            end.meets = end.off <= std::max(1e-4 * size, 0.002 * range + 0.35 * double(comes.length()) * (gone.length() > (gone + comes).length()))
                && end.turned <= std::max(0.2, 0.35 * double(spun.length()) * (turned.length() > (turned + spun).length())) && end.sized < 1e-3;
            groups[bonesIn.value(m_family[row]) >= 3 ? m_family[row] : -1] << end;
        }
        for (const auto &[group, ends] : groups) {
            const auto meeting = std::count_if(ends.cbegin(), ends.cend(), [](const End &end) { return end.meets; });
            // Unasked, only where nearly all come back is what doesn't a mistake.
            if (!m_options.loop && (meeting < 4 || meeting < 0.75 * double(ends.size()) || meeting == ends.size()))
                continue;
            for (const End &end : ends) {
                const double size = double(sizeFor(end.row));
                const std::vector<PoseAt> &poses = m_seen.poses[size_t(m_at[end.row])];
                Fault fault;
                fault.kind = "loops";
                fault.row = end.row;
                fault.spans.append({m_seen.first, m_seen.first});
                fault.spans.append({m_seen.last, m_seen.last});
                fault.worst = m_seen.last;
                fault.place = poses.back().position;
                if (!end.meets) {
                    fault.code = "place";
                    fault.amount = end.off > 1e-3 * size ? end.off : end.turned > 0.2 ? end.turned : end.sized;
                    QStringList said;
                    if (end.off > 1e-3 * size)
                        said << num(clean(end.off)) + " away";
                    if (end.turned > 0.2)
                        said << degrees(end.turned) + " degrees round";
                    if (end.sized >= 1e-3)
                        said << num(clean(100 * end.sized)) + "% another size";
                    if (said.isEmpty())
                        continue;
                    fault.text = "ends " + said.join(" and ") + " from where it began";
                    fault.mend = QString("give it the values of frame %1 at %2").arg(m_seen.first).arg(m_seen.last);
                    fault.more = {{"away", clean(end.off)}, {"turned", clean(end.turned)}};
                    fault.weight = 46 + 34 * std::max(share(end.off, 0.2 * size), share(end.turned, 45));
                } else if (m_options.loop && passedOnJolt(end.row, ends)) {
                    continue;
                } else if (m_options.loop && (end.jolt > 0.004 * size || end.jolted > 1.5) && jolts(poses, end.jolt, end.jolted)) {
                    fault.code = "speed";
                    fault.amount = end.jolt > 0.004 * size ? end.jolt : end.jolted;
                    fault.text = QString("comes back to its place but not at the speed it left with: %1 a frame between them")
                                     .arg(end.jolt > 0.004 * size ? num(clean(end.jolt)) : degrees(end.jolted) + " degrees");
                    fault.mend = "the last key and the first need the same way on: linear, or a turning point";
                    fault.weight = 42;
                } else {
                    continue;
                }
                faults << fault;
            }
        }
    }

    // Whether the change of speed where the loop closes is much of all its speed.
    static bool jolts(const std::vector<PoseAt> &poses, double jolt, double jolted) {
        double fastest = 0, spin = 0;
        for (size_t f = 1; f < poses.size(); ++f) {
            fastest = std::max(fastest, double((poses[f].position - poses[f - 1].position).length()));
            spin = std::max(spin, double(turnBetween(poses[f - 1].turn, poses[f].turn).length()));
        }
        return jolt > 0.4 * fastest || jolted > 0.4 * spin;
    }
    template <typename Ends>
    bool passedOnJolt(int row, const Ends &ends) const {
        for (int above = m_parents[row], steps = 0; above >= 0 && steps < m_stored.size(); above = m_parents[above], ++steps)
            for (const auto &end : ends)
                if (end.row == above && end.jolt + end.jolted / 45 > 0 && jolts(m_seen.poses[size_t(m_at[above])], end.jolt, end.jolted))
                    return true;
        return false;
    }
    bool hasSkinnedChild(int row) const {
        return std::any_of(m_seen.bodies.begin(), m_seen.bodies.end(), [&](const Body &body) { return body.bones.contains(row); });
    }

    // ---- how it is filmed ----

    void lens() {
        for (const LensFault &one : std::as_const(seenThrough.faults)) {
            Fault fault;
            fault.kind = one.kind, fault.code = one.code, fault.row = one.row;
            fault.spans.append({one.from, one.to});
            fault.worst = one.worst, fault.amount = one.amount, fault.weight = one.weight;
            fault.text = one.text, fault.mend = one.mend;
            faults << fault;
        }
    }

    // ---- what is meant ----

    void accept() {
        QHash<QString, double> cases;
        for (const Rule &rule : m_options.rules)
            for (auto it = rule.cases.cbegin(); it != rule.cases.cend(); ++it)
                cases.insert(it.key(), it.value());
        const auto key = [&](int row) { return row < 0 ? QString("-") : m_stored[row].key; };
        for (Fault &one : faults) {
            one.key = one.kind + ':' + one.code + ' ' + key(one.row) + (one.part >= 0 ? '/' + key(one.part) : QString());
            if (one.with >= -1)
                one.key += ' ' + key(one.with) + (one.withPart >= 0 && one.with == one.row ? '/' + key(one.withPart) : QString());
            const auto known = cases.constFind(one.key);
            if (known == cases.constEnd())
                continue;
            // Quiet while it is no worse than it was.
            if (one.amount <= 1.1 * *known + 1e-6)
                one.accepted = true;
            else
                one.was = *known;
        }
    }

    const QVector<SceneObject> &m_stored;
    const Timing m_timing;
    const MotionOptions &m_options;
    const Measured &m_seen;
    const QVector<bool> m_told;
    const QVector<int> m_parents, m_family;
    QVector<int> m_at, m_bodyOf, m_mover; // Of a row its place in rows, its body; of a body its place among the movers.
    QVector<float> m_familySize;
    float m_sceneSize = 1;
    std::vector<QVector<int>> m_sources; // What each row goes by.
    QHash<int, int> m_reachOf;           // The target of the limb a bone is in.
    QHash<int, QVector<int>> m_limbs, m_short; // By its end, the bones of a limb, and the frames it is too short in.
};

} // namespace

QJsonObject motionReport(const QVector<SceneObject> &stored, const Timing &timing, const MotionOptions &options, const QString &file) {
    // Who is asked about has bones and targets, and it is those that move. Of a
    // bone what its body does with it is told as well.
    QVector<bool> wanted(stored.size(), options.only.isEmpty()), told = wanted;
    const QVector<int> family = options.only.isEmpty() ? QVector<int>() : families(stored);
    for (int row : options.only) {
        if (row < 0 || row >= stored.size())
            continue;
        wanted[row] = told[row] = true;
        for (int other = 0; other < stored.size(); ++other) {
            if (family[other] != family[row])
                continue;
            if (stored[row].hasSkin() && !stored[other].hasMesh())
                wanted[other] = told[other] = true;
            else if (!stored[row].hasMesh() && (!stored[other].hasMesh() || stored[other].hasSkin()))
                told[other] = true;
        }
    }
    const auto isWanted = [&](const QJsonObject &one) {
        for (const char *part : {"object", "bone", "with", "withBone", "on"})
            if (const QJsonValue ref = one.value(QLatin1String(part)); ref.isObject() && wanted[ref["index"].toInt()])
                return true;
        return false;
    };
    const auto ofWanted = [&](const QJsonArray &list) {
        QJsonArray kept;
        for (const QJsonValue &one : list)
            if (isWanted(one.toObject()))
                kept << one;
        return kept;
    };
    const Measured seen = measured(stored, options.first, options.last, told, options.work);
    Judge judge(stored, timing, options, seen, told);
    // Of a camera only what is asked about, as it takes a look at every shape.
    bool filmed = false;
    for (int row = 0; row < stored.size(); ++row)
        filmed |= wanted[row] && stored[row].isCamera();
    if (filmed)
        judge.seenThrough = lensSeen(stored, options.first, std::min(options.last, seen.last), timing.fps);
    judge.judge();

    QJsonArray faults, accepted;
    for (const Fault &one : std::as_const(judge.faults)) {
        QJsonObject entry = one.more;
        entry.insert("kind", one.kind);
        if (!one.code.isEmpty())
            entry.insert("code", one.code);
        entry.insert("object", judge.ref(one.row));
        if (one.part >= 0)
            entry.insert("bone", judge.ref(one.part));
        if (one.with >= 0)
            entry.insert("with", judge.ref(one.with));
        else if (one.with == -1)
            entry.insert("with", QJsonValue()); // The ground at y = 0.
        if (one.withPart >= 0)
            entry.insert("withBone", judge.ref(one.withPart));
        QJsonArray spans;
        for (const auto &[from, to] : one.spans)
            spans << QJsonArray{from, to};
        entry.insert("frames", spans);
        entry.insert("worst", one.worst);
        entry.insert("amount", clean(one.amount));
        if (one.place)
            entry.insert("at", vecJson(*one.place));
        entry.insert("weight", std::round(one.weight));
        entry.insert("says", one.text);
        if (!one.mend.isEmpty())
            entry.insert("mend", one.mend);
        if (!one.also.isEmpty())
            entry.insert("also", QJsonArray::fromStringList(one.also));
        if (one.was)
            entry.insert("acceptedAt", clean(*one.was));
        entry.insert("key", one.key);
        if (isWanted(entry))
            (one.accepted ? accepted : faults) << entry;
    }
    QJsonArray moves;
    for (const QJsonValue &one : judge.moves())
        if (wanted[one["index"].toInt()])
            moves << one;
    QJsonArray lens;
    for (const QJsonValue &one : std::as_const(judge.seenThrough.moves))
        if (wanted[one["index"].toInt()])
            lens << one;
    QJsonArray skipped;
    if (judge.seenThrough.every > motion::mostApart)
        skipped << QString("What is in focus was looked at in one of every %1 frames.").arg(judge.seenThrough.every);
    if (seen.stride > 1)
        skipped << QString("There is too much to look at in every frame: what touches, slides, goes into another, hangs or bends was looked at in %1 of the %2 frames, one in every %3.%4 "
                           "--frames, --object or --collection for less at a time.")
                       .arg(seen.frames.size()).arg(seen.count()).arg(seen.stride)
                       .arg(seen.stride > motion::mostApart ? QString(" That is too few to tell what slides.") : QString());
    int crowded = 0, most = 0;
    for (const motion::FrameSeen &frame : seen.frames) {
        crowded += frame.leftOut > 0;
        most = std::max(most, frame.leftOut);
    }
    if (crowded)
        skipped << QString("Too many things are at each other: in %1 of the %2 frames looked at up to %3 pairs whose boxes overlap were left out, those that overlap least, "
                           "so more may go into each other than is told, and earlier. --object or --collection for fewer at a time.")
                       .arg(crowded).arg(seen.frames.size()).arg(most);
    if (seen.restLeftOut)
        skipped << QString("%1 pairs weren't looked at as they were made, so of parts that belong together some may be told that overlap on purpose.").arg(seen.restLeftOut);
    if (const auto few = std::count_if(seen.bodies.cbegin(), seen.bodies.cend(), [](const Body &body) { return body.sparse > 1; }))
        skipped << QString("What %1 on was looked for with only some of the points, as there is so much to stand on.").arg(few == 1 ? "one thing stands" : QString("%1 things stand").arg(few));
    if (judge.contactsLeftOut)
        skipped << QString("%1 more contacts aren't in the list of what touches what.").arg(judge.contactsLeftOut);
    if (seen.leftOut)
        skipped << QString("%1 more things move than are looked at in one go. --object or --collection for those.").arg(seen.leftOut);
    for (const Body &body : seen.bodies)
        if (body.tooFine)
            skipped << QString("%1 [%2] has more than %3 triangles: only where it is was looked at, not what it touches.")
                           .arg(stored[body.row].name).arg(body.row).arg(motion::mostTriangles);
    return {{"ok", true},
            {"file", file},
            {"units", "scene units, degrees and frames; Y is up; what with no object is meant is the ground at y = 0"},
            {"first", seen.first},
            {"last", seen.last},
            {"fps", timing.fps},
            {"every", seen.stride},
            {"loop", options.loop},
            {"faults", faults},
            {"accepted", accepted},
            {"moves", moves},
            {"lens", lens},
            {"contacts", ofWanted(judge.touching)},
            {"cuts", ofWanted(judge.cuts)},
            {"madeTogether", judge.already},
            {"emerges", ofWanted(judge.emerging)},
            {"softPairs", judge.soft},
            {"skipped", skipped}};
}

QMap<QString, double> motionCases(const Rule &rule, const QJsonObject &report, const QVector<int> &rows, const QVector<SceneObject> &stored) {
    QMap<QString, double> cases;
    const auto rowIn = [](const QJsonObject &fault, const QString &name) { return fault.value(name).isObject() ? fault[name]["index"].toInt() : -1; };
    for (const QString &list : {QStringLiteral("faults"), QStringLiteral("accepted")})
        for (const QJsonValue &value : report.value(list).toArray()) {
            const QJsonObject fault = value.toObject();
            if (rule.what != everyMotion && fault.value("kind").toString() != rule.what)
                continue;
            const QVector<int> about{rowIn(fault, "object"), rowIn(fault, "bone"), rowIn(fault, "with"), rowIn(fault, "withBone")};
            if (!(rule.object.isEmpty() && rule.collection.isEmpty())
                && std::none_of(about.cbegin(), about.cend(), [&](int row) { return row >= 0 && rows.contains(row); }))
                continue;
            if (!rule.with.isEmpty() && std::none_of(about.cbegin(), about.cend(), [&](int row) { return row >= 0 && stored[row].key == rule.with; }))
                continue;
            cases.insert(fault.value("key").toString(), fault.value("amount").toDouble());
        }
    return cases;
}
