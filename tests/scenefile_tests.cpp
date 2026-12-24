#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>

#include "attributejson.h"
#include "attributes.h"
#include "backend.h"
#include "curve.h"
#include "jsontext.h"
#include "meshedit.h"
#include "scenefile.h"
#include "scenefiletext.h"
#include "text.h"

// The meshes of a scene file go straight between text and memory. Everything
// here holds that up against the plain way, through a tree of JSON values:
// the same bytes written, the same scene read, and the same things refused.

using namespace scenefile;

namespace {

double plainNumber(float value) {
    char buffer[32];
    const auto result = std::to_chars(buffer, buffer + sizeof buffer, value);
    return QByteArray(buffer, result.ptr - buffer).toDouble();
}

QJsonObject plainMesh(const PolyMesh &mesh) {
    QJsonArray vertices, faces;
    for (const QVector3D &v : mesh.vertices)
        vertices << QJsonArray{plainNumber(v.x()), plainNumber(v.y()), plainNumber(v.z())};
    for (const Face face : mesh.faces) {
        QJsonArray corners;
        for (int corner : face)
            corners << corner;
        faces << corners;
    }
    QJsonObject object{{"vertices", vertices}, {"faces", faces}};
    if (!mesh.attributes.isEmpty())
        object.insert("attributes", attributesToJson(mesh));
    return object;
}

// Number lists put on one line, as every scene so far was written.
QByteArray plainTidy(const QByteArray &json) {
    static const QRegularExpression numbers(QStringLiteral(
        "\\[\\n\\s*((?:-?[0-9][-+0-9.eE]*|true|false)(?:,\\s*(?:-?[0-9][-+0-9.eE]*|true|false))*)?\\s*\\]"));
    static const QRegularExpression space(QStringLiteral(",\\s*"));
    const QString text = QString::fromUtf8(json);
    QString out;
    qsizetype from = 0;
    for (auto it = numbers.globalMatch(text); it.hasNext();) {
        const QRegularExpressionMatch match = it.next();
        out += QStringView(text).mid(from, match.capturedStart() - from);
        out += '[' + match.captured(1).replace(space, ", ") + ']';
        from = match.capturedEnd();
    }
    out += QStringView(text).mid(from);
    return out.toUtf8();
}
QByteArray plainText(const QJsonObject &object) { return plainTidy(QJsonDocument(object).toJson(QJsonDocument::Indented)); }

template <typename Write>
QByteArray written(const Write &write) {
    QByteArray text;
    const SceneSink sink = [&](QByteArrayView piece) {
        text += piece;
        return true;
    };
    TextOut out(sink);
    write(&out);
    out.finish();
    return text;
}

// The mesh as it stands in a scene's "meshes", both ways.
QByteArray meshWritten(const PolyMesh &mesh) {
    return "{\n    \"meshes\": {\n        \"a\": " + written([&](TextOut *out) { writeMesh(mesh, 8, out); }) + "\n    }\n}\n";
}
QByteArray meshPlain(const PolyMesh &mesh) { return plainText({{"meshes", QJsonObject{{"a", plainMesh(mesh)}}}}); }

float anyFloat(QRandomGenerator *random) {
    switch (random->bounded(5)) {
    case 0: return float(random->bounded(2001) - 1000);
    case 1: return float(random->bounded(200001) - 100000) / 1000;
    case 2: return float(random->generateDouble() * 2 - 1);
    case 3: return float((random->generateDouble() * 2 - 1) * std::pow(10, random->bounded(60) - 30));
    default: return 0;
    }
}

// A grid of quads, some cut in two, bent every way, with a value of every kind
// on everything.
PolyMesh anyMesh(QRandomGenerator *random, int side, bool attributes) {
    PolyMesh mesh;
    for (int i = 0; i < (side + 1) * (side + 1); ++i)
        mesh.vertices << QVector3D(anyFloat(random), anyFloat(random), anyFloat(random));
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x) {
            const int a = y * (side + 1) + x, b = a + 1, c = b + side + 1, d = c - 1;
            if (random->bounded(3))
                mesh.faces << QVector<int>{a, b, c, d};
            else
                mesh.faces << QVector<int>{a, b, c} << QVector<int>{a, c, d};
        }
    if (!attributes)
        return mesh;
    for (AttributeOn on : {AttributeOn::Point, AttributeOn::Edge, AttributeOn::Face, AttributeOn::Corner})
        for (AttributeType type : {AttributeType::Number, AttributeType::Whole, AttributeType::Flag, AttributeType::Vector2,
                                   AttributeType::Vector3, AttributeType::Color}) {
            Attribute attribute{attributeOnName(on) + " [\n1] \"\\ \u00e6\U0001F600 " + attributeTypeName(type), on, type, {}};
            const qsizetype count = countOn(mesh, on) * attribute.width();
            for (qsizetype i = 0; i < count; ++i)
                attribute.values << (type == AttributeType::Flag    ? float(random->bounded(2))
                                     : type == AttributeType::Whole ? float(random->bounded(33554432) - 16777216)
                                                                    : anyFloat(random));
            mesh.attributes << attribute;
        }
    return mesh;
}

SceneObject object(const QString &name, const PolyMesh &mesh, const QString &meshId = {}) {
    SceneObject object;
    object.name = name;
    object.kind = importedKind;
    object.mesh = mesh;
    object.meshId = meshId;
    return object;
}

// A scene's file from one with ' for ".
QByteArray json(QByteArray text) { return text.replace('\'', '"'); }

// What a mesh in a scene reads as, or why it can't be: each file is read as it
// is, and with a field added that sends its meshes the plain way. The bytes
// are as many in both, so what is broken in one is broken in the other.
struct Outcome {
    bool read = false;
    QVector<SceneObject> objects;
    SceneError error;
    bool operator==(const Outcome &other) const {
        return read == other.read && objects == other.objects && (read || (error.kind == other.error.kind && error.args == other.error.args));
    }
};
Outcome outcome(const QByteArray &data) {
    Outcome out;
    out.read = sceneFromJson(data, &out.objects, &out.error);
    return out;
}
const QByteArray straight = "        ", plainly = "'_': 0, ";

QByteArray sceneWith(const QByteArray &mesh, const QByteArray &place) {
    return json("{'format': 'omablend', 'version': 3, 'objects': [{'name': 'A', 'kind': 'mesh', 'position': [0, 0, 0], "
                "'rotation': [0, 0, 0], 'scale': [1, 1, 1], 'color': '#ffffff', 'mesh': 'aaaaaaaa'}], 'meshes': {'aaaaaaaa': {" + place + mesh + "}}}");
}

const char *const quad = "'vertices': [[0, 0, 0], [1, 0, 0], [1, 1, 0], [0, 1, 0]], 'faces': [[0, 1, 2, 3]]";

} // namespace

class SceneFileTests : public QObject {
    Q_OBJECT

private slots:
    // Writing.

    void numbersAreWrittenAsBefore() {
        QVector<float> values{0.0f, -0.0f, 1, -1, 0.1f, 0.001f, 0.00099999993f, 0.0001f, 0.00001f, 99999.99f, 100000, 100000.01f, 1e6f, 1234567.5f,
                              16777216, 9007199254740992.0f, 9007200328482816.0f, 9007198717870080.0f, 1e10f, 123456790528.0f, 9.2233715e18f, 9.2233720e18f, 9.223373e18f, 1e19f, 1e20f, 1e38f,
                              std::numeric_limits<float>::max(), std::numeric_limits<float>::min(), std::numeric_limits<float>::denorm_min()};
        QRandomGenerator random(1);
        for (int i = 0; i < 300000; ++i) {
            const quint32 bits = random.generate();
            float value;
            std::memcpy(&value, &bits, sizeof value);
            if (std::isfinite(value))
                values << value;
            values << anyFloat(&random);
        }
        for (int i = 0; i < 27; ++i)
            values << -values[i];
        QJsonArray plain;
        for (float value : std::as_const(values))
            plain << plainNumber(value);
        const QByteArray now = written([&](TextOut *out) {
            for (float value : std::as_const(values))
                out->number(value), out->add(',');
        });
        const QList<QByteArray> before = QJsonDocument(plain).toJson(QJsonDocument::Compact).replace('[', "").replace(']', ",").split(','), after = now.split(',');
        QCOMPARE(after.size(), before.size());
        for (qsizetype i = 0; i < before.size(); ++i)
            QCOMPARE(after[i], before[i]);
    }

    void meshesAreWrittenAsBefore() {
        QRandomGenerator random(2);
        for (int side : {0, 1, 2, 5, 40})
            for (bool attributes : {false, true}) {
                const PolyMesh mesh = anyMesh(&random, side, attributes);
                QCOMPARE(meshWritten(mesh), meshPlain(mesh));
            }
        // One with nothing said of any of its edges.
        PolyMesh plain = anyMesh(&random, 2, false);
        plain.attributes << Attribute{"crease", AttributeOn::Edge, AttributeType::Number, QVector<float>(countOn(plain, AttributeOn::Edge), 0)};
        QCOMPARE(meshWritten(plain), meshPlain(plain));
        QCOMPARE(meshWritten({}), meshPlain({}));
    }

    // Lists of numbers alone go on one line, wherever they are.
    void listsAreTidiedAsBefore() {
        const QJsonObject root = QJsonDocument::fromJson(json(
            "{'a': [], 'b': [1], 'c': [1, -2.5, 1e-9, 1e300, true, false], 'd': [null], 'e': [1, null], 'f': [1, 'x'], 'g': [[1, 2], []],"
            " 'h': [1, [2, 3]], 'i': [{}], 'j': {'k': [[[true]]]}, 'l': '[\\n1, 2]', 'm': ['[\\n', 1], 'n': 'true]', '[\\n 1]': [1, {'o': [2]}],"
            " 'p': ['\\\\', '\\\"[', 3], 'q': ['\u00e6[', 4]}")).object();
        QVERIFY(!root.isEmpty());
        const QByteArray text = QJsonDocument(root).toJson(QJsonDocument::Indented);
        QCOMPARE(written([&](TextOut *out) { writeTidy(text, out); }), plainTidy(text));
        // Cut off anywhere, it still stops at the end.
        for (qsizetype size = 0; size < text.size(); ++size) {
            const QByteArray part(text.constData(), size);
            if (QString::fromUtf8(part).toUtf8() != part)
                continue; // Cut in the middle of a letter.
            QCOMPARE(written([&](TextOut *out) { writeTidy(part, out); }), plainTidy(part));
        }
    }

    // A scene with a mesh in every way it can hold one: its objects' own, one
    // shared, a copy, a primitive shared, a curve's, a text's.
    void scenesAreWrittenAsBefore() {
        QRandomGenerator random(3);
        const PolyMesh first = anyMesh(&random, 3, true), second = anyMesh(&random, 4, false);
        Curve curve;
        QString why;
        QVERIFY2(curveFromJson(QJsonDocument::fromJson(json("{'points': [{'at': [0, 0, 0]}, {'at': [1, 1, 0]}], 'radius': 0.1}")).object(), &curve, &why),
                 qPrintable(why));
        // Words that look like the file around them stay words.
        Text words;
        words.string = "Say \"[\n1, 2]\"";
        QVERIFY(!textMesh(words).vertices.isEmpty());
        SceneObject cube = object("Cube", makePrimitive("cube"), "pppppppp");
        cube.kind = "cube";
        QVector<SceneObject> objects{object("Own [\n1, 2]", first),
                                     object("Shared", second, "aaaaaaaa"),
                                     object("Shared too", second, "aaaaaaaa"),
                                     object("Copy", second, "bbbbbbbb"),
                                     object("Edited", first, "cccccccc"),
                                     cube,
                                     cube,
                                     object("Tube", curveMesh(curve), "dddddddd"),
                                     object("Tube of its own", curveMesh(curve)),
                                     object("Words", textMesh(words), "eeeeeeee"),
                                     object("Words of its own", textMesh(words))};
        const QByteArray text = sceneToJson(objects);
        QJsonObject root = QJsonDocument::fromJson(text).object();
        QCOMPARE(root.value("objects").toArray().size(), objects.size());
        QJsonObject meshes = root.value("meshes").toObject();
        QCOMPARE(meshes.keys(), (QStringList{"aaaaaaaa", "cccccccc", "dddddddd", "eeeeeeee", "pppppppp"}));
        QCOMPARE(meshes.value("eeeeeeee").toObject(), (QJsonObject{{"text", textToJson(words)}}));
        QCOMPARE(meshes.value("pppppppp").toObject(), (QJsonObject{{"primitive", "cube"}}));
        QCOMPARE(root.value("objects").toArray()[3].toObject().value("mesh").toObject(), (QJsonObject{{"copyOf", "aaaaaaaa"}}));
        // The meshes put in as the tree they were made from: read from the
        // text, a very large number is a whole one, and written as such.
        meshes["aaaaaaaa"] = plainMesh(second);
        meshes["cccccccc"] = plainMesh(first);
        root["meshes"] = meshes;
        QJsonArray list = root.value("objects").toArray();
        QJsonObject own = list[0].toObject();
        own["mesh"] = plainMesh(first);
        list[0] = own;
        root["objects"] = list;
        QCOMPARE(text, plainText(root));

        // Read again it is the same, and is written the same.
        const Outcome again = outcome(text);
        QVERIFY(again.read);
        for (qsizetype i = 0; i < objects.size(); ++i)
            QVERIFY2(again.objects[i].mesh == objects[i].mesh, qPrintable(objects[i].name));
        QVERIFY(outcome(sceneToJson(again.objects)) == again);
        // Neither kind of mesh went through the tree but the curves, the
        // texts and the primitive.
        const TakenMeshes taken = takeMeshes(text);
        QCOMPARE(taken.table.size(), 2);
        QCOMPARE(taken.objects.keys(), QList<qsizetype>{0});
        QVERIFY(taken.rest.size() < 6000);
    }

    // Handed on in pieces, and no further once one isn't taken.
    void scenesAreSentInPieces() {
        QRandomGenerator random(4);
        const QVector<SceneObject> objects{object("Big", anyMesh(&random, 120, false), "aaaaaaaa")};
        const QByteArray whole = sceneToJson(objects);
        QByteArray sent;
        int pieces = 0;
        QVERIFY(sendSceneJson([&](QByteArrayView piece) { return ++pieces, sent += piece, true; }, objects));
        QCOMPARE(sent, whole);
        QVERIFY(pieces > 5 && whole.size() / pieces > 10000);
        pieces = 0;
        QVERIFY(!sendSceneJson([&](QByteArrayView) { return ++pieces < 3; }, objects));
        QCOMPARE(pieces, 3);
    }

    // A disk that fills up while a scene is saved leaves the last good save.
    void aSaveThatCantFinishChangesNothing() {
        QTemporaryDir folder;
        const QString file = folder.filePath("scene.omablend");
        Backend scene;
        scene.add("cube");
        QVERIFY(scene.saveAs(file));
        QFile saved(file);
        QVERIFY(saved.open(QIODevice::ReadOnly));
        const QByteArray before = saved.readAll();
        QCOMPARE(before, scene.sceneData(folder.path()));
        QVERIFY(!scene.changedOnDisk());
        scene.add("sphere");
        QVERIFY(QFile::setPermissions(folder.path(), QFile::ReadOwner | QFile::ExeOwner));
        const bool wrote = scene.save();
        QVERIFY(QFile::setPermissions(folder.path(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        QVERIFY(!wrote);
        QVERIFY(scene.dirty());
        QVERIFY(saved.seek(0));
        QCOMPARE(saved.readAll(), before);
        QVERIFY(scene.save());
        QVERIFY(!scene.changedOnDisk());
    }

    // Reading.

    void meshesAreReadAsBefore_data() {
        QTest::addColumn<QByteArray>("mesh");
        QTest::addColumn<bool>("taken");
        const auto row = [](const char *name, const QByteArray &mesh, bool taken) { QTest::newRow(name) << mesh << taken; };
        const auto with = [&](const char *name, const QByteArray &attribute, bool taken) {
            row(name, QByteArray(quad) + ", 'attributes': [" + attribute + "]", taken);
        };
        const auto vertex = [&](const char *name, const QByteArray &number, bool taken) {
            row(name, "'vertices': [[" + number + ", 0, 0], [1, 0, 0], [1, 1, 0]], 'faces': [[0, 1, 2]]", taken);
        };
        const auto face = [&](const char *name, const QByteArray &corners, bool taken) {
            row(name, "'vertices': [[0, 0, 0], [1, 0, 0], [1, 1, 0], [0, 1, 0]], 'faces': [" + corners + "]", taken);
        };
        row("a quad", quad, true);
        row("spaced", "\r\n\t 'faces' :\t[ [ 0 ,1,\n2 , 3 ] ] , 'vertices':[[0,0,0],[1,0,0],[1,1,0],[0,1,0]]\n", true);
        row("nothing", "'vertices': [], 'faces': []", true);
        for (const char *number : {"0", "-0", "-0.0", "0e5", "-0e0", "0.1", "1.5e3", "1E+3", "1e-3", "-12.25", "123456789012345678901234567890", "9223372036854775807",
                                   "9223372036854775808", "0.1234567890123456789", "3.4028234e38", "1.17549435e-38", "1e-45", "16777217",
                                   "0.30000001192092896", "7.0064923216240854e-46", "0.00000000000000000000001", "123456789.123456"})
            vertex(number, number, true);
        for (const char *number : {"01", "-", "+1", ".5", "1.", "1e", "1e+", "0x1", "1e400", "1e39", "1e-400", "NaN", "Infinity", "null", "true", "'1'", "[1]", "{}", "",
                                   "1 2", "--1", "1.2.3", "1e5e5"})
            vertex(number, number, false);
        row("two numbers", "'vertices': [[0, 0], [1, 0, 0], [1, 1, 0]], 'faces': [[0, 1, 2]]", false);
        row("four numbers", "'vertices': [[0, 0, 0, 0], [1, 0, 0], [1, 1, 0]], 'faces': [[0, 1, 2]]", false);
        row("a point no face uses", "'vertices': [[0, 0, 0], [9, 9, 9], [1, 0, 0], [1, 1, 0]], 'faces': [[0, 2, 3]]", true);
        face("whole, written otherwise", "[0.0, 1e0, 2, 3]", true);
        face("no corners", "[]", false);
        face("two corners", "[0, 1]", false);
        face("a corner twice", "[0, 1, 0]", false);
        face("too high", "[0, 1, 4]", false);
        face("far too high", "[0, 1, 99999999999]", false);
        face("below none", "[0, 1, -1]", false);
        face("half", "[0, 1, 2.5]", false);
        face("not a list", "7", false);
        face("a trailing comma", "[0, 1, 2],", false);
        face("no comma", "[0, 1 2]", false);
        face("open", "[0, 1, 2", false);
        row("no faces", "'vertices': [[0, 0, 0]]", false);
        row("no vertices", "'faces': [[0, 1, 2]]", false);
        row("vertices twice", QByteArray(quad) + ", 'vertices': []", false);
        row("faces twice", "'faces': [[2, 1, 0]], " + QByteArray(quad), false);
        row("a key with an escape", QByteArray(quad) + ", '\\u0066aces': [[2, 1, 0]]", false);
        row("another field", QByteArray(quad) + ", 'more': {'a': [1, 'x', {}]}", false);
        row("a primitive", "'primitive': 'cube'", false);
        row("a wrong primitive", "'primitive': 'cub'", false);
        row("a curve", "'curve': {'points': [{'at': [0, 0, 0]}, {'at': [1, 1, 0]}], 'radius': 0.1}", false);
        row("a text", "'text': {'string': 'Hi [1, 2]', 'size': 1, 'depth': 0.2}", false);
        row("a text and more", "'text': {'string': 'Hi'}, " + QByteArray(quad), false);
        row("a curve and more", "'curve': {}, " + QByteArray(quad), false);
        with("no attributes", "", true);
        with("uv", "{'name': 'uv', 'on': 'corner', 'type': 'vector2', 'values': [[0, 0], [1, 0], [1, 1], [0, 1]]}", true);
        with("values first", "{'values': [1, 2, 3, 4.5], 'type': 'number', 'on': 'point', 'name': 'w'}", true);
        with("a name with escapes", "{'name': 'a\\u00e6\\n\\ud83d\\ude00', 'on': 'face', 'type': 'color', 'values': [[0, 0.5, 1, 1]]}", true);
        with("a name with half a letter", "{'name': 'a\\ud83d', 'on': 'face', 'type': 'whole', 'values': [1]}", true);
        with("a name with an escape there isn't", "{'name': 'a\\x', 'on': 'face', 'type': 'whole', 'values': [1]}", true);
        with("flags", "{'name': 'f', 'on': 'point', 'type': 'flag', 'values': [true, false, true, false]}", true);
        with("creases", "{'name': 'c', 'on': 'edge', 'type': 'number', 'edges': [[1, 0], [2, 3]], 'values': [1, 0.5]}", true);
        with("an edge twice", "{'name': 'c', 'on': 'edge', 'type': 'number', 'edges': [[1, 0], [0, 1]], 'values': [1, 0.5]}", true);
        with("no creases", "{'name': 'c', 'on': 'edge', 'type': 'vector2', 'edges': [], 'values': []}", true);
        with("no such edge", "{'name': 'c', 'on': 'edge', 'type': 'number', 'edges': [[0, 2]], 'values': [1]}", false);
        with("an edge of one", "{'name': 'c', 'on': 'edge', 'type': 'number', 'edges': [[0]], 'values': [1]}", false);
        with("an edge of three", "{'name': 'c', 'on': 'edge', 'type': 'number', 'edges': [[0, 1, 2]], 'values': [1]}", false);
        with("fewer edges", "{'name': 'c', 'on': 'edge', 'type': 'number', 'edges': [[0, 1]], 'values': [1, 2]}", false);
        with("no edges", "{'name': 'c', 'on': 'edge', 'type': 'number', 'values': [1]}", false);
        with("edges on points", "{'name': 'c', 'on': 'point', 'type': 'number', 'edges': [], 'values': [1, 2, 3, 4]}", false);
        with("too few values", "{'name': 'w', 'on': 'point', 'type': 'number', 'values': [1, 2, 3]}", false);
        with("numbers for flags", "{'name': 'f', 'on': 'face', 'type': 'flag', 'values': [1]}", false);
        with("flags for numbers", "{'name': 'f', 'on': 'face', 'type': 'number', 'values': [true]}", false);
        with("some of each", "{'name': 'f', 'on': 'point', 'type': 'number', 'values': [1, true, 2, 3]}", false);
        with("numbers for lists", "{'name': 'f', 'on': 'face', 'type': 'vector2', 'values': [1]}", false);
        with("lists for numbers", "{'name': 'f', 'on': 'face', 'type': 'number', 'values': [[1]]}", false);
        with("one list and three numbers", "{'name': 'f', 'on': 'point', 'type': 'number', 'values': [[1], 1, 1, 1]}", false);
        with("uneven lists", "{'name': 'f', 'on': 'point', 'type': 'vector2', 'values': [[1, 2], [1], [1, 2, 3], [1, 2]]}", false);
        with("too long a list", "{'name': 'f', 'on': 'face', 'type': 'color', 'values': [[1, 2, 3, 4, 5]]}", false);
        with("empty lists", "{'name': 'f', 'on': 'face', 'type': 'vector2', 'values': [[]]}", false);
        with("not whole", "{'name': 'f', 'on': 'face', 'type': 'whole', 'values': [1.5]}", false);
        with("whole but too big", "{'name': 'f', 'on': 'face', 'type': 'whole', 'values': [16777218]}", false);
        with("too big", "{'name': 'f', 'on': 'face', 'type': 'number', 'values': [1e39]}", false);
        with("no name", "{'on': 'face', 'type': 'number', 'values': [1]}", false);
        with("an empty name", "{'name': '', 'on': 'face', 'type': 'number', 'values': [1]}", false);
        with("a name that is a number", "{'name': 1, 'on': 'face', 'type': 'number', 'values': [1]}", false);
        with("no type", "{'name': 'a', 'on': 'face', 'values': [1]}", false);
        with("a strange type", "{'name': 'a', 'on': 'face', 'type': 'matrix', 'values': [1]}", false);
        with("on nothing", "{'name': 'a', 'on': 'moon', 'type': 'number', 'values': [1]}", false);
        with("two of one name", "{'name': 'a', 'on': 'face', 'type': 'number', 'values': [1]}, {'name': 'a', 'on': 'face', 'type': 'number', 'values': [1]}", false);
        with("values twice", "{'name': 'a', 'on': 'face', 'type': 'number', 'values': [1], 'values': [2]}", false);
        with("another field in it", "{'name': 'a', 'on': 'face', 'type': 'number', 'values': [1], 'note': 'x'}", false);
        row("attributes that aren't a list", QByteArray(quad) + ", 'attributes': {}", false);
    }

    void meshesAreReadAsBefore() {
        QFETCH(QByteArray, mesh);
        QFETCH(bool, taken);
        const QByteArray file = sceneWith(mesh, straight);
        QCOMPARE(takeMeshes(file).table.size(), taken ? 1 : 0);
        // A curve or a text stands alone, and never went any way but the plain one.
        const Outcome now = outcome(file), before = outcome(sceneWith(mesh, mesh.startsWith("'curve'") || mesh.startsWith("'text'") ? straight : plainly));
        QCOMPARE(now.error.args, before.error.args);
        QVERIFY(now == before);
        if (taken)
            QVERIFY(now.read);
        if (now.read && !now.objects[0].mesh.vertices.isEmpty()) {
            // The sign of a zero too, which comparing passes over.
            const QVector<QVector3D> &a = now.objects[0].mesh.vertices, &b = before.objects[0].mesh.vertices;
            QCOMPARE(std::memcmp(a.constData(), b.constData(), size_t(a.size()) * sizeof(QVector3D)), 0);
        }
    }

    // A mesh the object holds itself, as version 2 wrote it, and where the
    // rest of the file is odd.
    void scenesAreReadAsBefore() {
        const auto file = [](const QByteArray &objects, const QByteArray &more, const QByteArray &place) {
            return json("{'format': 'omablend', 'version': 2, 'objects': [" + QByteArray(objects).replace("@", place) + "]" + QByteArray(more).replace("@", place) + "}");
        };
        const QByteArray start = "{'name': 'A', 'kind': 'mesh', 'position': [0, 0, 0], 'rotation': [0, 0, 0], 'scale': [1, 1, 1], 'color': '#ffffff'";
        const QByteArray own = QByteArray(", 'mesh': {@") + quad + "}", named = ", 'mesh': 'aaaaaaaa'", table = QByteArray("{'aaaaaaaa': {@") + quad + "}}";
        const struct {
            const char *what;
            QByteArray objects, more;
            bool read, taken;
        } cases[]{
            {"its own", start + own + "}", "", true, true},
            {"its own, the second of two", start + ", 'mesh': {'vertices': 1}}, " + start + own + "}", "", false, true},
            {"two of its own", start + own + "}, " + start + own + "}", "", true, true},
            {"its own twice", start + own + own + "}", "", true, false},
            {"a table before a strange one", start + named + "}", ", 'meshes': " + table + ", 'other': [1, {'a': '}]\\\\'}]", true, true},
            {"two tables", start + named + "}", ", 'meshes': {}, 'meshes': " + table, true, false},
            {"one id twice", start + named + "}", QByteArray(", 'meshes': {'aaaaaaaa': {}, 'aaaaaaaa': {@") + quad + "}}", true, false},
            {"an id with an escape", start + named + "}", QByteArray(", 'meshes': {'aaaaaaa\\u0061': {@") + quad + "}}", true, false},
            {"no such id", start + ", 'mesh': 'bbbbbbbb'}", ", 'meshes': " + table, false, true},
            {"a broken one nobody uses", start + named + "}", QByteArray(", 'meshes': {'bbbbbbbb': {'vertices': [1]}, 'aaaaaaaa': {@") + quad + "}}", true, true},
            {"a table that is a list", start + own + "}", ", 'meshes': []", false, true},
            {"entries that aren't objects", start + own + "}, 7", "", false, true},
            {"something after it", start + own + "}", "} x", false, false},
            {"a comma too many", start + own + ",}", "", false, false},
            {"brackets crossed after it", start + own + ", 'x': [1}]}", "", false, false},
            {"nonsense after it", start + own + ", 'x': nonsense}", "", false, true},
            {"a primitive's", "{'name': 'A', 'kind': 'cube', 'position': [0, 0, 0], 'rotation': [0, 0, 0], 'scale': [1, 1, 1], 'color': '#ffffff'" + own + "}", "", true, true},
            {"a light's", "{'name': 'A', 'kind': 'sun', 'position': [0, 0, 0], 'rotation': [0, 0, 0], 'scale': [1, 1, 1], 'color': '#ffffff'" + own + "}", "", false, true},
        };
        for (const auto &one : cases) {
            const QByteArray data = file(one.objects, one.more, straight);
            const TakenMeshes taken = takeMeshes(data);
            QVERIFY2((taken.table.size() + taken.objects.size() > 0) == one.taken, one.what);
            QVERIFY2(taken.rest == data || one.taken, one.what);
            const Outcome now = outcome(data), before = outcome(file(one.objects, one.more, plainly));
            QVERIFY2(now.read == one.read, one.what);
            QVERIFY2(now == before, one.what);
        }
        // Text that is no scene at all.
        for (const char *text : {"", " ", "{", "[]", "{}", "[", "\"", "{\"", "{\"a", "{\"a\\", "{\"meshes\"", "{\"meshes\":", "{\"meshes\":{", "{\"objects\":[{\"mesh\":{",
                                 "{\"objects\":[{\"mesh\":{\"faces\":[[0", "{\"a\":\"\\", "{\"a\":nul"})
            QVERIFY2(!outcome(text).read, text);
        const QByteArray zero("{\"a\":\0}", 7);
        QVERIFY(!outcome(zero).read);
        // As deep as a file likes to go.
        QVERIFY(!outcome("{\"objects\":" + QByteArray(2000000, '[')).read);
    }

    // Any few bytes of a scene changed: whatever comes of it, it is the same
    // as the plain way.
    void brokenScenesAreReadAsBefore() {
        QRandomGenerator random(5);
        const QByteArray mesh = QByteArray(quad) + ", 'attributes': [{'edges': [[0, 1], [1, 2]], 'name': 'c\\n', 'on': 'edge', 'type': 'number', 'values': [1, 0.5]}, "
                                                   "{'name': 'uv', 'on': 'corner', 'type': 'vector2', 'values': [[0, 0], [1, 0], [1, 1], [0, 1]]}, "
                                                   "{'name': 'f', 'on': 'face', 'type': 'flag', 'values': [true]}]";
        const QByteArray a = sceneWith(mesh, straight), b = sceneWith(mesh, plainly);
        QCOMPARE(a.size(), b.size());
        const qsizetype place = b.indexOf("\"_\"");
        const QByteArray letters = "0123456789-+.eE,:[]{}\"\\ \ntrufalsn\x01\x80\xff";
        int read = 0, refused = 0, tookBroken = 0;
        for (int i = 0; i < 20000; ++i) {
            QByteArray now = a, before = b;
            for (int changes = 1 + random.bounded(2); changes > 0; --changes) {
                // Half of them in the mesh, which is where they matter.
                qsizetype at = random.bounded(2) ? random.bounded(int(place)) : place + 8 + random.bounded(int(a.size() - place - 8));
                if (at < place && at + 6 >= place)
                    at = 0;
                const char letter = letters[random.bounded(int(letters.size()))];
                now[at] = letter;
                before[at] = letter;
            }
            const Outcome x = outcome(now), y = outcome(before);
            // What isn't JSON is refused in the words Qt has for all of it.
            if (!x.read && x.error.kind == SceneError::NotJson && y.error.kind == SceneError::NotJson) {
                QJsonParseError parse;
                QJsonDocument::fromJson(now, &parse);
                QCOMPARE(x.error.args, QStringList{parse.errorString()});
                ++refused;
                continue;
            }
            if (!(x == y))
                qWarning() << now << x.error.args << y.error.args;
            QVERIFY(x == y);
            ++(x.read ? read : refused);
            tookBroken += x.read && !takeMeshes(now).table.isEmpty();
        }
        QVERIFY(read > 500 && refused > 5000 && tookBroken > 500);
    }

    // Long texts in a small object.

    void longTextsAreQuotedAsQtDoes() {
        QByteArray text = "plain \"quoted\" \\ back\nline\r\ttab\b\f\x01\x1f\x7f / \u00e6\u20ac\U0001F600 \"scene\":\"";
        const QJsonObject object{{"a", "\"scene\":\""}, {"scene", QString::fromUtf8(text)}, {"z", 1}};
        const QByteArray whole = QJsonDocument(object).toJson(QJsonDocument::Compact);
        QJsonObject around = object;
        around.insert("scene", "");
        const AroundText parts(around, "scene");
        QCOMPARE(parts.before + quotedText(text) + parts.after, whole);

        QByteArray rest = whole, taken;
        QVERIFY(takeText(&rest, "scene", &taken));
        QCOMPARE(taken, text);
        QCOMPARE(QJsonDocument::fromJson(rest).object(), around);
        // Letters by number, which Qt doesn't write but may be there.
        rest = "{\"scene\":\"\\u0041\\ud83d\\ude00\\/\\u00e6b\"}";
        QVERIFY(takeText(&rest, "scene", &taken));
        QCOMPARE(taken, QByteArray("A\U0001F600/\u00e6b"));
        for (const char *broken : {"{}", "{\"scene\":1}", "{\"scene\":\"", "{\"scene\":\"a", "{\"scene\":\"a\\", "{\"scene\":\"\\x\"}", "{\"scene\":\"\\u12\"}", "{\"scene\":\"\\u12", "{\"scene\":\"\\u1\"", "{\"scene\":\"\\u\"", "{\"scene\":\"a\nb\"}"}) {
            rest = broken;
            taken = "kept";
            QVERIFY2(!takeText(&rest, "scene", &taken), broken);
            QCOMPARE(rest, QByteArray(broken));
            QCOMPARE(taken, QByteArray("kept"));
        }
    }
};

QTEST_MAIN(SceneFileTests)
#include "scenefile_tests.moc"
