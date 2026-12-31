#include <QBuffer>
#include <QColor>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QQuaternion>
#include <QTemporaryDir>
#include <QtEndian>
#include <QElapsedTimer>
#include <QtTest>
#include <cmath>
#include <functional>

#include "attributes.h"
#include "backend.h"
#include "importparts.h"
#include "meshedit.h"
#include "picking.h"
#include "scenefile.h"
#include "sceneops.h"
#include "shownscene.h"
#include "skin.h"
#include "smoothing.h"
#include "slower.h"
#include "texcoords.h"
#include "usdexport.h"
#include "usdimport.h"

// USD import. The files are written here: text as other tools lay theirs out,
// packages of it, and crates byte by byte.

namespace {
const QByteArray upright = "#usda 1.0\n(\n    metersPerUnit = 1\n    upAxis = \"Y\"\n)\n";

// A square of side 2 facing up, the first of its corners at -1, 1.
QByteArray square(const QByteArray &name, const QByteArray &more = {}, const QByteArray &meta = {}) {
    return "def Mesh \"" + name + "\" " + meta
        + "{\n int[] faceVertexCounts = [4]\n int[] faceVertexIndices = [0, 1, 2, 3]\n"
          " point3f[] points = [(-1, 0, 1), (1, 0, 1), (1, 0, -1), (-1, 0, -1)]\n uniform token subdivisionScheme = \"none\"\n"
        + more + "\n}\n";
}

QVector3D worldOf(const SceneObject &object, int vertex) {
    return object.position + QQuaternion::fromEulerAngles(object.rotation).rotatedVector(object.scale * object.mesh.vertices[vertex]);
}

bool isNear(const QVector3D &a, const QVector3D &b, float slack = 1e-4f) { return (a - b).length() < slack; }

#define NEAR(a, b)                                                                                                                    \
    do {                                                                                                                              \
        const QVector3D got = (a), wanted = (b);                                                                                      \
        QVERIFY2(isNear(got, wanted), qPrintable(QString("%1 %2 %3 instead of %4 %5 %6").arg(got.x()).arg(got.y()).arg(got.z())      \
                                                     .arg(wanted.x()).arg(wanted.y()).arg(wanted.z())));                             \
    } while (false)

QByteArray png(const QColor &color) {
    QImage image(4, 4, QImage::Format_RGB32);
    image.fill(color);
    // Not all one, so that it is an image and not a number.
    image.setPixelColor(0, 0, color.darker(300));
    QByteArray out;
    QBuffer buffer(&out);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return out;
}

template <typename T> QByteArray bytes(T value) {
    QByteArray out(sizeof(T), Qt::Uninitialized);
    qToLittleEndian(value, out.data());
    return out;
}

// A zip with nothing compressed, as a .usdz is.
QByteArray package(const QVector<QPair<QByteArray, QByteArray>> &files) {
    QByteArray out, list;
    for (const auto &[name, data] : files) {
        const quint32 at = quint32(out.size());
        const QByteArray same = QByteArray(4, '\0') + bytes<quint32>(0) + bytes<quint32>(quint32(data.size())) + bytes<quint32>(quint32(data.size()))
            + bytes<quint16>(quint16(name.size()));
        out += QByteArray("PK\3\4\12\0\0\0\0\0", 10) + same + bytes<quint16>(0) + name + data;
        list += QByteArray("PK\1\2\12\0\12\0\0\0\0\0", 12) + same + QByteArray(12, '\0') + bytes<quint32>(at) + name;
    }
    const quint32 at = quint32(out.size());
    return out + list + QByteArray("PK\5\6\0\0\0\0", 8) + bytes<quint16>(quint16(files.size())) + bytes<quint16>(quint16(files.size()))
        + bytes<quint32>(quint32(list.size())) + bytes<quint32>(at) + bytes<quint16>(0);
}

// A crate being put together: specs, each a path, a kind and its fields.
struct Crate {
    enum { Attribute = 1, Prim = 6, Root = 7, Relationship = 8 };
    QByteArray body = QByteArray("PXR-USDC\0\10\0\0\0\0\0\0", 16) + QByteArray(72, '\0');
    QVector<QByteArray> tokens{""};
    QVector<quint32> strings;
    struct Spec {
        QByteArray path;
        int kind;
        QVector<QPair<QByteArray, quint64>> fields;
    };
    QVector<Spec> specs;

    // A run of the same bytes is said once and repeated, the rest as it is.
    static QByteArray packed(const QByteArray &data) {
        QByteArray out(1, '\0');
        const auto sequence = [&](const QByteArray &plain, qsizetype repeat, int back) {
            const auto more = [&](qsizetype length) {
                for (length -= 15; length >= 255; length -= 255)
                    out += '\xff';
                out += char(length);
            };
            const qsizetype again = repeat ? repeat - 4 : 0;
            out += char(std::min<qsizetype>(plain.size(), 15) << 4 | std::min<qsizetype>(again, 15));
            if (plain.size() >= 15)
                more(plain.size());
            out += plain;
            if (!repeat)
                return;
            out += bytes<quint16>(quint16(back));
            if (again >= 15)
                more(again);
        };
        qsizetype from = 0;
        for (qsizetype at = 1; at < data.size();) {
            qsizetype same = 0;
            while (at + same < data.size() - 5 && data[at + same] == data[at - 1])
                ++same;
            if (same >= 4) {
                sequence(data.mid(from, at - from), same, 1);
                at += same, from = at;
            }
            ++at;
        }
        sequence(data.mid(from), 0, 0);
        return out;
    }
    template <typename Whole, typename Half, typename Quarter> static QByteArray whole(const QVector<Whole> &values) {
        // No common one is looked for but nought.
        QByteArray codes((values.size() + 3) / 4, '\0'), rest;
        Whole last = 0;
        for (qsizetype i = 0; i < values.size(); ++i) {
            const Whole step = Whole(values[i] - last);
            last = values[i];
            const int code = step == 0 ? 0 : step == Quarter(step) ? 1 : step == Half(step) ? 2 : 3;
            rest += code == 0 ? QByteArray() : code == 1 ? bytes(Quarter(step)) : code == 2 ? bytes(Half(step)) : bytes(step);
            codes[i / 4] = char(codes[i / 4] | code << (2 * (i % 4)));
        }
        return packed(bytes(Whole(0)) + codes + rest);
    }
    static QByteArray sized(const QByteArray &data) { return bytes<quint64>(quint64(data.size())) + data; }
    static QByteArray list(const QVector<qint32> &values) { return sized(whole<qint32, qint16, qint8>(values)); }

    quint32 token(const QByteArray &text) {
        if (!tokens.contains(text))
            tokens << text;
        return quint32(tokens.indexOf(text));
    }
    static quint64 rep(int type, quint64 payload, int flags) { return quint64(flags) << 61 | quint64(type) << 48 | payload; }
    static constexpr int array = 4, inlined = 2, small = 1;
    quint64 word(const QByteArray &text) { return rep(11, token(text), inlined); }
    quint64 put(int type, const QByteArray &data, int flags = 0) {
        const quint64 at = quint64(body.size());
        body += data;
        return rep(type, at, flags);
    }
    quint64 real(float value) { return rep(9, qFromLittleEndian<quint32>(bytes(value).constData()), inlined); }
    quint64 wholes(const QVector<qint32> &values) {
        if (values.size() < 16) {
            QByteArray data = bytes<quint64>(quint64(values.size()));
            for (const qint32 value : values)
                data += bytes(value);
            return put(3, data, array);
        }
        return put(3, bytes<quint64>(quint64(values.size())) + list(values), array | small);
    }
    quint64 vectors(const QVector<QVector3D> &values) {
        QByteArray data = bytes<quint64>(quint64(values.size()));
        for (const QVector3D &value : values)
            data += bytes(value.x()) + bytes(value.y()) + bytes(value.z());
        return put(24, data, array);
    }

    QByteArray made() {
        // Every path with those above it, from the top down.
        QVector<QByteArray> paths{"/"};
        const std::function<void(const QByteArray &)> addPath = [&](const QByteArray &path) {
            if (paths.contains(path))
                return;
            const qsizetype cut = path.lastIndexOf(path.contains('.') ? '.' : '/');
            const QByteArray above = cut == 0 ? QByteArray("/") : path.left(cut);
            addPath(above);
            paths << path;
        };
        for (const Spec &spec : specs)
            addPath(spec.path);
        const auto aboveOf = [](const QByteArray &path) {
            const qsizetype cut = path.lastIndexOf(path.contains('.') ? '.' : '/');
            return path == "/" ? QByteArray() : cut == 0 ? QByteArray("/") : path.left(cut);
        };
        QVector<qint32> places, names, jumps;
        const std::function<void(int, bool)> walk = [&](int at, bool isLast) {
            const qsizetype mine = places.size();
            const QByteArray &path = paths[at];
            const QByteArray name = path == "/" ? QByteArray() : path.mid(aboveOf(path).size() + (aboveOf(path) == "/" ? 0 : 1));
            places << at + 1; // The first is the empty one.
            names << (path.contains('.') ? -1 : 1) * qint32(token(name));
            jumps << 0;
            QVector<int> under;
            for (int i = 0; i < paths.size(); ++i)
                if (aboveOf(paths[i]) == path)
                    under << i;
            for (int i = 0; i < under.size(); ++i)
                walk(under[i], i + 1 == under.size());
            jumps[mine] = under.isEmpty() ? (isLast ? -2 : 0) : (isLast ? -1 : qint32(places.size() - mine));
        };
        walk(0, true);

        QVector<qint32> fieldNames, sets, specPaths, specSets, specKinds;
        QByteArray fieldValues;
        for (const Spec &spec : specs) {
            specPaths << qint32(paths.indexOf(spec.path)) + 1;
            specSets << qint32(sets.size());
            specKinds << spec.kind;
            for (const auto &[name, value] : spec.fields) {
                sets << qint32(fieldNames.size());
                fieldNames << qint32(token(name));
                fieldValues += bytes(value);
            }
            sets << -1;
        }
        QVector<QPair<QByteArray, QByteArray>> sections;
        QByteArray text;
        for (const QByteArray &one : std::as_const(tokens))
            text += one + '\0';
        const QByteArray small = packed(text);
        sections << qMakePair("TOKENS", bytes<quint64>(quint64(tokens.size())) + bytes<quint64>(quint64(text.size())) + sized(small));
        QByteArray strung = bytes<quint64>(quint64(strings.size()));
        for (const quint32 one : std::as_const(strings))
            strung += bytes(one);
        sections << qMakePair("STRINGS", strung);
        sections << qMakePair("FIELDS", bytes<quint64>(quint64(fieldNames.size())) + list(fieldNames) + sized(packed(fieldValues)));
        sections << qMakePair("FIELDSETS", bytes<quint64>(quint64(sets.size())) + list(sets));
        sections << qMakePair("PATHS", bytes<quint64>(quint64(paths.size() + 1)) + bytes<quint64>(quint64(paths.size())) + list(places) + list(names) + list(jumps));
        sections << qMakePair("SPECS", bytes<quint64>(quint64(specs.size())) + list(specPaths) + list(specSets) + list(specKinds));
        QByteArray out = body, table = bytes<quint64>(quint64(sections.size()));
        for (const auto &[name, data] : std::as_const(sections)) {
            table += name.leftJustified(16, '\0') + bytes<quint64>(quint64(out.size())) + bytes<quint64>(quint64(data.size()));
            out += data;
        }
        const quint64 at = quint64(out.size());
        out.replace(16, 8, bytes(at));
        return out + table;
    }

    // A grid of squares in the XY plane under a moving Xform, Z up and in
    // centimetres.
    static QByteArray grid(int side) {
        Crate out;
        out.specs << Spec{"/", Root, {{"upAxis", out.word("Z")}, {"metersPerUnit", out.put(9, bytes(0.01))}, {"timeCodesPerSecond", out.real(30)}}};
        out.specs << Spec{"/Grid", Prim, {{"specifier", rep(42, 0, inlined)}, {"typeName", out.word("Xform")}}};
        out.specs << Spec{"/Grid.xformOpOrder", Attribute, {{"typeName", out.word("token[]")}, {"default", out.put(11, bytes<quint64>(1) + bytes(out.token("xformOp:translate")), array)}}};
        // Two times and two places: how far on each part ends comes before it.
        const quint64 times = out.put(48, bytes<quint64>(2) + bytes(0.0) + bytes(10.0));
        const quint64 still = rep(20 + 4, 0, inlined);
        const quint64 along = rep(20 + 4, 100, inlined);
        const quint64 samples = out.put(46, bytes<qint64>(8) + bytes(times) + bytes<qint64>(8) + bytes<quint64>(2) + bytes(still) + bytes(along));
        out.specs << Spec{"/Grid.xformOp:translate", Attribute, {{"typeName", out.word("float3")}, {"timeSamples", samples}}};
        out.specs << Spec{"/Grid/Grid", Prim, {{"specifier", rep(42, 0, inlined)}, {"typeName", out.word("Mesh")}}};
        QVector<QVector3D> points;
        QVector<qint32> counts, corners;
        for (int y = 0; y <= side; ++y)
            for (int x = 0; x <= side; ++x)
                points << QVector3D(x * 100, y * 100, 0);
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x) {
                const int at = y * (side + 1) + x;
                counts << 4;
                corners << at << at + 1 << at + side + 2 << at + side + 1;
            }
        out.specs << Spec{"/Grid/Grid.points", Attribute, {{"typeName", out.word("point3f[]")}, {"default", out.vectors(points)}}};
        out.specs << Spec{"/Grid/Grid.faceVertexCounts", Attribute, {{"typeName", out.word("int[]")}, {"default", out.wholes(counts)}}};
        out.specs << Spec{"/Grid/Grid.faceVertexIndices", Attribute, {{"typeName", out.word("int[]")}, {"default", out.wholes(corners)}}};
        return out.made();
    }
};
// Files that keep to the format and are made to take all the time or memory
// there is, each a few megabytes at most.
namespace Hostile {
using Make = QByteArray (*)();
QByteArray many(int count, const std::function<QByteArray(int)> &one) {
    QByteArray out;
    for (int i = 0; i < count; ++i)
        out += one(i);
    return out;
}
// So many prims that each refer to one class.
QByteArray users(const QByteArray &inside, int count = 19000, const QByteArray &meta = {}) {
    return upright + "class \"K\" (" + meta + ") {\n" + inside + "\n}\n"
        + many(count, [](int i) { return "def \"p" + QByteArray::number(i) + "\" (references = </K>) {}\n"; }) + square("Tile");
}
QByteArray prim(const QByteArray &meta, const QByteArray &inside = {}) { return upright + "def \"P\" (\n" + meta + ") {\n" + inside + "}\n" + square("Tile"); }
QByteArray one(const QByteArray &type, const QByteArray &name, const QByteArray &value) { return type + ' ' + name + " = " + value + '\n'; }

QByteArray joinedReferences() {
    return prim(many(200000, [](int) { return QByteArray("prepend references = </K>\n"); }));
}
QByteArray differentReferences() {
    return prim("references = [" + many(300000, [](int i) { return "</a" + QByteArray::number(i) + ">,"; }) + "]\n");
}
QByteArray missingFiles() {
    return prim("references = [" + many(300000, [](int i) { return "@./a" + QByteArray::number(i) + ".usda@,"; }) + "]\n");
}
QByteArray joinedTargets() {
    return prim({}, many(300000, [](int) { return QByteArray("prepend rel to = </K>\n"); }));
}
QByteArray variantSets() {
    return prim({}, many(200000, [](int i) { return "variantSet \"" + QByteArray::number(i) + "\" = { }\n"; }));
}
QByteArray deepNowhere() {
    const QByteArray deep = QByteArray("/abc").repeated(990);
    return prim("references = [" + many(4000, [&](int i) { return "</n" + QByteArray::number(i) + deep + ">,"; }) + "]\n");
}
QByteArray stepsUp() { return prim("references = <" + QByteArray("../").repeated(3000000) + "K>\n"); }
QByteArray longParent() {
    return upright + "class \"K\" {}\ndef \"" + QByteArray(2000000, 'a') + "\" {\n"
        + many(19000, [](int i) { return "def \"p" + QByteArray::number(i) + "\" (references = </K>) {}\n"; }) + "}\n" + square("Tile");
}
QByteArray longDisplayName() { return users({}, 19000, "displayName = \"" + QByteArray(5000000, 'a') + "\""); }
QByteArray longString() { return users(one("string", "userProperties:blender:object_name", '"' + QByteArray(5000000, 'a') + '"') + square("In")); }
QByteArray longType() { return users("def " + QByteArray(5000000, 'a') + " \"In\" {}\n"); }
QByteArray longChild() { return users("def \"" + QByteArray(5000000, 'a') + "\" {}\n"); }
QByteArray properties() {
    return users(many(10000, [](int i) { return one("int", "a" + QByteArray::number(i), "1"); }));
}
QByteArray targets() {
    return users(one("rel", "material:binding", "[" + many(300000, [](int i) { return "</a" + QByteArray::number(i) + ">,"; }) + "]"));
}
QByteArray transforms() {
    return users(one("double3", "xformOp:translate", "(0, 0, 0)")
                 + one("uniform token[]", "xformOpOrder", "[" + QByteArray("\"xformOp:translate\",").repeated(1000) + "]"), 100000);
}
QByteArray zigzag() {
    QByteArray in;
    for (int i = 0; i < 9999; ++i)
        in += QByteArray::number(i) + ": (" + QByteArray::number(i % 2 ? 10 - i / 2000.0 : 0) + ", 0, 0),";
    return users(one("double3", "xformOp:translate.timeSamples", "{" + in + "}") + one("uniform token[]", "xformOpOrder", "[\"xformOp:translate\"]") + square("In"), 180);
}
// One mesh of parts, each with an image laid by a primvar of its own.
QByteArray coordinates() {
    constexpr int faces = 300000, parts = 1000;
    QByteArray materials, subsets, primvars;
    for (int i = 0; i < parts; ++i) {
        const QByteArray n = QByteArray::number(i);
        materials += "def Material \"m" + n + "\" { token outputs:surface.connect = </m" + n + "/S.outputs:surface>\n"
            "def Shader \"S\" { uniform token info:id = \"UsdPreviewSurface\"\n color3f inputs:diffuseColor.connect = </m" + n + "/I.outputs:rgb> }\n"
            "def Shader \"I\" { uniform token info:id = \"UsdUVTexture\"\n asset inputs:file = @p.png@\n float2 inputs:st.connect = </m" + n + "/R.outputs:result> }\n"
            "def Shader \"R\" { uniform token info:id = \"UsdPrimvarReader_float2\"\n string inputs:varname = \"u" + n + "\" } }\n";
        subsets += "def GeomSubset \"s" + n + "\" { int[] indices = [" + n + "]\n rel material:binding = </m" + n + "> }\n";
        primvars += "texCoord2f[] primvars:u" + n + " = [(0, 0)] (interpolation = \"constant\")\n";
    }
    const QByteArray mesh = "def Mesh \"Big\" {\n int[] faceVertexCounts = [" + QByteArray("3,").repeated(faces) + "]\n int[] faceVertexIndices = ["
        + QByteArray("0,1,2,").repeated(faces) + "]\n point3f[] points = [(0, 0, 0), (1, 0, 0), (0, 1, 0)]\n" + primvars + subsets + "}\n";
    return package({{"a.usda", upright + materials + mesh}, {"p.png", png(Qt::blue)}});
}
// A package whose files are all the same piece of it.
QByteArray samePiece() {
    constexpr int count = 3000;
    const QByteArray big = "#usda 1.0\n" + QByteArray("# nothing\n").repeated(500000);
    const QByteArray root = prim("references = [" + many(count, [](int i) { return "@f" + QByteArray::number(i) + ".usda@,"; }) + "]\n");
    const auto head = [](const QByteArray &name, const QByteArray &data) {
        return QByteArray(4, '\0') + bytes<quint32>(0) + bytes<quint32>(quint32(data.size())) + bytes<quint32>(quint32(data.size())) + bytes<quint16>(quint16(name.size()));
    };
    QByteArray out, list;
    const auto entry = [&](const QByteArray &name, const QByteArray &data, quint32 at) {
        list += QByteArray("PK\1\2\12\0\12\0\0\0\0\0", 12) + head(name, data) + QByteArray(12, '\0') + bytes(at) + name;
    };
    const auto store = [&](const QByteArray &data) {
        const quint32 at = quint32(out.size());
        out += QByteArray("PK\3\4\12\0\0\0\0\0", 10) + head({}, data) + bytes<quint16>(0) + data;
        return at;
    };
    entry("root.usda", root, store(root));
    const quint32 at = store(big);
    for (int i = 0; i < count; ++i)
        entry("f" + QByteArray::number(i) + ".usda", big, at);
    const quint32 end = quint32(out.size());
    return out + list + QByteArray("PK\5\6\0\0\0\0", 8) + bytes<quint16>(count + 1) + bytes<quint16>(count + 1) + bytes<quint32>(quint32(list.size())) + bytes(end) + bytes<quint16>(0);
}
QByteArray subLayers() {
    constexpr int count = 90;
    QVector<QPair<QByteArray, QByteArray>> files;
    const auto name = [](int i) { return "l" + QByteArray::number(i) + ".usda"; };
    files << qMakePair(QByteArray("root.usda"), prim("references = [" + many(count, [&](int i) { return '@' + name(i) + "@</P>,"; }) + "]\n"));
    for (int i = 0; i < count; ++i)
        files << qMakePair(name(i), "#usda 1.0\n(\n subLayers = [" + ('@' + name(std::min(i + 1, count - 1)) + "@,").repeated(5000) + "]\n)\ndef \"P\" {}\n");
    return package(files);
}

// The same of crates, where what is said often is there once.
Crate crate() {
    Crate made;
    made.specs << Crate::Spec{"/", Crate::Root, {{"metersPerUnit", made.put(9, bytes(1.0))}, {"upAxis", made.word("Y")}}};
    return made;
}
QPair<QByteArray, quint64> isDef() { return {"specifier", Crate::rep(42, 0, Crate::inlined)}; }
QByteArray sameLongFile() {
    Crate made = crate();
    made.strings << made.token(QByteArray(1000000, 'a'));
    const QByteArray arc = bytes<quint32>(0) + bytes<quint32>(0) + bytes(0.0) + bytes(1.0) + bytes<quint64>(0);
    made.specs << Crate::Spec{"/P", Crate::Prim, {isDef(), {"references", made.put(35, '\2' + bytes<quint64>(600000) + arc.repeated(600000))}}};
    return made.made();
}
QByteArray notes() {
    Crate made = crate();
    made.strings << made.token("a.usda");
    constexpr int count = 1000000;
    const QByteArray arc = bytes<quint32>(0) + bytes<quint32>(0) + bytes(0.0) + bytes(1.0) + bytes<quint64>(count)
        + (bytes<quint32>(0) + bytes<qint64>(8) + bytes<quint64>(0)).repeated(count);
    const quint64 list = made.put(35, '\2' + bytes<quint64>(1) + arc);
    for (int i = 0; i < 3000; ++i)
        made.specs << Crate::Spec{"/p" + QByteArray::number(i), Crate::Prim, {isDef(), {"references", list}}};
    return made.made();
}
QByteArray childNames() {
    Crate made = crate();
    constexpr int count = 1000000;
    const quint64 list = made.put(41, bytes<quint64>(count) + bytes<quint32>(0).repeated(count));
    for (int i = 0; i < 120; ++i)
        made.specs << Crate::Spec{"/p" + QByteArray::number(i), Crate::Prim, {isDef(), {"primChildren", list}}};
    return made.made();
}
QByteArray emptyTokens() {
    Crate made = crate();
    for (const Crate::Spec &spec : std::as_const(made.specs))
        for (const auto &[name, value] : spec.fields)
            made.token(name);
    made.tokens += QVector<QByteArray>(3900000);
    const QByteArray one = made.made();
    QVector<QPair<QByteArray, QByteArray>> files{{"root.usda", prim("references = [" + many(24, [](int i) { return '@' + QByteArray::number(i) + ".usdc@</P>,"; }) + "]\n")}};
    for (int i = 0; i < 24; ++i)
        files << qMakePair(QByteArray::number(i) + ".usdc", one);
    return package(files);
}
// Whole numbers that go up by one take a quarter of a byte before they are
// packed, and next to nothing after.
quint64 counting(Crate *made, quint64 count) {
    const QByteArray data = Crate::packed(bytes<qint32>(1) + QByteArray(qsizetype((count + 3) / 4), '\0'));
    return made->put(3, bytes<quint64>(count) + Crate::sized(data), Crate::array | Crate::small);
}
QByteArray holes() {
    Crate made = crate();
    made.specs << Crate::Spec{"/P", Crate::Prim, {isDef(), {"typeName", made.word("Mesh")}}};
    made.specs << Crate::Spec{"/P.points", Crate::Attribute, {{"typeName", made.word("point3f[]")}, {"default", made.vectors({{0, 0, 0}, {1, 0, 0}, {0, 1, 0}})}}};
    made.specs << Crate::Spec{"/P.faceVertexCounts", Crate::Attribute, {{"typeName", made.word("int[]")}, {"default", made.wholes({3})}}};
    made.specs << Crate::Spec{"/P.faceVertexIndices", Crate::Attribute, {{"typeName", made.word("int[]")}, {"default", made.wholes({0, 1, 2})}}};
    made.specs << Crate::Spec{"/P.holeIndices", Crate::Attribute, {{"typeName", made.word("int[]")}, {"default", counting(&made, 90000000)}}};
    return made.made();
}
QByteArray unseen() {
    Crate made = crate();
    made.specs << Crate::Spec{"/P", Crate::Prim, {isDef(), {"typeName", made.word("PointInstancer")}}};
    made.specs << Crate::Spec{"/P.invisibleIds", Crate::Attribute, {{"typeName", made.word("int64[]")}, {"default", counting(&made, 90000000)}}};
    return made.made();
}
QByteArray variantsInPath() {
    Crate made = crate();
    const QByteArray deep = "/P" + QByteArray("/{a=b}").repeated(900);
    made.specs << Crate::Spec{"/P", Crate::Prim, {isDef()}};
    // Of which the paths come in the order of how deep they are.
    constexpr int count = 5000000;
    made.specs << Crate::Spec{"/P.to", Crate::Relationship, {{"targetPaths", made.put(34, '\2' + bytes<quint64>(count) + bytes<quint32>(902).repeated(count))}}};
    made.specs.insert(1, Crate::Spec{deep, 0, {}});
    return made.made();
}
// One triangle that ninety million weights hold.
QByteArray heldBy(const QVector<const char *> &names) {
    Crate made = crate();
    made.specs << Crate::Spec{"/P", Crate::Prim, {isDef(), {"typeName", made.word("Mesh")}}};
    made.specs << Crate::Spec{"/P.points", Crate::Attribute, {{"typeName", made.word("point3f[]")}, {"default", made.vectors({{0, 0, 0}, {1, 0, 0}, {0, 1, 0}})}}};
    made.specs << Crate::Spec{"/P.faceVertexCounts", Crate::Attribute, {{"typeName", made.word("int[]")}, {"default", made.wholes({3})}}};
    made.specs << Crate::Spec{"/P.faceVertexIndices", Crate::Attribute, {{"typeName", made.word("int[]")}, {"default", made.wholes({0, 1, 2})}}};
    const auto all = counting(&made, 60000000);
    for (const char *name : names)
        made.specs << Crate::Spec{name, Crate::Attribute, {{"typeName", made.word("int[]")}, {"default", all}}};
    return made.made();
}
QByteArray influences() { return heldBy({"/P.primvars:skel:jointIndices", "/P.primvars:skel:jointWeights"}); }
QByteArray manyNormals() { return heldBy({"/P.normals", "/P.primvars:normals", "/P.primvars:normals:indices"}); }
// A large mesh whose normals fit no way of shading, so that each is tried.
QByteArray wildNormals() {
    constexpr int faces = 250000;
    return upright + "def Mesh \"M\" {\n" + one("int[]", "faceVertexCounts", "[" + QByteArray("3,").repeated(faces) + "]")
        + one("int[]", "faceVertexIndices", "[" + many(3 * faces, [](int i) { return QByteArray::number(i % 3 ? 3 * (i / 3) + i % 3 : 0) + ','; }) + "]")
        + one("point3f[]", "points", "[" + many(3 * faces, [](int i) { return "(" + QByteArray::number(i % 3) + ',' + QByteArray::number(i % 7) + ',' + QByteArray::number(i / 3) + "),"; }) + "]")
        + one("normal3f[]", "normals", "[" + many(3 * faces, [](int i) { return "(" + QByteArray::number(i % 5 - 2) + ",1," + QByteArray::number(i % 3 - 1) + "),"; }) + "]") + "}\n";
}
QByteArray skeleton(const QByteArray &inside) { return "def SkelRoot \"R\" { def Skeleton \"S\" {\n" + inside + "}\n}\n"; }
QByteArray strip(const QByteArray &more) {
    return square("Held", "int[] primvars:skel:jointIndices = [0] (interpolation = \"constant\")\nfloat[] primvars:skel:jointWeights = [1] (interpolation = \"constant\")\n" + more);
}
// Joints that are each a thousand steps down, with none above them.
QByteArray deepJoints() {
    const QByteArray down = QByteArray("a/").repeated(100000);
    return upright + skeleton(one("uniform token[]", "joints", "[" + many(60, [&](int i) { return '"' + down + QByteArray::number(i) + "\","; }) + "]")) + square("Tile");
}
// Each parented to the next, all the way round, and skeletons that name themselves.
QByteArray jointCycles() {
    constexpr int count = 5000;
    const auto words = [](const std::function<int(int)> &of) { return "[" + many(count, [&](int i) { return "\"j" + QByteArray::number(of(i)) + "\","; }) + "]"; };
    return upright + skeleton(one("uniform token[]", "joints", words([](int i) { return i; })) + one("custom string[]", "userProperties:omablend:ids", words([](int i) { return i; }))
                              + one("custom string[]", "userProperties:omablend:parents", words([](int i) { return (i + 1) % count; }))
                              + one("custom float[]", "userProperties:omablend:lengths", "[" + QByteArray("1,").repeated(count) + "]")
                              + "rel skel:animationSource = </R/S>\nrel skel:skeleton = </R/S>\n") + strip("rel skel:skeleton = </Held>\nrel skel:animationSource = </Held>\n");
}
// One skeleton of many joints shown over and over.
QByteArray sharedSkeleton() {
    return users("def Skeleton \"S\" { " + one("uniform token[]", "joints", "[" + many(19000, [](int i) { return "\"j" + QByteArray::number(i) + "\","; }) + "]") + "}");
}
// Small skeletons that one animation of a great many joints moves.
QByteArray sharedWalk() {
    constexpr int count = 50000;
    return users("def Skeleton \"S\" { uniform token[] joints = [\"j0\"]\nrel skel:animationSource = </A> }") + "def SkelAnimation \"A\" {\n"
        + one("uniform token[]", "joints", "[" + many(count, [](int i) { return "\"j" + QByteArray::number(i) + "\","; }) + "]")
        + one("float3[]", "translations", "[" + QByteArray("(0,1,0),").repeated(count) + "]") + one("quatf[]", "rotations", "[" + QByteArray("(1,0,0,0),").repeated(count) + "]")
        + one("half3[]", "scales", "[" + QByteArray("(1,1,1),").repeated(count) + "]") + "}\n";
}
// Few joints that move for as long as there are frames.
QByteArray longWalk() {
    constexpr int count = 2000;
    const auto times = [](const QByteArray &one) { return "{0: [" + QByteArray(one + ",").repeated(count) + "], 9000: [" + QByteArray(one + ",").repeated(count) + "]}"; };
    const QByteArray joints = one("uniform token[]", "joints", "[" + many(count, [](int i) { return "\"j" + QByteArray::number(i) + "\","; }) + "]");
    return upright + skeleton(joints + "rel skel:animationSource = </R/S/A>\ndef SkelAnimation \"A\" {\n" + joints + one("float3[]", "translations.timeSamples", times("(0, 1, 0)"))
                              + one("quatf[]", "rotations.timeSamples", times("(1, 0, 0, 0)")) + one("half3[]", "scales.timeSamples", times("(1, 1, 1)")) + "}\n") + square("Tile");
}
// A grid of points with one shape under two thousand names.
QByteArray sameShape() {
    constexpr int points = 200000, shapes = 2000;
    return upright + "def Mesh \"M\" {\n" + one("int[]", "faceVertexCounts", "[" + QByteArray("3,").repeated(points / 3) + "]")
        + one("int[]", "faceVertexIndices", "[" + many(points / 3 * 3, [](int i) { return QByteArray::number(i) + ','; }) + "]")
        + one("point3f[]", "points", "[" + QByteArray("(0,0,0),").repeated(points) + "]")
        + one("uniform token[]", "skel:blendShapes", "[" + many(shapes, [](int i) { return "\"s" + QByteArray::number(i) + "\","; }) + "]")
        + one("rel", "skel:blendShapeTargets", "[" + QByteArray("</M/S>,").repeated(shapes) + "]")
        + "def BlendShape \"S\" { " + one("uniform vector3f[]", "offsets", "[(1,0,0)]") + one("uniform int[]", "pointIndices", "[5]") + "}\n}\n";
}
// Meshes that move point by point, with more points in all than can be held.
QByteArray sharedFlow() {
    constexpr int points = 30000;
    const QByteArray at = many(points, [](int i) { return "(" + QByteArray::number(i) + ",0,0),"; }), up = many(points, [](int i) { return "(" + QByteArray::number(i) + ",1,0),"; });
    return upright + many(12, [&](int m) {
        return "def Mesh \"M" + QByteArray::number(m) + "\" {\n" + one("int[]", "faceVertexCounts", "[" + QByteArray("3,").repeated(points / 3) + "]")
            + one("int[]", "faceVertexIndices", "[" + many(points, [](int i) { return QByteArray::number(i) + ','; }) + "]") + one("point3f[]", "points", "[" + at + "]")
            + one("point3f[]", "points.timeSamples", "{" + many(6, [&](int i) { return QByteArray::number(i) + ": [" + (i % 2 ? up : at) + "],"; }) + "}") + "}\n";
    });
}
} // namespace Hostile

// A strip four points high that three joints one above another hold. Told
// in other ways, it is the same strip.
struct Limb {
    QByteArray header = upright;
    QByteArray joints = "\"Root\", \"Root/Mid\", \"Root/Mid/Tip\"";
    QList<int> places{0, 1, 2}; // Which of the three each is.
    bool bound = true, rest = true;
    QByteArray skeleton, root, above; // More on the skeleton, the SkelRoot and the Xform over the mesh.
    QByteArray skin = "int[] primvars:skel:jointIndices = [0, 0, 0, 0, 0, 1, 0, 1, 1, 0, 1, 0, 2, 0, 2, 0] (elementSize = 2 interpolation = \"vertex\")\n"
                      "float[] primvars:skel:jointWeights = [1, 0, 1, 0, 0.5, 0.5, 0.5, 0.5, 1, 0, 1, 0, 1, 0, 1, 0] (elementSize = 2 interpolation = \"vertex\")\n";
    QByteArray binding = "rel skel:skeleton = </Man/Bones>\n";
    QByteArray motionJoints = "\"Root/Mid\", \"Root\"";
    QByteArray moves = "0: [(0, 1, 0), (0, 0, 0)], 10: [(0, 1, 0), (1, 0, 0)]", turns = "0: [(1, 0, 0, 0), (1, 0, 0, 0)], 10: [(0.70710678, 0, 0, 0.70710678), (1, 0, 0, 0)]",
               sizes = "0: [(1, 1, 1), (1, 1, 1)]";
    QByteArray points = "(-0.5,0,0), (0.5,0,0), (-0.5,1,0), (0.5,1,0), (-0.5,2,0), (0.5,2,0), (-0.5,3,0), (0.5,3,0)";
    QByteArray more; // On the mesh.
    QByteArray extra; // In the SkelRoot.

    QByteArray text() const {
        const auto matrices = [&](bool world) {
            QByteArray out;
            for (const int place : places)
                out += QByteArray(out.isEmpty() ? "" : ", ") + "((1,0,0,0), (0,1,0,0), (0,0,1,0), (0," + QByteArray::number(world ? place : place > 0) + ",0,1))";
            return out;
        };
        return header + "def SkelRoot \"Man\" {\n" + root + "def Skeleton \"Bones\" {\n uniform token[] joints = [" + joints + "]\n"
            + (bound ? "uniform matrix4d[] bindTransforms = [" + matrices(true) + "]\n" : QByteArray())
            + (rest ? "uniform matrix4d[] restTransforms = [" + matrices(false) + "]\n" : QByteArray()) + skeleton
            + (moves.isEmpty() ? QByteArray()
                               : "rel skel:animationSource = </Man/Bones/Walk>\ndef SkelAnimation \"Walk\" {\nuniform token[] joints = [" + motionJoints
                           + "]\nfloat3[] translations.timeSamples = {" + moves + "}\nquatf[] rotations.timeSamples = {" + turns
                           + "}\nhalf3[] scales.timeSamples = {" + sizes + "}\n}\n")
            + "}\n" + extra + "def Xform \"Limb\" {\n" + above + "def Mesh \"Limb\" {\n uniform token subdivisionScheme = \"none\"\nint[] faceVertexCounts = [4, 4, 4]\n"
              "int[] faceVertexIndices = [0,1,3,2, 2,3,5,4, 4,5,7,6]\npoint3f[] points = [" + points + "]\n" + skin + binding + more + "}\n}\n}\n";
    }
};

qint64 peakMb() {
    QFile status("/proc/self/status");
    if (status.open(QIODevice::ReadOnly))
        for (const QByteArray &line : status.readAll().split('\n'))
            if (line.startsWith("VmHWM"))
                return line.mid(6).simplified().split(' ').first().toLongLong() / 1024;
    return 0;
}
} // namespace

class UsdImportTests : public QObject {
    Q_OBJECT

    QTemporaryDir m_dir;
    int m_files = 0;

    // Each in a folder of its own, so that none finds another's files.
    QString write(const QByteArray &data, const QString &name = "scene.usda", bool sameFolder = false) {
        const QString folder = m_dir.filePath(QString::number(sameFolder ? m_files : ++m_files));
        const QString path = folder + '/' + name;
        QDir().mkpath(QFileInfo(path).path());
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size())
            qFatal("can't write %s", qPrintable(path));
        return path;
    }
    ObjImport import(const QByteArray &data, const QString &name = "scene.usda") { return readUsd(write(data, name)); }
    static QString whyOf(const ObjImport &model) { return model.error.args.join(' '); }
    static const SceneObject *named(const ObjImport &model, const QString &name) {
        for (const SceneObject &object : model.objects)
            if (object.name == name)
                return &object;
        return nullptr;
    }
    static bool says(const ObjImport &model, const QString &text) { return model.leftOut.join('\n').contains(text); }

private slots:
    void meshWithParts() {
        const ObjImport model = import(
            "#usda 1.0\n(\n    \"\"\"Notes, with a \"quote\" and a ) in them\"\"\"\n    defaultPrim = \"World\"\n    metersPerUnit = 0.01\n    upAxis = \"Z\"\n"
            "    customLayerData = { string a = \"b\" ; dictionary c = { int[] d = [1, 2] } }\n)\n"
            "def Xform \"World\"\n{\n"
            "  def Xform \"Table\" (kind = \"component\") {\n"
            "    double3 xformOp:translate = (100, 200, 300)\n"
            "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
            "    def Mesh \"Table\" (prepend apiSchemas = [\"MaterialBindingAPI\"]) {\n"
            "      uniform token subdivisionScheme = \"none\"\n"
            "      int[] faceVertexCounts = [3, 4]\n"
            "      int[] faceVertexIndices = [0, 1, 4, 1, 2, 3, 4]  # corners\n"
            "      point3f[] points = [(0, 0, 0), (100, 0, 0), (200, 0, 0), (200, 100, 0), (100, 100, 0), (7, 7, 7)]\n"
            "      texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1)] (interpolation = \"faceVarying\")\n"
            "      int[] primvars:st:indices = [0, 1, 2, 0, 1, 2, 2]\n"
            "      float[] primvars:wear = [0, 1, 2, 3, 4, 5] (interpolation = \"vertex\")\n"
            "      int[] creaseIndices = [1, 4]\n int[] creaseLengths = [2]\n float[] creaseSharpnesses = [2.5]\n"
            "      rel material:binding = </World/Looks/Wood>\n"
            "      def GeomSubset \"steel\" { uniform token elementType = \"face\"\n uniform token familyName = \"materialBind\"\n"
            "        int[] indices = [1]\n rel material:binding = </World/Looks/Steel> }\n"
            "    }\n  }\n"
            "  def Scope \"Looks\" {\n"
            "    def Material \"Wood\" { token outputs:surface.connect = </World/Looks/Wood/S.outputs:surface>\n"
            "      def Shader \"S\" { uniform token info:id = \"UsdPreviewSurface\"\n color3f inputs:diffuseColor = (0.5, 0.25, 0.125)\n"
            "        float inputs:roughness = 0.75\n token outputs:surface } }\n"
            "    def Material \"Steel\" { token outputs:surface.connect = </World/Looks/Steel/S.outputs:surface>\n"
            "      def Shader \"S\" { uniform token info:id = \"UsdPreviewSurface\"\n float inputs:metallic = 1\n token outputs:surface } }\n"
            "  }\n}\n");
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        QCOMPARE(model.objects.size(), 1);
        const SceneObject &table = model.objects[0];
        QCOMPARE(table.name, "Table");
        QCOMPARE(table.mesh.vertices.size(), 5);
        QCOMPARE(table.mesh.faces.size(), 2);
        // X right, Z up, and the depth the other way.
        NEAR(worldOf(table, 0), QVector3D(1, 3, -2));
        NEAR(worldOf(table, 3), QVector3D(3, 3, -3));
        NEAR(table.scale, QVector3D(1, 1, 1));
        QCOMPARE(table.material.roughness, 0.75f);
        QCOMPARE(table.parts.size(), 1);
        QCOMPARE(table.parts[0].name, "Steel");
        QCOMPARE(table.parts[0].material.metallic, 1.0f);
        const Attribute *uv = attributeNamed(table.mesh, uvName);
        QVERIFY(uv);
        QCOMPARE(uv->values, (QVector<float>{0, 0, 1, 0, 1, 1, 0, 0, 1, 0, 1, 1, 1, 1}));
        const Attribute *wear = attributeNamed(table.mesh, "wear");
        QVERIFY(wear);
        QCOMPARE(wear->values, (QVector<float>{0, 1, 2, 3, 4}));
        const Attribute *crease = attributeNamed(table.mesh, "crease");
        QVERIFY(crease);
        QCOMPARE(*std::max_element(crease->values.cbegin(), crease->values.cend()), 0.5f);
        QCOMPARE(model.leftOut, QStringList());
    }

    // It was counted by points and then read by corners, past its end.
    void unknownInterpolation() {
        const ObjImport model = import(upright + "def Mesh \"Two\" {\n int[] faceVertexCounts = [4, 4]\n int[] faceVertexIndices = [0, 1, 4, 5, 1, 2, 3, 4]\n"
            "point3f[] points = [(0, 0, 0), (1, 0, 0), (2, 0, 0), (2, 0, 1), (1, 0, 1), (0, 0, 1)]\n"
            "texCoord2f[] primvars:st = [(0, 0), (1, 0), (2, 0), (2, 1), (1, 1), (0, 1)] (interpolation = \"sideways\")\n"
            "float[] primvars:wear = [0, 1, 2, 3, 4, 5] (interpolation = \"sideways\")\n}\n");
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        QCOMPARE(model.objects.size(), 1);
        QVERIFY(!attributeNamed(model.objects[0].mesh, uvName));
        QVERIFY(!attributeNamed(model.objects[0].mesh, "wear"));
        QVERIFY2(says(model, "wear"), qPrintable(model.leftOut.join('\n')));
    }

    // Each was taken as it is, and the scene couldn't be opened once saved.
    void primvarsASceneCannotSay_data() {
        QTest::addColumn<QByteArray>("primvars");
        QTest::addColumn<int>("kept");
        const auto primvar = [](const QByteArray &type, const QByteArray &name, const QByteArray &values) {
            return type + "[] primvars:" + name + " = [" + values + "] (interpolation = \"vertex\")\n";
        };
        const QByteArray name(60, 'n');
        QTest::newRow("whole numbers a float can't hold") << primvar("int", "id", "0, 1, 2, 16777218") + primvar("int", "small", "0, 1, 2, -16777216") << 1;
        QTest::newRow("names alike once cut") << primvar("float", name + "A", "1, 2, 3, 4") + primvar("float", name + "B", "5, 6, 7, 8") << 1;
        QTest::newRow("no name") << primvar("float", "", "1, 2, 3, 4") << 0;
    }
    void primvarsASceneCannotSay() {
        QFETCH(QByteArray, primvars);
        const ObjImport model = import(upright + square("Wall", primvars));
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        QVector<SceneObject> again;
        SceneError error;
        QVERIFY2(sceneFromJson(sceneToJson(model.objects), &again, &error), qPrintable(error.args.join(' ')));
        QTEST(int(model.objects.constFirst().mesh.attributes.size()), "kept");
        QVERIFY(says(model, "Primvars"));
    }

    void transforms_data() {
        QTest::addColumn<QByteArray>("ops");
        QTest::addColumn<QVector3D>("place"); // Of the corner at 1, 0, 1.
        const auto row = [](const char *name, const QByteArray &ops, const QVector3D &place) { QTest::newRow(name) << ops << place; };
        row("moved", "double3 xformOp:translate = (1, 2, 3)|xformOp:translate", {2, 2, 4});
        // The order in the list is of matrices: the last is done first.
        row("sized then moved", "double3 xformOp:translate = (1, 2, 3)\nfloat3 xformOp:scale = (2, 1, 1)|xformOp:translate,xformOp:scale", {3, 2, 4});
        row("moved then sized", "double3 xformOp:translate = (1, 2, 3)\nfloat3 xformOp:scale = (2, 1, 1)|xformOp:scale,xformOp:translate", {4, 2, 4});
        row("about X", "float xformOp:rotateX = 90|xformOp:rotateX", {1, -1, 0});
        row("about Y", "double xformOp:rotateY = 90|xformOp:rotateY", {1, 0, -1});
        row("about Z", "half xformOp:rotateZ = 90|xformOp:rotateZ", {0, 1, 1});
        // First about X to 1, -1, 0, then Y to 0, -1, -1.
        row("XYZ", "float3 xformOp:rotateXYZ = (90, 90, 0)|xformOp:rotateXYZ", {0, -1, -1});
        // First about Y to 1, 0, -1, then X to 1, 1, 0.
        row("YXZ", "float3 xformOp:rotateYXZ = (90, 90, 0)|xformOp:rotateYXZ", {1, 1, 0});
        row("ZYX", "float3 xformOp:rotateZYX = (90, 0, 90)|xformOp:rotateZYX", {0, -1, 1});
        row("a quaternion", "quatf xformOp:orient = (0.70710678, 0, 0.70710678, 0)|xformOp:orient", {1, 0, -1});
        row("a matrix", "matrix4d xformOp:transform = ( (0, 0, -1, 0), (0, 1, 0, 0), (1, 0, 0, 0), (5, 6, 7, 1) )|xformOp:transform", {6, 6, 6});
        row("about a pivot", "float3 xformOp:translate:pivot = (1, 0, 1)\nfloat xformOp:rotateY = 77|xformOp:translate:pivot,xformOp:rotateY,!invert!xformOp:translate:pivot", {1, 0, 1});
        row("one way", "double xformOp:translateY = 4\nfloat xformOp:scaleX = 3|xformOp:translateY,xformOp:scaleX", {3, 4, 1});
        row("mirrored", "float3 xformOp:scale = (-1, 1, 1)|xformOp:scale", {-1, 0, 1});
        row("sheared", "float xformOp:rotateY = 45\nfloat3 xformOp:scale = (2, 1, 1)|xformOp:scale,xformOp:rotateY", {2.828427f, 0, 0});
        row("on its own", "double xformOp:translateY = 4|!resetXformStack!,xformOp:translateY", {1, 4, 1});
        row("not in the list", "double xformOp:translateY = 4|", {1, 0, 1});
    }
    void transforms() {
        QFETCH(QByteArray, ops);
        QFETCH(QVector3D, place);
        QByteArray order;
        for (const QByteArray &name : ops.split('|').last().split(','))
            if (!name.isEmpty())
                order += (order.isEmpty() ? "\"" : ", \"") + name + '"';
        // Under one that is moved itself, but for the one that isn't to care.
        const bool alone = ops.contains("reset");
        const ObjImport model = import(upright + "def Xform \"Up\" {\n double3 xformOp:translate = (0, 10, 0)\n uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                       + square("Tile", ops.split('|').first() + "\nuniform token[] xformOpOrder = [" + order + "]") + "}\n");
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        NEAR(worldOf(model.objects[0], 1), place + QVector3D(0, alone ? 0 : 10, 0));
    }

    void parentsAndNames() {
        const ObjImport model = import(upright
            + "def Xform \"root\" {\n def Xform \"Arm\" {\n  float xformOp:rotateY = 90\n  uniform token[] xformOpOrder = [\"xformOp:rotateY\"]\n"
            + square("Arm")
            + "  def Xform \"Pivot\" { double3 xformOp:translate = (0, 0, 2)\n uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
              "   def Xform \"Hand\" { custom string userProperties:blender:object_name = \"Left.Hand\"\n"
            + square("HandMesh") + " } }\n }\n" + square("Off", "token visibility = \"invisible\"") + square("Gone", {}, "(active = false)")
            + "over \"Ghost\" { " + square("Under") + " }\nclass \"Kind\" {" + square("Under") + " }\n"
            + square("Proxy", "uniform token purpose = \"proxy\"") + "}\n");
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        QCOMPARE(model.objects.size(), 3);
        QCOMPARE(model.objects[0].name, "Arm");
        QCOMPARE(model.objects[1].name, "Left.Hand");
        QCOMPARE(model.objects[1].parent, 1);
        NEAR(model.objects[1].position, QVector3D(2, 0, 0));
        QCOMPARE(model.objects[2].name, "Off");
        QVERIFY(!model.objects[2].visible);
        QVERIFY(says(model, "Empty prims that held others"));
        QVERIFY(says(model, "guides or stand-ins"));
    }

    void otherFiles() {
        const QString path = write("#usda 1.0\n(\n metersPerUnit = 1\n upAxis = \"Y\"\n subLayers = [ @./over.usda@ ]\n)\n"
                                   "def \"A\" (references = @parts/chair.usda@) { double3 xformOp:translate = (1, 0, 0)\n uniform token[] xformOpOrder = [\"xformOp:translate\"] }\n"
                                   "def \"B\" (instanceable = true\n prepend references = @parts/chair.usda@</Set/Stool>) {}\n"
                                   "def \"C\" (prepend payload = [@parts/chair.usda@, @parts/none.usda@]) {}\n"
                                   "def \"D\" (references = </A>) { double3 xformOp:translate = (5, 0, 0) }\n"
                                   "def \"E\" (references = @../secret.usda@) {}\n"
                                   "def \"F\" (references = @/etc/passwd@) {}\n"
                                   "def \"G\" (references = @https://example.com/a.usda@) {}\n"
                                   "def \"H\" (references = </H/Inside>) { def \"Inside\" (references = </H>) {} }\n"
                                   "def \"I\" (inherits = </_kind>) {}\n"
                                   "class \"_kind\" { " + square("Kind") + " }\n");
        write("#usda 1.0\n(\n defaultPrim = \"Chair\"\n)\ndef Xform \"Chair\" { " + square("Seat", "rel material:binding = </Chair/Red>")
                  + "def Material \"Red\" { token outputs:surface.connect = <S.outputs:surface>\n def Shader \"S\" { uniform token info:id = \"UsdPreviewSurface\"\n"
                    " color3f inputs:diffuseColor = (1, 0, 0) } } }\ndef \"Set\" { def Xform \"Stool\" { " + square("Top") + " } }\n",
              "parts/chair.usda", true);
        write("#usda 1.0\nover \"A\" { over \"Seat\" { token visibility = \"invisible\"\n float3 xformOp:scale = (3, 3, 3)\n uniform token[] xformOpOrder = [\"xformOp:scale\"] } }\n",
              "over.usda", true);
        write(upright + square("Secret"), "../secret.usda", true);
        const ObjImport model = readUsd(path);
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        QStringList names;
        for (const SceneObject &object : model.objects)
            names << object.name;
        QCOMPARE(names, (QStringList{"Seat", "Top", "Seat", "Seat", "Kind"}));
        NEAR(model.objects[0].position, QVector3D(1, 0, 0));
        // The stronger file has a word on what the weaker one brings.
        QVERIFY(!model.objects[0].visible);
        NEAR(model.objects[0].scale, QVector3D(3, 3, 3));
        QCOMPARE(model.objects[0].color, QColor(255, 0, 0));
        QCOMPARE(model.objects[2].color, QColor(255, 0, 0));
        NEAR(model.objects[3].position, QVector3D(5, 0, 0));
        for (const char *said : {"parts/none.usda (it is missing)", "secret.usda (it isn't in this file's folder)", "/etc/passwd (it isn't in this file's folder)",
                                 "https://example.com/a.usda (it is a URL"})
            QVERIFY2(says(model, said), qPrintable(model.leftOut.join('\n')));
        QVERIFY(!named(model, "Secret"));
    }

    void variants() {
        const QByteArray scene = upright + "def Xform \"Cup\" (\n variants = { string size = \"big\" }\n prepend variantSets = [\"size\"]\n) {\n variantSet \"size\" = {\n"
                                           "  \"small\" {\n" + square("Small") + " }\n  \"big\" (references = </Big>) {\n def Xform \"More\" { " + square("More") + " }\n }\n }\n}\n"
                                           "class \"Big\" { " + square("Large") + " }\n";
        ObjImport model = import(scene);
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        QCOMPARE(model.objects.size(), 2);
        QVERIFY(named(model, "Large"));
        QVERIFY(named(model, "More"));
        model = import(QByteArray(scene).replace("size = \"big\"", "size = \"small\""));
        QCOMPARE(model.objects.size(), 1);
        QCOMPARE(model.objects[0].name, "Small");
        // What refers to it has the stronger word.
        const QString path = write("#usda 1.0\n(\n metersPerUnit = 1\n)\ndef \"Mine\" (\n references = @cup.usda@</Cup>\n variants = { string size = \"small\" }\n) {}\n");
        write(scene, "cup.usda", true);
        model = readUsd(path);
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        QCOMPARE(model.objects.size(), 1);
        QCOMPARE(model.objects[0].name, "Small");
    }

    void instancer() {
        const ObjImport model = import(upright + "def PointInstancer \"Trees\" {\n rel prototypes = [</Trees/P/Oak>, </Trees/P/Fir>]\n int[] protoIndices = [0, 1, 0, 1]\n"
                                                 " point3f[] positions = [(0, 0, 0), (10, 0, 0), (20, 0, 0), (30, 0, 0)]\n quath[] orientations = [(1, 0, 0, 0), (0.7071, 0, 0.7071, 0), (1, 0, 0, 0), (1, 0, 0, 0)]\n"
                                                 " float3[] scales = [(1, 1, 1), (2, 2, 2), (1, 1, 1), (1, 1, 1)]\n int64[] invisibleIds = [3]\n"
                                                 " def Scope \"P\" { " + square("Oak") + square("Fir") + " } }\n");
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        QCOMPARE(model.objects.size(), 3);
        QCOMPARE(model.objects[1].name, "Fir");
        NEAR(model.objects[1].position, QVector3D(10, 0, 0));
        NEAR(model.objects[1].scale, QVector3D(2, 2, 2));
        QVERIFY(isNear(worldOf(model.objects[1], 1), {12, 0, -2}, 1e-2f));
        QVERIFY(!import(upright + "def PointInstancer \"T\" {\n int[] protoIndices = [5]\n point3f[] positions = [(0, 0, 0)]\n}\n" + square("A")).ok());
    }

    void texturesInAPackage() {
        const QByteArray scene = upright + square("Wall", "texCoord2f[] primvars:map = [(0, 0), (1, 0), (1, 1), (0, 1)] (interpolation = \"vertex\")\n"
                                                          "rel material:binding = </Paint>")
            + "def Material \"Paint\" { token outputs:surface.connect = </Paint/S.outputs:surface>\n token inputs:where = \"map\"\n"
              " def Shader \"S\" { uniform token info:id = \"UsdPreviewSurface\"\n color3f inputs:diffuseColor.connect = </Paint/C.outputs:rgb>\n"
              "  normal3f inputs:normal.connect = </Paint/N.outputs:rgb>\n float inputs:roughness.connect = </Paint/R.outputs:g>\n float inputs:occlusion.connect = </Paint/O.outputs:r> }\n"
              " def Shader \"O\" { uniform token info:id = \"UsdUVTexture\"\n asset inputs:file = @tex/shade.png@\n float2 inputs:st.connect = </Paint/T.outputs:result> }\n"
              " def Shader \"C\" { uniform token info:id = \"UsdUVTexture\"\n asset inputs:file = @tex/red.png@\n float4 inputs:scale = (0.5, 1, 1, 1)\n"
              "  float2 inputs:st.connect = </Paint/T.outputs:result>\n token inputs:wrapS = \"repeat\" }\n"
              " def Shader \"N\" { uniform token info:id = \"UsdUVTexture\"\n asset inputs:file = @tex/bumps.png@\n float4 inputs:scale = (2, 2, 2, 1)\n float4 inputs:bias = (-1, -1, -1, 0)\n"
              "  float2 inputs:st.connect = </Paint/T.outputs:result> }\n"
              " def Shader \"R\" { uniform token info:id = \"UsdUVTexture\"\n asset inputs:file = @tex/none.png@\n float2 inputs:st.connect = </Paint/T.outputs:result> }\n"
              " def Shader \"T\" { uniform token info:id = \"UsdTransform2d\"\n float2 inputs:in.connect = </Paint/P.outputs:result>\n float2 inputs:scale = (2, 1)\n"
              "  float inputs:rotation = 90\n float2 inputs:translation = (0.5, 0) }\n"
              " def Shader \"P\" { uniform token info:id = \"UsdPrimvarReader_float2\"\n string inputs:varname.connect = </Paint.inputs:where> }\n}\n";
        const ObjImport model = import(package({{"scene.usda", scene}, {"tex/red.png", png(Qt::red)}, {"tex/bumps.png", png(QColor(128, 128, 255))}, {"tex/shade.png", png(QColor(90, 90, 90))}}), "wall.usdz");
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        const SceneObject &wall = model.objects[0];
        QVERIFY(!wall.material.texture.image.isEmpty());
        QVERIFY(!wall.material.texture.normal.isEmpty());
        QVERIFY(wall.material.texture.roughness.isEmpty());
        QVERIFY(!wall.material.texture.occlusion.isEmpty());
        QCOMPARE(model.images.size(), 3);
        const Attribute *uv = attributeNamed(wall.mesh, uvName);
        QVERIFY(uv);
        // Sized, then turned a quarter to the left, then moved.
        const QVector<float> wanted{0.5f, 0, 0.5f, 2, -0.5f, 2, -0.5f, 0};
        for (int i = 0; i < 8; ++i)
            QVERIFY2(std::abs(uv->values[i] - wanted[i]) < 1e-5f, qPrintable(QString("%1: %2").arg(i).arg(uv->values[i])));
        QVERIFY2(says(model, "none.png (it isn't in the package)"), qPrintable(model.leftOut.join('\n')));
        QVERIFY(!says(model, "cclusion"));
    }

    void lightsAndCameras() {
        const ObjImport model = import(upright + square("Floor")
            + "def DistantLight \"Sun\" { float inputs:intensity = 3\n float xformOp:rotateX = -90\n uniform token[] xformOpOrder = [\"xformOp:rotateX\"] }\n"
              "def SphereLight \"Bulb\" { color3f inputs:color = (1, 0, 0)\n bool inputs:normalize = true }\n"
              "def SphereLight \"Beam\" { float inputs:shaping:cone:angle = 20 }\n"
              "def RectLight \"Panel\" { float inputs:width = 3\n float inputs:height = 2\n bool inputs:shadow:enable = false\n float userProperties:omablend:strength = 7 }\n"
              "def DomeLight \"Sky\" {}\n"
              "def Camera \"Eye\" { float focalLength = 35\n float verticalAperture = 24\n float focusDistance = 4\n float fStop = 2\n bool userProperties:omablend:renders = 1 }\n"
              "def Camera \"Flat\" { token projection = \"orthographic\"\n float verticalAperture = 24\n float horizontalAperture = 32 }\n");
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        QCOMPARE(model.objects.size(), 7);
        QCOMPARE(named(model, "Sun")->kind, "sun");
        NEAR(QQuaternion::fromEulerAngles(named(model, "Sun")->rotation).rotatedVector({0, 0, -1}), QVector3D(0, -1, 0));
        QCOMPARE(named(model, "Bulb")->kind, "point");
        QCOMPARE(named(model, "Bulb")->color, QColor(255, 0, 0));
        QCOMPARE(named(model, "Beam")->kind, "spot");
        QCOMPARE(named(model, "Beam")->spotAngle, 40.0f);
        const SceneObject &panel = *named(model, "Panel");
        QCOMPARE(panel.kind, "area");
        QCOMPARE(panel.panel.width, 3.0f);
        QCOMPARE(panel.panel.height, 2.0f);
        QCOMPARE(panel.strength, 7.0f);
        QVERIFY(!panel.castsShadow);
        const SceneObject &eye = *named(model, "Eye");
        QVERIFY(std::abs(eye.fieldOfView - 37.8493f) < 0.001f);
        QCOMPARE(eye.focus, 4.0f);
        QCOMPARE(eye.blur, 1.75f);
        QVERIFY(eye.activeCamera);
        QVERIFY(says(model, "DomeLight"));
        // Its film is in tenths of a unit.
        QCOMPARE(named(model, "Flat")->parallelHeight, 2.4f);
        QCOMPARE(eye.parallelHeight, 0.0f);
    }

    // One that shrinks to nothing can't say where what it carries is, and that
    // goes by itself from there on. It was once asked for again without end, and
    // the program fell over a scene it had written itself.
    void carriedBySomethingThatVanishes() {
        const ObjImport model = import("#usda 1.0\n(\n metersPerUnit = 1\n upAxis = \"Y\"\n timeCodesPerSecond = 24\n startTimeCode = 1\n endTimeCode = 11\n)\n"
                                       "def Xform \"Body\" { float3 xformOp:scale.timeSamples = { 1: (1, 1, 1), 11: (0, 1, 1) }\n"
                                       " uniform token[] xformOpOrder = [\"xformOp:scale\"]\n" + square("Body")
                                       + " def Xform \"Rider\" { double3 xformOp:translate.timeSamples = { 1: (0, 1, 0), 11: (0, 3, 0) }\n"
                                         " uniform token[] xformOpOrder = [\"xformOp:translate\"]\n" + square("Rider") + " }\n}\n");
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        const SceneObject &rider = *named(model, "Rider");
        QCOMPARE(rider.parent, 0);
        QVector3D end;
        for (const Track &track : rider.tracks)
            if (track.channel == Channel::Position)
                QVERIFY(valueAt(track, 11, &end));
        NEAR(end, QVector3D(0, 3, 0));
    }

    void motion() {
        const QByteArray scene = "#usda 1.0\n(\n metersPerUnit = 1\n upAxis = \"Y\"\n timeCodesPerSecond = 30\n startTimeCode = 1\n endTimeCode = 21\n)\n"
                                 "def Xform \"Body\" { double3 xformOp:translate.timeSamples = { 1: (0, 0, 0), 11: (10, 0, 0), 21: (10, 5, 0), }\n"
                                 " uniform token[] xformOpOrder = [\"xformOp:translate\"]\n" + square("Body")
            + " def Xform \"Wheel\" { float xformOp:rotateX.timeSamples = { 1: 0, 21: 720 }\n uniform token[] xformOpOrder = [\"xformOp:rotateX\"]\n" + square("Wheel") + " }\n"
            + square("Rider") + "}\n";
        const ObjImport model = import(scene);
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        QVERIFY(model.keyed);
        QCOMPARE(model.timing.fps, 30);
        QCOMPARE(model.timing.first, 1);
        QCOMPARE(model.timing.last, 21);
        const SceneObject &body = *named(model, "Body"), &wheel = *named(model, "Wheel");
        QCOMPARE(body.tracks.size(), 1);
        QCOMPARE(body.tracks[0].channel, Channel::Position);
        // As many keys as there are turns in it, and no more.
        QCOMPARE(body.tracks[0].keys.size(), 3);
        QCOMPARE(body.tracks[0].keys[1].frame, 11);
        NEAR(body.tracks[0].keys[1].value, QVector3D(10, 0, 0));
        // It is carried, and only turns itself: twice round, not none.
        QCOMPARE(wheel.tracks.size(), 1);
        QCOMPARE(wheel.tracks[0].channel, Channel::Rotation);
        QVector3D half;
        QVERIFY(valueAt(wheel.tracks[0], 1.625, &half));
        QVERIFY(std::abs(half.x() - 22.5f) < 0.01f);
        QVERIFY(std::abs(std::abs(wheel.tracks[0].keys.last().value.x()) - 720) < 0.1f);
        QVERIFY(named(model, "Rider")->tracks.isEmpty());

        // The scene takes the speed with the keys, in the one step.
        Backend backend;
        const QString path = write(scene);
        QVERIFY(backend.importModel(path));
        QCOMPARE(backend.timing().fps, 30);
        QCOMPARE(backend.timing().last, 21);
        QVERIFY(backend.importModel(path));
        backend.undo();
        backend.undo();
        QVERIFY(backend.timing() == Timing());
    }

    void movedAsAnOperation() {
        const QString path = write(upright + square("Top", "float xformOp:rotateX.timeSamples = { 0: 0, 10: 90 }\ndouble3 xformOp:translate.timeSamples = { 0: (0, 0, 0), 10: (1, 0, 0) }\n"
                                                           "uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:rotateX\"]"));
        Backend backend;
        const QJsonArray ops{QJsonObject{{"op", "import"}, {"file", path}, {"position", QJsonArray{0, 5, 0}}, {"rotation", QJsonArray{0, 90, 0}}, {"scale", 2}}};
        QJsonArray results;
        QString error;
        int failedAt = 0;
        QVERIFY2(applyOps(backend, ops, &results, &error, &failedAt), qPrintable(error));
        const SceneObject &top = backend.storedObjects().last();
        QCOMPARE(top.tracks.size(), 2);
        for (const Track &track : top.tracks) {
            QVector3D value;
            QVERIFY(valueAt(track, 10, &value));
            if (track.channel == Channel::Position) {
                NEAR(value, QVector3D(0, 5, -2));
            } else {
                // Its +Z has gone to -Y, whichever way the whole is turned.
                NEAR(QQuaternion::fromEulerAngles(value).rotatedVector({0, 0, 1}), QVector3D(0, -1, 0));
            }
        }
    }

    void crate() {
        const ObjImport model = import(Crate::grid(20), "grid.usdc");
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        QCOMPARE(model.objects.size(), 1);
        const SceneObject &grid = model.objects[0];
        QCOMPARE(grid.name, "Grid");
        QCOMPARE(grid.mesh.vertices.size(), 441);
        QCOMPARE(grid.mesh.faces.size(), 400);
        QCOMPARE(QVector<int>(grid.mesh.faces[399].begin(), grid.mesh.faces[399].end()), (QVector<int>{418, 419, 440, 439}));
        NEAR(worldOf(grid, 440), QVector3D(20, 0, -20));
        QCOMPARE(model.timing.fps, 30);
        QCOMPARE(grid.tracks.size(), 1);
        NEAR(grid.tracks[0].keys.last().value, QVector3D(1, 0, 0));
        // The same by its bytes, whatever its name ends in, and in a package.
        QVERIFY(import(Crate::grid(3), "grid.usd").ok());
        QVERIFY(import(package({{"grid.usdc", Crate::grid(3)}}), "grid.usdz").ok());
    }

    void crateOfReferences() {
        // Each of a file with no prim in it said, and not in the order of
        // their names.
        Crate made;
        const auto prim = [&](const QByteArray &path, const QByteArray &file) {
            const quint32 string = quint32(made.strings.size());
            made.strings << made.token(file);
            const quint64 arc = made.put(35, '\2' + bytes<quint64>(1) + bytes(string) + bytes<quint32>(0) + bytes(0.0) + bytes(1.0) + bytes<quint64>(0));
            made.specs << Crate::Spec{path, Crate::Prim, {{"specifier", Crate::rep(42, 0, Crate::inlined)}, {"references", arc}}};
        };
        const quint64 order = made.put(41, bytes<quint64>(2) + bytes(made.token("Second")) + bytes(made.token("First")));
        made.specs << Crate::Spec{"/", Crate::Root, {{"metersPerUnit", made.put(9, bytes(1.0))}, {"upAxis", made.word("Y")}, {"primChildren", order}}};
        prim("/First", "one.usda");
        prim("/Second", "two.usda");
        const QString path = write(made.made(), "all.usdc");
        for (const QByteArray name : {"one", "two"})
            write("#usda 1.0\n(\n defaultPrim = \"T\"\n)\ndef \"T\" { " + square(name) + " }\n", name + ".usda", true);
        const ObjImport model = readUsd(path);
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        QCOMPARE(model.objects.size(), 2);
        QCOMPARE(model.objects[0].name, "two");
        QCOMPARE(model.objects[1].name, "one");
    }

    // One long name said over and over is a small file that would fill the
    // memory, each path being written out.
    void longNamesOverAndOver() {
        const QByteArray prim = "/" + QByteArray(100 * 1000, 'a');
        constexpr int times = 200 * 1000;
        for (const bool inReferences : {false, true}) {
            Crate made;
            made.specs << Crate::Spec{"/", Crate::Root, {{"metersPerUnit", made.put(9, bytes(1.0))}, {"upAxis", made.word("Y")}}};
            // The empty path is the first, and the top the second.
            const QByteArray one = inReferences ? bytes<quint32>(0) + bytes<quint32>(2) + bytes(0.0) + bytes(1.0) + bytes<quint64>(0) : bytes<quint32>(2);
            made.strings << 0;
            const quint64 list = made.put(inReferences ? 35 : 34, '\2' + bytes<quint64>(times) + one.repeated(times));
            made.specs << Crate::Spec{prim, Crate::Prim, {{"specifier", Crate::rep(42, 0, Crate::inlined)}}};
            if (inReferences)
                made.specs.last().fields << qMakePair(QByteArray("references"), list);
            else
                made.specs << Crate::Spec{prim + ".to", Crate::Relationship, {{"targetPaths", list}}};
            const ObjImport model = import(made.made(), "long.usdc");
            QVERIFY(!model.ok());
            QVERIFY2(whyOf(model).contains("more than Omablend imports"), qPrintable(whyOf(model)));
        }
    }

    // Whatever it is made for, a file is read or refused soon, and without
    // taking the memory of the computer.
    void hostile_data() {
        QTest::addColumn<Hostile::Make>("make");
        QTest::addColumn<QString>("name");
        QTest::newRow("joinedReferences") << &Hostile::joinedReferences << "scene.usda";
        QTest::newRow("differentReferences") << &Hostile::differentReferences << "scene.usda";
        QTest::newRow("missingFiles") << &Hostile::missingFiles << "scene.usda";
        QTest::newRow("joinedTargets") << &Hostile::joinedTargets << "scene.usda";
        QTest::newRow("variantSets") << &Hostile::variantSets << "scene.usda";
        QTest::newRow("deepNowhere") << &Hostile::deepNowhere << "scene.usda";
        QTest::newRow("stepsUp") << &Hostile::stepsUp << "scene.usda";
        QTest::newRow("longParent") << &Hostile::longParent << "scene.usda";
        QTest::newRow("longDisplayName") << &Hostile::longDisplayName << "scene.usda";
        QTest::newRow("longString") << &Hostile::longString << "scene.usda";
        QTest::newRow("longType") << &Hostile::longType << "scene.usda";
        QTest::newRow("longChild") << &Hostile::longChild << "scene.usda";
        QTest::newRow("properties") << &Hostile::properties << "scene.usda";
        QTest::newRow("targets") << &Hostile::targets << "scene.usda";
        QTest::newRow("transforms") << &Hostile::transforms << "scene.usda";
        QTest::newRow("zigzag") << &Hostile::zigzag << "scene.usda";
        QTest::newRow("coordinates") << &Hostile::coordinates << "scene.usdz";
        QTest::newRow("samePiece") << &Hostile::samePiece << "scene.usdz";
        QTest::newRow("subLayers") << &Hostile::subLayers << "scene.usdz";
        QTest::newRow("sameLongFile") << &Hostile::sameLongFile << "scene.usdc";
        QTest::newRow("notes") << &Hostile::notes << "scene.usdc";
        QTest::newRow("childNames") << &Hostile::childNames << "scene.usdc";
        QTest::newRow("emptyTokens") << &Hostile::emptyTokens << "scene.usdz";
        QTest::newRow("holes") << &Hostile::holes << "scene.usdc";
        QTest::newRow("unseen") << &Hostile::unseen << "scene.usdc";
        QTest::newRow("influences") << &Hostile::influences << "scene.usdc";
        QTest::newRow("manyNormals") << &Hostile::manyNormals << "scene.usdc";
        QTest::newRow("wildNormals") << &Hostile::wildNormals << "scene.usda";
        QTest::newRow("deepJoints") << &Hostile::deepJoints << "scene.usda";
        QTest::newRow("jointCycles") << &Hostile::jointCycles << "scene.usda";
        QTest::newRow("sharedSkeleton") << &Hostile::sharedSkeleton << "scene.usda";
        QTest::newRow("sharedWalk") << &Hostile::sharedWalk << "scene.usda";
        QTest::newRow("longWalk") << &Hostile::longWalk << "scene.usda";
        QTest::newRow("sameShape") << &Hostile::sameShape << "scene.usda";
        QTest::newRow("sharedFlow") << &Hostile::sharedFlow << "scene.usda";
        QTest::newRow("variantsInPath") << &Hostile::variantsInPath << "scene.usdc";
    }
    void hostile() {
        QFETCH(Hostile::Make, make);
        QFETCH(QString, name);
        const QString path = write(make(), name);
        QFile forget("/proc/self/clear_refs");
        if (forget.open(QIODevice::WriteOnly))
            forget.write("5"), forget.close();
        const qint64 before = peakMb();
        QElapsedTimer timer;
        timer.start();
        const ObjImport model = readUsd(path);
        const qint64 took = timer.elapsed(), grown = peakMb() - before;
        qInfo("%lld ms, %lld MB, a file of %lld KB: %s", took, grown, QFileInfo(path).size() / 1024, model.ok() ? "read" : qPrintable(whyOf(model).right(90)));
        QVERIFY2(took < 20000 * slower, qPrintable(QString::number(took)));
        QVERIFY2(grown < 1300 * (slower > 1 ? 3 : 1), qPrintable(QString::number(grown)));
    }

    // A tent whose two sides meet at 60 degrees, so that flat and smooth differ
    // and what is sharp from 40 is as flat. "f" stands for the two sides' own
    // normals and "r" for the one they share along the ridge.
    static QByteArray tent(QByteArray more, const QByteArray &scheme = "none") {
        more.replace("f0", "(-0.5, 0.8660254, 0)").replace("f1", "(0.5, 0.8660254, 0)").replace("rr", "(0, 1, 0)");
        return upright + "def Mesh \"Tent\" {\nint[] faceVertexCounts = [4, 4]\nint[] faceVertexIndices = [0, 1, 4, 3, 1, 2, 5, 4]\n"
            "point3f[] points = [(-0.8660254, 0, 1), (0, 0.5, 1), (0.8660254, 0, 1), (-0.8660254, 0, -1), (0, 0.5, -1), (0.8660254, 0, -1)]\n"
            + (scheme.isEmpty() ? QByteArray() : "uniform token subdivisionScheme = \"" + scheme + "\"\n") + more + "\n}\n";
    }
    void normalsChooseTheShading_data() {
        QTest::addColumn<QByteArray>("file");
        QTest::addColumn<Shading>("shading");
        QTest::addColumn<QString>("said");
        const QByteArray smooth = "f0, rr, rr, f0, rr, f1, f1, rr", flat = "f0, f0, f0, f0, f1, f1, f1, f1";
        QTest::newRow("points") << tent("normal3f[] normals = [f0, rr, f1, f0, rr, f1]") << Shading::Smooth << "";
        QTest::newRow("varying") << tent("normal3f[] normals = [f0, rr, f1, f0, rr, f1] (interpolation = \"varying\")") << Shading::Smooth << "";
        QTest::newRow("corners, smooth") << tent("normal3f[] normals = [" + smooth + "] (interpolation = \"faceVarying\")") << Shading::Smooth << "";
        QTest::newRow("corners, sharp") << tent("normal3f[] normals = [" + flat + "] (interpolation = \"faceVarying\")") << Shading::Auto << "";
        QTest::newRow("faces") << tent("normal3f[] normals = [f0, f1] (interpolation = \"uniform\")") << Shading::Flat << "";
        const QByteArray indexed = "normal3f[] primvars:normals = [rr, f1, f0] (interpolation = \"faceVarying\")\nint[] primvars:normals:indices = [2, 0, 0, 2, 0, 1, 1, 0]\n";
        QTest::newRow("indexed") << tent(indexed) << Shading::Smooth << "";
        QTest::newRow("a primvar before the other") << tent(indexed + "normal3f[] normals = [f0, f1] (interpolation = \"uniform\")") << Shading::Smooth << "";
        QTest::newRow("long ones") << tent("normal3f[] normals = [(-5e29, 8.660254e29, 0), rr, f1, f0, rr, f1]") << Shading::Smooth << "";
        QTest::newRow("inwards") << tent(QByteArray("normal3f[] normals = [f0, rr, f1, f0, rr, f1]").replace("rr", "(0, -1, 0)").replace("f0", "(0.5, -0.8660254, 0)").replace("f1", "(-0.5, -0.8660254, 0)"))
                                 << Shading::Smooth << "";
        QTest::newRow("one for all") << tent("normal3f[] normals = [rr] (interpolation = \"constant\")") << Shading::Smooth << "nearest to them: \"Tent\"";
        QTest::newRow("none") << tent("") << Shading::Flat << "";
        QTest::newRow("none, bilinear") << tent("", "bilinear") << Shading::Flat << "";
        QTest::newRow("none, subdivided") << tent("", "catmullClark") << Shading::Smooth << "";
        QTest::newRow("none, nothing said") << tent("", "") << Shading::Smooth << "";
        QTest::newRow("subdivided, but sharp") << tent("normal3f[] normals = [f0, f1] (interpolation = \"uniform\")", "") << Shading::Flat << "";
        QTest::newRow("by our word") << tent("custom string userProperties:omablend:shading = \"auto\"\nnormal3f[] normals = [f0, f1] (interpolation = \"uniform\")") << Shading::Auto << "";
        QTest::newRow("not by our word") << tent("custom string userProperties:omablend:shading = \"auto\"\nnormal3f[] normals = [f0, rr, f1, f0, rr, f1]") << Shading::Smooth << "";
        const QString lost = "The normals of these were left out, as they aren't a direction for each point, face or corner: \"Tent\".";
        QTest::newRow("too few") << tent("normal3f[] normals = [f0, rr, f1]") << Shading::Auto << lost;
        QTest::newRow("too many") << tent("normal3f[] normals = [f0, f1, f1] (interpolation = \"uniform\")") << Shading::Auto << lost;
        QTest::newRow("not a number") << tent("normal3f[] normals = [f0, rr, f1, f0, (0, nan, 0), f1]") << Shading::Auto << lost;
        QTest::newRow("without end") << tent("normal3f[] normals = [f0, rr, f1, f0, (0, inf, 0), f1]") << Shading::Auto << lost;
        QTest::newRow("no length") << tent("normal3f[] normals = [f0, rr, f1, f0, (0, 0, 0), f1]") << Shading::Auto << lost;
        QTest::newRow("an index too far") << tent(QByteArray(indexed).replace("1, 1, 0]", "1, 3, 0]")) << Shading::Auto << lost;
        QTest::newRow("an index before the first") << tent(QByteArray(indexed).replace("1, 1, 0]", "1, -1, 0]")) << Shading::Auto << lost;
        QTest::newRow("too few indices") << tent(QByteArray(indexed).replace("1, 1, 0]", "1]")) << Shading::Auto << lost;
        QTest::newRow("of two numbers") << tent("float2[] normals = [(0, 1), (0, 1), (0, 1), (0, 1), (0, 1), (0, 1)]") << Shading::Auto << lost;
        QTest::newRow("on something else") << tent("normal3f[] normals = [f0, f1] (interpolation = \"sideways\")") << Shading::Auto << lost;
    }
    void normalsChooseTheShading() {
        QFETCH(QByteArray, file);
        QFETCH(Shading, shading);
        QFETCH(QString, said);
        const ObjImport model = import(file);
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        QCOMPARE(model.objects.size(), 1);
        QCOMPARE(shadingName(model.objects[0].material.shading), shadingName(shading));
        const QString left = model.leftOut.join('\n');
        QVERIFY2(said.isEmpty() ? !left.contains("Tent") : left.contains(said), qPrintable(left));
    }

    // Written by Blender 5.3: a ball of facets, a smooth one, a can that is
    // sharp at its rims, a nut that is smooth round its corners of 60 degrees
    // and sharp at its rims, and a can that is smooth on one half.
    void readsTheShadingOfBlender() {
        const ObjImport model = readUsd(QFINDTESTDATA("blender_shading.usda"));
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        for (const auto &[name, shading] : {std::pair("Facets", "flat"), std::pair("Round", "smooth"), std::pair("Can", "auto")}) {
            const SceneObject *is = named(model, name);
            QVERIFY(is);
            QCOMPARE(shadingName(is->material.shading), QString(shading));
        }
        QVERIFY2(!says(model, "normals"), qPrintable(model.leftOut.join('\n')));
        // The nut's two rims, and of the can one half and what parts it from the other.
        for (const char *name : {"Nut", "Half"}) {
            const SceneObject *is = named(model, name);
            QVERIFY(is);
            QCOMPARE(shadingName(is->material.shading), QString("smooth"));
            const QVector<float> *marks = sharpMarks(is->mesh);
            QVERIFY(marks && attributesFit(is->mesh));
            QVERIFY(marks->contains(0));
        }
        const SceneObject &object = *named(model, "Nut");
        const PolyMesh &nut = object.mesh;
        const QVector<MeshEdge> edges = meshEdges(nut);
        for (qsizetype e = 0; e < edges.size(); ++e) {
            const QVector3D along = worldOf(object, edges[e].b) - worldOf(object, edges[e].a);
            QCOMPARE(sharpMarks(nut)->at(e) != 0, std::abs(along.y()) < 1e-4f);
        }
    }

    // Marks as Omablend writes them, those that can't be, and those the normals
    // don't bear out.
    void ownMarks_data() {
        QTest::addColumn<QByteArray>("edges");
        QTest::addColumn<int>("marks");
        QTest::newRow("the ridge") << QByteArray("[1, 4]") << 1;
        QTest::newRow("turned round, and twice") << QByteArray("[4, 1, 1, 4]") << 1;
        QTest::newRow("not there") << QByteArray("[1, 4, 0, 5, 1, 1]") << 1;
        QTest::newRow("out of range") << QByteArray("[1, 4, -1, 2, 6, 7, 2147483647, -2147483648, 0]") << 1;
        // The normals alone say it is parted, which auto does.
        QTest::newRow("none") << QByteArray("[]") << 0;
        QTest::newRow("only wrong ones") << QByteArray("[77, 78]") << 0;
    }
    void ownMarks() {
        QFETCH(QByteArray, edges);
        QFETCH(int, marks);
        const ObjImport model = import(tent("custom string userProperties:omablend:shading = \"smooth\"\ncustom int[] userProperties:omablend:sharpEdges = " + edges
                                            + "\nnormal3f[] normals = [f0, f1] (interpolation = \"uniform\")"));
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        const QVector<float> *sharp = sharpMarks(model.objects[0].mesh);
        QCOMPARE(sharp ? int(sharp->count(1)) : 0, marks);
        QCOMPARE(shadingName(model.objects[0].material.shading), QString(marks ? "smooth" : "auto"));
        // Of a word they can't be, and with normals that are smooth.
        QVERIFY(import(tent("custom string userProperties:omablend:shading = \"smooth\"\ncustom string userProperties:omablend:sharpEdges = \"all\"\n"
                            "normal3f[] normals = [f0, f1] (interpolation = \"uniform\")")).ok());
        const ObjImport round = import(tent("custom string userProperties:omablend:shading = \"smooth\"\ncustom int[] userProperties:omablend:sharpEdges = [1, 4]\n"
                                            "normal3f[] normals = [f0, rr, f1, f0, rr, f1]"));
        QVERIFY(round.ok() && !sharpMarks(round.objects[0].mesh));
        QCOMPARE(shadingName(round.objects[0].material.shading), QString("smooth"));
        // A primvar of the same name that is something else stays what it was.
        const ObjImport other = import(tent("float[] primvars:sharp = [1, 2, 3, 4, 5, 6] (interpolation = \"vertex\")\nnormal3f[] normals = [f0, rr, f1, f0, rr, f1]"));
        QVERIFY(other.ok());
        QCOMPARE(other.objects[0].mesh.attributes.size(), 1);
        QCOMPARE(other.objects[0].mesh.attributes[0].on, AttributeOn::Point);
    }

    // What Omablend shades in each of its ways comes back so, also where two of
    // them look alike until the mesh bends, and goes out again as large.
    void shadingComesBack() {
        Backend backend;
        QJsonArray ops;
        for (const char *kind : {"cube", "sphere", "cylinder", "plane"})
            for (const char *shading : {"auto", "flat", "smooth"})
                ops << QJsonObject{{"op", "add"}, {"kind", kind}, {"name", QString("%1 %2").arg(kind, shading)}, {"shading", shading}};
        QJsonArray results;
        QString why;
        int failedAt = 0;
        QVERIFY2(applyOps(backend, ops, &results, &why, &failedAt), qPrintable(why));
        const QString path = write({}, "ways.usda"), again = write({}, "again.usda");
        QVERIFY(backend.exportUsd(path));
        const ObjImport model = readUsd(path);
        QVERIFY2(model.ok() && model.leftOut.isEmpty(), qPrintable(whyOf(model) + model.leftOut.join('\n')));
        for (const SceneObject &object : model.objects)
            QCOMPARE(object.name.section(' ', 1), shadingName(object.material.shading));
        const Timing timing;
        QVERIFY2(writeUsd(sceneOf(model), {timing}, again, &why), qPrintable(why));
        QVERIFY(std::abs(double(QFileInfo(again).size()) / double(QFileInfo(path).size()) - 1) < 0.02);
    }

    void thereAndBack_data() {
        QTest::addColumn<QString>("name");
        QTest::newRow("text") << "scene.usda";
        QTest::newRow("package") << "scene.usdz";
    }
    void thereAndBack() {
        QFETCH(QString, name);
        Backend backend;
        const QJsonArray ops{
            QJsonObject{{"op", "add"}, {"kind", "cube"}, {"name", "Body"}, {"position", QJsonArray{1, 2, 3}}, {"rotation", QJsonArray{20, 30, 40}}, {"scale", QJsonArray{1, 2, 0.5}},
                        {"color", "#336699"}, {"roughness", 0.3}, {"metallic", 0.6}},
            QJsonObject{{"op", "add"}, {"kind", "sphere"}, {"name", "Head"}, {"position", QJsonArray{1, 4, 3}}, {"parent", "Body"}, {"transmission", 0.5}, {"ior", 1.33}},
            QJsonObject{{"op", "add"}, {"kind", "spot"}, {"name", "Lamp"}, {"position", QJsonArray{0, 5, 0}}, {"strength", 4}, {"spotAngle", 33}},
            QJsonObject{{"op", "key"}, {"object", "Body"}, {"channel", "position"}, {"frame", 1}},
            QJsonObject{{"op", "key"}, {"object", "Body"}, {"channel", "position"}, {"frame", 30}, {"value", QJsonArray{4, 2, 3}}},
            QJsonObject{{"op", "key"}, {"object", "Body"}, {"channel", "rotation"}, {"frame", 1}},
            QJsonObject{{"op", "key"}, {"object", "Body"}, {"channel", "rotation"}, {"frame", 30}, {"value", QJsonArray{20, 200, 40}}}};
        QJsonArray results;
        QString error;
        int failedAt = 0;
        QVERIFY2(applyOps(backend, ops, &results, &error, &failedAt), qPrintable(error));
        const QString path = QFileInfo(write({}, name)).filePath();
        QVERIFY(backend.exportUsd(path));
        const ObjImport model = readUsd(path);
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        for (const SceneObject &was : backend.storedObjects()) {
            if (was.name != "Body" && was.name != "Head" && was.name != "Lamp")
                continue;
            const SceneObject *is = named(model, was.name);
            QVERIFY2(is, qPrintable(was.name));
            NEAR(is->position, was.position);
            QVERIFY(std::abs(QQuaternion::dotProduct(QQuaternion::fromEulerAngles(is->rotation), QQuaternion::fromEulerAngles(was.rotation))) > 0.99999f);
            if (was.hasMesh()) {
                NEAR(is->scale, was.scale);
                QCOMPARE(is->mesh.vertices.size(), was.mesh.vertices.size());
                NEAR(worldOf(*is, 5), worldOf(was, 5));
                QCOMPARE(is->color, was.color);
                QVERIFY(std::abs(is->material.roughness - was.material.roughness) < 1e-4);
                QVERIFY(std::abs(is->material.metallic - was.material.metallic) < 1e-4);
                QVERIFY(std::abs(is->material.transmission - was.material.transmission) < 1e-4);
                QVERIFY(std::abs(is->material.ior - was.material.ior) < 1e-4);
            }
        }
        QCOMPARE(named(model, "Lamp")->strength, 4.0f);
        QCOMPARE(named(model, "Lamp")->spotAngle, 33.0f);
        QCOMPARE(model.objects[named(model, "Head")->parent - 1].name, "Body");
        QVERIFY(named(model, "Head")->tracks.isEmpty());
        const SceneObject &body = *named(model, "Body");
        for (const Track &track : body.tracks) {
            QVector3D was, is;
            for (const SceneObject &object : backend.storedObjects())
                if (object.name == "Body")
                    for (const Track &other : object.tracks)
                        if (other.channel == track.channel)
                            QVERIFY(valueAt(other, 17, &was));
            QVERIFY(valueAt(track, 17, &is));
            if (track.channel == Channel::Position) {
                QVERIFY(isNear(was, is, 1e-3f));
            } else {
                QVERIFY(std::abs(QQuaternion::dotProduct(QQuaternion::fromEulerAngles(is), QQuaternion::fromEulerAngles(was))) > 0.99999f);
            }
        }
    }

    // Shapes and how much there is of each when, beside where the object goes.
    void shapesComeBack() {
        Backend backend;
        const QJsonArray ops{
            QJsonObject{{"op", "add"}, {"kind", "cube"}, {"name", "Dough"}},
            QJsonObject{{"op", "key"}, {"object", "Dough"}, {"channel", "position"}, {"frame", 1}, {"value", QJsonArray{0, 0, 0}}},
            QJsonObject{{"op", "key"}, {"object", "Dough"}, {"channel", "position"}, {"frame", 30}, {"value", QJsonArray{4, 0, 0}}}};
        QJsonArray results;
        QString error;
        int failedAt = 0;
        QVERIFY2(applyOps(backend, ops, &results, &error, &failedAt), qPrintable(error));
        QVector<SceneObject> objects = backend.storedObjects();
        SceneObject &dough = objects[int(std::find_if(objects.cbegin(), objects.cend(), [](const SceneObject &one) { return one.name == "Dough"; }) - objects.cbegin())];
        dough.mesh.shapes << ShapeKey{"swell", {0}, {{-1, -1, -1}}};
        Track swell{Channel::Shape, {{1, {0.5f, 0, 0}, Ease::Linear}, {30, {1, 0, 0}, Ease::Linear}}};
        swell.number = "swell";
        dough.tracks << swell;
        const QString path = QFileInfo(write({}, "bends.usda")).filePath();
        QString why;
        QVERIFY2(writeUsd(objects, {backend.timing()}, path, &why), qPrintable(why));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly) && file.readAll().contains("blendShapeWeights.timeSamples"));
        const ObjImport model = readUsd(path);
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        const SceneObject *is = named(model, "Dough");
        QVERIFY(is);
        QCOMPARE(is->mesh.vertices, dough.mesh.vertices);
        NEAR(worldOf(*is, 5), worldOf(dough, 5));
        QCOMPARE(is->tracks.size(), 2);
        QCOMPARE(is->mesh.shapes, dough.mesh.shapes);
        const Track *shape = trackFor(is->tracks, Keyed{Channel::Shape, "swell"});
        QVERIFY(shape);
        // The scene goes on after the last, and so may the keys.
        QVERIFY(shape->keys.size() == 2 || shape->keys.size() == 3);
        QCOMPARE(shape->keys[0].frame, 1);
        QCOMPARE(shape->keys[1].frame, 30);
        QVERIFY(std::abs(shape->keys[0].value.x() - 0.5f) < 1e-4f && std::abs(shape->keys[1].value.x() - 1) < 1e-4f);
        QVERIFY2(model.leftOut.isEmpty(), qPrintable(model.leftOut.join('\n')));
    }

    // A scene of a file, with ids and all.
    static QVector<SceneObject> sceneOf(const ObjImport &model, Timing *timing = nullptr) {
        Backend backend;
        backend.addObjects(model.objects, model.keyed ? &model.timing : nullptr);
        if (timing)
            *timing = backend.timing();
        return backend.storedObjects();
    }
    static QVector<QVector3D> seenAt(const QVector<SceneObject> &objects, const QString &name, double frame) {
        QVector<QVector3D> points;
        for (const SceneObject &object : shownScene(objects, frame))
            if (object.name == name)
                for (const QVector3D &point : evaluatedMesh(object).vertices)
                    points << objectTransform(object).map(point);
        return points;
    }

    // What Omablend wrote of a character comes back with its bones, their places,
    // parents and lengths, how much each holds, and moves the same.
    void aCharacterComesBack() {
        Backend backend;
        QByteArray ops = R"([{'op': 'scene', 'first': 1, 'last': 16, 'fps': 24},
            {'op': 'add', 'kind': 'cube', 'name': 'Cart', 'position': [0, -0.5, 0], 'scale': [2, 0.4, 1]},
            {'op': 'add', 'kind': 'cylinder', 'name': 'Body', 'position': [0, 1.5, 0], 'scale': [0.4, 3, 0.6], 'modifiers': [{'type': 'subdivision', 'levels': 1}]},
            {'op': 'add', 'kind': 'cylinder', 'name': 'Sleeve', 'position': [0, 2, 0], 'scale': [0.8, 2, 0.8], 'parent': 'Body'},
            {'op': 'skeleton', 'bones': [{'name': 'Hip.L', 'head': [0, 0, 0], 'tail': [0, 1, 0]},
             {'name': 'Mid', 'parent': 'Hip.L', 'tail': [0, 2, 0]}, {'name': 'Top', 'parent': 'Mid', 'tail': [0, 3, 0]}]},
            {'op': 'parent', 'object': 'Hip.L', 'parent': 'Cart'},
            {'op': 'remesh', 'object': 'Body', 'size': 0.15}, {'op': 'skin', 'object': 'Body', 'root': 'Hip.L', 'method': 'volume'}, {'op': 'skin', 'object': 'Sleeve', 'root': 'Mid'},
            {'op': 'sculpt', 'object': 'Body', 'shape': 'big belly', 'strokes': [{'brush': 'grab', 'at': ['front', 0, 0], 'radius': 0.6, 'move': [0, 0, 0.4]}]},
            {'op': 'key', 'object': 'Body', 'channel': 'shape.big belly', 'keys': [{'frame': 1, 'value': 0.25}, {'frame': 9, 'value': 1}]},
            {'op': 'add', 'kind': 'sphere', 'name': 'Eye', 'position': [0, 2.8, 0.4], 'scale': 0.2, 'parent': 'Top'},
            {'op': 'add', 'kind': 'sphere', 'name': 'Badge', 'position': [0.5, 1, 0.4], 'scale': 0.1, 'parent': 'Body'},
            {'op': 'pose', 'frame': 1, 'bones': {'Hip.L': {'turn': [0, 0, 0]}, 'Mid': {'turn': [0, 0, 0]}, 'Top': {'turn': [0, 0, 0]}}},
            {'op': 'pose', 'frame': 8, 'bones': {'Hip.L': {'turn': [10, 30, 0]}, 'Mid': {'turn': [30, 80, 0]}, 'Top': {'turn': [40, 60, 20]}}},
            {'op': 'key', 'object': 'Cart', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, -0.5, 0]}, {'frame': 16, 'value': [1, 0.5, 2]}]},
            {'op': 'key', 'object': 'Sleeve', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 2, 0]}, {'frame': 16, 'value': [2, 2, 0]}]},
            {'op': 'add', 'kind': 'plane', 'name': 'Flag', 'position': [0.5, 5, 3], 'rotation': [90, 0, 0]},
            {'op': 'cloth', 'object': 'Flag', 'detail': 8, 'pins': [[[0, 4.5, 3], [0, 5.5, 3]]], 'wind': [6, 0, 2]}])";
        QJsonArray results;
        QString why;
        int failedAt = 0;
        QVERIFY2(applyOps(backend, QJsonDocument::fromJson(ops.replace('\'', '"')).array(), &results, &why, &failedAt), qPrintable(why));
        QVector<SceneObject> was = backend.storedObjects();
        for (SceneObject &object : was) {
            if (object.name == "Mid")
                object.tracks << Track{Channel::Scale, {{4, {1, 1, 1}, Ease::Linear}, {12, {1.5f, 1, 0.8f}, Ease::Linear}}};
            if (object.name == "Sleeve")
                for (Attribute &one : object.mesh.attributes)
                    if (one.name.startsWith(weightPrefix))
                        for (qsizetype p = 0; p < one.values.size(); p += 3)
                            one.values[p] = 0;
        }
        const QString path = write({}, "character.usda");
        QVERIFY2(writeUsd(was, {backend.timing()}, path, &why), qPrintable(why));
        const ObjImport model = readUsd(path);
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        QVERIFY2(model.leftOut.isEmpty(), qPrintable(model.leftOut.join('\n')));
        Timing timing;
        const QVector<SceneObject> is = sceneOf(model, &timing);
        QVERIFY(timing == backend.timing());
        const auto with = [](const QVector<SceneObject> &objects, const QString &name) {
            return std::find_if(objects.cbegin(), objects.cend(), [&](const SceneObject &one) { return one.name == name; });
        };
        const auto parentOf = [](const QVector<SceneObject> &objects, int id) {
            for (const SceneObject &one : objects)
                if (one.id == id)
                    return one.name;
            return QString();
        };
        for (const SceneObject &object : std::as_const(was)) {
            const auto back = with(is, object.name);
            if (!object.hasMesh() && !object.isBone())
                continue;
            QVERIFY2(back != is.cend(), qPrintable(object.name));
            QCOMPARE(parentOf(is, back->parent), parentOf(was, object.parent));
            NEAR(back->position, object.position);
            if (object.isBone()) {
                QVERIFY(back->isBone());
                QCOMPARE(back->length, object.length);
                QVERIFY(std::abs(QQuaternion::dotProduct(QQuaternion::fromEulerAngles(back->rotation), QQuaternion::fromEulerAngles(object.rotation))) > 0.99999f);
            }
            if (object.hasSkin()) {
                QVERIFY(back->hasSkin());
                QCOMPARE(back->modifiers.last().method, object.modifiers.last().method);
            }
            for (int frame = 1; frame <= 16 && object.hasMesh(); ++frame) {
                const QVector<QVector3D> here = seenAt(was, object.name, frame), there = seenAt(is, object.name, frame);
                QCOMPARE(there.size(), here.size());
                float most = 0;
                for (qsizetype i = 0; i < here.size(); ++i)
                    most = std::max(most, (there[i] - here[i]).length());
                // The sizes of joints are halves in USD, and keys are as few as
                // will do. An eye on a turned bone under a stretched one is right
                // only if what the stretch does to it is undone the way it is done.
                QVERIFY2(most < 1e-3f, qPrintable(QString("%1 at %2 by %3").arg(object.name).arg(frame).arg(most)));
            }
        }
        QCOMPARE(with(is, "Body")->mesh.shapes.size(), 1);
        QCOMPARE(with(is, "Body")->mesh.shapes[0].name, "big belly");
        // It is a scene that opens again, and goes out as it did.
        const QString again = write({}, "again.usda");
        QStringList leftOut;
        QVERIFY2(writeUsd(is, {timing}, again, &why, &leftOut), qPrintable(why));
        QCOMPARE(leftOut.size(), 2);
    }

    void readsTheBonesOfOthers_data() {
        QTest::addColumn<Limb>("limb");
        QTest::addColumn<bool>("small");
        QTest::newRow("in order") << Limb() << false;
        Limb one;
        one.joints = "\"Root/Mid/Tip\", \"Root\", \"Root/Mid\"";
        one.places = {2, 0, 1};
        one.skin = QByteArray(one.skin).replace("[0, 0, 0, 0, 0, 1, 0, 1, 1, 0, 1, 0, 2, 0, 2, 0]", "[1, 0, 1, 0, 1, 2, 1, 2, 2, 0, 2, 0, 0, 1, 0, 1]");
        QTest::newRow("children first") << one << false;
        one.skin = Limb().skin;
        one.more = "uniform token[] skel:joints = [\"Root\", \"Root/Mid\", \"Root/Mid/Tip\"]\n";
        QTest::newRow("a list of the mesh's own") << one << false;
        one = Limb();
        one.bound = false;
        QTest::newRow("no places when bound") << one << false;
        one = Limb();
        one.rest = false;
        QTest::newRow("no places at rest") << one << false;
        one = Limb();
        one.skin = "int[] primvars:skel:jointIndices = [0,-1,99,0,0,0, 0,0,0,0,0,0, 0,1,0,1,0,1, 1,0,1,0,1,0, 1,0,0,0,0,0, 0,0,0,0,0,1, 2,0,0,0,0,0, 2,2,2,2,2,2] (elementSize = 6 interpolation = \"varying\")\n"
                   "float[] primvars:skel:jointWeights = [3,0,0,0,0,0, 1,1,1,1,1,1, 1,1,1,1,0,0, 2,2,0,0,0,0, 1,0,0,0,0,0, 0,0,0,0,0,7, 1,0,0,0,0,0, 1,1,1,1,1,1] (elementSize = 6 interpolation = \"varying\")\n";
        QTest::newRow("six to a point") << one << false;
        one = Limb();
        one.root = one.binding;
        one.above = one.skin;
        one.skin.clear();
        one.binding.clear();
        QTest::newRow("said above") << one << false;
        one = Limb();
        // The mesh's own place counts for nothing, but where it was bound does.
        one.above = "double3 xformOp:translate = (7, 8, 9)\nuniform token[] xformOpOrder = [\"xformOp:translate\"]\n";
        one.points = "(-0.25,-1,0), (0.25,-1,0), (-0.25,-0.5,0), (0.25,-0.5,0), (-0.25,0,0), (0.25,0,0), (-0.25,0.5,0), (0.25,0.5,0)";
        one.more = "matrix4d primvars:skel:geomBindTransform = ((2,0,0,0), (0,2,0,0), (0,0,2,0), (0,2,0,1))\n";
        QTest::newRow("bound elsewhere") << one << false;
        one = Limb();
        one.header = "#usda 1.0\n(\n    metersPerUnit = 0.01\n    upAxis = \"Z\"\n)\n";
        QTest::newRow("in centimetres, Z up") << one << true;
    }
    void readsTheBonesOfOthers() {
        QFETCH(Limb, limb);
        QFETCH(bool, small);
        const ObjImport model = import(limb.text());
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        QVERIFY2(model.leftOut.isEmpty(), qPrintable(model.leftOut.join('\n')));
        const QVector<SceneObject> objects = sceneOf(model);
        QCOMPARE(std::count_if(objects.cbegin(), objects.cend(), [](const SceneObject &one) { return one.isBone(); }), 3);
        const auto in = [&](const QString &name) { return *std::find_if(objects.cbegin(), objects.cend(), [&](const SceneObject &one) { return one.name == name; }); };
        QCOMPARE(in("Tip").parent, in("Mid").id);
        QCOMPARE(in("Mid").parent, in("Root").id);
        for (const int frame : {0, 5, 10}) {
            QMatrix4x4 root, mid;
            root.translate(frame / 10.0f, 0, 0);
            mid = root;
            mid.translate(0, 1, 0);
            mid.rotate(9.0f * frame, 0, 0, 1);
            mid.translate(0, -1, 0);
            const QVector<QVector3D> seen = seenAt(objects, "Limb", frame);
            QCOMPARE(seen.size(), 8);
            for (int i = 0; i < 8; ++i) {
                const QVector3D from(i % 2 ? 0.5f : -0.5f, float(i / 2), 0);
                QVector3D wanted = i < 2 ? root.map(from) : i < 4 ? (root.map(from) + mid.map(from)) / 2 : mid.map(from);
                if (small)
                    wanted = QVector3D(wanted.x(), wanted.z(), -wanted.y()) / 100;
                QVERIFY2(isNear(seen[i], wanted, small ? 1e-5f : 1e-3f), qPrintable(QString("%1 at %2: %3 %4 %5").arg(i).arg(frame).arg(seen[i].x()).arg(seen[i].y()).arg(seen[i].z())));
            }
        }
    }

    // A joint under one that is stretched is sheared as it turns, which no bone
    // is. It turns all the same, and is right where it is square to it again.
    void bonesUnderAStretchedOne() {
        Limb limb;
        limb.sizes = "0: [(1, 1, 1), (1, 1, 1)], 10: [(1, 1, 1), (1, 1.2, 1)]";
        const ObjImport model = import(limb.text());
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        QCOMPARE(model.leftOut, QStringList("These bones are skewed as they move, by one above them that is stretched one way, and only turn and stretch as near to that as they can: \"Mid\" and \"Tip\"."));
        const QVector<SceneObject> objects = sceneOf(model);
        for (const int frame : {0, 5, 10}) {
            QMatrix4x4 mid;
            mid.translate(frame / 10.0f, 0, 0);
            mid.scale(1, 1 + frame / 50.0f, 1);
            mid.translate(0, 1, 0);
            mid.rotate(9.0f * frame, 0, 0, 1);
            mid.translate(0, -1, 0);
            const float off = (seenAt(objects, "Limb", frame).value(7) - mid.map(QVector3D(0.5f, 3, 0))).length();
            QVERIFY2(off < (frame == 5 ? 0.2f : 1e-3f), qPrintable(QString("%1 at %2").arg(off).arg(frame)));
        }
    }

    // With no animation it stands as its skeleton does at rest, bent if that
    // isn't how it was bound; and one point may be held as all the others are.
    void bonesThatStandStill() {
        Limb limb;
        limb.moves.clear();
        limb.skeleton = "float[] primvars:blender:bone_lengths = [1, 1, 0.7]\n";
        limb.skin = "int[] primvars:skel:jointIndices = [1] (interpolation = \"constant\")\nfloat[] primvars:skel:jointWeights = [1] (interpolation = \"constant\")\n";
        const QVector<SceneObject> still = sceneOf(import(limb.text()));
        QVERIFY(std::all_of(still.cbegin(), still.cend(), [](const SceneObject &one) { return one.tracks.isEmpty(); }));
        NEAR(seenAt(still, "Limb", 1).value(7), QVector3D(0.5f, 3, 0));
        for (const SceneObject &one : still)
            QVERIFY(one.name != "Tip" || std::abs(one.length - 0.7f) < 1e-5f);
        const QByteArray turned = QByteArray(limb.text()).replace("restTransforms = [((1,0,0,0), (0,1,0,0), (0,0,1,0), (0,0,0,1)), ((1,0,0,0), (0,1,0,0), (0,0,1,0)",
                                                                  "restTransforms = [((1,0,0,0), (0,1,0,0), (0,0,1,0), (0,0,0,1)), ((0,1,0,0), (-1,0,0,0), (0,0,1,0)");
        QVERIFY(turned != limb.text());
        const QVector<SceneObject> bent = sceneOf(import(turned));
        NEAR(seenAt(bent, "Limb", 1).value(7), QVector3D(-2, 1.5f, 0));
    }

    // Shapes of another tool's: moved by an animation the skeleton names, one
    // of them for all points and one for a few.
    void readsTheShapesOfOthers() {
        Limb limb;
        limb.skin.clear();
        limb.joints = "\"joint1\"";
        limb.places = {0};
        limb.motionJoints = "\"joint1\"";
        limb.moves = "0: [(0, 0, 0)]", limb.turns = "0: [(1, 0, 0, 0)]", limb.sizes = "0: [(1, 1, 1)]";
        limb.more = "uniform token[] skel:blendShapes = [\"up\", \"side\"]\nrel skel:blendShapeTargets = [</Man/Limb/Limb/up>, </Man/Limb/Limb/side>]\n"
                    "def BlendShape \"up\" { uniform vector3f[] offsets = [(0,1,0),(0,1,0),(0,1,0),(0,1,0),(0,1,0),(0,1,0),(0,1,0),(0,2,0)] }\n"
                    "def BlendShape \"side\" { uniform vector3f[] offsets = [(1,0,0)]\n uniform int[] pointIndices = [6]\n uniform vector3f[] inbetweens:half = [(1,1,0)] (weight = 0.5) }\n";
        const QByteArray text = QByteArray(limb.text()).replace("def SkelAnimation \"Walk\" {", "def SkelAnimation \"Walk\" {\nuniform token[] blendShapes = [\"side\", \"other\", \"up\"]\n"
                                                                "float[] blendShapeWeights = [0, 0, 0.5]\nfloat[] blendShapeWeights.timeSamples = {0: [0, 9, 0.5], 10: [1, 9, 1]}");
        const ObjImport model = import(text);
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        QCOMPARE(model.leftOut, QStringList("Shapes between a blend shape and none were left out; each goes straight to its own."));
        // The joint there has to be is no bone.
        QCOMPARE(model.objects.size(), 1);
        QCOMPARE(model.objects[0].mesh.shapes.size(), 2);
        const QVector<SceneObject> objects = sceneOf(model);
        NEAR(seenAt(objects, "Limb", 0).value(7), QVector3D(0.5f, 4, 0));
        NEAR(seenAt(objects, "Limb", 5).value(6), QVector3D(0, 3.75f, 0));
        NEAR(seenAt(objects, "Limb", 10).value(6), QVector3D(0.5f, 4, 0));
    }

    // A mesh with its points at each frame bends as it does there; one whose
    // faces change as well can't, and it is said.
    void pointsForEachFrame() {
        const QByteArray moving = "point3f[] points.timeSamples = {0: [(-1, 0, 1), (1, 0, 1), (1, 0, -1), (-1, 0, -1)], 4: [(-1, 0, 1), (1, 2, 1), (1, 0, -1), (-1, 0, -1)], "
                                  "6: [(-1, 0, 1), (1, 2, 1), (1, 0, -1), (-1, 0, -1)], 10: [(-1, 0, 1), (1, 2, 1), (1, 0, -1), (-3, 0, -1)]}\n";
        const ObjImport model = import(upright + square("Sheet", moving) + square("Torn", moving + "int[] faceVertexIndices.timeSamples = {0: [0, 1, 2, 3], 5: [0, 2, 1, 3]}\n"));
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        QCOMPARE(model.leftOut, QStringList("These have other points or faces at each frame than Omablend can hold, and are as they are at rest: \"Torn\"."));
        const QVector<SceneObject> objects = sceneOf(model);
        for (const auto &[frame, high, left] : {std::tuple(0, 0, -1), std::tuple(2, 1, -1), std::tuple(4, 2, -1), std::tuple(5, 2, -1), std::tuple(6, 2, -1), std::tuple(8, 2, -2), std::tuple(10, 2, -3)}) {
            NEAR(seenAt(objects, "Sheet", frame).value(1), QVector3D(1, float(high), 1));
            NEAR(seenAt(objects, "Sheet", frame).value(3), QVector3D(float(left), 0, -1));
            NEAR(seenAt(objects, "Torn", frame).value(1), QVector3D(1, 0, 1));
        }
    }

    void saysWhatIsLeftOut() {
        const ObjImport model = import(upright + square("Plain", "color3f[] primvars:displayColor = [(1, 0, 0), (1, 0, 0), (1, 0, 0), (0, 0, 1)] (interpolation = \"vertex\")\n"
                                                                 "token visibility.timeSamples = { 0: \"inherited\", 5: \"invisible\" }\nrel material:binding:collection:some = [</Plain.collection:some>, </Paint>]")
            + QByteArray(square("Smooth")).replace("\"none\"", "\"catmullClark\"") + "def Sphere \"Ball\" { double radius = 2 }\ndef BasisCurves \"Hair\" {}\n"
              "def SkelRoot \"Man\" { def Skeleton \"Bones\" {} }\n" // With no joints it is none.
            + square("Lost", "int[] primvars:skel:jointIndices = [0] (interpolation = \"constant\")\nfloat[] primvars:skel:jointWeights = [1] (interpolation = \"constant\")\nrel skel:skeleton = </Man/Nobody>"));
        QVERIFY2(model.ok(), qPrintable(whyOf(model)));
        QCOMPARE(model.objects.size(), 3);
        for (const char *said : {"The bones of these were left out, as the skeleton they follow isn't there, and they stand unbent: \"Lost\".", "Vertex colours", "Of animation only", "Subdivision", "Sphere", "BasisCurves", "bound to collections"})
            QVERIFY2(says(model, said), qPrintable(QString(said) + " not in: " + model.leftOut.join('\n')));
    }

    void refused_data() {
        QTest::addColumn<QByteArray>("data");
        QTest::addColumn<QString>("why");
        const auto mesh = [](const char *counts, const char *corners, const char *points) {
            return upright + "def Mesh \"M\" {\n int[] faceVertexCounts = [" + counts + "]\n int[] faceVertexIndices = [" + corners + "]\n point3f[] points = [" + points + "]\n}\n";
        };
        QTest::newRow("nothing") << QByteArray() << "";
        QTest::newRow("not USD") << QByteArray("hello") << "";
        QTest::newRow("no faces") << upright << "";
        QTest::newRow("a vertex too far") << mesh("3", "0, 1, 9", "(0,0,0), (1,0,0), (0,1,0)") << "a vertex it doesn't have";
        QTest::newRow("a vertex before the first") << mesh("3", "0, 1, -1", "(0,0,0), (1,0,0), (0,1,0)") << "a vertex it doesn't have";
        QTest::newRow("too few corners") << mesh("4", "0, 1, 2", "(0,0,0), (1,0,0), (0,1,0)") << "more corners than there are";
        QTest::newRow("fewer than none") << mesh("-4", "0, 1, 2", "(0,0,0), (1,0,0), (0,1,0)") << "more corners than there are";
        QTest::newRow("not a number") << mesh("3", "0, 1, 2", "(0,0,0), (1,0,0), (0,nan,0)") << "isn't three numbers";
        QTest::newRow("out of reach") << mesh("3", "0, 1, 2", "(0,0,0), (1,0,0), (0,1e31,0)") << "too far away";
        QByteArray deep = upright;
        for (int i = 0; i < 100000; ++i)
            deep += "def \"a\" {";
        QTest::newRow("too deep") << deep << "deep";
        QTest::newRow("brackets without end") << upright + "def \"a\" { int[] b = " + QByteArray(200000, '[') << "";
        // Each with ten of the next: a billion things from a hundred lines.
        QByteArray many = upright;
        for (int i = 0; i < 9; ++i) {
            many += "def \"L" + QByteArray::number(i) + "\" {\n";
            for (int n = 0; n < 10; ++n)
                many += " def \"x" + QByteArray::number(n) + "\" (references = </L" + QByteArray::number(i + 1) + ">) {}\n";
            many += "}\n";
        }
        Limb limb;
        limb.skin = QByteArray(limb.skin).replace("2, 0, 2, 0] (elementSize", "2, 0, 3, 0] (elementSize");
        QTest::newRow("a joint too far") << limb.text() << "follows a bone it doesn't have";
        limb.skin = QByteArray(Limb().skin).replace("2, 0, 2, 0] (elementSize", "2, 0, -1, 0] (elementSize");
        QTest::newRow("a joint before the first") << limb.text() << "follows a bone it doesn't have";
        limb.skin = QByteArray(Limb().skin).replace("0.5, 0.5", "0.5, nan");
        QTest::newRow("a weight that is none") << limb.text() << "isn't a number";
        limb.skin = QByteArray(Limb().skin).replace("elementSize = 2", "elementSize = 2000000000");
        QTest::newRow("billions to a point") << limb.text() << "just the points it has";
        limb.skin = QByteArray(Limb().skin).replace("elementSize = 2", "elementSize = -2");
        QTest::newRow("fewer than none to a point") << limb.text() << "just the points it has";
        limb.skin = QByteArray(Limb().skin).replace("1, 0, 1, 0] (elementSize", "1, 0] (elementSize");
        QTest::newRow("too few weights") << limb.text() << "just the points it has";
        limb = Limb();
        limb.more = "uniform token[] skel:joints = [\"Root\", \"Root/Mid\", \"Root/Nobody\"]\n";
        QTest::newRow("a joint of its own list") << limb.text() << "\"Root/Nobody\", which its skeleton doesn't have";
        limb = Limb();
        limb.joints = "\"Root\", \"Root/Mid\", \"Root/Mid\"";
        QTest::newRow("a joint twice") << limb.text() << "\"Root/Mid\" twice";
        limb = Limb();
        limb.places = {0, 1};
        QTest::newRow("too few places") << limb.text() << "a place for each of its joints";
        QTest::newRow("a place that is none") << QByteArray(Limb().text()).replace("(0,2,0,1))", "(0,nan,0,1))") << "isn't made of numbers";
        QTest::newRow("a place too far") << QByteArray(Limb().text()).replace("(0,2,0,1))", "(0,1e200,0,1))") << "too far away";
        limb = Limb();
        limb.moves = "0: [(0, 1, 0)], 10: [(0, 1, 0), (1, 0, 0)]";
        QTest::newRow("too few moves") << limb.text() << "\"translations\" of just the numbers";
        limb.moves = "0: [(0, 1, 0), (0, 0, 0)], 10: [(0, 1, 0), (1, inf, 0)]";
        QTest::newRow("a move without end") << limb.text() << "\"translations\" of just the numbers";
        limb = Limb();
        limb.more = "matrix4d primvars:skel:geomBindTransform = ((nan,0,0,0), (0,2,0,0), (0,0,2,0), (0,2,0,1))\n";
        QTest::newRow("bound nowhere") << limb.text() << "isn't made of numbers";
        const auto shaped = [](const QByteArray &shape) {
            return upright + square("S", "uniform token[] skel:blendShapes = [\"a\"]\nrel skel:blendShapeTargets = </S/a>\ndef BlendShape \"a\" { " + shape + " }");
        };
        QTest::newRow("a shape of a point too far") << shaped("uniform vector3f[] offsets = [(0,1,0)]\n uniform int[] pointIndices = [4]") << "a point it doesn't have";
        QTest::newRow("a shape with too few moves") << shaped("uniform vector3f[] offsets = [(0,1,0)]") << "a move for each of its points";
        QTest::newRow("a shape that is none") << shaped("uniform vector3f[] offsets = [(0,nan,0)]\n uniform int[] pointIndices = [1]") << "too far away";
        QTest::newRow("shapes without names") << QByteArray(shaped("")).replace("[\"a\"]", "[]") << "a name for each";
        QTest::newRow("a point that is none later") << upright + square("S", "point3f[] points.timeSamples = {0: [(-1, 0, 1), (1, 0, 1), (1, 0, -1), (-1, 0, -1)], 4: [(-1, 0, 1), (1, nan, 1), (1, 0, -1), (-1, 0, -1)]}") << "isn't three numbers";
        QTest::newRow("a billion") << many + "def \"L9\" { " + square("Laugh") + " }\n" << "more";
    }
    void refused() {
        QFETCH(QByteArray, data);
        QFETCH(QString, why);
        const ObjImport model = import(data);
        QVERIFY(!model.ok());
        QVERIFY(model.objects.isEmpty());
        QVERIFY2(whyOf(model).contains(why), qPrintable(whyOf(model)));
    }

    // Whatever is wrong with a file, it is read or refused, and soon.
    void damaged_data() {
        QTest::addColumn<QByteArray>("data");
        QTest::addColumn<QString>("name");
        const QByteArray text = upright + "def Xform \"Up\" (\n variants = { string a = \"b\" }\n) {\n variantSet \"a\" = { \"b\" { " + square("In") + " } }\n"
                                          " double3 xformOp:translate.timeSamples = { 0: (0, 0, 0), 4: (1, 1, 1) }\n uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
            + square("Tile", "texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (interpolation = \"vertex\")") + "}\ndef \"Again\" (references = </Up>) {}\n";
        QTest::newRow("text") << text << "scene.usda";
        QTest::newRow("crate") << Crate::grid(5) << "scene.usdc";
        QTest::newRow("package") << package({{"a.usda", text}, {"b.png", png(Qt::blue)}}) << "scene.usdz";
    }
    void damaged() {
        QFETCH(QByteArray, data);
        QFETCH(QString, name);
        const QString path = write(data, name);
        QVERIFY(readUsd(path).ok());
        const auto feed = [&](const QByteArray &broken) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly) && file.write(broken) == broken.size());
            file.close();
            const ObjImport model = readUsd(path);
            if (!model.ok())
                QVERIFY(model.objects.isEmpty() && !model.error.args.isEmpty());
        };
        const qsizetype step = std::max<qsizetype>(1, data.size() / 400);
        for (qsizetype size = 0; size < data.size(); size += step)
            feed(data.left(size));
        // The same each time, so that one that fails can be looked at.
        quint32 next = 12345;
        const auto random = [&] { return next = next * 1664525u + 1013904223u, next >> 8; };
        for (int round = 0; round < 3000; ++round) {
            QByteArray broken = data;
            const int count = 1 + int(random() % 4);
            for (int i = 0; i < count; ++i) {
                const qsizetype at = qsizetype(random() % quint32(data.size()));
                const char values[] = {'\0', '\xff', '\x7f', '\x80', char(random()), char(broken[at] ^ 1 << random() % 8)};
                broken[at] = values[random() % 6];
            }
            feed(broken);
        }
    }

    void tooLarge() {
        const QString path = write(upright + square("Tile") + QByteArray(5000, '\n'));
        const ObjImport model = readUsd(path, 4000);
        QVERIFY(!model.ok());
        QCOMPARE(model.error.kind, SceneError::ImportTooLarge);
    }

    void commandLine() {
        const QString path = write(upright + square("Tile")), out = QFileInfo(path).path() + "/out.omablend";
        QProcess process;
        process.start(qEnvironmentVariable("OMABLEND"), {"import", path, out, "--json"});
        QVERIFY(process.waitForFinished());
        QCOMPARE(process.exitCode(), 0);
        QCOMPARE(QJsonDocument::fromJson(process.readAllStandardOutput())["objects"][0]["name"].toString(), "Tile");
    }
};

QTEST_MAIN(UsdImportTests)
#include "usdimport_tests.moc"
