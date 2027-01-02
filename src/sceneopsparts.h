#pragma once

#include <QColor>
#include <QHash>
#include <QJsonObject>
#include <QSet>

#include "agentcommands.h"
#include "attributes.h"
#include "backend.h"
#include "builtinimages.h"
#include "cuts.h"
#include "environment.h"
#include "sceneindex.h"
#include "sceneops.h"

// What the files that make up `omablend edit` share, and nothing else should:
// how an operation is described, and the scene it is being applied to.

namespace sceneops {

enum class Type {
    Ref,          // An object: its place in the list or its name.
    Refs,         // A list of those.
    RefOrNull,    // An object, or null for none.
    Group,        // A collection: its name, its path or "#id".
    GroupOrNull,
    PartOrNull,   // One of an object's materials by name, or null for its own.
    Vec3,         // [x, y, z]
    Scale,        // A number for all three axes, or [x, y, z].
    Number,       // A number in [min, max].
    Whole,        // A whole number in [min, max].
    Bool,
    True,         // true, or left out.
    Text,         // A string that isn't blank.
    FontName,     // A string, which may be empty.
    TextAlign,    // "left", "center" or "right".
    Color,        // "#rrggbb", or [r, g, b] from 0 to 1.
    Kind,
    Shading,
    Channel,
    Ease,
    Mesh,
    Target,       // [x, y, z] or an object.
    Focus,        // A distance, [x, y, z], a name, or {"object": index or name}.
    Modifiers,    // A list of modifiers to add.
    Keys,         // A list of {"frame", "value", "ease"}.
    Value,        // A key's value: its shape is the channel's.
    Frames,       // A list of frames.
    ModifierType,
    Recipe,       // A recipe: the name of one, or the whole of it.
    Inputs,       // {"name": number or object}, a recipe's own.
    Reads,        // {"name": {"distance": [a, b]}}, numbers read off other objects (see rig.h).
    Axes,         // [bool, bool, bool]
    Index,        // A whole number, counting from the end when negative.
    LightShape,      // "rectangle" or "disc" (see lightpanel.h).
    PictureViewName, // "filmic" or "standard" (see pictureview.h).
    Environment,  // The scene's environment as the file has it, or null.
    Vary,         // The layers of a material that varies, or null for none.
    Texture,      // A texture field as the file has it, or null for none.
    Points2,      // [[x, y], ...], at least min of them.
    Points3,      // [[x, y, z], ...], at least min of them.
    Bones,        // A list of bones to make: {"name", "head", "tail", "parent", "roll"}.
    Turns,        // How a pose turns bones: {"Thigh.L": [30, 0, 0], ...}.
    CurvePoints,  // A curve's points, as curve.h has them.
    BlendParts,   // A blend's parts, as blend.h has them.
    Radii,        // A number, or a list of them.
    Sides,        // MirrorAxes, or "" for none.
    Outlines,     // A list of those, for holes.
    Sizes,        // [number, ...], none below 0.
    Faces,        // A side's name, or a list of face numbers.
    Edges,        // "sharp", a side's name, or a list of [a, b].
    Share,        // mesh, material or both.
    Combine,      // union, difference or intersection.
    Wears,        // own or other.
    AttributeOn,  // point, edge, face or corner.
    AttributeType,
    Values,       // An attribute's values, checked with its type and mesh.
    Points,       // A list of vertex numbers.
    Made,         // What things are made of: a name, or one by object.
    Speeds,       // {"Ball": [5, 0, 0]}.
    Fabric,       // "silk", or {"Cape": "wool"}.
    Holder,       // An object, or {"Cape": "Chest"}.
    Pins,         // Vertex numbers or places.
    Strokes,      // What sculpt does, one after another: {"brush", "at", "radius", ...}.
    MirrorAxes,   // "x", or several of x, y and z.
    Comb,         // [x, y, z], the name of an attribute, or null.
    NameOrNull,   // A name, or null for none.
    ColorOrNull,
    Colors,       // A list of colours, or null for none.
    Shares,       // [number, ...], none below 0, or null for none.
    Settings,     // {"field": value, ...} of an operation's own, or null for none.
    Weight,       // How much of a shape: a number, or a formula.
};

struct Field {
    QString name;
    Type type;
    double min = 0, max = 0;
    QString help;
    // The rest of it, told only where the operation is asked for by itself.
    QString more = {};
};

struct OpSpec {
    QString name;
    QString summary;
    QVector<Field> fields;
    QString example;
};

inline const double lastFrame = Timing::maxFrame;

// The most copies one operation makes.
inline constexpr int maxCopies = 10000;

const QVector<OpSpec> &specs();

const OpSpec *specFor(const QString &name);

const Field *fieldOf(const OpSpec &spec, const QString &name);

QString quoted(const QString &text);

// "a mirror", "an array".
QString withArticle(const QString &word);

QStringList kindNames();

QStringList channelNames();

QStringList modifierNames();

QString number(double value);

QString rangeText(const Field &field);

// What a type accepts, as the reference and the errors say it.
QString typeText(const Field &field);

QString shown(const QJsonValue &value);

bool vec3(const QJsonValue &value, QVector3D *out = nullptr);

bool color(const QJsonValue &value, QColor *out = nullptr);

QVector3D colorValue(const QColor &rgb);

// A mesh as an operation gives it, with a sentence saying what is wrong.
bool parseMesh(const QJsonValue &value, PolyMesh *out, QString *why);

// A key's value for a channel, from what an operation gives.
bool keyValue(Channel channel, const QJsonValue &value, QVector3D *out, QString *why);

// What a texture takes, after why one was refused.
QString textureHelp();

// {"collection": name}, which names all in it, and the fields for one object
// that take it.
bool isCollectionRef(const QJsonValue &value);
bool takesCollection(const QString &field);

// Which modifier type a modifier field belongs to, or -1 for any.
int modifierFieldType(const QString &field);

QString modifierFieldOwner(const QString &field);

// The fields of set (and add) that change a channel a key can drive, and
// the channel each one drives.
const QHash<QString, Channel> &channelFields();

// The fields of paint that say how the material looks.
const QStringList &paintLooks();

// Pairs of fields that say the same thing two ways.
const QVector<QPair<QString, QString>> &clashes();

// The op with the long names of fields put as the file spells them.
bool normalise(QJsonObject *op, QString *why);

bool makesShape(const QString &op);

bool needsObjects(const QString &op);

// The shape of one operation, with no scene: its name, its fields, their
// types and ranges, and what must or mustn't go together.
bool checkShape(QJsonObject *op, QString *why);

// What an object is, for errors: a cube, a sun, a camera.
QString kindOf(const SceneObject &object);

QString nameOf(const SceneObject &object);

struct Box {
    QVector3D min, max;
};

QVector3D vec(const QJsonValue &value);

// One operation's result as it is being made: the objects it made or
// changed, by id, mapped to places once the whole batch is done.
struct Outcome {
    QVector<int> ids;
    QJsonArray removed;
    QJsonObject extra;
};

class GroundKept;
struct Run {
    Backend &backend;
    OpsWork *work = nullptr;

    // How far a long operation is; false when it is to stop, and says so.
    bool going(double share, QString *error) const {
        if (!work || !work->going || work->going(share))
            return true;
        *error = "it was stopped";
        return false;
    }
    // What kind of refusal the one being made is, for the window's own words.
    bool because(const char *kind, const QStringList &names = {}) const {
        if (work)
            work->trouble = {{"kind", QLatin1String(kind)}, {"names", QJsonArray::fromStringList(names)}};
        return false;
    }
    // The ground things were last stood on, as many operations in a row name the same.
    std::shared_ptr<GroundKept> ground = {};
    // What is to be said of the operation beside what its outcome does.
    QStringList said = {};

    const QVector<SceneObject> &stored() const { return backend.storedObjects(); }
    int rowOf(int id) const { return backend.rowOf(id); }
    const SceneObject &object(int id) const { return stored()[rowOf(id)]; }
    // The object as shown at the current frame.
    const SceneObject &shownObject(int id) const { return backend.objects()[rowOf(id)]; }
    int first() const { return backend.firstFrame(); }

    int resolve(const QJsonValue &reference, const QString &field, QString *error) const {
        // The usual case, found without reading every name.
        if (reference.isString()) {
            const QString text = reference.toString();
            const QList<int> named = backend.named(text);
            if (named.size() == 1)
                return named.first();
            if (const int id = named.isEmpty() && text.startsWith('#') ? backend.withKey(text.mid(1)) : -1; id > 0)
                return id;
        }
        QString why;
        const int row = resolveObject(stored(), reference, &why);
        if (row >= 0)
            return stored()[row].id;
        QString hint;
        if (reference.isString()) {
            QStringList names;
            for (const SceneObject &object : stored())
                names << object.name;
            if (!names.contains(reference.toString()))
                hint = didYouMean(reference.toString(), names);
        }
        *error = QString("%1: %2%3").arg(field, why, hint);
        return -1;
    }

    QString resolveGroup(const QString &reference, const QString &field, QString *error) const {
        QString why;
        const QString key = findCollection(backend.collections(), reference, &why);
        if (!why.isEmpty())
            *error = field + ": " + why;
        return key;
    }
    // The same, where there has to be one.
    QString needGroup(const QString &reference, const QString &field, QString *error) const {
        QString why;
        const QString key = resolveCollection(backend.collections(), reference, &why);
        if (key.isEmpty())
            *error = field + ": " + why;
        return key;
    }

    // The one something is to go in. It is plainly wanted when there is none of the
    // name, so it is made, with those its path names, and that is said. Not where
    // the name is likely a slip for one there is: then it isn't plain what was meant.
    QString groupToFill(const QString &reference, const QString &field, QString *error) {
        QString key = resolveGroup(reference, field, error);
        if (!key.isEmpty() || !error->isEmpty())
            return key;
        QStringList path = reference.split('/');
        for (QString &name : path)
            name = name.trimmed();
        if (reference.trimmed().startsWith('#') || path.contains(QString()))
            return needGroup(reference, field, error);
        QStringList names;
        for (const Collection &collection : backend.collections())
            names << collection.name;
        QString walked;
        for (const QString &name : std::as_const(path)) {
            walked += (walked.isEmpty() ? "" : " / ") + name;
            const QString there = resolveGroup(walked, field, error);
            if (!error->isEmpty())
                return {};
            if (!there.isEmpty()) {
                key = there;
                continue;
            }
            if (const QString slip = slipFor(name, names); !slip.isEmpty()) {
                *error = QString("%1: there is no collection \"%2\". Did you mean \"%3\"? To have both, make it first: {\"op\": \"collection\", \"name\": \"%2\"}")
                             .arg(field, name, slip);
                return {};
            }
            key = backend.addCollection(name, key);
            said << QString("Made the collection \"%1\", as there was none").arg(walked);
        }
        return key;
    }

    // The ids that "object" or "objects" name, each once, in the order given.
    bool targets(const QJsonObject &op, QVector<int> *ids, QString *error) const {
        const QString field = op.contains("objects") ? "objects" : "object";
        if (!resolveAll(op.contains("objects") ? op.value("objects").toArray() : QJsonArray{op.value("object")}, field, ids, error))
            return false;
        if (ids->isEmpty() && field == "object") {
            *error = QString("object: the collection %1 is empty").arg(quoted(op.value("object").toObject().value("collection").toString()));
            return false;
        }
        return true;
    }

    bool resolveAll(const QJsonArray &references, const QString &field, QVector<int> *ids, QString *error) const {
        for (const QJsonValue &reference : references) {
            if (reference.isObject()) {
                const QString key = needGroup(reference.toObject().value("collection").toString(), field, error);
                if (key.isEmpty())
                    return false;
                const QSet<int> had(ids->cbegin(), ids->cend());
                for (int id : backend.collectionObjects(key))
                    if (!had.contains(id))
                        *ids << id;
                continue;
            }
            const int id = resolve(reference, field, error);
            if (id < 0)
                return false;
            if (!ids->contains(id))
                *ids << id;
        }
        return true;
    }
};

// Whether an object can be cut by, or joined with, the other as it stands.
bool canCutBy(const Run &run, int id, int with, QString *error);

// What each boolean among these objects' modifiers that does nothing has
// wrong with it, for the result: later operations may yet put it right.
void reportTroubles(const Run &run, const QVector<int> &ids, Outcome *outcome);
// The same for all that aim, after what they aim at may have been hung under them.
void reportLostAims(const Run &run, Outcome *outcome);
// Adds the pictures these objects are to wear that can't be read.
void reportMissingImages(const Run &run, const QVector<int> &ids, Outcome *outcome);

// Adds a modifier of the fields' type and sets its fields; its place, or -1.
int addModifier(Run &run, int id, const QJsonObject &fields, QString *error);

bool applyRecipeOp(Run &run, const QJsonObject &op, Outcome *outcome, QString *error);
bool applyModifierOp(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error);

// Whether a formula can be worked out for an object as the scene is, or why not.
bool formulaFits(const Run &run, int id, const QString &text, QString *why);
// Why a channel of an object can't be given keys, or a value of its own, as a
// formula or its path has it; empty when it can.
QString keyRefused(const SceneObject &object, const Keyed &channel);
// Why a camera without perspective takes no fov.
QString noAngle(const SceneObject &camera);
QString setRefused(const SceneObject &object, Channel channel);
// The same after it was put somewhere, where a formula has one axis of it.
QString setUndone(const SceneObject &object, const QVector3D &asked);
// The number and drive operations, and follow.
bool applyFormulas(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error);
bool applyFollow(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error);
bool applyShapeOp(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error);
// The middle of what shows of it, or its place where it has no mesh.
QVector3D centreOf(const SceneObject &object);
bool applyAimOp(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error);
bool applyReachOp(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error);

bool applyKey(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error);

bool applyUnkey(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error);

bool applyRetime(Run &run, const QJsonObject &op, Outcome *outcome, QString *error);

bool applyClear(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error);

// A bone's place, turn and length for the head, the tail and the roll it is given by.
void placeBone(QJsonObject *fields);
// What is wrong with a skeleton's list of bones, or empty.
QString bonesProblem(const QJsonValue &bones);
bool applySkeleton(Run &run, const QJsonObject &op, Outcome *outcome, QString *error);
// Has an object give off particles (see particles.h).
bool applyParticles(Run &run, const QJsonObject &op, Outcome *outcome, QString *error);
// Has a surface grow hair (see hair.h).
bool applyHair(Run &run, const QJsonObject &op, Outcome *outcome, QString *error);

bool applySkin(Run &run, const QJsonObject &op, Outcome *outcome, QString *error);
// What is wrong with the bones a pose turns, or empty.
QString poseProblem(const QJsonValue &bones);
bool applyPose(Run &run, const QJsonObject &op, Outcome *outcome, QString *error);

// What is wrong with what simulate and drape are given, or empty.
QString madeProblem(const QJsonValue &made);
QString speedProblem(const QJsonValue &speeds);
QString pinsProblem(const QJsonValue &pins);
QString fabricProblem(const QJsonValue &made);
QString holderProblem(const QJsonValue &pinnedTo);
// Stands each on the ground under it, square to it as far as lean degrees; at the
// frame shown or, as set does without one, wherever it is. swept: on are those of a
// collection, of which the hidden ones are no ground.
bool standOnSurface(Run &run, const QVector<int> &ids, const QVector<int> &on, bool swept, double lean, bool atFrame, bool direct, QString *error);
// Has a character walk along a way, on level ground.
bool applyWalk(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error);
// Puts a motion made for level ground on ground that isn't.
bool applyGround(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error);
bool applySimulate(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error);
bool applyDrape(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error);
bool applyCloth(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error);
// What is wrong with a sculpt's strokes, or empty.
QString strokesProblem(const QJsonValue &strokes);
// The sculpt, remesh and simplify operations.
bool applySculpting(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error);

bool applyScene(Run &run, const QJsonObject &op, Outcome *outcome, QString *error);

bool applyCollection(Run &run, const QJsonObject &op, Outcome *outcome, QString *error);

bool applyRule(Run &run, const QJsonObject &op, Outcome *outcome, QString *error);

} // namespace sceneops
