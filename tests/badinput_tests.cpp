// Files as they come from strangers: every kind Omablend reads, damaged at
// random a few thousand times. Each has to be read or refused, soon and
// without taking all the memory there is, and what is read has to be fit to be
// worked out, described, and saved and opened again. It finds most in a build
// with OMABLEND_SANITIZE=address,undefined (see CMakeLists.txt).
//
// The damage is the same every time. OMABLEND_CASES tries more of each kind
// than the few that fit in every run, OMABLEND_SEED others, and OMABLEND_CASE
// only the one a failure named. A crash leaves its case behind, as the last
// file in the temporary folder, whose name is said first. Files in
// OMABLEND_SAMPLES are damaged as well, each for the kind its name ends in.

#include <QBuffer>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>
#include <cmath>
#include <limits>
#include <random>

#include "backend.h"
#include "builtinrecipes.h"
#include "describe.h"
#include "envprobe.h"
#include "exrfile.h"
#include "gltfexport.h"
#include "gltfimport.h"
#include "heldimages.h"
#include "importimages.h"
#include "modifiers.h"
#include "objexport.h"
#include "objimport.h"
#include "recipe.h"
#include "sceneimage.h"
#include "sceneops.h"
#include "scenefile.h"
#include "shownscene.h"
#include "slower.h"
#include "usdexport.h"

namespace {
constexpr qint64 mostMs = 5000 * slower;
constexpr qint64 mostKb = 1024 * 1024;

// The same numbers with any library, which its distributions don't promise.
class Dice {
public:
    explicit Dice(quint32 seed, quint32 which) : m_engine((quint64(seed) << 32) + which) {}
    int below(qsizetype count) { return count > 0 ? int(m_engine() % quint64(count)) : 0; }
    bool one(int in) { return below(in) == 0; }
    quint64 any() { return m_engine(); }
    template <typename List> const auto &from(const List &list) { return list[below(qsizetype(std::size(list)))]; }

private:
    std::mt19937_64 m_engine;
};

const QByteArrayList oddNumbers{"0", "-0", "-1", "1", "2", "3", "0.5", "1e-300", "1e-40", "1e38", "-1e38", "1e39", "1e300", "-1e300", "1e999",
                                "255", "256", "65535", "65536", "2147483647", "2147483648", "-2147483648", "-2147483649", "4294967295",
                                "4294967296", "9223372036854775807", "9223372036854775808", "-9223372036854775808", "1000000", "100000"};
const QByteArrayList oddWords{"", "nan", "inf", "-inf", "null", "\\", "\"", "../..", "/", ":", "%s%n", "\xff\xfe", "\xf0\x9f\x98\x80"};

// Any bytes at all, for what isn't text.
QByteArray damagedBytes(const QByteArray &whole, Dice &dice, const QByteArray &other) {
    QByteArray bytes = whole;
    for (int times = dice.one(2) ? 1 : 1 + dice.below(4); times > 0 && !bytes.isEmpty(); --times) {
        const int at = dice.below(bytes.size());
        const int run = std::min<int>(1 + dice.below(dice.one(4) ? 400 : 8), int(bytes.size()) - at);
        switch (dice.below(8)) {
        case 0: bytes[at] = char(bytes[at] ^ (1 << dice.below(8))); break;
        case 1: bytes[at] = char(dice.any()); break;
        case 2: { // A whole number, where one may be.
            const quint32 odd[] = {0, 1, 2, 0x7f, 0x80, 0xff, 0x7fff, 0xffff, 0x10000, 0x7fffffff, 0x80000000, 0xfffffffe, 0xffffffff, 0x7f800000, 0x7fc00000};
            const int to = at & ~3;
            if (to + 4 <= bytes.size()) {
                if (dice.one(2))
                    qToLittleEndian(dice.from(odd), bytes.data() + to);
                else
                    qToBigEndian(dice.from(odd), bytes.data() + to);
            }
            break;
        }
        case 3: bytes.remove(at, run); break;
        case 4: bytes.insert(at, bytes.mid(dice.below(bytes.size()), run)); break;
        case 5: bytes.replace(at, run, other.mid(dice.below(other.size()), run)); break;
        case 6: bytes.replace(at, run, QByteArray(run, char(dice.one(2) ? 0 : 0xff))); break;
        case 7:
            if (dice.one(3))
                bytes.truncate(at);
            break;
        }
    }
    return bytes;
}

// Text, by its numbers, words and lines.
QByteArray damagedText(const QByteArray &whole, Dice &dice, const QByteArray &other) {
    QByteArray text = whole;
    for (int times = dice.one(2) ? 1 : 1 + dice.below(4); times > 0 && !text.isEmpty(); --times) {
        int at = dice.below(text.size());
        const auto isIn = [&](int i, const char *these) { return i < text.size() && strchr(these, text[i]) && text[i]; };
        const auto lineAt = [&](const QByteArray &in, int where) {
            const qsizetype start = in.lastIndexOf('\n', where) + 1, end = in.indexOf('\n', where);
            return QPair<qsizetype, qsizetype>(start, std::max<qsizetype>(0, (end < 0 ? in.size() : end + 1) - start));
        };
        switch (dice.below(6)) {
        case 0:
        case 1: {
            while (at < text.size() && !isIn(at, "0123456789"))
                ++at;
            int end = at;
            while (isIn(end, "0123456789.eE"))
                ++end;
            text.replace(at, end - at, dice.from(oddNumbers));
            break;
        }
        case 2: {
            while (at < text.size() && !isIn(at, "\" \n"))
                ++at;
            text.insert(std::min<qsizetype>(at + 1, text.size()), dice.from(oddWords));
            break;
        }
        case 3: { // A line gone, or there twice.
            const auto [start, size] = lineAt(text, at);
            if (dice.one(2))
                text.remove(start, size);
            else
                text.insert(start, text.mid(start, size));
            break;
        }
        case 4: { // One from elsewhere.
            if (other.isEmpty())
                break;
            const auto [start, size] = lineAt(other, dice.below(other.size()));
            text.insert(lineAt(text, at).first, other.mid(start, size));
            break;
        }
        case 5: text = damagedBytes(text, dice, other); break;
        }
    }
    return text;
}

// JSON that stays JSON, so that the damage gets past the parser: one value
// somewhere in it is changed for an odd one or for another of its own.
QJsonValue anyIn(const QJsonValue &value, Dice &dice) {
    QJsonValue found = value;
    while (!dice.one(5)) {
        if (found.isObject() && !found.toObject().isEmpty())
            found = found.toObject().value(found.toObject().keys().at(dice.below(found.toObject().size())));
        else if (found.isArray() && !found.toArray().isEmpty())
            found = found.toArray().at(dice.below(found.toArray().size()));
        else
            break;
    }
    return found;
}
QJsonValue oddValue(Dice &dice, const QJsonValue &whole) {
    switch (dice.below(8)) {
    case 0: return QJsonValue();
    case 1: return dice.one(2);
    case 2: return QString::fromUtf8(dice.from(oddWords));
    case 3: return QJsonArray();
    case 4: return QJsonObject();
    case 5: return anyIn(whole, dice);
    default: {
        const double number = dice.from(oddNumbers).toDouble();
        return std::isfinite(number) ? number : std::numeric_limits<double>::max();
    }
    }
}
QJsonValue damagedValue(const QJsonValue &value, Dice &dice, const QJsonValue &whole) {
    const bool here = dice.one(12);
    if (value.isObject() && !value.toObject().isEmpty() && !here) {
        QJsonObject object = value.toObject();
        const QString key = object.keys().at(dice.below(object.size()));
        if (dice.one(12))
            object.remove(key);
        else if (dice.one(12))
            object.insert(key, object.value(object.keys().at(dice.below(object.size()))));
        else
            object.insert(key, damagedValue(object.value(key), dice, whole));
        return object;
    }
    if (value.isArray() && !value.toArray().isEmpty() && !here) {
        QJsonArray array = value.toArray();
        const int at = dice.below(array.size());
        if (dice.one(12))
            array.removeAt(at);
        else if (dice.one(12))
            array.insert(at, array.at(dice.below(array.size())));
        else
            array[at] = damagedValue(array.at(at), dice, whole);
        return array;
    }
    // Often only a little off, as what is far off is mostly refused.
    if (value.isDouble() && dice.one(2)) {
        const double by[] = {-1, 0, 0.5, 2, 10, 1000};
        return value.toDouble() * dice.from(by);
    }
    return oddValue(dice, whole);
}
QByteArray damagedJson(const QByteArray &text, Dice &dice, const QByteArray &other) {
    const QJsonDocument document = QJsonDocument::fromJson(text);
    if (document.isNull() || dice.one(8))
        return damagedText(text, dice, other);
    QJsonValue value = document.isArray() ? QJsonValue(document.array()) : QJsonValue(document.object());
    for (int times = dice.one(2) ? 1 : 1 + dice.below(4); times > 0; --times)
        value = damagedValue(value, dice, value);
    return (value.isArray() ? QJsonDocument(value.toArray()) : QJsonDocument(value.toObject())).toJson(QJsonDocument::Compact);
}

// What puts a scene together out of others, which no export here writes.
const QByteArray usdParts = R"(#usda 1.0
(
    defaultPrim = "Set"
    metersPerUnit = 0.01
    upAxis = "Z"
    subLayers = [ @none.usda@ (offset = 2; scale = 3) ]
)
def Xform "Set" (
    variants = { string size = "big" }
    prepend variantSets = ["size"]
) {
    variantSet "size" = {
        "big" (references = </Kind>) { over "Tile" { float3 xformOp:scale = (2, 2, 2) } }
        "small" { }
    }
    def "Again" (prepend references = [</Kind> (offset = 1), </Set/Again/Inside>]) { }
    def PointInstancer "Many" {
        rel prototypes = [</Kind/Tile>, <../Again>]
        int[] protoIndices = [0, 1, 0]
        point3f[] positions = [(0, 0, 0), (100, 0, 0), (200, 0, 0)]
        quath[] orientations = [(1, 0, 0, 0), (0.7, 0.7, 0, 0), (1, 0, 0, 0)]
        float3[] scales = [(1, 1, 1), (2, 1, 1), (-1, 1, 1)]
    }
}
class "Kind" (inherits = </Base>) {
    double3 xformOp:translate.timeSamples = { 0: (0, 0, 0), 5: (0, 10, 0), 9: None }
    uniform token[] xformOpOrder = ["xformOp:translate", "!invert!xformOp:rotateXYZ:a", "xformOp:rotateXYZ:a", "xformOp:transform"]
    float3 xformOp:rotateXYZ:a = (10, 20, 30)
    matrix4d xformOp:transform = ( (1, 0, 0, 0), (0.5, 1, 0, 0), (0, 0, 1, 0), (0, 0, 0, 1) )
    def Mesh "Tile" {
        int[] faceVertexCounts = [4, 3]
        int[] faceVertexIndices = [0, 1, 2, 3, 0, 3, 4]
        point3f[] points = [(-1, 0, 1), (1, 0, 1), (1, 0, -1), (-1, 0, -1), (0, 5, 0)]
        texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1)] (interpolation = "faceVarying")
        int[] primvars:st:indices = [0, 1, 2, 0, 1, 2, 2]
        float[] primvars:wear = [0, 1, 2, 3, 4] (interpolation = "vertex")
        uniform token orientation = "leftHanded"
        int[] holeIndices = [1]
        int[] creaseIndices = [0, 1, 2]
        int[] creaseLengths = [3]
        float[] creaseSharpnesses = [5]
        rel material:binding = </Paint>
        def GeomSubset "part" { int[] indices = [0]
            rel material:binding = </Paint> }
    }
}
class "Base" { def Camera "Eye" { float focalLength.timeSamples = { 1: 20, 4: 50 } } }
def Material "Paint" {
    token outputs:surface.connect = </Paint/Surface.outputs:surface>
    def Shader "Surface" { uniform token info:id = "UsdPreviewSurface"
        color3f inputs:diffuseColor.connect = </Paint/Image.outputs:rgb> }
    def Shader "Image" { uniform token info:id = "UsdUVTexture"
        asset inputs:file = @picture.png@
        float2 inputs:st.connect = </Paint/Place.outputs:result> }
    def Shader "Place" { uniform token info:id = "UsdTransform2d"
        float2 inputs:in.connect = </Paint/Place.outputs:result>
        float inputs:rotation = 30 }
}
)";

// The text of a .glb and its bytes, each damaged as what it is, with the
// lengths put right again.
QByteArray damagedGlb(const QByteArray &glb, Dice &dice, const QByteArray &other) {
    if (glb.size() < 20 || dice.one(6))
        return damagedBytes(glb, dice, other);
    const quint32 length = qFromLittleEndian<quint32>(glb.constData() + 12);
    QByteArray text = glb.mid(20, length), rest = glb.mid(20 + qsizetype(length));
    if (dice.one(4) && rest.size() > 8)
        rest = rest.left(8) + damagedBytes(rest.mid(8), dice, other);
    else
        text = damagedJson(text, dice, {});
    while (text.size() % 4)
        text += ' ';
    if (rest.size() >= 8)
        qToLittleEndian(quint32(rest.size() - 8), rest.data());
    QByteArray made = glb.left(20);
    qToLittleEndian(quint32(text.size()), made.data() + 12);
    qToLittleEndian(quint32(20 + text.size() + rest.size()), made.data() + 8);
    return made + text + rest;
}

quint32 pngSum(const QByteArray &bytes) {
    quint32 sum = 0xffffffff;
    for (const char byte : bytes) {
        sum ^= uchar(byte);
        for (int bit = 0; bit < 8; ++bit)
            sum = sum & 1 ? 0xedb88320u ^ (sum >> 1) : sum >> 1;
    }
    return ~sum;
}
// A PNG's pieces each carry a sum, and one that is wrong is as far as most
// damage gets, so it is made right again.
QByteArray damagedPng(const QByteArray &png, Dice &dice, const QByteArray &other) {
    if (dice.one(6) || !png.startsWith("\x89PNG"))
        return damagedBytes(png, dice, other);
    QByteArray made = png.left(8);
    QList<QByteArray> pieces;
    for (qsizetype at = 8; at + 12 <= png.size();) {
        const quint32 length = qFromBigEndian<quint32>(png.constData() + at);
        pieces << png.mid(at + 4, qsizetype(length) + 4);
        at += 12 + qsizetype(length);
    }
    QByteArray &hurt = pieces[dice.one(2) ? 0 : dice.below(pieces.size())];
    hurt = dice.one(8) ? damagedBytes(hurt, dice, other) : hurt.left(4) + damagedBytes(hurt.mid(4), dice, other);
    for (const QByteArray &piece : std::as_const(pieces)) {
        QByteArray number(4, 0);
        qToBigEndian(quint32(std::max<qsizetype>(0, piece.size() - 4)), number.data());
        made += number + piece;
        qToBigEndian(pngSum(piece), number.data());
        made += number;
    }
    return made;
}

// The most memory the program has had since it was last asked to forget, and
// what it has now, in kilobytes. Zero where the system doesn't say.
qint64 memory(const char *field) {
    QFile status("/proc/self/status");
    if (!status.open(QIODevice::ReadOnly))
        return 0;
    for (const QByteArray &line : status.readAll().split('\n'))
        if (line.startsWith(field))
            return line.mid(qstrlen(field)).simplified().split(' ').first().toLongLong();
    return 0;
}
void forgetPeak() {
    QFile file("/proc/self/clear_refs");
    if (file.open(QIODevice::WriteOnly))
        file.write("5");
}

QByteArray ops(const char *text) { return QByteArray(text).replace('\'', '"'); }

// Edits that make some of everything a file can hold.
const QByteArray richOps = ops(R"([
 {'op':'scene','width':640,'height':480},
 {'op':'add','kind':'cube','name':'Crate','position':[0,0.5,0],'scale':[1,2,1],'color':'#aa3322','metallic':1,'roughness':0.2},
 {'op':'add','kind':'sphere','name':'Ball','position':[2,1,0],'emission':2},
 {'op':'add','kind':'cube','name':'Box','position':[5,1,0],'rotation':[10,20,30]},
 {'op':'add','kind':'point','name':'Lamp','position':[0,4,0],'strength':12},
 {'op':'add','kind':'camera','name':'Eye','position':[0,2,8]},
 {'op':'curve','name':'Cable','radius':0.02,'points':[[0,0,0],[0.5,0.3,0],[1,0,0.2]]},
 {'op':'text','name':'Sign','string':'Hi','size':0.4,'depth':0.05},
 {'op':'bevel','object':'Box','width':0.02,'segments':2},
 {'op':'paint','object':'Box','material':'Lid','faces':'top','color':'#334455'},
 {'op':'unwrap','object':'Box'},
 {'op':'modifier','object':'Crate','type':'mirror','axes':[true,false,false]},
 {'op':'modifier','object':'Crate','type':'array','count':3,'offset':[2.2,0,0]},
 {'op':'modifier','object':'Ball','type':'subdivision','levels':1},
 {'op':'boolean','object':'Crate','with':['Box'],'live':true},
 {'op':'modifier','object':'Ball','type':'recipe','recipe':'builtin:stairs'},
 {'op':'number','object':'Crate','numbers':{'width':2.1,'seat':'width / 3'}},
 {'op':'drive','object':'Lamp','drives':{'position.x':'frame / 10'}},
 {'op':'follow','object':'Ball','path':'Cable','along':0.5},
 {'op':'key','object':'Crate','channel':'position','keys':[{'frame':1,'value':[0,0.5,0]},{'frame':30,'value':[3,0.5,0]}]},
 {'op':'parent','object':'Sign','parent':'Crate'},
 {'op':'collection','name':'Kitchen','objects':['Crate','Sign']},
 {'op':'rule','rule':'onFloor','object':'Crate'},
 {'op':'duplicate','object':'Sign','offset':[0,0,3],'count':2}
])");;
} // namespace

class BadInputTests : public QObject {
    Q_OBJECT

private:
    using Samples = QList<QByteArray>;
    using Damage = QByteArray (*)(const QByteArray &, Dice &, const QByteArray &);
    QTemporaryDir m_folder;
    QByteArray m_scene, m_plainScene, m_glb, m_obj, m_mtl, m_usda, m_usdz, m_png;
    int m_read = 0;

    static int number(const char *name, int otherwise) { return qEnvironmentVariableIsSet(name) ? qEnvironmentVariableIntValue(name) : otherwise; }

    static Samples withOwn(Samples samples, const char *suffix) {
        const QString folder = qEnvironmentVariable("OMABLEND_SAMPLES");
        if (folder.isEmpty())
            return samples;
        QDirIterator files(folder, {QString("*.") + suffix}, QDir::Files);
        QStringList paths;
        while (files.hasNext())
            paths << files.next();
        paths.sort();
        for (const QString &path : std::as_const(paths)) {
            QFile file(path);
            if (file.open(QIODevice::ReadOnly))
                samples << file.readAll();
        }
        return samples;
    }
    // Has read() try so many damaged ones, as a file of its own each; read()
    // says whether it was one that could still be read.
    void tryAll(const char *suffix, int cases, const Samples &own, Damage damage, const std::function<bool(const QString &, const QByteArray &)> &read) {
        const Samples samples = withOwn(own, suffix);
        const quint32 seed = quint32(number("OMABLEND_SEED", 1));
        const int only = number("OMABLEND_CASE", -1);
        cases = number("OMABLEND_CASES", cases);
        qint64 slowest = 0, largest = 0;
        int slowestCase = 0, largestCase = 0, couldRead = 0;
        for (int i = only < 0 ? 0 : only; i < (only < 0 ? cases : only + 1); ++i) {
            Dice dice(seed, quint32(i));
            // Each as it is first: a sample that can't be read tests little.
            const bool whole = i < samples.size();
            const QByteArray bytes = whole ? samples[i] : damage(dice.from(samples), dice, dice.from(samples));
            const QString path = m_folder.filePath(QString("case-%1.%2").arg(i).arg(suffix));
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size());
            file.close();
            forgetPeak();
            const qint64 before = memory("VmRSS:");
            QElapsedTimer timer;
            timer.start();
            const bool good = read(path, bytes);
            const qint64 took = timer.elapsed(), more = memory("VmHWM:") - before;
            if (QTest::currentTestFailed()) {
                qWarning("It was case %d of .%s, left in %s", i, suffix, qPrintable(path));
                m_folder.setAutoRemove(false);
                return;
            }
            QVERIFY2(good || !whole, qPrintable(QString("sample %1 of .%2 can't be read").arg(i).arg(suffix)));
            couldRead += good;
            if (took > slowest)
                slowest = took, slowestCase = i;
            if (more > largest)
                largest = more, largestCase = i;
            if (took > mostMs || more > mostKb)
                m_folder.setAutoRemove(false);
            QVERIFY2(took <= mostMs, qPrintable(QString("case %1 took %2 ms: %3").arg(i).arg(took).arg(path)));
            QVERIFY2(more <= mostKb, qPrintable(QString("case %1 took %2 MB: %3").arg(i).arg(more / 1024).arg(path)));
            file.remove();
        }
        qInfo("%d of .%s, %d could be read; the slowest took %lld ms (case %d), the largest %lld MB (case %d)", cases, suffix, couldRead, slowest,
              slowestCase, largest / 1024, largestCase);
    }

    // What came of a file, put to use as a person or an agent would.
    static void use(const QVector<SceneObject> &objects, const RenderSettings &render = {}, const Timing &timing = {}, const Collections &collections = {},
                    const Rules &rules = {}) {
        for (const SceneObject &object : objects) {
            if (!object.hasMesh())
                continue;
            QVERIFY2(isValidMesh(object.mesh), "a mesh that isn't one was read");
            for (const QVector3D &v : object.mesh.vertices)
                QVERIFY2(std::isfinite(v.x()) && std::isfinite(v.y()) && std::isfinite(v.z()), "a vertex is nowhere");
        }
        const QVector<SceneObject> shown = shownScene(objects, timing.first + 1);
        for (const SceneObject &object : shown) {
            for (const QVector3D &v : {object.position, object.rotation, object.scale})
                QVERIFY2(std::isfinite(v.x()) && std::isfinite(v.y()) && std::isfinite(v.z()), "an object is nowhere");
            evaluatedMesh(object);
        }
        describeScene(objects, timing, timing.first, "a file");
        sceneGlbBytes(objects, timing);
        // It opens again, with as many in it.
        QVector<SceneObject> again;
        SceneError error;
        const QByteArray saved = sceneToJson(objects, render, timing, {}, {}, collections, rules);
        QVERIFY2(sceneFromJson(saved, &again, &error), qPrintable("what was saved can't be opened: " + error.args.join(' ')));
        QCOMPARE(again.size(), objects.size());
    }

private slots:
    void initTestCase() {
        QVERIFY(m_folder.isValid());
        // Qt says of each broken picture what is wrong with it.
        QLoggingCategory::setFilterRules("qt.gui.imageio*=false");
        qInfo("The files are in %s", qPrintable(m_folder.path()));
        // Images are looked for beside the file.
        QImage picture(16, 16, QImage::Format_RGBA8888);
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 16; ++x)
                picture.setPixelColor(x, y, QColor(x * 16, y * 16, 128, 255 - x));
        QVERIFY(picture.save(m_folder.filePath("picture.png")));
        QFile png(m_folder.filePath("picture.png"));
        QVERIFY(png.open(QIODevice::ReadOnly));
        m_png = png.readAll();

        Backend scene;
        QJsonArray results;
        QString error;
        int failedAt = -1;
        QVERIFY2(applyOps(scene, QJsonDocument::fromJson(richOps).array(), &results, &error, &failedAt), qPrintable(error));
        m_scene = sceneToJson(scene.storedObjects(), scene.renderSettings(), scene.timing(), {}, {}, scene.collections(), scene.rules());
        QVector<SceneObject> objects = scene.storedObjects();
        SceneTexture texture;
        texture.image = m_folder.filePath("picture.png");
        texture.roughness = texture.image;
        for (SceneObject &object : objects)
            if (object.hasMesh())
                object.material.texture = texture;
        m_glb = sceneGlbBytes(objects, scene.timing());
        const QString obj = m_folder.filePath("sample.obj");
        QString why;
        QVERIFY2(writeObj(objects, obj, &why), qPrintable(why));
        for (const char *name : {"sample.usda", "sample.usdz"})
            QVERIFY2(writeUsd(objects, {scene.timing()}, m_folder.filePath(name), &why), qPrintable(why));
        for (auto [name, bytes] : {std::pair("sample.obj", &m_obj), std::pair("sample.mtl", &m_mtl), std::pair("sample.usda", &m_usda),
                                   std::pair("sample.usdz", &m_usdz)}) {
            QFile file(m_folder.filePath(name));
            QVERIFY(file.open(QIODevice::ReadOnly));
            *bytes = file.readAll();
        }
    }

    void scenes() {
        Samples samples{m_scene, ops(R"({'format':'omablend','version':3,'objects':[
 {'id':'bbbbbbbb','name':'Tent','kind':'mesh','position':[0,0,0],'rotation':[0,0,0],'scale':[1,1,1],'color':'#b8bcc4',
  'mesh':{'vertices':[[0,0,0],[1,0,0],[1,0,1],[0,0,1],[0.5,1,0.5]],'faces':[[0,1,2,3],[0,4,1],[1,4,2],[2,4,3],[3,4,0]]},
  'modifiers':[{'type':'subdivision','levels':2}]}],
 'collections':[{'id':'cccccccc','name':'House'}],
 'rules':[{'id':'dddddddd','rule':'onFloor','object':'bbbbbbbb'}],
 'render':{'width':640,'height':480,'exposure':1},'environment':{'kind':'sky','sunHeight':20},
 'animation':{'first':1,'last':50,'fps':24}})")};
        tryAll("omablend", 250, samples, damagedJson, [](const QString &, const QByteArray &bytes) {
            QVector<SceneObject> objects;
            SceneError error;
            RenderSettings render;
            Timing timing;
            Collections collections;
            Rules rules;
            if (!sceneFromJson(bytes, &objects, &error, &render, &timing, nullptr, nullptr, &collections, &rules))
                return false;
            use(objects, render, timing, collections, rules);
            return true;
        });
    }

    void glb() { models("glb", 120, {m_glb}, damagedGlb); }

    void gltf() {
        // By hand, with what the exporter doesn't write: a sparse accessor,
        // a strip, a skin, a stride and buffers in the text.
        QByteArray numbers;
        const auto put = [&](auto value) {
            QByteArray bytes(sizeof(value), 0);
            qToLittleEndian(value, bytes.data());
            numbers += bytes;
        };
        for (const float v : {0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f, 1.f, 1.f, 0.f})
            put(v);
        for (const quint16 i : {0, 1, 2, 3})
            put(i);
        put(quint16(3)), put(quint16(0));
        for (const float v : {2.f, 2.f, 0.f})
            put(v);
        const QByteArray text = ops(R"({'asset':{'version':'2.0'},'scene':0,'scenes':[{'nodes':[0]}],
 'nodes':[{'mesh':0,'name':'A','children':[1,2],'matrix':[1,0,0,0,0,1,0,0,0,0,1,0,3,0,0,1]},
          {'mesh':0,'skin':0,'translation':[1,2,3],'rotation':[0,0.7071068,0,0.7071068],'scale':[1,2,1]},{'name':'Joint'}],
 'skins':[{'joints':[2]}],
 'meshes':[{'primitives':[{'attributes':{'POSITION':0},'indices':1,'mode':5,'material':0},{'attributes':{'POSITION':2},'indices':1,'mode':4}]}],
 'materials':[{'name':'M','pbrMetallicRoughness':{'baseColorFactor':[1,0.5,0.2,1],'baseColorTexture':{'index':0}}}],
 'textures':[{'source':0}],'images':[{'uri':'picture.png'}],
 'accessors':[{'bufferView':0,'componentType':5126,'count':4,'type':'VEC3','min':[0,0,0],'max':[1,1,0]},
              {'bufferView':1,'componentType':5123,'count':3,'type':'SCALAR'},
              {'bufferView':0,'componentType':5126,'count':4,'type':'VEC3',
               'sparse':{'count':1,'indices':{'bufferView':2,'componentType':5123},'values':{'bufferView':3}}}],
 'bufferViews':[{'buffer':0,'byteOffset':0,'byteLength':48,'byteStride':12},{'buffer':0,'byteOffset':48,'byteLength':8},
                {'buffer':0,'byteOffset':56,'byteLength':4},{'buffer':0,'byteOffset':60,'byteLength':12}],
 'animations':[{'samplers':[{'input':1,'output':0}],'channels':[{'sampler':0,'target':{'node':0,'path':'translation'}}]}],
 'buffers':[{'byteLength':72,'uri':'data:application/octet-stream;base64,)") + numbers.toBase64() + ops("'}]}");
        models("gltf", 500, {text}, damagedJson);
    }

    void obj() { models("obj", 200, {m_obj, "o A\nv 0 0 0\nv 1 0 0\nv 0 1 0\nv 0 0 1\nf 1/1/1 2//2 -2\ng B\nusemtl Red\nf 1 2 3 4\n"}, damagedText); }

    void usda() { models("usda", 200, {m_usda, usdParts}, damagedText); }

    void usdz() { models("usdz", 120, {m_usdz}, damagedBytes); }

    // None are written here: usdimport_tests damages one of its own, and
    // OMABLEND_SAMPLES may hold others.
    void usdc() {
        if (!withOwn({}, "usdc").isEmpty())
            models("usdc", 200, {}, damagedBytes);
    }

    void mtl() {
        tryAll("mtl", 60, {m_mtl, "newmtl Red\nKd 1 0 0\nd 0.5\nNs 10\nmap_Kd -s 2 2 2 -o 0.1 0 0 picture.png\nmap_Bump -bm 2 picture.png\n"},
               damagedText, [&](const QString &path, const QByteArray &) {
                   QFile obj(path + ".obj");
                   if (!obj.open(QIODevice::WriteOnly))
                       return false;
                   obj.write(QByteArray(m_obj).replace("mtllib sample.mtl", "mtllib " + QFileInfo(path).fileName().toUtf8()));
                   obj.close();
                   HeldImages held;
                   const ObjImport model = readModelWithImages(obj.fileName(), &held);
                   if (model.ok())
                       use(model.objects);
                   obj.remove();
                   return model.ok();
               });
    }

    void fbx() {
        const QByteArray text = ops(R"(; FBX 7.4.0 project file
FBXHeaderExtension: {
FBXHeaderVersion: 1003
FBXVersion: 7400
}
GlobalSettings: {
Version: 1000
Properties70: {
P: 'UpAxis', 'int', '', 'A',1
P: 'UpAxisSign', 'int', '', 'A',1
P: 'FrontAxis', 'int', '', 'A',2
P: 'FrontAxisSign', 'int', '', 'A',1
P: 'CoordAxis', 'int', '', 'A',0
P: 'CoordAxisSign', 'int', '', 'A',1
P: 'UnitScaleFactor', 'double', '', 'A',100
}
}
Objects: {
Model: 10, 'Model::Tile', 'Mesh' {
Version: 232
Properties70: {
P: 'Lcl Translation', 'Lcl Translation', '', 'A',1,2,3
P: 'Lcl Rotation', 'Lcl Rotation', '', 'A',0,90,0
P: 'Lcl Scaling', 'Lcl Scaling', '', 'A',1,2,1
P: 'RotationPivot', 'Vector3D', '', 'A',1,0,0
}
}
Model: 11, 'Model::View', 'Camera' {
Version: 232
}
Model: 12, 'Model::Bulb', 'Light' {
Version: 232
}
NodeAttribute: 21, 'NodeAttribute::', 'Camera' {
Properties70: {
P: 'FieldOfView', 'Number', '', 'A',40
}
}
NodeAttribute: 22, 'NodeAttribute::', 'Light' {
Properties70: {
P: 'Intensity', 'Number', '', 'A',100
}
}
Geometry: 20, 'Geometry::Shape', 'Mesh' {
Vertices: *15 {
a: -1,0,1, 1,0,1, 1,0,-1, -1,0,-1, 0,0,-2
}
PolygonVertexIndex: *7 {
a: 0,1,2,-4, 3,2,-5
}
GeometryVersion: 124
LayerElementUV: 0 {
Version: 101
Name: 'map1'
MappingInformationType: 'ByPolygonVertex'
ReferenceInformationType: 'Direct'
UV: *14 {
a: 0,0, 1,0, 1,1, 0,1, 0,0, .5,0, .25,.75
}
}
LayerElementMaterial: 0 {
Version: 101
MappingInformationType: 'ByPolygon'
ReferenceInformationType: 'IndexToDirect'
Materials: *2 {
a: 0,1
}
}
Layer: 0 {
Version: 100
LayerElement: {
Type: 'LayerElementUV'
TypedIndex: 0
}
LayerElement: {
Type: 'LayerElementMaterial'
TypedIndex: 0
}
}
}
Material: 30, 'Material::Paint', '' {
Version: 102
ShadingModel: 'phong'
Properties70: {
P: 'DiffuseColor', 'Color', '', 'A',1,0.5,0
P: 'Shininess', 'Number', '', 'A',20
}
}
Material: 31, 'Material::Steel', '' {
Version: 102
ShadingModel: 'lambert'
}
Texture: 40, 'Texture::picture', '' {
Type: 'TextureVideoClip'
Version: 202
FileName: 'C:/a.png'
RelativeFilename: 'picture.png'
Properties70: {
P: 'Scaling', 'Vector3D', '', 'A',2,2,1
}
}
AnimationStack: 50, 'AnimStack::Take', '' {
}
AnimationLayer: 51, 'AnimLayer::Base', '' {
}
AnimationCurveNode: 52, 'AnimCurveNode::T', '' {
}
AnimationCurve: 53, 'AnimCurve::', '' {
KeyTime: *2 {
a: 0,46186158000
}
KeyValueFloat: *2 {
a: 0,5
}
}
}
Connections: {
C: 'OO',10,0
C: 'OO',11,10
C: 'OO',12,0
C: 'OO',20,10
C: 'OO',21,11
C: 'OO',22,12
C: 'OO',30,10
C: 'OO',31,10
C: 'OP',40,30, 'DiffuseColor'
C: 'OO',51,50
C: 'OO',52,51
C: 'OP',52,10, 'Lcl Translation'
C: 'OP',53,52, 'd|X'
}
)");
        models("fbx", 400, {text}, [](const QByteArray &bytes, Dice &dice, const QByteArray &other) {
            return bytes.startsWith("Kaydara") ? damagedBytes(bytes, dice, other) : damagedText(bytes, dice, other);
        });
    }

    void pictures() {
        QByteArray indexed;
        QBuffer buffer(&indexed);
        buffer.open(QIODevice::WriteOnly);
        QImage::fromData(m_png).convertToFormat(QImage::Format_Indexed8).save(&buffer, "PNG");
        tryAll("png", 700, {m_png, indexed}, damagedPng, [](const QString &path, const QByteArray &bytes) {
            sceneimage::Status status;
            const QImage image = sceneimage::load(path, &status);
            sceneimage::probe(path);
            sceneimage::sizeOf(path);
            QString why, error;
            const QImage imported = importedPixels(bytes, &why);
            if (!imported.isNull()) {
                lookAtChannel(imported, 1);
                greyOf(imported, 1);
            }
            PanoramaFile::read(path, &error);
            return !image.isNull();
        });
    }

    void panoramas() {
        // Two rows as they are, and two in runs as most programs write them.
        QByteArray plain("#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 2 +X 4\n"), runs("#?RADIANCE\nFORMAT=32-bit_rle_rgbe\nEXPOSURE=2\n\n-Y 2 +X 8\n");
        for (int i = 0; i < 8; ++i)
            plain += QByteArray("\x80\x40\x20\x81", 4);
        for (int row = 0; row < 2; ++row) {
            runs += QByteArray("\x02\x02\x00\x08", 4);
            for (int part = 0; part < 4; ++part)
                runs += QByteArray("\x84\x80\x04\x10\x20\x30\x40", 7);
        }
        tryAll("hdr", 500, {plain, runs}, damagedBytes, [](const QString &path, const QByteArray &) {
            QString error;
            const Panorama panorama = PanoramaFile::read(path, &error);
            if (panorama.isNull())
                return false;
            PanoramaFile::lightScale(panorama);
            panorama.radiance({0.3f, 0.5f, -0.2f});
            return true;
        });
    }

    void exr() {
        ExrFile::Image image;
        image.size = {9, 20};
        for (const char *name : {"B", "G", "R"}) {
            ExrFile::Channel channel;
            channel.name = name;
            channel.half = *name == 'G';
            for (int i = 0; i < 180; ++i)
                channel.values << (i % 7) * 0.25f;
            image.channels << channel;
        }
        tryAll("exr", 500, {ExrFile::toBytes(image)}, damagedBytes, [](const QString &, const QByteArray &bytes) {
            ExrFile::Image read;
            QString error;
            return ExrFile::fromBytes(bytes, &read, &error);
        });
    }

    void recipes() {
        Samples samples;
        for (const QString &name : builtinrecipes::names())
            samples << QJsonDocument(builtinrecipes::named(name)->toJson()).toJson(QJsonDocument::Compact);
        tryAll("json", 700, samples, damagedJson, [](const QString &, const QByteArray &bytes) {
            QString why;
            const auto recipe = Recipe::read(QJsonDocument::fromJson(bytes).object(), &why);
            if (!recipe) {
                [&] { QVERIFY2(!why.isEmpty(), "refused without a word"); }();
                return false;
            }
            RecipeGiven given;
            given.base = makePrimitive("cube");
            for (const RecipeInput &input : recipe->inputs)
                if (input.kind == RecipeInput::Object)
                    given.objects[input.name].mesh = makePrimitive("sphere");
            const RecipeMade made = makeRecipe(*recipe, given);
            [&] {
                QVERIFY2(!made.ok() || isValidMesh(made.mesh), "it made a mesh that isn't one");
                QVERIFY(Recipe::read(recipe->toJson(), &why));
            }();
            return true;
        });
    }

    // What an agent sends is as good as a file from a stranger.
    void edits() {
        const Samples samples{richOps, ops(R"([
 {'op':'add','kind':'cube','name':'A'},{'op':'add','kind':'cylinder','name':'B','position':[3,0,0]},
 {'op':'set','object':'A','restOn':'B'},{'op':'set','object':'B','lookAt':[0,0,0]},
 {'op':'lathe','name':'Vase','profile':[[0,0],[0.3,0],[0.45,0.4],[0.2,0.9],[0.26,1]]},
 {'op':'extrude','name':'Wall','outline':[[-2,0],[2,0],[2,2.5],[-2,2.5]],'depth':0.2},
 {'op':'sweep','name':'Pipe','radius':0.05,'path':[[0,0,0],[0,1,0],[1,1,0]]},
 {'op':'divide','object':'A','faces':{'where':'up < 0.5','near':'B','within':9},'across':3,'up':2},
 {'op':'inset','object':'A','faces':{'where':'abs(up) < 0.5 and x > 0','space':'object'},'each':true,'amount':0.02,'depth':-0.1,'material':'Glass'},
 {'op':'add','kind':'cube','name':'Around','scale':9},{'op':'paint','object':'A','material':'Snow','faces':{'inside':'Around','where':'height > 0.1'},'color':'#ffffff'},
 {'op':'inset','object':'A','faces':'top','amount':0.1},{'op':'extrudeFaces','object':'A','faces':'top','amount':-0.3},
 {'op':'link','objects':['B'],'to':'A'},{'op':'unlink','object':'B'},
 {'op':'set','object':'A','position':[1,2,3],'rotation':[10,20,30],'roughness':0.4},
 {'op':'key','object':'A','channel':'scale','keys':[{'frame':1,'value':[1,1,1]},{'frame':9,'value':[2,1,1]}]},
 {'op':'retime','from':1,'to':88,'stretch':1.2},{'op':'remove','object':'B'}])")};
        tryAll("ops", 250, samples, damagedJson, [](const QString &, const QByteArray &bytes) {
            Backend scene;
            scene.keepNoHistory(); // As the command has it.
            QJsonArray results;
            QString error;
            int failedAt = -1;
            const bool did = applyOps(scene, QJsonDocument::fromJson(bytes).array(), &results, &error, &failedAt);
            if (qEnvironmentVariableIsSet("OMABLEND_CASE"))
                qInfo("%s", qPrintable(error));
            [&] { QVERIFY2(did || !error.isEmpty(), "refused without a word"); }();
            use(scene.storedObjects(), scene.renderSettings(), scene.timing(), scene.collections(), scene.rules());
            return did;
        });
    }

private:
    void models(const char *suffix, int cases, const Samples &samples, Damage damage) {
        tryAll(suffix, cases, samples, damage, [](const QString &path, const QByteArray &) {
            HeldImages held;
            const ObjImport model = readModelWithImages(path, &held);
            if (model.ok())
                use(model.objects, {}, model.timing);
            return model.ok();
        });
    }
};

// Text is made with fonts, which are the window system's.
QTEST_MAIN(BadInputTests)
#include "badinput_tests.moc"
