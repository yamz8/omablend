#include "usdcwrite.h"

#include <QtEndian>
#include <QHash>
#include <QIODevice>

#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <utility>

// The file is a bootstrap, then the bytes values point at, then the tables a
// reader needs to find them, then a table of contents the bootstrap names.
// Version 0.8.0 stores a value in 64 bits: the type in bits 48..55, an inline
// bit, an array bit, and either the value or where it lies.

namespace {

constexpr int typeBool = 1, typeInt = 3, typeHalf = 7, typeFloat = 8, typeDouble = 9, typeString = 10, typeToken = 11, typeAsset = 12,
              typeMatrix4d = 15, typeQuatF = 17, typeFloat2 = 20, typeDouble3 = 23, typeFloat3 = 24, typeHalf3 = 25, typeFloat4 = 28,
              typeTokenListOp = 32, typePathListOp = 34, typeReferenceListOp = 35, typeTokenVector = 41, typeSpecifier = 42,
              typeVariability = 44, typeTimeSamples = 46, typeDoubleVector = 48;

constexpr int specPrim = 6, specPseudoRoot = 7, specAttribute = 1, specRelationship = 8;
constexpr int specifierDef = 0, specifierOver = 1, specifierClass = 2;

quint64 packRep(int type, quint64 payload, bool array, bool inlined) {
    return (quint64(array) << 63) | (quint64(inlined) << 62) | (quint64(type) << 48) | (payload & 0xFFFFFFFFFFFFULL);
}
quint64 inlineRep(int type, quint32 payload) { return packRep(type, payload, false, true); }

quint32 floatBits(float value) {
    quint32 bits = 0;
    static_assert(sizeof(float) == 4, "a float is four bytes");
    std::memcpy(&bits, &value, 4);
    return bits;
}

// A compound the reader will take inline is four signed bytes, one per
// component, and nothing else. A matrix inlines only as a diagonal of those.
bool asByte(float value, qint8 *out) {
    if (!std::isfinite(value))
        return false;
    const int whole = int(value);
    if (float(whole) != value || whole < -128 || whole > 127)
        return false;
    *out = qint8(whole);
    return true;
}

quint32 packBytes(const qint8 *bytes, int count) {
    quint32 bits = 0;
    for (int i = 0; i < count; ++i)
        bits |= quint32(quint8(bytes[i])) << (8 * i);
    return bits;
}

// IEEE binary16, so the reader's fromHalf gets the same number back.
quint16 toHalf(float value) {
    quint32 bits = floatBits(value);
    const quint32 sign = (bits >> 16) & 0x8000u;
    const int exponent = int((bits >> 23) & 0xff) - 127 + 15;
    quint32 mantissa = bits & 0x7fffffu;
    if ((bits & 0x7fffffffu) == 0)
        return quint16(sign);
    if (((bits >> 23) & 0xff) == 255)
        return quint16(sign | 0x7c00u | (mantissa ? 0x200u : 0));
    if (exponent <= 0) {
        if (exponent < -10)
            return quint16(sign);
        mantissa |= 0x800000u;
        const uint shift = uint(14 - exponent);
        quint32 half = mantissa >> shift;
        const quint32 rest = mantissa & ((1u << shift) - 1u);
        if (rest > (1u << (shift - 1)) || (rest == (1u << (shift - 1)) && (half & 1u)))
            ++half;
        return quint16(sign | half);
    }
    if (exponent >= 31)
        return quint16(sign | 0x7c00u);
    quint32 half = mantissa >> 13;
    const quint32 rest = mantissa & 0xfffu;
    if ((mantissa & 0x1000u) && (rest || (half & 1u))) {
        ++half;
        if (half == 0x400u) {
            half = 0;
            if (exponent + 1 >= 31)
                return quint16(sign | 0x7c00u);
            return quint16(sign | (quint32(exponent + 1) << 10));
        }
    }
    return quint16(sign | (quint32(exponent) << 10) | half);
}

QByteArrayView spelledType(UsdType type) {
    switch (type) {
    case UsdType::Bool: return "bool";
    case UsdType::Int: return "int";
    case UsdType::Float: return "float";
    case UsdType::String: return "string";
    case UsdType::Token: return "token";
    case UsdType::Asset: return "asset";
    case UsdType::Float2: return "float2";
    case UsdType::Float3: return "float3";
    case UsdType::Float4: return "float4";
    case UsdType::Double3: return "double3";
    case UsdType::Half3: return "half3";
    case UsdType::Color3f: return "color3f";
    case UsdType::Color4f: return "color4f";
    case UsdType::Point3f: return "point3f";
    case UsdType::Normal3f: return "normal3f";
    case UsdType::Vector3f: return "vector3f";
    case UsdType::TexCoord2f: return "texCoord2f";
    case UsdType::Quatf: return "quatf";
    case UsdType::Matrix4d: return "matrix4d";
    }
    return {};
}

// Role names are only the typeName token. The value itself is the floats it
// is made of, which is how a crate stores a point3f.
int valueType(UsdType type) {
    switch (type) {
    case UsdType::Bool: return typeBool;
    case UsdType::Int: return typeInt;
    case UsdType::Float: return typeFloat;
    case UsdType::String: return typeString;
    case UsdType::Token: return typeToken;
    case UsdType::Asset: return typeAsset;
    case UsdType::Float2:
    case UsdType::TexCoord2f: return typeFloat2;
    case UsdType::Float3:
    case UsdType::Color3f:
    case UsdType::Point3f:
    case UsdType::Normal3f:
    case UsdType::Vector3f: return typeFloat3;
    case UsdType::Float4:
    case UsdType::Color4f: return typeFloat4;
    case UsdType::Double3: return typeDouble3;
    case UsdType::Half3: return typeHalf3;
    case UsdType::Quatf: return typeQuatF;
    case UsdType::Matrix4d: return typeMatrix4d;
    }
    return typeToken;
}

bool isStageDouble(QByteArrayView key) {
    return key == "endTimeCode" || key == "framesPerSecond" || key == "metersPerUnit" || key == "startTimeCode" || key == "timeCodesPerSecond";
}

// Differences, then the two bits that say how wide each one is, then LZ4,
// because a 0.8 reader unpacks both and has no plain form of these tables.
QByteArray compressInts(const QVector<qint32> &values) {
    const qsizetype count = values.size();
    QVector<qint32> diffs(count);
    QHash<qint32, int> seen;
    qint32 common = 0;
    int best = 0;
    quint32 sum = 0;
    for (qsizetype i = 0; i < count; ++i) {
        const qint32 diff = qint32(quint32(values[i]) - sum);
        sum = quint32(values[i]);
        diffs[i] = diff;
        const int n = ++seen[diff];
        if (n > best)
            best = n, common = diff;
    }
    const qsizetype codes = (count + 3) / 4;
    QByteArray out(4 + codes, '\0');
    qToLittleEndian(common, out.data());
    QByteArray extras;
    for (qsizetype i = 0; i < count; ++i) {
        const qint32 diff = diffs[i];
        int which = 0;
        if (diff != common) {
            if (diff >= -128 && diff <= 127) {
                which = 1;
                extras.append(char(qint8(diff)));
            } else if (diff >= -32768 && diff <= 32767) {
                which = 2;
                char two[2];
                qToLittleEndian(qint16(diff), two);
                extras.append(two, 2);
            } else {
                which = 3;
                char four[4];
                qToLittleEndian(diff, four);
                extras.append(four, 4);
            }
        }
        auto *code = reinterpret_cast<uchar *>(out.data() + 4 + i / 4);
        *code = uchar(*code | (which << (2 * (i % 4))));
    }
    return out + extras;
}

// One LZ4 block of literals. The reader always unpacks the tables, and a
// block of only literals is a valid block, so nothing more is required.
QByteArray lz4Store(const QByteArray &raw) {
    QByteArray out;
    out.append('\0');
    const qsizetype count = raw.size();
    out.append(char(qMin(count, qsizetype(15)) << 4));
    if (count >= 15) {
        qsizetype extra = count - 15;
        while (extra >= 255) {
            out.append(char(255));
            extra -= 255;
        }
        out.append(char(extra));
    }
    out.append(raw);
    return out;
}

} // namespace

struct UsdcFile::Data {
    explicit Data(QIODevice *device) : file(device) {
        // OpenUSD writes this first, and a property index of 0 would be
        // indistinguishable from a prim once it is negated.
        token(";-)");
    }

    struct Node {
        int parent = -1;
        quint32 name = 0;
        bool property = false;
        QVector<int> children;
        QVector<QByteArray> childPrims;
        QVector<QByteArray> props;
        int spec = -1;
    };
    struct Field {
        quint32 name = 0;
        quint64 value = 0;
    };
    struct Spec {
        int path = 0;
        int kind = 0;
        QVector<int> fields;
    };

    QIODevice *file = nullptr;
    bool failed = false;
    bool started = false;
    quint64 at = 0;

    QVector<QByteArray> tokens;
    QHash<QByteArray, quint32> tokenAt;
    QVector<quint32> strings;
    QHash<QByteArray, quint32> stringAt;
    QVector<Node> paths;
    std::map<std::array<quint32, 3>, int> childAt; // By parent, name, and whether a property.
    QVector<int> stack;
    QVector<Field> fields;
    QVector<Spec> specs;

    bool writeRaw(const char *data, qint64 size) {
        if (failed)
            return false;
        qint64 done = 0;
        while (done < size) {
            const qint64 n = file->write(data + done, size - done);
            if (n <= 0) {
                failed = true;
                return false;
            }
            done += n;
        }
        at += quint64(size);
        return true;
    }
    bool writePod(const void *data, qint64 size) { return writeRaw(static_cast<const char *>(data), size); }
    template <typename T> bool writeNum(T value) {
        char bytes[sizeof(T)];
        qToLittleEndian(value, bytes);
        return writeRaw(bytes, sizeof(T));
    }
    bool writeU8(quint8 value) { return writeRaw(reinterpret_cast<const char *>(&value), 1); }
    bool writeU32(quint32 value) { return writeNum(value); }
    bool writeU64(quint64 value) { return writeNum(value); }
    bool writeI64(qint64 value) { return writeNum(value); }
    bool writeF64(double value) { return writeNum(value); }

    bool writeFloats(const float *data, qsizetype count) {
#if Q_BYTE_ORDER == Q_LITTLE_ENDIAN
        return writeRaw(reinterpret_cast<const char *>(data), count * 4);
#else
        for (qsizetype i = 0; i < count; ++i)
            if (!writeNum(data[i]))
                return false;
        return true;
#endif
    }
    bool writeInts(const int *data, qsizetype count) {
        static_assert(sizeof(int) == 4, "an index is four bytes");
#if Q_BYTE_ORDER == Q_LITTLE_ENDIAN
        return writeRaw(reinterpret_cast<const char *>(data), count * 4);
#else
        for (qsizetype i = 0; i < count; ++i)
            if (!writeNum(qint32(data[i])))
                return false;
        return true;
#endif
    }

    quint32 token(QByteArrayView text) {
        const QByteArray key(text);
        if (const auto found = tokenAt.constFind(key); found != tokenAt.cend())
            return found.value();
        const auto id = quint32(tokens.size());
        tokens << key;
        tokenAt.insert(key, id);
        return id;
    }
    quint32 stringIndex(const QByteArray &text) {
        if (const auto found = stringAt.constFind(text); found != stringAt.cend())
            return found.value();
        const auto id = quint32(strings.size());
        strings << token(QByteArrayView(text));
        stringAt.insert(text, id);
        return id;
    }
    quint32 stringIndex(const QString &text) { return stringIndex(text.toUtf8()); }
    quint32 tokenOf(const QString &text) { return token(text.toUtf8()); }

    quint64 tokenInline(QByteArrayView text) { return inlineRep(typeToken, token(text)); }
    quint64 stringInline(const QString &text) { return inlineRep(typeString, stringIndex(text.toUtf8())); }
    quint64 boolInline(bool value) { return inlineRep(typeBool, value ? 1u : 0u); }
    quint64 doubleInline(double value) {
        const float narrow = float(value);
        if (double(narrow) == value)
            return inlineRep(typeDouble, floatBits(narrow));
        const quint64 offset = at;
        writeF64(value);
        return packRep(typeDouble, offset, false, false);
    }

    int addSpec(int path, int kind) {
        const int id = int(specs.size());
        specs << Spec{path, kind, {}};
        paths[path].spec = id;
        return id;
    }
    void addField(int spec, QByteArrayView name, quint64 value) {
        const int id = int(fields.size());
        fields << Field{token(name), value};
        specs[spec].fields << id;
    }

    int ensureChild(int parent, QByteArrayView name, bool property) {
        const quint32 named = token(name);
        const std::array<quint32, 3> key{quint32(parent), named, property ? 1u : 0u};
        if (const auto found = childAt.find(key); found != childAt.end())
            return found->second;
        const int id = int(paths.size());
        childAt.emplace(key, id);
        Node node;
        node.parent = parent;
        node.name = named;
        node.property = property;
        paths << node;
        paths[parent].children << id;
        return id;
    }

    // "/Scene/Box.points": prims by '/', and a property after the last dot.
    int ensureTarget(QByteArrayView path) {
        const QByteArray text(path);
        const qsizetype slash = text.lastIndexOf('/');
        const qsizetype dot = text.lastIndexOf('.');
        QByteArray prims = text;
        QByteArray prop;
        if (dot > slash) {
            prop = text.mid(dot + 1);
            prims = text.left(dot);
        }
        int at = 0;
        for (const QByteArray &part : prims.split('/')) {
            if (!part.isEmpty())
                at = ensureChild(at, part, false);
        }
        if (!prop.isEmpty())
            at = ensureChild(at, prop, true);
        return at;
    }

    quint64 tokenVector(const QVector<QByteArray> &names) {
        const quint64 offset = at;
        writeU64(quint64(names.size()));
        for (const QByteArray &name : names)
            writeU32(token(name));
        return packRep(typeTokenVector, offset, false, false);
    }
    quint64 tokenList(const QStringList &names, bool prepend) {
        const quint64 offset = at;
        writeU8(prepend ? 0x20 : 0x03);
        writeU64(quint64(names.size()));
        for (const QString &name : names)
            writeU32(tokenOf(name));
        return packRep(typeTokenListOp, offset, false, false);
    }
    quint64 pathList(const QVector<QByteArray> &targets) {
        const quint64 offset = at;
        writeU8(0x03);
        writeU64(quint64(targets.size()));
        for (const QByteArray &target : targets)
            writeU32(quint32(ensureTarget(target)));
        return packRep(typePathListOp, offset, false, false);
    }
    quint64 referenceList(const QVector<QByteArray> &prims) {
        const quint64 offset = at;
        // Authored as prepend, as the text is, with no file of its own.
        writeU8(0x20);
        writeU64(quint64(prims.size()));
        const quint32 empty = stringIndex(QByteArray());
        for (const QByteArray &prim : prims) {
            writeU32(empty);
            writeU32(quint32(ensureTarget(prim)));
            writeF64(0);
            writeF64(1);
            writeU64(0);
        }
        return packRep(typeReferenceListOp, offset, false, false);
    }

    void addMeta(int spec, const UsdMeta &meta) {
        const QByteArray key = meta.key == "doc" ? QByteArray("documentation") : meta.key;
        switch (meta.kind) {
        case UsdMetaKind::String: addField(spec, key, stringInline(meta.text)); break;
        case UsdMetaKind::Token: addField(spec, key, tokenInline(meta.text.toUtf8())); break;
        case UsdMetaKind::Int:
            if (isStageDouble(key))
                addField(spec, key, doubleInline(meta.integer));
            else
                addField(spec, key, inlineRep(typeInt, quint32(meta.integer)));
            break;
        case UsdMetaKind::Tokens: addField(spec, key, tokenList(meta.tokens, meta.prepend)); break;
        case UsdMetaKind::Reference: addField(spec, key, referenceList({meta.path})); break;
        }
    }

    quint64 writeOut(int type, const float *data, int count) {
        qint8 bytes[4] = {};
        bool fit = count <= 4;
        for (int i = 0; fit && i < count; ++i)
            fit = asByte(data[i], &bytes[i]);
        if (fit)
            return inlineRep(type, packBytes(bytes, count));
        const quint64 offset = at;
        if (type == typeHalf || type == typeHalf3)
            for (int i = 0; i < count; ++i)
                writeNum(toHalf(data[i]));
        else if (type == typeDouble || type == typeDouble3)
            for (int i = 0; i < count; ++i)
                writeF64(data[i]);
        else
            writeFloats(data, count);
        return packRep(type, offset, false, false);
    }

    quint64 writeMatrix(const QMatrix4x4 &matrix) {
        float diagonal[4];
        bool fit = true;
        for (int i = 0; i < 4 && fit; ++i) {
            for (int j = 0; j < 4; ++j)
                if (i != j && matrix(j, i) != 0)
                    fit = false;
            qint8 byte = 0;
            fit = fit && asByte(matrix(i, i), &byte);
            diagonal[i] = byte;
        }
        if (fit) {
            qint8 bytes[4];
            for (int i = 0; i < 4; ++i)
                bytes[i] = qint8(diagonal[i]);
            return inlineRep(typeMatrix4d, packBytes(bytes, 4));
        }
        const quint64 offset = at;
        const float *data = matrix.constData();
        for (int i = 0; i < 16; ++i)
            writeF64(data[i]);
        return packRep(typeMatrix4d, offset, false, false);
    }

    void quatOrder(const QVector4D &value, float *out) const {
        // The walk keeps the real part first. A crate keeps it last.
        out[0] = value.y();
        out[1] = value.z();
        out[2] = value.w();
        out[3] = value.x();
    }

    quint64 valueRep(UsdType type, bool array, const UsdSent &value) {
        if (value.kind == UsdSent::Kind::Visibility)
            return tokenInline(value.boolean ? QByteArrayView("inherited") : QByteArrayView("invisible"));
        if (value.kind == UsdSent::Kind::Empty)
            return inlineRep(typeToken, 0);
        const int kind = valueType(type);
        if (!array)
            return scalarRep(kind, type, value);
        const quint64 offset = at;
        switch (value.kind) {
        case UsdSent::Kind::Ints:
            writeU64(quint64(value.ints.size()));
            if (!value.ints.isEmpty())
                writeInts(value.ints.constData(), value.ints.size());
            return packRep(typeInt, offset, true, false);
        case UsdSent::Kind::Floats:
            writeU64(quint64(value.floats.size()));
            if (!value.floats.isEmpty())
                writeFloats(value.floats.constData(), value.floats.size());
            return packRep(kind, offset, true, false);
        case UsdSent::Kind::Bools:
            writeU64(quint64(value.flags.size()));
            if (!value.flags.isEmpty())
                writeRaw(value.flags.constData(), value.flags.size());
            return packRep(typeBool, offset, true, false);
        case UsdSent::Kind::Tokens:
            writeU64(quint64(value.texts.size()));
            for (const QString &text : value.texts)
                writeU32(tokenOf(text));
            return packRep(typeToken, offset, true, false);
        case UsdSent::Kind::Strings:
            writeU64(quint64(value.texts.size()));
            for (const QString &text : value.texts)
                writeU32(stringIndex(text));
            return packRep(typeString, offset, true, false);
        case UsdSent::Kind::Vec2s: return vectorArray(kind, value.vec2s.size(), 2, [&](qsizetype i, float *out) {
            out[0] = value.vec2s[i].x();
            out[1] = value.vec2s[i].y();
        });
        case UsdSent::Kind::Vec3s: return vectorArray(kind, value.vec3s.size(), 3, [&](qsizetype i, float *out) {
            out[0] = value.vec3s[i].x();
            out[1] = value.vec3s[i].y();
            out[2] = value.vec3s[i].z();
        });
        case UsdSent::Kind::Vec4s:
            if (type == UsdType::Quatf)
                return vectorArray(typeQuatF, value.vec4s.size(), 4, [&](qsizetype i, float *out) { quatOrder(value.vec4s[i], out); });
            return vectorArray(kind, value.vec4s.size(), 4, [&](qsizetype i, float *out) {
                out[0] = value.vec4s[i].x();
                out[1] = value.vec4s[i].y();
                out[2] = value.vec4s[i].z();
                out[3] = value.vec4s[i].w();
            });
        case UsdSent::Kind::Matrices: {
            writeU64(quint64(value.matrices.size()));
            for (const QMatrix4x4 &matrix : value.matrices) {
                const float *data = matrix.constData();
                for (int i = 0; i < 16; ++i)
                    writeF64(data[i]);
            }
            return packRep(typeMatrix4d, offset, true, false);
        }
        default: writeU64(0); return packRep(kind, offset, true, false);
        }
    }

    template <typename Fill> quint64 vectorArray(int kind, qsizetype count, int width, const Fill &fill) {
        const quint64 offset = at;
        writeU64(quint64(count));
        float item[4];
        // A chunk, not the whole mesh: the scene already holds that.
        constexpr qsizetype chunk = 2048;
        QVector<float> batch(chunk * width);
        QVector<quint16> halves(kind == typeHalf3 ? chunk * width : 0);
        for (qsizetype i = 0; i < count;) {
            const qsizetype n = qMin(chunk, count - i);
            if (kind == typeHalf3) {
                for (qsizetype j = 0; j < n; ++j) {
                    fill(i + j, item);
                    for (int k = 0; k < width; ++k)
                        halves[j * width + k] = toHalf(item[k]);
                }
#if Q_BYTE_ORDER == Q_LITTLE_ENDIAN
                writeRaw(reinterpret_cast<const char *>(halves.constData()), n * width * 2);
#else
                for (qsizetype j = 0; j < n * width; ++j)
                    writeNum(halves[j]);
#endif
            } else if (kind == typeDouble3) {
                for (qsizetype j = 0; j < n; ++j) {
                    fill(i + j, item);
                    for (int k = 0; k < width; ++k)
                        writeF64(item[k]);
                }
            } else {
                for (qsizetype j = 0; j < n; ++j) {
                    fill(i + j, item);
                    for (int k = 0; k < width; ++k)
                        batch[j * width + k] = item[k];
                }
                writeFloats(batch.constData(), n * width);
            }
            i += n;
        }
        return packRep(kind, offset, true, false);
    }

    quint64 scalarRep(int kind, UsdType type, const UsdSent &value) {
        switch (value.kind) {
        case UsdSent::Kind::Bool: return boolInline(value.boolean);
        case UsdSent::Kind::Int: return inlineRep(typeInt, quint32(value.integer));
        case UsdSent::Kind::Float: return inlineRep(typeFloat, floatBits(value.number));
        case UsdSent::Kind::String: return stringInline(value.text);
        case UsdSent::Kind::Token: return tokenInline(value.text.toUtf8());
        case UsdSent::Kind::Asset: return inlineRep(typeAsset, tokenOf(value.text));
        case UsdSent::Kind::Vec2: {
            const float data[2] = {value.vec2.x(), value.vec2.y()};
            return writeOut(kind, data, 2);
        }
        case UsdSent::Kind::Vec3: {
            const float data[3] = {value.vec3.x(), value.vec3.y(), value.vec3.z()};
            return writeOut(kind, data, 3);
        }
        case UsdSent::Kind::Vec4: {
            float data[4];
            if (type == UsdType::Quatf)
                quatOrder(value.vec4, data);
            else {
                data[0] = value.vec4.x();
                data[1] = value.vec4.y();
                data[2] = value.vec4.z();
                data[3] = value.vec4.w();
            }
            return writeOut(type == UsdType::Quatf ? typeQuatF : kind, data, 4);
        }
        case UsdSent::Kind::Matrix: return writeMatrix(value.matrix);
        default: return inlineRep(typeToken, 0);
        }
    }

    // The two sized parts a reader skips, then the times and the values. The
    // times live in the first part and the rep after it points back at them;
    // the values follow a part that is only its own size.
    quint64 timeSamples(const QVector<QPair<int, quint64>> &samples) {
        const quint64 start = at;
        const qint64 span = 16 + qint64(samples.size()) * 8;
        writeI64(span);
        const quint64 data = at;
        writeU64(quint64(samples.size()));
        for (const auto &sample : samples)
            writeF64(sample.first);
        writeU64(packRep(typeDoubleVector, data, false, false));
        writeI64(8);
        writeU64(quint64(samples.size()));
        for (const auto &sample : samples)
            writeU64(sample.second);
        return packRep(typeTimeSamples, start, false, false);
    }

    void orderChildren() {
        for (Node &node : paths) {
            QHash<quint32, int> primAt, propAt;
            for (const int child : node.children) {
                if (paths[child].property)
                    propAt.insert(paths[child].name, child);
                else
                    primAt.insert(paths[child].name, child);
            }
            QVector<int> ordered;
            auto take = [&](QHash<quint32, int> *from, quint32 name) {
                if (const auto found = from->constFind(name); found != from->cend() && !ordered.contains(found.value()))
                    ordered << found.value();
            };
            for (const QByteArray &name : node.childPrims)
                take(&primAt, token(name));
            for (const int child : node.children)
                if (!paths[child].property && !ordered.contains(child))
                    ordered << child;
            for (const QByteArray &name : node.props)
                take(&propAt, token(name));
            for (const int child : node.children)
                if (paths[child].property && !ordered.contains(child))
                    ordered << child;
            node.children = ordered;
        }
    }

    bool writePacked(const QVector<qint32> &values) {
        if (values.isEmpty())
            return writeU64(0);
        const QByteArray packed = lz4Store(compressInts(values));
        return writeU64(quint64(packed.size())) && writeRaw(packed.constData(), packed.size());
    }

    bool writeSections() {
        orderChildren();
        if (paths[0].spec >= 0 && !paths[0].childPrims.isEmpty())
            addField(paths[0].spec, "primChildren", tokenVector(paths[0].childPrims));

        struct Section {
            QByteArray name;
            quint64 start = 0;
            quint64 size = 0;
        };
        QVector<Section> sections;
        const auto begin = [&](const char *name) {
            sections << Section{QByteArray(name), at, 0};
        };
        const auto end = [&] { sections.last().size = at - sections.last().start; };

        begin("TOKENS");
        QByteArray text;
        for (const QByteArray &one : tokens) {
            text += one;
            text += '\0';
        }
        const QByteArray packedTokens = lz4Store(text);
        writeU64(quint64(tokens.size()));
        writeU64(quint64(text.size()));
        writeU64(quint64(packedTokens.size()));
        writeRaw(packedTokens.constData(), packedTokens.size());
        end();

        begin("STRINGS");
        writeU64(quint64(strings.size()));
        for (quint32 index : strings)
            writeU32(index);
        end();

        begin("FIELDS");
        writeU64(quint64(fields.size()));
        QVector<qint32> names;
        names.reserve(fields.size());
        QByteArray reps(fields.size() * 8, '\0');
        for (qsizetype i = 0; i < fields.size(); ++i) {
            names << qint32(fields[i].name);
            qToLittleEndian(fields[i].value, reps.data() + i * 8);
        }
        writePacked(names);
        const QByteArray packedReps = lz4Store(reps);
        writeU64(quint64(packedReps.size()));
        writeRaw(packedReps.constData(), packedReps.size());
        end();

        begin("FIELDSETS");
        QVector<qint32> sets, setOf;
        setOf.reserve(specs.size());
        for (const Spec &spec : specs) {
            setOf << qint32(sets.size());
            for (int field : spec.fields)
                sets << field;
            sets << -1;
        }
        writeU64(quint64(sets.size()));
        writePacked(sets);
        end();

        begin("PATHS");
        struct Item {
            int path = 0;
            qint32 jump = -2;
        };
        QVector<Item> tree;
        struct Frame {
            int path;
            int next;
            int item;
            bool sibling;
        };
        QVector<Frame> walk{{0, 0, -1, false}};
        while (!walk.isEmpty()) {
            Frame &frame = walk.last();
            if (frame.item < 0) {
                frame.item = int(tree.size());
                tree << Item{frame.path, -2};
            }
            const QVector<int> &kids = paths[frame.path].children;
            if (frame.next < kids.size()) {
                const int child = kids[frame.next];
                const bool more = frame.next + 1 < kids.size();
                ++frame.next;
                walk << Frame{child, 0, -1, more};
                continue;
            }
            const bool hasChild = !kids.isEmpty();
            qint32 jump = -2;
            if (hasChild && frame.sibling)
                jump = qint32(tree.size() - frame.item);
            else if (hasChild)
                jump = -1;
            else if (frame.sibling)
                jump = 0;
            tree[frame.item].jump = jump;
            walk.removeLast();
        }
        writeU64(quint64(paths.size()));
        writeU64(quint64(tree.size()));
        QVector<qint32> places, encoded, jumps;
        places.reserve(tree.size());
        encoded.reserve(tree.size());
        jumps.reserve(tree.size());
        for (const Item &item : tree) {
            places << item.path;
            const Node &node = paths[item.path];
            encoded << (node.parent < 0 ? 0 : node.property ? -qint32(node.name) : qint32(node.name));
            jumps << item.jump;
        }
        writePacked(places);
        writePacked(encoded);
        writePacked(jumps);
        end();

        begin("SPECS");
        writeU64(quint64(specs.size()));
        QVector<qint32> specPaths, specKinds;
        specPaths.reserve(specs.size());
        specKinds.reserve(specs.size());
        for (const Spec &spec : specs) {
            specPaths << spec.path;
            specKinds << spec.kind;
        }
        writePacked(specPaths);
        writePacked(setOf);
        writePacked(specKinds);
        end();

        const quint64 toc = at;
        writeU64(quint64(sections.size()));
        for (const Section &section : sections) {
            QByteArray name(16, '\0');
            name.replace(0, qMin(section.name.size(), qsizetype(15)), section.name);
            writeRaw(name.constData(), 16);
            writeU64(section.start);
            writeU64(section.size);
        }
        if (failed || !file->seek(16)) {
            failed = true;
            return false;
        }
        char where[8];
        qToLittleEndian(toc, where);
        if (file->write(where, 8) != 8) {
            failed = true;
            return false;
        }
        return true;
    }
};

UsdcFile::UsdcFile(QIODevice *file) : d(std::make_unique<Data>(file)) {}
UsdcFile::~UsdcFile() = default;

bool UsdcFile::stage(const QVector<UsdMeta> &meta) {
    char version[8] = {0, 8, 0, 0, 0, 0, 0, 0};
    char reserved[64] = {};
    d->writeRaw("PXR-USDC", 8);
    d->writeRaw(version, 8);
    d->writeU64(0);
    d->writeRaw(reserved, 64);
    d->paths << Data::Node{};
    const int spec = d->addSpec(0, specPseudoRoot);
    for (const UsdMeta &one : meta)
        d->addMeta(spec, one);
    d->started = true;
    return true;
}

bool UsdcFile::open(UsdOpening spec, QByteArrayView type, QByteArrayView name, const QVector<UsdMeta> &meta) {
    if (d->failed || d->paths.isEmpty())
        return true;
    const int parent = d->stack.isEmpty() ? 0 : d->stack.last();
    const int path = d->ensureChild(parent, name, false);
    d->paths[parent].childPrims << QByteArray(name);
    d->stack << path;
    if (d->paths[path].spec >= 0)
        return true;
    const int made = d->addSpec(path, specPrim);
    const int which = spec == UsdOpening::Class ? specifierClass : spec == UsdOpening::Over ? specifierOver : specifierDef;
    d->addField(made, "specifier", inlineRep(typeSpecifier, quint32(which)));
    if (!type.isEmpty())
        d->addField(made, "typeName", d->tokenInline(type));
    QStringList schemas;
    QVector<QByteArray> references;
    for (const UsdMeta &one : meta) {
        if (one.kind == UsdMetaKind::Tokens && one.key == "apiSchemas")
            schemas << one.tokens;
        else if (one.kind == UsdMetaKind::Reference)
            references << one.path;
        else
            d->addMeta(made, one);
    }
    if (!schemas.isEmpty())
        d->addField(made, "apiSchemas", d->tokenList(schemas, true));
    if (!references.isEmpty())
        d->addField(made, "references", d->referenceList(references));
    return true;
}

bool UsdcFile::attribute(bool custom, bool uniform, UsdType type, bool array, QByteArrayView name, const UsdSent &value, int firstTime,
                         qsizetype count, const UsdSampleAt &sampleAt, const QVector<UsdMeta> &meta) {
    if (d->failed || d->stack.isEmpty())
        return true;
    const int parent = d->stack.last();
    const int path = d->ensureChild(parent, name, true);
    d->paths[parent].props << QByteArray(name);
    if (d->paths[path].spec >= 0)
        return true;
    const int spec = d->addSpec(path, specAttribute);
    d->addField(spec, "custom", d->boolInline(custom));
    QByteArray spelled(spelledType(type));
    if (array)
        spelled += "[]";
    d->addField(spec, "typeName", d->tokenInline(QByteArrayView(spelled)));
    d->addField(spec, "variability", inlineRep(typeVariability, uniform ? 1u : 0u));
    if (value.kind != UsdSent::Kind::Empty)
        d->addField(spec, "default", d->valueRep(type, array, value));
    for (const UsdMeta &one : meta) {
        if (one.key == "interpolation" && one.kind == UsdMetaKind::Token)
            d->addField(spec, "interpolation", d->tokenInline(one.text.toUtf8()));
        else if (one.key == "elementSize")
            d->addField(spec, "elementSize", inlineRep(typeInt, quint32(one.integer)));
        else if (one.key == "displayName")
            d->addField(spec, "displayName", d->stringInline(one.text));
    }
    if (count <= 0 || !sampleAt || value.kind == UsdSent::Kind::Empty)
        return true;
    // The same stretches the text leaves out, so a reader sees the same keys. A
    // sample may be a whole mesh worked out anew, so each is asked for once.
    qsizetype first = 0;
    UsdSent now;
    for (; first < count; ++first)
        if (now = sampleAt(first); !(now == value))
            break;
    if (first == count)
        return true;
    QVector<QPair<int, quint64>> kept;
    // Those before it are the plain value: the first of them, and the last.
    if (first > 0) {
        const quint64 plain = d->valueRep(type, array, value);
        kept << qMakePair(firstTime, plain);
        if (first > 1)
            kept << qMakePair(firstTime + int(first) - 1, plain);
    }
    bool likeLast = false;
    for (qsizetype i = first; i < count; ++i) {
        UsdSent after;
        const bool more = i + 1 < count;
        if (more)
            after = sampleAt(i + 1);
        const bool likeNext = more && after == now;
        if (!(likeLast && likeNext))
            kept << qMakePair(firstTime + int(i), d->valueRep(type, array, now));
        likeLast = likeNext;
        now = std::move(after);
    }
    if (!kept.isEmpty())
        d->addField(spec, "timeSamples", d->timeSamples(kept));
    return true;
}

bool UsdcFile::relationship(QByteArrayView name, const QVector<QByteArray> &targets, bool) {
    if (d->failed || d->stack.isEmpty())
        return true;
    const int parent = d->stack.last();
    const int path = d->ensureChild(parent, name, true);
    d->paths[parent].props << QByteArray(name);
    if (d->paths[path].spec >= 0)
        return true;
    const int spec = d->addSpec(path, specRelationship);
    // A relationship is uniform, whether or not the text spells that.
    d->addField(spec, "variability", inlineRep(typeVariability, 1));
    d->addField(spec, "targetPaths", d->pathList(targets));
    return true;
}

bool UsdcFile::connection(UsdType type, QByteArrayView name, QByteArrayView target) {
    if (d->failed || d->stack.isEmpty())
        return true;
    const int parent = d->stack.last();
    const int path = d->ensureChild(parent, name, true);
    d->paths[parent].props << QByteArray(name);
    if (d->paths[path].spec >= 0)
        return true;
    const int spec = d->addSpec(path, specAttribute);
    d->addField(spec, "custom", d->boolInline(false));
    d->addField(spec, "typeName", d->tokenInline(spelledType(type)));
    d->addField(spec, "variability", inlineRep(typeVariability, 0));
    d->addField(spec, "connectionPaths", d->pathList({QByteArray(target)}));
    return true;
}

bool UsdcFile::close() {
    if (d->stack.isEmpty())
        return true;
    const int path = d->stack.takeLast();
    const int spec = d->paths[path].spec;
    if (spec < 0)
        return true;
    if (!d->paths[path].props.isEmpty())
        d->addField(spec, "properties", d->tokenVector(d->paths[path].props));
    if (!d->paths[path].childPrims.isEmpty())
        d->addField(spec, "primChildren", d->tokenVector(d->paths[path].childPrims));
    return true;
}

bool UsdcFile::finish() {
    if (!d->started || d->failed)
        return false;
    return d->writeSections() && !d->failed;
}
