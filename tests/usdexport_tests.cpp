// USD export. Each file is read back by a small reader of its own here, which
// checks what a file must hold together: every index within its points, a
// value for each thing a primvar is on, every name it refers to there. Then,
// where they are installed, OpenUSD's usdchecker looks at the same files, and
// Blender opens one and is asked what it got.

#include <QFile>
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
#include "meshedit.h"
#include "sceneindex.h"
#include "usdexport.h"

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
    return one == "float2" || one == "texCoord2f" ? 2 : one == "float3" || one == "normal3f" || one == "point3f" ? 3 : one == "color4f" ? 4 : 1;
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
        if (prim->type == "Material" && !stage.at(target(prim->fields.value("outputs:surface.connect").value).section('.', 0, 0)))
            wrong("no surface");
        if (prim->type != "Mesh")
            continue;
        const QHash<QString, Field> fields = meshFields(stage, *prim);
        if (prim->path.startsWith("/Scene/")) {
            const Prim *material = stage.at(target(fields.value("material:binding").value));
            if (!material || material->type != "Material" || !material->path.startsWith("/Scene/"))
                wrong("no material");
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
        if (fields.value("subdivisionScheme").value != "\"none\"")
            wrong("would be smoothed");
        for (auto field = fields.cbegin(); field != fields.cend(); ++field) {
            if (field.key() != "normals" && !field.key().startsWith("primvars:"))
                continue;
            const QString on = field->metadata.isEmpty() ? QString() : field->metadata.last();
            const qsizetype wanted = on == "interpolation = \"vertex\"" ? points.size() / 3
                : on == "interpolation = \"uniform\""                   ? counts.size()
                : on == "interpolation = \"faceVarying\""               ? corners.size()
                                                                        : -1;
            const QVector<double> values = numbers(field->value);
            if (values.size() != wanted * width(field->type))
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

// Where a prim is, by its own fields and those above it.
QMatrix4x4 worldOf(const Prim *prim) {
    QMatrix4x4 world;
    for (; prim && prim->parent; prim = prim->parent) {
        const QString order = prim->fields.value("xformOpOrder").value;
        const auto field = [&](const char *name) {
            const QVector<double> read = numbers(prim->fields.value(name).value);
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

const Prim *primOf(const Stage &stage, const SceneObject &object, const QString &type = "Xform") {
    for (const Prim *prim : stage.prims) {
        const Prim *holds = type == "Xform" ? prim : prim->parent;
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
    QString m_lastPath;

    // Writes the scene, and has it looked at by the reader here and by
    // usdchecker, if there is one. Null, with why, if either minds.
    std::unique_ptr<Stage> written(const QVector<SceneObject> &objects, QStringList *leftOut = nullptr) {
        m_lastPath = m_dir.filePath(QStringLiteral("%1.usda").arg(++m_files));
        QString detail;
        if (!writeUsda(objects, m_lastPath, &detail, leftOut)) {
            qWarning().noquote() << detail;
            return nullptr;
        }
        QFile file(m_lastPath);
        if (!file.open(QIODevice::ReadOnly))
            return nullptr;
        auto stage = readUsda(file.readAll());
        const QStringList problems = problemsOf(*stage);
        if (!problems.isEmpty()) {
            qWarning().noquote() << problems.mid(0, 20).join('\n');
            return nullptr;
        }
        if (const QString checker = QStandardPaths::findExecutable("usdchecker"); !checker.isEmpty()) {
            QProcess check;
            check.setProcessChannelMode(QProcess::MergedChannels);
            check.start(checker, {"--strict", m_lastPath});
            if (!check.waitForFinished(60000) || check.exitStatus() != QProcess::NormalExit || check.exitCode() != 0) {
                qWarning().noquote() << check.readAll();
                return nullptr;
            }
        }
        return stage;
    }

private slots:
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
            if (object.isCamera()) {
                QVERIFY(!prim);
                continue;
            }
            QVERIFY2(prim, qPrintable(object.name));
            // Under its parent, or the scene.
            const Prim *above = object.parent ? primOf(*stage, objects[object.parent - 1]) : stage->at("/Scene");
            QCOMPARE(prim->parent, above);
            // The light is only a place; the rest have their mesh.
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

        for (int row : {6, 7, 8, 9, 10})
            objects[row].material.texture.image = "builtin:wood";
        objects[3].tracks << Track{Channel::Position, {{1, {0, 0, 0}, Ease::Linear}, {10, {1, 0, 0}, Ease::Linear}}};
        QVERIFY(written(objects, &leftOut));
        // The shade moves with the lamp it hangs from.
        QCOMPARE(leftOut, QStringList({"Lights are left out: \"Lamp\".", "Cameras are left out: \"Eye\".",
                                       "Animation is left out; at rest in the file: \"Shade\".",
                                       "Textures are left out; in their plain colour: \"In the mirror\", \"4 legs\", \"4 legs\" and 2 more.",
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
        QVERIFY(!writeUsda(objects, m_dir.filePath("nowhere/a.usda"), &detail));
        QVERIFY(!detail.isEmpty());
        // Twice the same.
        QByteArray first, second;
        QVERIFY(sendUsda([&](QByteArrayView piece) { return first += piece, true; }, objects));
        QVERIFY(sendUsda([&](QByteArrayView piece) { return second += piece, true; }, objects));
        QCOMPARE(first, second);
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
        const QString blender = QStandardPaths::findExecutable("blender");
        if (blender.isEmpty())
            QSKIP("Blender isn't installed");
        const QVector<SceneObject> objects = everything();
        QVERIFY(written(objects));
        const QString answer = m_dir.filePath("blender.json");
        QProcess run;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert("HOME", m_dir.path());
        run.setProcessEnvironment(environment);
        run.setProcessChannelMode(QProcess::MergedChannels);
        run.start(blender, {"--background", "--factory-startup", "--python-exit-code", "1", "--python", QFINDTESTDATA("usd_blender.py"), "--",
                            m_lastPath, answer});
        QVERIFY(run.waitForFinished(120000));
        QFile file(answer);
        QVERIFY2(run.exitCode() == 0 && file.open(QIODevice::ReadOnly), run.readAll().constData());
        const QJsonObject said = QJsonDocument::fromJson(file.readAll()).object();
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
};

QTEST_GUILESS_MAIN(UsdExportTests)
#include "usdexport_tests.moc"
