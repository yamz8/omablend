#include "usdlayer.h"

#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <unordered_map>

// Crate files, the binary form of USD, as the AOUSD core specification 1.1 has
// them, and OpenUSD where that leaves something out: a list of blocks at the
// end of the file names the tokens, the fields (a name and a value), the sets
// of fields, the paths and what has which of them. All of those are packed, by
// differences and then by LZ4, both unpacked here.
//
// Read from version 0.4 on, which is from 2016.

namespace {
constexpr quint64 maxTokenBytes = 256ull * 1024 * 1024;
constexpr quint64 maxTableEntries = 16 * 1000 * 1000;
constexpr quint64 maxTokens = 4 * 1000 * 1000;

template <typename T> T little(const char *at) { return qFromLittleEndian<T>(at); }

// LZ4's block format: runs of plain bytes, each followed by a piece of what is
// already there to repeat. Returns how much was written, or -1.
qint64 unpackBlock(const uchar *in, qint64 size, uchar *out, qint64 room) {
    const uchar *const end = in + size;
    qint64 made = 0;
    // A length of 15 goes on in the bytes that follow.
    const auto more = [&](qint64 *length) {
        uchar next = 255;
        while (next == 255) {
            if (in >= end || *length > room)
                return false;
            next = *in++;
            *length += next;
        }
        return true;
    };
    while (in < end) {
        const uchar both = *in++;
        qint64 plain = both >> 4, repeated = both & 15;
        if (plain == 15 && !more(&plain))
            return -1;
        if (plain > end - in || plain > room - made)
            return -1;
        std::memcpy(out + made, in, size_t(plain));
        in += plain, made += plain;
        if (in == end)
            return made; // The last has nothing to repeat.
        if (end - in < 2)
            return -1;
        const qint64 back = in[0] | in[1] << 8;
        in += 2;
        if (repeated == 15 && !more(&repeated))
            return -1;
        repeated += 4;
        if (back == 0 || back > made || repeated > room - made)
            return -1;
        // It may overlap what it writes, which repeats it over and over.
        for (qint64 i = 0; i < repeated; ++i, ++made)
            out[made] = out[made - back];
    }
    return made;
}

// What a crate packs: a count of pieces, 0 for one that is all of it, and
// otherwise each with its size before it. Empty when it is broken.
QByteArray unpack(const char *data, qint64 size, qint64 room) {
    // LZ4 can't make more than 255 bytes of one, so a small file can't ask
    // for much.
    if (size < 1 || room < 0 || room / 255 > size)
        return {};
    QByteArray out(room, Qt::Uninitialized);
    uchar *to = reinterpret_cast<uchar *>(out.data());
    const uchar *from = reinterpret_cast<const uchar *>(data);
    const int pieces = from[0];
    qint64 at = 1, made = 0;
    if (pieces == 0) {
        made = unpackBlock(from + at, size - at, to, room);
    } else {
        for (int i = 0; i < pieces; ++i) {
            if (size - at < 4)
                return {};
            const qint64 length = little<qint32>(data + at);
            at += 4;
            if (length < 1 || length > size - at)
                return {};
            const qint64 one = unpackBlock(from + at, length, to + made, room - made);
            if (one < 0)
                return {};
            made += one, at += length;
        }
    }
    if (made < 0)
        return {};
    out.truncate(made);
    return out;
}

// Whole numbers packed as differences: the commonest of those, two bits for
// each that say how large it is, and then those that aren't the commonest.
template <typename Whole, typename Half, typename Quarter, typename Out>
bool unpackWhole(const QByteArray &bytes, qint64 count, QVector<Out> *out) {
    const qint64 codes = (count + 3) / 4;
    if (bytes.size() < qint64(sizeof(Whole)) + codes)
        return false;
    const char *data = bytes.constData();
    const Whole common = little<Whole>(data);
    const char *code = data + sizeof(Whole), *value = code + codes, *end = data + bytes.size();
    using Unsigned = std::make_unsigned_t<Whole>;
    out->resize(count);
    Unsigned sum = 0;
    for (qint64 i = 0; i < count; ++i) {
        Whole step = common;
        const int which = uchar(code[i / 4]) >> (2 * (i % 4)) & 3;
        const qint64 wide = which == 0 ? 0 : which == 1 ? sizeof(Quarter) : which == 2 ? sizeof(Half) : sizeof(Whole);
        if (end - value < wide)
            return false;
        if (which == 1)
            step = little<Quarter>(value);
        else if (which == 2)
            step = little<Half>(value);
        else if (which == 3)
            step = little<Whole>(value);
        value += wide;
        sum += Unsigned(step);
        (*out)[i] = Out(Whole(sum));
    }
    return true;
}

// The most bytes a packed list of numbers can be before LZ4.
qint64 packedRoom(qint64 count, qint64 wide) { return wide + (count + 3) / 4 + count * wide; }

double fromHalf(quint16 bits) {
    const int exponent = bits >> 10 & 31, part = bits & 1023;
    double value = exponent == 0    ? std::ldexp(part, -24)
        : exponent == 31 ? (part ? std::numeric_limits<double>::quiet_NaN() : std::numeric_limits<double>::infinity())
                         : std::ldexp(1024 + part, exponent - 25);
    return bits & 0x8000 ? -value : value;
}

// A crate's numbers for the types of values.
enum Type {
    Bool = 1, UChar, Int, UInt, Int64, UInt64, Half, Float, Double, String, Token, Asset, Matrix2d, Matrix3d, Matrix4d, QuatD, QuatF, QuatH,
    Double2, Float2, Half2, Int2, Double3, Float3, Half3, Int3, Double4, Float4, Half4, Int4, Dictionary, TokenListOp, StringListOp, PathListOp,
    ReferenceListOp, IntListOp, Int64ListOp, UIntListOp, UInt64ListOp, PathVector, TokenVector, Specifier, Permission, Variability,
    VariantSelectionMap, TimeSamples, Payload, DoubleVector, LayerOffsetVector, StringVector, ValueBlock, Value, UnregisteredValue,
    UnregisteredValueListOp, PayloadListOp, TimeCode, PathExpression, Relocates, Spline,
};
// What the numbers of a type are made of, and how many an item has.
struct Shape {
    int part = 0; // Bool to Double, or 0 for what isn't numbers.
    int count = 0;
};
Shape shapeOf(int type) {
    switch (type) {
    case Bool: case UChar: case Int: case UInt: case Int64: case UInt64: case Half: case Float: case Double: return {type, 1};
    case TimeCode: return {Double, 1};
    case Matrix2d: return {Double, 4};
    case Matrix3d: return {Double, 9};
    case Matrix4d: return {Double, 16};
    case QuatD: return {Double, 4};
    case QuatF: return {Float, 4};
    case QuatH: return {Half, 4};
    case Double2: case Double3: case Double4: return {Double, 2 + (type - Double2) / 4};
    case Float2: case Float3: case Float4: return {Float, 2 + (type - Float2) / 4};
    case Half2: case Half3: case Half4: return {Half, 2 + (type - Half2) / 4};
    case Int2: case Int3: case Int4: return {Int, 2 + (type - Int2) / 4};
    default: return {};
    }
}
qint64 bytesOf(int part) {
    switch (part) {
    case Bool: case UChar: return 1;
    case Half: return 2;
    case Int: case UInt: case Float: return 4;
    default: return 8;
    }
}
double partAt(const char *at, int part) {
    switch (part) {
    case Bool: return *at != 0;
    case UChar: return uchar(*at);
    case Int: return little<qint32>(at);
    case UInt: return little<quint32>(at);
    case Int64: return double(little<qint64>(at));
    case UInt64: return double(little<quint64>(at));
    case Half: return fromHalf(little<quint16>(at));
    case Float: return little<float>(at);
    default: return little<double>(at);
    }
}

// The 64 bits that say a value: what it is, and either itself or where it is.
struct Rep {
    quint64 bits;
    int type() const { return int(bits >> 48 & 0xFF); }
    bool isArray() const { return bits >> 63 & 1; }
    bool isInlined() const { return bits >> 62 & 1; }
    bool isPacked() const { return bits >> 61 & 1; }
    quint64 payload() const { return bits & 0xFFFFFFFFFFFFull; }
};

class CrateLayer : public UsdLayer {
public:
    CrateLayer(const QByteArray &bytes, UsdMeter *meter) : UsdLayer(meter), m_bytes(bytes) {}
    bool load();
    bool read(const UsdRaw &raw, const QByteArray &type, UsdValue *out) override;
    bool readSamples(const UsdRaw &raw, QVector<double> *times, QVector<UsdRaw> *values) override;

private:
    // Goes through a piece of the file, every step held to its end. Once a
    // step is past it nothing more is read, and `ok` says so.
    struct Cursor {
        const char *data;
        quint64 at, end;
        bool ok = true;
        bool has(quint64 count) {
            ok = ok && at <= end && count <= end - at;
            return ok;
        }
        template <typename T> T next() {
            if (!has(sizeof(T)))
                return T();
            const T out = little<T>(data + at);
            at += sizeof(T);
            return out;
        }
    };
    Cursor from(quint64 at) const { return {m_bytes.constData(), at, quint64(m_bytes.size())}; }
    bool broken() { return refuse(QStringLiteral("its data is damaged.")); }
    bool isBefore(int minor) const { return m_minor < minor; }

    bool section(const char *name, Cursor *out) const;
    bool packed(Cursor *at, quint64 count, QVector<qint32> *out);
    quint64 countAt(Cursor *at) const {
        if (isBefore(5))
            at->next<quint32>(); // How many ways the list goes, which was always 1.
        return isBefore(7) ? at->next<quint32>() : at->next<quint64>();
    }
    bool loadTokens();
    bool loadFields();
    bool loadPaths();
    bool loadSpecs();
    bool take(int spec, int kind, quint32 fields);

    QByteArray token(quint32 at) const { return at < quint32(m_tokens.size()) ? m_tokens[at] : QByteArray(); }
    QByteArray string(quint32 at) const { return at < quint32(m_strings.size()) ? token(m_strings[at]) : QByteArray(); }
    QByteArray pathText(quint32 at) const;
    bool path(Cursor *at, QByteArray *out);
    // What stopped it: a limit passed, or what the file says.
    bool stopped() { return meter->exceeded.isEmpty() ? broken() : refuseLimit(); }

    // The items of one of a list edit's lists, each read by `one`.
    template <typename Item, typename One>
    bool edit(Rep rep, UsdListEdit<Item> *out, const One &one);
    bool arc(Cursor *at, bool isPayload, UsdArc *out);
    bool words(Rep rep, QVector<QByteArray> *out);
    double real(Rep rep) const;
    QByteArray wordOf(Rep rep) const;
    bool ownNumbers(Rep rep, UsdValue *out);

    QByteArray m_bytes;
    int m_minor = 0;
    struct Section {
        QByteArray name;
        quint64 at, size;
    };
    QVector<Section> m_sections;
    QVector<QByteArray> m_tokens;
    QVector<quint32> m_strings;
    QVector<qint32> m_fieldNames, m_fieldSets;
    QVector<quint64> m_fieldValues;
    struct Path {
        int parent = -1;
        int depth = 0;
        QByteArray name;
        bool isProperty = false, isThere = false;
    };
    std::vector<Path> m_paths;
    std::unordered_map<int, QVector<QByteArray>> m_orders; // Of what is in each spec.
    int m_property = 0; // The path of the one being read.
};

bool CrateLayer::section(const char *name, Cursor *out) const {
    for (const Section &one : m_sections)
        if (one.name == name) {
            *out = {m_bytes.constData(), one.at, one.at + one.size};
            return true;
        }
    return false;
}

bool CrateLayer::packed(Cursor *at, quint64 count, QVector<qint32> *out) {
    out->clear();
    const quint64 size = at->next<quint64>();
    // A package may hold any number of files, and each of them has these.
    if (count > maxTableEntries || !at->has(size) || !meter->takeValues(qint64(count)))
        return false;
    if (count == 0) {
        at->at += size;
        return true;
    }
    const QByteArray bytes = unpack(at->data + at->at, qint64(size), std::min(packedRoom(qint64(count), 4), qint64(size) * 255));
    at->at += size;
    return unpackWhole<qint32, qint16, qint8>(bytes, qint64(count), out);
}

bool CrateLayer::loadTokens() {
    Cursor at{};
    if (!section("TOKENS", &at))
        return broken();
    const quint64 count = at.next<quint64>(), size = at.next<quint64>(), small = at.next<quint64>();
    if (!at.has(small) || count > maxTableEntries || size > maxTokenBytes || count > size)
        return broken();
    if (count > maxTokens)
        return refuse(QString("it has more than %1 names, more than Omablend imports.").arg(maxTokens));
    if (!meter->takeValues(qint64(count) * UsdMeter::word + qint64(size) / 8))
        return refuseLimit();
    const QByteArray text = unpack(at.data + at.at, qint64(small), qint64(size));
    if (quint64(text.size()) != size || (size > 0 && !text.endsWith('\0')))
        return broken();
    m_tokens.reserve(qsizetype(count));
    qsizetype from = 0;
    while (from < text.size() && quint64(m_tokens.size()) < count) {
        const qsizetype end = text.indexOf('\0', from);
        m_tokens << text.mid(from, end - from);
        from = end + 1;
    }
    if (quint64(m_tokens.size()) != count)
        return broken();
    if (section("STRINGS", &at)) {
        const quint64 strings = at.next<quint64>();
        if (strings > maxTableEntries || !at.has(strings * 4))
            return broken();
        m_strings.reserve(qsizetype(strings));
        for (quint64 i = 0; i < strings; ++i)
            m_strings << at.next<quint32>();
    }
    return true;
}

bool CrateLayer::loadFields() {
    Cursor at{};
    if (!section("FIELDS", &at))
        return broken();
    const quint64 count = at.next<quint64>();
    if (!packed(&at, count, &m_fieldNames))
        return stopped();
    const quint64 size = at.next<quint64>();
    if (!at.has(size))
        return broken();
    if (count > 0) {
        const QByteArray values = unpack(at.data + at.at, qint64(size), qint64(count) * 8);
        if (values.size() != qsizetype(count) * 8)
            return broken();
        m_fieldValues.reserve(qsizetype(count));
        for (quint64 i = 0; i < count; ++i)
            m_fieldValues << little<quint64>(values.constData() + i * 8);
    }
    if (!section("FIELDSETS", &at))
        return broken();
    return packed(&at, at.next<quint64>(), &m_fieldSets) || stopped();
}

// The paths make a tree, written from the top down: beside each is how far on
// its next sibling is, 0 when that is the next one, -1 when it has a child
// and no sibling after it, and -2 when it has neither.
bool CrateLayer::loadPaths() {
    Cursor at{};
    if (!section("PATHS", &at))
        return broken();
    // There may be one more than are in the tree: the empty one, of what names
    // a file and no prim in it.
    const quint64 all = at.next<quint64>(), count = at.next<quint64>();
    QVector<qint32> places, names, jumps;
    if (all > maxTableEntries || count > all || all > count + 1)
        return broken();
    if (!packed(&at, count, &places) || !packed(&at, count, &names) || !packed(&at, count, &jumps))
        return stopped();
    if (!meter->takeProperties(qint64(count)))
        return refuseLimit();
    m_paths.resize(size_t(all));
    struct Step {
        qint64 at;
        int parent;
    };
    std::vector<Step> steps;
    if (count > 0)
        steps.push_back({0, -1});
    while (!steps.empty()) {
        Step step = steps.back();
        steps.pop_back();
        for (;;) {
            if (step.at >= qint64(count))
                return broken();
            const quint32 place = quint32(places[step.at]);
            if (place >= all || m_paths[place].isThere)
                return broken();
            Path &path = m_paths[place];
            path.isThere = true;
            path.parent = step.parent;
            if (step.parent >= 0) {
                const qint64 name = names[step.at];
                path.isProperty = name < 0;
                path.depth = m_paths[size_t(step.parent)].depth + 1;
                // A property may be in a prim as deep as those go, and have
                // targets below it.
                if (path.depth > 2 * maxUsdDepth)
                    return refuse(QString("its prims are more than %1 deep, more than Omablend imports.").arg(maxUsdDepth));
                if (std::abs(name) >= m_tokens.size())
                    return broken();
                path.name = m_tokens[std::abs(name)];
            }
            const qint64 jump = jumps[step.at];
            const bool hasChild = jump > 0 || jump == -1, hasSibling = jump >= 0;
            if (hasChild && hasSibling)
                steps.push_back({step.at + jump, step.parent});
            if (!hasChild && !hasSibling)
                break;
            ++step.at;
            if (hasChild)
                step.parent = int(place);
        }
    }
    return true;
}

QByteArray CrateLayer::pathText(quint32 at) const {
    if (at >= m_paths.size() || !m_paths[at].isThere)
        return {};
    QVector<const Path *> parts;
    for (int one = int(at); one >= 0 && m_paths[size_t(one)].parent >= 0; one = m_paths[size_t(one)].parent)
        parts << &m_paths[size_t(one)];
    QByteArray out;
    for (auto part = parts.crbegin(); part != parts.crend(); ++part)
        // Which variant something is in is no part of what names it.
        if (!(*part)->name.startsWith('{'))
            out += ((*part)->isProperty ? '.' : '/') + (*part)->name;
    return out.isEmpty() ? QByteArray("/") : out;
}

// The path something names, by its number. A small file can name one long path
// any number of times, and each is written out, so its length counts.
bool CrateLayer::path(Cursor *at, QByteArray *out) {
    const quint32 which = at->next<quint32>();
    // The variants it is in are steps, though they leave nothing in it.
    if (which < m_paths.size() && !meter->takeWork(m_paths[which].depth / 32))
        return false;
    *out = pathText(which);
    return at->ok && meter->takeWork(out->size() / 32);
}

double CrateLayer::real(Rep rep) const {
    const Shape shape = shapeOf(rep.type());
    if (rep.isArray() || shape.count != 1)
        return 0;
    if (rep.isInlined()) {
        const quint32 bits = quint32(rep.payload());
        char four[4];
        qToLittleEndian(bits, four);
        const int part = shape.part == Double ? Float : shape.part == Int64 ? Int : shape.part == UInt64 ? UInt : shape.part;
        return partAt(four, part);
    }
    Cursor at = from(rep.payload());
    return at.has(quint64(bytesOf(shape.part))) ? partAt(at.data + at.at, shape.part) : 0;
}

QByteArray CrateLayer::wordOf(Rep rep) const {
    if (rep.isArray() || !rep.isInlined())
        return {};
    const quint32 at = quint32(rep.payload());
    return rep.type() == String ? string(at) : rep.type() == Token || rep.type() == Asset ? token(at) : QByteArray();
}

bool CrateLayer::words(Rep rep, QVector<QByteArray> *out) {
    out->clear();
    const bool list = rep.type() == TokenVector || rep.type() == StringVector;
    if (!list && !rep.isArray()) {
        *out << wordOf(rep);
        return meter->takeValues(UsdMeter::word + out->first().size() / 16) || refuseLimit();
    }
    if (rep.payload() == 0)
        return true;
    Cursor at = from(rep.payload());
    const quint64 count = list ? at.next<quint64>() : countAt(&at);
    if (count > maxTableEntries || !at.has(count * 4))
        return broken();
    if (!meter->takeValues(qint64(count) * UsdMeter::word))
        return refuseLimit();
    const bool tokens = rep.type() == Token || rep.type() == TokenVector;
    out->reserve(qsizetype(count));
    for (quint64 i = 0; i < count; ++i) {
        const quint32 one = at.next<quint32>();
        *out << (tokens ? token(one) : string(one));
    }
    return true;
}

template <typename Item, typename One>
bool CrateLayer::edit(Rep rep, UsdListEdit<Item> *out, const One &one) {
    if (rep.isInlined())
        return true;
    Cursor at = from(rep.payload());
    const quint8 has = at.next<quint8>();
    out->explicitly = has & 1;
    QVector<Item> prepended, added, appended, reordered;
    QVector<Item> *const lists[] = {&out->items, &added, &prepended, &appended, &out->removed, &reordered};
    const int bits[] = {2, 4, 32, 64, 8, 16};
    for (int i = 0; i < 6; ++i) {
        if (!(has & bits[i]))
            continue;
        const quint64 count = at.next<quint64>();
        // Each is 4 bytes at the least.
        if (count > maxTableEntries || !at.has(count * 4))
            return broken();
        if (!meter->takeWork(qint64(count) * (std::is_same_v<Item, UsdArc> ? UsdMeter::arc : 1)))
            return refuseLimit();
        for (quint64 n = 0; n < count; ++n) {
            Item item;
            if (!one(&at, &item) || !at.ok)
                return stopped();
            *lists[i] << item;
        }
    }
    if (!at.ok)
        return broken();
    out->items = prepended + out->items + added + appended;
    return true;
}

bool CrateLayer::arc(Cursor *at, bool isPayload, UsdArc *out) {
    out->file = string(at->next<quint32>());
    if (!path(at, &out->prim))
        return false;
    if (out->prim == "/")
        out->prim.clear();
    if (!isPayload || !isBefore(8)) {
        out->offset = at->next<double>();
        out->scale = at->next<double>();
    }
    if (isPayload)
        return at->ok;
    // Notes of the author's, gone past: each a name and how far on its value
    // ends.
    const quint64 notes = at->next<quint64>();
    for (quint64 i = 0; i < notes && at->ok; ++i) {
        at->next<quint32>();
        const quint64 start = at->at;
        const qint64 on = at->next<qint64>();
        if (on < 8 || !at->ok || quint64(on) + 8 > at->end - start || !meter->takeWork(1))
            return false;
        at->at = start + quint64(on) + 8;
    }
    return at->ok;
}

bool CrateLayer::take(int specAt, int kind, quint32 set) {
    const bool isProperty = kind == 1 || kind == 8;
    UsdSpec &spec = specs[size_t(isProperty ? 0 : specAt)];
    UsdProperty made;
    if (set >= quint32(m_fieldSets.size()))
        return broken();
    for (qsizetype i = set; i < m_fieldSets.size() && m_fieldSets[i] != -1; ++i) {
        const quint32 field = quint32(m_fieldSets[i]);
        if (field >= quint32(m_fieldNames.size()) || quint32(m_fieldNames[field]) >= quint32(m_tokens.size()))
            return broken();
        if (!meter->takeWork(1))
            return refuseLimit();
        const QByteArray &name = m_tokens[m_fieldNames[field]];
        const Rep rep{m_fieldValues[field]};
        const UsdRaw raw{true, rep.bits, 0};
        const auto named = [this](Cursor *at, QByteArray *out) { return path(at, out); };
        if (isProperty) {
            if (name == "typeName") {
                made.type = wordOf(rep);
            } else if (name == "default") {
                made.value = raw;
            } else if (name == "timeSamples") {
                made.samples = raw;
            } else if (name == "spline") {
                made.spline = true;
            } else if (name == "interpolation") {
                made.interpolation = wordOf(rep);
            } else if (name == "elementSize") {
                const double size = real(rep);
                made.elementSize = size >= 1 && size <= 1000 ? int(size) : 1;
            } else if ((name == "connectionPaths" || name == "targetPaths") && rep.type() == PathListOp) {
                UsdListEdit<QByteArray> edited;
                if (!edit(rep, &edited, named))
                    return false;
                made.hasTargets = true;
                made.targets = edited.items;
            }
            continue;
        }
        const auto sub = [&](qsizetype at) -> UsdSubLayer & {
            if (subLayers.size() <= at)
                subLayers.resize(at + 1);
            return subLayers[at];
        };
        if (name == "specifier" && rep.type() == Specifier) {
            const quint64 which = rep.payload();
            spec.specifier = which == 0 ? UsdSpecifier::Def : which == 2 ? UsdSpecifier::Class : UsdSpecifier::Over;
        } else if (name == "typeName") {
            spec.type = wordOf(rep);
        } else if (name == "active") {
            spec.active = rep.payload() != 0;
        } else if (name == "primChildren") {
            // The specs go by their names, and these as the author had them.
            if (rep.type() == TokenVector && !words(rep, &m_orders[specAt]))
                return false;
        } else if (name == "displayName") {
            spec.displayName = wordOf(rep);
        } else if (name == "clips") {
            spec.clips = true;
        } else if (name == "references" && rep.type() == ReferenceListOp) {
            if (!edit(rep, &spec.references, [this](Cursor *at, UsdArc *out) { return arc(at, false, out); }))
                return false;
        } else if (name == "payload" && rep.type() == PayloadListOp) {
            if (!edit(rep, &spec.payloads, [this](Cursor *at, UsdArc *out) { return arc(at, true, out); }))
                return false;
        } else if (name == "payload" && rep.type() == Payload && !rep.isInlined()) {
            Cursor at = from(rep.payload());
            UsdArc one;
            if (!arc(&at, true, &one))
                return stopped();
            spec.payloads.explicitly = true;
            spec.payloads.items = {one};
        } else if (name == "inheritPaths" && rep.type() == PathListOp) {
            if (!edit(rep, &spec.inherits, named))
                return false;
        } else if (name == "specializes" && rep.type() == PathListOp) {
            if (!edit(rep, &spec.specializes, named))
                return false;
        } else if (name == "variantSelection" && rep.type() == VariantSelectionMap && !rep.isInlined()) {
            Cursor at = from(rep.payload());
            const quint64 count = at.next<quint64>();
            if (count > maxTableEntries || !at.has(count * 8))
                return broken();
            if (!meter->takeWork(qint64(count)))
                return refuseLimit();
            for (quint64 n = 0; n < count; ++n) {
                const QByteArray chosen = string(at.next<quint32>());
                spec.selections.insert(chosen, string(at.next<quint32>()));
            }
        } else if (specAt != 0) {
            continue;
        } else if (name == "defaultPrim") {
            defaultPrim = wordOf(rep);
        } else if (name == "upAxis") {
            upAxis = wordOf(rep);
        } else if (name == "documentation") {
            doc = wordOf(rep);
        } else if (name == "metersPerUnit") {
            metersPerUnit = real(rep);
        } else if (name == "timeCodesPerSecond") {
            timeCodesPerSecond = real(rep);
        } else if (name == "framesPerSecond") {
            framesPerSecond = real(rep);
        } else if (name == "startTimeCode") {
            startTime = real(rep), hasStart = true;
        } else if (name == "endTimeCode") {
            endTime = real(rep), hasEnd = true;
        } else if (name == "subLayers") {
            QVector<QByteArray> files;
            if (!words(rep, &files))
                return false;
            for (qsizetype n = 0; n < files.size(); ++n)
                sub(n).file = files[n];
        } else if (name == "subLayerOffsets" && rep.type() == LayerOffsetVector && rep.payload() != 0) {
            Cursor at = from(rep.payload());
            const quint64 count = at.next<quint64>();
            if (count > maxTableEntries || !at.has(count * 16))
                return broken();
            for (quint64 n = 0; n < count; ++n) {
                sub(qsizetype(n)).offset = at.next<double>();
                sub(qsizetype(n)).scale = at.next<double>();
            }
        }
    }
    if (isProperty)
        specs[size_t(specAt)].properties.insert(m_paths[size_t(m_property)].name, made);
    return true;
}

bool CrateLayer::loadSpecs() {
    Cursor at{};
    if (!section("SPECS", &at))
        return broken();
    const quint64 count = at.next<quint64>();
    QVector<qint32> paths, sets, kinds;
    if (!packed(&at, count, &paths) || !packed(&at, count, &sets) || !packed(&at, count, &kinds))
        return stopped();
    // What each path is a prim or variant of. The spec of a path may come
    // before that of the one it is in, so those go by how deep they are.
    std::vector<int> specOf(m_paths.size(), -1), order;
    order.reserve(size_t(count));
    for (quint64 i = 0; i < count; ++i) {
        const quint32 path = quint32(paths[qsizetype(i)]);
        if (path >= m_paths.size() || !m_paths[path].isThere)
            return broken();
        order.push_back(int(i));
    }
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return m_paths[size_t(paths[a])].depth < m_paths[size_t(paths[b])].depth; });
    for (const int i : order) {
        const Path &path = m_paths[size_t(paths[i])];
        const int kind = kinds[i];
        const int parent = path.parent >= 0 ? specOf[size_t(path.parent)] : -1;
        int &mine = specOf[size_t(paths[i])];
        if (mine >= 0)
            return broken();
        if (kind == 7) {
            if (path.parent >= 0)
                return broken();
            mine = 0;
        } else if (parent < 0) {
            continue; // In something that isn't there, or isn't read.
        } else if (kind == 6) {
            mine = addSpec(parent, path.name);
        } else if (kind == 11 || kind == 10) {
            // "{set=}" for a set and "{set=choice}" for one of it.
            const QByteArray inside = path.name.startsWith('{') && path.name.endsWith('}') ? path.name.mid(1, path.name.size() - 2) : QByteArray();
            const qsizetype equals = inside.indexOf('=');
            if (equals < 1)
                return broken();
            const QByteArray set = inside.left(equals).trimmed(), choice = inside.mid(equals + 1).trimmed();
            auto &variants = specs[size_t(parent)].variants;
            if (!meter->takeWork(variants.size() / 8))
                return refuseLimit();
            auto found = std::find_if(variants.begin(), variants.end(), [&](const auto &one) { return one.first == set; });
            if (found == variants.end())
                variants << qMakePair(set, QHash<QByteArray, int>()), found = variants.end() - 1;
            if (kind == 11 || choice.isEmpty())
                continue;
            const int known = found->second.value(choice, -1);
            mine = known >= 0 ? known : addSpec(parent, choice, true);
            if (mine < 0)
                return false;
            for (auto &one : specs[size_t(parent)].variants)
                if (one.first == set)
                    one.second.insert(choice, mine);
        } else if (kind == 1 || kind == 8) {
            m_property = paths[i];
            if (!take(parent, kind, quint32(sets[i])))
                return false;
            continue;
        } else {
            continue;
        }
        if (mine < 0 || !take(mine, kind, quint32(sets[i])))
            return false;
    }
    for (const auto &[spec, names] : m_orders) {
        UsdSpec &in = specs[size_t(spec)];
        QHash<int, qsizetype> place;
        for (const QByteArray &name : names)
            if (const int child = in.childNamed.value(name, -1); child >= 0 && !place.contains(child))
                place.insert(child, place.size());
        std::stable_sort(in.children.begin(), in.children.end(),
                         [&](int a, int b) { return place.value(a, names.size()) < place.value(b, names.size()); });
    }
    return true;
}

bool CrateLayer::load() {
    if (m_bytes.size() < 88)
        return refuse("it is cut short.");
    const int major = uchar(m_bytes[8]);
    m_minor = uchar(m_bytes[9]);
    if (major != 0 || m_minor < 4)
        return refuse(QString("it is a crate file of version %1.%2, which Omablend doesn't read.").arg(major).arg(m_minor));
    Cursor at = from(little<quint64>(m_bytes.constData() + 16));
    const quint64 count = at.next<quint64>();
    if (!at.ok)
        return refuse("it is cut short.");
    if (count > 1000 || !at.has(count * 32))
        return broken();
    for (quint64 i = 0; i < count; ++i) {
        const char *name = at.data + at.at;
        at.at += 16;
        Section one{QByteArray(name, qsizetype(qstrnlen(name, 16))), 0, 0};
        one.at = at.next<quint64>(), one.size = at.next<quint64>();
        if (one.at > quint64(m_bytes.size()) || one.size > quint64(m_bytes.size()) - one.at)
            return refuse("it is cut short.");
        m_sections << one;
    }
    return loadTokens() && loadFields() && loadPaths() && loadSpecs();
}

bool CrateLayer::ownNumbers(Rep rep, UsdValue *out) {
    const Shape shape = shapeOf(rep.type());
    const bool turns = rep.type() == QuatD || rep.type() == QuatF || rep.type() == QuatH;
    out->width = shape.count;
    if (rep.isInlined()) {
        const quint32 bits = quint32(rep.payload());
        char four[4];
        qToLittleEndian(bits, four);
        if (shape.count == 1) {
            out->numbers << real(rep);
        } else if (rep.type() == Half2) {
            out->numbers << partAt(four, Half) << partAt(four + 2, Half);
        } else if (rep.type() == Matrix2d || rep.type() == Matrix3d || rep.type() == Matrix4d) {
            const int side = rep.type() == Matrix2d ? 2 : rep.type() == Matrix3d ? 3 : 4;
            for (int i = 0; i < side * side; ++i)
                out->numbers << (i % (side + 1) == 0 ? double(qint8(four[i / side])) : 0);
        } else {
            for (int i = 0; i < shape.count; ++i)
                out->numbers << double(qint8(four[i]));
        }
        return true;
    }
    const qint64 size = bytesOf(shape.part);
    if (!rep.isArray()) {
        Cursor at = from(rep.payload());
        if (!at.has(quint64(size * shape.count)))
            return broken();
        for (int i = 0; i < shape.count; ++i)
            out->numbers << partAt(at.data + at.at + i * size, shape.part);
    } else if (rep.payload() != 0) {
        Cursor at = from(rep.payload());
        const quint64 count = countAt(&at);
        if (!at.ok || count > quint64(std::numeric_limits<int>::max()))
            return broken();
        const qint64 all = qint64(count) * shape.count;
        // Before there is room made for them.
        const bool isPacked = rep.isPacked() && count >= 16;
        if (!isPacked && !at.has(quint64(all) * quint64(size)))
            return broken();
        if (isPacked && qint64(count) / 1020 > m_bytes.size())
            return broken();
        if (!meter->takeValues(all))
            return refuseLimit();
        if (!isPacked) {
            out->numbers.resize(all);
            double *to = out->numbers.data();
            const char *data = at.data + at.at;
            for (qint64 i = 0; i < all; ++i)
                to[i] = partAt(data + i * size, shape.part);
        } else {
            if (shape.count != 1)
                return broken();
            // The differences of whole numbers, of 4 bytes each or of 8.
            const auto whole = [&](bool wide, bool isUnsigned, QVector<double> *into) {
                const quint64 small = at.next<quint64>();
                if (!at.has(small))
                    return false;
                const QByteArray bytes = unpack(at.data + at.at, qint64(small), std::min(packedRoom(qint64(count), wide ? 8 : 4), qint64(small) * 255));
                at.at += small;
                if (wide) {
                    return isUnsigned ? unpackWhole<quint64, qint32, qint16>(bytes, qint64(count), into)
                                      : unpackWhole<qint64, qint32, qint16>(bytes, qint64(count), into);
                }
                return isUnsigned ? unpackWhole<quint32, qint16, qint8>(bytes, qint64(count), into)
                                  : unpackWhole<qint32, qint16, qint8>(bytes, qint64(count), into);
            };
            if (shape.part == Int || shape.part == UInt || shape.part == Int64 || shape.part == UInt64) {
                if (!whole(size == 8, shape.part == UInt || shape.part == UInt64, &out->numbers))
                    return broken();
            } else if (shape.part == Half || shape.part == Float || shape.part == Double) {
                // Either they are all whole, or there are few different ones,
                // in a list that the numbers then name places in.
                const char how = char(at.next<quint8>());
                if (how == 'i') {
                    if (!whole(false, false, &out->numbers))
                        return broken();
                } else if (how == 't') {
                    const quint32 different = at.next<quint32>();
                    if (!at.has(quint64(different) * quint64(size)))
                        return broken();
                    const char *table = at.data + at.at;
                    at.at += quint64(different) * quint64(size);
                    if (!whole(false, true, &out->numbers))
                        return broken();
                    for (double &one : out->numbers) {
                        if (!(one < different))
                            return broken();
                        one = partAt(table + qint64(one) * size, shape.part);
                    }
                } else {
                    return broken();
                }
            } else {
                return broken();
            }
        }
    }
    // The real part is last here and first everywhere else.
    if (turns)
        for (qsizetype i = 0; i + 3 < out->numbers.size(); i += 4)
            std::rotate(out->numbers.begin() + i, out->numbers.begin() + i + 3, out->numbers.begin() + i + 4);
    return true;
}

bool CrateLayer::read(const UsdRaw &raw, const QByteArray &, UsdValue *out) {
    *out = UsdValue();
    if (!raw.given)
        return true;
    Rep rep{raw.at};
    // A value may only say where another is. One is enough; more would be a loop.
    if (rep.type() == Value) {
        Cursor at = from(rep.payload());
        rep.bits = at.next<quint64>();
        if (!at.ok || rep.type() == Value)
            return broken();
    }
    if (rep.type() == ValueBlock) {
        out->blocked = true;
        return true;
    }
    switch (rep.type()) {
    case String:
    case Token:
    case Asset:
    case TokenVector:
    case StringVector: return words(rep, &out->words);
    case DoubleVector: {
        Cursor at = from(rep.payload());
        const quint64 count = at.next<quint64>();
        if (count > maxTableEntries || !at.has(count * 8))
            return broken();
        if (!meter->takeValues(qint64(count)))
            return refuseLimit();
        for (quint64 i = 0; i < count; ++i)
            out->numbers << at.next<double>();
        return true;
    }
    default: return shapeOf(rep.type()).count == 0 || ownNumbers(rep, out);
    }
}

bool CrateLayer::readSamples(const UsdRaw &raw, QVector<double> *times, QVector<UsdRaw> *values) {
    times->clear();
    values->clear();
    if (!raw.given)
        return true;
    const Rep rep{raw.at};
    if (rep.type() != TimeSamples || rep.isInlined())
        return broken();
    // Each of the two parts begins with how far on it ends.
    const auto on = [this](quint64 start) -> quint64 {
        Cursor at = from(start);
        const qint64 far = at.next<qint64>();
        return at.ok && far >= 8 && quint64(far) <= quint64(m_bytes.size()) - start ? start + quint64(far) : 0;
    };
    Cursor at = from(on(rep.payload()));
    if (at.at == 0)
        return broken();
    const quint64 timesBits = at.next<quint64>();
    UsdValue read;
    if (!at.ok || !this->read({true, timesBits, 0}, {}, &read))
        return broken();
    at = from(on(at.at));
    if (at.at == 0)
        return broken();
    const quint64 count = at.next<quint64>();
    if (count != quint64(read.numbers.size()) || !at.has(count * 8))
        return broken();
    if (!meter->takeValues(qint64(count) * 4))
        return refuseLimit();
    *times = read.numbers;
    for (quint64 i = 0; i < count; ++i)
        *values << UsdRaw{true, at.next<quint64>(), 0};
    return std::is_sorted(times->cbegin(), times->cend()) || broken();
}
} // namespace

std::unique_ptr<UsdLayer> readUsdCrate(const QByteArray &bytes, UsdMeter *meter, QString *why) {
    auto layer = std::make_unique<CrateLayer>(bytes, meter);
    if (layer->load())
        return layer;
    *why = layer->error;
    return nullptr;
}
