#include "usdlayer.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>

QByteArray UsdLayer::pathOf(int spec) const {
    QVector<QByteArray> names;
    for (int at = spec; at > 0; at = specs[size_t(at)].parent)
        if (!specs[size_t(at)].isVariant)
            names << specs[size_t(at)].name;
    QByteArray path;
    for (auto name = names.crbegin(); name != names.crend(); ++name)
        path += '/' + *name;
    return path.isEmpty() ? QByteArray("/") : path;
}

int UsdLayer::addSpec(int parent, const QByteArray &name, bool isVariant) {
    if (!isVariant)
        if (const int known = specs[size_t(parent)].childNamed.value(name, -1); known >= 0)
            return known;
    if (!meter->takePrims(1)) {
        refuseLimit();
        return -1;
    }
    const int at = int(specs.size());
    UsdSpec spec;
    spec.name = name;
    spec.parent = parent;
    spec.isVariant = isVariant;
    specs.push_back(spec);
    if (!isVariant) {
        specs[size_t(parent)].children << at;
        specs[size_t(parent)].childNamed.insert(name, at);
    }
    return at;
}

int usdWidth(const QByteArray &type) {
    QByteArray plain = type.endsWith("[]") ? type.chopped(2) : type;
    static const QHash<QByteArray, int> odd{{"matrix2d", 4}, {"matrix3d", 9}, {"matrix4d", 16}, {"frame4d", 16}, {"quatd", 4}, {"quatf", 4},
                                            {"quath", 4}, {"int64", 1}, {"uint64", 1}, {"string", 0}, {"token", 0}, {"asset", 0},
                                            {"pathExpression", 0}, {"opaque", 0}, {"group", 0}, {"dictionary", 0}};
    if (const auto found = odd.constFind(plain); found != odd.constEnd())
        return *found;
    if (!plain.isEmpty() && (plain.endsWith('f') || plain.endsWith('h') || plain.endsWith('d')))
        plain.chop(1);
    const char last = plain.isEmpty() ? ' ' : plain.back();
    return last >= '2' && last <= '4' ? last - '0' : 1;
}

bool isUsdAsset(const QByteArray &type) { return type == "asset" || type == "asset[]"; }

std::unique_ptr<UsdLayer> readUsdLayer(const QByteArray &bytes, UsdMeter *meter, QString *why) {
    if (bytes.startsWith("PXR-USDC"))
        return readUsdCrate(bytes, meter, why);
    if (bytes.startsWith("#usda") || bytes.startsWith("\xEF\xBB\xBF#usda"))
        return readUsdText(bytes, meter, why);
    *why = QStringLiteral("it isn't a USD file.");
    return nullptr;
}

namespace {
bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
bool isWordPart(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == ':' || uchar(c) >= 128;
}

// A .usda. The tree is read by going from one statement to the next with a
// list of the prims that are open, and a value is only gone past, counting its
// brackets, until it is asked for.
class TextLayer : public UsdLayer {
public:
    TextLayer(const QByteArray &bytes, UsdMeter *meter) : UsdLayer(meter), m_bytes(bytes), m_size(bytes.size()) {}
    bool load();
    bool read(const UsdRaw &raw, const QByteArray &type, UsdValue *out) override;
    bool readSamples(const UsdRaw &raw, QVector<double> *times, QVector<UsdRaw> *values) override;

private:
    char peek(qsizetype ahead = 0) const { return m_at + ahead < m_end ? m_bytes[m_at + ahead] : '\0'; }
    bool broken() {
        // The line is worth counting only once something is wrong.
        const qsizetype line = std::count(m_bytes.cbegin(), m_bytes.cbegin() + std::min(m_at, m_size), '\n') + 1;
        return refuse(QString("its text can't be read at line %1.").arg(line));
    }
    // Past spaces, comments, and what may stand between statements.
    void skip(bool separators = false);
    bool take(char c) {
        skip();
        if (peek() != c || m_at >= m_end)
            return false;
        ++m_at;
        return true;
    }
    QByteArray word();
    bool string(QByteArray *out);
    bool asset(QByteArray *out);
    bool path(QByteArray *out);
    bool number(double *out);
    // Past one value: a word, a string, or anything in brackets.
    bool pass(UsdRaw *raw);
    bool metadata(int spec, UsdProperty *property);
    bool field(int spec, UsdProperty *property, const QByteArray &edit, const QByteArray &key);
    bool arcs(const QByteArray &edit, UsdListEdit<UsdArc> *out);
    bool paths(const QByteArray &edit, UsdListEdit<QByteArray> *out);
    bool layers();
    bool choices(QHash<QByteArray, QByteArray> *out);
    bool offsets(double *offset, double *scale);
    bool property(int spec, const QByteArray &edit, QByteArray first);
    bool statement();

    template <typename Item>
    static void put(const QByteArray &edit, const QVector<Item> &items, UsdListEdit<Item> *out) {
        if (edit.isEmpty()) {
            out->explicitly = true;
            out->items = items;
        } else if (edit == "delete") {
            out->removed += items;
        } else if (edit == "prepend") {
            out->items = items + out->items;
        } else if (edit != "reorder") {
            out->items += items;
        }
    }

    struct Open {
        int spec;
        bool isSet; // The braces of a variantSet, whose statements are variants.
        QByteArray set;
    };
    const QByteArray m_bytes; // So that looking at a letter never asks whether to copy them all.
    qsizetype m_size, m_at = 0, m_end = 0;
    std::vector<Open> m_open;
};

void TextLayer::skip(bool separators) {
    while (m_at < m_end) {
        const char c = m_bytes[m_at];
        if (c == '#') {
            const qsizetype end = m_bytes.indexOf('\n', m_at);
            m_at = end < 0 || end > m_end ? m_end : end;
        } else if (c == '/' && peek(1) == '/') {
            const qsizetype end = m_bytes.indexOf('\n', m_at);
            m_at = end < 0 || end > m_end ? m_end : end;
        } else if (c == '/' && peek(1) == '*') {
            const qsizetype end = m_bytes.indexOf("*/", m_at + 2);
            m_at = end < 0 || end + 2 > m_end ? m_end : end + 2;
        } else if (isSpace(c) || (separators && c == ';')) {
            ++m_at;
        } else {
            return;
        }
    }
}

QByteArray TextLayer::word() {
    skip();
    const qsizetype from = m_at;
    while (m_at < m_end && isWordPart(m_bytes[m_at]))
        ++m_at;
    return m_bytes.mid(from, m_at - from);
}

bool TextLayer::string(QByteArray *out) {
    skip();
    const char quote = peek();
    if (quote != '"' && quote != '\'')
        return broken();
    const bool triple = peek(1) == quote && peek(2) == quote;
    m_at += triple ? 3 : 1;
    if (out)
        out->clear();
    while (m_at < m_end) {
        const char c = m_bytes[m_at];
        if (c == quote && (!triple || (peek(1) == quote && peek(2) == quote))) {
            m_at += triple ? 3 : 1;
            return true;
        }
        if (c == '\n' && !triple)
            return broken();
        if (c != '\\' || m_at + 1 >= m_end) {
            // As many as there are up to one that means something.
            const qsizetype from = m_at++;
            while (m_at < m_end && m_bytes[m_at] != quote && m_bytes[m_at] != '\\' && m_bytes[m_at] != '\n')
                ++m_at;
            if (out)
                out->append(m_bytes.constData() + from, m_at - from);
            continue;
        }
        const char escaped = m_bytes[m_at + 1];
        m_at += 2;
        if (!out)
            continue;
        if (escaped == 'n') {
            *out += '\n';
        } else if (escaped == 't') {
            *out += '\t';
        } else if (escaped == 'r') {
            *out += '\r';
        } else if (escaped == 'x') {
            int code = 0, digits = 0;
            for (; digits < 2 && m_at < m_end && std::isxdigit(uchar(m_bytes[m_at])); ++digits, ++m_at)
                code = code * 16 + QByteArray(1, m_bytes[m_at]).toInt(nullptr, 16);
            *out += char(code);
        } else {
            *out += escaped;
        }
    }
    return broken();
}

bool TextLayer::asset(QByteArray *out) {
    skip();
    if (peek() != '@')
        return broken();
    const bool triple = peek(1) == '@' && peek(2) == '@';
    const QByteArray mark = triple ? "@@@" : "@";
    m_at += mark.size();
    qsizetype end = m_bytes.indexOf(mark, m_at);
    while (triple && end > m_at && end < m_end && m_bytes[end - 1] == '\\')
        end = m_bytes.indexOf(mark, end + 1);
    if (end < 0 || end + mark.size() > m_end)
        return broken();
    if (out) {
        *out = m_bytes.mid(m_at, end - m_at);
        if (triple)
            out->replace("\\@@@", "@@@");
    }
    m_at = end + mark.size();
    return true;
}

bool TextLayer::path(QByteArray *out) {
    skip();
    if (peek() != '<')
        return broken();
    const qsizetype end = m_bytes.indexOf('>', m_at);
    if (end < 0 || end >= m_end)
        return broken();
    if (out)
        *out = m_bytes.mid(m_at + 1, end - m_at - 1).trimmed();
    m_at = end + 1;
    return true;
}

bool TextLayer::number(double *out) {
    skip();
    const char *from = m_bytes.constData() + m_at, *end = m_bytes.constData() + m_end;
    const char *start = from < end && *from == '+' ? from + 1 : from;
    const auto result = std::from_chars(start, end, *out);
    if (result.ec == std::errc::result_out_of_range) // Too small or too large to hold.
        *out = 0;
    else if (result.ec != std::errc())
        return broken();
    m_at += result.ptr - from;
    return true;
}

bool TextLayer::pass(UsdRaw *raw) {
    skip();
    const qsizetype from = m_at;
    // A bracket is closed by its own kind; which are open need not be kept,
    // only how many, as what is in them is read with care when it is wanted.
    qint64 depth = 0;
    do {
        skip();
        if (m_at >= m_end)
            return broken();
        const char c = m_bytes[m_at];
        if (c == '"' || c == '\'') {
            if (!string(nullptr))
                return false;
        } else if (c == '@') {
            if (!asset(nullptr))
                return false;
        } else if (c == '<') {
            if (!path(nullptr))
                return false;
        } else if (c == '(' || c == '[' || c == '{') {
            ++depth, ++m_at;
        } else if (c == ')' || c == ']' || c == '}') {
            if (--depth < 0)
                return broken();
            ++m_at;
        } else if (depth == 0 && !isWordPart(c) && c != '-' && c != '+' && c != '.') {
            return broken();
        } else if (depth > 0 && !isWordPart(c) && c != '-' && c != '+' && c != '.') {
            ++m_at;
        } else {
            while (m_at < m_end && (isWordPart(m_bytes[m_at]) || m_bytes[m_at] == '-' || m_bytes[m_at] == '+' || m_bytes[m_at] == '.'))
                ++m_at;
        }
    } while (depth > 0);
    if (raw)
        *raw = {true, quint64(from), quint64(m_at)};
    return true;
}

// "(offset = 1; scale = 2)", as far as it is known.
bool TextLayer::offsets(double *offset, double *scale) {
    skip();
    if (peek() != '(')
        return true;
    ++m_at;
    for (;;) {
        skip(true);
        if (peek() == ',')
            ++m_at;
        else if (take(')'))
            return true;
        else {
            const QByteArray key = word();
            if (key.isEmpty() || !take('='))
                return broken();
            if (key == "offset" || key == "scale") {
                if (!number(key == "offset" ? offset : scale))
                    return false;
            } else if (!pass(nullptr)) {
                return false;
            }
        }
    }
}

bool TextLayer::arcs(const QByteArray &edit, UsdListEdit<UsdArc> *out) {
    QVector<UsdArc> items;
    const auto one = [&] {
        UsdArc arc;
        skip();
        if (peek() == '@') {
            if (!asset(&arc.file))
                return false;
            skip();
            if (peek() == '<' && !path(&arc.prim))
                return false;
        } else if (!path(&arc.prim)) {
            return false;
        }
        if (!offsets(&arc.offset, &arc.scale))
            return false;
        items << arc;
        return meter->takeWork(UsdMeter::arc) || refuseLimit();
    };
    skip();
    if (peek() == '[') {
        ++m_at;
        while (!take(']')) {
            if (!one())
                return false;
            take(',');
        }
    } else if (peek() == 'N') {
        if (word() != "None")
            return broken();
    } else if (!one()) {
        return false;
    }
    // Said again and again, each time joined to all there was.
    if (!meter->takeWork(out->items.size() / 8))
        return refuseLimit();
    put(edit, items, out);
    return true;
}

bool TextLayer::paths(const QByteArray &edit, UsdListEdit<QByteArray> *out) {
    QVector<QByteArray> items;
    skip();
    if (peek() == '[') {
        ++m_at;
        while (!take(']')) {
            QByteArray one;
            if (!path(&one))
                return false;
            items << one;
            if (!meter->takeValues(UsdMeter::target))
                return refuseLimit();
            take(',');
        }
    } else if (peek() == 'N') {
        if (word() != "None")
            return broken();
    } else {
        QByteArray one;
        if (!path(&one))
            return false;
        items << one;
        if (!meter->takeValues(UsdMeter::target))
            return refuseLimit();
    }
    if (!meter->takeWork(out->items.size() / 8))
        return refuseLimit();
    put(edit, items, out);
    return true;
}

bool TextLayer::layers() {
    if (!take('['))
        return broken();
    while (!take(']')) {
        UsdSubLayer one;
        if (!asset(&one.file) || !offsets(&one.offset, &one.scale))
            return false;
        if (!meter->takeWork(UsdMeter::arc))
            return refuseLimit();
        subLayers << one;
        take(',');
    }
    return true;
}

bool TextLayer::choices(QHash<QByteArray, QByteArray> *out) {
    if (!take('{'))
        return broken();
    for (;;) {
        skip(true);
        if (peek() == ',')
            ++m_at;
        else if (take('}'))
            return true;
        else {
            if (word() != "string")
                return broken();
            skip();
            QByteArray set, choice;
            if (peek() == '"' || peek() == '\'') {
                if (!string(&set))
                    return false;
            } else {
                set = word();
            }
            if (!take('=') || !string(&choice))
                return broken();
            if (!meter->takeWork(UsdMeter::arc))
                return refuseLimit();
            out->insert(set, choice);
        }
    }
}

// One "key = value" of what stands in brackets after the file's first line, a
// prim or a property.
bool TextLayer::field(int at, UsdProperty *property, const QByteArray &edit, const QByteArray &key) {
    UsdSpec &spec = specs[size_t(at)];
    if (property) {
        if (key == "interpolation")
            return string(&property->interpolation);
        if (key == "elementSize") {
            double size = 1;
            if (!number(&size))
                return false;
            property->elementSize = size >= 1 && size <= 1000 ? int(size) : 1;
            return true;
        }
        return pass(nullptr);
    }
    const auto real = [&](double *out) { return number(out); };
    if (at == 0) {
        if (key == "subLayers")
            return layers();
        if (key == "defaultPrim")
            return string(&defaultPrim);
        if (key == "upAxis")
            return string(&upAxis);
        if (key == "metersPerUnit")
            return real(&metersPerUnit);
        if (key == "timeCodesPerSecond")
            return real(&timeCodesPerSecond);
        if (key == "framesPerSecond")
            return real(&framesPerSecond);
        if (key == "startTimeCode")
            return hasStart = true, real(&startTime);
        if (key == "endTimeCode")
            return hasEnd = true, real(&endTime);
        if (key == "doc")
            return string(&doc);
        return pass(nullptr);
    }
    if (key == "references")
        return arcs(edit, &spec.references);
    if (key == "payload")
        return arcs(edit, &spec.payloads);
    if (key == "inherits")
        return paths(edit, &spec.inherits);
    if (key == "specializes")
        return paths(edit, &spec.specializes);
    if (key == "variants")
        return choices(&spec.selections);
    if (key == "active") {
        const QByteArray said = word();
        spec.active = said != "false" && said != "False" && said != "0";
        return true;
    }
    if (key == "displayName")
        return string(&spec.displayName);
    if (key == "clips" || key == "clipAssetPaths")
        spec.clips = true;
    return pass(nullptr);
}

bool TextLayer::metadata(int spec, UsdProperty *property) {
    skip();
    if (peek() != '(')
        return true;
    ++m_at;
    for (;;) {
        skip(true);
        if (m_at >= m_end)
            return broken();
        if (take(')'))
            return true;
        if (peek() == '"' || peek() == '\'') {
            // Words of the author's own.
            if (!string(spec == 0 && !property ? &doc : nullptr))
                return false;
            continue;
        }
        QByteArray key = word(), edit;
        if (key == "prepend" || key == "append" || key == "delete" || key == "add" || key == "reorder")
            edit = std::exchange(key, word());
        if (key.isEmpty() || !take('=') || !field(spec, property, edit, key))
            return broken();
    }
}

// The rest of a property, first being the word it began with.
bool TextLayer::property(int spec, const QByteArray &edit, QByteArray first) {
    while (first == "custom" || first == "uniform" || first == "varying" || first == "config")
        first = word();
    UsdProperty made;
    QByteArray type = first, name;
    QByteArray listEdit = edit;
    if (type == "prepend" || type == "append" || type == "delete" || type == "add" || type == "reorder")
        listEdit = std::exchange(type, word());
    if (type.isEmpty())
        return broken();
    const bool relates = type == "rel";
    skip();
    if (!relates && peek() == '[') {
        ++m_at;
        if (!take(']'))
            return broken();
        type += "[]";
    }
    name = word();
    if (name.isEmpty())
        return broken();
    QByteArray part;
    if (peek() == '.') {
        ++m_at;
        part = word();
    }
    QHash<QByteArray, UsdProperty> &properties = specs[size_t(spec)].properties;
    auto at = properties.find(name);
    if (at == properties.end()) {
        if (!meter->takeProperties(1))
            return refuseLimit();
        at = properties.insert(name, made);
    }
    UsdProperty &property = *at;
    if (!relates)
        property.type = type;
    if (take('=')) {
        if (relates || part == "connect") {
            UsdListEdit<QByteArray> named;
            if (!paths(listEdit, &named))
                return false;
            if (!meter->takeWork(property.targets.size() / 8))
                return refuseLimit();
            property.hasTargets = true;
            property.targets = listEdit == "append" || listEdit == "add" ? property.targets + named.items : named.items + (listEdit.isEmpty() ? QVector<QByteArray>() : property.targets);
        } else if (part == "timeSamples") {
            if (!pass(&property.samples))
                return false;
        } else if (part == "spline") {
            property.spline = true;
            if (!pass(nullptr))
                return false;
        } else if (!pass(part.isEmpty() || part == "default" ? &property.value : nullptr)) {
            return false;
        }
    }
    return metadata(spec, &property);
}

bool TextLayer::statement() {
    const Open open = m_open.back();
    if (open.isSet) {
        // "red" (...) { ... }
        QByteArray choice;
        if (!string(&choice))
            return false;
        const int variant = addSpec(open.spec, choice, true);
        if (variant < 0)
            return false;
        if (!meter->takeWork(specs[size_t(open.spec)].variants.size() / 8))
            return refuseLimit();
        for (auto &[name, all] : specs[size_t(open.spec)].variants)
            if (name == open.set)
                all.insert(choice, variant);
        if (!metadata(variant, nullptr) || !take('{'))
            return broken();
        m_open.push_back({variant, false, {}});
        return true;
    }
    QByteArray first = word(), edit;
    if (first == "def" || first == "over" || first == "class") {
        QByteArray type, name;
        skip();
        if (peek() != '"' && peek() != '\'')
            type = word();
        if (!string(&name))
            return false;
        if (m_open.size() > size_t(maxUsdDepth))
            return refuse(QString("its prims are more than %1 deep, more than Omablend imports.").arg(maxUsdDepth));
        if (name.isEmpty() || name.contains('/'))
            return broken();
        const int spec = addSpec(open.spec, name);
        if (spec < 0)
            return false;
        specs[size_t(spec)].specifier = first == "def" ? UsdSpecifier::Def : first == "class" ? UsdSpecifier::Class : UsdSpecifier::Over;
        if (!type.isEmpty())
            specs[size_t(spec)].type = type;
        if (!metadata(spec, nullptr) || !take('{'))
            return broken();
        m_open.push_back({spec, false, {}});
        return true;
    }
    if (first == "variantSet") {
        QByteArray set;
        if (!string(&set) || !take('=') || !take('{'))
            return broken();
        auto &variants = specs[size_t(open.spec)].variants;
        if (!meter->takeWork(1 + variants.size() / 8))
            return refuseLimit();
        if (std::none_of(variants.cbegin(), variants.cend(), [&](const auto &one) { return one.first == set; }))
            variants << qMakePair(set, QHash<QByteArray, int>());
        m_open.push_back({open.spec, true, set});
        return true;
    }
    if (first == "reorder" || first == "relocates") {
        // The order of what is in it, which nothing here goes by.
        while (m_at < m_end && peek() != '=' && peek() != '\n')
            ++m_at;
        return take('=') ? pass(nullptr) : broken();
    }
    if (first == "prepend" || first == "append" || first == "delete" || first == "add")
        edit = std::exchange(first, word());
    if (first.isEmpty())
        return broken();
    return property(open.spec, edit, first);
}

bool TextLayer::load() {
    m_end = m_size;
    const qsizetype line = m_bytes.indexOf('\n');
    m_at = line < 0 ? m_size : line;
    if (!metadata(0, nullptr))
        return false;
    m_open.push_back({0, false, {}});
    for (;;) {
        skip(true);
        if (m_at >= m_end)
            return m_open.size() == 1 || refuse("it is cut short.");
        if (peek() == '}') {
            if (m_open.size() == 1)
                return broken();
            ++m_at;
            m_open.pop_back();
        } else if (!statement()) {
            return false;
        }
    }
}

bool TextLayer::read(const UsdRaw &raw, const QByteArray &type, UsdValue *out) {
    *out = UsdValue();
    if (!raw.given)
        return true;
    // Something a thousand prims share is read for each of them, and one word
    // may be as long as the file.
    const int width = usdWidth(type);
    const bool words = width == 0;
    if (!meter->takeValues(qint64(raw.end - raw.at) / (words ? 8 : 16)))
        return refuseLimit();
    m_at = qsizetype(raw.at), m_end = qsizetype(raw.end);
    out->width = std::max(1, width);
    skip();
    if (peek() == 'N' && word() == "None") {
        out->blocked = true;
        return true;
    }
    m_at = qsizetype(raw.at);
    // The brackets only say what the type does already.
    for (;;) {
        skip();
        if (m_at >= m_end)
            break;
        const char c = peek();
        if (c == '(' || c == ')' || c == '[' || c == ']' || c == ',') {
            ++m_at;
            continue;
        }
        if (!meter->takeValues(words ? UsdMeter::word : 1))
            return refuseLimit();
        if (words) {
            QByteArray one;
            if (c == '"' || c == '\'') {
                if (!string(&one))
                    return false;
            } else if (c == '@') {
                if (!asset(&one))
                    return false;
            } else if (one = word(); one.isEmpty()) {
                return broken();
            }
            out->words << one;
        } else if (c == 't' || c == 'f' || c == 'T' || c == 'F') {
            out->numbers << (word().toLower() == "true" ? 1 : 0);
        } else {
            double one = 0;
            if (!number(&one))
                return false;
            out->numbers << one;
        }
    }
    if (out->numbers.size() % out->width != 0)
        return broken();
    return true;
}

bool TextLayer::readSamples(const UsdRaw &raw, QVector<double> *times, QVector<UsdRaw> *values) {
    times->clear();
    values->clear();
    if (!raw.given)
        return true;
    if (!meter->takeValues(qint64(raw.end - raw.at) / 16))
        return refuseLimit();
    m_at = qsizetype(raw.at), m_end = qsizetype(raw.end);
    if (!take('{'))
        return broken();
    while (!take('}')) {
        double time = 0;
        UsdRaw value;
        if (!number(&time) || !take(':') || !pass(&value))
            return broken();
        if (!meter->takeValues(4))
            return refuseLimit();
        *times << time;
        *values << value;
        take(',');
    }
    // They are written in order, but a hand may not have.
    if (!std::is_sorted(times->cbegin(), times->cend())) {
        QVector<QPair<double, UsdRaw>> both;
        for (qsizetype i = 0; i < times->size(); ++i)
            both << qMakePair(times->at(i), values->at(i));
        std::stable_sort(both.begin(), both.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
        for (qsizetype i = 0; i < times->size(); ++i)
            (*times)[i] = both[i].first, (*values)[i] = both[i].second;
    }
    return true;
}
} // namespace

std::unique_ptr<UsdLayer> readUsdText(const QByteArray &bytes, UsdMeter *meter, QString *why) {
    auto layer = std::make_unique<TextLayer>(bytes.startsWith("\xEF\xBB\xBF") ? bytes.mid(3) : bytes, meter);
    if (layer->load())
        return layer;
    *why = layer->error;
    return nullptr;
}
