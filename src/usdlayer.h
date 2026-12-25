#pragma once

#include <QByteArray>
#include <QHash>
#include <QPair>
#include <QString>
#include <QVector>
#include <memory>
#include <vector>

// One file of a USD scene, a "layer", as it stands: what it says of each prim,
// with nothing of the files it names worked in (see usdstage.h for that). Text
// (.usda) and crate files (.usdc) give the same thing.
//
// Only the tree is read at first: a value is kept as where it is in the file
// and read when it is asked for, so what nothing here has a use for costs
// nothing, however large.
//
// The files come from strangers. Everything that is read is counted against
// limits, every offset, count and index in a crate file is checked against
// what is there, and nothing calls itself deeper than the file is nested.

// What all the layers of one scene may come to together.
struct UsdMeter {
    // What a word or a path costs beside a number, and an item of a list that
    // stands for something to go and look up. Each takes some 60 bytes or more
    // to hold, where a file can say it in two or four.
    static constexpr qint64 word = 8, arc = 4, target = 16;

    qint64 prims = 200 * 1000;
    qint64 properties = 2000 * 1000;
    // Numbers and words unpacked from values.
    qint64 values = 128 * 1000 * 1000;
    // References gone through and the prims they give, which a small file can
    // multiply without end.
    qint64 work = 8 * 1000 * 1000;
    // Which of them ran out, a clause for saying so.
    QString exceeded;

    bool takePrims(qint64 count) { return take(&prims, count, "it has more than 200000 prims, more than Omablend imports."); }
    bool takeProperties(qint64 count) { return take(&properties, count, "it has more than 2000000 properties, more than Omablend imports."); }
    bool takeValues(qint64 count) { return take(&values, count, "its values unpack into more than Omablend imports."); }
    bool takeWork(qint64 count) { return take(&work, count, "its references bring more than Omablend imports."); }

private:
    bool take(qint64 *left, qint64 count, const char *said) {
        if (count >= 0 && count <= *left) {
            *left -= count;
            return true;
        }
        *left = 0;
        exceeded = QString::fromLatin1(said);
        return false;
    }
};

// Where a value is: a piece of a text, or a crate's 64 bits that say it.
struct UsdRaw {
    bool given = false;
    quint64 at = 0;
    quint64 end = 0;
};

// A value read. Vectors, quaternions (the real part first) and matrices (a row
// after another) are so many numbers for each item.
struct UsdValue {
    bool blocked = false; // Said to be nothing, whatever a weaker file says.
    int width = 1;
    QVector<double> numbers;
    QVector<QByteArray> words; // Strings, tokens and the files of assets.

    bool isEmpty() const { return numbers.isEmpty() && words.isEmpty(); }
    double number(qsizetype at = 0, double otherwise = 0) const { return at < numbers.size() ? numbers[at] : otherwise; }
    QByteArray word() const { return words.value(0); }
    qsizetype count() const { return numbers.size() / width; }
};

// Additions to a list that several files have a say in.
template <typename Item>
struct UsdListEdit {
    bool explicitly = false; // The items are all there is.
    QVector<Item> items;     // In the order they come in.
    QVector<Item> removed;
};

struct UsdProperty {
    QByteArray type; // "float3[]", or empty for a relationship.
    UsdRaw value, samples;
    bool hasTargets = false;
    QVector<QByteArray> targets; // What a relationship names, or what an attribute gets its value from.
    QByteArray interpolation;
    int elementSize = 1;
    bool spline = false;
};

struct UsdArc {
    QByteArray file; // Empty for the same layers.
    QByteArray prim; // Empty for the file's default.
    double offset = 0, scale = 1;
    bool operator==(const UsdArc &other) const { return file == other.file && prim == other.prim; }
};

enum class UsdSpecifier { Def, Over, Class };

// What one layer says of one prim, or of one variant of one.
struct UsdSpec {
    QByteArray name;
    int parent = -1;
    bool isVariant = false;
    UsdSpecifier specifier = UsdSpecifier::Over;
    QByteArray type;
    signed char active = -1; // -1 for nothing said.
    QByteArray displayName;
    bool clips = false;
    QVector<int> children;
    QHash<QByteArray, int> childNamed;
    QHash<QByteArray, UsdProperty> properties;
    UsdListEdit<UsdArc> references, payloads;
    UsdListEdit<QByteArray> inherits, specializes;
    QHash<QByteArray, QByteArray> selections;
    // By the name of the set and then of the variant, the sets in order.
    QVector<QPair<QByteArray, QHash<QByteArray, int>>> variants;
};

struct UsdSubLayer {
    QByteArray file;
    double offset = 0, scale = 1;
};

class UsdLayer {
public:
    explicit UsdLayer(UsdMeter *meter) : meter(meter) { specs.resize(1); }
    virtual ~UsdLayer() = default;
    UsdLayer(const UsdLayer &) = delete;
    UsdLayer &operator=(const UsdLayer &) = delete;

    // The first stands for the whole file, over its first prims.
    std::vector<UsdSpec> specs;

    QByteArray doc, defaultPrim, upAxis;
    double metersPerUnit = 0, timeCodesPerSecond = 0, framesPerSecond = 0; // 0 for not given.
    double startTime = 0, endTime = 0;
    bool hasStart = false, hasEnd = false;
    QVector<UsdSubLayer> subLayers;

    // The value there, given the type it is said to have. False when the file
    // is broken there or too large, with error said.
    virtual bool read(const UsdRaw &raw, const QByteArray &type, UsdValue *out) = 0;
    // The times of an attribute that changes, in order, and the value at each.
    virtual bool readSamples(const UsdRaw &raw, QVector<double> *times, QVector<UsdRaw> *values) = 0;

    // The path of a prim in this file, "/World/Chair", without its variants.
    QByteArray pathOf(int spec) const;

    QString error; // A clause about "it", ending in a full stop.

protected:
    bool refuse(const QString &why) {
        if (error.isEmpty())
            error = why;
        return false;
    }
    bool refuseLimit() { return refuse(meter->exceeded); }
    // A new prim or variant under this one, or the one of that name. -1 when
    // there are too many.
    int addSpec(int parent, const QByteArray &name, bool isVariant = false);

    UsdMeter *meter;
};

// As many levels of prims in prims as are read.
constexpr int maxUsdDepth = 1000;

// How many numbers an item of a type has, "point3f[]" having 3 and "token" 0.
int usdWidth(const QByteArray &type);
bool isUsdAsset(const QByteArray &type);

// Reads a file by its own first bytes, whatever it is called, or returns null
// with why, a clause. The bytes are kept, so where they lie must outlast the
// layer when they are only looked at.
std::unique_ptr<UsdLayer> readUsdLayer(const QByteArray &bytes, UsdMeter *meter, QString *why);
// Those it chooses between.
std::unique_ptr<UsdLayer> readUsdText(const QByteArray &bytes, UsdMeter *meter, QString *why);
std::unique_ptr<UsdLayer> readUsdCrate(const QByteArray &bytes, UsdMeter *meter, QString *why);
