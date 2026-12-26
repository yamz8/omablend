#include "usdskel.h"

#include <algorithm>
#include <cmath>

#include "gltfimport.h"

namespace {
QString named(const UsdScene &scene, const char *kind, int prim) {
    return QString("its %1 \"%2\"").arg(QString::fromLatin1(kind), QString::fromUtf8(scene.prim(prim).name).left(60));
}

bool fail(QString *why, const QString &said) {
    *why = said;
    return false;
}

bool isFinite(const QVector<double> &numbers) {
    return std::all_of(numbers.cbegin(), numbers.cend(), [](double part) { return std::abs(part) <= farthest; });
}

Place matrixAt(const QVector<double> &numbers, qsizetype at) {
    // USD's work on rows, so they lie on their side here.
    const double *v = numbers.constData() + 16 * at;
    Place out;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c)
            out.m[r][c] = v[4 * c + r];
        out.at[r] = v[12 + r];
    }
    return out;
}
} // namespace

bool bindUsd(UsdScene &scene, int prim, UsdBinding *binding) {
    const auto prims = [&](const char *name, int *out) {
        if (!scene.has(prim, name))
            return true;
        const QVector<QByteArray> targets = scene.targets(prim, name);
        *out = targets.isEmpty() ? -1 : scene.find(targets.first());
        return scene.error.isEmpty();
    };
    const auto own = [&](const char *name, int *out) {
        if (scene.has(prim, name))
            *out = prim;
    };
    own("primvars:skel:jointIndices", &binding->indices);
    own("primvars:skel:jointWeights", &binding->weights);
    own("primvars:skel:geomBindTransform", &binding->placed);
    own("primvars:skel:skinningMethod", &binding->method);
    own("skel:joints", &binding->joints);
    return prims("skel:skeleton", &binding->skeleton) && prims("skel:animationSource", &binding->animation);
}

bool readUsdSkeleton(UsdScene &scene, int prim, UsdSkeleton *out, QString *why) {
    const QString where = named(scene, "skeleton", prim);
    UsdValue paths, bound, rest, names, ids, parents, lengths;
    if (!scene.value(prim, "joints", &paths) || !scene.value(prim, "bindTransforms", &bound) || !scene.value(prim, "restTransforms", &rest)
        || !scene.value(prim, "userProperties:omablend:names", &names) || !scene.value(prim, "userProperties:omablend:ids", &ids)
        || !scene.value(prim, "userProperties:omablend:parents", &parents) || !scene.value(prim, "userProperties:omablend:lengths", &lengths))
        return false;
    // Blender's export says how long its bones are too.
    if (lengths.isEmpty() && !scene.value(prim, "primvars:blender:bone_lengths", &lengths))
        return false;
    const qsizetype count = paths.words.size();
    if (count > maxGltfObjects)
        return fail(why, where + QString(" has more than %1 joints, more than Omablend imports.").arg(maxGltfObjects));
    for (const UsdValue *one : {&bound, &rest})
        if (!one->numbers.isEmpty() && one->numbers.size() != 16 * count)
            return fail(why, where + " doesn't have a place for each of its joints.");
        else if (!isFinite(one->numbers))
            return fail(why, where + " has a joint with a place that isn't made of numbers, or is too far away.");

    // Which hangs from which: the nearest above it on its path that is one.
    QHash<QByteArray, int> placeIn;
    for (qsizetype i = 0; i < count; ++i) {
        if (placeIn.contains(paths.words[i]))
            return fail(why, where + QString(" has the joint \"%1\" twice.").arg(QString::fromUtf8(paths.words[i]).left(60)));
        placeIn.insert(paths.words[i], int(i));
    }
    QVector<int> above(count, -1);
    qint64 looked = 0;
    for (qsizetype i = 0; i < count; ++i) {
        const QByteArray &path = paths.words[i];
        for (qsizetype slash = path.lastIndexOf('/'); slash > 0 && above[i] < 0; slash = path.lastIndexOf('/', slash - 1)) {
            // Each look goes over all of the path that is left.
            if ((looked += slash) > 64 * 1000 * 1000)
                return fail(why, where + " has joints with longer paths than Omablend reads.");
            above[i] = placeIn.value(QByteArray::fromRawData(path.constData(), slash), -1);
        }
    }
    // Parents have shorter paths, so by length they come first.
    QVector<int> order(count);
    for (int i = 0; i < count; ++i)
        order[i] = i;
    bool sorted = true;
    for (int i = 0; i < count; ++i)
        sorted = sorted && above[i] < i;
    if (!sorted)
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return paths.words[a].size() < paths.words[b].size(); });
    out->places.resize(count);
    for (int at = 0; at < count; ++at)
        out->places[order[at]] = at;

    const auto wordOf = [&](const UsdValue &from, int i) { return from.words.size() == count ? QString::fromUtf8(from.words[i].left(1000)) : QString(); };
    std::vector<Place> stands;
    for (const int from : std::as_const(order)) {
        UsdSkeleton::Joint joint;
        joint.path = paths.words[from];
        joint.parent = above[from] < 0 ? -1 : out->places[above[from]];
        joint.name = wordOf(names, from);
        if (joint.name.isEmpty())
            joint.name = QString::fromUtf8(joint.path.mid(joint.path.lastIndexOf('/') + 1).left(1000));
        joint.id = wordOf(ids, from);
        joint.over = wordOf(parents, from);
        if (lengths.numbers.size() == count && std::isfinite(lengths.numbers[from]))
            joint.length = float(std::clamp(lengths.numbers[from], 0.0, 1e6));
        joint.isBone = ids.words.size() != count || joint.length > 0;
        const Place *parent = joint.parent < 0 ? nullptr : &stands[size_t(joint.parent)];
        if (!rest.numbers.isEmpty())
            joint.rest = matrixAt(rest.numbers, from);
        // Either is known by the other.
        if (!bound.numbers.isEmpty())
            joint.bound = matrixAt(bound.numbers, from);
        else
            joint.bound = parent ? *parent * joint.rest : joint.rest;
        Place back;
        if (rest.numbers.isEmpty())
            joint.rest = parent && inverse(*parent, &back) ? back * joint.bound : joint.bound;
        if (!joint.bound.isWithinReach())
            return fail(why, where + " has a joint that is too far away.");
        stands.push_back(joint.bound);
        out->known.insert(joint.path, int(out->joints.size()));
        out->joints << joint;
    }
    return true;
}

bool UsdTrack::open(UsdScene &scene, int prim, const QByteArray &name, qint64 wanted, bool turns, QString *why) {
    m_turns = turns;
    m_wanted = wanted;
    m_where = named(scene, "animation", prim) + QString(" doesn't have \"%1\" of just the numbers it should.").arg(QString::fromLatin1(name));
    UsdValue read;
    if (!scene.has(prim, name))
        return true;
    if (!scene.value(prim, name, &read) || !scene.samples(prim, name, &m_samples))
        return false;
    m_rest = read.numbers;
    if (m_rest.isEmpty())
        return true;
    if (m_wanted < 0)
        m_wanted = m_rest.size();
    return (m_rest.size() == m_wanted && isFinite(m_rest)) || fail(why, m_where);
}

bool UsdTrack::sample(UsdScene &scene, qsizetype at, const QVector<double> **out, QString *why) {
    auto &held = m_last[at % 2];
    if (held.at != at) {
        UsdValue read;
        if (!scene.sampleAt(m_samples, at, &read))
            return false;
        // One said to be nothing is as at rest.
        held.numbers = read.numbers.isEmpty() ? m_rest : read.numbers;
        held.at = at;
        if (held.numbers.size() != m_wanted || !isFinite(held.numbers))
            return fail(why, m_where);
    }
    *out = &held.numbers;
    return true;
}

bool UsdTrack::at(UsdScene &scene, double time, QVector<double> *out, QString *why) {
    const QVector<double> &times = m_samples.times;
    if (times.isEmpty()) {
        *out = m_rest;
        return true;
    }
    const qsizetype after = std::upper_bound(times.cbegin(), times.cend(), time) - times.cbegin();
    const qsizetype from = std::max<qsizetype>(after - 1, 0), to = std::min(after, times.size() - 1);
    const QVector<double> *a = nullptr, *b = nullptr;
    if (!sample(scene, from, &a, why) || !sample(scene, to, &b, why))
        return false;
    *out = *a;
    if (from == to || !(times[to] > times[from]))
        return true;
    const double share = std::clamp((time - times[from]) / (times[to] - times[from]), 0.0, 1.0);
    if (share == 0)
        return true;
    double *mixed = out->data();
    if (!m_turns) {
        for (qsizetype i = 0; i < out->size(); ++i)
            mixed[i] += ((*b)[i] - mixed[i]) * share;
        return true;
    }
    for (qsizetype i = 0; i + 4 <= out->size(); i += 4)
        blendTurns(mixed + i, b->constData() + i, share, mixed + i);
    return true;
}

bool readUsdMotion(UsdScene &scene, int prim, UsdSkelMotion *out, QString *why) {
    UsdValue joints, shapes;
    if (!scene.value(prim, "joints", &joints) || !scene.value(prim, "blendShapes", &shapes))
        return false;
    out->joints = joints.words;
    out->shapes = shapes.words;
    for (qsizetype i = 0; i < shapes.words.size(); ++i)
        out->shapeAt.insert(shapes.words[i], int(i));
    const qint64 count = joints.words.size();
    return out->moves.open(scene, prim, "translations", 3 * count, false, why) && out->turns.open(scene, prim, "rotations", 4 * count, true, why)
        && out->sizes.open(scene, prim, "scales", 3 * count, false, why)
        && out->weights.open(scene, prim, "blendShapeWeights", shapes.words.size(), false, why);
}
