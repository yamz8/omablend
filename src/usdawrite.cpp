#include "usdawrite.h"

#include <algorithm>

#include "scenefiletext.h"

namespace {

QByteArray quoted(const QString &text) {
    QByteArray out = "\"";
    for (const char c : text.toUtf8()) {
        if (c == '"' || c == '\\')
            out += '\\', out += c;
        else if (c == '\n')
            out += "\\n";
        else if (uchar(c) < 32 || c == 127)
            out += "\\x" + QByteArray::number(uchar(c), 16).rightJustified(2, '0');
        else
            out += c;
    }
    return out + '"';
}

QByteArrayView typeName(UsdType type) {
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

QByteArrayView specName(UsdSpec spec) {
    switch (spec) {
    case UsdSpec::Def: return "def";
    case UsdSpec::Class: return "class";
    case UsdSpec::Over: return "over";
    }
    return {};
}

bool sameMatrix(const QMatrix4x4 &a, const QMatrix4x4 &b) {
    for (int column = 0; column < 4; ++column)
        for (int row = 0; row < 4; ++row)
            if (a(row, column) != b(row, column))
                return false;
    return true;
}

} // namespace

bool UsdValue::operator==(const UsdValue &other) const {
    if (kind != other.kind)
        return false;
    switch (kind) {
    case Kind::Empty: return true;
    case Kind::Bool:
    case Kind::Visibility: return boolean == other.boolean;
    case Kind::Int: return integer == other.integer;
    case Kind::Float: return number == other.number;
    case Kind::String:
    case Kind::Token:
    case Kind::Asset: return text == other.text;
    case Kind::Vec2: return vec2 == other.vec2;
    case Kind::Vec3: return vec3 == other.vec3;
    case Kind::Vec4: return vec4 == other.vec4;
    case Kind::Ints: return ints == other.ints;
    case Kind::Floats: return floats == other.floats;
    case Kind::Bools: return flags == other.flags;
    case Kind::Tokens:
    case Kind::Strings: return texts == other.texts;
    case Kind::Vec2s: return vec2s == other.vec2s;
    case Kind::Vec3s: return vec3s == other.vec3s;
    case Kind::Vec4s: return vec4s == other.vec4s;
    case Kind::Matrix: return sameMatrix(matrix, other.matrix);
    case Kind::Matrices:
        if (matrices.size() != other.matrices.size())
            return false;
        for (qsizetype i = 0; i < matrices.size(); ++i)
            if (!sameMatrix(matrices[i], other.matrices[i]))
                return false;
        return true;
    }
    return false;
}

UsdaText::UsdaText(const SceneSink &bytes) : m_out(bytes) {}

void UsdaText::indent() {
    // Objects may be nested deeper than a line is worth starting in.
    m_out.spaces(4 * std::min(m_depth, 16));
}

void UsdaText::addMeta(const UsdMeta &meta) {
    if (meta.prepend)
        m_out.add("prepend ");
    m_out.add(meta.key);
    m_out.add(" = ");
    switch (meta.kind) {
    case UsdMetaKind::String:
    case UsdMetaKind::Token: m_out.add(quoted(meta.text)); break;
    case UsdMetaKind::Int: m_out.number(meta.integer); break;
    case UsdMetaKind::Tokens:
        m_out.add('[');
        for (qsizetype i = 0; i < meta.tokens.size(); ++i) {
            if (i)
                m_out.add(", ");
            m_out.add(quoted(meta.tokens[i]));
        }
        m_out.add(']');
        break;
    case UsdMetaKind::Reference:
        m_out.add('<');
        m_out.add(meta.path);
        m_out.add('>');
        break;
    }
}

void UsdaText::addType(bool custom, bool uniform, UsdType type, bool array, QByteArrayView name) {
    if (custom)
        m_out.add("custom ");
    else if (uniform)
        m_out.add("uniform ");
    m_out.add(typeName(type));
    if (array)
        m_out.add("[]");
    m_out.add(' ');
    m_out.add(name);
}

void UsdaText::addMatrix(const QMatrix4x4 &matrix) {
    m_out.add("( ");
    for (int column = 0; column < 4; ++column) {
        m_out.add(column ? ", (" : "(");
        for (int row = 0; row < 4; ++row) {
            m_out.number(matrix(row, column));
            m_out.add(row < 3 ? ", " : ")");
        }
    }
    m_out.add(" )");
}

void UsdaText::addValue(const UsdValue &value) {
    const auto list = [&](qsizetype count, const auto &each) {
        m_out.add('[');
        for (qsizetype i = 0; i < count; ++i) {
            if (i)
                m_out.add(", ");
            each(i);
        }
        m_out.add(']');
    };
    const auto vec2 = [&](const QVector2D &v) {
        m_out.add('(');
        m_out.number(v.x());
        m_out.add(", ");
        m_out.number(v.y());
        m_out.add(')');
    };
    const auto vec3 = [&](const QVector3D &v) {
        m_out.add('(');
        m_out.number(v.x());
        m_out.add(", ");
        m_out.number(v.y());
        m_out.add(", ");
        m_out.number(v.z());
        m_out.add(')');
    };
    const auto vec4 = [&](const QVector4D &v) {
        m_out.add('(');
        for (int i = 0; i < 4; ++i) {
            if (i)
                m_out.add(", ");
            m_out.number(v[i]);
        }
        m_out.add(')');
    };
    switch (value.kind) {
    case UsdValue::Kind::Empty: break;
    case UsdValue::Kind::Bool: m_out.add(value.boolean ? '1' : '0'); break;
    case UsdValue::Kind::Int: m_out.number(value.integer); break;
    case UsdValue::Kind::Float: m_out.number(value.number); break;
    case UsdValue::Kind::String:
    case UsdValue::Kind::Token: m_out.add(quoted(value.text)); break;
    case UsdValue::Kind::Asset:
        m_out.add('@');
        m_out.add(value.text.toUtf8());
        m_out.add('@');
        break;
    case UsdValue::Kind::Visibility: m_out.add(value.boolean ? QByteArrayView("\"inherited\"") : QByteArrayView("\"invisible\"")); break;
    case UsdValue::Kind::Vec2: vec2(value.vec2); break;
    case UsdValue::Kind::Vec3: vec3(value.vec3); break;
    case UsdValue::Kind::Vec4: vec4(value.vec4); break;
    case UsdValue::Kind::Ints: list(value.ints.size(), [&](qsizetype i) { m_out.number(value.ints[i]); }); break;
    case UsdValue::Kind::Floats: list(value.floats.size(), [&](qsizetype i) { m_out.number(value.floats[i]); }); break;
    case UsdValue::Kind::Bools: list(value.flags.size(), [&](qsizetype i) { m_out.add(value.flags[i] ? '1' : '0'); }); break;
    case UsdValue::Kind::Tokens:
    case UsdValue::Kind::Strings: list(value.texts.size(), [&](qsizetype i) { m_out.add(quoted(value.texts[i])); }); break;
    case UsdValue::Kind::Vec2s: list(value.vec2s.size(), [&](qsizetype i) { vec2(value.vec2s[i]); }); break;
    case UsdValue::Kind::Vec3s: list(value.vec3s.size(), [&](qsizetype i) { vec3(value.vec3s[i]); }); break;
    case UsdValue::Kind::Vec4s: list(value.vec4s.size(), [&](qsizetype i) { vec4(value.vec4s[i]); }); break;
    case UsdValue::Kind::Matrix: addMatrix(value.matrix); break;
    case UsdValue::Kind::Matrices: list(value.matrices.size(), [&](qsizetype i) { addMatrix(value.matrices[i]); }); break;
    }
}

bool UsdaText::stage(const QVector<UsdMeta> &meta) {
    m_out.add("#usda 1.0\n(\n");
    m_depth = 1;
    for (const UsdMeta &one : meta) {
        indent();
        addMeta(one);
        m_out.add('\n');
    }
    m_depth = 0;
    m_out.add(")\n");
    return true;
}

bool UsdaText::open(UsdSpec spec, QByteArrayView type, QByteArrayView name, const QVector<UsdMeta> &meta) {
    // A blank line before the prims that have always had one, and not before a
    // mesh that is only a class's definition.
    const QByteArray parent = m_open.isEmpty() ? QByteArray() : m_open.last();
    const bool light = type.endsWith("Light");
    const bool blank = spec == UsdSpec::Class || type == "Skeleton" || type == "SkelAnimation" || type == "SkelRoot" || type == "Xform" || type == "Camera" || light
        || (type == "Mesh" && parent != "Scope") || (type == "Shader" && name == "Surface");
    if (blank)
        m_out.add('\n');
    indent();
    m_out.add(specName(spec));
    if (!type.isEmpty()) {
        m_out.add(' ');
        m_out.add(type);
    }
    m_out.add(" \"");
    m_out.add(name);
    m_out.add('"');
    if (!meta.isEmpty()) {
        m_out.add(" (\n");
        ++m_depth;
        for (const UsdMeta &one : meta) {
            indent();
            addMeta(one);
            m_out.add('\n');
        }
        --m_depth;
        indent();
        m_out.add(')');
    }
    m_out.add('\n');
    indent();
    m_out.add("{\n");
    m_open << QByteArray(type);
    ++m_depth;
    return true;
}

bool UsdaText::attribute(bool custom, bool uniform, UsdType type, bool array, QByteArrayView name, const UsdValue &value, int firstTime, qsizetype count,
                         const UsdSampleAt &sampleAt, const QVector<UsdMeta> &meta) {
    indent();
    addType(custom, uniform, type, array, name);
    if (value.kind != UsdValue::Kind::Empty) {
        m_out.add(" = ");
        addValue(value);
    }
    if (!meta.isEmpty()) {
        m_out.add(" (\n");
        ++m_depth;
        for (const UsdMeta &one : meta) {
            indent();
            addMeta(one);
            m_out.add('\n');
        }
        --m_depth;
        indent();
        m_out.add(')');
    }
    m_out.add('\n');
    if (count == 0 || !sampleAt || value.kind == UsdValue::Kind::Empty)
        return true;
    // A stretch where nothing changes is said by its two ends, and one that
    // never leaves the rest value is not said at all.
    qsizetype same = 0;
    while (same < count && sampleAt(same) == value)
        ++same;
    if (same == count)
        return true;
    indent();
    addType(custom, uniform, type, array, name);
    m_out.add(".timeSamples = {");
    bool first = true;
    for (qsizetype i = 0; i < count; ++i) {
        const UsdValue here = sampleAt(i);
        if (i > 0 && i + 1 < count && here == sampleAt(i - 1) && here == sampleAt(i + 1))
            continue;
        m_out.add(first ? " " : ", ");
        first = false;
        m_out.number(firstTime + int(i));
        m_out.add(": ");
        addValue(here);
    }
    m_out.add(" }\n");
    return true;
}

bool UsdaText::relationship(QByteArrayView name, const QVector<QByteArray> &targets, bool list) {
    indent();
    m_out.add("rel ");
    m_out.add(name);
    m_out.add(" = ");
    if (list) {
        m_out.add('[');
        for (qsizetype i = 0; i < targets.size(); ++i) {
            if (i)
                m_out.add(", ");
            m_out.add('<');
            m_out.add(targets[i]);
            m_out.add('>');
        }
        m_out.add(']');
    } else {
        m_out.add('<');
        m_out.add(targets.value(0));
        m_out.add('>');
    }
    m_out.add('\n');
    return true;
}

bool UsdaText::connection(UsdType type, QByteArrayView name, QByteArrayView target) {
    indent();
    m_out.add(typeName(type));
    m_out.add(' ');
    m_out.add(name);
    m_out.add(".connect = <");
    m_out.add(target);
    m_out.add(">\n");
    return true;
}

bool UsdaText::close() {
    if (m_depth > 0)
        --m_depth;
    if (!m_open.isEmpty())
        m_open.removeLast();
    indent();
    m_out.add("}\n");
    return true;
}

bool UsdaText::finish() { return m_out.finish(); }
