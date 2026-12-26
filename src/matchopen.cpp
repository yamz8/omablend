#include "matchfit.h"

#include <QHash>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <functional>
#include <optional>

#include "sceneopsparts.h"

// Batches of operations with open numbers in them (see matchfit.h).

namespace Match {
namespace {
constexpr int mostNumbers = 200;

// A place in an operation in words: "position", "profile[2]".
struct Path {
    QString text;
    QStringList keys; // The fields it goes through; an index is a number.
    Path in(const QString &key) const { return {text.isEmpty() ? key : text + '.' + key, keys + QStringList{key}}; }
    Path at(int index) const { return {text + '[' + QString::number(index) + ']', keys + QStringList{QString::number(index)}}; }
};

// What the scene has where an operation would set a number, if it has one.
QVector<double> standing(const SceneObject *object, const QString &op, const QJsonObject &whole, const QStringList &keys) {
    const auto three = [](const QVector3D &v) { return QVector<double>{v.x(), v.y(), v.z()}; };
    if (keys.isEmpty())
        return {};
    const QString field = keys[0];
    if (field == "move" || field == "rotate")
        return {0, 0, 0};
    if (field == "scaleBy")
        return {1, 1, 1};
    if (!object)
        return {};
    if (op == "set") {
        if (field == "position")
            return three(object->position);
        if (field == "rotation")
            return three(object->rotation);
        if (field == "scale")
            return three(object->scale);
        if (field == "fov")
            return {double(object->fieldOfView)};
        if (field == "strength")
            return {double(object->strength)};
        if (field == "angle")
            return {double(object->spotAngle)};
        if (field == "focus")
            return {double(object->focus)};
        if (field == "length")
            return {double(object->length)};
        if (field == "width")
            return {double(object->panel.width)};
        if (field == "height")
            return {double(object->isCamera() ? object->parallelHeight : object->panel.height)};
    }
    // What a part of a blend is, where the operation changes one there is.
    if (op == "blend" && object->mesh.blend) {
        const Blend &blend = *object->mesh.blend;
        const int part = whole.contains("part") ? blend.part(whole.value("part").toString().trimmed()) : -1;
        if (whole.contains("part") && part < 0)
            return {};
        QJsonValue value = whole.contains("part") ? blendPartToJson(blend.parts[part]).value(field) : blendToJson(blend).value(field);
        if (value.isUndefined() && part >= 0) {
            if (field == "at" || field == "rotation")
                value = QJsonArray{0, 0, 0};
            else if (field == "soft")
                value = blend.soft;
        }
        // One for all of three, or for both ends of a limb.
        if (value.isDouble() && (field == "ball" || field == "box" || (field == "radius" && keys.size() == 2)))
            return QVector<double>(keys.size() == 1 ? 3 : 1, value.toDouble());
        for (qsizetype k = 1; k < keys.size(); ++k)
            value = value.isArray() ? value.toArray().at(keys[k].toInt()) : value[keys[k]];
        if (value.isDouble())
            return {value.toDouble()};
        QVector<double> list;
        for (const QJsonValue &one : value.toArray())
            if (one.isDouble())
                list << one.toDouble();
        return list.size() == 3 ? list : QVector<double>();
    }
    if (op == "number" && field == "numbers" && keys.size() == 2)
        if (const auto it = object->rig.numbers.constFind(keys[1]); it != object->rig.numbers.cend())
            return {it->value};
    if (op == "modifier" && whole.contains("index")) {
        qsizetype index = whole.value("index").toInt();
        index += index < 0 ? object->modifiers.size() : 0;
        if (index < 0 || index >= object->modifiers.size())
            return {};
        const Modifier &modifier = object->modifiers[index];
        if (field == "width")
            return {double(modifier.width)};
        if (field == "thickness")
            return {double(modifier.thickness)};
        if (field == "angle")
            return {double(modifier.angle)};
        if (field == "side")
            return {double(modifier.side)};
        if (field == "offset")
            return three(modifier.offset);
        if (field == "inputs" && keys.size() == 2)
            if (const auto it = modifier.numbers.constFind(keys[1]); it != modifier.numbers.cend())
                return {*it};
    }
    return {};
}

QJsonValue filled(const QJsonValue &value, const QVector<double> &numbers) {
    if (value.isArray()) {
        QJsonArray list;
        for (const QJsonValue &one : value.toArray())
            list << filled(one, numbers);
        return list;
    }
    if (!value.isObject())
        return value;
    const QJsonObject object = value.toObject();
    if (object.contains("open"))
        return numbers.value(object.value("open").toInt()) * object.value("times").toDouble() + object.value("plus").toDouble();
    QJsonObject whole;
    for (auto it = object.begin(); it != object.end(); ++it)
        whole.insert(it.key(), filled(it.value(), numbers));
    return whole;
}

const char *shape = "an open number is {\"fit\": [least, most]}, or {\"fit\": 0.5} for so much to either side of what it is, with \"from\" to say where to start; "
                    "{\"as\": \"name\"} is the same number as the one with that \"name\"";

class Reader {
public:
    QVector<OpenNumber> numbers;
    QString error;

    // The value with each open number in it turned into its place in the list.
    QJsonValue read(const QJsonValue &value, const Path &path) {
        if (!error.isEmpty())
            return value;
        if (value.isArray()) {
            QJsonArray list;
            const QJsonArray from = value.toArray();
            for (int i = 0; i < int(from.size()); ++i)
                list << read(from[i], path.at(i));
            return list;
        }
        if (!value.isObject())
            return value;
        const QJsonObject object = value.toObject();
        if (object.contains("fit") || object.contains("as"))
            return open(object, path);
        QJsonObject whole;
        for (auto it = object.begin(); it != object.end(); ++it)
            whole.insert(it.key(), read(it.value(), path.in(it.key())));
        return whole;
    }

    // The operation that is read, and what of the scene it is about.
    struct About {
        int at = 0;
        const SceneObject *object = nullptr;
        QString who;
        QJsonObject op;
    };
    About about;
    // What an operation is about in the scene as far as it is made.
    std::function<bool(int, About *)> aboutOf;

    // Takes note of the numbers an operation gives a name, for those before it
    // that are to be the same.
    void look(const QJsonValue &value, const Path &path, int at) {
        const QJsonArray list = value.toArray();
        for (int i = 0; i < int(list.size()); ++i)
            look(list[i], path.at(i), at);
        const QJsonObject object = value.toObject();
        if (object.contains("fit") && object.contains("name")) {
            if (const QString name = object.value("name").toString(); !m_ahead.contains(name))
                m_ahead.insert(name, {at, path, object});
            return;
        }
        for (auto it = object.begin(); it != object.end(); ++it)
            look(it.value(), path.in(it.key()), at);
    }

private:
    struct Ahead {
        int at;
        Path path;
        QJsonObject given;
    };
    QHash<QString, Ahead> m_ahead;
    QSet<QString> m_early; // Those that were read before their turn.

    int placeOf(const QString &name) const {
        for (int i = 0; i < int(numbers.size()); ++i)
            if (numbers[i].name == name)
                return i;
        return -1;
    }
    // Reads the number of that name now, though its operation comes later.
    void readAhead(const QString &name) {
        // Of three with one name each has its axis after it.
        auto it = m_ahead.constFind(name);
        if (it == m_ahead.cend() && name.size() > 2 && name[name.size() - 2] == '.')
            it = m_ahead.constFind(name.chopped(2));
        if (it == m_ahead.cend() || it->at < about.at)
            return;
        const Ahead one = *it;
        const About now = about;
        const qsizetype had = numbers.size();
        if (aboutOf(one.at, &about))
            open(one.given, one.path);
        about = now;
        for (qsizetype i = had; i < numbers.size(); ++i)
            m_early.insert(numbers[i].name);
    }

    QJsonValue wrong(const Path &path, const QString &why) {
        error = QString("%1 %2; %3").arg(path.text, why, shape);
        return {};
    }

    QJsonValue open(const QJsonObject &given, const Path &path) {
        for (auto it = given.begin(); it != given.end(); ++it)
            if (!QStringList{"fit", "from", "name", "as", "times", "plus"}.contains(it.key()))
                return wrong(path, QString("has an unknown field \"%1\"").arg(it.key()));
        const double times = given.value("times").toDouble(1), plus = given.value("plus").toDouble(0);
        if (given.contains("as")) {
            if (given.contains("fit"))
                return wrong(path, "has both \"fit\" and \"as\"");
            const QString name = given.value("as").toString();
            if (placeOf(name) < 0)
                readAhead(name);
            if (!error.isEmpty())
                return {};
            if (const int place = placeOf(name); place >= 0)
                return QJsonObject{{"open", place}, {"times", times}, {"plus", plus}};
            return wrong(path, QString("is as \"%1\", and no open number has that name").arg(name));
        }
        // What the field may be at all.
        const QString opName = about.op.value("op").toString();
        const sceneops::OpSpec *spec = sceneops::specFor(opName);
        const sceneops::Field *field = spec && !path.keys.isEmpty() ? sceneops::fieldOf(*spec, path.keys[0]) : nullptr;
        using sceneops::Type;
        if (field && (field->type == Type::Whole || field->type == Type::Index || field->type == Type::Bool || field->type == Type::True))
            return wrong(path, "goes in whole steps, which can't be fitted: try a few");
        const QVector<double> now = standing(about.object, opName, about.op, path.keys);
        const bool triple = field && path.keys.size() == 1 && (field->type == Type::Vec3 || (field->type == Type::Scale && (given.value("fit").toArray().size() != 2 || given.value("fit").toArray()[0].isArray())));
        const auto add = [&](const QString &name, QJsonValue fit, std::optional<double> from) -> QJsonValue {
            if (m_early.remove(name))
                return QJsonObject{{"open", placeOf(name)}, {"times", times}, {"plus", plus}};
            OpenNumber number;
            number.name = name, number.op = about.at;
            if (fit.isDouble()) {
                if (!from)
                    return wrong(path, "has no value yet to stay near: give \"from\", or \"fit\": [least, most]");
                const double room = std::abs(fit.toDouble());
                number.least = *from - room, number.most = *from + room;
            } else if (const QJsonArray ends = fit.toArray(); ends.size() == 2 && ends[0].isDouble() && ends[1].isDouble()) {
                number.least = ends[0].toDouble(), number.most = ends[1].toDouble();
                if (number.least > number.most)
                    return wrong(path, QString("goes from %1 down to %2: put the least first").arg(number.least).arg(number.most));
            } else {
                return wrong(path, "isn't open as it is written");
            }
            // A bound the operation would refuse is brought in to what it takes.
            if (field && path.keys.size() == 1 && field->type == Type::Number && field->max > field->min)
                number.least = std::max(number.least, field->min), number.most = std::min(number.most, field->max);
            if (!(number.most > number.least) || !std::isfinite(number.most - number.least)) {
                if (number.most == number.least)
                    return number.least * times + plus;
                return wrong(path, "has no room to change in");
            }
            number.start = std::clamp(from.value_or((number.least + number.most) / 2), number.least, number.most);
            if (placeOf(number.name) >= 0)
                return wrong(path, QString("has the name of another open number, \"%1\"").arg(number.name));
            if (numbers.size() >= mostNumbers)
                return wrong(path, QString("is more than the %1 open numbers there can be").arg(mostNumbers));
            numbers << number;
            return QJsonObject{{"open", int(numbers.size()) - 1}, {"times", times}, {"plus", plus}};
        };
        const QString own = given.contains("name") ? given.value("name").toString() : about.who + '.' + path.text;
        const QJsonValue from = given.value("from");
        if (!triple) {
            std::optional<double> start;
            if (from.isDouble())
                start = from.toDouble();
            else if (!from.isUndefined())
                return wrong(path, "has a \"from\" that isn't a number");
            else if (now.size() == 1)
                start = now[0];
            // One of three, as position[1] is.
            else if (now.size() == 3 && path.keys.size() == 2)
                start = now.value(path.keys[1].toInt());
            else if (field && field->type == Type::Scale && now.size() == 3)
                start = now[0];
            return add(own, given.value("fit"), start);
        }
        const QJsonArray starts = from.toArray();
        QJsonArray rooms = given.value("fit").toArray();
        // The least of all three and the most of all three, as a box is told.
        if (const QJsonArray low = rooms.at(0).toArray(), high = rooms.at(1).toArray(); rooms.size() == 2 && low.size() == 3 && high.size() == 3)
            rooms = {QJsonArray{low[0], high[0]}, QJsonArray{low[1], high[1]}, QJsonArray{low[2], high[2]}};
        if (!from.isUndefined() && starts.size() != 3)
            return wrong(path, "is three numbers, so \"from\" is three too");
        if (given.value("fit").isArray() && rooms.size() != 3)
            return wrong(path, "is three numbers: \"fit\" is one for them all, or three, each how much to either side, or [[least of each], [most of each]]; or write [{\"fit\": ...}, 0, {\"fit\": ...}]");
        QJsonArray list;
        for (int axis = 0; axis < 3 && error.isEmpty(); ++axis) {
            std::optional<double> start;
            if (!starts.isEmpty())
                start = starts[axis].toDouble();
            else if (now.size() == 3)
                start = now[axis];
            list << add(own + '.' + "xyz"[axis], rooms.isEmpty() ? given.value("fit") : rooms[axis], start);
        }
        return list;
    }
};
// Reads a pin. An empty error when it is one.
QString readPin(QJsonObject op, const Backend &scene, Pin *pin) {
    for (auto it = op.begin(); it != op.end(); ++it)
        if (!QStringList{"op", "object", "part", "point", "at", "view"}.contains(it.key()))
            return QString("a pin has no field \"%1\"; it has \"object\", \"part\", \"point\", \"at\" and \"view\"").arg(it.key());
    const auto numbers = [](const QJsonValue &value, qsizetype count) {
        const QJsonArray list = value.toArray();
        return list.size() == count && std::all_of(list.begin(), list.end(), [](const QJsonValue &one) { return one.isDouble(); });
    };
    pin->part = op.value("part").toString().trimmed();
    if (!pin->part.isEmpty() && op.value("point").isUndefined())
        op.insert("point", QJsonArray{0, 0, 0});
    if (!numbers(op.value("point"), 3))
        return "\"point\" is three numbers: a place in the object's own box, -1 to 1 along each of its axes ([1, 1, 1] is a corner, [0, 1, 0] the middle of its top), "
               "or without an \"object\" a point of the scene";
    if (!numbers(op.value("at"), 2))
        return "\"at\" is where that is in the picture, [x, y] in pixels from its top left";
    pin->object = op.value("object");
    const QJsonArray point = op.value("point").toArray(), at = op.value("at").toArray();
    pin->point = QVector3D(float(point[0].toDouble()), float(point[1].toDouble()), float(point[2].toDouble()));
    pin->x = at[0].toDouble(), pin->y = at[1].toDouble(), pin->view = op.value("view").toString();
    QString who = "the scene";
    if (!pin->object.isUndefined()) {
        QString why;
        const int row = resolveObject(scene.storedObjects(), pin->object, &why);
        if (row < 0)
            return why.chopped(why.endsWith('.') ? 1 : 0);
        const SceneObject &object = scene.storedObjects()[row];
        if (!object.hasMesh())
            return QString("%1 has no box to pin; leave out \"object\" to pin a point of the scene").arg(object.name);
        who = object.name;
        if (op.contains("part")) {
            const Blend *blend = object.mesh.blend.get();
            if (!blend)
                return QString("%1 isn't a blend, so it has no \"part\" to pin").arg(who);
            if (blend->part(pin->part) < 0) {
                QStringList names;
                for (const BlendPart &part : blend->parts)
                    names << part.name;
                return QString("%1 has no part \"%2\": it has %3").arg(who, pin->part, names.join(", "));
            }
        }
    } else if (op.contains("part")) {
        return "a \"part\" is one of an \"object\": name that too";
    }
    pin->who = who;
    pin->text = QString("%1 [%2, %3, %4]").arg(pin->part.isEmpty() ? who : who + "'s " + pin->part).arg(pin->point.x()).arg(pin->point.y()).arg(pin->point.z());
    return {};
}
} // namespace

bool OpenOps::read(const QJsonArray &ops, const Backend &scene, QString *error, int *failedAt) {
    *failedAt = -1;
    m_ops = {};
    m_numbers.clear();
    m_pins.clear();
    // Each operation is done as far as is known, so that the next can be about
    // what it makes, and one that can't be done is said before any fitting.
    Backend scratch;
    scratch.keepNoHistory();
    scratch.startFrom(scene);
    Reader reader;
    QString lost; // Why an operation isn't about anything there is.
    reader.aboutOf = [&](int i, Reader::About *about) {
        const QJsonObject op = ops[i].toObject();
        *about = {i, nullptr, op.value("name").toString(), op};
        if (const QJsonValue reference = op.value("object"); !reference.isUndefined()) {
            const int row = resolveObject(scratch.storedObjects(), reference, &lost);
            if (row >= 0)
                about->object = &scratch.storedObjects()[row], about->who = about->object->name;
            else if (reference.isString() || reference.isDouble())
                return false;
        }
        if (about->who.isEmpty())
            about->who = QString("%1 %2").arg(op.value("op").toString()).arg(i);
        // Two parts of a blend have the same fields.
        if (about->object && op.value("op").toString() == "blend" && op.contains("part"))
            about->who += '.' + op.value("part").toString().trimmed();
        return true;
    };
    for (int i = 0; i < int(ops.size()); ++i)
        reader.look(ops[i], {}, i);
    for (int i = 0; i < int(ops.size()); ++i) {
        *failedAt = i;
        if (!ops[i].isObject()) {
            *error = QString("Operation %1 isn't an object like {\"op\": \"set\", \"object\": \"Mug\", \"position\": {\"fit\": 0.2}}.").arg(i);
            return false;
        }
        const QJsonObject op = ops[i].toObject();
        if (op.value("op").toString() == "pin") {
            Pin pin;
            pin.op = i;
            if (const QString why = readPin(op, scratch, &pin); !why.isEmpty()) {
                *error = QString("Operation %1 (pin): %2.").arg(i).arg(why);
                return false;
            }
            m_pins << pin;
            continue;
        }
        if (!reader.aboutOf(i, &reader.about)) {
            *error = QString("Operation %1 (%2): %3").arg(i).arg(op.value("op").toString(), lost);
            return false;
        }
        const QJsonValue read = reader.read(op, {});
        if (!reader.error.isEmpty()) {
            *error = QString("Operation %1 (%2): %3.").arg(i).arg(op.value("op").toString(), reader.error);
            return false;
        }
        m_ops << read;
        m_numbers = reader.numbers;
        QVector<double> starts;
        for (const OpenNumber &number : std::as_const(m_numbers))
            starts << number.start;
        QJsonArray results;
        QString why;
        int failed = -1;
        if (!applyOps(scratch, {filled(read, starts)}, &results, &why, &failed)) {
            // It names the operation by its place in its own batch of one.
            if (why.startsWith("Operation 0"))
                why.replace(0, 11, QString("Operation %1").arg(i));
            *error = why;
            return false;
        }
    }
    *failedAt = -1;
    if (m_numbers.isEmpty()) {
        *error = QString("There is no open number in the operations, so nothing to fit: %1.").arg(shape);
        return false;
    }
    return true;
}

QJsonArray OpenOps::with(const QVector<double> &values) const { return filled(m_ops, values).toArray(); }

} // namespace Match
