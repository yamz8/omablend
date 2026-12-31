#include "shapekeys.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "attributes.h"
#include "backend.h"
#include "meshes.h"
#include "modifiers.h"

namespace {
// How many steps the longest move is long, in bits.
constexpr int stepBits = 20;
constexpr int leastStep = -140, mostStep = 120;

// The step that the moves are whole multiples of, as a power of two.
int stepOf(const QVector<QVector3D> &moves) {
    float longest = 0;
    for (const QVector3D &move : moves)
        longest = std::max({longest, std::abs(move.x()), std::abs(move.y()), std::abs(move.z())});
    if (!(longest > 0))
        return 0;
    int exponent = 0;
    std::frexp(longest, &exponent);
    return std::clamp(exponent - stepBits, leastStep, mostStep);
}

const QString lentPrefix = QChar(1) + QStringLiteral("shape:");
} // namespace

bool isShapeName(const QString &name) {
    return !name.trimmed().isEmpty() && name.size() <= maxShapeName
        && std::none_of(name.cbegin(), name.cend(), [](QChar c) { return c.category() == QChar::Other_Control; });
}

static const QString framePrefix = QStringLiteral("cloth ");
QString frameShapeName(int frame) { return framePrefix + QString::number(frame); }
bool isFrameShape(const QString &name) {
    return name.size() > framePrefix.size() && name.startsWith(framePrefix)
        && std::all_of(name.cbegin() + framePrefix.size(), name.cend(), [](QChar c) { return c >= u'0' && c <= u'9'; });
}

ShapeKey shapeKeyOf(const QString &name, QVector<QVector3D> moves) {
    ShapeKey shape;
    shape.name = name;
    for (QVector3D &move : moves)
        for (int i = 0; i < 3; ++i)
            if (!std::isfinite(move[i]))
                move[i] = 0;
    const int step = stepOf(moves);
    // The longest may round up to a power of two, which would be of another step.
    constexpr double most = (1 << stepBits) - 1;
    qsizetype moved = 0;
    for (QVector3D &move : moves) {
        for (int i = 0; i < 3; ++i)
            move[i] = float(std::ldexp(std::clamp(std::round(std::ldexp(double(move[i]), -step)), -most, most), step)) + 0.0f;
        moved += !move.isNull();
    }
    if (moved == 0)
        return shape;
    if (moved * 4 > moves.size() * 3) {
        moves.squeeze(); // A hundred of these are kept, each as large as the mesh.
        shape.moves = moves;
        return shape;
    }
    shape.points.reserve(moved);
    shape.moves.reserve(moved);
    for (qsizetype i = 0; i < moves.size(); ++i)
        if (!moves.at(i).isNull())
            shape.points << int(i), shape.moves << moves.at(i);
    return shape;
}

QVector<QVector3D> movesOf(const ShapeKey &shape, qsizetype count) {
    if (shape.points.isEmpty() && shape.moves.size() == count)
        return shape.moves;
    QVector<QVector3D> moves(count);
    for (qsizetype i = 0; i < shape.points.size(); ++i)
        moves[shape.points[i]] = shape.moves[i];
    return moves;
}

qsizetype movedBy(const ShapeKey &shape) {
    return std::count_if(shape.moves.cbegin(), shape.moves.cend(), [](const QVector3D &move) { return !move.isNull(); });
}

const ShapeKey *shapeNamed(const PolyMesh &mesh, const QString &name) {
    for (const ShapeKey &shape : mesh.shapes)
        if (shape.name == name)
            return &shape;
    return nullptr;
}

void putShape(PolyMesh *mesh, const ShapeKey &shape) {
    if (const ShapeKey *old = shapeNamed(*mesh, shape.name))
        mesh->shapes[old - mesh->shapes.constData()] = shape;
    else
        mesh->shapes << shape;
}

bool shapesFit(const PolyMesh &mesh) {
    if (mesh.shapes.size() > maxShapeKeys)
        return false;
    QSet<QString> names;
    for (const ShapeKey &shape : mesh.shapes) {
        if (!isShapeName(shape.name) || names.contains(shape.name))
            return false;
        names << shape.name;
        if (shape.points.isEmpty() ? !shape.moves.isEmpty() && shape.moves.size() != mesh.vertices.size() : shape.points.size() != shape.moves.size())
            return false;
        for (qsizetype i = 0; i < shape.points.size(); ++i)
            if (shape.points[i] <= (i ? shape.points[i - 1] : -1) || shape.points[i] >= mesh.vertices.size())
                return false;
    }
    return true;
}

PolyMesh withoutShapes(const PolyMesh &mesh) {
    PolyMesh bare = mesh;
    bare.shapes.clear();
    return bare;
}

void transformShapes(PolyMesh *mesh, const QMatrix4x4 &matrix) {
    for (ShapeKey &shape : mesh->shapes) {
        QVector<QVector3D> moves = movesOf(shape, mesh->vertices.size());
        for (QVector3D &move : moves)
            if (!move.isNull())
                move = matrix.mapVector(move);
        shape = shapeKeyOf(shape.name, moves);
    }
}

PolyMesh withShapesLent(const PolyMesh &mesh) {
    PolyMesh lent = withoutShapes(mesh);
    for (const ShapeKey &shape : mesh.shapes) {
        Attribute moves{lentPrefix + shape.name, AttributeOn::Point, AttributeType::Vector3, {}};
        moves.values.fill(0, mesh.vertices.size() * 3);
        float *to = moves.values.data();
        for (qsizetype i = 0; i < shape.moves.size(); ++i)
            for (int axis = 0; axis < 3; ++axis)
                to[3 * (shape.points.isEmpty() ? i : shape.points[i]) + axis] = shape.moves[i][axis];
        lent.attributes << moves;
    }
    return lent;
}

void takeShapesBack(PolyMesh *mesh) {
    mesh->shapes.clear();
    for (const Attribute &lent : std::as_const(mesh->attributes)) {
        if (!lent.name.startsWith(lentPrefix))
            continue;
        QVector<QVector3D> moves(mesh->vertices.size());
        for (qsizetype i = 0; i < moves.size(); ++i)
            moves[i] = {lent.values[3 * i], lent.values[3 * i + 1], lent.values[3 * i + 2]};
        mesh->shapes << shapeKeyOf(lent.name.mid(lentPrefix.size()), moves);
    }
    mesh->attributes.removeIf([](const Attribute &one) { return one.name.startsWith(lentPrefix); });
}

QVector<float> shapeWeights(const SceneObject &object) {
    if (object.mesh.shapes.isEmpty() || object.rig.shapes.isEmpty())
        return {};
    QVector<float> weights;
    bool any = false;
    weights.reserve(object.mesh.shapes.size());
    for (const ShapeKey &shape : object.mesh.shapes) {
        const auto found = object.rig.shapes.constFind(shape.name);
        const double weight = found == object.rig.shapes.cend() ? 0 : found->value;
        weights << (std::isfinite(weight) ? float(std::clamp(weight, -maxShapeWeight, maxShapeWeight)) : 0.0f);
        any |= weights.last() != 0;
    }
    return any ? weights : QVector<float>();
}

PolyMesh shapedBy(const PolyMesh &mesh, const QVector<float> &weights) {
    PolyMesh made = withoutShapes(mesh);
    for (qsizetype s = 0; s < weights.size() && s < mesh.shapes.size(); ++s) {
        const float weight = weights[s];
        const ShapeKey &shape = mesh.shapes[s];
        if (weight == 0 || shape.moves.isEmpty())
            continue;
        QVector3D *points = made.vertices.data();
        const QVector3D *moves = shape.moves.constData();
        if (shape.points.isEmpty()) {
            for (qsizetype i = 0; i < shape.moves.size(); ++i)
                points[i] += weight * moves[i];
        } else {
            for (qsizetype i = 0; i < shape.moves.size(); ++i)
                points[shape.points[i]] += weight * moves[i];
        }
    }
    return made;
}

bool shapesThrough(const SceneObject &object, qsizetype count, PolyMesh *made, QVector<ShapeKey> *shapes, QString *why) {
    shapes->clear();
    const PolyMesh &mesh = object.mesh;
    const QVector<Modifier> modifiers = object.modifiers.mid(0, count);
    const auto through = [&](const PolyMesh &base) {
        Looks looks = Looks::of(object);
        return applyModifiers(base, modifiers, object.scale, nullptr, nullptr, object.pieces, nullptr, nullptr, &looks);
    };
    const bool changes = std::any_of(modifiers.cbegin(), modifiers.cend(), [](const Modifier &one) { return one.enabled && one.type != Modifier::Skin; });
    *made = withoutShapes(mesh);
    if (!changes) {
        *made = asLaid(object, *made);
        *shapes = mesh.shapes;
        return true;
    }
    *made = through(*made);
    for (qsizetype s = 0; s < mesh.shapes.size(); ++s) {
        QVector<float> only(mesh.shapes.size(), 0);
        only[s] = 1;
        const PolyMesh shown = through(shapedBy(mesh, only));
        if (shown.vertices.size() != made->vertices.size() || shown.faces != made->faces) {
            *why = QString("with its shape \"%1\" its modifiers make other points and faces than without it").arg(mesh.shapes[s].name);
            shapes->clear();
            return false;
        }
        QVector<QVector3D> moves(made->vertices.size());
        for (qsizetype i = 0; i < moves.size(); ++i)
            moves[i] = shown.vertices[i] - made->vertices[i];
        *shapes << shapeKeyOf(mesh.shapes[s].name, moves);
    }
    *made = asLaid(object, *made);
    return true;
}

bool dropLostShapes(SceneObject *object) {
    if (object->rig.shapes.isEmpty() && std::none_of(object->tracks.cbegin(), object->tracks.cend(), [](const Track &track) { return track.channel == Channel::Shape; }))
        return false;
    const auto lost = [mesh = object->mesh](const QString &name) { return !shapeNamed(mesh, name); };
    qsizetype gone = object->rig.shapes.removeIf([&](const auto &entry) { return lost(entry.key()); });
    gone += object->tracks.removeIf([&](const Track &track) { return track.channel == Channel::Shape && lost(track.number); });
    return gone > 0;
}

namespace {
// Numbers in runs of 32: a byte that says how many bits each takes, and then
// those bits, lowest first. Small differences take few, and a run that is all
// zeros takes none.
constexpr qsizetype runLength = 32;

class Packer {
public:
    void add(qint64 value) {
        // Its sign goes last, so that a small number below zero is small too.
        m_run.push_back(quint32((quint64(value) << 1) ^ quint64(value >> 63)));
        if (qsizetype(m_run.size()) == runLength)
            finish();
    }
    void finish() {
        if (m_run.empty())
            return;
        quint32 all = 0;
        for (quint32 value : m_run)
            all |= value;
        int bits = 0;
        while (bits < 32 && all >> bits)
            ++bits;
        m_bytes.append(char(bits));
        quint64 held = 0;
        int full = 0;
        for (quint32 value : m_run) {
            held |= quint64(value) << full;
            for (full += bits; full >= 8; full -= 8, held >>= 8)
                m_bytes.append(char(held & 0xff));
        }
        if (full > 0)
            m_bytes.append(char(held & 0xff));
        m_run.clear();
    }
    QByteArray text() const { return m_bytes.toBase64(); }

private:
    std::vector<quint32> m_run;
    QByteArray m_bytes;
};

// Gives back count numbers and no more, or false where the text hasn't just
// those in it.
bool unpack(const QByteArray &text, qsizetype count, std::vector<qint64> *values) {
    const auto read = QByteArray::fromBase64Encoding(text, QByteArray::AbortOnBase64DecodingErrors);
    if (!read)
        return false;
    const QByteArray &bytes = *read;
    // Each run takes a byte at the least, so what is made is held to the text's length.
    if ((count + runLength - 1) / runLength > bytes.size())
        return false;
    values->clear();
    values->reserve(size_t(count));
    qsizetype at = 0;
    while (qsizetype(values->size()) < count) {
        if (at >= bytes.size())
            return false;
        const int bits = uchar(bytes[at++]);
        const qsizetype run = std::min(runLength, count - qsizetype(values->size()));
        if (bits > 32 || at + (run * bits + 7) / 8 > bytes.size())
            return false;
        quint64 held = 0;
        int full = 0;
        for (qsizetype i = 0; i < run; ++i) {
            for (; full < bits; full += 8)
                held |= quint64(uchar(bytes[at++])) << full;
            const quint64 value = held & ((quint64(1) << bits) - 1);
            held >>= bits;
            full -= bits;
            values->push_back(qint64(value >> 1) ^ -qint64(value & 1));
        }
    }
    return at == bytes.size();
}
} // namespace

PackedShape packed(const ShapeKey &shape) {
    PackedShape made;
    made.moved = shape.moves.size();
    made.step = stepOf(shape.moves);
    Packer points, moves;
    int last = -1;
    for (int point : shape.points)
        points.add(point - std::exchange(last, point) - 1);
    points.finish();
    // One axis after the other, as each is like itself.
    for (int axis = 0; axis < 3; ++axis) {
        qint64 before = 0;
        for (const QVector3D &move : shape.moves) {
            const qint64 now = std::llround(std::ldexp(double(move[axis]), -made.step));
            moves.add(now - std::exchange(before, now));
        }
    }
    moves.finish();
    made.points = points.text();
    made.moves = moves.text();
    return made;
}

bool unpacked(const PackedShape &packed, qsizetype count, ShapeKey *shape) {
    if (packed.moved < 0 || packed.moved > count || packed.step < leastStep || packed.step > mostStep)
        return false;
    if (packed.points.isEmpty() && packed.moved != 0 && packed.moved != count)
        return false;
    std::vector<qint64> numbers;
    shape->points.clear();
    shape->moves.clear();
    if (!packed.points.isEmpty()) {
        if (!unpack(packed.points, packed.moved, &numbers))
            return false;
        qint64 at = -1;
        shape->points.reserve(packed.moved);
        for (qint64 skipped : numbers) {
            at += skipped + 1;
            if (skipped < 0 || at >= count)
                return false;
            shape->points << int(at);
        }
    }
    if (!unpack(packed.moves, 3 * packed.moved, &numbers))
        return false;
    shape->moves.resize(packed.moved);
    size_t next = 0;
    for (int axis = 0; axis < 3; ++axis) {
        qint64 now = 0;
        for (QVector3D &move : shape->moves) {
            now += numbers[next++];
            if (std::abs(now) > (qint64(1) << stepBits))
                return false;
            move[axis] = float(std::ldexp(double(now), packed.step));
        }
    }
    return true;
}
