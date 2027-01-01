#include "backendparts.h"

#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

#include "backend.h"
#include "builtinrecipes.h"
#include "cuts.h"
#include "sceneroom.h"
#include "meshes.h"
#include "modelling.h"
#include "recipe.h"
#include "picking.h"
#include "recipegraph.h"
#include "shownscene.h"

// Backend's modifiers: adding and changing them, live cuts and joins, and
// baking either into the mesh.

using namespace backendparts;

// Without the modifiers that name an object that is gone.
void Backend::forgetLostCuts() {
    if (known().cuts())
        for (int row : dropLostCuts(&m_objects))
            changed(row);
    if (!known().rigged().isEmpty())
        for (int row : dropLostPaths(&m_objects))
            changed(row);
}

// As with cuts, after every change each object is put where its formulas and
// its path have it, its children going along (see rig.h).
void Backend::settleRigs() {
    if (known().rigged().isEmpty())
        return;
    // Only what a formula or a path can reach: those that have any, what is above
    // them and what they follow, and all that is under one that can move.
    const SceneIndex &index = known();
    const QVector<SceneObject> &all = std::as_const(m_objects);
    QSet<int> ids, climbed;
    QVector<int> under;
    const auto climb = [&](int id) {
        for (int up = id; up > 0 && rowOf(up) >= 0 && !climbed.contains(up); up = all[rowOf(up)].parent) {
            climbed << up;
            ids << up;
        }
    };
    for (int id : index.rigged()) {
        const SceneObject &object = all[rowOf(id)];
        climb(id);
        // What is read is measured by what it is under, and may have a number from there.
        for (const RigNumber &number : object.rig.numbers)
            if (number.read)
                for (const QString &key : {number.read->object, number.read->other})
                    if (!key.isEmpty())
                        climb(index.withKey(key));
        for (const QString &key : {object.rig.follow.path, object.rig.follow.behind, object.rig.reach.target, object.rig.reach.pole, object.rig.aim.target})
            if (const int other = key.isEmpty() ? -1 : index.withKey(key); other >= 0)
                ids << other;
        if (object.rig.acts())
            under << id;
    }
    QSet<int> seen;
    while (!under.isEmpty()) {
        const int id = under.takeLast();
        if (seen.contains(id))
            continue;
        seen << id;
        ids << id;
        for (int child : index.childrenOf(id))
            under << child;
    }
    QVector<int> reached;
    reached.reserve(ids.size());
    for (int id : std::as_const(ids))
        reached << rowOf(id);
    std::sort(reached.begin(), reached.end());
    QVector<SceneObject> part;
    part.reserve(reached.size());
    for (int row : std::as_const(reached))
        part << all[row];
    QVector<int> rows;
    for (int row : ::settleRigs(&part)) {
        rows << reached[row];
        m_objects[reached[row]] = std::as_const(part)[row];
    }
    if (rows.isEmpty())
        return;
    m_shownValid = false;
    tellMany([&] {
        for (int row : rows)
            changed(row);
    });
}

bool Backend::editRigs(const QList<int> &ids, const std::function<bool(SceneObject &)> &edit) {
    if (m_pendingDrag)
        finishDrag();
    QMap<int, SceneObject> made;
    for (int id : ids) {
        const int row = rowOf(id);
        if (row < 0)
            continue;
        SceneObject object = std::as_const(m_objects)[row];
        if (!edit(object))
            continue;
        forgetGround(&object);
        object.hairRate = m_timing.fps;
        if (!object.sameContent(std::as_const(m_objects)[row]))
            made.insert(row, object);
    }
    if (made.isEmpty())
        return false;
    finishDrag();
    const Snapshot before = snapshot();
    putRows(made);
    record(before);
    return true;
}

QVector<SceneObject> Backend::withoutAims(const QSet<int> &ids) const {
    QVector<SceneObject> scene = m_objects;
    QVector<Pose> shown;
    QSet<int> turned;
    for (int id : ids) {
        const int row = rowOf(id);
        if (row < 0 || !m_objects[row].rig.aim.isSet())
            continue;
        SceneObject &object = scene[row];
        object.rig.aim = {};
        if (object.isBone() || trackFor(object.tracks, Channel::Rotation) || object.rig.drivesChannel(Channel::Rotation))
            continue;
        if (shown.isEmpty())
            shown = shownPoses(m_objects, m_frame);
        QQuaternion turn = QQuaternion::fromEulerAngles(shown[row].rotation);
        // A parent that moves takes it along from how the two are at rest.
        if (const int above = rowOf(object.parent); above >= 0)
            turn = QQuaternion::fromEulerAngles(m_objects[above].rotation) * QQuaternion::fromEulerAngles(shown[above].rotation).inverted() * turn;
        const QQuaternion had = QQuaternion::fromEulerAngles(object.rotation);
        if (std::abs(QQuaternion::dotProduct(had.normalized(), turn.normalized())) > 1 - 1e-7f)
            continue;
        object.rotation = tidyAngles(turn.toEulerAngles());
        turned << id;
    }
    if (!turned.isEmpty())
        carryDescendants(&scene, m_objects, turned);
    return scene;
}

bool Backend::stopAims(const QSet<int> &ids) {
    finishDrag();
    const QVector<SceneObject> scene = withoutAims(ids);
    const Snapshot before = snapshot();
    if (!writeScene(scene))
        return false;
    record(before);
    return true;
}

void Backend::stopAimsAt(const QSet<int> &gone) {
    QSet<int> aiming;
    for (int id : known().rigged()) {
        const RigAim &aim = std::as_const(m_objects)[rowOf(id)].rig.aim;
        if (aim.isSet() && !gone.contains(id) && gone.contains(withKey(aim.target)))
            aiming << id;
    }
    if (!aiming.isEmpty())
        writeScene(withoutAims(aiming));
}

// Every change ends here (see updateDirty()): the objects that are cut follow
// what cuts them. While something is dragged, a cut that takes long to work
// out is made aside, and shown when it is ready, so the drag stays smooth;
// when it ends the cut is made to where it ended.
void Backend::settleCuts() {
    // What there is room for is asked of the whole list, and so once many
    // changes are made; but a hundred blends in one of them are too much to hold.
    const bool cuts = known().cuts() || m_anyCuts;
    m_batchSteps = m_batch ? m_batchSteps + 1 : 0;
    if (m_batchSteps % 8 == 0)
        if (const QVector<int> made = settleMade(&m_objects); !made.isEmpty())
            tellCut(made);
    if (m_batch && !cuts)
        return;
    if (cuts && !m_dragIds.isEmpty() && !m_pendingDrag && m_cutTook > slowCut) {
        m_cutAgain = m_cutting;
        if (!m_cutting)
            cutAside();
        return;
    }
    m_cutAgain = false;
    ++m_cutRound; // One still being made is of no more use.
    m_anyCuts = known().cuts();
    const QVector<int> rows = ::settleCuts(&m_objects, [this](const QString &key) { return rowOf(withKey(key)); },
                                             m_batch ? RoomFor::Unasked : RoomFor::Scene);
    // A skinned mesh is kept as it comes to its bones, for every frame to start from.
    for (int id : known().cut())
        if (const SceneObject &object = std::as_const(m_objects)[rowOf(id)]; object.hasSkin())
            evaluatedMesh(object);
    if (!m_batch)
        tellRoomless();
    if (rows.isEmpty())
        return;
    // What each took is kept with it, as one made before is only looked up.
    m_cutTook = 0;
    for (int row : rows) {
        const SceneObject &object = std::as_const(m_objects)[row];
        evaluatedMesh(object);
        if (object.evaluated)
            m_cutTook += object.evaluated->took;
    }
    tellCut(rows);
}

void Backend::tellRoomless() {
    QStringList names;
    for (const SceneObject &object : std::as_const(m_objects))
        if (isLeftOut(object))
            names << object.name;
    if (names == m_roomless)
        return;
    m_roomless = names;
    emit noticeChanged();
}

void Backend::tellCut(const QVector<int> &rows) {
    // As for what is dragged (see tellPlaced()), only these rows of the shown
    // list are made again where nothing else of it can have changed.
    const bool patched = m_shownValid && !m_shownIsStored && m_announcedValid && !m_pendingDrag && !known().animated()
        && m_shown.size() == m_objects.size() && m_announced.size() == m_objects.size();
    if (patched) {
        for (int row : rows)
            for (QVector<SceneObject> *list : {&m_shown, &m_announced}) {
                const SceneObject &stored = std::as_const(m_objects)[row];
                SceneObject &object = (*list)[row];
                object.mesh = stored.mesh;
                object.unmade = stored.unmade;
                object.overRoom = stored.overRoom;
                object.pieces = stored.pieces;
                object.evaluated = stored.evaluated;
                object.tool = stored.tool;
                object.outlined = (stored.tool || onlyEmits(stored)) && stored.visible && !stored.withheld;
                object.visible = stored.visible && !stored.tool && !onlyEmits(stored) && !stored.withheld;
            }
    } else {
        m_shownValid = false;
    }
    const bool announcing = std::exchange(m_announcing, m_announcing || patched);
    tellMany([&] {
        for (int row : rows)
            tell(row);
    });
    m_announcing = announcing;
}

void Backend::cutAside() {
    // Copies of the cut and what cuts them, each an object of the thread's
    // own: an object isn't to be read by two at once.
    QSet<int> ids = known().cut();
    for (int id : known().cut())
        for (const QString &key : cutBy(std::as_const(m_objects)[rowOf(id)]))
            if (const int with = withKey(key); with >= 0)
                ids.insert(with);
    auto work = std::make_shared<QVector<SceneObject>>();
    for (int id : std::as_const(ids))
        work->append(SceneObject(std::as_const(m_objects)[rowOf(id)]));
    m_cutting = true;
    m_cutPool.start([this, work, round = m_cutRound] {
        QElapsedTimer took;
        took.start();
        const QVector<int> rows = ::settleCuts(work.get(), {}, RoomFor::Frame);
        for (int row : rows)
            evaluatedMesh(work->at(row));
        const qint64 time = took.elapsed();
        QMetaObject::invokeMethod(this, [this, work, rows, round, time] {
            m_cutting = false;
            if (round == m_cutRound && !m_dragIds.isEmpty()) {
                m_cutTook = std::max(time, slowCut + 1);
                QVector<int> changed;
                for (int row : rows) {
                    const SceneObject &made = std::as_const(*work)[row];
                    const int at = rowOf(made.id);
                    if (at < 0)
                        continue;
                    m_objects[at].pieces = made.pieces;
                    m_objects[at].overRoom = made.overRoom;
                    m_objects[at].evaluated = made.evaluated;
                    changed << at;
                }
                if (!changed.isEmpty()) {
                    tellCut(changed);
                    syncShown();
                }
            }
            if (std::exchange(m_cutAgain, false))
                settleCuts();
        }, Qt::QueuedConnection);
    });
}

// Modifiers.

bool Backend::editModifiers(int id, const std::function<bool(SceneObject &)> &edit) {
    // A drag held apart is stored first, so the object edited is the one shown.
    if (m_pendingDrag)
        finishDrag();
    const int row = rowOf(id);
    if (row < 0 || !m_objects[row].hasMesh())
        return false;
    SceneObject changed = m_objects[row];
    if (!edit(changed) || changed.sameContent(m_objects[row]))
        return false;
    finishDrag();
    const Snapshot before = snapshot();
    m_objects[row] = changed;
    this->changed(row);
    record(before);
    return true;
}

int Backend::addModifier(int id, const QString &type) {
    Modifier modifier;
    // A boolean is with another object: addBoolean(). A recipe is a recipe's: addRecipe(). A skin has bones: setSkin().
    if (!modifierTypeFromName(type, &modifier.type) || modifier.type == Modifier::Boolean || modifier.type == Modifier::Recipe || modifier.type == Modifier::Skin)
        return -1;
    int index = -1;
    editModifiers(id, [&](SceneObject &object) {
        if (object.modifiers.size() >= maxModifiers)
            return false;
        if (modifier.type == Modifier::Array) {
            // One object-width along its own X, as drawn so far, so the
            // copy shows at once, just touching the original.
            const PolyMesh mesh = evaluatedMesh(object);
            float low = 0, high = 0;
            for (qsizetype v = 0; v < mesh.vertices.size(); ++v) {
                const float x = mesh.vertices[v].x();
                low = v ? qMin(low, x) : x;
                high = v ? qMax(high, x) : x;
            }
            const float width = (high - low) * std::abs(object.scale.x());
            modifier.offset = {width > 0 ? float(std::round(double(width) * 1e4) / 1e4) : 1.0f, 0, 0};
        }
        object.modifiers << modifier;
        index = int(object.modifiers.size()) - 1;
        return true;
    });
    return index;
}

void Backend::removeModifier(int id, int index) {
    editModifiers(id, [&](SceneObject &object) {
        if (index < 0 || index >= object.modifiers.size())
            return false;
        object.modifiers.remove(index);
        return true;
    });
}

void Backend::setModifierEnabled(int id, int index, bool enabled) {
    editModifiers(id, [&](SceneObject &object) {
        if (index < 0 || index >= object.modifiers.size())
            return false;
        object.modifiers[index].enabled = enabled;
        return true;
    });
}

void Backend::setMirrorAxes(int id, int index, bool x, bool y, bool z) {
    editModifiers(id, [&](SceneObject &object) {
        if (index < 0 || index >= object.modifiers.size() || object.modifiers[index].type != Modifier::Mirror)
            return false;
        Modifier &modifier = object.modifiers[index];
        modifier.axes[0] = x, modifier.axes[1] = y, modifier.axes[2] = z;
        return true;
    });
}

void Backend::setMirrorAxis(int id, int index, int axis, bool on) {
    const int row = rowOf(id);
    if (row < 0 || axis < 0 || axis > 2 || index < 0 || index >= m_objects[row].modifiers.size())
        return;
    const Modifier &modifier = m_objects[row].modifiers[index];
    bool axes[3] = {modifier.axes[0], modifier.axes[1], modifier.axes[2]};
    axes[axis] = on;
    setMirrorAxes(id, index, axes[0], axes[1], axes[2]);
}

void Backend::setArrayCount(int id, int index, int count) {
    editModifiers(id, [&](SceneObject &object) {
        if (index < 0 || index >= object.modifiers.size() || object.modifiers[index].type != Modifier::Array)
            return false;
        object.modifiers[index].count = qBound(1, count, maxArrayCount);
        return true;
    });
}

void Backend::setArrayOffset(int id, int index, const QVector3D &offset) {
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(offset[i]))
            return;
    editModifiers(id, [&](SceneObject &object) {
        if (index < 0 || index >= object.modifiers.size() || object.modifiers[index].type != Modifier::Array)
            return false;
        QVector3D clamped;
        for (int i = 0; i < 3; ++i)
            clamped[i] = qBound(-maxArrayOffset, offset[i], maxArrayOffset);
        object.modifiers[index].offset = clamped;
        return true;
    });
}

void Backend::setSubdivisionLevels(int id, int index, int levels) {
    editModifiers(id, [&](SceneObject &object) {
        if (index < 0 || index >= object.modifiers.size() || object.modifiers[index].type != Modifier::Subdivision)
            return false;
        object.modifiers[index].levels = qBound(1, levels, maxSubdivisionLevel);
        return true;
    });
}

void Backend::setModifierNumber(int id, int index, const QString &field, double value) {
    if (!std::isfinite(value))
        return;
    editModifiers(id, [&](SceneObject &object) {
        if (index < 0 || index >= object.modifiers.size())
            return false;
        Modifier &modifier = object.modifiers[index];
        const auto within = [&](double low, double high) { return float(std::clamp(value, low, high)); };
        if (modifier.type == Modifier::Bevel && field == "width")
            modifier.width = within(0, maxModifierWidth);
        else if (modifier.type == Modifier::Bevel && field == "segments")
            modifier.segments = int(std::lround(within(1, maxBevelSegments)));
        else if (modifier.type == Modifier::Bevel && field == "angle")
            modifier.angle = within(0, 180), modifier.marks.clear();
        else if (modifier.type == Modifier::Solidify && field == "thickness")
            modifier.thickness = within(0, maxModifierWidth);
        else if (modifier.type == Modifier::Solidify && field == "side")
            modifier.side = within(-1, 1);
        else
            return false;
        return true;
    });
}

void Backend::setSolidifySwitch(int id, int index, const QString &field, bool on) {
    editModifiers(id, [&](SceneObject &object) {
        if (index < 0 || index >= object.modifiers.size() || object.modifiers[index].type != Modifier::Solidify
            || (field != "rims" && field != "even"))
            return false;
        (field == "rims" ? object.modifiers[index].rims : object.modifiers[index].even) = on;
        return true;
    });
}

void Backend::setBevelMarks(int id, int index, const QString &name) {
    editModifiers(id, [&](SceneObject &object) {
        if (index < 0 || index >= object.modifiers.size() || object.modifiers[index].type != Modifier::Bevel)
            return false;
        object.modifiers[index].marks = name.trimmed();
        return true;
    });
}

bool Backend::canCut(int id, int other) const {
    const int row = rowOf(id), with = rowOf(other);
    return row >= 0 && with >= 0 && m_objects[row].hasMesh() && m_objects[with].hasMesh()
        && !cutsLeadBack(m_objects, m_objects[row].key, m_objects[with].key);
}

int Backend::addBoolean(int id, int other, const QString &how) {
    Modifier modifier;
    modifier.type = Modifier::Boolean;
    if (!booleanFromName(how, &modifier.how) || !canCut(id, other))
        return -1;
    modifier.with = m_objects[rowOf(other)].key;
    int index = -1;
    editModifiers(id, [&](SceneObject &object) {
        if (object.modifiers.size() >= maxModifiers)
            return false;
        object.modifiers << modifier;
        index = int(object.modifiers.size()) - 1;
        return true;
    });
    return index;
}

void Backend::setBooleanHow(int id, int index, const QString &how) {
    editModifiers(id, [&](SceneObject &object) {
        return index >= 0 && index < object.modifiers.size() && object.modifiers[index].type == Modifier::Boolean
            && booleanFromName(how, &object.modifiers[index].how);
    });
}

void Backend::setBooleanWith(int id, int index, int other) {
    if (!canCut(id, other))
        return;
    const QString key = m_objects[rowOf(other)].key;
    editModifiers(id, [&](SceneObject &object) {
        if (index < 0 || index >= object.modifiers.size() || object.modifiers[index].type != Modifier::Boolean)
            return false;
        object.modifiers[index].with = key;
        return true;
    });
}

void Backend::setBooleanKeep(int id, int index, bool keep) {
    editModifiers(id, [&](SceneObject &object) {
        if (index < 0 || index >= object.modifiers.size() || object.modifiers[index].type != Modifier::Boolean)
            return false;
        object.modifiers[index].keep = keep;
        return true;
    });
}

void Backend::setBooleanWears(int id, int index, Modifier::Wears wears) {
    editModifiers(id, [&](SceneObject &object) {
        if (index < 0 || index >= object.modifiers.size() || object.modifiers[index].type != Modifier::Boolean)
            return false;
        object.modifiers[index].wears = wears;
        return true;
    });
}

void Backend::setBooleanBrings(int id, int index, bool brings) {
    const int row = rowOf(id);
    if (row < 0 || index < 0 || index >= m_objects[row].modifiers.size())
        return;
    // As is usual is said by not saying it.
    const bool usual = Modifier::broughtFor(m_objects[row].modifiers[index].how, Modifier::Wears::Usual);
    setBooleanWears(id, index, brings == usual ? Modifier::Wears::Usual : brings ? Modifier::Wears::Other : Modifier::Wears::Own);
}

bool Backend::setSkin(int id, const std::function<bool(SceneObject &)> &weigh, const QVector<SkinBone> &bones, SkinMethod method) {
    return editModifiers(id, [&](SceneObject &object) {
        const auto at = std::find_if(object.modifiers.begin(), object.modifiers.end(), [](const Modifier &one) { return one.type == Modifier::Skin; });
        if (at == object.modifiers.end() && object.modifiers.size() >= maxModifiers)
            return false;
        Modifier modifier;
        modifier.type = Modifier::Skin;
        modifier.bones = bones;
        modifier.method = method;
        if (at == object.modifiers.end())
            object.modifiers << modifier;
        else
            modifier.enabled = at->enabled, *at = modifier;
        return !weigh || weigh(object);
    });
}

void Backend::setSkinMethod(int id, int index, const QString &name) {
    editModifiers(id, [&](SceneObject &object) {
        return index >= 0 && index < object.modifiers.size() && object.modifiers[index].type == Modifier::Skin
            && skinMethodFromName(name, &object.modifiers[index].method);
    });
}

bool Backend::skinSelected() {
    const int row = rowOf(m_selectedId);
    if (row < 0 || m_editing || !m_objects[row].hasMesh())
        return false;
    QList<int> chosen;
    for (const SceneObject &object : std::as_const(m_objects))
        if (object.isBone() && m_selected.contains(object.id))
            chosen << object.id;
    // With a bone all that hang from it, so that one stands for a skeleton.
    for (const int child : descendantsOf(QSet<int>(chosen.cbegin(), chosen.cend())))
        if (!chosen.contains(child))
            chosen << child;
    QVector<const SceneObject *> bones;
    QVector<SkinBone> skin;
    const QVector<SceneObject> all = m_objects;
    for (const SceneObject &object : all)
        if (object.isBone() && chosen.contains(object.id))
            bones << &object, skin << SkinBone{object.key, weightPrefix + object.name};
    if (bones.isEmpty())
        return false;
    QString why;
    return setSkin(m_selectedId, [&](SceneObject &object) { return setAutomaticWeights(&object, bones, skin, nullptr, &why); }, skin, SkinMethod::Linear);
}

int Backend::addRecipe(int id, const std::shared_ptr<const Recipe> &recipe) {
    int index = -1;
    if (recipe)
        editModifiers(id, [&](SceneObject &object) {
            if (object.modifiers.size() >= maxModifiers)
                return false;
            Modifier modifier;
            modifier.type = Modifier::Recipe;
            modifier.recipe = recipe;
            object.modifiers << modifier;
            index = int(object.modifiers.size()) - 1;
            return true;
        });
    return index;
}

int Backend::addBuiltinRecipe(int id, const QString &name) { return addRecipe(id, builtinrecipes::named(name)); }

QVariantList Backend::builtinRecipes() const {
    QVariantList list;
    for (const QString &name : builtinrecipes::names())
        list << QVariantMap{{"key", name}, {"name", builtinrecipes::named(name)->name}};
    return list;
}

bool Backend::useSelectedInRecipe(int index, const QString &input) {
    for (const SceneObject &object : std::as_const(m_objects))
        if (object.id != m_selectedId && m_selected.contains(object.id) && object.hasMesh())
            return setRecipeObject(m_selectedId, index, input, object.id);
    return false;
}

std::shared_ptr<const Recipe> Backend::recipeNamed(const QString &name) const {
    for (const SceneObject &object : m_objects)
        for (const Modifier &modifier : object.modifiers)
            if (modifier.recipe && modifier.recipe->name == name)
                return modifier.recipe;
    return nullptr;
}

// Changes the recipe modifier at the index, if it is one.
bool Backend::editRecipe(int id, int index, const std::function<bool(Modifier &)> &edit) {
    return editModifiers(id, [&](SceneObject &object) {
        return index >= 0 && index < object.modifiers.size() && std::as_const(object.modifiers)[index].recipe && edit(object.modifiers[index]);
    });
}

namespace {
void wear(Modifier &modifier, const std::shared_ptr<const Recipe> &recipe) {
    modifier.recipe = recipe;
    // What the new one has no use for would only come back as a surprise.
    const auto wants = [&](const QString &name, RecipeInput::Kind kind) {
        const RecipeInput *input = recipe->input(name);
        return input && input->kind == kind;
    };
    modifier.numbers.removeIf([&](const auto &entry) { return !wants(entry.key(), RecipeInput::Number); });
    modifier.formulas.removeIf([&](const auto &entry) { return !wants(entry.key(), RecipeInput::Number); });
    modifier.objects.removeIf([&](const auto &entry) { return !wants(entry.key(), RecipeInput::Object); });
    if (!recipe->shapes().contains(modifier.shows))
        modifier.shows.clear();
}
} // namespace

void Backend::setRecipe(int id, int index, const std::shared_ptr<const Recipe> &recipe) {
    if (recipe)
        editRecipe(id, index, [&](Modifier &modifier) {
            wear(modifier, recipe);
            return true;
        });
}

// The board of a recipe's nodes (see recipegraph.h). A recipe is one thing by its
// name, so a change is to all that wear it, in one step.

int Backend::recipeStamp(int id, int index) const {
    const int row = rowOf(id);
    if (row < 0 || index < 0 || index >= m_objects[row].modifiers.size() || !m_objects[row].modifiers[index].recipe)
        return 0;
    const Modifier &modifier = m_objects[row].modifiers[index];
    // The one last asked about is held, so that no other can have its address.
    const bool same = m_stamped && modifier.shows == m_stampedShows
        && (modifier.recipe == m_stamped || modifier.recipe->toJson() == m_stamped->toJson());
    if (!same)
        ++m_stamp;
    m_stamped = modifier.recipe;
    m_stampedShows = modifier.shows;
    return m_stamp;
}

QVariantMap Backend::recipeGraph(int id, int index) const {
    const int row = rowOf(id);
    if (row < 0 || index < 0 || index >= m_objects[row].modifiers.size() || !m_objects[row].modifiers[index].recipe)
        return {};
    const Modifier &modifier = m_objects[row].modifiers[index];
    return recipegraph::shown(*modifier.recipe, modifier.shows);
}

QVariantList Backend::recipeNodeKinds() const {
    QVariantList list;
    static const char *const makes[] = {"mesh", "places", "number", "same"};
    for (const RecipeNodeKind &kind : recipeNodes())
        list << QVariantMap{{"name", QLatin1String(kind.name)}, {"about", QLatin1String(kind.about)}, {"makes", QLatin1String(makes[kind.makes])}};
    return list;
}

QVariantMap Backend::changeRecipe(int id, int index, const QVariantMap &change) {
    const int row = rowOf(id);
    if (row < 0 || index < 0 || index >= m_objects[row].modifiers.size() || !m_objects[row].modifiers[index].recipe)
        return {{"trouble", QString()}};
    const std::shared_ptr<const Recipe> was = m_objects[row].modifiers[index].recipe;
    const QString what = change.value("do").toString(), node = change.value("node").toString(), to = change.value("to").toString();
    QString why, name = node;
    recipegraph::Changed made;
    if (what == "field") {
        const QString field = change.value("field").toString();
        QStringList texts = change.value("texts").toStringList();
        if (change.contains("at")) {
            // One of its texts typed, beside what the others are now.
            texts = recipegraph::texts(*was, node, field);
            const QString text = change.value("text").toString();
            const int at = change.value("at").toInt();
            if (text.trimmed().isEmpty())
                texts.fill(QString());
            else if (at >= 0 && at < texts.size()) {
                texts[at] = text;
                texts.replaceInStrings(QRegularExpression("^\\s*$"), "0");
            }
        }
        made = recipegraph::withField(*was, node, field, texts, &why);
    } else if (what == "add")
        made = recipegraph::withNode(*was, change.value("kind").toString(), node, &name, &why);
    else if (what == "remove")
        made = recipegraph::withoutNode(*was, node, &why);
    else if (what == "rename")
        made = recipegraph::renamed(*was, node, to, &why);
    else if (what == "result")
        made = recipegraph::withResult(*was, node, &why);
    else if (what == "input")
        made = recipegraph::withInput(*was, node, QJsonObject::fromVariantMap(change.value("fields").toMap()), &why);
    else if (what == "removeInput")
        made = recipegraph::withoutInput(*was, node, &why);
    if (!made)
        return {{"trouble", why}, {"name", node}};
    if (m_pendingDrag)
        finishDrag();
    QMap<int, SceneObject> rows;
    for (int at = 0; at < m_objects.size(); ++at) {
        SceneObject object = std::as_const(m_objects)[at];
        bool wears = false;
        for (qsizetype i = 0; i < object.modifiers.size(); ++i) {
            const std::shared_ptr<const Recipe> worn = std::as_const(object.modifiers)[i].recipe;
            if (!worn || worn->name != was->name)
                continue;
            Modifier &modifier = object.modifiers[i];
            if (what == "rename") {
                // What each has for an input goes by its new name.
                if (modifier.numbers.contains(node))
                    modifier.numbers.insert(to, modifier.numbers.take(node));
                if (modifier.formulas.contains(node))
                    modifier.formulas.insert(to, modifier.formulas.take(node));
                if (modifier.objects.contains(node))
                    modifier.objects.insert(to, modifier.objects.take(node));
                if (modifier.shows == node)
                    modifier.shows = to;
            }
            wear(modifier, made);
            for (auto it = modifier.numbers.begin(); it != modifier.numbers.end(); ++it)
                it.value() = made->input(it.key())->fitted(it.value());
            wears = true;
        }
        if (wears && !object.sameContent(std::as_const(m_objects)[at]))
            rows.insert(at, object);
    }
    if (!rows.isEmpty()) {
        const Snapshot before = snapshot();
        putRows(rows);
        record(before);
    }
    return {{"trouble", QString()}, {"name", what == "rename" ? to : name}};
}

void Backend::setRecipeNumber(int id, int index, const QString &name, double number) {
    editRecipe(id, index, [&](Modifier &modifier) {
        const RecipeInput *input = modifier.recipe->input(name);
        if (!input || input->kind != RecipeInput::Number || !std::isfinite(number))
            return false;
        modifier.numbers.insert(name, input->fitted(number));
        modifier.formulas.remove(name);
        return true;
    });
}

bool Backend::setRecipeFormula(int id, int index, const QString &name, const QString &text) {
    RigNumber number;
    number.text = text.trimmed();
    QString why;
    if (!Formula::read(number.text, &number.formula, &why))
        return false;
    editRecipe(id, index, [&](Modifier &modifier) {
        const RecipeInput *input = modifier.recipe->input(name);
        if (!input || input->kind != RecipeInput::Number)
            return false;
        modifier.formulas.insert(name, number);
        return true;
    });
    return true;
}

bool Backend::setRecipeObject(int id, int index, const QString &name, int other) {
    if (other >= 0 && !canCut(id, other))
        return false;
    const QString key = other < 0 ? QString() : m_objects[rowOf(other)].key;
    editRecipe(id, index, [&](Modifier &modifier) {
        const RecipeInput *input = modifier.recipe->input(name);
        if (!input || input->kind != RecipeInput::Object)
            return false;
        if (key.isEmpty())
            modifier.objects.remove(name);
        else
            modifier.objects.insert(name, key);
        return true;
    });
    return true;
}

void Backend::setRecipeShows(int id, int index, const QString &node) {
    editRecipe(id, index, [&](Modifier &modifier) {
        if (!modifier.recipe->shapes().contains(node))
            return false;
        modifier.shows = node == modifier.recipe->result ? QString() : node;
        return true;
    });
}

bool Backend::applyModifier(int id, int index) {
    if (m_pendingDrag)
        finishDrag();
    const int row = rowOf(id);
    if (row < 0 || index < 0 || index >= m_objects[row].modifiers.size() || m_objects[row].overRoom)
        return false;
    // A boolean that came to nothing has nothing to bake, and would be lost.
    const QVector<ModifierTrouble> troubles = modifierTroubles(m_objects[row]);
    QSet<QString> used;
    for (int i = 0; i <= index; ++i) {
        const Modifier &modifier = std::as_const(m_objects)[row].modifiers[i];
        // It stands at rest here, where a skin does nothing.
        if (modifier.type == Modifier::Skin)
            return false;
        if (!modifier.enabled)
            continue;
        if (modifier.type == Modifier::Bevel && didNothing(troubles.value(i)))
            return false;
        if (modifier.type != Modifier::Boolean && modifier.type != Modifier::Recipe)
            continue;
        if (troubles.value(i) != ModifierTrouble::None)
            return false;
        // One whose numbers come to nothing now would leave nothing for good.
        if (modifier.type == Modifier::Recipe && evaluatedMesh(m_objects[row]).isEmpty())
            return false;
        if (modifier.type == Modifier::Boolean && !modifier.keep)
            used.insert(modifier.with);
    }
    const Snapshot before = snapshot();
    const QVector<Snapshot> undone = m_undo;
    if (!bakeModifier(id, index))
        return false;
    // What was there only to make the cuts that are now baked goes with them.
    for (const SceneObject &object : std::as_const(m_objects))
        for (const QString &key : cutBy(object))
            used.remove(key);
    if (used.isEmpty())
        return true;
    for (const QString &key : std::as_const(used))
        remove(withKey(key));
    m_undo = undone;
    record(before);
    return true;
}

bool Backend::bakeModifier(int id, int index) {
    return editModifiers(id, [&](SceneObject &object) {
        if (index < 0 || index >= object.modifiers.size() || !object.modifiers[index].enabled)
            return false;
        // The others that share the mesh have these modifiers themselves, and
        // would show them twice over, so the baked mesh is this object's own.
        if (meshUsers(id) > 1)
            object.meshId = freshId();
        bool smoothed = false;
        Looks looks = Looks::of(object);
        PolyMesh made;
        QVector<ShapeKey> shapes;
        QString why;
        if (!object.mesh.shapes.isEmpty() && !shapesThrough(object, index + 1, &made, &shapes, &why))
            return false;
        object.mesh = applyModifiers(withoutShapes(object.mesh), object.modifiers.mid(0, index + 1), object.scale, nullptr, &smoothed, object.pieces, nullptr, nullptr, &looks);
        object.mesh.shapes = shapes;
        object.mesh.makePlain();
        // What a recipe or another solid brought is now the object's own.
        if (looks.parts != object.parts) {
            object.parts = looks.parts;
            if (materialUsers(id) > 1)
                object.materialId = freshId();
        }
        object.modifiers.remove(0, index + 1);
        // Auto draws a subdivided mesh smooth (drawnShading()); once baked
        // it is a plain mesh, so it is set smooth to go on looking the same.
        if (smoothed && object.material.shading == Shading::Auto) {
            object.material.shading = Shading::Smooth;
            if (materialUsers(id) > 1)
                object.materialId = freshId();
        }
        return true;
    });
}

bool Backend::cutSelected(const QString &how) {
    BooleanKind kind;
    const int row = rowOf(m_selectedId);
    if (row < 0 || m_editing || m_selected.size() < 2 || !booleanFromName(how, &kind) || !m_objects[row].hasMesh())
        return false;
    finishDrag();
    const int id = m_selectedId;
    QVector<int> others;
    for (const SceneObject &other : std::as_const(m_objects))
        if (other.id != id && m_selected.contains(other.id) && other.hasMesh())
            others << other.id;
    if (others.isEmpty())
        return false;
    if (m_objects[row].modifiers.size() + others.size() > maxModifiers) {
        setError(SceneError::ManyCuts, {m_objects[row].name, QString::number(maxModifiers)});
        return false;
    }
    for (int other : std::as_const(others)) {
        const SceneObject &solid = std::as_const(m_objects)[rowOf(other)];
        if (!canCut(id, other)) {
            setError(SceneError::CutLoop, {solid.name, m_objects[row].name});
            return false;
        }
        if (!isClosedMesh(evaluatedMesh(solid))) {
            setError(SceneError::NotSolid, {solid.name});
            return false;
        }
    }
    if (!isClosedMesh(evaluatedMesh(m_objects[row]))) {
        setError(SceneError::NotSolid, {m_objects[row].name});
        return false;
    }
    clearError();
    const Snapshot before = snapshot();
    const QVector<Snapshot> undone = m_undo;
    for (int other : std::as_const(others)) {
        addBoolean(id, other, how);
        hangOn(other, id);
    }
    m_undo = undone;
    record(before);
    select(id);
    return true;
}

// A hole goes with the wall it is in: what cuts an object is made its child,
// unless it is something's child already, or something of its.
void Backend::hangOn(int id, int parent) {
    if (parentOf(id) < 0 && !descendantsOf({id}).contains(parent))
        setParent({id}, parent);
}

bool Backend::combineSelected(const QString &how) {
    BooleanKind kind;
    const int row = rowOf(m_selectedId);
    if (row < 0 || m_editing || m_selected.size() < 2 || !booleanFromName(how, &kind))
        return false;
    finishDrag();
    const SceneObject object = m_objects[row];
    QVector<SceneObject> others;
    for (const SceneObject &other : std::as_const(m_objects))
        if (other.id != object.id && m_selected.contains(other.id) && other.hasMesh())
            others << other;
    if (!object.hasMesh() || others.isEmpty())
        return false;
    for (const SceneObject &solid : QVector<SceneObject>{object} + others) {
        if (!isClosedMesh(solid.id == object.id && modifiersCanStay(solid, kind) ? solid.mesh : evaluatedMesh(solid))) {
            setError(SceneError::NotSolid, {solid.name});
            return false;
        }
    }
    QVector<MaterialPart> parts;
    const ShapeResult result = combined(object, others, kind, Modifier::Wears::Usual, &parts);
    if (!result.ok()) {
        if (result.crowded)
            setError(SceneError::ManyMaterials, {object.name, QString::number(maxMaterialParts)});
        else if (result.missed.isEmpty())
            setError(SceneError::NothingLeft, {object.name});
        else
            setError(SceneError::CutMissed, {result.missed, object.name});
        return false;
    }
    clearError();
    // Removing them, and the children they leave to their parents, is part
    // of the one step, so it is made by hand from before both.
    const Snapshot before = snapshot();
    const QVector<Snapshot> undone = m_undo;
    // What its modifiers make is in the result already.
    if (!modifiersCanStay(object, kind)) {
        if (!applyModifier(object.id, lastToBake(object))) {
            const QVector<ModifierTrouble> troubles = modifierTroubles(object);
            const auto trouble = std::find_if(troubles.cbegin(), troubles.cend(), didNothing);
            const Modifier *stuck = trouble == troubles.cend() ? nullptr : &object.modifiers[int(trouble - troubles.cbegin())];
            const int with = stuck ? rowOf(withKey(stuck->with)) : -1;
            setError(SceneError::ModifiersStay, {object.name, stuck ? troubleOf(*trouble, with < 0 ? stuck->marks : m_objects[with].name) : QString()});
            return false;
        }
    }
    putJoined(rowOf(object.id), result.mesh, parts);
    for (const SceneObject &other : std::as_const(others))
        remove(other.id);
    m_undo = undone;
    record(before);
    select(object.id);
    return true;
}
