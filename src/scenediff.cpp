#include "scenediff.h"

#include <QHash>
#include <QJsonArray>
#include <QSet>
#include <algorithm>
#include <cmath>

#include "agentcommands.h"
#include "blend.h"
#include "curve.h"
#include "cuts.h"
#include "describe.h"
#include "describeparts.h"
#include "picking.h"
#include "shadowfit.h"
#include "shownscene.h"

namespace {
double number(double value) { return QString::number(value, 'g', 6).toDouble(); }
QJsonArray vec(const QVector3D &v) { return {number(v.x()), number(v.y()), number(v.z())}; }
QJsonObject refOf(const SceneObject &object, int row) { return {{"index", row}, {"name", object.name}, {"id", object.key}}; }

// An object's name in its scene by id, for its parent and collection.
struct Names {
    QHash<int, QString> objects, keys;
    QHash<QString, QString> byKey;
    const Collections &collections;
    explicit Names(const SceneState &state) : collections(state.collections) {
        for (const SceneObject &object : state.objects) {
            objects.insert(object.id, object.name);
            keys.insert(object.id, object.key);
            byKey.insert(object.key, object.name);
        }
    }
};

struct Changes {
    QStringList how;
    QJsonObject fields;

    void note(const QString &what) {
        if (!how.contains(what))
            how << what;
    }
    void field(const QString &what, const QString &name, const QJsonValue &from, const QJsonValue &to) {
        note(what);
        fields.insert(name, QJsonObject{{"from", from}, {"to", to}});
    }
    template <typename Type>
    void number(const QString &what, const QString &name, Type from, Type to) {
        if (from != to)
            field(what, name, ::number(from), ::number(to));
    }
    void flag(const QString &what, const QString &name, bool from, bool to) {
        if (from != to)
            field(what, name, from, to);
    }
};

QJsonObject meshSize(const SceneObject &object) {
    QJsonObject size{{"vertices", int(object.mesh.vertices.size())}, {"faces", int(object.mesh.faces.size())}};
    if (!object.mesh.shapes.isEmpty())
        size.insert("shapes", int(object.mesh.shapes.size()));
    if (object.mesh.curve)
        size.insert("curvePoints", int(object.mesh.curve->points.size()));
    if (object.mesh.text)
        size.insert("text", object.mesh.text->string);
    if (object.mesh.blend)
        size.insert("blendParts", int(object.mesh.blend->parts.size()));
    return size;
}

// What is different of a blend, by the names of its parts.
void blendChanges(Changes *c, const Blend &a, const Blend &b) {
    c->number("reshaped", "soft", a.soft, b.soft);
    c->number("reshaped", "detail", a.detail, b.detail);
    for (const BlendPart &part : a.parts)
        if (b.part(part.name) < 0)
            c->field("reshaped", "parts." + part.name, blendPartToJson(part), QJsonValue());
    for (const BlendPart &part : b.parts) {
        const QJsonObject now = blendPartToJson(part);
        const int place = a.part(part.name);
        if (place < 0) {
            c->field("reshaped", "parts." + part.name, QJsonValue(), now);
            continue;
        }
        const QJsonObject was = blendPartToJson(a.parts[place]);
        QStringList keys = was.keys();
        for (const QString &key : now.keys())
            if (!keys.contains(key))
                keys << key;
        for (const QString &key : std::as_const(keys))
            if (was.value(key) != now.value(key))
                c->field("reshaped", "parts." + part.name + "." + key, was.contains(key) ? was.value(key) : QJsonValue(), now.contains(key) ? now.value(key) : QJsonValue());
    }
}

QJsonValue orNull(const QString &text) { return text.isEmpty() ? QJsonValue() : QJsonValue(text); }

int keyCount(const SceneObject &object) {
    int count = 0;
    for (const Track &track : object.tracks)
        count += int(track.keys.size());
    return count;
}

bool saysTheSame(const Key &a, const Key &b) { return a.value == b.value && a.ease == b.ease; }

// Which key of the one list is which of the other, in order, as places in
// both. A key is known by its value and ease, wherever it went, and rather by
// one at its own frame than another of the same value.
QVector<QPair<int, int>> sameKeys(const QVector<Key> &a, const QVector<Key> &b) {
    QVector<QPair<int, int>> pairs, ending;
    int first = 0, endA = int(a.size()), endB = int(b.size());
    for (; first < endA && first < endB && a[first] == b[first]; ++first)
        pairs << QPair<int, int>(first, first);
    for (; endA > first && endB > first && a[endA - 1] == b[endB - 1]; --endA, --endB)
        ending << QPair<int, int>(endA - 1, endB - 1);
    const qsizetype wide = endB - first + 1, high = endA - first + 1;
    // More than this and it takes longer to work out than anyone waits: then a
    // key is only known where it was.
    if (wide * high <= 4'000'000) {
        // As many as can be, and of those ways the one with most at their own
        // frames: a run that stands still and moved is a run that moved.
        // The best that can be made of the ends of both lists from each place.
        QVector<int> best(wide * high, 0);
        const auto at = [&](int i, int j) -> int & { return best[(i - first) * wide + (j - first)]; };
        const auto worth = [&](int i, int j) { return saysTheSame(a[i], b[j]) ? (a[i].frame == b[j].frame ? 1001 : 1000) : 0; };
        for (int i = endA - 1; i >= first; --i)
            for (int j = endB - 1; j >= first; --j) {
                const int one = worth(i, j);
                at(i, j) = std::max({at(i + 1, j), at(i, j + 1), one ? one + at(i + 1, j + 1) : 0});
            }
        for (int i = first, j = first; i < endA && j < endB;) {
            if (const int one = worth(i, j); one && at(i, j) == one + at(i + 1, j + 1))
                pairs << QPair<int, int>(i++, j++);
            else
                (at(i, j) == at(i + 1, j) ? i : j)++;
        }
    } else {
        for (int i = first, j = first; i < endA && j < endB;) {
            if (a[i] == b[j])
                pairs << QPair<int, int>(i++, j++);
            else
                (a[i].frame <= b[j].frame ? i : j)++;
        }
    }
    std::reverse(ending.begin(), ending.end());
    return pairs + ending;
}

// What became of one channel's keys: runs that moved alike as {"first",
// "last", "by", "keys"}, first and last being where they were, and the frames
// of those that came, went, or have another value or ease.
QJsonObject trackChanges(const Track &before, const Track &after) {
    const QVector<QPair<int, int>> pairs = sameKeys(before.keys, after.keys);
    QSet<int> knownA, knownB;
    QJsonArray moved, added, removed, changed;
    QJsonObject run;
    int lastPlace = -2;
    for (const auto &[i, j] : pairs) {
        knownA.insert(i);
        knownB.insert(j);
        const int by = after.keys[j].frame - before.keys[i].frame;
        if (by == 0)
            continue;
        if (!run.isEmpty() && (run.value("by").toInt() != by || i != lastPlace + 1)) {
            moved << run;
            run = {};
        }
        if (run.isEmpty())
            run = {{"first", before.keys[i].frame}, {"by", by}};
        run.insert("last", before.keys[i].frame);
        run.insert("keys", run.value("keys").toInt() + 1);
        lastPlace = i;
    }
    if (!run.isEmpty())
        moved << run;
    QSet<int> came;
    for (int j = 0; j < after.keys.size(); ++j)
        if (!knownB.contains(j))
            came.insert(after.keys[j].frame);
    for (int i = 0; i < before.keys.size(); ++i)
        if (!knownA.contains(i))
            (came.remove(before.keys[i].frame) ? changed : removed) << before.keys[i].frame;
    QList<int> rest(came.cbegin(), came.cend());
    std::sort(rest.begin(), rest.end());
    for (int frame : std::as_const(rest))
        added << frame;
    QJsonObject json{{"channel", keyedName(after.keys.isEmpty() ? before.of() : after.of())}};
    for (const auto &[name, list] : {qMakePair(QString("moved"), moved), qMakePair(QString("added"), added), qMakePair(QString("removed"), removed),
                                     qMakePair(QString("changed"), changed)})
        if (!list.isEmpty())
            json.insert(name, list);
    return json;
}

QJsonArray animationChanges(const QVector<Track> &before, const QVector<Track> &after) {
    QJsonArray channels;
    QVector<Keyed> all;
    for (int c = int(Channel::Position); c <= int(Channel::Along); ++c)
        all << Channel(c);
    for (const QVector<Track> *tracks : {&before, &after})
        for (const Track &track : *tracks)
            if ((track.channel == Channel::Number || track.channel == Channel::Shape) && !all.contains(track.of()))
                all << track.of();
    for (const Keyed &one : std::as_const(all)) {
        const Track none{one.channel, {}, one.number};
        const Track *a = trackFor(before, one), *b = trackFor(after, one);
        if ((a || b) && !(a && b && *a == *b))
            channels << trackChanges(a ? *a : none, b ? *b : none);
    }
    return channels;
}

Changes compare(const SceneObject &a, const SceneObject &b, const Names &namesA, const Names &namesB) {
    Changes c;
    if (a.name != b.name)
        c.field("renamed", "name", a.name, b.name);
    if (a.kind != b.kind)
        c.field("reshaped", "kind", a.kind, b.kind);
    if (a.position != b.position)
        c.field("moved", "position", vec(a.position), vec(b.position));
    if (a.rotation != b.rotation)
        c.field("turned", "rotation", vec(a.rotation), vec(b.rotation));
    if (a.scale != b.scale)
        c.field("scaled", "scale", vec(a.scale), vec(b.scale));
    if (a.mesh != b.mesh)
        c.field("reshaped", "mesh", meshSize(a), meshSize(b));
    if (a.mesh.blend && b.mesh.blend)
        blendChanges(&c, *a.mesh.blend, *b.mesh.blend);
    if (a.color != b.color)
        c.field("recoloured", "color", a.color.name(), b.color.name());
    const SurfaceMaterial &m = a.material, &n = b.material;
    c.number("changed the material of", "metallic", m.metallic, n.metallic);
    c.number("changed the material of", "roughness", m.roughness, n.roughness);
    c.number("changed the material of", "emission", m.emission, n.emission);
    c.number("changed the material of", "transmission", m.transmission, n.transmission);
    c.number("changed the material of", "ior", m.ior, n.ior);
    for (const LayerNumber &layer : layerNumbers())
        c.number("changed the material of", layer.name, m.layers.*layer.value, n.layers.*layer.value);
    for (const LayerColor &layer : layerColors())
        if (m.layers.*layer.value != n.layers.*layer.value)
            c.field("changed the material of", layer.name, (m.layers.*layer.value).name(), (n.layers.*layer.value).name());
    if (m.shading != n.shading)
        c.field("changed the material of", "shading", shadingName(m.shading), shadingName(n.shading));
    for (const TexturePicture &picture : texturePictures())
        if (const QString &was = m.texture.*picture.path, &now = n.texture.*picture.path;
            was != now && picture.field != "image" && picture.field != "normal" && picture.field != "roughness")
            c.field("changed the texture of", "texture." + picture.field, was, now);
    if (m.texture.alpha != n.texture.alpha)
        c.field("changed the texture of", "texture.alpha", textureAlphaName(m.texture.alpha), textureAlphaName(n.texture.alpha));
    c.number("changed the texture of", "texture.cutoff", m.texture.cutoff, n.texture.cutoff);
    if (m.vary != n.vary)
        c.field("changed the material of", "vary", m.vary.isSet() ? varyText(m.vary) : QString("none"), n.vary.isSet() ? varyText(n.vary) : QString("none"));
    // Whatever else a material holds, as its texture.
    if (!(m == n) && !c.how.contains("changed the material of"))
        c.note("changed the texture of");
    for (const MaterialPart &part : b.parts)
        if (const int was = partNamed(a.parts, part.name); was < 0)
            c.note("gave a material \"" + part.name + "\" to");
        else if (a.parts[was] != part)
            c.note("changed the material \"" + part.name + "\" of");
    for (const MaterialPart &part : a.parts)
        if (partNamed(b.parts, part.name) < 0)
            c.note("took the material \"" + part.name + "\" from");
    if (a.parts != b.parts && a.parts.size() == b.parts.size() && c.how.isEmpty())
        c.note("reordered the materials of");
    if (a.visible != b.visible)
        c.field(b.visible ? "showed" : "hid", "visible", a.visible, b.visible);
    c.number("changed the light of", "strength", a.strength, b.strength);
    c.number("changed the light of", "angle", a.spotAngle, b.spotAngle);
    c.number("changed the light of", "width", a.panel.width, b.panel.width);
    c.number("changed the light of", "height", a.panel.height, b.panel.height);
    if (a.panel.disc != b.panel.disc)
        c.field("changed the light of", "shape", panelShapeName(a.panel.disc), panelShapeName(b.panel.disc));
    c.flag("changed the light of", "shadows", a.castsShadow, b.castsShadow);
    c.number("changed the lens of", "fov", a.fieldOfView, b.fieldOfView);
    c.number("changed the lens of", "height", a.parallelHeight, b.parallelHeight);
    c.number("changed the lens of", "focus", a.focus, b.focus);
    c.number("changed the lens of", "blur", a.blur, b.blur);
    c.number("reshaped", "length", a.length, b.length);
    c.flag("changed the lens of", "active", a.activeCamera, b.activeCamera);
    // By lasting id, as the running numbers differ from file to file.
    if (namesA.keys.value(a.parent) != namesB.keys.value(b.parent))
        c.field("relinked", "parent", orNull(namesA.objects.value(a.parent)), orNull(namesB.objects.value(b.parent)));
    if (a.collection != b.collection)
        c.field("regrouped", "collection", orNull(collectionPath(namesA.collections, a.collection)),
                orNull(collectionPath(namesB.collections, b.collection)));
    if (!(a.modifiers == b.modifiers))
        c.field("changed the modifiers of", "modifiers", int(a.modifiers.size()), int(b.modifiers.size()));
    // What it grows and what it gives off: by name, and field by field where
    // both have it.
    const auto sets = [&](const QString &what, const QMap<QString, QJsonObject> &had, const QMap<QString, QJsonObject> &has) {
        for (const QString &name : had.keys() + has.keys()) {
            const QJsonObject from = had.value(name), to = has.value(name);
            if (from.isEmpty() || to.isEmpty()) {
                c.fields.insert(what + ' ' + name, QJsonObject{{"from", from.isEmpty() ? "none" : "there"}, {"to", to.isEmpty() ? "none" : "there"}});
                continue;
            }
            for (const QString &field : from.keys() + to.keys())
                if (from.value(field) != to.value(field))
                    c.fields.insert(what + ' ' + name + ' ' + field, QJsonObject{{"from", from.contains(field) ? from.value(field) : QJsonValue()},
                                                                                 {"to", to.contains(field) ? to.value(field) : QJsonValue()}});
        }
    };
    if (a.hairs != b.hairs) {
        const auto byName = [](const SceneObject &object) {
            QMap<QString, QJsonObject> all;
            for (const Hair &hair : object.hairs)
                all.insert(hair.name, hairToJson(hair));
            return all;
        };
        c.note("changed the hair of");
        sets("hair", byName(a), byName(b));
    }
    if (a.particles != b.particles) {
        const auto byName = [](const SceneObject &object, const Names &names) {
            QMap<QString, QJsonObject> all;
            for (const Particles &set : object.particles)
                all.insert(set.name, particlesNamed(particlesToJson(set), [&](const QString &key) { return names.byKey.value(key, '#' + key); }));
            return all;
        };
        c.note("changed the particles of");
        sets("particles", byName(a, namesA), byName(b, namesB));
    }
    if (!(a.tracks == b.tracks)) {
        c.note("changed the animation of");
        c.fields.insert("keys", QJsonObject{{"from", keyCount(a)}, {"to", keyCount(b)}, {"channels", animationChanges(a.tracks, b.tracks)}});
    }
    // Number by number and formula by formula, by the names they are given by.
    const auto said = [](const Rig &rig, const Names &names) {
        QMap<QString, QJsonValue> all;
        for (auto it = rig.numbers.cbegin(); it != rig.numbers.cend(); ++it)
            all.insert("numbers." + it.key(), it->read ? QJsonValue(it->read->json([&](const QString &key) { return QJsonValue(names.byKey.value(key, '#' + key)); }))
                                                  : it->text.isEmpty() ? QJsonValue(it->value) : QJsonValue(it->text));
        for (auto it = rig.shapes.cbegin(); it != rig.shapes.cend(); ++it)
            all.insert("shapes." + it.key(), it->text.isEmpty() ? QJsonValue(it->value) : QJsonValue(it->text));
        for (const RigDrive &drive : rig.drives)
            all.insert("drives." + rigTargetName(drive.target), drive.text);
        return all;
    };
    const QMap<QString, QJsonValue> rigA = said(a.rig, namesA), rigB = said(b.rig, namesB);
    QStringList names = rigA.keys() + rigB.keys();
    names.removeDuplicates();
    for (const QString &name : std::as_const(names))
        if (rigA.value(name, QJsonValue::Null) != rigB.value(name, QJsonValue::Null))
            c.field(name.startsWith("numbers.") ? "changed the numbers of" : name.startsWith("shapes.") ? "changed the shapes of" : "changed the formulas of", name.toUtf8().constData(),
                    rigA.value(name, QJsonValue::Null), rigB.value(name, QJsonValue::Null));
    if (!(a.rig.follow == b.rig.follow))
        c.note("changed the path of");
    if (!(a.rig.reach == b.rig.reach))
        c.note("changed the reach of");
    if (!(a.rig.aim == b.rig.aim))
        c.note("changed the aim of");
    if (a.rig.along != b.rig.along)
        c.field("moved", "along", a.rig.along, b.rig.along);
    if (!(a.ground == b.ground) && a.tracks == b.tracks)
        c.note("changed what is remembered of the ground of");
    if (a.extra != b.extra)
        c.note("changed the notes of");
    return c;
}

// A pair of objects by lasting id, the same whichever comes first.
using Pair = QPair<QString, QString>;

struct Contacts {
    QSet<Pair> touching;
    QHash<Pair, double> overlaps;
    // Near enough to touch, but not compared.
    QSet<Pair> skipped;
};

// Which of the moved objects moved as one, by their order in the lists of
// rows: those of one number went the same way, whether shifted, turned or
// scaled, so what they touch among themselves is as it was. -1 is on its own.
QVector<int> piecesOf(const QVector<SceneObject> &before, const QVector<int> &rowsBefore, const QVector<SceneObject> &after,
                      const QVector<int> &rowsAfter) {
    constexpr qsizetype mostPieces = 64;
    QVector<int> pieces(rowsAfter.size(), -1);
    QVector<QMatrix4x4> ways;
    for (int i = 0; i < rowsAfter.size(); ++i) {
        const SceneObject &a = before[rowsBefore[i]], &b = after[rowsAfter[i]];
        if (!a.hasMesh() || a.mesh != b.mesh || !(a.modifiers == b.modifiers))
            continue;
        const QMatrix4x4 from = objectTransform(a), to = objectTransform(b);
        // The corners of a unit box round it tell one way from another.
        const auto goes = [&](const QMatrix4x4 &way) {
            for (const QVector3D &corner : {QVector3D(0, 0, 0), QVector3D(1, 0, 0), QVector3D(0, 1, 0), QVector3D(0, 0, 1)}) {
                const QVector3D there = to.map(corner), size = to.mapVector(QVector3D(1, 1, 1));
                if ((way.map(from.map(corner)) - there).length() > 1e-4f * std::max(1e-3f, size.length()) + 1e-6f * there.length())
                    return false;
            }
            return true;
        };
        for (int piece = 0; piece < ways.size() && pieces[i] < 0; ++piece)
            if (goes(ways[piece]))
                pieces[i] = piece;
        bool turnsBack = false;
        const QMatrix4x4 back = from.inverted(&turnsBack);
        if (pieces[i] < 0 && turnsBack && ways.size() < mostPieces) {
            pieces[i] = int(ways.size());
            ways << to * back;
        }
    }
    // What is made with others is shaped by where they are, so it is only as
    // it was if they went the same way. That may be true of them for others
    // again, so it is asked until nothing changes.
    QHash<QString, int> placeOf;
    for (int i = 0; i < rowsAfter.size(); ++i)
        placeOf.insert(after[rowsAfter[i]].key, i);
    for (bool changed = true; changed;) {
        changed = false;
        for (int i = 0; i < rowsAfter.size(); ++i) {
            if (pieces[i] < 0)
                continue;
            for (const QString &key : cutBy(after[rowsAfter[i]]))
                if (const int other = placeOf.value(key, -1); other < 0 || pieces[other] != pieces[i]) {
                    pieces[i] = -1;
                    changed = true;
                    break;
                }
        }
    }
    return pieces;
}

// What these rows touch and overlap, but for those of one piece among
// themselves. Only what is near enough to matter is measured, and when that
// is too much, what matters most.
Contacts contactsOf(const QVector<SceneObject> &shown, const QVector<int> &rows, const QVector<int> &pieces) {
    Contacts contacts;
    MeshBoxes boxes;
    fitShadows(shown, &boxes);
    QHash<int, int> placeOf; // Of a changed row, its place in rows.
    for (int i = 0; i < rows.size(); ++i)
        placeOf.insert(rows[i], i);
    const auto there = [&](int row) { return shown[row].visible && !boxes.placed[row].vertices.isEmpty(); };
    QVector<int> order;
    for (int row = 0; row < shown.size(); ++row)
        if (there(row))
            order << row;
    std::sort(order.begin(), order.end(), [&](int a, int b) { return boxes.placed[a].low.x() < boxes.placed[b].low.x(); });
    QVector<QPair<int, int>> pairs;
    for (int i = 0; i < order.size(); ++i) {
        const MeshBoxes::Placed &a = boxes.placed[order[i]];
        const int mine = placeOf.value(order[i], -1);
        for (int j = i + 1; j < order.size(); ++j) {
            const MeshBoxes::Placed &b = boxes.placed[order[j]];
            if (b.low.x() > a.high.x() + describeTolerance)
                break;
            const int its = placeOf.value(order[j], -1);
            if ((mine < 0 && its < 0) || (mine >= 0 && its >= 0 && pieces[mine] >= 0 && pieces[mine] == pieces[its]))
                continue;
            if (b.low.y() <= a.high.y() + describeTolerance && a.low.y() <= b.high.y() + describeTolerance
                && b.low.z() <= a.high.z() + describeTolerance && a.low.z() <= b.high.z() + describeTolerance)
                pairs << qMakePair(std::min(order[i], order[j]), std::max(order[i], order[j]));
        }
    }
    const auto pairOf = [&](const QPair<int, int> &pair) {
        const QString &a = shown[pair.first].key, &b = shown[pair.second].key;
        return a < b ? Pair(a, b) : Pair(b, a);
    };
    std::sort(pairs.begin(), pairs.end());
    if (pairs.size() > maxComparedPairs) {
        // What moved against what stayed says more than two that both moved,
        // and large things more than small ones.
        const auto weight = [&](const QPair<int, int> &pair) {
            const auto size = [&](int row) { return (boxes.placed[row].high - boxes.placed[row].low).length(); };
            const bool both = placeOf.contains(pair.first) && placeOf.contains(pair.second);
            return std::pair(!both, std::min(size(pair.first), size(pair.second)));
        };
        std::stable_sort(pairs.begin(), pairs.end(), [&](const auto &a, const auto &b) { return weight(a) > weight(b); });
        for (qsizetype i = maxComparedPairs; i < pairs.size(); ++i)
            contacts.skipped << pairOf(pairs[i]);
        pairs.resize(maxComparedPairs);
    }
    const QVector<describing::PairResult> results = describing::contactsOfPairs(shown, pairs);
    for (int i = 0; i < pairs.size(); ++i) {
        if (results[i].contact == describing::Contact::Overlapping)
            contacts.overlaps.insert(pairOf(pairs[i]), describing::clean(results[i].depth));
        else if (results[i].contact == describing::Contact::Touching)
            contacts.touching << pairOf(pairs[i]);
    }
    return contacts;
}

QString count(int n, const QString &one) { return QString("%1 %2%3").arg(n).arg(one, n == 1 ? "" : "s"); }

QString valueText(const QJsonValue &value) {
    if (value.isNull())
        return "none";
    if (value.isBool())
        return value.toBool() ? "yes" : "no";
    if (value.isDouble())
        return QString::number(value.toDouble());
    if (value.isObject() && !value.toObject().contains("vertices")) {
        // A blend's part.
        QStringList fields;
        const QJsonObject part = value.toObject();
        for (auto it = part.begin(); it != part.end(); ++it)
            if (it.key() != "name")
                fields << it.key() + ' ' + valueText(it.value());
        return fields.join(' ');
    }
    if (value.isObject())
        return QString("%1 vertices, %2 faces").arg(value.toObject().value("vertices").toInt()).arg(value.toObject().value("faces").toInt());
    if (value.isArray()) {
        QStringList parts;
        for (const QJsonValue &part : value.toArray())
            parts << valueText(part);
        return parts.join(' ');
    }
    return value.toString();
}

// "1, 24, 48 and 9 more"
QString listed(const QStringList &parts) {
    constexpr int most = 6;
    return parts.mid(0, most).join(", ") + (parts.size() > most ? QString(" and %1 more").arg(parts.size() - most) : QString());
}

// "5 → 5 (position: 88 → 100, 120-144 12 later (3 keys); added 60)"
QString keysText(const QJsonObject &keys) {
    QStringList channels;
    for (const QJsonValue &value : keys.value("channels").toArray()) {
        const QJsonObject channel = value.toObject();
        QStringList parts, moves;
        for (const QJsonValue &entry : channel.value("moved").toArray()) {
            const QJsonObject run = entry.toObject();
            const int first = run.value("first").toInt(), by = run.value("by").toInt(), count = run.value("keys").toInt();
            moves << (count == 1 ? QString("%1 → %2").arg(first).arg(first + by)
                                 : QString("%1-%2 %3 %4 (%5 keys)").arg(first).arg(run.value("last").toInt()).arg(std::abs(by)).arg(by > 0 ? "later" : "earlier").arg(count));
        }
        if (!moves.isEmpty())
            parts << listed(moves);
        for (const char *what : {"added", "removed", "changed"})
            if (const QStringList frames = QVariant(channel.value(what).toArray().toVariantList()).toStringList(); !frames.isEmpty())
                parts << QString("%1 %2").arg(what, listed(frames));
        channels << channel.value("channel").toString() + ": " + parts.join("; ");
    }
    return QString("%1 → %2 (%3)").arg(keys.value("from").toInt()).arg(keys.value("to").toInt()).arg(channels.join(" | "));
}

QString fieldsText(const QJsonObject &fields) {
    QStringList parts;
    for (auto it = fields.begin(); it != fields.end(); ++it)
        if (it.value().toObject().contains("channels"))
            parts << it.key() + " " + keysText(it.value().toObject());
        else
            parts << QString("%1 %2 → %3").arg(it.key(), valueText(it.value().toObject().value("from")), valueText(it.value().toObject().value("to")));
    return parts.join("; ");
}
} // namespace

QJsonObject diffScenes(const SceneState &before, const SceneState &after, bool measured) {
    const Names namesA(before), namesB(after);
    QHash<QString, int> rowsA, rowsB;
    for (int row = 0; row < before.objects.size(); ++row)
        rowsA.insert(before.objects[row].key, row);
    for (int row = 0; row < after.objects.size(); ++row)
        rowsB.insert(after.objects[row].key, row);

    QJsonArray added, removed, changed;
    // What was done and to how many, in the order first met.
    QStringList deeds;
    QHash<QString, int> times;
    // Those whose place or shape is another, whose contacts may be too.
    QVector<int> placedA, placedB;
    for (int row = 0; row < after.objects.size(); ++row) {
        const SceneObject &object = after.objects[row];
        const int old = rowsA.value(object.key, -1);
        if (old < 0) {
            added << refOf(object, row);
            continue;
        }
        const Changes c = compare(before.objects[old], object, namesA, namesB);
        if (c.how.isEmpty())
            continue;
        for (const QString &how : c.how)
            if (!times[how]++)
                deeds << how;
        QJsonObject entry = refOf(object, row);
        entry.insert("how", QJsonArray::fromStringList(c.how));
        entry.insert("fields", c.fields);
        changed << entry;
        for (const char *how : {"moved", "turned", "scaled", "reshaped", "changed the modifiers of", "changed the hair of", "changed the particles of", "changed the animation of"})
            if (c.how.contains(how)) {
                placedA << old;
                placedB << row;
                break;
            }
    }
    // What is made with one of these has another shape now, though nothing of
    // its own was changed, and may touch other things.
    QSet<QString> shapers;
    for (int row : std::as_const(placedB))
        shapers << after.objects[row].key;
    for (bool found = hasCuts(after.objects); found;) {
        found = false;
        for (int row = 0; row < after.objects.size(); ++row) {
            const SceneObject &object = after.objects[row];
            const int old = rowsA.value(object.key, -1);
            const QVector<QString> used = cutBy(object);
            if (old < 0 || shapers.contains(object.key)
                || std::none_of(used.cbegin(), used.cend(), [&](const QString &key) { return shapers.contains(key); }))
                continue;
            shapers << object.key;
            placedA << old;
            placedB << row;
            found = true;
        }
    }
    for (int row = 0; row < before.objects.size(); ++row)
        if (!rowsB.contains(before.objects[row].key))
            removed << refOf(before.objects[row], row);

    QJsonObject scene;
    const auto setting = [&](const QString &name, const QJsonValue &from, const QJsonValue &to) {
        if (from != to)
            scene.insert(name, QJsonObject{{"from", from}, {"to", to}});
    };
    setting("width", before.render.width, after.render.width);
    setting("height", before.render.height, after.render.height);
    setting("background", before.render.background.name(), after.render.background.name());
    setting("transparent", before.render.transparent, after.render.transparent);
    setting("exposure", before.render.view.exposure, after.render.view.exposure);
    setting("view", viewName(before.render.view.filmic), viewName(after.render.view.filmic));
    setting("whiteBalance", before.render.view.whiteBalance, after.render.view.whiteBalance);
    setting("shutter", before.render.shutter, after.render.shutter);
    const auto haloOf = [](const RenderSettings &render) { return render.halo ? QJsonValue(*render.halo) : QJsonValue(); };
    setting("halo", haloOf(before.render), haloOf(after.render));
    if (!(before.render.environment == after.render.environment))
        scene.insert("environment", QJsonObject{{"from", before.render.environment.kind}, {"to", after.render.environment.kind}});
    setting("first", before.timing.first, after.timing.first);
    setting("last", before.timing.last, after.timing.last);
    setting("fps", before.timing.fps, after.timing.fps);

    QJsonArray groupsAdded, groupsRemoved, groupsChanged;
    for (const Collection &collection : after.collections) {
        const int old = collectionRow(before.collections, collection.key);
        if (old < 0)
            groupsAdded << collectionPath(after.collections, collection.key);
        else if (before.collections[old] != collection)
            groupsChanged << collectionPath(after.collections, collection.key);
    }
    for (const Collection &collection : before.collections)
        if (collectionRow(after.collections, collection.key) < 0)
            groupsRemoved << collectionPath(before.collections, collection.key);
    const int groups = int(groupsAdded.size() + groupsRemoved.size() + groupsChanged.size());

    QStringList said;
    if (!added.isEmpty())
        said << QString("added %1").arg(added.size());
    if (!removed.isEmpty())
        said << QString("removed %1").arg(removed.size());
    for (const QString &deed : std::as_const(deeds))
        said << QString("%1 %2").arg(deed).arg(times.value(deed));
    if (!scene.isEmpty())
        said << "changed the scene's settings";
    if (groups)
        said << "changed " + count(groups, "collection");

    QJsonValue contacts;
    Contacts a, b;
    const bool any = measured && !placedA.isEmpty();
    const QVector<SceneObject> shownA = any ? shownScene(before.objects, before.timing.first) : QVector<SceneObject>();
    const QVector<SceneObject> shownB = any ? shownScene(after.objects, after.timing.first) : QVector<SceneObject>();
    if (measured) {
        if (any) {
            const QVector<int> pieces = piecesOf(shownA, placedA, shownB, placedB);
            a = contactsOf(shownA, placedA, pieces);
            b = contactsOf(shownB, placedB, pieces);
        }
        // Compared in one of the two alone, a pair says nothing.
        const QSet<Pair> skipped = a.skipped + b.skipped;
        QJsonArray broken, made, overlapsMade, overlapsGone;
        if (any) {
            // One that came, went or was hidden is told of as that.
            const auto inBoth = [&](const QString &key) {
                const int i = rowsA.value(key, -1), j = rowsB.value(key, -1);
                return i >= 0 && j >= 0 && shownA[i].visible && shownB[j].visible;
            };
            const auto refs = [&](const Pair &pair) {
                const int a = rowsB.value(pair.first), b = rowsB.value(pair.second);
                return QJsonObject{{"a", refOf(after.objects[std::min(a, b)], std::min(a, b))}, {"b", refOf(after.objects[std::max(a, b)], std::max(a, b))}};
            };
            // In the list's order, the same at every run.
            const auto each = [&](const QList<Pair> &pairs, const auto &use) {
                QList<Pair> kept;
                for (const Pair &pair : pairs)
                    if (!skipped.contains(pair) && inBoth(pair.first) && inBoth(pair.second))
                        kept << pair;
                const auto place = [&](const Pair &pair) { return qMakePair(std::min(rowsB.value(pair.first), rowsB.value(pair.second)), std::max(rowsB.value(pair.first), rowsB.value(pair.second))); };
                std::sort(kept.begin(), kept.end(), [&](const Pair &x, const Pair &y) { return place(x) < place(y); });
                for (const Pair &pair : std::as_const(kept))
                    use(pair);
            };
            // Pressed into each other they still touch, and are told of as
            // overlapping.
            each(a.touching.values(), [&](const Pair &pair) {
                if (!b.touching.contains(pair) && !b.overlaps.contains(pair))
                    broken << refs(pair);
            });
            each(b.touching.values(), [&](const Pair &pair) {
                if (!a.touching.contains(pair) && !a.overlaps.contains(pair))
                    made << refs(pair);
            });
            each(b.overlaps.keys(), [&](const Pair &pair) {
                // Stones pressed into the ground they are laid on are meant.
                if (a.overlaps.contains(pair) || describing::madeWith(after.objects[rowsB.value(pair.first)], after.objects[rowsB.value(pair.second)]))
                    return;
                QJsonObject one = refs(pair);
                one.insert("depth", b.overlaps.value(pair));
                overlapsMade << one;
            });
            each(a.overlaps.keys(), [&](const Pair &pair) {
                if (!b.overlaps.contains(pair))
                    overlapsGone << refs(pair);
            });
        }
        contacts = QJsonObject{{"broken", broken}, {"made", made}, {"overlapsMade", overlapsMade}, {"overlapsGone", overlapsGone},
                               {"notCompared", int(skipped.size())}};
        if (!broken.isEmpty())
            said << count(int(broken.size()), "contact") + " broken";
        if (!made.isEmpty())
            said << count(int(made.size()), "contact") + " made";
        if (!overlapsMade.isEmpty())
            said << count(int(overlapsMade.size()), "new overlap");
        if (!overlapsGone.isEmpty())
            said << count(int(overlapsGone.size()), "overlap") + " gone";
    }
    const QJsonArray rulesA = measured ? rulesReport(before) : QJsonArray(), rulesB = measured ? rulesReport(after) : QJsonArray();
    const auto without = [](const QJsonArray &list, const QJsonArray &other) {
        QSet<QString> ids;
        for (const QJsonValue &one : other)
            ids << one.toObject().value("id").toString();
        QJsonArray kept;
        for (const QJsonValue &one : list)
            if (!ids.contains(one.toObject().value("id").toString()))
                kept << one;
        return kept;
    };
    QJsonArray brokenRules = newlyBroken(rulesA, rulesB);
    // One broken by taking away what it is about still names it.
    for (qsizetype i = 0; i < brokenRules.size(); ++i)
        for (const QJsonValue &was : rulesA)
            if (QJsonObject now = brokenRules[i].toObject(); now.value("id") == was.toObject().value("id") && now.value("rule") == was.toObject().value("rule")) {
                now.insert("says", was.toObject().value("says"));
                brokenRules[i] = now;
            }
    const QJsonArray newRules = without(rulesB, rulesA), goneRules = without(rulesA, rulesB);
    QJsonArray keptAgain;
    for (const QJsonValue &one : newlyBroken(rulesB, rulesA))
        for (const QJsonValue &now : rulesB)
            if (now.toObject().value("id") == one.toObject().value("id") && now.toObject().value("ok").toBool())
                keptAgain << now;
    const int allBroken = int(newlyBroken({}, rulesB).size());
    if (!newRules.isEmpty())
        said << "added " + count(int(newRules.size()), "rule");
    if (!goneRules.isEmpty())
        said << "removed " + count(int(goneRules.size()), "rule");
    if (!brokenRules.isEmpty())
        said << count(int(brokenRules.size()), "rule") + " broken";
    if (!keptAgain.isEmpty())
        said << count(int(keptAgain.size()), "rule") + " kept again";
    const QJsonObject rules{{"broken", brokenRules}, {"stillBroken", allBroken - int(brokenRules.size())}, {"keptAgain", keptAgain},
                            {"added", newRules}, {"removed", goneRules}};
    return {{"same", said.isEmpty()},
            {"rules", rules},
            {"summary", said.isEmpty() ? QString("nothing changed") : said.join(", ")},
            {"added", added},
            {"removed", removed},
            {"changed", changed},
            {"scene", scene},
            {"collections", QJsonObject{{"added", groupsAdded}, {"removed", groupsRemoved}, {"changed", groupsChanged}}},
            {"contacts", contacts}};
}

QJsonObject diffShort(const QJsonObject &diff) {
    return {{"summary", diff.value("summary")}, {"contacts", diff.value("contacts")}, {"rules", diff.value("rules")}};
}

QString refusedByRules(const QJsonObject &diff) {
    QStringList broken;
    for (const QJsonValue &value : diff.value("rules").toObject().value("broken").toArray())
        if (const QJsonObject one = value.toObject(); one.value("must").toBool())
            broken << QString("%1 (#%2), but %3").arg(one.value("says").toString(), one.value("id").toString(), one.value("why").toString())
                          + (one.contains("note") ? ". It is there because: " + one.value("note").toString() : QString());
    return broken.isEmpty() ? QString() : "Nothing was changed: this would break a rule that must hold. " + broken.join(". ") + ".";
}

QString diffText(const QJsonObject &diff, int most) {
    const QString summary = diff.value("summary").toString();
    QStringList lines;
    const auto nameOf = [](const QJsonObject &one) { return QString("%1 [%2]").arg(one.value("name").toString()).arg(one.value("index").toInt()); };
    // What went wrong first: it is what is looked for.
    const QJsonObject contacts = diff.value("contacts").toObject();
    const auto pairs = [&](const QString &key, const QString &pattern) {
        for (const QJsonValue &value : contacts.value(key).toArray()) {
            const QJsonObject one = value.toObject();
            QString line = pattern.arg(nameOf(one.value("a").toObject()), nameOf(one.value("b").toObject()));
            if (one.contains("depth"))
                line += QString(" by %1").arg(one.value("depth").toDouble());
            lines << line;
        }
    };
    const QJsonObject rules = diff.value("rules").toObject();
    lines << rulesText(rules.value("broken").toArray(), false);
    if (const int still = rules.value("stillBroken").toInt())
        lines << QString("! %1 broken already before this; describe says which").arg(count(still, "rule"));
    pairs("broken", "! %1 and %2 no longer touch");
    pairs("overlapsMade", "! %1 and %2 now overlap");
    pairs("made", "  %1 and %2 now touch");
    pairs("overlapsGone", "  %1 and %2 no longer overlap");
    if (const int skipped = contacts.value("notCompared").toInt())
        lines << QString("  what touches what was compared where it matters most; %1 more pairs near each other weren't").arg(skipped);
    for (const QJsonValue &one : diff.value("added").toArray())
        lines << "+ " + nameOf(one.toObject());
    for (const QJsonValue &one : diff.value("removed").toArray())
        lines << "- " + nameOf(one.toObject());
    for (const QJsonValue &value : diff.value("changed").toArray()) {
        const QJsonObject one = value.toObject();
        const QString fields = fieldsText(one.value("fields").toObject());
        QStringList how;
        for (const QJsonValue &what : one.value("how").toArray())
            how << what.toString().remove(" of");
        lines << QString("~ %1  %2").arg(nameOf(one), fields.isEmpty() ? how.join(", ") : fields);
    }
    if (const QJsonObject scene = diff.value("scene").toObject(); !scene.isEmpty())
        lines << "~ scene  " + fieldsText(scene);
    for (const auto &[key, mark] : {std::pair("added", "+"), std::pair("removed", "-")})
        for (const QJsonValue &one : rules.value(key).toArray())
            lines << QString("%1 rule #%2: %3").arg(mark, one.toObject().value("id").toString(), one.toObject().value("says").toString());
    const QJsonObject groups = diff.value("collections").toObject();
    for (const auto &[key, mark] : {std::pair("added", "+"), std::pair("removed", "-"), std::pair("changed", "~")})
        for (const QJsonValue &name : groups.value(key).toArray())
            lines << QString("%1 collection %2").arg(mark, name.toString());
    const qsizetype all = lines.size();
    if (all > most) {
        lines = lines.mid(0, most);
        lines << QString("  … and %1 more; --json has them all").arg(all - most);
    }
    lines.prepend(summary.left(1).toUpper() + summary.mid(1));
    return lines.join('\n');
}
