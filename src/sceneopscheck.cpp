#include "builtinrecipes.h"
#include "recipe.h"
#include "sceneopsparts.h"
#include "sceneopsplace.h"

#include <QColor>
#include <QJsonObject>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>

#include "curveops.h"
#include "textops.h"
#include "blendops.h"
#include "agentcommands.h"
#include "attributejson.h"
#include "attributes.h"
#include "backend.h"
#include "builtinimages.h"
#include "depthoffield.h"
#include "environment.h"
#include "modelling.h"
#include "rig.h"
#include "sculptshown.h"
#include "shapeops.h"

// Whether an operation has the shape its table entry says, before anything is
// changed.

using namespace sceneops;

namespace sceneops {

QString shown(const QJsonValue &value) {
    switch (value.type()) {
    case QJsonValue::Null: return "null";
    case QJsonValue::Bool: return value.toBool() ? "true" : "false";
    case QJsonValue::Double: return number(value.toDouble());
    case QJsonValue::String: return quoted(value.toString());
    case QJsonValue::Array: return "a list of " + QString::number(value.toArray().size());
    case QJsonValue::Object: return "an object";
    default: return "nothing";
    }
}

} // namespace sceneops

namespace {

bool isWhole(const QJsonValue &value) {
    return value.isDouble() && std::abs(value.toDouble()) <= 1e9 && value.toDouble() == std::floor(value.toDouble());
}

// Finite as a float too, which is what the scene keeps.
bool isFinite(const QJsonValue &value) {
    return value.isDouble() && std::isfinite(value.toDouble()) && std::abs(value.toDouble()) <= 1e30;
}

// What someone who gives an ease the name another program has for it is after:
// the name here, or for CSS's own curves the numbers.
QString easeMeant(const QString &typed) {
    static const QRegularExpression curve("^\\s*(?:cubic-bezier)?\\s*[(\\[](.*)[)\\]]\\s*$", QRegularExpression::CaseInsensitiveOption);
    if (const auto found = curve.match(typed); found.hasMatch()) {
        QJsonArray numbers;
        for (const QString &part : found.captured(1).split(',')) {
            bool ok = false;
            numbers << part.toDouble(&ok);
            if (!ok)
                return {};
        }
        Ease ease;
        QString why;
        return easeFromJson(numbers, &ease, &why) ? QString(". Write its numbers by themselves: %1").arg(easeName(ease)) : ". " + why;
    }
    static const QHash<QString, QString> others{
        {"easeinout", "\"smooth\""}, {"ease", "[0.25, 0.1, 0.25, 1]"}, {"back", "\"overshoot\""}, {"backout", "\"overshoot\""},
        {"easeoutback", "\"overshoot\""}, {"backin", "\"anticipate\""}, {"easeinback", "\"anticipate\""}, {"anticipation", "\"anticipate\""},
        {"backinout", "\"anticipateOvershoot\""}, {"easeinoutback", "\"anticipateOvershoot\""}, {"easeoutbounce", "\"bounce\""}, {"bounceout", "\"bounce\""},
        {"easeoutelastic", "\"elastic\""}, {"elasticout", "\"elastic\""}, {"spring", "\"elastic\""}, {"step", "\"constant\""}, {"hold", "\"constant\""}};
    QString plain = typed.toLower();
    plain.remove(QRegularExpression("[^a-z]"));
    if (const QString here = others.value(plain); !here.isEmpty())
        return QString(". Did you mean %1?").arg(here);
    const QString near = didYouMean(typed, easeNames());
    return near.isEmpty() ? QString() : "." + near;
}

bool isRef(const QJsonValue &value) { return value.isString() || (isWhole(value) && value.toDouble() >= 0); }

} // namespace

namespace sceneops {

bool vec3(const QJsonValue &value, QVector3D *out) {
    const QJsonArray list = value.toArray();
    if (!value.isArray() || list.size() != 3)
        return false;
    for (const QJsonValue &part : list)
        if (!isFinite(part))
            return false;
    if (out)
        *out = QVector3D(float(list[0].toDouble()), float(list[1].toDouble()), float(list[2].toDouble()));
    return true;
}

bool color(const QJsonValue &value, QColor *out) {
    QColor read;
    if (value.isString()) {
        read = QColor::fromString(value.toString());
    } else if (value.isArray()) {
        QVector3D rgb;
        if (!vec3(value, &rgb))
            return false;
        for (int i = 0; i < 3; ++i)
            if (rgb[i] < 0 || rgb[i] > 1)
                return false;
        read = QColor::fromRgbF(rgb.x(), rgb.y(), rgb.z());
    }
    if (!read.isValid())
        return false;
    if (out)
        *out = read.toRgb();
    return true;
}

QVector3D colorValue(const QColor &rgb) { return {float(rgb.redF()), float(rgb.greenF()), float(rgb.blueF())}; }

// A mesh as an operation gives it, with a sentence saying what is wrong.
bool parseMesh(const QJsonValue &value, PolyMesh *out, QString *why) {
    const QJsonObject object = value.toObject();
    if (!value.isObject() || !object.value("vertices").isArray() || !object.value("faces").isArray()) {
        *why = "mesh must be {\"vertices\": [[x, y, z], ...], \"faces\": [[0, 1, 2], ...]}";
        return false;
    }
    for (auto it = object.begin(); it != object.end(); ++it)
        if (it.key() != "vertices" && it.key() != "faces" && it.key() != "attributes") {
            *why = QString("mesh has an unknown field %1: it takes vertices, faces and attributes").arg(quoted(it.key()));
            return false;
        }
    PolyMesh mesh;
    const QJsonArray vertices = object.value("vertices").toArray();
    for (qsizetype v = 0; v < vertices.size(); ++v) {
        QVector3D point;
        if (!vec3(vertices[v], &point)) {
            *why = QString("mesh.vertices[%1] must be three numbers [x, y, z]").arg(v);
            return false;
        }
        mesh.vertices << point;
    }
    const QJsonArray faces = object.value("faces").toArray();
    if (faces.isEmpty()) {
        *why = "mesh.faces is empty: a mesh needs at least one face";
        return false;
    }
    for (qsizetype f = 0; f < faces.size(); ++f) {
        const QJsonArray corners = faces[f].toArray();
        if (!faces[f].isArray() || corners.size() < 3) {
            *why = QString("mesh.faces[%1] must list three or more vertex numbers").arg(f);
            return false;
        }
        QVector<int> face;
        for (qsizetype c = 0; c < corners.size(); ++c) {
            const QJsonValue corner = corners[c];
            if (!isWhole(corner) || corner.toDouble() < 0 || corner.toDouble() >= vertices.size()) {
                *why = QString("mesh.faces[%1][%2] is %3, but a corner is a vertex number from 0 to %4")
                           .arg(f)
                           .arg(c)
                           .arg(shown(corner))
                           .arg(vertices.size() - 1);
                return false;
            }
            if (face.contains(corner.toInt())) {
                *why = QString("mesh.faces[%1] names vertex %2 twice").arg(f).arg(corner.toInt());
                return false;
            }
            face << corner.toInt();
        }
        mesh.faces << face;
    }
    if (object.contains("attributes")) {
        QString wrong;
        if (!attributesFromJson(object.value("attributes"), &mesh, &wrong)) {
            *why = "mesh." + wrong;
            return false;
        }
    }
    if (out)
        *out = mesh;
    return true;
}

// A key's value for a channel, from what an operation gives.
bool keyValue(Channel channel, const QJsonValue &value, QVector3D *out, QString *why) {
    const QString name = channel == Channel::Number ? QString("a number") : channel == Channel::Shape ? QString("a shape") : channelName(channel);
    switch (channel) {
    case Channel::Position:
    case Channel::Rotation:
    case Channel::Scale:
        if (vec3(value, out))
            return true;
        *why = QString("a key's value on %1 must be three numbers [x, y, z], not %2").arg(name, shown(value));
        return false;
    case Channel::Color: {
        QColor rgb;
        if (color(value, &rgb)) {
            if (out)
                *out = colorValue(rgb);
            return true;
        }
        *why = QString("a color key's value must be \"#rrggbb\" or [r, g, b] from 0 to 1, not %1").arg(shown(value));
        return false;
    }
    case Channel::Visible:
        if (value.isBool() || (value.isDouble() && (value.toDouble() == 0 || value.toDouble() == 1))) {
            if (out)
                *out = {value.isBool() ? (value.toBool() ? 1.0f : 0.0f) : float(value.toDouble()), 0, 0};
            return true;
        }
        *why = QString("a visible key's value must be true or false, not %1").arg(shown(value));
        return false;
    case Channel::Active:
        if ((value.isBool() && value.toBool()) || (value.isDouble() && value.toDouble() == 1)) {
            if (out)
                *out = {1, 0, 0};
            return true;
        }
        *why = QString("an active key is a cut to the camera, so its value is true, not %1: to cut away, key active on "
                       "the camera to cut to").arg(shown(value));
        return false;
    default: {
        double low = 0, high = 1;
        if (channel == Channel::Emission)
            high = SurfaceMaterial::maxEmission;
        else if (channel == Channel::Strength)
            high = maxStrength;
        else if (channel == Channel::FieldOfView)
            low = minFieldOfView, high = maxFieldOfView;
        else if (channel == Channel::Height)
            low = minParallelHeight, high = maxParallelHeight;
        else if (channel == Channel::Focus)
            low = minFocus, high = maxFocus;
        else if (channel == Channel::Blur)
            high = maxBlur;
        else if (channel == Channel::Along || channel == Channel::Number)
            low = -maxAlong, high = maxAlong;
        else if (channel == Channel::Shape)
            low = -maxShapeWeight, high = maxShapeWeight;
        if (isFinite(value) && value.toDouble() >= low && value.toDouble() <= high) {
            if (out)
                *out = {float(value.toDouble()), 0, 0};
            return true;
        }
        *why = QString("a key's value on %1 must be a number from %2 to %3, not %4")
                   .arg(name, number(low), number(high), shown(value));
        return false;
    }
    }
}

} // namespace sceneops

namespace {

bool checkKeys(Channel channel, bool haveChannel, const QJsonValue &value, QString *why);

bool checkModifierFields(const QJsonObject &fields, const QString &where, bool adding, QString *why);

// Faces or edges by a word or by their numbers.
bool checkFaces(const Field &field, const QJsonValue &value, QString *why) {
    const auto fail = [&](const QString &wanted) {
        *why = QString("%1 must be %2, not %3").arg(field.name, wanted, shown(value));
        return false;
    };
    const QString byPlace = ", or a place, like {\"where\": \"y > 2\"}";
    const QJsonArray list = value.toArray();
    if (field.type == Type::Faces)
        return sideNames().contains(value.toString())
            || (!list.isEmpty() && std::all_of(list.begin(), list.end(), [](const QJsonValue &one) { return isWhole(one) && one.toDouble() >= 0; }))
            || fail("a side (" + sideNames().join(", ") + "), a list of face numbers" + byPlace);
    return value.toString() == "sharp" || sideNames().contains(value.toString())
        || (!list.isEmpty() && std::all_of(list.begin(), list.end(), [](const QJsonValue &one) {
                const QJsonArray pair = one.toArray();
                return pair.size() == 2 && isWhole(pair[0]) && isWhole(pair[1]) && pair[0].toDouble() >= 0 && pair[1].toDouble() >= 0;
            }))
        || fail("sharp, a side (" + sideNames().join(", ") + "), a list of edges [a, b] by their vertices' numbers" + byPlace);
}

// Whether a value has a field's type, and if not why not.
bool checkType(const Field &field, const QJsonValue &value, QString *why) {
    const QString name = field.name;
    auto fail = [&](const QString &wanted) {
        *why = QString("%1 must be %2, not %3").arg(name, wanted, shown(value));
        return false;
    };
    switch (field.type) {
    case Type::Ref:
        if (isCollectionRef(value)) {
            if (takesCollection(name))
                return true;
            *why = QString("%1 is one object, and a collection is many: name the one").arg(name);
            return false;
        }
        return isRef(value) || fail("an object's index (a whole number from 0) or its name (a string)");
    case Type::RefOrNull:
        if (isCollectionRef(value)) {
            *why = QString("%1 is one object, and a collection is many: name the one").arg(name);
            return false;
        }
        return value.isNull() || isRef(value) || fail("an object's index or name, or null for none");
    case Type::Group:
        return (value.isString() && !value.toString().trimmed().isEmpty()) || fail("a collection's name");
    case Type::GroupOrNull:
        return value.isNull() || (value.isString() && !value.toString().trimmed().isEmpty()) || fail("a collection's name, or null for none");
    case Type::PartOrNull: {
        if (value.isNull())
            return true;
        if (!value.isString())
            return fail("a material's name, or null for the object's own");
        const QString wrong = partNameProblem(value.toString());
        if (!wrong.isEmpty())
            *why = field.name + ": " + wrong;
        return wrong.isEmpty();
    }
    case Type::Refs: {
        const QJsonArray list = value.toArray();
        // Only ground's body may be none, as leaving it out has one found.
        if (!value.isArray() || (list.isEmpty() && field.name != "body"))
            return fail("a list of objects' indexes or names");
        for (const QJsonValue &item : list)
            if (!isRef(item) && !(item.isObject() && item.toObject().size() == 1 && item.toObject().value("collection").isString()))
                return fail("a list of objects' indexes (whole numbers from 0) or names (strings)");
        return true;
    }
    case Type::Vec3: {
        QVector3D v;
        if (!vec3(value, &v))
            return fail("three numbers [x, y, z]");
        if (field.max > field.min)
            for (int i = 0; i < 3; ++i)
                if (v[i] < field.min || v[i] > field.max)
                    return fail("three numbers each from " + rangeText(field));
        return true;
    }
    case Type::Scale:
        return isFinite(value) || vec3(value) || fail("a number, or three numbers [x, y, z]");
    case Type::Number:
        return (isFinite(value) && value.toDouble() >= field.min && value.toDouble() <= field.max)
            || fail("a number from " + rangeText(field));
    case Type::Whole:
        return (isWhole(value) && value.toDouble() >= field.min && value.toDouble() <= field.max)
            || fail("a whole number from " + rangeText(field));
    case Type::Points2:
        return isPoints2(value, int(field.min)) || fail(QString("a list of at least %1 points [x, y]").arg(int(field.min)));
    case Type::Points3:
        return isPoints3(value, int(field.min)) || fail(QString("a list of at least %1 points [x, y, z]").arg(int(field.min)));
    case Type::Bones: {
        const QString problem = bonesProblem(value);
        *why = "bones: " + problem;
        return problem.isEmpty();
    }
    case Type::Turns: {
        const QString problem = poseProblem(value);
        *why = "bones: " + problem;
        return problem.isEmpty();
    }
    case Type::Made:
    case Type::Speeds:
    case Type::Fabric:
    case Type::Holder:
    case Type::Pins: {
        const QString problem = field.type == Type::Made ? madeProblem(value) : field.type == Type::Speeds ? speedProblem(value)
            : field.type == Type::Fabric ? fabricProblem(value) : field.type == Type::Holder ? holderProblem(value) : pinsProblem(value);
        *why = field.name + ": " + problem;
        return problem.isEmpty();
    }
    case Type::Strokes: {
        const QString problem = strokesProblem(value);
        *why = problem;
        return problem.isEmpty();
    }
    case Type::MirrorAxes: {
        const QString axes = value.toString();
        return (!axes.isEmpty() && std::all_of(axes.begin(), axes.end(), [](QChar axis) { return QString("xyz").contains(axis); }))
            || fail("\"x\", \"y\", \"z\", or several of them together like \"xz\"");
    }
    case Type::Weight:
        return (value.isString() && !value.toString().trimmed().isEmpty()) || (isFinite(value) && std::abs(value.toDouble()) <= maxShapeWeight)
            || fail(QString("a number, 0 not at all and 1 all of it, and from %1 to %2, or a formula").arg(number(-maxShapeWeight), number(maxShapeWeight)));
    case Type::CurvePoints: {
        QString problem;
        return isCurvePoints(value, &problem) || fail("points a curve can go through: " + problem);
    }
    case Type::BlendParts: {
        Blend blend;
        return blendFromJson(QJsonObject{{"parts", value}}, &blend, why);
    }
    case Type::Radii: {
        const QJsonArray list = value.toArray();
        return (isFinite(value) && value.toDouble() >= 0)
            || (!list.isEmpty() && std::all_of(list.begin(), list.end(), [](const QJsonValue &one) { return isFinite(one) && one.toDouble() >= 0; }))
            || fail("a number, or one for each point, none below 0");
    }
    case Type::Sides: {
        const QString axes = value.toString();
        return (value.isString() && std::all_of(axes.begin(), axes.end(), [](QChar axis) { return QString("xyz").contains(axis); }))
            || fail("\"x\", \"y\", \"z\", several of them together like \"xz\", or \"\" for none");
    }
    case Type::Outlines: {
        const QJsonArray list = value.toArray();
        return (value.isArray() && std::all_of(list.begin(), list.end(), [](const QJsonValue &one) { return isPoints2(one, 3); }))
            || fail("a list of outlines, each a list of at least 3 points [x, y]");
    }
    case Type::Shares:
    case Type::Colors: {
        const QJsonArray list = value.toArray();
        const bool colors = field.type == Type::Colors;
        QColor rgb;
        return value.isNull() || (!list.isEmpty() && std::all_of(list.begin(), list.end(), [&](const QJsonValue &one) { return colors ? color(one, &rgb) : isFinite(one) && one.toDouble() >= 0; }))
            || fail(colors ? "a list of colours, or null for none" : "a list of numbers, none below 0, or null for none");
    }
    case Type::Settings:
        return value.isNull() || value.isObject() || fail("settings of its own, {\"field\": value, ...}, or null for none");
    case Type::Sizes: {
        const QJsonArray list = value.toArray();
        return (!list.isEmpty() && std::all_of(list.begin(), list.end(), [](const QJsonValue &one) { return isFinite(one) && one.toDouble() >= 0; }))
            || fail("a list of numbers, none below 0");
    }
    case Type::Faces:
    case Type::Edges:
        if (value.isObject()) {
            const QString wrong = placeProblem(value.toObject());
            if (!wrong.isEmpty())
                *why = QString("%1 by place %2").arg(name, wrong);
            return wrong.isEmpty();
        }
        return checkFaces(field, value, why);
    case Type::Share:
        return QStringList{"both", "mesh", "material"}.contains(value.toString()) || fail("both, mesh or material");
    case Type::Combine: {
        BooleanKind kind;
        return booleanFromName(value.toString(), &kind) || fail("difference, union or intersection");
    }
    case Type::Wears: {
        Modifier::Wears wears;
        return wearsFromName(value.toString(), &wears) || fail("own or other");
    }
    case Type::AttributeOn: {
        ::AttributeOn on;
        return attributeOnFromName(value.toString(), &on) || fail("point, edge, face or corner");
    }
    case Type::AttributeType: {
        ::AttributeType type;
        return attributeTypeFromName(value.toString(), &type) || fail("number, whole, flag, vector2, vector3 or color");
    }
    case Type::Values:
        return value.isArray() || fail("a list of values");
    case Type::Points: {
        const QJsonArray list = value.toArray();
        return (!list.isEmpty() && std::all_of(list.begin(), list.end(), [](const QJsonValue &one) { return isWhole(one) && one.toDouble() >= 0; }))
            || fail("a list of points by their numbers");
    }
    case Type::Index:
        return isWhole(value) || fail("a whole number (from 0, or -1 for the last)");
    case Type::Bool:
        return value.isBool() || fail("true or false");
    case Type::True:
        return (value.isBool() && value.toBool()) || fail("true (or left out)");
    case Type::Text:
        return (value.isString() && !value.toString().trimmed().isEmpty()) || fail("a name that isn't blank");
    case Type::FontName:
        return value.isString() || fail("the name of a font family");
    case Type::TextAlign:
        return QStringList{"left", "center", "right"}.contains(value.toString()) || fail("left, center or right");
    case Type::Color:
        return color(value) || fail("a colour \"#rrggbb\", or [r, g, b] each from 0 to 1");
    case Type::ColorOrNull:
        return value.isNull() || color(value) || fail("a colour \"#rrggbb\", [r, g, b] each from 0 to 1, or null");
    case Type::NameOrNull:
        return value.isNull() || (value.isString() && !value.toString().trimmed().isEmpty()) || fail("a name, or null for none");
    case Type::Comb: {
        QVector3D way;
        return value.isNull() || (value.isString() && !value.toString().trimmed().isEmpty()) || (vec3(value, &way) && !way.isNull())
            || fail("a direction [x, y, z] in the object's own axes, the name of a Vector3 attribute, or null");
    }
    case Type::Kind:
        if (value.isString() && kindNames().contains(value.toString()))
            return true;
        *why = QString("kind must be one of %1, not %2.%3")
                   .arg(kindNames().join(", "), shown(value), didYouMean(value.toString(), kindNames()));
        return false;
    case Type::Shading: {
        Shading shading;
        return (value.isString() && shadingFromName(value.toString(), &shading)) || fail("auto, flat or smooth");
    }
    case Type::Channel: {
        Keyed channel;
        if (value.isString() && keyedFromName(value.toString(), &channel))
            return true;
        // What an operation sets but no key holds: a guess at a channel's name
        // would only mislead.
        static const QHash<QString, QString> still{
            {"exposure", "the scene's exposure"}, {"whiteBalance", "the scene's white balance"}, {"view", "the scene's view"}, {"shutter", "the scene's shutter"}, {"halo", "the scene's halo"},
            {"width", "an area light's width"}, {"shape", "an area light's shape"}};
        if (const QString what = still.value(value.toString()); !what.isEmpty()) {
            *why = QString("%1 can't be keyed: it is the same in every frame. A channel is one of %2.")
                       .arg(what, channelNames().join(", "));
            (*why)[0] = why->at(0).toUpper();
            return false;
        }
        *why = QString("channel must be one of %1, or a number or a shape of the object's by name, like \"number.width\" or \"shape.smile\", not %2.%3")
                   .arg(channelNames().join(", "), shown(value), didYouMean(value.toString(), channelNames()));
        return false;
    }
    case Type::Ease: {
        Ease ease;
        if (easeFromJson(value, &ease, why))
            return true;
        if (value.isString())
            *why += easeMeant(value.toString());
        return false;
    }
    case Type::Mesh:
        return parseMesh(value, nullptr, why);
    case Type::Target:
        return vec3(value) || isRef(value) || isCollectionRef(value) || fail("a point [x, y, z], an object's index or name, or {\"collection\": name}");
    case Type::Focus:
        // A number is a distance here, never an index: an object by its
        // index is given as {"object": 3}.
        if (value.isDouble())
            return (isFinite(value) && value.toDouble() >= field.min && value.toDouble() <= field.max)
                || fail("a distance " + rangeText(field));
        return vec3(value) || value.isString() || isCollectionRef(value)
            || (value.isObject() && value.toObject().size() == 1 && isRef(value.toObject().value("object")))
            || fail("a distance, a point [x, y, z], an object's name, or {\"object\": index or name}");
    case Type::Modifiers: {
        if (!value.isArray())
            return fail("a list of modifiers, each like {\"type\": \"mirror\"}");
        const QJsonArray list = value.toArray();
        for (qsizetype i = 0; i < list.size(); ++i) {
            const QString where = QString("modifiers[%1]").arg(i);
            if (!list[i].isObject()) {
                *why = where + " must be an object like {\"type\": \"array\", \"count\": 2}";
                return false;
            }
            if (!checkModifierFields(list[i].toObject(), where, true, why))
                return false;
        }
        if (list.size() > maxModifiers) {
            *why = QString("an object takes at most %1 modifiers").arg(maxModifiers);
            return false;
        }
        return true;
    }
    case Type::Keys:
        return checkKeys(Channel::Position, false, value, why);
    case Type::Value:
        return true; // Checked with its channel.
    case Type::Frames: {
        const QJsonArray list = value.toArray();
        if (!value.isArray() || list.isEmpty())
            return fail("a list of frames");
        for (const QJsonValue &item : list)
            if (!isWhole(item) || item.toDouble() < Timing::minFrame || item.toDouble() > Timing::maxFrame)
                return fail(QString("a list of whole frames from %1 to %2").arg(Timing::minFrame).arg(Timing::maxFrame));
        return true;
    }
    case Type::ModifierType:
        if (value.isString() && modifierNames().contains(value.toString()))
            return true;
        if (value.toString() == "skin") {
            *why = "a skin needs bones and weights: add it with the skin operation";
            return false;
        }
        *why = QString("type must be mirror, array, subdivision, bevel, solidify, boolean or recipe, not %1.%2")
                   .arg(shown(value), didYouMean(value.toString(), modifierNames()));
        return false;
    case Type::Recipe: {
        QString wrong;
        if (value.isObject() ? ::Recipe::read(value, &wrong) != nullptr : value.isString() && !value.toString().trimmed().isEmpty())
            return true;
        *why = wrong.isEmpty() ? QString("recipe must be the name of one, or a whole one, not " + shown(value)) : "recipe: " + wrong;
        return false;
    }
    case Type::Inputs: {
        const QJsonObject inputs = value.toObject();
        if (!value.isObject() || std::any_of(inputs.begin(), inputs.end(), [](const QJsonValue &one) { return !one.isDouble() && !one.isString() && !one.isNull(); }))
            return fail("{\"name\": value, ...}, each a number, a text or null");
        return true;
    }
    case Type::Reads: {
        const QJsonObject reads = value.toObject();
        if (!value.isObject())
            return fail("{\"near\": {\"distance\": [\"Door\", \"Visitor\"]}, ...}, each what a name stands for, or null");
        for (auto it = reads.begin(); it != reads.end(); ++it) {
            if (it.value().isNull())
                continue;
            RigRead read;
            const QString wrong = it.value().isObject() ? read.take(it.value().toObject())
                                                        : QString("say what to read, like {\"distance\": [\"Door\", \"Visitor\"]}, or null for none");
            if (!wrong.isEmpty()) {
                *why = QString("%1.%2: %3").arg(field.name, it.key(), wrong);
                return false;
            }
        }
        return true;
    }
    case Type::Axes: {
        const QJsonArray list = value.toArray();
        if (!value.isArray() || list.size() != 3 || !list[0].isBool() || !list[1].isBool() || !list[2].isBool())
            return fail("[x, y, z], each true or false");
        return true;
    }
    case Type::Environment: {
        if (value.isNull())
            return true;
        ::Environment environment;
        QString wrong;
        if (!value.isObject())
            return fail("an object like {\"kind\": \"sky\", \"sunHeight\": 35}, or null for the studio");
        if (!EnvironmentFile::fromJson(value, &environment, &wrong)) {
            *why = QString("environment has no valid %1: %2").arg(wrong.mid(QString("environment ").size()), shown(value));
            return false;
        }
        return true;
    }
    case Type::LightShape: {
        bool disc = false;
        return panelShapeFrom(value.toString(), &disc) || fail("rectangle or disc");
    }
    case Type::PictureViewName: {
        bool filmic = false;
        return viewFromName(value.toString(), &filmic) || fail("filmic or standard");
    }
    case Type::Texture: {
        SceneTexture texture;
        if (value.isNull() || textureFromJson(value, &texture, nullptr, why))
            return true;
        *why += textureHelp();
        return false;
    }
    case Type::Vary: {
        MaterialVary vary;
        return MaterialVary::read(value, &vary, why);
    }
    }
    return true;
}

// A key list's entries, each {"frame", "value", "ease"}; the values are
// checked against the channel when it is known.
bool checkKeys(Channel channel, bool haveChannel, const QJsonValue &value, QString *why) {
    const QJsonArray list = value.toArray();
    if (!value.isArray() || list.isEmpty()) {
        *why = "keys must be a list like [{\"frame\": 1, \"value\": [0, 0, 0]}, ...]";
        return false;
    }
    const Field frame{"frame", Type::Whole, Timing::minFrame, lastFrame, {}};
    const Field ease{"ease", Type::Ease, 0, 0, {}};
    for (qsizetype i = 0; i < list.size(); ++i) {
        const QString where = QString("keys[%1]").arg(i);
        const QJsonObject key = list[i].toObject();
        if (!list[i].isObject() || !key.contains("frame")) {
            *why = where + " must be an object with a frame, like {\"frame\": 24, \"value\": [0, 1, 0]}";
            return false;
        }
        for (auto it = key.begin(); it != key.end(); ++it) {
            if (it.key() != "frame" && it.key() != "value" && it.key() != "ease") {
                *why = QString("%1 has an unknown field %2: a key takes frame, value and ease.%3")
                           .arg(where, quoted(it.key()), didYouMean(it.key(), {"frame", "value", "ease"}));
                return false;
            }
        }
        QString inner;
        if (!checkType(frame, key.value("frame"), &inner) || (key.contains("ease") && !checkType(ease, key.value("ease"), &inner))
            || (haveChannel && key.contains("value") && !keyValue(channel, key.value("value"), nullptr, &inner))) {
            *why = where + ": " + inner;
            return false;
        }
    }
    return true;
}

} // namespace

namespace sceneops {

// Which modifier type a modifier field belongs to, or -1 for any.
int modifierFieldType(const QString &field) {
    if (field == "axes")
        return Modifier::Mirror;
    if (field == "count" || field == "offset")
        return Modifier::Array;
    if (field == "levels")
        return Modifier::Subdivision;
    if (field == "with" || field == "how" || field == "keep" || field == "wears")
        return Modifier::Boolean;
    if (field == "recipe" || field == "inputs" || field == "shows")
        return Modifier::Recipe;
    if (field == "method")
        return Modifier::Skin;
    if (field == "width" || field == "segments" || field == "angle" || field == "marks")
        return Modifier::Bevel;
    if (field == "thickness" || field == "side" || field == "rims" || field == "even")
        return Modifier::Solidify;
    return -1;
}

QString modifierFieldOwner(const QString &field) {
    switch (modifierFieldType(field)) {
    case Modifier::Mirror: return "a mirror's";
    case Modifier::Array: return "an array's";
    case Modifier::Subdivision: return "a subdivision's";
    case Modifier::Boolean: return "a boolean's";
    case Modifier::Recipe: return "a recipe's";
    case Modifier::Skin: return "a skin's";
    case Modifier::Bevel: return "a bevel's";
    case Modifier::Solidify: return "a solidify's";
    }
    return {};
}

} // namespace sceneops

namespace {

// What the modifier operation can change of one there is.
constexpr const char *modifierFields[] = {"enabled", "axes", "count", "offset", "levels", "with", "how", "keep", "wears", "recipe", "inputs", "shows", "method",
                                          "width", "segments", "angle", "marks", "thickness", "side", "rims", "even"};

QString builtinList() {
    return "\"builtin:" + builtinrecipes::names().join("\", \"builtin:") + "\", the name of one the scene has, or a whole one";
}

// A modifier as add's "modifiers" lists it, or the fields of a modifier
// operation: each field known, of its type, and belonging to the type.
bool checkModifierFields(const QJsonObject &fields, const QString &where, bool adding, QString *why) {
    const OpSpec *spec = specFor("modifier");
    QStringList names;
    for (const Field &field : spec->fields)
        if (!adding || (field.name != "object" && field.name != "objects" && field.name != "index" && field.name != "remove"
                        && field.name != "apply"))
            names << field.name;
    for (auto it = fields.begin(); it != fields.end(); ++it) {
        if (adding && it.key() == "op")
            continue;
        const Field *field = fieldOf(*spec, it.key());
        if (!field || !names.contains(it.key())) {
            *why = QString("%1 has an unknown field %2: it takes %3.%4")
                       .arg(where, quoted(it.key()), names.join(", "), didYouMean(it.key(), names));
            return false;
        }
        QString inner;
        if (!checkType(*field, it.value(), &inner)) {
            *why = where + ": " + inner;
            return false;
        }
    }
    if (adding && !fields.contains("type")) {
        *why = where + " needs a type: mirror, array, subdivision, bevel, solidify, boolean or recipe";
        return false;
    }
    if (fields.contains("type")) {
        Modifier::Type type;
        modifierTypeFromName(fields.value("type").toString(), &type);
        if (type == Modifier::Boolean && !fields.contains("with") && !fields.contains("index")) {
            *why = where + " needs \"with\": the object to cut by, or to join";
            return false;
        }
        if (type == Modifier::Recipe && !fields.contains("recipe") && !fields.contains("index")) {
            *why = where + " needs \"recipe\": " + builtinList();
            return false;
        }
        if (fields.contains("marks") && fields.contains("angle")) {
            *why = where + ": give angle or marks, not both: each says which edges";
            return false;
        }
        for (auto it = fields.begin(); it != fields.end(); ++it) {
            const int owner = modifierFieldType(it.key());
            if (owner >= 0 && owner != int(type)) {
                *why = QString("%1: %2 is %3 field, and this modifier is %4")
                           .arg(where, it.key(), modifierFieldOwner(it.key()), withArticle(fields.value("type").toString()));
                return false;
            }
        }
    }
    return true;
}

} // namespace

namespace {

// What a retime is asked to do must be one thing, and a change.
bool checkRetime(const QJsonObject &op, QString *why) {
    const int ways = op.contains("shift") + op.contains("stretch") + op.contains("length");
    if (ways != 1) {
        *why = ways == 0 ? "retime needs one of shift (frames later, or earlier when negative), stretch (1.2 is 20% slower) or "
                           "length (how many frames from to to take)"
                         : "give one of shift, stretch or length";
        return false;
    }
    if (op.contains("shift") && op.value("shift").toInt() == 0) {
        *why = "a shift of 0 changes nothing";
        return false;
    }
    if (op.contains("stretch") && op.value("stretch").toDouble() == 1) {
        *why = "a stretch of 1 changes nothing: 1.2 is 20% slower, 0.5 twice as fast";
        return false;
    }
    if (op.contains("shift") && op.contains("ripple")) {
        *why = "ripple goes with stretch and length; a shift with no to moves everything from from on, and with one only what is between";
        return false;
    }
    if (op.contains("hold") && (!op.contains("shift") || op.value("shift").toInt() < 0 || op.contains("to"))) {
        *why = "hold is for time put in: a shift above 0 with no to";
        return false;
    }
    if (op.contains("from") && op.contains("to") && op.value("to").toInt() < op.value("from").toInt()) {
        *why = QString("to (%1) is before from (%2)").arg(op.value("to").toInt()).arg(op.value("from").toInt());
        return false;
    }
    return true;
}

} // namespace

namespace sceneops {

// The shape of one operation, with no scene: its name, its fields, their
// types and ranges, and what must or mustn't go together.
bool checkShape(QJsonObject *op, QString *why) {
    if (!op->value("op").isString()) {
        *why = "an operation needs \"op\": one of " + QStringList([] {
                   QStringList names;
                   for (const OpSpec &spec : specs())
                       names << spec.name;
                   return names;
               }()).join(", ");
        return false;
    }
    const QString name = op->value("op").toString();
    const OpSpec *spec = specFor(name);
    if (!spec) {
        QStringList names;
        for (const OpSpec &s : specs())
            names << s.name;
        *why = QString("there is no operation %1.%2 The operations are %3.")
                   .arg(quoted(name), didYouMean(name, names), names.join(", "));
        return false;
    }
    if (!normalise(op, why))
        return false;
    QStringList names;
    for (const Field &field : spec->fields)
        names << field.name;
    for (auto it = op->begin(); it != op->end(); ++it) {
        if (it.key() == "op")
            continue;
        const Field *field = fieldOf(*spec, it.key());
        if (!field && name == "scene" && QStringList{"frame", "keys", "ease"}.contains(it.key())) {
            *why = "scene has no " + quoted(it.key()) + ": exposure, whiteBalance and the scene's other settings can't be keyed, "
                   "each holds for every frame. Key a light's strength or color, or cut to another camera, instead.";
            return false;
        }
        if (!field) {
            *why = QString("%1 has no field %2.%3 It takes %4.")
                       .arg(name, quoted(it.key()), didYouMean(it.key(), names), names.join(", "));
            return false;
        }
        if (!checkType(*field, it.value(), why))
            return false;
    }
    for (const auto &[a, b] : clashes())
        if (op->contains(a) && op->contains(b)) {
            *why = QString("give %1 or %2, not both").arg(a, b);
            return false;
        }
    if (needsObjects(name) && !op->contains("object") && !op->contains("objects")) {
        *why = name + " needs \"object\" (an index or a name) or \"objects\" (a list of them)";
        return false;
    }
    if (name == "add") {
        if (!op->contains("kind")) {
            *why = "add needs a kind: " + kindNames().join(", ");
            return false;
        }
        const QString kind = op->value("kind").toString();
        if ((kind == importedKind) != op->contains("mesh")) {
            *why = kind == importedKind ? QString("kind mesh needs a mesh: {\"vertices\": [[x, y, z], ...], \"faces\": [[0, 1, 2], ...]}")
                                        : QString("a mesh is given with kind mesh; a %1 is made from its own primitive").arg(kind);
            return false;
        }
        for (const char *field : {"head", "tail", "roll"})
            if (op->contains(field) && kind != boneKind) {
                *why = QString("%1 is for a bone, and this is %2").arg(quoted(field), withArticle(kind));
                return false;
            }
        if ((op->contains("roll") || op->contains("head")) && !op->contains("tail")) {
            *why = "a bone goes from head to tail: give tail, or position, rotation and length instead of both";
            return false;
        }
    }
    for (const auto &[needing, field] : QVector<QPair<QString, QString>>{
             {"lathe", "profile"}, {"extrude", "outline"}, {"sweep", "path"}, {"curve", "points"}, {"text", "string"}, {"import", "file"},
             {"inset", "amount"}, {"extrudeFaces", "amount"}, {"boolean", "with"}, {"attribute", "name"}, {"sculpt", "strokes"}, {"simplify", "faces"},
             {"recipe", "recipe"}, {"skeleton", "bones"}, {"link", "to"}, {"collection", "name"}})
        if (name == needing && !op->contains(field)) {
            *why = QString("%1 needs %2: %3").arg(name, quoted(field), typeText(*fieldOf(*spec, field)));
            return false;
        }
    if (name == "sweep" && !op->contains("radius") && !op->contains("profile")) {
        *why = "sweep needs a section: \"radius\" for a round one, or \"profile\", its outline as [[x, y], ...]";
        return false;
    }
    if (name == "editText" && std::none_of(textFields().cbegin(), textFields().cend(), [&](const QString &field) { return op->contains(field); })) {
        *why = "editText changes nothing: give " + textFields().join(", ");
        return false;
    }
    if (name == "blend") {
        *why = blendProblem(*op);
        if (!why->isEmpty())
            return false;
    }
    if (name == "editCurve") {
        const bool onePoint = op->contains("point") || op->contains("insertAfter");
        bool changes = op->contains("insertAfter");
        for (auto it = op->begin(); it != op->end(); ++it) {
            const bool ofPoint = QStringList{"at", "corner", "smooth", "in", "out", "size", "tilt", "remove"}.contains(it.key());
            if (ofPoint && !onePoint) {
                *why = QString("%1 is for one point: name it with point, its number counting from 0").arg(quoted(it.key()));
                return false;
            }
            changes |= ofPoint || (it.key() != "op" && it.key() != "object" && it.key() != "objects" && it.key() != "point");
        }
        if (!changes) {
            *why = "editCurve changes nothing: give points, closed, radius, sides, steps or profile, or a point and what to change of it";
            return false;
        }
        if ((op->contains("point") && op->contains("insertAfter")) || (onePoint && op->contains("points"))) {
            *why = "editCurve takes one of points (all of them), point and insertAfter";
            return false;
        }
    }
    if (name == "set") {
        bool changes = false, channels = false;
        for (auto it = op->begin(); it != op->end(); ++it) {
            changes |= it.key() != "op" && it.key() != "object" && it.key() != "objects" && it.key() != "frame" && it.key() != "rest" && it.key() != "ease";
            channels |= channelFields().contains(it.key());
        }
        if (!changes) {
            *why = "set changes nothing: give a field to change, such as position, color or name";
            return false;
        }
        if ((op->contains("frame") || op->contains("rest")) && !channels) {
            *why = QString("%1 is for values keys can hold (%2); the other fields have no keys")
                       .arg(op->contains("frame") ? "frame" : "rest")
                       .arg("position, rotation, scale, color, metallic, roughness, emission, strength, fov, height, focus, blur, visible, active");
            return false;
        }
    }
    if (name == "set" && op->contains("ease") && !op->contains("frame")) {
        *why = "ease says how a key goes on to the next, and without a frame set has no key to give it to: give frame, or use key";
        return false;
    }
    if (name == "attribute") {
        const bool one = op->contains("value"), all = op->contains("values"), remove = op->contains("remove");
        if (one + all + remove != 1) {
            *why = "attribute needs one of value (the same for all it is set on), values (one for each) or remove";
            return false;
        }
        const int chosen = op->contains("faces") + op->contains("edges") + op->contains("points");
        if (chosen > 1) {
            *why = "give one of faces, edges or points";
            return false;
        }
        if (remove && op->size() != 4) {
            *why = "remove takes the object and the attribute's name, and nothing else";
            return false;
        }
        if (!remove && op->value("name").toString() == maskAttribute) {
            *why = QString("\"%1\" is where sculpting keeps what its mask holds still: give the attribute another name, or use sculpt with the mask brush").arg(maskAttribute);
            return false;
        }
        if (all && (op->contains("faces") || op->contains("points") || (op->contains("edges") && !op->value("edges").isArray()))) {
            *why = "values gives one for each of the whole mesh, or for each of edges as a list of [a, b]; for a part of it, use value";
            return false;
        }
    }
    if (name == "divide" && !op->contains("across") && !op->contains("up") && !op->contains("size")) {
        *why = "divide needs how many: across, up or both, or size, about how large each piece is";
        return false;
    }
    if (name == "divide" && op->contains("size") && (op->contains("across") || op->contains("up"))) {
        *why = "give across and up, or size, not both";
        return false;
    }
    if (name == "sharpen") {
        const int chosen = op->contains("edges") + op->contains("angle") + op->contains("faces");
        if (chosen > 1 || (chosen == 0 && !op->contains("clear"))) {
            *why = "sharpen needs one of edges, angle or faces to say which edges, or clear by itself to unmark all";
            return false;
        }
    }
    if (name == "paint") {
        const bool own = op->value("material").isNull();
        const bool looks = std::any_of(paintLooks().cbegin(), paintLooks().cend(), [&](const QString &field) { return op->contains(field); });
        if (!op->contains("material")) {
            *why = "paint needs \"material\": the name of one of the object's materials, made if there is none, or null for its own";
            return false;
        }
        if (op->contains("remove") && (own || op->size() != 4)) {
            *why = "remove takes the object and the material's name, and nothing else";
            return false;
        }
        if (own && (looks || op->contains("rename"))) {
            *why = "material null is the object's own, which set changes: here it only takes faces";
            return false;
        }
        if (own && !op->contains("faces")) {
            *why = "paint changes nothing: give the faces that go back to the object's own material";
            return false;
        }
    }
    if (name == "recipe" && !op->value("recipe").isObject()) {
        *why = "recipe needs the whole of it: {\"name\", \"inputs\", \"nodes\", \"result\"}; to wear one by name, use a modifier of type recipe";
        return false;
    }
    if (name == "pose" && !op->contains("bones") && !op->contains("from")) {
        *why = "pose needs bones, how to turn them, or from, a frame to take the pose of";
        return false;
    }
    if (name == "pose" && op->contains("flip") && !op->contains("from")) {
        *why = "flip turns round the pose taken from a frame: give from";
        return false;
    }
    if (name == "modifier") {
        if (!op->contains("type") && !op->contains("index")) {
            *why = "modifier needs \"type\" (mirror, array, subdivision, bevel, solidify, boolean or recipe) to add one, or \"index\" to change one";
            return false;
        }
        if (!op->contains("index") && (op->contains("remove") || op->contains("apply"))) {
            *why = QString("%1 needs the modifier's index").arg(op->contains("remove") ? "remove" : "apply");
            return false;
        }
        if (op->contains("remove") || op->contains("apply")) {
            for (const char *field : modifierFields)
                if (op->contains(field)) {
                    *why = QString("%1 can't go with %2: change the modifier in an operation of its own")
                               .arg(op->contains("remove") ? "remove" : "apply", field);
                    return false;
                }
        }
        QJsonObject fields = *op;
        fields.remove("op");
        if (!checkModifierFields(fields, "modifier", false, why))
            return false;
        if (op->contains("index") && !op->contains("type") && !op->contains("remove") && !op->contains("apply")) {
            bool any = false;
            for (const char *field : modifierFields)
                any |= op->contains(field);
            if (!any) {
                QStringList names;
                for (const char *field : modifierFields)
                    names << field;
                *why = "modifier with an index changes nothing: give " + names.join(", ") + ", remove or apply";
                return false;
            }
        }
    }
    if ((name == "number" && !op->contains("numbers") && !op->contains("reads")) || (name == "drive" && !op->contains("drives"))) {
        *why = name == "number" ? "number needs \"numbers\": {\"width\": 2.1, \"seat\": \"width / 3\"}"
                                : "drive needs \"drives\": {\"position.x\": \"width / 2\"}";
        return false;
    }
    if (name == "shape") {
        const bool only = op->contains("remove") || op->contains("rename");
        if (const QString named = op->value(op->contains("rename") ? "rename" : "name").toString(); !isShapeName(named)) {
            *why = op->contains("name") ? QString("a shape's name is at most %1 letters, and some that can be seen").arg(maxShapeName) : QString("shape needs name");
            return false;
        }
        for (const char *field : {"from", "weight", "bone"})
            if (only && op->contains(field)) {
                *why = QString("%1 can't go with %2: give that in an operation of its own").arg(op->contains("remove") ? "remove" : "rename", field);
                return false;
            }
        if (op->contains("remove") && op->contains("rename")) {
            *why = "a shape is either removed or renamed";
            return false;
        }
    }
    if (name == "reach" && op->size() == 2) {
        *why = "reach changes nothing: give target, bones, pole, stretch or turn";
        return false;
    }
    if (name == "aim" && op->size() == 2) {
        *why = "aim changes nothing: give target, offset, side, level, share or most";
        return false;
    }
    if (name == "follow" && op->size() == 2) {
        *why = "follow changes nothing: give path, along, behind, gap, offset, face or turn";
        return false;
    }
    if (name == "key") {
        if (!op->contains("channel")) {
            *why = "key needs a channel: " + channelNames().join(", ");
            return false;
        }
        Keyed named;
        keyedFromName(op->value("channel").toString(), &named);
        const Channel channel = named.channel;
        if (!op->contains("frame") && !op->contains("keys")) {
            *why = "key needs \"frame\" (with \"value\" and \"ease\" if you like), or \"keys\": [{\"frame\": 1, \"value\": ...}, ...]";
            return false;
        }
        if (op->contains("value") && !keyValue(channel, op->value("value"), nullptr, why))
            return false;
        if (op->contains("keys") && !checkKeys(channel, true, op->value("keys"), why))
            return false;
    }
    if (name == "retime" && !checkRetime(*op, why))
        return false;
    if (name == "scene") {
        if (op->size() == 1) {
            *why = "scene changes nothing: give width, height, background, transparent, exposure, view, whiteBalance, shutter, halo, "
                   "camera, first, last, fps or environment";
            return false;
        }
        if (op->contains("first") && op->contains("last") && op->value("last").toInt() < op->value("first").toInt()) {
            *why = QString("last (%1) is before first (%2)").arg(op->value("last").toInt()).arg(op->value("first").toInt());
            return false;
        }
    }
    return true;
}

} // namespace sceneops
