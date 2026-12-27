#include "scenemerge.h"

#include <QHash>
#include <algorithm>
#include <optional>

#include "cuts.h"
#include "sceneroom.h"
#include "sceneindex.h"

namespace {
// One object of a scene with what it is linked to by lasting ids, which are
// the same in every version, as the running numbers aren't.
struct Entry {
    SceneObject object;
    QString parent;
    // What it shares its mesh or its material by: that one's id where others
    // use it as well, and its own where none does, as the id of one nobody
    // shares isn't always kept in the file.
    QString mesh, material;
};

struct Side {
    QVector<QString> order;
    QHash<QString, Entry> entries;
    QString camera; // The one chosen to render from.

    const Entry *find(const QString &key) const {
        const auto found = entries.constFind(key);
        return found == entries.cend() ? nullptr : &*found;
    }
};

Side sideOf(const SceneState &state) {
    Side side;
    QHash<int, QString> keys;
    QHash<QString, int> meshes, materials;
    for (const SceneObject &object : state.objects) {
        keys.insert(object.id, object.key);
        ++meshes[object.meshId];
        ++materials[object.materialId];
    }
    for (const SceneObject &object : state.objects) {
        const auto shared = [&](const QHash<QString, int> &users, const QString &id) {
            return !id.isEmpty() && users.value(id) > 1 ? id : "own:" + object.key;
        };
        side.order << object.key;
        side.entries.insert(object.key, {object, keys.value(object.parent), shared(meshes, object.meshId), shared(materials, object.materialId)});
        if (object.activeCamera)
            side.camera = object.key;
    }
    return side;
}

class Merger {
public:
    Merger(const MergeOptions &options, QVector<MergeConflict> *conflicts, QVector<MergeConflict> *ungrounded = nullptr)
        : m_options(options), m_conflicts(conflicts), m_ungrounded(ungrounded) {}
    // One that moves the beginning on instead, to what was taken since where
    // mine still has it.
    static Merger sinceTaken(const MergeOptions &options) {
        Merger merger(options, nullptr);
        merger.m_sinceTaken = true;
        return merger;
    }
    bool movesBeginning() const { return m_sinceTaken; }

    void at(const QString &id, const QString &name) { m_id = id, m_name = name; }
    void conflict(const char *field) {
        const MergeConflict one{m_id, m_name, QLatin1String(field)};
        if (!m_conflicts->contains(one))
            *m_conflicts << one;
    }
    void unground() { *m_ungrounded << MergeConflict{m_id, m_name, "ground"}; }
    // The value both together come to.
    template <typename T>
    T pick(const T &base, const T &mine, const T &theirs, const char *field) {
        if (m_sinceTaken)
            return theirs == mine ? mine : base;
        if (theirs == base || theirs == mine)
            return mine;
        if (mine == base)
            return theirs;
        conflict(field);
        return m_options.preferTheirs ? theirs : mine;
    }

private:
    const MergeOptions &m_options;
    QVector<MergeConflict> *m_conflicts, *m_ungrounded;
    bool m_sinceTaken = false;
    QString m_id, m_name;
};

// A shape or a surface as objects share it.
struct Shape {
    QString kind;
    PolyMesh mesh;
    bool operator==(const Shape &o) const { return kind == o.kind && mesh == o.mesh; }
};
struct Surface {
    QColor color;
    SurfaceMaterial material;
    QVector<MaterialPart> parts;
    bool operator==(const Surface &o) const { return color == o.color && material == o.material && parts == o.parts; }
};
Shape shapeOf(const SceneObject &object) { return {object.kind, object.mesh}; }
Surface surfaceOf(const SceneObject &object) { return {object.color, object.material, object.parts}; }

QVector<Track> mergeTracks(Merger &merger, const QVector<Track> &base, const QVector<Track> &mine, const QVector<Track> &theirs) {
    // Channel by channel, one without a track counting as an empty one.
    const auto of = [](const QVector<Track> &tracks, const Track &like) {
        for (const Track &track : tracks)
            if (track.of() == like.of())
                return track;
        Track none = like;
        none.keys.clear();
        return none;
    };
    QVector<Track> merged;
    QVector<Track> all = mine;
    for (const Track &track : theirs)
        if (std::none_of(mine.cbegin(), mine.cend(), [&](const Track &one) { return one.of() == track.of(); }))
            all << track;
    for (const Track &track : std::as_const(all))
        if (const Track one = merger.pick(of(base, track), of(mine, track), of(theirs, track), "animation"); !one.keys.isEmpty())
            merged << one;
    // A cloth has a track of one channel for every frame: they stay in their order.
    std::stable_sort(merged.begin(), merged.end(), [](const Track &a, const Track &b) { return a.channel < b.channel; });
    return merged;
}

// What the ground made of a motion is remembered beside its keys, and says nothing
// of any other keys: with those of one version and the memory of the other, all they
// differ in would count as changed by hand. So it goes with the keys. Where those are
// some of the one and some of the other there is none, which is told. The tracks of
// `object` are the merged ones already.
void mergeGround(Merger &merger, SceneObject *object, const SceneObject &base, const SceneObject &mine, const SceneObject &theirs) {
    object->ground = mine.ground;
    if (mine.ground == theirs.ground)
        return;
    if (merger.movesBeginning()) {
        object->ground = base.ground;
        return;
    }
    const auto has = [object](const SceneObject &one) {
        return std::all_of(std::begin(groundedChannels), std::end(groundedChannels), [&](Channel channel) {
            const Track *a = trackFor(object->tracks, channel), *b = trackFor(one.tracks, channel);
            return a && b ? *a == *b : !a && !b;
        });
    };
    const bool asMine = has(mine), asTheirs = has(theirs);
    if (asTheirs && (!asMine || mine.ground == base.ground))
        object->ground = theirs.ground;
    else if (!asMine) {
        object->ground = {};
        merger.unground();
    }
}

// Number by number and formula by formula.
Rig mergeRig(Merger &merger, const Rig &base, const Rig &mine, const Rig &theirs) {
    Rig merged = mine;
    QStringList names = base.numbers.keys() + mine.numbers.keys() + theirs.numbers.keys();
    names.removeDuplicates();
    const auto numberOf = [](const Rig &rig, const QString &name) {
        const auto found = rig.numbers.constFind(name);
        return found == rig.numbers.cend() ? std::optional<RigNumber>() : std::optional<RigNumber>(*found);
    };
    for (const QString &name : std::as_const(names)) {
        if (const auto one = merger.pick(numberOf(base, name), numberOf(mine, name), numberOf(theirs, name), "numbers"))
            merged.numbers.insert(name, *one);
        else
            merged.numbers.remove(name);
    }
    names = base.shapes.keys() + mine.shapes.keys() + theirs.shapes.keys();
    names.removeDuplicates();
    const auto shapeOf = [](const Rig &rig, const QString &name) {
        const auto found = rig.shapes.constFind(name);
        return found == rig.shapes.cend() ? std::optional<RigShape>() : std::optional<RigShape>(*found);
    };
    for (const QString &name : std::as_const(names)) {
        if (const auto one = merger.pick(shapeOf(base, name), shapeOf(mine, name), shapeOf(theirs, name), "shapes"))
            merged.shapes.insert(name, *one);
        else
            merged.shapes.remove(name);
    }
    QVector<RigDrive> all = mine.drives;
    for (const Rig *rig : {&theirs, &base})
        for (const RigDrive &drive : rig->drives)
            if (std::none_of(all.cbegin(), all.cend(), [&](const RigDrive &one) { return one.target == drive.target; }))
                all << drive;
    const auto driveOf = [](const Rig &rig, const RigTarget &target) {
        const RigDrive *found = rig.drive(target);
        return found ? std::optional<RigDrive>(*found) : std::optional<RigDrive>();
    };
    merged.drives.clear();
    for (const RigDrive &drive : std::as_const(all))
        if (const auto one = merger.pick(driveOf(base, drive.target), driveOf(mine, drive.target), driveOf(theirs, drive.target), "formulas"))
            merged.drives << *one;
    merged.follow = merger.pick(base.follow, mine.follow, theirs.follow, "follow");
    merged.aim = merger.pick(base.aim, mine.aim, theirs.aim, "aim");
    merged.reach = merger.pick(base.reach, mine.reach, theirs.reach, "reach");
    merged.along = merged.follow.behind.isEmpty() && !merged.drivesChannel(Channel::Along) ? merger.pick(base.along, mine.along, theirs.along, "along") : mine.along;
    merged.within = merger.pick(base.within, mine.within, theirs.within, "rotation");
    return merged;
}

Entry mergeEntry(Merger &merger, const Entry &base, const Entry &mine, const Entry &theirs) {
    Entry merged = mine;
    SceneObject &o = merged.object;
    const SceneObject &b = base.object, &m = mine.object, &t = theirs.object;
    o.name = merger.pick(b.name, m.name, t.name, "name");
    o.rig = mergeRig(merger, b.rig, m.rig, t.rig);
    // Where a formula or a path puts it is worked out again from those.
    if (!o.rig.drivesChannel(Channel::Position) && !o.rig.follow.isSet())
        o.position = merger.pick(b.position, m.position, t.position, "position");
    if (!o.rig.drivesChannel(Channel::Rotation) && !o.rig.follow.isSet() && !aimSettles(o))
        o.rotation = merger.pick(b.rotation, m.rotation, t.rotation, "rotation");
    o.scale = merger.pick(b.scale, m.scale, t.scale, "scale");
    const Shape shape = merger.pick(shapeOf(b), shapeOf(m), shapeOf(t), "mesh");
    o.kind = shape.kind;
    o.mesh = shape.mesh;
    o.color = merger.pick(b.color, m.color, t.color, "color");
    o.material = merger.pick(b.material, m.material, t.material, "material");
    o.parts = merger.pick(b.parts, m.parts, t.parts, "parts");
    o.visible = merger.pick(b.visible, m.visible, t.visible, "visible");
    o.strength = merger.pick(b.strength, m.strength, t.strength, "strength");
    o.spotAngle = merger.pick(b.spotAngle, m.spotAngle, t.spotAngle, "angle");
    o.panel = merger.pick(b.panel, m.panel, t.panel, "light");
    o.castsShadow = merger.pick(b.castsShadow, m.castsShadow, t.castsShadow, "shadows");
    o.fieldOfView = merger.pick(b.fieldOfView, m.fieldOfView, t.fieldOfView, "fov");
    o.parallelHeight = merger.pick(b.parallelHeight, m.parallelHeight, t.parallelHeight, "height");
    o.focus = merger.pick(b.focus, m.focus, t.focus, "focus");
    o.blur = merger.pick(b.blur, m.blur, t.blur, "blur");
    o.length = merger.pick(b.length, m.length, t.length, "length");
    o.collection = merger.pick(b.collection, m.collection, t.collection, "collection");
    o.modifiers = merger.pick(b.modifiers, m.modifiers, t.modifiers, "modifiers");
    o.hairs = merger.pick(b.hairs, m.hairs, t.hairs, "hair");
    o.particles = merger.pick(b.particles, m.particles, t.particles, "particles");
    o.tracks = mergeTracks(merger, b.tracks, m.tracks, t.tracks);
    mergeGround(merger, &o, b, m, t);
    // One side may have taken away a number the other gave keys.
    dropLostNumberKeys(&o);
    o.extra = merger.pick(b.extra, m.extra, t.extra, "notes");
    merged.parent = merger.pick(base.parent, mine.parent, theirs.parent, "parent");
    // Who shares with whom is no question to put to anyone: what each looks
    // like is settled above.
    for (QString Entry::*label : {&Entry::mesh, &Entry::material}) {
        if (merger.movesBeginning())
            merged.*label = mine.*label == theirs.*label ? mine.*label : base.*label;
        else if (mine.*label == base.*label)
            merged.*label = theirs.*label;
    }
    return merged;
}

// Whether they differ in anything a person would miss: a removal is held
// back by it.
bool changed(const Entry &a, const Entry &b) {
    SceneObject one = a.object, other = b.object;
    one.parent = other.parent = 0;
    one.activeCamera = other.activeCamera = false;
    return !one.sameContent(other) || a.parent != b.parent;
}

// Makes those that share one thing have the same of it. Where one side
// changed what is shared and the other gave it to one more object, that one
// follows. Otherwise, as when only some of them are taken, those that are
// like each other go on sharing, and the rest get their own.
template <typename Content>
void settleShared(QHash<QString, Entry> *entries, const QVector<QString> &order, const QHash<QString, Content> &bases,
                  const QSet<QString> &fixed, QString Entry::*label, QString SceneObject::*id, Content (*of)(const SceneObject &),
                  void (*give)(SceneObject *, const Content &)) {
    QHash<QString, QVector<QString>> groups;
    QVector<QString> labels;
    QSet<QString> used;
    for (const QString &key : order) {
        const Entry &entry = (*entries)[key];
        if (!entry.object.hasMesh())
            continue;
        QVector<QString> &group = groups[entry.*label];
        if (group.isEmpty())
            labels << entry.*label;
        group << key;
        if (!(entry.*label).startsWith("own:"))
            used << entry.*label;
    }
    for (const QString &one : std::as_const(labels)) {
        QVector<QString> left = groups.value(one);
        if (one.startsWith("own:")) {
            QString &own = (*entries)[left.first()].object.*id;
            if (own.isEmpty() || used.contains(own))
                own = freshId();
            used << own;
            continue;
        }
        if (const auto base = bases.constFind(one); base != bases.cend()) {
            // The one new content, if there is just one.
            const Content *now = nullptr;
            Content first;
            bool single = true, mayFollow = true;
            for (const QString &key : std::as_const(left)) {
                const Content content = of((*entries)[key].object);
                if (content == *base)
                    mayFollow = mayFollow && !fixed.contains(key);
                else if (!now)
                    first = content, now = &first;
                else
                    single = single && content == first;
            }
            if (now && single && mayFollow)
                for (const QString &key : std::as_const(left))
                    give(&(*entries)[key].object, first);
        }
        for (bool keeps = true; !left.isEmpty(); keeps = false) {
            const Content content = of((*entries)[left.first()].object);
            const QString share = keeps ? one : freshId();
            QVector<QString> others;
            for (const QString &key : std::as_const(left)) {
                SceneObject &object = (*entries)[key].object;
                if (of(object) == content)
                    object.*id = share;
                else
                    others << key;
            }
            left = others;
        }
    }
}

// Collections and rules: lists of things with ids, each merged whole.
template <typename Item, typename Wanted>
QVector<Item> mergeList(Merger &merger, const QVector<Item> &base, const QVector<Item> &mine, const QVector<Item> &theirs,
                        QString (*nameOf)(const Item &), bool preferTheirs, const Wanted &wanted) {
    const auto find = [](const QVector<Item> &list, const QString &key) -> const Item * {
        const auto found = std::find_if(list.cbegin(), list.cend(), [&](const Item &one) { return one.key == key; });
        return found == list.cend() ? nullptr : &*found;
    };
    QVector<Item> merged;
    for (const Item &one : mine) {
        const Item *was = find(base, one.key), *other = find(theirs, one.key);
        merger.at(one.key, nameOf(one));
        if (!was || !wanted(other ? *other : one)) {
            merged << one;
        } else if (!other) {
            if (one != *was)
                merger.conflict("removed");
            if (one != *was && !preferTheirs)
                merged << one;
        } else {
            merged << merger.pick(*was, one, *other, "changed");
        }
    }
    for (const Item &one : theirs) {
        if (find(mine, one.key) || !wanted(one))
            continue;
        const Item *was = find(base, one.key);
        merger.at(one.key, nameOf(one));
        if (was && one == *was)
            continue; // Mine took it away.
        if (was)
            merger.conflict("removed");
        if (!was || preferTheirs)
            merged << one;
    }
    return merged;
}

void mergeSettings(Merger &merger, const SceneState &base, const SceneState &mine, const SceneState &theirs, SceneState *merged) {
    merger.at({}, "The scene");
    const RenderSettings &b = base.render, &m = mine.render, &t = theirs.render;
    RenderSettings &r = merged->render;
    // A width and a height belong together, as do a first and a last frame.
    const auto size = merger.pick(std::pair(b.width, b.height), std::pair(m.width, m.height), std::pair(t.width, t.height), "size");
    r.width = size.first;
    r.height = size.second;
    r.background = merger.pick(b.background, m.background, t.background, "background");
    r.transparent = merger.pick(b.transparent, m.transparent, t.transparent, "transparent");
    r.view.exposure = merger.pick(b.view.exposure, m.view.exposure, t.view.exposure, "exposure");
    r.view.filmic = merger.pick(b.view.filmic, m.view.filmic, t.view.filmic, "view");
    r.view.whiteBalance = merger.pick(b.view.whiteBalance, m.view.whiteBalance, t.view.whiteBalance, "whiteBalance");
    r.shutter = merger.pick(b.shutter, m.shutter, t.shutter, "shutter");
    r.halo = merger.pick(b.halo, m.halo, t.halo, "halo");
    r.environment = merger.pick(b.environment, m.environment, t.environment, "environment");
    const Timing &tb = base.timing, &tm = mine.timing, &tt = theirs.timing;
    const auto range = merger.pick(std::pair(tb.first, tb.last), std::pair(tm.first, tm.last), std::pair(tt.first, tt.last), "frames");
    merged->timing.first = range.first;
    merged->timing.last = range.second;
    merged->timing.fps = merger.pick(tb.fps, tm.fps, tt.fps, "fps");
}

// The beginning moved on to what was taken since, wherever mine still is as
// that left it.
template <typename Item>
void moveOn(QVector<Item> *base, const QVector<Item> &mine, const QVector<Item> &taken) {
    const auto find = [](const QVector<Item> &list, const QString &key) {
        for (int row = 0; row < list.size(); ++row)
            if (list[row].key == key)
                return row;
        return -1;
    };
    for (const Item &one : taken) {
        const int m = find(mine, one.key), b = find(*base, one.key);
        if (m < 0 || mine[m] != one)
            continue;
        if (b < 0)
            *base << one;
        else
            (*base)[b] = one;
    }
    base->erase(std::remove_if(base->begin(), base->end(), [&](const Item &one) { return find(taken, one.key) < 0 && find(mine, one.key) < 0; }),
                base->end());
}
void moveOn(const MergeOptions &options, Side *base, SceneState *state, const Side &mine, const SceneState &mineState) {
    Merger merger = Merger::sinceTaken(options);
    const Side taken = sideOf(*options.taken);
    for (const QString &key : taken.order) {
        const Entry *m = mine.find(key);
        if (!m)
            continue;
        const Entry *b = base->find(key), *t = taken.find(key);
        const Entry moved = b ? mergeEntry(merger, *b, *m, *t) : *t;
        if (!b)
            base->order << key;
        base->entries.insert(key, moved);
    }
    base->camera = merger.pick(base->camera, mine.camera, taken.camera, "camera");
    // Gone from both by that take, so it is none of the beginning's.
    for (auto it = base->entries.begin(); it != base->entries.end();)
        it = !taken.find(it.key()) && !mine.find(it.key()) ? base->entries.erase(it) : std::next(it);
    moveOn(&state->collections, mineState.collections, options.taken->collections);
    moveOn(&state->rules, mineState.rules, options.taken->rules);
    mergeSettings(merger, SceneState(*state), mineState, *options.taken, state);
}
} // namespace

MergeResult mergeScenes(const SceneState &beginning, const SceneState &mineState, const SceneState &theirState, const MergeOptions &asked) {
    MergeResult result;
    MergeOptions options = asked;
    Merger merger(options, &result.conflicts, &result.ungrounded);
    SceneState baseState = beginning;
    Side base = sideOf(beginning);
    const Side mine = sideOf(mineState), theirs = sideOf(theirState);
    if (options.taken)
        moveOn(options, &base, &baseState, mine, mineState);
    const bool all = options.only.isEmpty();
    // What cuts one that is taken comes with it where it is new to mine: a
    // hole is nothing without what makes it.
    QVector<QString> asking(options.only.cbegin(), options.only.cend());
    while (!asking.isEmpty())
        if (const Entry *entry = theirs.find(asking.takeLast()))
            for (const QString &key : cutBy(entry->object))
                if (!mine.find(key) && !options.only.contains(key))
                    options.only.insert(key), asking << key;
    const auto taken = [&](const QString &key) { return all || options.only.contains(key); };

    QVector<QString> order;
    QHash<QString, Entry> merged;
    QSet<QString> fixed; // Those that must stay as mine has them.
    const auto keep = [&](const QString &key, const Entry &entry) {
        order << key;
        merged.insert(key, entry);
    };
    for (const QString &key : mine.order) {
        const Entry *b = base.find(key), *m = mine.find(key), *t = theirs.find(key);
        if (!taken(key))
            fixed << key;
        merger.at(key, m->object.name);
        if (!taken(key) || (!b && !t)) {
            keep(key, *m);
        } else if (!t) {
            const bool differs = changed(*b, *m);
            if (differs)
                merger.conflict("removed");
            if (differs && !options.preferTheirs)
                keep(key, *m);
        } else {
            // One with no beginning in common came to both alike, as one taken
            // from a variant before did, and from then on it is as mine has it.
            keep(key, mergeEntry(merger, b ? *b : *t, *m, *t));
        }
    }
    for (const QString &key : theirs.order) {
        if (mine.find(key) || !taken(key))
            continue;
        const Entry *b = base.find(key), *t = theirs.find(key);
        merger.at(key, t->object.name);
        const bool differs = b && changed(*b, *t);
        if (b && !differs)
            continue; // Mine took it away.
        if (differs)
            merger.conflict("removed");
        if (!b || options.preferTheirs)
            keep(key, *t);
    }

    QHash<QString, Shape> shapes;
    QHash<QString, Surface> surfaces;
    for (const Entry &entry : base.entries) {
        shapes.insert(entry.mesh, shapeOf(entry.object));
        surfaces.insert(entry.material, surfaceOf(entry.object));
    }
    settleShared<Shape>(&merged, order, shapes, fixed, &Entry::mesh, &SceneObject::meshId, shapeOf,
                        [](SceneObject *object, const Shape &shape) { object->kind = shape.kind, object->mesh = shape.mesh; });
    settleShared<Surface>(&merged, order, surfaces, fixed, &Entry::material, &SceneObject::materialId, surfaceOf,
                          [](SceneObject *object, const Surface &surface) { object->color = surface.color, object->material = surface.material, object->parts = surface.parts; });

    // A parent that is gone is none, and one that would lead back to its
    // child, as when each side hung one of two on the other, is mine's.
    for (const QString &key : std::as_const(order)) {
        Entry &entry = merged[key];
        const auto leadsBack = [&] {
            QSet<QString> seen;
            for (QString up = entry.parent; !up.isEmpty() && !seen.contains(up); up = merged.value(up).parent) {
                if (up == key)
                    return true;
                seen << up;
            }
            return false;
        };
        if (!merged.contains(entry.parent))
            entry.parent.clear();
        if (leadsBack()) {
            merger.at(key, entry.object.name);
            merger.conflict("parent");
            entry.parent = mine.find(key) ? mine.find(key)->parent : QString();
            if (!merged.contains(entry.parent) || leadsBack())
                entry.parent.clear();
        }
    }

    merger.at({}, "The scene");
    QString camera = mine.camera;
    if (all || (theirs.camera != base.camera && options.only.contains(theirs.camera)))
        camera = merger.pick(base.camera, mine.camera, theirs.camera, "camera");

    QHash<QString, int> numbers;
    for (const QString &key : std::as_const(order))
        numbers.insert(key, int(numbers.size()) + 1);
    for (const QString &key : std::as_const(order)) {
        const Entry &entry = merged[key];
        SceneObject object = entry.object;
        object.id = numbers.value(key);
        object.parent = numbers.value(entry.parent, 0);
        object.activeCamera = object.isCamera() && key == camera;
        object.evaluated.reset();
        result.scene.objects << object;
    }

    // One side may have taken away what the other cuts by, or each have cut
    // one of two by the other.
    for (int row : dropLostCuts(&result.scene.objects)) {
        const SceneObject &object = std::as_const(result.scene.objects)[row];
        merger.at(object.key, object.name);
        merger.conflict("modifiers");
    }
    for (SceneObject &object : result.scene.objects)
        dropLostShapes(&object);
    dropLostPaths(&result.scene.objects);
    settleRigs(&result.scene.objects);
    settleMade(&result.scene.objects);
    settleCuts(&result.scene.objects);

    // Collections: those of what is taken, and those they are in.
    QSet<QString> collections;
    const auto withAbove = [&](const Collections &list, QString key) {
        while (!key.isEmpty() && !collections.contains(key)) {
            collections << key;
            const int row = collectionRow(list, key);
            key = row < 0 ? QString() : list[row].parent;
        }
    };
    if (!all)
        for (const QString &key : options.only)
            if (const Entry *entry = theirs.find(key))
                withAbove(theirState.collections, entry->object.collection);
    result.scene.collections = mergeList<Collection>(
        merger, baseState.collections, mineState.collections, theirState.collections, [](const Collection &one) { return one.name; },
        options.preferTheirs, [&](const Collection &one) { return all || collections.contains(one.key); });
    // One that theirs took away stays while something is still in it.
    collections.clear();
    for (const SceneObject &object : std::as_const(result.scene.objects))
        withAbove(collectionRow(result.scene.collections, object.collection) < 0 ? mineState.collections : result.scene.collections, object.collection);
    for (const Collection &one : result.scene.collections)
        withAbove(collectionRow(result.scene.collections, one.parent) < 0 ? mineState.collections : result.scene.collections, one.parent);
    for (const Collection &one : mineState.collections)
        if (collections.contains(one.key) && collectionRow(result.scene.collections, one.key) < 0)
            result.scene.collections << one;
    for (Collection &one : result.scene.collections) {
        QSet<QString> seen{one.key};
        for (QString up = one.parent; !up.isEmpty();) {
            const int row = collectionRow(result.scene.collections, up);
            if (row < 0 || seen.contains(up)) {
                one.parent.clear();
                break;
            }
            seen << up;
            up = result.scene.collections[row].parent;
        }
    }

    result.scene.rules = mergeList<Rule>(
        merger, baseState.rules, mineState.rules, theirState.rules, [](const Rule &one) { return one.kind; }, options.preferTheirs,
        [&](const Rule &one) {
            return all || (!one.object.isEmpty() && taken(one.object) && (one.with.isEmpty() || taken(one.with) || merged.contains(one.with)));
        });

    result.scene.render = mineState.render;
    result.scene.timing = mineState.timing;
    if (all)
        mergeSettings(merger, baseState, mineState, theirState, &result.scene);
    return result;
}

QString conflictsText(const QVector<MergeConflict> &conflicts, int most) {
    QStringList parts, names;
    QHash<QString, QStringList> fields;
    for (const MergeConflict &one : conflicts) {
        const QString key = one.id + '\n' + one.name;
        if (!fields.contains(key))
            names << key;
        fields[key] << one.field;
    }
    for (const QString &key : std::as_const(names))
        parts << key.section('\n', 1) + ": " + fields.value(key).join(", ");
    if (parts.size() > most)
        parts = parts.mid(0, most) << QString("and %1 more").arg(parts.size() - most);
    return parts.join("; ");
}
