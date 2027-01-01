// USD export. Each file is read back by a small reader of its own here, which
// checks what a file must hold together: every index within its points, a
// value for each thing a primvar is on, every name it refers to there. Then,
// where they are installed, OpenUSD's usdchecker looks at the same files, and
// Blender opens one and is asked what it got.

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMatrix4x4>
#include <QProcess>
#include <QQuaternion>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>
#include <memory>

#include "attributes.h"
#include "backend.h"
#include "cuts.h"
#include "depthoffield.h"
#include "hair.h"
#include "lightlevel.h"
#include "meshedit.h"
#include "sceneimage.h"
#include "pathtrace.h"
#include "picking.h"
#include "sceneindex.h"
#include "sceneops.h"
#include "shapekeys.h"
#include "shownscene.h"
#include "texcoords.h"
#include "textureexport.h"
#include "usdexport.h"
#include "usdimport.h"
#include "usdlayer.h"
#include "usdcwrite.h"
#include "usdsink.h"

namespace {
// ---- The reader: only what the writer writes, a line at a time.

struct Field {
    QString type, value;
    QStringList metadata;
};
struct Prim {
    QString specifier, type, name, path;
    QStringList metadata;
    QHash<QString, Field> fields;
    std::vector<std::unique_ptr<Prim>> children;
    Prim *parent = nullptr;

    const Prim *child(const QString &name) const {
        for (const auto &one : children)
            if (one->name == name)
                return one.get();
        return nullptr;
    }
};
struct Stage {
    QStringList problems;
    QStringList metadata;
    Prim root;
    QVector<const Prim *> prims;

    const Prim *at(const QString &path) const {
        for (const Prim *prim : prims)
            if (prim->path == path)
                return prim;
        return nullptr;
    }
    QVector<const Prim *> all(const QString &type) const {
        QVector<const Prim *> found;
        for (const Prim *prim : prims)
            if (prim->type == type)
                found << prim;
        return found;
    }
};

std::unique_ptr<Stage> readUsda(const QByteArray &bytes) {
    auto stage = std::make_unique<Stage>();
    const auto wrong = [&](const QString &what) { stage->problems << what; };
    QStringList lines = QString::fromUtf8(bytes).split('\n');
    if (lines.value(0) != "#usda 1.0" || lines.value(1) != "(")
        wrong("doesn't begin as a .usda");
    if (!bytes.endsWith("}\n"))
        wrong("doesn't end");
    qsizetype at = 1;
    const auto block = [&] {
        QStringList said;
        for (++at; at < lines.size() && lines[at].trimmed() != ")"; ++at)
            said << lines[at].trimmed();
        return said;
    };
    stage->metadata = block();
    static const QRegularExpression primLine("^(def|class) (\\w+) \"([A-Za-z_][A-Za-z0-9_]*)\"( \\()?$");
    static const QRegularExpression fieldLine("^((?:custom |uniform )*)([\\w\\[\\]]+) ([\\w:.]+)(?: = (.*?))?( \\()?$");
    Prim *in = &stage->root;
    for (++at; at < lines.size(); ++at) {
        const QString line = lines[at].trimmed();
        if (line.isEmpty())
            continue;
        if (line == "}") {
            if (in == &stage->root)
                wrong("closes what isn't open");
            else
                in = in->parent;
        } else if (const auto prim = primLine.match(line); prim.hasMatch()) {
            auto made = std::make_unique<Prim>();
            made->specifier = prim.captured(1), made->type = prim.captured(2), made->name = prim.captured(3);
            made->path = in->path + '/' + made->name;
            made->parent = in;
            if (in->child(made->name))
                wrong("two are called " + made->path);
            if (!prim.captured(4).isEmpty())
                made->metadata = block(), ++at;
            else
                ++at;
            if (lines.value(at).trimmed() != "{")
                wrong("no { for " + made->path);
            Prim *next = made.get();
            stage->prims << next;
            in->children.push_back(std::move(made));
            in = next;
        } else if (const auto field = fieldLine.match(line); field.hasMatch()) {
            Field made{field.captured(2), field.captured(4), {}};
            if (!field.captured(5).isEmpty())
                made.metadata = block();
            if (in->fields.contains(field.captured(3)))
                wrong(in->path + " says " + field.captured(3) + " twice");
            in->fields.insert(field.captured(3), made);
        } else {
            wrong("can't be read: " + line.left(100));
        }
    }
    if (in != &stage->root)
        wrong("something is left open");
    return stage;
}

// Every number in a value, however it is bracketed.
QVector<double> numbers(const QString &value) {
    static const QRegularExpression between("[\\[\\](), ]+");
    QVector<double> read;
    for (const QString &part : value.split(between, Qt::SkipEmptyParts)) {
        bool ok = false;
        read << part.toDouble(&ok);
        if (!ok)
            read << qQNaN();
    }
    return read;
}
QString target(const QString &path) { return path.mid(path.indexOf('<') + 1).chopped(1); }
QString text(const QString &quoted) {
    // The escapes are JSON's but for \x.
    QString json = quoted;
    json.replace("\\x", "\\u00");
    return QJsonDocument::fromJson(('[' + json + ']').toUtf8())[0].toString();
}
int width(const QString &type) {
    const QString one = type.chopped(2);
    return one == "float2" || one == "texCoord2f" ? 2 : one == "float3" || one == "color3f" || one == "normal3f" || one == "point3f" ? 3 : one == "color4f" ? 4 : 1;
}

// The lists a field has at its times, or none.
QMap<int, QVector<double>> listsOf(const Prim &prim, const QString &name) {
    const QString samples = prim.fields.value(name + ".timeSamples").value;
    QMap<int, QVector<double>> lists;
    for (qsizetype at = 1; (at = samples.indexOf('[', at)) > 0;) {
        const qsizetype end = samples.indexOf(']', at), said = samples.lastIndexOf(' ', at - 2);
        lists.insert(samples.mid(said, at - 2 - said).toInt(), numbers(samples.mid(at, end + 1 - at)));
        at = end;
    }
    return lists;
}
// The list at a frame, between those beside it, or as it is at rest.
QVector<double> listAt(const QMap<int, QVector<double>> &lists, const QVector<double> &rest, int frame) {
    if (lists.isEmpty())
        return rest;
    const auto next = lists.lowerBound(frame);
    if (next == lists.cend())
        return lists.last();
    if (next.key() == frame || next == lists.cbegin())
        return *next;
    const auto last = std::prev(next);
    QVector<double> value = *last;
    for (qsizetype i = 0; i < value.size(); ++i)
        value[i] += (next->value(i) - value[i]) * (frame - last.key()) / (next.key() - last.key());
    return value;
}

// A mesh with what it refers to under what it says itself.
QHash<QString, Field> meshFields(const Stage &stage, const Prim &prim) {
    QHash<QString, Field> fields;
    for (const QString &said : prim.metadata)
        if (said.startsWith("prepend references = "))
            if (const Prim *shared = stage.at(target(said)))
                fields = shared->fields;
    for (auto field = prim.fields.cbegin(); field != prim.fields.cend(); ++field)
        fields.insert(field.key(), field.value());
    return fields;
}

// What usdchecker lets pass, and what it doesn't.
QStringList problemsOf(const Stage &stage) {
    QStringList problems = stage.problems;
    if (!stage.metadata.contains("defaultPrim = \"Scene\"") || !stage.metadata.contains("upAxis = \"Y\"")
        || !stage.metadata.contains("metersPerUnit = 1"))
        problems << "no default prim, up axis or unit";
    for (const Prim *prim : stage.prims) {
        const auto wrong = [&](const QString &what) { problems << prim->path + ": " + what; };
        for (const QString &said : prim->metadata)
            if (said.startsWith("prepend references = ") && (!stage.at(target(said)) || stage.at(target(said))->type != prim->type))
                wrong("refers to nothing");
        for (auto field = prim->fields.cbegin(); field != prim->fields.cend(); ++field) {
            if (!field.key().endsWith(".connect"))
                continue;
            const QString output = target(field->value);
            const Prim *from = stage.at(output.section('.', 0, 0));
            const Field given = from ? from->fields.value(output.section('.', 1)) : Field();
            if (given.type.isEmpty())
                wrong(field.key() + " leads nowhere");
            else if (width(given.type + "[]") != width(field->type + "[]"))
                wrong(field.key() + " gets what doesn't fit it");
        }
        if (prim->type == "Material" && !stage.at(target(prim->fields.value("outputs:surface.connect").value).section('.', 0, 0)))
            wrong("no surface");
        for (auto field = prim->fields.cbegin(); field != prim->fields.cend(); ++field) {
            if (!field.key().endsWith(".timeSamples"))
                continue;
            if (!prim->fields.contains(field.key().chopped(12)))
                wrong(field.key() + " has nothing at rest");
            double last = -1;
            static const QRegularExpression time("[{,] (-?\\d+): ");
            for (auto found = time.globalMatch(field->value); found.hasNext();) {
                const double next = found.next().captured(1).toDouble();
                if (next <= last)
                    wrong(field.key() + " goes back in time");
                last = next;
            }
            if (last < 0)
                wrong(field.key() + " has no times");
        }
        if (prim->type != "Mesh")
            continue;
        const QHash<QString, Field> fields = meshFields(stage, *prim);
        if (prim->path.startsWith("/Scene/")) {
            const Prim *material = stage.at(target(fields.value("material:binding").value));
            if (!material || material->type != "Material" || !material->path.startsWith("/Scene/"))
                wrong("no material");
            else if (material->child("Coordinates") && !fields.contains("primvars:st"))
                wrong("images with nothing to lie by");
        }
        const QVector<double> counts = numbers(fields.value("faceVertexCounts").value), corners = numbers(fields.value("faceVertexIndices").value),
                              points = numbers(fields.value("points").value), extent = numbers(fields.value("extent").value);
        qsizetype all = 0;
        for (double count : counts) {
            all += qsizetype(count);
            if (!(count >= 3))
                wrong("a face of fewer than three");
        }
        if (all != corners.size() || counts.isEmpty())
            wrong("the faces' corners aren't as many as they say");
        for (double corner : corners)
            if (!(corner >= 0 && corner < double(points.size() / 3)))
                wrong("a corner past the points");
        if (points.size() % 3 || extent.size() != 6)
            wrong("points or extent cut short");
        for (qsizetype i = 0; i < points.size(); ++i)
            if (!(points[i] >= extent[i % 3] && points[i] <= extent[3 + i % 3]))
                wrong("a point outside the extent");
        // At every time as many as at rest, and all within the extent then.
        const auto pointsThen = listsOf(*prim, "points"), extentThen = listsOf(*prim, "extent"), normalsThen = listsOf(*prim, "normals");
        for (auto then = pointsThen.cbegin(); then != pointsThen.cend(); ++then) {
            const QVector<double> around = listAt(extentThen, extent, then.key());
            if (then->size() != points.size() || around.size() != 6)
                wrong("points or extent cut short later on");
            for (qsizetype i = 0; i < then->size(); ++i)
                if (!((*then)[i] >= around.value(i % 3) - 1e-6 && (*then)[i] <= around.value(3 + i % 3) + 1e-6))
                    wrong("a point outside the extent later on");
        }
        for (const QVector<double> &then : normalsThen)
            if (then.size() != numbers(fields.value("normals").value).size())
                wrong("not as many normals later on");
        if (fields.value("subdivisionScheme").value != "\"none\"")
            wrong("would be smoothed");
        for (auto field = fields.cbegin(); field != fields.cend(); ++field) {
            if (field.key() != "normals" && !field.key().startsWith("primvars:"))
                continue;
            if (field.key() == "primvars:skel:geomBindTransform" || field.key() == "primvars:skel:skinningMethod")
                continue;
            const QString on = field->metadata.isEmpty() ? QString() : field->metadata.last();
            const qsizetype wanted = on == "interpolation = \"vertex\"" ? points.size() / 3
                : on == "interpolation = \"uniform\""                   ? counts.size()
                : on == "interpolation = \"faceVarying\""               ? corners.size()
                                                                        : -1;
            const QVector<double> values = numbers(field->value);
            static const QRegularExpression size("^elementSize = (\\d+)$");
            const qsizetype each = field->metadata.size() > 1 && size.match(field->metadata.first()).hasMatch() ? size.match(field->metadata.first()).captured(1).toInt() : 1;
            if (values.size() != wanted * each * width(field->type))
                wrong(field.key() + " hasn't a value for each");
            if (std::any_of(values.cbegin(), values.cend(), [](double value) { return !std::isfinite(value); }))
                wrong(field.key() + " has what isn't a number");
        }
        const QVector<double> ends = numbers(fields.value("creaseIndices").value), lengths = numbers(fields.value("creaseLengths").value);
        qsizetype creased = 0;
        for (double length : lengths)
            creased += qsizetype(length);
        if (creased != ends.size() || lengths.size() != numbers(fields.value("creaseSharpnesses").value).size())
            wrong("the creases don't add up");
        for (double end : ends)
            if (!(end >= 0 && end < double(points.size() / 3)))
                wrong("a crease past the points");
    }
    return problems;
}

// Where the points of a mesh are at a frame by its shapes and its bones, in the
// space of its skeleton, worked out from the file as UsdSkel says it is.
// Nothing when what it names isn't there or doesn't fit.
QVector<QVector3D> pointsBySkeleton(const Stage &stage, const Prim &mesh, int frame) {
    const QVector<double> points = numbers(mesh.fields.value("points").value);
    QVector<QVector3D> bent;
    for (qsizetype i = 0; i + 2 < points.size(); i += 3)
        bent << QVector3D(float(points[i]), float(points[i + 1]), float(points[i + 2]));
    const Prim *skeleton = stage.at(target(mesh.fields.value("skel:skeleton").value));
    if (!skeleton || skeleton->type != "Skeleton" || !mesh.metadata.join(' ').contains("SkelBindingAPI"))
        return {};
    const Prim *motion = stage.at(target(skeleton->fields.value("skel:animationSource").value));
    const auto wordsOf = [](const Prim *prim, const char *field) {
        QStringList words = prim ? prim->fields.value(field).value.mid(1).chopped(1).split(", ", Qt::SkipEmptyParts) : QStringList();
        return words.replaceInStrings(QRegularExpression("[\"<>]"), QString());
    };
    const auto listOf = [&](const char *field) {
        return motion ? listAt(listsOf(*motion, field), numbers(motion->fields.value(field).value), frame) : QVector<double>();
    };
    const QStringList shapes = wordsOf(&mesh, "skel:blendShapes"), targets = wordsOf(&mesh, "skel:blendShapeTargets"), weighed = wordsOf(motion, "blendShapes");
    const QVector<double> weights = listOf("blendShapeWeights");
    if (weights.size() != weighed.size() || shapes.size() != targets.size())
        return {};
    for (qsizetype s = 0; s < shapes.size(); ++s) {
        const Prim *shape = stage.at(targets[s]);
        const qsizetype at = weighed.indexOf(shapes[s]);
        if (!shape || shape->type != "BlendShape" || at < 0)
            return {};
        const QVector<double> offsets = numbers(shape->fields.value("offsets").value), which = numbers(shape->fields.value("pointIndices").value);
        if (offsets.size() != which.size() * 3)
            return {};
        for (qsizetype i = 0; i < which.size(); ++i)
            bent[qsizetype(which[i])] += QVector3D(float(offsets[3 * i]), float(offsets[3 * i + 1]), float(offsets[3 * i + 2])) * float(weights[at]);
    }
    if (!mesh.fields.contains("primvars:skel:jointIndices"))
        return bent;
    // A row after another, for points that are rows themselves.
    const auto matrix = [](const QVector<double> &all, qsizetype at) {
        QMatrix4x4 out;
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
                out(r, c) = float(all[16 * at + 4 * c + r]);
        return out;
    };
    const QStringList joints = wordsOf(skeleton, "joints");
    const QVector<double> bound = numbers(skeleton->fields.value("bindTransforms").value), rest = numbers(skeleton->fields.value("restTransforms").value);
    const QVector<double> moves = listOf("translations"), turns = listOf("rotations"), sizes = listOf("scales");
    if (bound.size() != 16 * joints.size() || rest.size() != bound.size() || (motion && (wordsOf(motion, "joints") != joints || moves.size() != 3 * joints.size() || turns.size() != 4 * joints.size() || sizes.size() != moves.size())))
        return {};
    QVector<QMatrix4x4> stand, ways;
    const QMatrix4x4 placed = matrix(numbers(mesh.fields.value("primvars:skel:geomBindTransform").value), 0);
    for (qsizetype j = 0; j < joints.size(); ++j) {
        QMatrix4x4 own;
        if (motion) {
            own.translate(float(moves[3 * j]), float(moves[3 * j + 1]), float(moves[3 * j + 2]));
            own.rotate(QQuaternion(float(turns[4 * j]), float(turns[4 * j + 1]), float(turns[4 * j + 2]), float(turns[4 * j + 3])));
            own.scale(float(sizes[3 * j]), float(sizes[3 * j + 1]), float(sizes[3 * j + 2]));
        } else {
            own = matrix(rest, j);
        }
        const qsizetype above = joints.indexOf(joints[j].section('/', 0, -2));
        if (above >= j)
            return {};
        stand << (above < 0 ? own : stand[above] * own);
        ways << stand.last() * matrix(bound, j).inverted();
    }
    const QVector<double> which = numbers(mesh.fields.value("primvars:skel:jointIndices").value), much = numbers(mesh.fields.value("primvars:skel:jointWeights").value);
    const qsizetype each = which.size() / bent.size();
    SkinWeights held;
    for (qsizetype p = 0; p < bent.size(); ++p) {
        held.bones << std::array<quint16, mostInfluences>{};
        held.weights << std::array<float, mostInfluences>{};
        for (qsizetype k = 0; k < each; ++k)
            held.bones.last()[size_t(k)] = quint16(which[p * each + k]), held.weights.last()[size_t(k)] = float(much[p * each + k]);
        bent[p] = placed.map(bent[p]);
    }
    const bool volume = mesh.fields.value("primvars:skel:skinningMethod").value == "\"dualQuaternion\"";
    return skinned(bent, held, ways, volume ? SkinMethod::DualQuaternion : SkinMethod::Linear);
}

// A field's numbers at a time: between its samples if it has them, where a word
// stays as it was, and otherwise as it is at rest.
constexpr double atRest = -1e9;
QVector<double> valueAt(const Prim *prim, const QString &name, double time = atRest) {
    const auto read = [](const QString &value) {
        return value.startsWith('"') ? QVector<double>{value == "\"invisible\"" ? 0.0 : 1.0} : numbers(value);
    };
    const QString samples = prim->fields.value(name + ".timeSamples").value;
    if (samples.isEmpty() || time == atRest)
        return read(prim->fields.value(name).value);
    static const QRegularExpression sample("(-?\\d+): (\\([^)]*\\)|[^,}]+?)(?=,| })");
    double last = 0;
    QVector<double> value;
    for (auto found = sample.globalMatch(samples); found.hasNext();) {
        const auto one = found.next();
        const double at = one.captured(1).toDouble();
        const QVector<double> next = read(one.captured(2));
        if (at <= time || value.isEmpty()) {
            value = next, last = at;
            continue;
        }
        if (!one.captured(2).startsWith('"'))
            for (qsizetype i = 0; i < value.size(); ++i)
                value[i] += (next[i] - value[i]) * std::max(0.0, time - last) / (at - last);
        break;
    }
    return value;
}

// Where a prim is, by its own fields and those above it.
QMatrix4x4 worldOf(const Prim *prim, double time = atRest) {
    QMatrix4x4 world;
    for (; prim && prim->parent; prim = prim->parent) {
        const QString order = prim->fields.value("xformOpOrder").value;
        const auto field = [&](const char *name) {
            const QVector<double> read = valueAt(prim, name, time);
            return read.size() == 3 ? QVector3D(float(read[0]), float(read[1]), float(read[2])) : QVector3D(qQNaN(), 0, 0);
        };
        QMatrix4x4 local;
        // The operations in turn, from the last.
        if (order.startsWith("[\"xformOp:translate\", \"xformOp:rotateZXY\"")) {
            local.translate(field("xformOp:translate"));
            const QVector3D turn = field("xformOp:rotateZXY");
            local.rotate(turn.y(), 0, 1, 0);
            local.rotate(turn.x(), 1, 0, 0);
            local.rotate(turn.z(), 0, 0, 1);
        } else if (!order.isEmpty() && order != "[\"xformOp:scale\"]") {
            local.fill(float(qQNaN()));
        }
        if (order.endsWith("\"xformOp:scale\"]"))
            local.scale(field("xformOp:scale"));
        world = local * world;
    }
    return world;
}
QMatrix4x4 modelOf(const SceneObject &object) {
    QMatrix4x4 model;
    model.translate(object.position);
    model.rotate(QQuaternion::fromEulerAngles(object.rotation));
    model.scale(object.scale);
    return model;
}
// How far apart the two are at most, beside how large they are.
float apart(const QMatrix4x4 &a, const QMatrix4x4 &b) {
    float most = 0, size = 1;
    for (int i = 0; i < 16; ++i) {
        const float off = std::abs(a.constData()[i] - b.constData()[i]);
        most = std::isfinite(off) ? std::max(most, off) : 1e9f;
        size = std::max(size, std::abs(b.constData()[i]));
    }
    return most / size;
}

// ---- Scenes.

SceneObject objectOf(const QString &name, const QString &kind, const QVector3D &position = {}, const QVector3D &rotation = {},
                     const QVector3D &scale = {1, 1, 1}, int parent = 0) {
    SceneObject object;
    object.name = name, object.kind = kind;
    object.position = position, object.rotation = rotation, object.scale = scale;
    object.parent = parent;
    if (object.hasMesh())
        object.mesh = makePrimitive(kind);
    return object;
}
// Numbered from 1 and given ids that are the same each time.
QVector<SceneObject> numbered(QVector<SceneObject> objects) {
    for (int row = 0; row < objects.size(); ++row)
        objects[row].id = row + 1;
    giveIds(&objects, NewIds::FromPlace);
    return objects;
}

// A strip of a quad and a triangle with a value of every type, on everything.
PolyMesh marked() {
    PolyMesh mesh;
    mesh.vertices = {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}, {2, 0, 0.5f}};
    mesh.faces = {{0, 1, 2, 3}, {1, 4, 2}};
    const auto add = [&](const QString &name, AttributeOn on, AttributeType type) {
        Attribute made{name, on, type, {}};
        const qsizetype count = countOn(mesh, on) * made.width();
        for (qsizetype i = 0; i < count; ++i)
            made.values << (type == AttributeType::Flag ? float(i % 2) : type == AttributeType::Whole ? float(7 * i - 9) : float(i) / 8);
        mesh.attributes << made;
    };
    add("uv", AttributeOn::Corner, AttributeType::Vector2);
    add("weight", AttributeOn::Point, AttributeType::Number);
    add("Größe 2", AttributeOn::Face, AttributeType::Number);
    add("part", AttributeOn::Face, AttributeType::Whole);
    add("picked", AttributeOn::Point, AttributeType::Flag);
    add("lean", AttributeOn::Point, AttributeType::Vector3);
    add("paint", AttributeOn::Corner, AttributeType::Color);
    add("st", AttributeOn::Face, AttributeType::Vector2);
    add("wear", AttributeOn::Edge, AttributeType::Number);
    Attribute crease{"crease", AttributeOn::Edge, AttributeType::Number, {}};
    crease.values.resize(countOn(mesh, AttributeOn::Edge));
    crease.values[0] = 1, crease.values[2] = 0.5f, crease.values[3] = 0.1f;
    mesh.attributes << crease;
    return mesh;
}

// Something of everything: parents that stretch and mirror what is in them,
// ones that aren't exported or are hidden, shared meshes, every material
// field, a mesh by its modifiers and one that is full of attributes.
QVector<SceneObject> everything() {
    QVector<SceneObject> objects;
    objects << objectOf("Table \"æ\" 1", "cube", {1, 2, 3}, {10, 20, 30}, {2, 0.5f, 1}); // 1
    objects << objectOf("Cup", "cylinder", {4, 2, -1}, {-40, 75, 5}, {0.3f, 0.4f, 0.5f}, 1);
    objects << objectOf("Spoon", "sphere", {5, 2, -1}, {0, 90, 0}, {0.1f, 0.1f, 1}, 2);
    objects << objectOf("Lamp", "point", {0, 5, 0}, {0, 45, 0}); // 4
    objects << objectOf("Shade", "cone", {0, 6, 0}, {180, 45, 0}, {1, 1, 1}, 4);
    objects << objectOf("Mirrored", "torus", {-3, 0, 0}, {0, 30, 0}, {-1, 1, 1}); // 6
    objects << objectOf("In the mirror", "cube", {-4, 0, 1}, {90, 0, 0}, {0.5f, 0.5f, -0.5f}, 6);
    objects << objectOf("4 legs", "cube", {0, 0, 8}, {}, {0.1f, 1, 0.1f}); // 8
    objects << objectOf("4 legs", "cube", {2, 0, 8}, {0, 15, 0}, {0.1f, 1, 0.1f});
    objects << objectOf("木", "mesh", {0, 0, -5}, {0, 0, 90}); // 10
    objects << objectOf("Round", "cube", {5, 5, 5}, {0, 200, -300}, {1, 2, 1});
    objects << objectOf("Eye", "camera", {0, 0, 10});
    objects[0].visible = false;
    objects[5].withheld = true;
    objects[8].meshId = objects[7].meshId = "shared-leg";
    objects[7].mesh.vertices[0] *= 0.9f;
    objects[8].mesh = objects[7].mesh;
    objects[8].color = QColor("#204080");
    objects[9].mesh = marked();
    Modifier smooth;
    smooth.type = Modifier::Subdivision;
    objects[10].modifiers << smooth;

    SurfaceMaterial &coat = objects[1].material;
    coat.metallic = 0.3f, coat.roughness = 0.25f, coat.emission = 3;
    coat.layers.clearcoat = 0.8f, coat.layers.clearcoatRoughness = 0.15f;
    coat.layers.sheen = 0.5f, coat.layers.sheenColor = QColor("#ff8000");
    objects[1].color = QColor("#ff8000");
    objects[2].material.transmission = 0.75f, objects[2].material.ior = 1.33f;
    objects[2].material.layers.subsurface = 0.4f;
    objects[4].color = QColor(255, 0, 0, 128);
    objects[4].material.shading = Shading::Flat;
    return numbered(objects);
}

QByteArray contents(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// A .usdz taken apart, or what is wrong with it: read both by the list at its
// end and by what stands before each file, as USD itself does.
QString unpacked(const QByteArray &zip, QList<QPair<QString, QByteArray>> *files) {
    files->clear();
    const auto number = [&](qsizetype at, int bytes) {
        qint64 value = 0;
        for (int i = 0; i < bytes; ++i)
            value |= qint64(uchar(at + i < zip.size() ? zip[at + i] : 0)) << (8 * i);
        return value;
    };
    const qsizetype end = zip.size() - 22;
    if (end < 0 || zip.mid(end, 4) != QByteArray("PK\5\6", 4) || number(end + 20, 2))
        return "no end, or something after it";
    const qint64 count = number(end + 10, 2), listed = number(end + 16, 4);
    if (listed + number(end + 12, 4) != end)
        return "the list isn't where it says";
    qsizetype at = 0, entry = listed;
    for (int i = 0; i < count; ++i) {
        if (zip.mid(at, 4) != QByteArray("PK\3\4", 4) || zip.mid(entry, 4) != QByteArray("PK\1\2", 4))
            return "a file that doesn't begin";
        if (number(entry + 42, 4) != at)
            return "a file isn't where the list has it";
        // From the flags to the length of the name they are the same.
        if (zip.mid(at + 6, 22) != zip.mid(entry + 8, 22))
            return "the list says other things than the file";
        if (number(at + 6, 2) || number(at + 8, 2) || number(at + 18, 4) != number(at + 22, 4))
            return "flags, or something compressed";
        const qint64 size = number(at + 18, 4), named = number(at + 26, 2), extra = number(at + 28, 2);
        const QByteArray name = zip.mid(at + 30, named), data = zip.mid(at + 30 + named + extra, size);
        if (extra && number(at + 32 + named, 2) + 4 != extra)
            return "an extra field that is as long as it doesn't say";
        if ((at + 30 + named + extra) % 64)
            return name + " doesn't start at a multiple of 64";
        quint32 sum = ~0u;
        for (const char c : data) {
            sum ^= uchar(c);
            for (int bit = 0; bit < 8; ++bit)
                sum = sum & 1 ? 0xedb88320u ^ (sum >> 1) : sum >> 1;
        }
        if (~sum != quint32(number(at + 14, 4)) || data.size() != size)
            return name + " isn't what its checksum says";
        *files << qMakePair(QString::fromLatin1(name), data);
        at += 30 + named + extra + size;
        entry += 46 + named;
    }
    return at == listed && entry == end ? QString() : QString("something between");
}

const Prim *primOf(const Stage &stage, const SceneObject &object, const QString &type = "Xform") {
    for (const Prim *prim : stage.prims) {
        const Prim *holds = type == "Xform" ? prim : prim->parent;
        // One with shapes and no bones is in a SkelRoot of its own.
        if (prim->type == type && holds && holds->type == "SkelRoot" && holds->parent)
            holds = holds->parent;
        if (prim->type == type && text(holds->fields.value("userProperties:omablend:id").value) == object.key)
            return prim;
    }
    return nullptr;
}
} // namespace

class UsdExportTests : public QObject {
    Q_OBJECT

    QTemporaryDir m_dir;
    int m_files = 0;
    UsdStage m_stage; // What the files below are written with.
    QString m_lastPath;

    bool checked(const QString &path) {
        const QString checker = QStandardPaths::findExecutable("usdchecker");
        if (checker.isEmpty())
            return true;
        QProcess check;
        check.setProcessChannelMode(QProcess::MergedChannels);
        check.start(checker, {"--strict", path});
        if (check.waitForFinished(60000) && check.exitStatus() == QProcess::NormalExit && check.exitCode() == 0)
            return true;
        qWarning().noquote() << check.readAll();
        return false;
    }
    std::unique_ptr<Stage> looked(const QByteArray &layer, const std::function<bool(const QString &)> &has) {
        auto stage = readUsda(layer);
        QStringList problems = problemsOf(*stage);
        for (const Prim *prim : stage->prims)
            if (const QString file = prim->fields.value("inputs:file").value; !file.isEmpty() && !has(file.mid(1).chopped(1)))
                problems << prim->path + " names no file: " + file;
        if (!problems.isEmpty()) {
            qWarning().noquote() << problems.mid(0, 20).join('\n');
            return nullptr;
        }
        return stage;
    }

    // Writes the scene, and has it looked at by the reader here and by
    // usdchecker, if there is one. Null, with why, if either minds.
    std::unique_ptr<Stage> written(const QVector<SceneObject> &objects, QStringList *leftOut = nullptr) {
        // A folder each, so the images of one aren't found by another.
        const QString folder = m_dir.filePath(QString::number(++m_files));
        m_lastPath = folder + "/scene.usda";
        QString detail;
        if (!QDir().mkpath(folder) || !writeUsd(objects, m_stage, m_lastPath, &detail, leftOut)) {
            qWarning().noquote() << detail;
            return nullptr;
        }
        auto stage = looked(contents(m_lastPath), [&](const QString &file) { return QFileInfo(folder + '/' + file).isFile(); });
        if (!stage || !checked(m_lastPath))
            return nullptr;
        // The crate of the same scene must import as the text does.
        const QString gap = crateGap(objects);
        if (!gap.isEmpty()) {
            qWarning().noquote() << gap;
            return nullptr;
        }
        return stage;
    }

    // What differs when the crate of this scene is read back beside the text.
    QString crateGap(const QVector<SceneObject> &objects) {
        const QString usdc = QFileInfo(m_lastPath).path() + QStringLiteral("/scene.usdc");
        QString detail;
        if (!writeUsd(objects, m_stage, usdc, &detail))
            return detail.isEmpty() ? QStringLiteral("the crate was not written") : detail;
        if (!checked(usdc))
            return QStringLiteral("usdchecker refused %1").arg(usdc);
        // What is in the file, and then what comes of it.
        UsdMeter textMeter, crateMeter;
        QString textWhy, crateWhy;
        auto text = readUsdText(contents(m_lastPath), &textMeter, &textWhy);
        auto crate = readUsdCrate(contents(usdc), &crateMeter, &crateWhy);
        if (!text || !crate)
            return QStringLiteral("text (%1), crate (%2)").arg(text ? QStringLiteral("read") : textWhy, crate ? QStringLiteral("read") : crateWhy);
        if (const QString gap = sameLayer(*text, *crate); !gap.isEmpty())
            return gap;
        const ObjImport fromText = readUsd(m_lastPath), fromCrate = readUsd(usdc);
        if (fromText.ok() != fromCrate.ok())
            return QStringLiteral("only one of the two is imported");
        return fromText.ok() ? sameImport(fromText, fromCrate) : QString();
    }
    QString sameImport(const ObjImport &text, const ObjImport &crate);
    QString sameLayer(UsdLayer &text, UsdLayer &crate);
    // The same in one file, by its files' names and what is in them.
    std::unique_ptr<Stage> packed(const QVector<SceneObject> &objects, QList<QPair<QString, QByteArray>> *files, QStringList *leftOut = nullptr) {
        m_lastPath = m_dir.filePath(QStringLiteral("%1.usdz").arg(++m_files));
        QString detail;
        if (!writeUsd(objects, m_stage, m_lastPath, &detail, leftOut)) {
            qWarning().noquote() << detail;
            return nullptr;
        }
        const QString wrong = unpacked(contents(m_lastPath), files);
        if (!wrong.isEmpty() || files->isEmpty() || files->first().first != "scene.usda") {
            qWarning().noquote() << "not a .usdz:" << wrong;
            return nullptr;
        }
        auto stage = looked(files->first().second, [&](const QString &file) {
            return std::any_of(files->cbegin(), files->cend(), [&](const auto &one) { return "./" + one.first == file; });
        });
        return stage && checked(m_lastPath) ? std::move(stage) : nullptr;
    }

    // What Blender says of the file last written; empty, with why, if it
    // can't read it.
    QJsonObject blenderSays() {
        const QString answer = m_dir.filePath("blender.json");
        QProcess run;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert("HOME", m_dir.path());
        run.setProcessEnvironment(environment);
        run.setProcessChannelMode(QProcess::MergedChannels);
        run.start("blender", {"--background", "--factory-startup", "--python-exit-code", "1", "--python", QFINDTESTDATA("usd_blender.py"), "--",
                            m_lastPath, answer});
        const bool ended = run.waitForFinished(120000);
        QFile file(answer);
        if (!ended || run.exitCode() != 0 || !file.open(QIODevice::ReadOnly)) {
            qWarning().noquote() << run.readAll();
            return {};
        }
        const QJsonObject said = QJsonDocument::fromJson(file.readAll()).object();
        file.remove();
        return said;
    }

private slots:
    void init() { m_stage = {}; }

    void valuesArriveTyped();

    void theReaderSeesWhatIsWrong() {
        // What usdchecker lets pass, this must not.
        QByteArray good;
        const SceneSink sink = [&](QByteArrayView piece) { return good.append(piece), true; };
        SceneObject strip = objectOf("Strip", "mesh");
        strip.mesh = marked();
        QVERIFY(sendUsda(sink, numbered({strip})));
        QCOMPARE(problemsOf(*readUsda(good)), QStringList());
        const QList<QPair<QByteArray, QByteArray>> faults{
            {"faceVertexIndices = [0, 1, 2, 3, 1, 4, 2]", "faceVertexIndices = [0, 1, 2, 3, 1, 5, 2]"},
            {"faceVertexIndices = [0, 1, 2, 3, 1, 4, 2]", "faceVertexIndices = [0, 1, 2, 3, 1, 4]"},
            {"primvars:weight = [0, ", "primvars:weight = ["},
            {"creaseLengths = [2, ", "creaseLengths = ["},
            {"Materials/Material_", "Materials/Other_"},
            {"upAxis = \"Y\"", "upAxis = \"Z\""},
            {"interpolation = \"faceVarying\"", "interpolation = \"vertex\""},
        };
        for (const auto &[from, to] : faults) {
            QVERIFY2(good.contains(from), from.constData());
            QVERIFY2(!problemsOf(*readUsda(QByteArray(good).replace(from, to))).isEmpty(), to.constData());
        }
    }

    void everyObjectIsWhereItWas() {
        const QVector<SceneObject> objects = everything();
        const auto stage = written(objects);
        QVERIFY(stage);
        for (const SceneObject &object : objects) {
            const Prim *prim = primOf(*stage, object);
            QVERIFY2(prim, qPrintable(object.name));
            // Under its parent, or the scene.
            const Prim *above = object.parent ? primOf(*stage, objects[object.parent - 1]) : stage->at("/Scene");
            QCOMPARE(prim->parent, above);
            const Prim *mesh = primOf(*stage, object, "Mesh");
            QCOMPARE(bool(mesh), object.hasMesh());
            if (mesh)
                QVERIFY2(apart(worldOf(mesh), modelOf(object)) < 3e-6f, qPrintable(object.name));
        }
        // A parent has its scale where its children don't feel it.
        QVERIFY(!primOf(*stage, objects[0])->fields.contains("xformOp:scale"));
        QVERIFY(primOf(*stage, objects[0], "Mesh")->fields.contains("xformOp:scale"));
        QVERIFY(primOf(*stage, objects[2])->fields.contains("xformOp:scale"));
    }

    void placesHoldThroughAnyParents() {
        // Many made-up families, five deep.
        QRandomGenerator random(7);
        const auto among = [&](float low, float high) { return low + float(random.generateDouble()) * (high - low); };
        QVector<SceneObject> objects;
        for (int i = 0; i < 300; ++i) {
            const auto size = [&] { return among(0.05f, 5) * (random.bounded(4) ? 1 : -1); };
            const float even = size();
            const bool isEven = random.bounded(2);
            const int turn = random.bounded(3);
            const auto angle = [&] { return turn == 0 ? 90.0f * random.bounded(-4, 5) : among(-400, 400); };
            objects << objectOf("Part", "cube", {among(-50, 50), among(-50, 50), among(-50, 50)}, {angle(), angle(), angle()},
                                isEven ? QVector3D(even, even, even) : QVector3D(size(), size(), size()), i % 5 ? i : 0);
        }
        objects = numbered(objects);
        const auto stage = written(objects);
        QVERIFY(stage);
        QHash<QString, const Prim *> byId;
        for (const Prim *prim : stage->all("Mesh"))
            if (prim->parent->type == "Xform")
                byId.insert(text(prim->parent->fields.value("userProperties:omablend:id").value), prim);
        for (const SceneObject &object : objects) {
            const float off = apart(worldOf(byId.value(object.key)), modelOf(object));
            QVERIFY2(off < 2e-5f, qPrintable(QString("%1 by %2").arg(object.id).arg(off)));
        }
    }

    void aParentScaledToNothingStillHoldsItsChildren() {
        const QVector<SceneObject> objects = numbered({objectOf("Flat", "cube", {2, 0, 0}, {0, 20, 0}, {0, 0, 0}),
                                                       objectOf("Child", "cube", {3, 0, 0}, {0, 30, 0}, {1, 2, 1}, 1)});
        const auto stage = written(objects);
        QVERIFY(stage);
        const Prim *child = primOf(*stage, objects[1], "Mesh");
        QCOMPARE(child->parent->parent, primOf(*stage, objects[0]));
        QVERIFY(apart(worldOf(child), modelOf(objects[1])) < 1e-6f);
    }

    void namesAreKeptAndPathsStay() {
        QVector<SceneObject> objects = everything();
        const auto before = written(objects);
        QVERIFY(before);
        for (const SceneObject &object : objects) {
            const Prim *prim = primOf(*before, object);
            if (!prim)
                continue;
            QCOMPARE(text(prim->fields.value("userProperties:omablend:name").value), object.name);
            QCOMPARE(prim->metadata, QStringList("displayName = " + prim->fields.value("userProperties:omablend:name").value));
            QVERIFY2(prim->name.endsWith('_' + object.key), qPrintable(prim->name));
        }
        QCOMPARE(primOf(*before, objects[0])->name, "Table_1_" + objects[0].key);
        QCOMPARE(primOf(*before, objects[7])->name, "_4_legs_" + objects[7].key);
        QCOMPARE(primOf(*before, objects[9])->name, "Object_" + objects[9].key);

        // Taking others away, moving them about and changing this one leave
        // its path as it was.
        const SceneObject spoon = objects[2], leg = objects[8];
        QVector<SceneObject> less{objects[8], objects[2], objects[1], objects[0]};
        less[0].position = {9, 9, 9}, less[0].color = Qt::red, less[0].mesh = makePrimitive("cone");
        const auto after = written(less);
        QVERIFY(after);
        for (const SceneObject &object : {spoon, leg})
            QCOMPARE(primOf(*after, object, "Mesh")->path, primOf(*before, object, "Mesh")->path);

        // Whatever is typed, it comes back.
        const QString odd = QString("a\"b\\c\td\ne") + QChar(1) + QChar(127) + "'''\"\"\" é 木 " + QString::fromUtf8("\xF0\x9F\x8C\xB3") + "</a>{}(#)";
        SceneObject named = objectOf(odd, "cube");
        named.key = "a-b_C";
        SceneObject alike = named;
        alike.key = "a_b_C";
        const auto stage = written(numbered({named, alike, objectOf("", "cube"), objectOf(QString(500, 'x'), "cube")}));
        QVERIFY(stage);
        QCOMPARE(text(primOf(*stage, named)->fields.value("userProperties:omablend:name").value), odd);
        // The two alike share their mesh.
        QCOMPARE(stage->all("Mesh").size(), 5);
    }

    void hidingOneDoesNotHideItsChildren() {
        const QVector<SceneObject> objects = everything();
        const auto stage = written(objects);
        QVERIFY(stage);
        for (const Prim *prim : stage->all("Xform"))
            QVERIFY(!prim->fields.contains("visibility"));
        QStringList hidden;
        for (const SceneObject &object : objects)
            if (const Prim *mesh = primOf(*stage, object, "Mesh"); mesh && mesh->fields.contains("visibility")) {
                QCOMPARE(mesh->fields.value("visibility").value, QString("\"invisible\""));
                hidden << object.name;
            }
        QCOMPARE(hidden, QStringList({objects[0].name, "Mirrored"}));
    }

    void sharedMeshesAreWrittenOnce() {
        QVector<SceneObject> objects = everything();
        auto stage = written(objects);
        QVERIFY(stage);
        const Prim *shared = stage->at("/Meshes/Mesh_shared_leg");
        QVERIFY(shared);
        QCOMPARE(stage->at("/Meshes")->specifier, QString("class"));
        QStringList materials;
        for (int row : {7, 8}) {
            const Prim *mesh = primOf(*stage, objects[row], "Mesh");
            QVERIFY(mesh->metadata.contains("prepend references = </Meshes/Mesh_shared_leg>"));
            QVERIFY(!mesh->fields.contains("points"));
            materials << mesh->fields.value("material:binding").value;
        }
        QVERIFY(materials[0] != materials[1]);
        // One of them smoothed is another shape.
        Modifier smooth;
        smooth.type = Modifier::Subdivision;
        objects[8].modifiers << smooth;
        stage = written(objects);
        QVERIFY(stage);
        QVERIFY(!stage->at("/Meshes/Mesh_shared_leg"));
        QCOMPARE(numbers(primOf(*stage, objects[8], "Mesh")->fields.value("faceVertexCounts").value).size(), 24);
        // A thousand copies are hardly more than one.
        QVector<SceneObject> many;
        for (int i = 0; i < 1000; ++i) {
            many << objectOf("Ball", "sphere", {float(i), 0, 0});
            many.last().mesh = many.first().mesh;
            many.last().meshId = "ball", many.last().materialId = "rubber";
        }
        stage = written(numbered(many));
        QVERIFY(stage);
        QCOMPARE(stage->all("Material").size(), 1);
        QCOMPARE(stage->at("/Meshes")->children.size(), size_t(1));
        QVERIFY(QFileInfo(m_lastPath).size() < 1200 * 1000);
    }

    void meshesAreAsTheyWere() {
        const QVector<SceneObject> objects = everything();
        const auto stage = written(objects);
        QVERIFY(stage);
        for (const SceneObject &object : objects) {
            if (!object.hasMesh())
                continue;
            const PolyMesh mesh = evaluatedMesh(object);
            const auto fields = meshFields(*stage, *primOf(*stage, object, "Mesh"));
            const QVector<double> points = numbers(fields.value("points").value), counts = numbers(fields.value("faceVertexCounts").value),
                                  corners = numbers(fields.value("faceVertexIndices").value), normals = numbers(fields.value("normals").value);
            QCOMPARE(points.size(), mesh.vertices.size() * 3);
            for (qsizetype i = 0; i < points.size(); ++i)
                QCOMPARE(float(points[i]), mesh.vertices[i / 3][int(i % 3)]); // To the bit.
            QCOMPARE(counts.size(), mesh.faces.size());
            const auto drawn = cornerNormals(mesh, drawnShading(object));
            const QString on = fields.value("normals").metadata.value(0);
            qsizetype corner = 0;
            for (qsizetype f = 0; f < mesh.faces.size(); ++f)
                for (qsizetype c = 0; c < mesh.faces[f].size(); ++c, ++corner) {
                    QCOMPARE(int(corners[corner]), mesh.faces[f][c]);
                    const qsizetype at = 3 * (on.contains("uniform") ? f : on.contains("vertex") ? mesh.faces[f][c] : corner);
                    const QVector3D normal{float(normals[at]), float(normals[at + 1]), float(normals[at + 2])};
                    QVERIFY((normal - drawn[f][c].normalized()).length() < 1e-5f);
                }
        }
        // As few normals as say it.
        const auto on = [&](int row) { return meshFields(*stage, *primOf(*stage, objects[row], "Mesh")).value("normals").metadata.value(0); };
        QCOMPARE(on(0), QString("interpolation = \"uniform\""));
        QCOMPARE(on(2), QString("interpolation = \"vertex\""));
        QCOMPARE(on(1), QString("interpolation = \"faceVarying\""));
        QCOMPARE(on(4), QString("interpolation = \"uniform\""));
    }

    void attributesAndCreases() {
        SceneObject strip = objectOf("Strip", "mesh");
        strip.mesh = marked();
        QStringList leftOut;
        const auto stage = written(numbered({strip}), &leftOut);
        QVERIFY(stage);
        const auto fields = stage->all("Mesh").first()->fields;
        const QHash<QString, QStringList> wanted{
            {"uv", {"st", "texCoord2f[]", "faceVarying"}}, {"weight", {"weight", "float[]", "vertex"}},
            {"Größe 2", {"Gro_e_2", "float[]", "uniform"}}, {"part", {"part", "int[]", "uniform"}},
            {"picked", {"picked", "bool[]", "vertex"}},    {"lean", {"lean", "float3[]", "vertex"}},
            {"paint", {"paint", "color4f[]", "faceVarying"}}, {"st", {"st_2", "float2[]", "uniform"}},
        };
        for (const Attribute &attribute : strip.mesh.attributes) {
            if (attribute.on == AttributeOn::Edge)
                continue;
            const QStringList how = wanted.value(attribute.name);
            const Field field = fields.value("primvars:" + how[0]);
            QCOMPARE(field.type, how[1]);
            QCOMPARE(field.metadata.last(), "interpolation = \"" + how[2] + '"');
            QCOMPARE(field.metadata.size(), how[0] == attribute.name ? 1 : 2);
            if (field.metadata.size() == 2)
                QCOMPARE(text(field.metadata[0].mid(14)), attribute.name);
            const QVector<double> values = numbers(field.value);
            QCOMPARE(values.size(), attribute.values.size());
            for (qsizetype i = 0; i < values.size(); ++i)
                QCOMPARE(float(values[i]), attribute.values[i]);
        }
        const QVector<MeshEdge> edges = meshEdges(strip.mesh);
        QCOMPARE(numbers(fields.value("creaseIndices").value),
                 QVector<double>({double(edges[0].a), double(edges[0].b), double(edges[2].a), double(edges[2].b), double(edges[3].a), double(edges[3].b)}));
        const QVector<double> sharp = numbers(fields.value("creaseSharpnesses").value);
        QCOMPARE(sharp.size(), 3);
        QCOMPARE(float(sharp[0]), 10.0f);
        QCOMPARE(float(sharp[1]), 2.5f);
        QCOMPARE(float(sharp[2]), 0.1f);
        QCOMPARE(leftOut, QStringList("USD has no place for values on edges but creases; attributes left out: \"wear\"."));

        // Values that don't fit are never written, so no file is broken by them.
        strip.mesh.attributes[1].values.removeLast();
        const auto short_ = written(numbered({strip}), &leftOut);
        QVERIFY(short_);
        QVERIFY(!short_->all("Mesh").first()->fields.contains("primvars:weight"));
        QVERIFY(leftOut.contains("Attributes that don't fit their mesh are left out: \"weight\"."));
    }

    void materialsAreAsUsdHasThem() {
        const QVector<SceneObject> objects = everything();
        const auto stage = written(objects);
        QVERIFY(stage);
        const auto material = [&](int row) { return stage->at(target(primOf(*stage, objects[row], "Mesh")->fields.value("material:binding").value)); };
        const auto value = [&](int row, const QString &input) { return material(row)->child("Surface")->fields.value("inputs:" + input).value; };
        // sRGB ff8000 is 1, 0.2158605, 0 in linear light.
        const QVector<double> color = numbers(value(1, "diffuseColor")), glow = numbers(value(1, "emissiveColor"));
        QVERIFY(std::abs(color[0] - 1) < 1e-5 && std::abs(color[1] - 0.2158605) < 1e-5 && color[2] == 0);
        QVERIFY(std::abs(glow[0] - 3) < 1e-5 && std::abs(glow[1] - 0.6475815) < 1e-5 && glow[2] == 0);
        QCOMPARE(value(1, "metallic"), QString("0.3"));
        QCOMPARE(value(1, "roughness"), QString("0.25"));
        QCOMPARE(value(1, "clearcoat"), QString("0.8"));
        QCOMPARE(value(1, "clearcoatRoughness"), QString("0.15"));
        QCOMPARE(value(2, "opacity"), QString("0.25"));
        QCOMPARE(value(2, "ior"), QString("1.33"));
        QVERIFY(std::abs(value(4, "opacity").toDouble() - 128 / 255.0) < 1e-4);
        QVERIFY(value(0, "opacity").isEmpty() && value(0, "clearcoat").isEmpty() && value(0, "emissiveColor").isEmpty());
        const auto kept = [&](int row, const QString &name) { return material(row)->fields.value("userProperties:omablend:" + name).value; };
        QCOMPARE(kept(1, "sheen"), QString("0.5"));
        QCOMPARE(kept(1, "sheenRoughness"), QString("0.5"));
        QCOMPARE(numbers(kept(1, "sheenColor")), color);
        QVERIFY(kept(1, "subsurface").isEmpty() && kept(1, "transmission").isEmpty());
        QCOMPARE(kept(2, "subsurface"), QString("0.4"));
        QCOMPARE(kept(2, "subsurfaceRadius"), QString("0.1"));
        QCOMPARE(kept(2, "transmission"), QString("0.75"));
        QVERIFY(kept(2, "sheen").isEmpty());
    }

    void whatIsLeftOutIsSaid() {
        QVector<SceneObject> objects = everything();
        QStringList leftOut;
        QVERIFY(written({}, &leftOut));
        QCOMPARE(leftOut, QStringList());
        QVERIFY(written(numbered({objectOf("Plain", "cube")}), &leftOut));
        QCOMPARE(leftOut, QStringList());

        // The lamp fades otherwise; a hole that moves stays where it was.
        Modifier hole;
        hole.type = Modifier::Boolean;
        hole.with = objects[7].key;
        objects[4].modifiers << hole;
        objects[7].tracks << Track{Channel::Position, {{1, {0, 0, 0}, Ease::Linear}, {10, {1, 0, 0}, Ease::Linear}}};
        settleCuts(&objects);
        QVERIFY(written(objects, &leftOut));
        QCOMPARE(leftOut.size(), 6);
        QVERIFY(leftOut[0].startsWith("Lamps fade faster in USD") && leftOut[0].endsWith(": \"Lamp\"."));
        QCOMPARE(leftOut.mid(1), QStringList({"What cuts and recipes make of these changes over time, and is as it is at rest: \"Shade\".",
                                       "USD's surface has no glass, only see-through, so what is behind these isn't bent or blurred: \"Spoon\".",
                                       "USD's surface has no sheen; kept as custom properties, which other programs don't draw: \"Cup\".",
                                       "USD's surface has no subsurface; kept as custom properties, which other programs don't draw: \"Spoon\".",
                                       "USD has no place for values on edges but creases; attributes left out: \"wear\"."}));
        // What wasn't asked for isn't missed, but still holds what was.
        for (SceneObject &object : objects)
            object.wanted = object.name == "Cup";
        const auto stage = written(objects, &leftOut);
        QVERIFY(stage);
        QCOMPARE(leftOut.size(), 1);
        QCOMPARE(stage->all("Mesh").size(), 1);
        QCOMPARE(stage->all("Material").size(), 1);
        QCOMPARE(stage->all("Xform").size(), 3);
        QVERIFY(apart(worldOf(primOf(*stage, objects[1], "Mesh")), modelOf(objects[1])) < 3e-6f);
    }

    // Images: each file's own bytes, whatever it is called.
    QString image(const QString &name, const QColor &color, const char *format = "PNG") {
        const QString path = m_dir.filePath(name);
        QImage made(8, 4, QImage::Format_RGB32);
        made.fill(color);
        made.setPixelColor(0, 0, Qt::white);
        return QDir().mkpath(QFileInfo(path).path()) && made.save(path, format) ? path : QString();
    }
    // Every way a texture can lie: a builtin with its maps, a mesh with its
    // own coordinates as they are and turned, one mesh at two scales, images
    // of every kind and one that isn't there.
    QVector<SceneObject> textured() {
        QVector<SceneObject> objects{objectOf("Wood", "cube", {0, 0, 0}, {}, {2, 0.5f, 1}), objectOf("Turned", "cylinder", {3, 0, 0}),
                                     objectOf("Own", "mesh", {6, 0, 0}),                    objectOf("Own turned", "mesh", {9, 0, 0}),
                                     objectOf("Small", "cube", {12, 0, 0}),                 objectOf("Large", "cube", {15, 0, 0}, {}, {3, 3, 3}),
                                     objectOf("Large too", "cube", {20, 0, 0}, {}, {3, 3, 3}), objectOf("Lost", "sphere", {25, 0, 0}),
                                     objectOf("Plain", "mesh", {30, 0, 0})};
        const auto texture = [&](int row) -> SceneTexture & { return objects[row].material.texture; };
        texture(0).image = "builtin:wood";
        texture(1).image = "builtin:brick", texture(1).rotation = 30, texture(1).size = 0.7f;
        texture(2).image = image("a/oak one.png", Qt::red);
        texture(3).image = image("b/oak one.png", Qt::blue), texture(3).size = 2, texture(3).rotation = 90;
        texture(3).normal = image("b/bump.jpg", QColor(128, 128, 255), "JPG");
        for (int row : {4, 5, 6})
            texture(row).image = image("b/\u6728 @(1).bmp", Qt::green, "BMP");
        texture(7).image = m_dir.filePath("gone.png");
        texture(7).roughness = image("b/rough.png", Qt::gray);
        objects[2].mesh = marked();
        objects[3].mesh = objects[8].mesh = objects[2].mesh;
        objects[5].mesh = objects[6].mesh = objects[4].mesh;
        objects[0].color = QColor("#ff8000");
        objects[0].material.roughness = 0.4f;
        return numbered(objects);
    }

    void texturesLieAsTheWindowHasThem() {
        const QVector<SceneObject> objects = textured();
        QStringList leftOut;
        const auto stage = written(objects, &leftOut);
        QVERIFY(stage);
        QCOMPARE(leftOut, QStringList({"Images that can't be read are left out: \"gone.png\".",
                                       "USD has no place for values on edges but creases; attributes left out: \"wear\"."}));
        for (const SceneObject &object : objects) {
            const auto fields = meshFields(*stage, *primOf(*stage, object, "Mesh"));
            const Field st = fields.value("primvars:st");
            QCOMPARE(st.type, QString("texCoord2f[]"));
            QCOMPARE(st.metadata.last(), QString("interpolation = \"faceVarying\""));
            TextureMapping mapping = textureMapping(object.kind, object.scale, object.material.texture);
            if (!object.material.texture.isSet())
                mapping.size = 1, mapping.rotation = 0;
            const QVector<double> values = numbers(st.value);
            qsizetype at = 0;
            for (const auto &face : textureCoordinates(evaluatedMesh(object), mapping))
                for (const QVector2D &corner : face) {
                    QCOMPARE(float(values[at++]), corner.x());
                    QCOMPARE(float(values[at++]), corner.y());
                }
            QCOMPARE(at, values.size());
        }
        // Those that lie alike share their mesh, a large one and a small one
        // don't, and one's own coordinates as they are do with one untextured.
        const auto shares = [&](int row) { return primOf(*stage, objects[row], "Mesh")->metadata.value(1); };
        QVERIFY(!shares(5).isEmpty() && shares(5) == shares(6) && shares(4).isEmpty());
        QVERIFY(!shares(2).isEmpty() && shares(2) == shares(8) && shares(3).isEmpty());

        const auto node = [&](int row, const QString &name) {
            return stage->at(target(primOf(*stage, objects[row], "Mesh")->fields.value("material:binding").value))->child(name);
        };
        const Prim *surface = node(0, "Surface"), *color = node(0, "Color"), *normal = node(0, "Normal"), *rough = node(0, "Roughness");
        QVERIFY(surface && color && normal && rough);
        QVERIFY(!surface->fields.contains("inputs:diffuseColor") && !surface->fields.contains("inputs:roughness"));
        QCOMPARE(target(surface->fields.value("inputs:diffuseColor.connect").value), color->path + ".outputs:rgb");
        QCOMPARE(target(surface->fields.value("inputs:roughness.connect").value), rough->path + ".outputs:r");
        QCOMPARE(target(surface->fields.value("inputs:normal.connect").value), normal->path + ".outputs:rgb");
        QCOMPARE(color->fields.value("inputs:file").value, QString("@./textures/builtin-wood.png@"));
        QCOMPARE(color->fields.value("inputs:sourceColorSpace").value, QString("\"sRGB\""));
        const QVector<double> scale = numbers(color->fields.value("inputs:scale").value);
        QVERIFY(scale[0] == 1 && std::abs(scale[1] - 0.2158605) < 1e-5 && scale[2] == 0 && scale[3] == 1);
        QCOMPARE(numbers(rough->fields.value("inputs:scale").value).first(), 0.4);
        QCOMPARE(rough->fields.value("inputs:sourceColorSpace").value, QString("\"raw\""));
        QCOMPARE(normal->fields.value("inputs:sourceColorSpace").value, QString("\"raw\""));
        QCOMPARE(numbers(normal->fields.value("inputs:scale").value), QVector<double>({2, 2, 2, 1}));
        QCOMPARE(numbers(normal->fields.value("inputs:bias").value), QVector<double>({-1, -1, -1, 0}));
        for (const Prim *one : {color, normal, rough})
            for (const char *way : {"inputs:wrapS", "inputs:wrapT"})
                QCOMPARE(one->fields.value(way).value, QString("\"repeat\""));
        // Without its colour image it keeps its other maps.
        QVERIFY(!node(7, "Color") && node(7, "Roughness") && node(7, "Surface")->fields.contains("inputs:diffuseColor"));
        QVERIFY(!node(8, "Coordinates"));

        // The images are the ones named, their bytes as they were.
        const QDir folder(QFileInfo(m_lastPath).path() + "/textures");
        QCOMPARE(folder.entryList(QDir::Files).size(), 11);
        QCOMPARE(contents(folder.filePath("oak_one.png")), contents(objects[2].material.texture.image));
        QCOMPARE(contents(folder.filePath("oak_one-2.png")), contents(objects[3].material.texture.image));
        QCOMPARE(contents(folder.filePath("bump.jpg")), contents(objects[3].material.texture.normal));
        QCOMPARE(node(3, "Color")->fields.value("inputs:file").value, QString("@./textures/oak_one-2.png@"));
        const QImage green(folder.filePath("_1_.png"));
        QCOMPARE(green.pixelColor(4, 2), QColor(Qt::green));
        QCOMPARE(QImage(folder.filePath("builtin-wood.png")).convertToFormat(QImage::Format_RGBA8888), sceneimage::load("builtin:wood"));
    }

    void imagesAreNeverWrittenOver() {
        const QString folder = m_dir.filePath("mine");
        QVERIFY(QDir().mkpath(folder + "/textures"));
        QFile mine(folder + "/textures/oak_one.png");
        QVERIFY(mine.open(QIODevice::WriteOnly) && mine.write("my own") == 6);
        mine.close();
        SceneObject wood = objectOf("Wood", "cube");
        wood.material.texture.image = image("a/oak one.png", Qt::red);
        const auto names = [&] { return QDir(folder + "/textures").entryList(QDir::Files); };
        QString detail;
        // Twice, and the second finds what the first wrote.
        for (int i = 0; i < 2; ++i) {
            QVERIFY(writeUsd(numbered({wood}), {}, folder + "/a.usda", &detail));
            QCOMPARE(contents(mine.fileName()), QByteArray("my own"));
            QCOMPARE(names(), QStringList({"oak_one-2.png", "oak_one.png"}));
            QVERIFY(contents(folder + "/a.usda").contains("@./textures/oak_one-2.png@"));
        }
        // One that has changed is another image, and the old file keeps its own.
        const QByteArray before = contents(folder + "/textures/oak_one-2.png");
        wood.material.texture.image = image("a/oak one.png", Qt::yellow);
        QVERIFY(writeUsd(numbered({wood}), {}, folder + "/b.usda", &detail));
        QCOMPARE(contents(folder + "/textures/oak_one-2.png"), before);
        QVERIFY(contents(folder + "/b.usda").contains("@./textures/oak_one-3.png@"));

        // Where there is no room for the folder nothing is written, and why is
        // said.
        const QString full = m_dir.filePath("full");
        QVERIFY(QDir().mkpath(full));
        QFile inTheWay(full + "/textures");
        QVERIFY(inTheWay.open(QIODevice::WriteOnly));
        QVERIFY(!writeUsd(numbered({wood}), {}, full + "/a.usda", &detail));
        QVERIFY2(detail.contains("textures"), qPrintable(detail));
        QVERIFY(!QFileInfo::exists(full + "/a.usda"));
        // One without images makes no folder.
        const QString plain = m_dir.filePath("plain");
        QVERIFY(QDir().mkpath(plain));
        QVERIFY(writeUsd(numbered({objectOf("Plain", "cube")}), {}, plain + "/a.usda", &detail));
        QCOMPARE(QDir(plain).entryList(QDir::AllEntries | QDir::NoDotAndDotDot), QStringList("a.usda"));
    }

    void aUsdzHoldsItAll() {
        const QVector<SceneObject> objects = textured();
        QVERIFY(written(objects));
        const QByteArray beside = contents(m_lastPath);
        QList<QPair<QString, QByteArray>> files;
        QStringList leftOut;
        QVERIFY(packed(objects, &files, &leftOut));
        QVERIFY(leftOut.first().contains("gone.png"));
        QCOMPARE(files.first().second, beside);
        QCOMPARE(files.size(), 12);
        for (const auto &[name, data] : files.mid(1)) {
            QVERIFY2(name.startsWith("textures/"), qPrintable(name));
            QCOMPARE(data, contents(m_dir.filePath(QString::number(m_files - 1)) + '/' + name));
        }
        // Nothing is left beside it, and the same scene is the same file.
        const QByteArray first = contents(m_lastPath);
        QVERIFY(packed(objects, &files));
        QCOMPARE(contents(m_lastPath), first);
        // Whatever the lengths of what is in it, all of it lies even.
        for (int length = 1; length < 70; length += 5) {
            QString detail;
            SceneObject one = objectOf(QString(length, 'n'), "cube");
            one.material.texture.image = "builtin:checker";
            const QString path = m_dir.filePath("even.USDZ");
            QVERIFY(writeUsd(numbered({one}), {}, path, &detail));
            QCOMPARE(unpacked(contents(path), &files), QString());
            QCOMPARE(files.size(), 2);
        }
        QVERIFY(packed({}, &files));
        QCOMPARE(files.size(), 1);
    }

    void aPhotoIsTheRightWayUp() {
        // Taken with the camera on its side: its left is what is up.
        QImage lying(40, 20, QImage::Format_RGB32);
        lying.fill(Qt::black);
        for (int y = 0; y < 20; ++y)
            for (int x = 0; x < 10; ++x)
                lying.setPixelColor(x, y, Qt::white);
        const QString path = m_dir.filePath("photo.jpg");
        QBuffer buffer;
        QVERIFY(buffer.open(QIODevice::WriteOnly) && lying.save(&buffer, "JPG"));
        // Exif's one word for it, "Orientation" 6, after the first two bytes.
        QByteArray bytes = buffer.data();
        bytes.insert(2, QByteArray::fromHex("ffe10022457869660000" "4d4d002a00000008" "0001" "011200030000000100060000" "00000000"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size());
        file.close();
        QVERIFY(QImageReader(path).transformation() != QImageIOHandler::TransformationNone);
        SceneObject wall = objectOf("Wall", "cube");
        wall.material.texture.image = path;
        QVERIFY(written(numbered({wall})));
        const QImage upright(QFileInfo(m_lastPath).path() + "/textures/photo.png");
        QCOMPARE(upright.size(), QSize(20, 40));
        QVERIFY(upright.pixelColor(10, 2).lightness() > 200 && upright.pixelColor(10, 37).lightness() < 50);
    }

    // Lights and cameras.
    QVector<SceneObject> lit() {
        QVector<SceneObject> objects{objectOf("Floor", "plane", {0, 0, 0}, {}, {10, 1, 10}), objectOf("Sun", "sun", {0, 4, 0}, {-50, 20, 0}),
                                     objectOf("Bulb", "point", {1, 3, 0}),                    objectOf("Beam", "spot", {0, 3, 2}, {-90, 0, 0}),
                                     objectOf("Off", "point", {0, 2, 0}),                     objectOf("Eye", "camera", {0, 2, 6}, {-15, 0, 0}),
                                     objectOf("Tall", "camera", {0, 9, 0}, {-90, 0, 0})};
        objects[1].strength = 1.5f, objects[1].color = QColor("#ffcc88");
        objects[2].strength = 4, objects[2].castsShadow = false;
        objects[3].strength = 10, objects[3].spotAngle = 50;
        objects[4].visible = false;
        objects[5].fieldOfView = 40, objects[5].focus = 5, objects[5].blur = 0.02f, objects[5].activeCamera = true;
        objects[6].fieldOfView = 90, objects[6].blur = 0.5f;
        return numbered(objects);
    }

    void lightsShineAsBright() {
        const QVector<SceneObject> objects = lit();
        const auto stage = written(objects);
        QVERIFY(stage);
        const Prim *sun = primOf(*stage, objects[1], "DistantLight"), *bulb = primOf(*stage, objects[2], "SphereLight"),
                   *beam = primOf(*stage, objects[3], "SphereLight"), *off = primOf(*stage, objects[4], "SphereLight");
        QVERIFY(sun && bulb && beam && off);
        const QList<const Prim *> lights{sun, bulb, beam, off};
        for (int row = 1; row <= 4; ++row) {
            const Prim *light = lights[row - 1];
            QVERIFY(apart(worldOf(light), modelOf(objects[row])) < 1e-6f);
            QCOMPARE(light->fields.value("inputs:normalize").value, QString("1"));
            QCOMPARE(float(valueAt(light, "userProperties:omablend:strength")[0]), objects[row].strength);
            // As UsdLux says it: the light a surface facing it gets, which a
            // white one sends on by a pi-th.
            const double intensity = valueAt(light, "inputs:intensity")[0], distance = std::sqrt(10.0);
            const double sent = (light == sun ? intensity : intensity / (4 * distance * distance)) / M_PI;
            QVERIFY(std::abs(sent / objects[row].strength - (light == sun ? 1 : 0.5)) < 1e-5);
        }
        const QVector<double> color = valueAt(sun, "inputs:color");
        QVERIFY(color[0] == 1 && std::abs(color[1] - 0.6038273) < 1e-5 && std::abs(color[2] - 0.2462013) < 1e-5);
        QCOMPARE(valueAt(sun, "inputs:angle")[0], 1.0);
        QVERIFY(std::abs(valueAt(bulb, "inputs:radius")[0] - 0.05) < 1e-6);
        QCOMPARE(bulb->metadata, QStringList("prepend apiSchemas = [\"ShadowAPI\"]"));
        QCOMPARE(bulb->fields.value("inputs:shadow:enable").value, QString("0"));
        QCOMPARE(beam->metadata, QStringList("prepend apiSchemas = [\"ShapingAPI\"]"));
        QCOMPARE(valueAt(beam, "inputs:shaping:cone:angle")[0], 25.0);
        QCOMPARE(valueAt(beam, "inputs:shaping:cone:softness")[0], 0.25);
        QCOMPARE(off->fields.value("visibility").value, QString("\"invisible\""));
        QVERIFY(!bulb->fields.contains("visibility"));
    }

    void camerasSeeTheSame() {
        const QVector<SceneObject> objects = lit();
        for (const float aspect : {16.0f / 9, 0.5f}) {
            m_stage.aspect = aspect;
            const auto stage = written(objects);
            QVERIFY(stage);
            for (int row : {5, 6}) {
                const SceneObject &object = objects[row];
                const Prim *camera = primOf(*stage, object, "Camera");
                QVERIFY(camera && apart(worldOf(camera), modelOf(object)) < 1e-6f);
                const auto value = [&](const char *name) { return valueAt(camera, name)[0]; };
                const double high = value("verticalAperture"), length = value("focalLength");
                QVERIFY(std::abs(value("horizontalAperture") / high - double(aspect)) < 1e-4);
                QVERIFY(std::abs(2 * qRadiansToDegrees(std::atan(high / 2 / length)) - double(object.fieldOfView)) < 1e-3);
                // As wide a lens, the length being in tenths of a unit.
                QVERIFY(std::abs(length / 10 / value("fStop") - double(object.blur)) < 1e-5);
                QVERIFY(std::abs(value("focusDistance") - focusOf(objects, object)) < 1e-4);
                QCOMPARE(value("userProperties:omablend:renders"), row == 5 ? 1.0 : 0.0);
            }
        }
    }

    // OpenUSD's own renderer that follows UsdLux to the letter, and ours, over
    // the same white floor.
    void openUsdLightsItAsWeDo() {
        if (!PathTrace::available())
            QSKIP("Built without the traced render");
        if (QStandardPaths::findExecutable("usdrecord").isEmpty())
            QSKIP("usdrecord isn't installed");
        SceneObject floor = objectOf("Floor", "plane", {}, {}, {16, 1, 16}), eye = objectOf("Eye", "camera", {0, 40, 0}, {-90, 0, 0});
        floor.material.roughness = 1, floor.color = Qt::white;
        eye.fieldOfView = 6;
        const float met = std::sqrt(10.0f);
        const QList<QPair<SceneObject, double>> lights{
            // How much brighter it is there, by what usdexport.h says.
            {objectOf("Sun", "sun", {}, {-90, 0, 0}), 1}, {objectOf("Slanted", "sun", {}, {-40, 70, 0}), 1},
            {objectOf("Lamp", "point", {0, met, 0}), 1},  {objectOf("Low", "point", {0, 2, 0}), 1.75},
            {objectOf("High", "point", {0, 8, 0}), 0.578}, {objectOf("Spot", "spot", {0, met, 0}, {-90, 0, 0}), 1},
        };
        for (auto [light, brighter] : lights) {
            light.color = Qt::white;
            light.strength = light.kind == "sun" ? 0.6f : light.position.y() > 4 ? 5.0f : light.position.y() < 3 ? 0.6f : 1.4f;
            const QVector<SceneObject> objects = numbered({floor, eye, light});
            m_stage.aspect = 1;
            const auto stage = written(objects);
            QVERIFY(stage);
            Environment dark;
            dark.strength = 0;
            PathTrace::Settings settings;
            settings.size = {32, 32}, settings.samples = 64, settings.passes = true, settings.denoise = false;
            const PathTrace::Result ours = PathTrace::render(objects, objects[1], dark, settings);
            QVERIFY2(ours.problem.isEmpty(), qPrintable(ours.problem));

            const QString picture = m_dir.filePath("record.png");
            QProcess record;
            QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
            environment.insert("HDEMBREE_USE_LIGHTING", "1");
            environment.insert("HDEMBREE_USE_FACE_COLORS", "0");
            environment.insert("HDEMBREE_AMBIENT_OCCLUSION_SAMPLES", "0");
            environment.insert("HDEMBREE_SAMPLES_TO_CONVERGENCE", "1024");
            environment.insert("HDEMBREE_RANDOM_NUMBER_SEED", "1");
            environment.insert("QT_QPA_PLATFORM", "offscreen");
            record.setProcessEnvironment(environment);
            record.setProcessChannelMode(QProcess::MergedChannels);
            QFile::remove(picture);
            record.start("usdrecord", {"--disableGpu", "--renderer", "Embree", "--disableCameraLight", "--colorCorrectionMode", "disabled",
                                       "--imageWidth", "32", "--camera", primOf(*stage, objects[1], "Camera")->path, m_lastPath, picture});
            QVERIFY(record.waitForFinished(120000));
            const QImage theirs(picture);
            if (theirs.isNull())
                QSKIP("usdrecord has no Embree here");
            double us = 0, them = 0;
            for (int y = 12; y < 20; ++y)
                for (int x = 12; x < 20; ++x) {
                    us += double(ours.passes.light[(y * 32 + x) * 4]) / 64;
                    them += theirs.pixelColor(x, y).redF() / 64;
                }
            QVERIFY2(std::abs(them / us - brighter) < 0.05 * brighter, qPrintable(QString("%1: %2 here, %3 there").arg(light.name).arg(us).arg(them)));
        }
    }

    // Keys.

    // What moves in every way: a spin of two turns, a chain of parents, a lamp
    // and a camera on them, what comes and goes, and colours of their own.
    QVector<SceneObject> moving() {
        QVector<SceneObject> objects{
            objectOf("Base", "cube", {1, 0, 0}, {0, 10, 0}, {1, 2, 1}),       objectOf("Arm", "cube", {3, 1, 0}, {20, 0, 5}, {1, 1, 1}, 1),
            objectOf("Hand", "sphere", {5, 1, 1}, {0, 0, 40}, {0.5f, 1, 1}, 2), objectOf("Lamp", "spot", {5, 2, 1}, {-90, 0, 0}, {1, 1, 1}, 3),
            objectOf("Eye", "camera", {5, 3, 4}, {-20, 5, 0}, {1, 1, 1}, 1),  objectOf("Table", "cylinder", {-8, 0, 0}),
            objectOf("Cup", "cylinder", {-8, 1, 0.4f}, {0, 33, 0}, {0.1f, 0.1f, 0.1f}, 6), objectOf("Blink", "cube", {0, 9, 0}),
            objectOf("Stays", "cube", {0, 11, 0}, {}, {1, 1, 1}, 8),          objectOf("Painted", "cube", {0, 0, -9}),
            objectOf("Alike", "cube", {3, 0, -9}),                            objectOf("Still", "cube", {7, 7, 7})};
        const auto key = [&](int row, Channel channel, int frame, const QVector3D &value, Ease ease) {
            QVERIFY(setKey(&objects[row].tracks, channel, frame, value, ease));
        };
        key(0, Channel::Position, 3, {1, 0, 0}, Ease::Smooth), key(0, Channel::Position, 20, {4, 3, -2}, Ease::Linear);
        key(0, Channel::Rotation, 1, {0, 10, 0}, Ease::Smooth), key(0, Channel::Rotation, 30, {0, 730, 0}, Ease::Smooth);
        key(1, Channel::Rotation, 5, {20, 0, 5}, Ease::Linear), key(1, Channel::Rotation, 25, {-200, 90, 170}, Ease::Linear);
        key(2, Channel::Scale, 4, {0.5f, 1, 1}, Ease::Constant), key(2, Channel::Scale, 9, {2, 1, 1}, Ease::Linear), key(2, Channel::Scale, 14, {0, 1, 1}, Ease::Linear);
        key(3, Channel::Strength, 3, {1, 0, 0}, Ease::Linear), key(3, Channel::Strength, 13, {11, 0, 0}, Ease::Linear);
        key(3, Channel::Color, 3, {1, 1, 1}, Ease::Linear), key(3, Channel::Color, 13, {1, 0, 0}, Ease::Linear);
        key(4, Channel::FieldOfView, 3, {50, 0, 0}, Ease::Linear), key(4, Channel::FieldOfView, 23, {20, 0, 0}, Ease::Linear);
        key(4, Channel::Blur, 10, {0, 0, 0}, Ease::Linear), key(4, Channel::Blur, 20, {0.5f, 0, 0}, Ease::Linear);
        key(5, Channel::Rotation, 3, {0, 0, 0}, Ease::Linear), key(5, Channel::Rotation, 30, {0, 360, 0}, Ease::Linear);
        key(5, Channel::Position, 3, {-8, 0, 0}, Ease::Smooth), key(5, Channel::Position, 30, {-20, 4, 0}, Ease::Smooth);
        for (int frame : {3, 12, 20})
            key(7, Channel::Visible, frame, {frame == 12 ? 0.0f : 1.0f, 0, 0}, Ease::Constant);
        key(9, Channel::Color, 3, {1, 1, 1}, Ease::Linear), key(9, Channel::Color, 30, {0, 0.5f, 1}, Ease::Linear);
        key(9, Channel::Emission, 10, {0, 0, 0}, Ease::Linear), key(9, Channel::Emission, 20, {4, 0, 0}, Ease::Linear);
        key(9, Channel::Roughness, 3, {0.1f, 0, 0}, Ease::Linear), key(9, Channel::Roughness, 8, {0.9f, 0, 0}, Ease::Linear);
        objects[9].material.texture.image = "builtin:wood";
        objects[9].materialId = objects[10].materialId = "shared";
        objects[10].material = objects[9].material;
        m_stage.timing = {3, 30, 25};
        return numbered(objects);
    }

    static QString leafType(const SceneObject &object) {
        return object.hasMesh() ? "Mesh" : object.isCamera() ? "Camera" : object.kind == "sun" ? "DistantLight" : "SphereLight";
    }
    static SceneObject at(SceneObject object, const Pose &pose) {
        setPose(&object, pose);
        return object;
    }

    void whatMovesIsRightAtEveryFrame() {
        const QVector<SceneObject> objects = moving();
        const auto stage = written(objects);
        QVERIFY(stage);
        for (const char *said : {"startTimeCode = 3", "endTimeCode = 30", "timeCodesPerSecond = 25", "framesPerSecond = 25"})
            QVERIFY2(stage->metadata.contains(said), said);
        for (int row = 0; row < objects.size(); ++row) {
            const Prim *leaf = primOf(*stage, objects[row], leafType(objects[row]));
            QVERIFY(leaf);
            QVERIFY(apart(worldOf(leaf), modelOf(objects[row])) < 1e-5f);
            for (int half = 6; half <= 60; ++half) {
                const double time = half / 2.0;
                if ((row == 2 || row == 3) && time == 8.5)
                    continue; // It jumps there, and what hangs from it too.
                const SceneObject shown = at(objects[row], shownPoses(objects, time)[row]);
                const float off = apart(worldOf(leaf, time), modelOf(shown));
                // Between frames USD goes the straight way, which is near by.
                QVERIFY2(off < (half % 2 ? 0.12f : 4e-5f), qPrintable(QString("%1 at %2 by %3").arg(shown.name).arg(time).arg(off)));
                if (half % 2)
                    continue;
                if (!shown.isCamera())
                    QCOMPARE(leaf->fields.contains("visibility.timeSamples") ? valueAt(leaf, "visibility", time)[0] == 1 : true, shown.visible);
                const auto near = [&](const Prim *prim, const char *name, const QVector3D &wanted, int count) {
                    const QVector<double> values = valueAt(prim, name, time);
                    for (int i = 0; i < count; ++i)
                        if (std::abs(values.value(i, qQNaN()) - double(wanted[i])) > 1e-4 * std::max(1.0, std::abs(double(wanted[i]))))
                            return false;
                    return values.size() >= count;
                };
                const auto linear = [&](const QColor &color) {
                    const auto one = [](double c) { return float(c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4)); };
                    return QVector3D(one(color.redF()), one(color.greenF()), one(color.blueF()));
                };
                if (shown.isLight()) {
                    QVERIFY(near(leaf, "inputs:color", linear(shown.color), 3));
                    QVERIFY(near(leaf, "inputs:intensity", {float(20 * M_PI) * shown.strength, 0, 0}, 1));
                }
                if (shown.isCamera()) {
                    const double length = valueAt(leaf, "focalLength", time)[0], high = valueAt(leaf, "verticalAperture")[0];
                    QVERIFY(std::abs(2 * qRadiansToDegrees(std::atan(high / 2 / length)) - double(shown.fieldOfView)) < 1e-2);
                    const double stop = valueAt(leaf, "fStop", time)[0];
                    QVERIFY(shown.blur > 0 ? std::abs(length / 10 / stop - double(shown.blur)) < 1e-4 : stop == 0);
                    const QVector<SceneObject> then = shownScene(objects, time);
                    if (shown.blur > 0)
                        QVERIFY(near(leaf, "focusDistance", {float(focusOf(then, then[row])), 0, 0}, 1));
                }
                if (row == 9) {
                    const Prim *material = stage->at(target(leaf->fields.value("material:binding").value));
                    QVERIFY(near(material->child("Color"), "inputs:scale", linear(shown.color), 3));
                    QVERIFY(near(material->child("Roughness"), "inputs:scale", QVector3D(1, 1, 1) * shown.material.roughness, 3));
                    QVERIFY(near(material->child("Glow"), "inputs:scale", linear(shown.color) * shown.material.emission, 3));
                }
            }
        }
        // One that shares the painted one's material doesn't change with it.
        QVERIFY(primOf(*stage, objects[9], "Mesh")->fields.value("material:binding").value
                != primOf(*stage, objects[10], "Mesh")->fields.value("material:binding").value);
        // Only what changes has samples, and one carried along stays put.
        const auto samples = [&](int row) {
            QStringList names;
            for (const Prim *prim : {primOf(*stage, objects[row]), primOf(*stage, objects[row], leafType(objects[row]))})
                for (auto field = prim->fields.cbegin(); field != prim->fields.cend(); ++field)
                    if (field.key().endsWith(".timeSamples"))
                        names << field.key().section(':', -1).chopped(12);
            names.sort();
            return names;
        };
        QCOMPARE(samples(6), QStringList());
        QCOMPARE(samples(8), QStringList());
        QCOMPARE(samples(11), QStringList());
        QCOMPARE(samples(5), QStringList({"rotateZXY", "translate"}));
        QCOMPARE(samples(7), QStringList("visibility"));
        QCOMPARE(primOf(*stage, objects[7], "Mesh")->fields.value("visibility.timeSamples").value,
                 QString("{ 3: \"inherited\", 11: \"inherited\", 12: \"invisible\", 19: \"invisible\", 20: \"inherited\", 30: \"inherited\" }"));
        // The spin is two whole turns, as keyed.
        QVERIFY(valueAt(primOf(*stage, objects[0]), "xformOp:rotateZXY", 30)[1] > 729);

        // Nothing moves, and there are no times at all.
        const auto still = written(lit());
        QVERIFY(still);
        QVERIFY(std::none_of(still->metadata.cbegin(), still->metadata.cend(), [](const QString &said) { return said.contains("TimeCode"); }));
    }

    // A formula lights one of two alike, from no glow at all.
    void formulasChangeMaterialsToo() {
        QVector<SceneObject> objects{objectOf("Dark", "cube"), objectOf("Lit", "cube", {3, 0, 0})};
        for (SceneObject &object : objects)
            object.materialId = "shared";
        RigDrive drive;
        QString why;
        drive.target.channel = Channel::Emission;
        drive.text = "frame / 10";
        QVERIFY2(Formula::read(drive.text, &drive.formula, &why), qPrintable(why));
        objects[1].rig.drives << drive;
        const auto stage = written(numbered(objects));
        QVERIFY(stage);
        const QVector<const Prim *> materials = stage->all("Shader");
        QCOMPARE(materials.size(), 2);
        int glowing = 0;
        for (const Prim *shader : materials)
            glowing += shader->fields.contains("inputs:emissiveColor.timeSamples");
        QCOMPARE(glowing, 1);
    }

    void familiesMoveAsOne() {
        // Many made-up families, five deep, everything keyed anyhow.
        QRandomGenerator random(11);
        const auto among = [&](float low, float high) { return low + float(random.generateDouble()) * (high - low); };
        QVector<SceneObject> objects;
        for (int i = 0; i < 100; ++i) {
            objects << objectOf("Part", i % 7 == 6 ? "point" : "cube", {among(-9, 9), among(-9, 9), among(-9, 9)},
                                {among(-180, 180), among(-180, 180), among(-180, 180)}, i % 7 == 6 ? QVector3D(1, 1, 1) : QVector3D(among(0.2f, 3), among(0.2f, 3), -among(0.2f, 3)),
                                i % 5 ? i : 0);
            for (Channel channel : {Channel::Position, Channel::Rotation, Channel::Scale})
                if (random.bounded(2) && (channel != Channel::Scale || i % 7 != 6))
                    for (int k = 0; k < 3; ++k) {
                        const float most = channel == Channel::Rotation ? 400.0f : 9.0f;
                        const QVector3D value = channel == Channel::Scale ? QVector3D(among(0.2f, 3), among(0.2f, 3), among(0.2f, 3))
                                                                          : QVector3D(among(-most, most), among(-most, most), among(-most, most));
                        QVERIFY(setKey(&objects.last().tracks, channel, random.bounded(1, 13), value, Ease::Kind(random.bounded(3))));
                    }
        }
        objects = numbered(objects);
        m_stage.timing = {1, 12, 24};
        const auto stage = written(objects);
        QVERIFY(stage);
        for (int frame = 1; frame <= 12; ++frame) {
            const QVector<Pose> poses = shownPoses(objects, frame);
            for (int row = 0; row < objects.size(); ++row) {
                const float off = apart(worldOf(primOf(*stage, objects[row], leafType(objects[row])), frame), modelOf(at(objects[row], poses[row])));
                QVERIFY2(off < 1e-4f, qPrintable(QString("%1 at %2 by %3").arg(row).arg(frame).arg(off)));
            }
        }
    }

    void blenderMovesAndLightsIt() {
        if (QStandardPaths::findExecutable("blender").isEmpty())
            QSKIP("Blender isn't installed");
        const QMatrix4x4 upright(1, 0, 0, 0, 0, 0, -1, 0, 0, 1, 0, 0, 0, 0, 0, 1);
        const auto check = [&](const QVector<SceneObject> &objects) {
            QVERIFY(written(objects));
            const QJsonObject said = blenderSays(), frames = said.value("frames").toObject();
            const bool moves = isAnimated(objects);
            if (moves)
                QCOMPARE(frames.size(), m_stage.timing.last - m_stage.timing.first + 1);
            for (int frame = moves ? m_stage.timing.first : 1; frame <= (moves ? m_stage.timing.last : 1); ++frame) {
                const QJsonObject things = (moves ? frames.value(QString::number(frame)) : *frames.constBegin()).toObject();
                const QVector<SceneObject> shown = shownScene(objects, frame);
                const QVector<Pose> poses = shownPoses(objects, frame);
                for (int row = 0; row < objects.size(); ++row) {
                    const SceneObject object = at(objects[row], poses[row]);
                    const QByteArray named = QString("%1 at %2").arg(object.name).arg(frame).toUtf8();
                    const char *who = named.constData();
                    const QJsonObject got = things.value(object.key).toObject();
                    QVERIFY2(!got.isEmpty(), who);
                    QMatrix4x4 world, wanted = upright * modelOf(object);
                    for (int i = 0; i < 16; ++i)
                        world(i / 4, i % 4) = float(got.value("world")[i / 4][i % 4].toDouble(qQNaN()));
                    // A scale of nothing loses its turn on the way.
                    if (object.scale.x() != 0)
                        QVERIFY2(apart(world, wanted) < 1e-3f, who);
                    const auto is = [&](const char *name, double value) {
                        return std::abs(got.value(QLatin1String(name)).toDouble(qQNaN()) - value) < 1e-3 * std::max(1.0, std::abs(value));
                    };
                    if (object.isLight()) {
                        const bool sun = object.kind == "sun";
                        QCOMPARE(got.value("type").toString(), QString(sun ? "SUN" : object.kind == "spot" ? "SPOT" : "POINT"));
                        // Watts: a lamp's are pi for each of ours over 4d². A
                        // sun Blender takes for four times as bright as UsdLux
                        // says; should that change, this is where it shows.
                        // Its keys Blender doesn't read, nor those of materials
                        // and of what is hidden.
                        if (object.tracks.isEmpty())
                            QVERIFY2(is("energy", (sun ? 4 * M_PI : 20 * M_PI * M_PI) * double(object.strength)), who);
                        if (object.kind == "spot")
                            QVERIFY2(is("angle", qDegreesToRadians(double(object.spotAngle))) && is("blend", 0.25), who);
                    }
                    if (object.isCamera()) {
                        // Its film is as wide as the picture's longer side.
                        const double lens = got.value("lens").toDouble(), film = got.value("film").toDouble();
                        const double high = got.value("fit").toString() == "VERTICAL" ? film : film / double(m_stage.aspect);
                        const double sees = 2 * qRadiansToDegrees(std::atan(high / 2 / lens));
                        QVERIFY2(std::abs(sees - double(object.fieldOfView)) < 1e-2, qPrintable(named + QString(" sees %1").arg(sees).toUtf8()));
                        QCOMPARE(got.value("blurs").toBool(), object.blur > 0);
                        if (object.blur > 0) {
                            QVERIFY2(is("focus", focusOf(shown, shown[row])), who);
                            QVERIFY2(std::abs(lens / 1000 / got.value("stop").toDouble() - double(object.blur)) < 1e-3, who);
                        }
                    }
                }
            }
        };
        QVector<SceneObject> objects = lit();
        objects[4].visible = true; // It passes over what is hidden.
        for (const float aspect : {16.0f / 9, 0.5f}) {
            m_stage.aspect = aspect;
            check(objects);
        }
        m_stage = {};
        check(moving());
    }

    // What bends in every way: an arm that bones bend, on a cart that is stretched
    // and drives off, moved by itself too; a face with a shape and a child, that
    // turns and grows; two that share its mesh and don't bend; and a cloth.
    QVector<SceneObject> bending() {
        QByteArray ops = R"([{'op': 'scene', 'first': 3, 'last': 20, 'fps': 25},
            {'op': 'add', 'kind': 'cube', 'name': 'Cart', 'position': [0, 0.2, 0], 'rotation': [0, 25, 0], 'scale': [2, 0.4, 1]},
            {'op': 'add', 'kind': 'cylinder', 'name': 'Arm', 'position': [0.3, 1.4, 0], 'rotation': [0, 25, 0], 'scale': [0.3, 2, 0.4],
             'modifiers': [{'type': 'subdivision', 'levels': 1}]},
            {'op': 'skeleton', 'bones': [{'name': 'Upper', 'head': [0.3, 0.4, 0], 'tail': [0.3, 1.4, 0]},
             {'name': 'Lower', 'parent': 'Upper', 'tail': [0.3, 2.4, 0]}]},
            {'op': 'skin', 'object': 'Arm', 'root': 'Upper'},
            {'op': 'parent', 'object': 'Arm', 'parent': 'Cart'}, {'op': 'parent', 'object': 'Upper', 'parent': 'Cart'},
            {'op': 'key', 'object': 'Cart', 'channel': 'position', 'keys': [{'frame': 3, 'value': [0, 0.2, 0]}, {'frame': 18, 'value': [4, 1.2, -2]}]},
            {'op': 'key', 'object': 'Cart', 'channel': 'rotation', 'keys': [{'frame': 3, 'value': [0, 25, 0]}, {'frame': 18, 'value': [15, 160, 0]}]},
            {'op': 'key', 'object': 'Arm', 'channel': 'scale', 'keys': [{'frame': 8, 'value': [0.3, 2, 0.4]}, {'frame': 14, 'value': [0.5, 1.5, 0.4]}]},
            {'op': 'pose', 'frame': 5, 'bones': {'Lower': {'turn': [0, 0, 0]}}},
            {'op': 'pose', 'frame': 12, 'bones': {'Lower': {'turn': [70, 20, 10]}}},
            {'op': 'add', 'kind': 'sphere', 'name': 'Face', 'position': [-3, 1, 0], 'rotation': [10, 0, 30], 'scale': [1, 1.5, 0.8]},
            {'op': 'sculpt', 'object': 'Face', 'shape': 'smile', 'strokes': [{'brush': 'grab', 'at': ['front', 0, 0], 'radius': 0.4, 'move': [0.1, 0.3, 0.2]}]},
            {'op': 'key', 'object': 'Face', 'channel': 'shape.smile', 'keys': [{'frame': 6, 'value': 0}, {'frame': 12, 'value': 1}, {'frame': 15, 'value': 1}]},
            {'op': 'key', 'object': 'Face', 'channel': 'rotation', 'keys': [{'frame': 3, 'value': [10, 0, 30]}, {'frame': 20, 'value': [10, 90, 30]}]},
            {'op': 'key', 'object': 'Face', 'channel': 'scale', 'keys': [{'frame': 3, 'value': [1, 1.5, 0.8]}, {'frame': 20, 'value': [2, 1, 1]}]},
            {'op': 'add', 'kind': 'cube', 'name': 'Hat', 'position': [-3, 2, 0], 'scale': 0.3, 'parent': 'Face'},
            {'op': 'add', 'kind': 'plane', 'name': 'Flag', 'position': [0.5, 5, 3], 'rotation': [90, 0, 0]},
            {'op': 'cloth', 'object': 'Flag', 'detail': 8, 'pins': [[[0, 4.5, 3], [0, 5.5, 3]]], 'wind': [6, 0, 2]}])";
        Backend backend;
        QJsonArray results;
        QString why;
        int failedAt = 0;
        if (!applyOps(backend, QJsonDocument::fromJson(ops.replace('\'', '"')).array(), &results, &why, &failedAt))
            qFatal("%d: %s", failedAt, qPrintable(why));
        QVector<SceneObject> objects = backend.storedObjects();
        const auto face = std::find_if(objects.cbegin(), objects.cend(), [](const SceneObject &one) { return one.name == "Face"; });
        for (const char *name : {"Mask", "Twin"}) {
            SceneObject alike = *face;
            alike.name = name;
            alike.key = name;
            alike.id = 1000 + int(objects.size());
            alike.position += QVector3D(0, 0, float(objects.size()));
            alike.tracks.clear();
            objects << alike;
        }
        m_stage.timing = backend.timing();
        return objects;
    }

    void whatBendsIsRightAtEveryFrame() {
        const QVector<SceneObject> objects = bending();
        QStringList leftOut;
        const auto stage = written(objects, &leftOut);
        QVERIFY(stage);
        QCOMPARE(leftOut, QStringList("Points for every frame, as cloth has another shape in each: \"Flag\"."));
        QStringList bent, followed;
        for (int row = 0; row < objects.size(); ++row) {
            if (!objects[row].hasMesh())
                continue;
            const QByteArray name = objects[row].name.toUtf8();
            const Prim *leaf = primOf(*stage, objects[row], "Mesh");
            QVERIFY(leaf);
            const QHash<QString, Field> fields = meshFields(*stage, *leaf);
            const auto points = listsOf(*leaf, "points"), normals = listsOf(*leaf, "normals");
            if (!points.isEmpty())
                bent << objects[row].name;
            const QVector<double> pointsRest = numbers(fields.value("points").value), normalsRest = numbers(fields.value("normals").value);
            const QString on = fields.value("normals").metadata.value(0);
            const bool follows = leaf->fields.contains("skel:skeleton");
            if (follows)
                followed << objects[row].name;
            // At rest it is as it is stored, whatever it does later.
            const PolyMesh rest = evaluatedMesh(objects[row]);
            QCOMPARE(pointsRest.size(), rest.vertices.size() * 3);
            for (qsizetype i = 0; i < pointsRest.size(); ++i)
                QCOMPARE(float(pointsRest[i]), rest.vertices[i / 3][int(i % 3)]);
            for (int frame = m_stage.timing.first; frame <= m_stage.timing.last; ++frame) {
                const SceneObject shown = shownScene(objects, frame)[row];
                const PolyMesh mesh = evaluatedMesh(shown);
                const QMatrix4x4 theirs = worldOf(leaf, frame), ours = objectTransform(shown);
                const QVector<double> at = listAt(points, pointsRest, frame), ways = listAt(normals, normalsRest, frame);
                float most = 0;
                if (follows) {
                    // Only what bones move is where they are, whatever its prim says.
                    const QVector<QVector3D> there = pointsBySkeleton(*stage, *leaf, frame);
                    const QMatrix4x4 space = leaf->fields.contains("primvars:skel:jointIndices") ? QMatrix4x4() : theirs;
                    QCOMPARE(there.size(), mesh.vertices.size());
                    for (qsizetype i = 0; i < there.size(); ++i)
                        most = std::max(most, (space.map(there[i]) - ours.map(mesh.vertices[i])).length());
                    QVERIFY2(most < 2e-5f, qPrintable(QString("%1 at %2 by %3").arg(objects[row].name).arg(frame).arg(most)));
                    continue;
                }
                for (qsizetype i = 0; i < mesh.vertices.size(); ++i)
                    most = std::max(most, (theirs.map(QVector3D(float(at[3 * i]), float(at[3 * i + 1]), float(at[3 * i + 2]))) - ours.map(mesh.vertices[i])).length());
                QVERIFY2(most < 2e-5f, qPrintable(QString("%1 at %2 by %3").arg(objects[row].name).arg(frame).arg(most)));
                const auto drawn = cornerNormals(mesh, drawnShading(shown));
                most = 0;
                qsizetype corner = 0;
                for (qsizetype f = 0; f < drawn.size(); ++f)
                    for (qsizetype c = 0; c < drawn[f].size(); ++c, ++corner) {
                        const qsizetype i = 3 * (on.contains("uniform") ? f : on.contains("vertex") ? mesh.faces[f][c] : corner);
                        most = std::max(most, (QVector3D(float(ways[i]), float(ways[i + 1]), float(ways[i + 2])) - drawn[f][c].normalized()).length());
                    }
                QVERIFY2(most < 1e-5f, qPrintable(QString("%1's normals at %2 by %3").arg(objects[row].name).arg(frame).arg(most)));
            }
        }
        QCOMPARE(bent, QStringList({"Flag"}));
        QCOMPARE(followed, QStringList({"Arm", "Face", "Mask", "Twin"}));
        // Nothing is said twice of a while in which it stands still.
        const Prim *face = primOf(*stage, objects[int(std::find_if(objects.cbegin(), objects.cend(), [](const SceneObject &one) { return one.name == "Face"; }) - objects.cbegin())], "Mesh");
        const Prim *motion = stage->at(face->parent->path + "/Skeleton/Motion");
        QVERIFY(motion);
        QCOMPARE(listsOf(*motion, "blendShapeWeights").keys(), QList<int>({3, 6, 7, 8, 9, 10, 11, 12, 20}));

        // With room for none of the frames it writes the very same.
        QByteArray once, again;
        QVERIFY(sendUsda([&](QByteArrayView piece) { return once += piece, true; }, objects, m_stage));
        UsdStage tight = m_stage;
        tight.held = 0;
        QVERIFY(sendUsda([&](QByteArrayView piece) { return again += piece, true; }, objects, tight));
        QVERIFY(once == again);
    }

    // Two sides that fold at a sharp edge: flat they have a normal for each face
    // and for each point, and folded for neither alone.
    void normalsAreSaidTheSameWayThroughout() {
        SceneObject wing = objectOf("Wing", "mesh");
        wing.mesh.vertices = {{0, 0, 0}, {1, 0, 0}, {1, 0, 1}, {0, 0, 1}, {-1, 0, 0}, {-1, 0, 1}, {2, 0, 0}, {2, 0, 1}};
        wing.mesh.faces = {{0, 3, 2, 1}, {4, 5, 3, 0}, {1, 2, 7, 6}};
        wing.mesh.shapes << ShapeKey{"cloth 5", {4, 5, 6, 7}, {{0.8f, 1, 0}, {0.8f, 1, 0}, {0, 0.1f, 0}, {0, 0.1f, 0}}};
        Track fold{Channel::Shape, {{1, {0, 0, 0}, Ease::Linear}, {5, {1, 0, 0}, Ease::Linear}}};
        fold.number = "cloth 5";
        wing.tracks << fold;
        m_stage.timing = {1, 5, 24};
        const QVector<SceneObject> objects = numbered({wing});
        const auto stage = written(objects);
        QVERIFY(stage);
        const Prim *mesh = primOf(*stage, objects[0], "Mesh");
        QCOMPARE(mesh->fields.value("normals").metadata, QStringList("interpolation = \"faceVarying\""));
        QCOMPARE(listsOf(*mesh, "normals").size(), 5);
        QCOMPARE(numbers(mesh->fields.value("normals").value).size(), 36);
    }

    // Two meshes on one skeleton: one that keeps its volume and has shapes too,
    // and one with points that no bone holds, which moves by itself. A bone in
    // the middle is stretched one way, and an eye hangs from the last.
    QVector<SceneObject> character() {
        QByteArray ops = R"([{'op': 'scene', 'first': 1, 'last': 16, 'fps': 24},
            {'op': 'add', 'kind': 'cylinder', 'name': 'Body', 'position': [0, 1.5, 0], 'scale': [0.4, 3, 0.6], 'modifiers': [{'type': 'subdivision', 'levels': 1}]},
            {'op': 'add', 'kind': 'cylinder', 'name': 'Sleeve', 'position': [0, 2, 0], 'scale': [0.8, 2, 0.8], 'parent': 'Body'},
            {'op': 'skeleton', 'bones': [{'name': 'Hip.L', 'head': [0, 0, 0], 'tail': [0, 1, 0]},
             {'name': 'Mid', 'parent': 'Hip.L', 'tail': [0, 2, 0]}, {'name': 'Top', 'parent': 'Mid', 'tail': [0, 3, 0]}]},
            {'op': 'remesh', 'object': 'Body', 'size': 0.15}, {'op': 'skin', 'object': 'Body', 'root': 'Hip.L', 'method': 'volume'}, {'op': 'skin', 'object': 'Sleeve', 'root': 'Mid'},
            {'op': 'sculpt', 'object': 'Body', 'shape': 'big belly', 'strokes': [{'brush': 'grab', 'at': ['front', 0, 0], 'radius': 0.6, 'move': [0, 0, 0.4]}]},
            {'op': 'key', 'object': 'Body', 'channel': 'shape.big belly', 'keys': [{'frame': 1, 'value': 0.25}, {'frame': 9, 'value': 1}]},
            {'op': 'add', 'kind': 'sphere', 'name': 'Eye', 'position': [0, 2.8, 0.4], 'scale': 0.2, 'parent': 'Top'},
            {'op': 'add', 'kind': 'sphere', 'name': 'Badge', 'position': [0.5, 1, 0.4], 'scale': 0.1, 'parent': 'Body'},
            {'op': 'pose', 'frame': 1, 'bones': {'Hip.L': {'turn': [0, 0, 0]}, 'Mid': {'turn': [0, 0, 0]}, 'Top': {'turn': [0, 0, 0]}}},
            {'op': 'pose', 'frame': 8, 'bones': {'Hip.L': {'turn': [10, 30, 0]}, 'Mid': {'turn': [30, 80, 0]}, 'Top': {'turn': [40, 60, 20]}}},
            {'op': 'key', 'object': 'Hip.L', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 0, 0]}, {'frame': 16, 'value': [1, 0.5, 2]}]},
            {'op': 'key', 'object': 'Sleeve', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 2, 0]}, {'frame': 16, 'value': [2, 2, 0]}]}])";
        Backend backend;
        QJsonArray results;
        QString why;
        int failedAt = 0;
        if (!applyOps(backend, QJsonDocument::fromJson(ops.replace('\'', '"')).array(), &results, &why, &failedAt))
            qFatal("%d: %s", failedAt, qPrintable(why));
        QVector<SceneObject> objects = backend.storedObjects();
        for (SceneObject &object : objects) {
            if (object.name == "Mid")
                object.tracks << Track{Channel::Scale, {{4, {1, 1, 1}, Ease::Linear}, {12, {1.5f, 1, 0.8f}, Ease::Linear}}};
            if (object.name == "Sleeve")
                for (Attribute &one : object.mesh.attributes)
                    if (one.name.startsWith(weightPrefix))
                        for (qsizetype p = 0; p < one.values.size(); p += 3)
                            one.values[p] = 0;
        }
        m_stage.timing = backend.timing();
        return objects;
    }

    void bonesGoAlong() {
        const QVector<SceneObject> objects = character();
        QStringList leftOut;
        const auto stage = written(objects, &leftOut);
        QVERIFY(stage);
        QCOMPARE(leftOut.size(), 1);
        QVERIFY2(leftOut[0].startsWith("These keep their volume where they bend") && leftOut[0].endsWith(": \"Body\"."), qPrintable(leftOut[0]));
        const auto skeletons = stage->all("Skeleton"), roots = stage->all("SkelRoot");
        QCOMPARE(skeletons.size(), 1);
        QCOMPARE(roots.size(), 1);
        // What hangs from a bone stretched one way would be sheared in USD, so it
        // hangs from none there; the bone it had is told beside it.
        QCOMPARE(skeletons[0]->fields.value("joints").value, QString("[\"Sleeve\", \"Hip_L\", \"Hip_L/Mid\", \"Top\"]"));
        QCOMPARE(skeletons[0]->fields.value("userProperties:omablend:names").value, QString("[\"Sleeve\", \"Hip.L\", \"Mid\", \"Top\"]"));
        QVERIFY(skeletons[0]->fields.contains("userProperties:omablend:parents"));
        for (int row = 0; row < objects.size(); ++row) {
            if (!objects[row].hasMesh())
                continue;
            const Prim *leaf = primOf(*stage, objects[row], "Mesh");
            QVERIFY(leaf);
            const bool follows = objects[row].hasSkin();
            QCOMPARE(leaf->path.startsWith(roots[0]->path + '/'), follows);
            QCOMPARE(leaf->fields.contains("skel:skeleton"), follows);
            for (int frame = 1; frame <= 16; ++frame) {
                const SceneObject shown = shownScene(objects, frame)[row];
                const PolyMesh mesh = evaluatedMesh(shown);
                QVector<QVector3D> there = follows ? pointsBySkeleton(*stage, *leaf, frame) : mesh.vertices;
                QCOMPARE(there.size(), mesh.vertices.size());
                float most = 0;
                for (qsizetype i = 0; i < there.size(); ++i)
                    most = std::max(most, ((follows ? there[i] : worldOf(leaf, frame).map(there[i])) - objectTransform(shown).map(mesh.vertices[i])).length());
                // USD has the sizes of joints as halves, three digits and a bit,
                // and Mid is stretched after frame 4.
                QVERIFY2(most < (frame > 4 ? 2e-3f : 2e-5f), qPrintable(QString("%1 at %2 by %3").arg(objects[row].name).arg(frame).arg(most)));
            }
        }
        // It moves once, by its bones, and not by its prim as well.
        for (const Prim *prim : stage->prims)
            if (prim->type == "Xform" && prim->path.startsWith(roots[0]->path))
                for (auto field = prim->fields.cbegin(); field != prim->fields.cend(); ++field)
                    QVERIFY2(!field.key().endsWith(".timeSamples"), qPrintable(prim->path));
    }

    // What makes points out of the bent mesh makes others than bending those it
    // makes of the straight one; a little is told, and more goes by points.
    void whatBonesCantTellGoesByPoints() {
        QVector<SceneObject> objects = character();
        SceneObject &sleeve = *std::find_if(objects.begin(), objects.end(), [](const SceneObject &one) { return one.name == "Sleeve"; });
        Modifier thick;
        thick.type = Modifier::Solidify;
        thick.thickness = 0.6f;
        sleeve.modifiers << thick;
        QStringList leftOut;
        const auto stage = written(objects, &leftOut);
        QVERIFY(stage);
        QVERIFY2(leftOut.contains("Points for every frame and neither bones nor shapes, as the modifiers after those would come out visibly different: \"Sleeve\"."), qPrintable(leftOut.join('\n')));
        const Prim *leaf = primOf(*stage, sleeve, "Mesh");
        QVERIFY(leaf->fields.contains("points.timeSamples") && !leaf->fields.contains("skel:skeleton"));
        QCOMPARE(stage->all("Skeleton").size(), 1);
    }

    // A cut that goes through what bends makes other faces of it as it goes.
    void whatIsMadeAnewStaysAtRest() {
        QVector<SceneObject> objects{objectOf("Dough", "cube"), objectOf("Knife", "cube", {0.9f, 0.2f, 0.1f}), objectOf("Plain", "cube", {4, 0, 0})};
        objects = numbered(objects);
        for (int row : {0, 2}) {
            objects[row].mesh.shapes << ShapeKey{"cloth 10", {0}, {{-0.2f, -0.2f, -0.2f}}};
            Track swell{Channel::Shape, {{1, {0, 0, 0}, Ease::Linear}, {10, {1, 0, 0}, Ease::Linear}}};
            swell.number = "cloth 10";
            objects[row].tracks << swell;
        }
        Modifier cut;
        cut.type = Modifier::Boolean;
        cut.with = objects[1].key;
        objects[0].modifiers << cut;
        objects[1].tracks << Track{Channel::Position, {{1, {0.9f, 0.2f, 0.1f}, Ease::Linear}, {10, {3, 0, 0}, Ease::Linear}}};
        settleCuts(&objects);
        m_stage.timing = {1, 10, 24};
        QStringList leftOut;
        const auto stage = written(objects, &leftOut);
        QVERIFY(stage);
        QCOMPARE(leftOut, QStringList({"Points for every frame, as cloth has another shape in each: \"Plain\".",
                                       "Meshes that bend and don't have the same faces at every frame keep those they have at rest, and only bones and shapes bend them: \"Dough\"."}));
        const Prim *dough = primOf(*stage, objects[0], "Mesh"), *plain = primOf(*stage, objects[2], "Mesh");
        QVERIFY(!dough->fields.contains("points.timeSamples") && !dough->fields.contains("extent.timeSamples") && !dough->fields.contains("normals.timeSamples"));
        QCOMPARE(numbers(dough->fields.value("points").value).size(), evaluatedMesh(objects[0]).vertices.size() * 3);
        QVERIFY(plain->fields.contains("points.timeSamples"));
    }

    void blenderBendsIt_data() {
        QTest::addColumn<bool>("both");
        QTest::newRow("in every way") << false;
        QTest::newRow("a character") << true;
    }
    void blenderBendsIt() {
        QFETCH(bool, both);
        if (QStandardPaths::findExecutable("blender").isEmpty())
            QSKIP("Blender isn't installed");
        QVector<SceneObject> objects = both ? character() : bending();
        // Its import has them all bend the linear way.
        for (SceneObject &object : objects)
            for (Modifier &one : object.modifiers)
                one.method = SkinMethod::Linear;
        QVERIFY(written(objects));
        const QJsonObject said = blenderSays(), frames = said.value("frames").toObject();
        QCOMPARE(frames.size(), m_stage.timing.last - m_stage.timing.first + 1);
        QCOMPARE(said.value("bones").toArray(), both ? QJsonArray({"Hip_L", "Mid", "Sleeve", "Top"}) : QJsonArray({"Lower", "Still", "Still", "Still", "Upper"}));
        for (int frame = m_stage.timing.first; frame <= m_stage.timing.last; ++frame) {
            const QJsonObject things = frames.value(QString::number(frame)).toObject();
            const QVector<SceneObject> shown = shownScene(objects, frame);
            for (const SceneObject &object : shown) {
                if (!object.hasMesh())
                    continue;
                const PolyMesh mesh = evaluatedMesh(object);
                const QMatrix4x4 place = objectTransform(object);
                const QJsonObject got = things.value(object.key).toObject();
                const QJsonArray points = got.value("points").toArray(), normals = got.value("normals").toArray();
                QCOMPARE(points.size(), mesh.vertices.size());
                float most = 0;
                for (qsizetype i = 0; i < points.size(); ++i) {
                    // Blender is Z up.
                    const QVector3D ours = place.map(mesh.vertices[i]);
                    const QVector3D theirs(float(points[i][0].toDouble(qQNaN())), float(points[i][2].toDouble(qQNaN())), -float(points[i][1].toDouble(qQNaN())));
                    most = std::max(most, (theirs - ours).length());
                }
                // The stretched bone's size is a half, as above.
                QVERIFY2(most < (both && frame > 4 ? 2e-3f : 1e-4f), qPrintable(QString("%1 at %2 by %3").arg(object.name).arg(frame).arg(most)));
                const auto drawn = cornerNormals(mesh, drawnShading(object));
                qsizetype corner = 0;
                most = 0;
                for (const auto &face : drawn)
                    for (const QVector3D &normal : face) {
                        const QJsonValue is = normals[corner++];
                        const QVector3D theirs(float(is[0].toDouble(qQNaN())), float(is[1].toDouble(qQNaN())), float(is[2].toDouble(qQNaN())));
                        most = std::max(most, (theirs - normal.normalized()).length());
                    }
                QCOMPARE(corner, normals.size());
                // Bones and shapes turn the normals there, and here they are found
                // anew on what was bent, which on meshes as coarse as these is
                // another thing. As long as nothing bends they are the same.
                const bool bends = object.hasSkin() || (object.hasMesh() && !object.mesh.shapes.isEmpty() && !isFrameShape(object.mesh.shapes.first().name));
                QVERIFY2(most < 5e-3f || (bends && frame > m_stage.timing.first), qPrintable(QString("%1's normals at %2 by %3").arg(object.name).arg(frame).arg(most)));
            }
        }
    }

    void aChainOfParentsCanBeLong() {
        QVector<SceneObject> objects;
        for (int i = 0; i < 20000; ++i)
            objects << objectOf("Link", "plane", {float(i), 0, 0}, {}, {1, 1, 1}, i);
        qint64 size = 0;
        const SceneSink sink = [&](QByteArrayView piece) { return size += piece.size(), true; };
        QVERIFY(sendUsda(sink, numbered(objects)));
        QVERIFY(size > 0 && size < 60 * 1000 * 1000);
    }

    void aFailedWriteLeavesTheFile() {
        const QVector<SceneObject> objects = everything();
        // Told to stop, it says so.
        QVERIFY(!sendUsda([](QByteArrayView) { return false; }, objects));
        QString detail;
        QVERIFY(!writeUsd(objects, {}, m_dir.filePath("nowhere/a.usda"), &detail));
        QVERIFY(!detail.isEmpty());
        // Twice the same.
        QByteArray first, second;
        QVERIFY(sendUsda([&](QByteArrayView piece) { return first += piece, true; }, objects));
        QVERIFY(sendUsda([&](QByteArrayView piece) { return second += piece, true; }, objects));
        QCOMPARE(first, second);
    }

    // What grows on an object is in the file as curves that stand where its
    // strands do at every frame: on one that is scaled, has a child, and turns
    // with its hair hanging; on one that bones bend; and on one that stays.
    void hairGoesAlongAsCurves() {
        Backend backend;
        QByteArray ops = "[{'op': 'add', 'kind': 'sphere', 'name': 'Body', 'scale': [1.6, 1, 0.8], 'rotation': [10, 20, 30]},"
                         "{'op': 'add', 'kind': 'cube', 'name': 'Cap', 'position': [0, 2, 0], 'scale': [0.2, 0.2, 0.2]}, {'op': 'parent', 'object': 'Cap', 'parent': 'Body'},"
                         "{'op': 'hair', 'object': 'Body', 'name': 'Coat', 'strands': 300, 'length': 0.4, 'droop': 0.8, 'color': '#402010', 'tipColor': '#ff8000',"
                         " 'otherColor': '#ffffff', 'otherShare': 0.3},"
                         "{'op': 'key', 'object': 'Body', 'channel': 'rotation', 'keys': [{'frame': 1, 'value': [10, 20, 30]}, {'frame': 6, 'value': [80, 20, 30]}]},"
                         "{'op': 'key', 'object': 'Body', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 0, 0]}, {'frame': 6, 'value': [1, 0, 0]}]},"
                         "{'op': 'add', 'kind': 'cylinder', 'name': 'Limb', 'scale': [0.4, 2, 0.4], 'position': [4, 1, 0]}, {'op': 'remesh', 'object': 'Limb', 'size': 0.1},"
                         "{'op': 'skeleton', 'bones': [{'name': 'Upper', 'head': [4, 0, 0], 'tail': [4, 1, 0]}, {'name': 'Lower', 'parent': 'Upper', 'tail': [4, 2, 0]}]},"
                         "{'op': 'skin', 'object': 'Limb', 'root': 'Upper'}, {'op': 'hair', 'object': 'Limb', 'strands': 200, 'length': 0.1},"
                         "{'op': 'pose', 'frame': 1, 'bones': {'Lower': [0, 0, 0]}}, {'op': 'pose', 'frame': 6, 'bones': {'Lower': [0, 0, 70]}},"
                         "{'op': 'add', 'kind': 'sphere', 'name': 'Still', 'position': [-4, 0, 0], 'scale': [2, 2, 2]}, {'op': 'hair', 'object': 'Still', 'strands': 100, 'color': '#ffffff', 'shades': 0}]";
        QJsonArray results;
        QString error;
        int failedAt = -1;
        QVERIFY2(applyOps(backend, QJsonDocument::fromJson(ops.replace('\'', '"')).array(), &results, &error, &failedAt), qPrintable(error));
        const QVector<SceneObject> objects = backend.storedObjects();
        m_stage.timing = {1, 6, 24};
        QStringList leftOut;
        const auto stage = written(objects, &leftOut);
        QVERIFY(stage);
        QCOMPARE(leftOut, QStringList());
        QCOMPARE(stage->all("BasisCurves").size(), 3);

        for (int row = 0; row < objects.size(); ++row) {
            if (objects[row].hairs.isEmpty())
                continue;
            const Prim *curves = nullptr, *xform = primOf(*stage, objects[row]);
            for (const auto &child : xform->children)
                if (child->type == "BasisCurves")
                    curves = child.get();
            QVERIFY(curves);
            const auto strands = hairStrands(objects[row], 0);
            QCOMPARE(numbers(curves->fields.value("curveVertexCounts").value), QVector<double>(strands->count, strands->each));
            const Prim *material = stage->at(target(curves->fields.value("material:binding").value));
            QVERIFY(material && material->child("Color"));
            // Its widths are the scene's, whatever the object's scale.
            QVERIFY(std::abs(std::abs(worldOf(curves).determinant()) - 1) < 1e-4);
            const QVector<double> widths = numbers(curves->fields.value("widths").value);
            QCOMPARE(widths.size(), strands->count * strands->each);
            for (qsizetype i = 0; i < widths.size(); ++i)
                QVERIFY(std::abs(widths[i] - 2 * double(strands->points[size_t(i) * 4 + 3])) < 1e-6);
            const auto lists = listsOf(*curves, "points"), boxes = listsOf(*curves, "extent");
            QCOMPARE(lists.isEmpty(), objects[row].name == "Still");
            const QVector<double> rest = numbers(curves->fields.value("points").value), box = numbers(curves->fields.value("extent").value);
            for (int frame = 1; frame <= 6; ++frame) {
                const SceneObject shown = shownScene(objects, frame)[row];
                const auto there = hairStrands(shown, 0);
                const QMatrix4x4 place = hairPlace(shown), world = worldOf(curves, frame);
                const QVector<double> points = listAt(lists, rest, frame), around = listAt(boxes, box, frame);
                QCOMPARE(points.size(), there->count * there->each * 3);
                float off = 0;
                for (int i = 0; i < there->count * there->each; ++i) {
                    const float *own = there->points.data() + i * 4;
                    const QVector3D point(float(points[i * 3]), float(points[i * 3 + 1]), float(points[i * 3 + 2]));
                    off = std::max(off, (world.map(point) - place.map(QVector3D(own[0], own[1], own[2]))).length());
                    for (int a = 0; a < 3; ++a)
                        QVERIFY(point[a] >= float(around[a]) && point[a] <= float(around[3 + a]));
                }
                QVERIFY2(off < 1e-4f, qPrintable(QString("%1 is %2 off at %3").arg(shown.name).arg(off).arg(frame)));
            }
        }

        // From root to tip in the two pairs of colours, or one for each strand.
        const auto curvesOf = [&](const Stage &in, const QString &name) { return in.at(primOf(in, *std::find_if(objects.cbegin(), objects.cend(), [&](const SceneObject &one) { return one.name == name; }))->path + (name == "Body" ? "/Coat" : "/Hair")); };
        const Field coat = curvesOf(*stage, "Body")->fields.value("primvars:displayColor"), still = curvesOf(*stage, "Still")->fields.value("primvars:displayColor");
        QCOMPARE(coat.metadata, QStringList{"interpolation = \"vertex\""});
        QCOMPARE(still.metadata, QStringList{"interpolation = \"uniform\""});
        QCOMPARE(numbers(still.value), QVector<double>(300, 1.0));
        const QVector<double> shades = numbers(coat.value);
        const int each = int(shades.size() / 900);
        int pale = 0;
        for (int i = 0; i < 300; ++i) {
            const double *root = shades.constData() + i * each * 3, *tip = root + (each - 1) * 3;
            const bool other = root[0] == root[2];
            pale += other;
            QVERIFY(other ? tip[0] == tip[2] : tip[0] > 10 * root[0] && tip[2] == 0);
        }
        QVERIFY2(pale > 60 && pale < 120, qPrintable(QString::number(pale)));

        // With less room there are fewer of them, each wider, and that is said.
        const qint64 most = std::exchange(m_stage.hairPoints, 6000);
        const auto less = written(objects, &leftOut);
        m_stage.hairPoints = most;
        QVERIFY(less);
        qsizetype points = 0;
        for (const Prim *curves : less->all("BasisCurves"))
            points += numbers(curves->fields.value("points").value).size() / 3 * std::max(qsizetype(1), listsOf(*curves, "points").size());
        QVERIFY2(points > 5000 && points <= 6000, qPrintable(QString::number(points)));
        QCOMPARE(leftOut.size(), 1);
        QVERIFY2(leftOut[0].startsWith("Hair and grass take at most 0.006 million points in a file") && leftOut[0].contains("\"Body\", \"Still\" and \"Limb\""), qPrintable(leftOut[0]));
        QVERIFY(numbers(curvesOf(*less, "Still")->fields.value("widths").value)[0] > 1.5 * numbers(curvesOf(*stage, "Still")->fields.value("widths").value)[0]);

        // Our own import passes over the curves and takes the rest.
        const ObjImport back = readUsd(m_lastPath);
        QVERIFY(back.ok());
        QVERIFY(std::any_of(back.objects.cbegin(), back.objects.cend(), [](const SceneObject &one) { return one.name == "Still" && one.hasMesh(); }));
    }

    // Where only wind moves it, the file has times all the same.
    void hairSwaysThereToo() {
        Backend backend;
        QByteArray ops = "[{'op': 'add', 'kind': 'plane', 'name': 'Lawn'}, {'op': 'hair', 'object': 'Lawn', 'strands': 50, 'wind': [4, 0, 0]}]";
        QJsonArray results;
        QString error;
        int failedAt = -1;
        QVERIFY2(applyOps(backend, QJsonDocument::fromJson(ops.replace('\'', '"')).array(), &results, &error, &failedAt), qPrintable(error));
        m_stage.timing = {2, 6, 24};
        const auto stage = written(backend.storedObjects());
        QVERIFY(stage);
        QVERIFY(stage->metadata.contains("startTimeCode = 2") && stage->metadata.contains("endTimeCode = 6"));
        QCOMPARE(stage->all("BasisCurves").size(), 1);
        const auto lists = listsOf(*stage->all("BasisCurves")[0], "points");
        QCOMPARE(lists.size(), 5);
        const auto there = hairStrands(shownScene(backend.storedObjects(), 4)[0], 0);
        for (int i = 0; i < there->count * there->each; ++i)
            for (int a = 0; a < 3; ++a)
                QVERIFY(std::abs(lists[4][i * 3 + a] - double(there->points[size_t(i * 4 + a)])) < 1e-5);
    }

    void usdcheckerLooksAtEveryFile() {
        if (QStandardPaths::findExecutable("usdchecker").isEmpty())
            QSKIP("usdchecker isn't installed");
        // written() ran it on each of the files above; that it can say no:
        QFile bad(m_dir.filePath("bad.usda"));
        QVERIFY(bad.open(QIODevice::WriteOnly));
        bad.write("#usda 1.0\n(\n    defaultPrim = \"Other\"\n)\ndef Xform \"Scene\"\n{\n}\n");
        bad.close();
        QProcess check;
        check.start("usdchecker", {"--strict", bad.fileName()});
        QVERIFY(check.waitForFinished(60000));
        QVERIFY(check.exitCode() != 0);
    }

    void blenderReadsWhatWasWritten() {
        if (QStandardPaths::findExecutable("blender").isEmpty())
            QSKIP("Blender isn't installed");
        const QVector<SceneObject> objects = everything();
        QVERIFY(written(objects));
        const QJsonObject said = blenderSays();
        const QJsonObject meshes = said.value("meshes").toObject();

        // Blender is Z up.
        const QMatrix4x4 upright(1, 0, 0, 0, 0, 0, -1, 0, 0, 1, 0, 0, 0, 0, 0, 1);
        const auto near = [](const QJsonValue &a, double b, double within) { return std::abs(a.toDouble(qQNaN()) - b) <= within; };
        QStringList seen;
        int compared = 0;
        for (const SceneObject &object : objects) {
            if (!object.hasMesh())
                continue;
            const QByteArray named = object.name.toUtf8();
            const char *who = named.constData();
            const QJsonObject got = meshes.value(object.key).toObject();
            QVERIFY2(!got.isEmpty(), who);
            ++compared;
            if (object.visible && !object.withheld)
                seen << object.key;
            QMatrix4x4 world;
            for (int i = 0; i < 16; ++i)
                world(i / 4, i % 4) = float(got.value("world")[i / 4][i % 4].toDouble(qQNaN()));
            QVERIFY2(apart(world, upright * modelOf(object)) < 1e-5f, who);

            const PolyMesh mesh = evaluatedMesh(object);
            const QJsonArray points = got.value("points").toArray(), faces = got.value("faces").toArray(), normals = got.value("normals").toArray();
            QCOMPARE(points.size(), mesh.vertices.size());
            for (qsizetype i = 0; i < points.size(); ++i)
                for (int part = 0; part < 3; ++part)
                    QVERIFY2(near(points[i][part], double(mesh.vertices[i][part]), 1e-6), who);
            QCOMPARE(faces.size(), mesh.faces.size());
            const auto drawn = cornerNormals(mesh, drawnShading(object));
            qsizetype corner = 0;
            for (qsizetype f = 0; f < faces.size(); ++f) {
                QCOMPARE(faces[f].toArray().size(), mesh.faces[f].size());
                for (qsizetype c = 0; c < mesh.faces[f].size(); ++c, ++corner) {
                    QCOMPARE(faces[f][c].toInt(-1), mesh.faces[f][c]);
                    for (int part = 0; part < 3; ++part)
                        QVERIFY2(near(normals[corner][part], double(drawn[f][c].normalized()[part]), 2e-3), who);
                }
            }

            const QJsonObject attributes = got.value("attributes").toObject();
            for (const Attribute &attribute : mesh.attributes) {
                if (attribute.on == AttributeOn::Edge)
                    continue;
                const QHash<QString, QString> renamed{{"uv", "st"}, {"st", "st_2"}, {"Größe 2", "Gro_e_2"}};
                const QJsonObject read = attributes.value(renamed.value(attribute.name, attribute.name)).toObject();
                QCOMPARE(read.value("on").toString(),
                         QString(attribute.on == AttributeOn::Point ? "POINT" : attribute.on == AttributeOn::Face ? "FACE" : "CORNER"));
                const QJsonArray values = read.value("values").toArray();
                const int wide = attribute.width();
                QCOMPARE(values.size() * wide, attribute.values.size());
                for (qsizetype i = 0; i < attribute.values.size(); ++i) {
                    const QJsonValue one = wide == 1 ? values[i] : values[i / wide][i % wide];
                    QVERIFY2(near(one, double(attribute.values[i]), 1e-5), qPrintable(attribute.name));
                }
            }
            const Attribute *crease = attributeNamed(mesh, "crease");
            const QVector<MeshEdge> edges = crease ? meshEdges(mesh) : QVector<MeshEdge>();
            QHash<QPair<int, int>, double> creases;
            for (const QJsonValue &one : got.value("creases").toArray())
                creases.insert({one[0].toInt(), one[1].toInt()}, one[2].toDouble());
            for (qsizetype i = 0; i < edges.size(); ++i)
                if (crease->values[i] > 0)
                    QVERIFY(near(creases.take({std::min(edges[i].a, edges[i].b), std::max(edges[i].a, edges[i].b)}), double(crease->values[i]), 1e-5));
            QVERIFY2(creases.isEmpty(), who);

            const QJsonObject material = got.value("material").toObject();
            const SurfaceMaterial &surface = object.material;
            const auto is = [&](const char *name, double value) { return near(material.value(QLatin1String(name)), value, 1e-4); };
            QVERIFY2(is("Metallic", double(surface.metallic)) && is("Roughness", double(surface.roughness)) && is("IOR", double(surface.ior)), who);
            QVERIFY2(is("Coat Weight", double(surface.layers.clearcoat)), who);
            if (surface.layers.clearcoat > 0)
                QVERIFY2(is("Coat Roughness", double(surface.layers.clearcoatRoughness)), who);
            // It takes what isn't opaque for glass, by as much.
            QVERIFY2(is("Transmission Weight", 1 - object.color.alphaF() * (1 - double(surface.transmission))), who);
            const double strength = material.value("Emission Strength").toDouble();
            for (int part = 0; part < 3; ++part) {
                const double encoded = part == 0 ? object.color.redF() : part == 1 ? object.color.greenF() : object.color.blueF();
                const double light = encoded <= 0.04045 ? encoded / 12.92 : std::pow((encoded + 0.055) / 1.055, 2.4);
                QVERIFY2(near(material.value("Base Color")[part], light, 1e-4), who);
                QVERIFY2(std::abs(material.value("Emission Color")[part].toDouble() * strength - light * double(surface.emission)) < 1e-3, who);
            }
        }
        QCOMPARE(meshes.size(), compared);
        // Opened as it comes, it has what the window shows.
        seen.sort();
        QStringList shown;
        for (const QJsonValue &one : said.value("seen").toArray())
            shown << one.toString();
        QCOMPARE(shown, seen);
    }

    void blenderFindsTheImages() {
        if (QStandardPaths::findExecutable("blender").isEmpty())
            QSKIP("Blender isn't installed");
        const QVector<SceneObject> objects = textured();
        QList<QPair<QString, QByteArray>> files;
        for (bool one : {false, true}) {
            const auto stage = one ? packed(objects, &files) : written(objects);
            QVERIFY(stage);
            const QJsonObject meshes = blenderSays().value("meshes").toObject();
            QCOMPARE(meshes.size(), objects.size());
            for (const SceneObject &object : objects) {
                const QJsonObject got = meshes.value(object.key).toObject();
                const QJsonObject images = got.value("material").toObject().value("images").toObject();
                const Prim *material = stage->at(target(primOf(*stage, object, "Mesh")->fields.value("material:binding").value));
                int count = 0;
                for (const auto &[input, name] : {qMakePair("Base Color", "Color"), qMakePair("Roughness", "Roughness"), qMakePair("Normal", "Normal")}) {
                    const Prim *node = material->child(name);
                    if (!node)
                        continue;
                    ++count;
                    const QJsonObject image = images.value(input).toObject();
                    QCOMPARE(image.value("file").toString(), node->fields.value("inputs:file").value.section('/', -1).chopped(1));
                    QVERIFY(image.value("size")[0].toInt() > 0);
                    QCOMPARE(image.value("space").toString(), QString(name == QString("Color") ? "sRGB" : "Non-Color"));
                    QCOMPARE(image.value("by").toString(), QString("st"));
                    QVERIFY(image.value("repeats").toBool());
                    const QVector<double> scale = numbers(node->fields.value("inputs:scale").value);
                    for (int part = 0; part < 3 && name != QString("Normal"); ++part)
                        QVERIFY(std::abs(image.value("scale")[part].toDouble() - scale[part]) < 1e-5);
                }
                QCOMPARE(images.size(), count);
                // Where they lie on it.
                const QVector<double> st = numbers(meshFields(*stage, *primOf(*stage, object, "Mesh")).value("primvars:st").value);
                const QJsonArray read = got.value("attributes").toObject().value("st").toObject().value("values").toArray();
                QCOMPARE(read.size() * 2, st.size());
                for (qsizetype i = 0; i < st.size(); ++i)
                    QVERIFY(std::abs(read[i / 2][i % 2].toDouble(qQNaN()) - st[i]) < 1e-5);
            }
        }
    }

    void aShortCrateIsRefused();
    void aFailedCrateLeavesNoFile();
};

void UsdExportTests::valuesArriveTyped() {
    // A second writer that only remembers the calls, so a value can be seen to
    // arrive as a number or a vector and not as the characters of the file.
    struct Rec : UsdSink {
        struct Call {
            QByteArray kind, spec, type, name, target;
            UsdType usdType = UsdType::Token;
            bool custom = false, uniform = false, array = false, list = false;
            UsdSent value;
            QVector<int> times;
            QVector<UsdSent> samples;
            QVector<QByteArray> targets;
            QVector<UsdMeta> meta;
        };
        QVector<Call> calls;
        bool stage(const QVector<UsdMeta> &meta) override {
            Call call;
            call.kind = "stage";
            call.meta = meta;
            calls << call;
            return true;
        }
        bool open(UsdOpening spec, QByteArrayView type, QByteArrayView name, const QVector<UsdMeta> &meta) override {
            Call call;
            call.kind = "open";
            call.spec = spec == UsdOpening::Def ? "def" : spec == UsdOpening::Class ? "class" : "over";
            call.type = QByteArray(type);
            call.name = QByteArray(name);
            call.meta = meta;
            calls << call;
            return true;
        }
        bool attribute(bool custom, bool uniform, UsdType type, bool array, QByteArrayView name, const UsdSent &value, int firstTime, qsizetype count,
                       const UsdSampleAt &sampleAt, const QVector<UsdMeta> &meta) override {
            Call call;
            call.kind = "attr";
            call.custom = custom;
            call.uniform = uniform;
            call.usdType = type;
            call.array = array;
            call.name = QByteArray(name);
            call.value = value;
            call.meta = meta;
            for (qsizetype i = 0; i < count; ++i) {
                call.times << firstTime + int(i);
                call.samples << sampleAt(i);
            }
            calls << call;
            return true;
        }
        bool relationship(QByteArrayView name, const QVector<QByteArray> &targets, bool list) override {
            Call call;
            call.kind = "rel";
            call.name = QByteArray(name);
            call.targets = targets;
            call.list = list;
            calls << call;
            return true;
        }
        bool connection(UsdType type, QByteArrayView name, QByteArrayView target) override {
            Call call;
            call.kind = "conn";
            call.usdType = type;
            call.name = QByteArray(name);
            call.target = QByteArray(target);
            calls << call;
            return true;
        }
        bool close() override {
            Call call;
            call.kind = "close";
            calls << call;
            return true;
        }
        bool finish() override { return true; }
        const Call *named(const char *kind, const QByteArray &name) const {
            for (const Call &call : calls)
                if (call.kind == kind && call.name == name)
                    return &call;
            return nullptr;
        }
    };

    SceneObject box = objectOf("Box", "mesh", {1, 2, 3});
    box.mesh = marked();
    box.visible = false;
    QVERIFY(setKey(&box.tracks, Channel::Position, 1, {1, 2, 3}, Ease::Linear));
    QVERIFY(setKey(&box.tracks, Channel::Position, 4, {4, 2, 3}, Ease::Linear));
    Rec rec;
    UsdStage stage;
    stage.timing = {1, 4, 24};
    QVERIFY(sendUsd(rec, numbered({box, objectOf("Lamp", "point", {0, 4, 0})}), stage));

    QCOMPARE(rec.calls.first().kind, QByteArray("stage"));
    QCOMPARE(rec.calls.first().meta.first().key, QByteArray("defaultPrim"));
    QCOMPARE(rec.calls.first().meta.first().kind, UsdMetaKind::Token);
    QCOMPARE(rec.calls.first().meta.first().text, QString("Scene"));
    QVERIFY(!rec.calls.first().meta.first().text.contains('='));

    const Rec::Call *mesh = nullptr;
    for (const Rec::Call &call : rec.calls)
        if (call.kind == "open" && call.type == "Mesh")
            mesh = &call;
    QVERIFY(mesh);
    QCOMPARE(mesh->spec, QByteArray("def"));
    QVERIFY(!mesh->name.contains('"') && !mesh->name.contains(' '));

    const Rec::Call *points = rec.named("attr", "points");
    QVERIFY(points);
    QCOMPARE(points->usdType, UsdType::Point3f);
    QVERIFY(points->array);
    QCOMPARE(points->value.kind, UsdSent::Kind::Vec3s);
    QCOMPARE(points->value.vec3s, marked().vertices);
    QVERIFY(!points->name.contains('=') && !points->name.contains("point3f"));

    const Rec::Call *moved = nullptr;
    for (const Rec::Call &call : rec.calls)
        if (call.kind == "attr" && call.name == "xformOp:translate" && !call.samples.isEmpty())
            moved = &call;
    QVERIFY(moved);
    QCOMPARE(moved->usdType, UsdType::Double3);
    QCOMPARE(moved->value.kind, UsdSent::Kind::Vec3);
    QCOMPARE(moved->value.vec3, QVector3D(1, 2, 3));
    QCOMPARE(moved->times.first(), 1);
    QCOMPARE(moved->samples.first().kind, UsdSent::Kind::Vec3);
    QCOMPARE(moved->samples.last().vec3, QVector3D(4, 2, 3));
    QVERIFY(moved->samples.first().text.isEmpty());

    const Rec::Call *hidden = rec.named("attr", "visibility");
    QVERIFY(hidden);
    QCOMPARE(hidden->value.kind, UsdSent::Kind::Visibility);
    QCOMPARE(hidden->value.boolean, false);
    QVERIFY(hidden->value.text.isEmpty());

    const Rec::Call *binding = rec.named("rel", "material:binding");
    QVERIFY(binding);
    QVERIFY(binding->targets.value(0).startsWith("/Scene/Materials/"));
    QVERIFY(!binding->targets.value(0).contains('<') && !binding->targets.value(0).contains("rel "));

    const Rec::Call *surface = rec.named("conn", "outputs:surface");
    QVERIFY(surface);
    QCOMPARE(surface->usdType, UsdType::Token);
    QVERIFY(surface->target.contains("Surface.outputs:surface"));
    QVERIFY(!surface->target.contains(".connect") && !surface->target.contains('<'));

    const Rec::Call *info = rec.named("attr", "info:id");
    QVERIFY(info);
    QVERIFY(info->uniform);
    QCOMPARE(info->value.kind, UsdSent::Kind::Token);
    QCOMPARE(info->value.text, QString("UsdPreviewSurface"));
    QVERIFY(!info->value.text.contains('"'));

    const Rec::Call *normalize = rec.named("attr", "inputs:normalize");
    QVERIFY(normalize);
    QCOMPARE(normalize->usdType, UsdType::Bool);
    QCOMPARE(normalize->value.kind, UsdSent::Kind::Bool);
    QCOMPARE(normalize->value.boolean, true);

    const Rec::Call *part = rec.named("attr", "primvars:part");
    QVERIFY(part);
    QCOMPARE(part->usdType, UsdType::Int);
    QCOMPARE(part->value.kind, UsdSent::Kind::Ints);
    QVERIFY(!part->value.ints.isEmpty());

    const Rec::Call *picked = rec.named("attr", "primvars:picked");
    QVERIFY(picked);
    QCOMPARE(picked->value.kind, UsdSent::Kind::Bools);
    QCOMPARE(picked->value.flags.first(), char(0));

    bool sawDisplay = false;
    for (const Rec::Call &call : rec.calls)
        for (const UsdMeta &meta : call.meta)
            if (meta.key == "displayName" && meta.text == QString("Größe 2")) {
                QCOMPARE(meta.kind, UsdMetaKind::String);
                sawDisplay = true;
            }
    QVERIFY(sawDisplay);
}

namespace {
bool nearEnough(float a, float b) {
    const float gap = std::abs(a - b);
    // Half values, as a skeleton's scales, come back a step coarser than text.
    return gap <= 1e-4f || gap <= 2e-3f * std::max(std::abs(a), std::abs(b));
}
bool nearEnough(const QVector3D &a, const QVector3D &b) { return nearEnough(a.x(), b.x()) && nearEnough(a.y(), b.y()) && nearEnough(a.z(), b.z()); }
} // namespace

QString UsdExportTests::sameLayer(UsdLayer &text, UsdLayer &crate) {
    const auto near = [](double a, double b) {
        const double gap = std::abs(a - b);
        return gap <= 1e-4 || gap <= 2e-3 * std::max(std::abs(a), std::abs(b));
    };
    const auto sameValue = [&](const UsdValue &a, const UsdValue &b) {
        if (a.blocked != b.blocked || a.words != b.words || a.numbers.size() != b.numbers.size())
            return false;
        for (qsizetype i = 0; i < a.numbers.size(); ++i)
            if (!near(a.numbers[i], b.numbers[i]))
                return false;
        return true;
    };
    if (text.defaultPrim != crate.defaultPrim || text.doc != crate.doc || text.upAxis != crate.upAxis)
        return QStringLiteral("the stage metadata differs");
    if (!near(text.metersPerUnit, crate.metersPerUnit) || !near(text.framesPerSecond, crate.framesPerSecond) || !near(text.timeCodesPerSecond, crate.timeCodesPerSecond)
        || text.hasStart != crate.hasStart || text.hasEnd != crate.hasEnd || (text.hasStart && !near(text.startTime, crate.startTime))
        || (text.hasEnd && !near(text.endTime, crate.endTime)))
        return QStringLiteral("the stage times differ");
    const auto index = [](const UsdLayer &layer) {
        QHash<QByteArray, int> out;
        QVector<int> waiting{0};
        while (!waiting.isEmpty()) {
            const int spec = waiting.takeLast();
            if (spec != 0)
                out.insert(layer.pathOf(spec), spec);
            const QVector<int> &kids = layer.specs[size_t(spec)].children;
            for (auto it = kids.crbegin(); it != kids.crend(); ++it)
                waiting << *it;
        }
        return out;
    };
    const QHash<QByteArray, int> fromText = index(text), fromCrate = index(crate);
    if (fromText.size() != fromCrate.size())
        return QStringLiteral("%1 prims in the text, %2 in the crate").arg(fromText.size()).arg(fromCrate.size());
    for (auto it = fromText.cbegin(); it != fromText.cend(); ++it) {
        if (!fromCrate.contains(it.key()))
            return QStringLiteral("%1 is missing from the crate").arg(QString::fromUtf8(it.key()));
        const UsdSpec &a = text.specs[size_t(it.value())], &b = crate.specs[size_t(fromCrate.value(it.key()))];
        if (a.type != b.type || a.specifier != b.specifier || a.displayName != b.displayName)
            return QStringLiteral("%1 is a different prim").arg(QString::fromUtf8(it.key()));
        if (a.references.items.size() != b.references.items.size())
            return QStringLiteral("%1 has other references").arg(QString::fromUtf8(it.key()));
        for (qsizetype i = 0; i < a.references.items.size(); ++i)
            if (a.references.items[i].prim != b.references.items[i].prim || a.references.items[i].file != b.references.items[i].file)
                return QStringLiteral("%1 refers elsewhere").arg(QString::fromUtf8(it.key()));
        if (a.properties.size() != b.properties.size())
            return QStringLiteral("%1 has %2 properties, the crate %3").arg(QString::fromUtf8(it.key())).arg(a.properties.size()).arg(b.properties.size());
        for (auto prop = a.properties.cbegin(); prop != a.properties.cend(); ++prop) {
            if (!b.properties.contains(prop.key()))
                return QStringLiteral("%1.%2 is missing").arg(QString::fromUtf8(it.key()), QString::fromUtf8(prop.key()));
            const UsdProperty &left = prop.value(), &right = b.properties.value(prop.key());
            if (left.type != right.type || left.targets != right.targets || left.interpolation != right.interpolation || left.elementSize != right.elementSize)
                return QStringLiteral("%1.%2 differs").arg(QString::fromUtf8(it.key()), QString::fromUtf8(prop.key()));
            UsdValue av, bv;
            if (left.value.given || right.value.given) {
                if (!text.read(left.value, left.type, &av) || !crate.read(right.value, right.type, &bv) || !sameValue(av, bv))
                    return QStringLiteral("%1.%2 has another value").arg(QString::fromUtf8(it.key()), QString::fromUtf8(prop.key()));
            }
            QVector<double> at, bt;
            QVector<UsdRaw> ar, br;
            if (!text.readSamples(left.samples, &at, &ar) || !crate.readSamples(right.samples, &bt, &br) || at.size() != bt.size())
                return QStringLiteral("%1.%2 has other samples").arg(QString::fromUtf8(it.key()), QString::fromUtf8(prop.key()));
            for (qsizetype i = 0; i < at.size(); ++i) {
                if (!near(at[i], bt[i]) || !text.read(ar[i], left.type, &av) || !crate.read(br[i], right.type, &bv) || !sameValue(av, bv))
                    return QStringLiteral("%1.%2 sample %3 differs").arg(QString::fromUtf8(it.key()), QString::fromUtf8(prop.key())).arg(at[i]);
            }
        }
    }
    return {};
}

QString UsdExportTests::sameImport(const ObjImport &text, const ObjImport &crate) {
    if (text.objects.size() != crate.objects.size())
        return QStringLiteral("%1 objects from text, %2 from the crate").arg(text.objects.size()).arg(crate.objects.size());
    if (text.keyed != crate.keyed)
        return QStringLiteral("animation differs");
    for (qsizetype i = 0; i < text.objects.size(); ++i) {
        const SceneObject &a = text.objects[i], &b = crate.objects[i];
        const QString who = a.name.isEmpty() ? QString::number(i) : a.name;
        // Not by their keys, which are made up anew at every import.
        if (a.name != b.name || a.kind != b.kind || a.visible != b.visible || a.parent != b.parent)
            return who + QStringLiteral(" is not the same object");
        if (!nearEnough(a.position, b.position) || !nearEnough(a.rotation, b.rotation) || !nearEnough(a.scale, b.scale))
            return who + QStringLiteral(" stands somewhere else");
        if (a.color != b.color || !nearEnough(a.strength, b.strength) || !nearEnough(a.spotAngle, b.spotAngle) || !nearEnough(a.fieldOfView, b.fieldOfView)
            || !nearEnough(a.focus, b.focus) || !nearEnough(a.blur, b.blur) || !nearEnough(a.length, b.length))
            return who + QStringLiteral(" differs in colour, light or length");
        const SurfaceMaterial &am = a.material, &bm = b.material;
        if (!nearEnough(am.metallic, bm.metallic) || !nearEnough(am.roughness, bm.roughness) || !nearEnough(am.emission, bm.emission)
            || !nearEnough(am.transmission, bm.transmission) || !nearEnough(am.ior, bm.ior) || am.shading != bm.shading
            || am.texture.image != bm.texture.image || am.texture.normal != bm.texture.normal || am.texture.roughness != bm.texture.roughness)
            return who + QStringLiteral(" has another material");
        if (a.mesh.vertices.size() != b.mesh.vertices.size() || a.mesh.faces != b.mesh.faces || a.mesh.attributes.size() != b.mesh.attributes.size())
            return who + QStringLiteral(" has another mesh");
        for (qsizetype v = 0; v < a.mesh.vertices.size(); ++v)
            if (!nearEnough(a.mesh.vertices[v], b.mesh.vertices[v]))
                return who + QStringLiteral(" vertex %1 differs").arg(v);
        for (qsizetype n = 0; n < a.mesh.attributes.size(); ++n) {
            const Attribute &aa = a.mesh.attributes[n], &ba = b.mesh.attributes[n];
            if (!aa.isLike(ba) || aa.values.size() != ba.values.size())
                return who + QStringLiteral(" attribute %1 differs").arg(aa.name);
            for (qsizetype v = 0; v < aa.values.size(); ++v)
                if (!nearEnough(aa.values[v], ba.values[v]))
                    return who + QStringLiteral(" attribute %1 value %2 differs").arg(aa.name).arg(v);
        }
        // Which keys and which tracks are kept hangs on the last digits, and a crate's
        // halves have fewer. So the motion itself is compared, at each frame and
        // between, and what has no track stays as it is at rest.
        QVector<QPair<Channel, QString>> moving;
        for (const QVector<Track> *tracks : {&a.tracks, &b.tracks})
            for (const Track &track : *tracks)
                if (const QPair<Channel, QString> what{track.channel, track.number}; !moving.contains(what))
                    moving << what;
        for (const auto &what : std::as_const(moving)) {
            const Channel channel = what.first;
            const auto trackOf = [&](const SceneObject &object) {
                Track found{channel, {}, what.second};
                for (const Track &track : object.tracks)
                    if (track.channel == channel && track.number == what.second)
                        found = track;
                if (found.keys.isEmpty() && (channel == Channel::Position || channel == Channel::Rotation || channel == Channel::Scale))
                    found.keys << Key{1, channel == Channel::Position ? object.position : channel == Channel::Rotation ? object.rotation : object.scale, Ease::Linear};
                return found;
            };
            const Track one = trackOf(a), two = trackOf(b);
            if (one.keys.isEmpty() || two.keys.isEmpty())
                return QStringLiteral("%1 moves by channel %2 %3 in only one of the two").arg(who).arg(int(channel)).arg(what.second);
            const bool turns = one.channel == Channel::Rotation;
            const int from = std::min(one.keys.first().frame, two.keys.first().frame), to = std::max(one.keys.last().frame, two.keys.last().frame);
            QVector3D whole;
            for (int half = 2 * from; half <= 2 * to; ++half) {
                QVector3D left, right;
                if (!valueAt(one, half / 2.0, &left) || !valueAt(two, half / 2.0, &right))
                    return who + QStringLiteral(" animation differs");
                // A turn half way between two whole ones may be told from either, but
                // then all the way: one that jumps by a turn is another motion.
                if (turns && half == 2 * from)
                    for (int axis = 0; axis < 3; ++axis)
                        whole[axis] = 360 * std::round((left[axis] - right[axis]) / 360);
                const QVector3D off = left - right - whole;
                const float most = std::max({std::abs(off.x()), std::abs(off.y()), std::abs(off.z())});
                if (turns ? most > 0.05f : !nearEnough(left, right))
                    return QStringLiteral("%1 channel %2 is %3 off at frame %4 (%5 and %6 keys)").arg(who).arg(int(one.channel)).arg(most).arg(half / 2.0).arg(one.keys.size()).arg(two.keys.size());
            }
        }
        if (a.parts.size() != b.parts.size())
            return who + QStringLiteral(" has another number of materials");
    }
    return {};
}

void UsdExportTests::aShortCrateIsRefused() {
    const QString path = m_dir.filePath("short.usdc");
    QString detail;
    const QVector<SceneObject> box = numbered({objectOf("Box", "cube")});
    QVERIFY2(writeUsd(box, {}, path, &detail), qPrintable(detail));
    const QString textPath = m_dir.filePath("short.usda");
    QVERIFY2(writeUsd(box, {}, textPath, &detail), qPrintable(detail));
    const ObjImport text = readUsd(textPath), crate = readUsd(path);
    QVERIFY2(text.ok() && crate.ok(), qPrintable(text.error.args.join(' ') + crate.error.args.join(' ')));
    QCOMPARE(sameImport(text, crate), QString());
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray bytes = file.readAll();
    file.close();
    QVERIFY(bytes.size() > 88);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QVERIFY(file.write(bytes.left(40)) == 40);
    file.close();
    const ObjImport cut = readUsd(path);
    QVERIFY(!cut.ok());
    QVERIFY2(cut.error.args.join(' ').contains("cut short"), qPrintable(cut.error.args.join(' ')));
    // Cut after the header, so the contents it names are not there.
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QVERIFY(file.write(bytes.left(bytes.size() / 2)) == bytes.size() / 2);
    file.close();
    const ObjImport half = readUsd(path);
    QVERIFY(!half.ok());
    const QString why = half.error.args.join(' ');
    QVERIFY2(why.contains("cut short") || why.contains("damaged"), qPrintable(why));
}

void UsdExportTests::aFailedCrateLeavesNoFile() {
    const QString missing = m_dir.filePath("no-such-dir/scene.usdc");
    QString detail;
    QVERIFY(!writeUsd(numbered({objectOf("Box", "cube")}), {}, missing, &detail));
    QVERIFY(!detail.isEmpty());
    QVERIFY(!QFileInfo::exists(missing));

    const QString full = m_dir.filePath("crate-full");
    QVERIFY(QDir().mkpath(full));
    QFile inTheWay(full + "/textures");
    QVERIFY(inTheWay.open(QIODevice::WriteOnly));
    inTheWay.close();
    SceneObject wood = objectOf("Wood", "cube");
    wood.material.texture.image = image("a/oak one.png", Qt::red);
    QVERIFY(!writeUsd(numbered({wood}), {}, full + "/a.usdc", &detail));
    QVERIFY2(detail.contains("textures"), qPrintable(detail));
    QVERIFY(!QFileInfo::exists(full + "/a.usdc"));

    class StopDevice : public QIODevice {
    public:
        StopDevice() { open(QIODevice::WriteOnly); }
    protected:
        qint64 readData(char *, qint64) override { return -1; }
        qint64 writeData(const char *, qint64) override { return -1; }
    };
    StopDevice stop;
    UsdcFile crate(&stop);
    QVERIFY(!sendUsd(crate, numbered({objectOf("Box", "cube")})));
}

QTEST_GUILESS_MAIN(UsdExportTests)
#include "usdexport_tests.moc"
