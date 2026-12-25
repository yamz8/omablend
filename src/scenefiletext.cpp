#include "scenefiletext.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QLocale>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>

#include "attributes.h"
#include "meshedit.h"
#include "scenefileparts.h"

namespace scenefile {

TextOut::TextOut(const SceneSink &sink) : m_sink(sink), m_buffer(new char[capacity]) {}

void TextOut::pass() {
    m_taken = m_taken && (m_used == 0 || m_sink(QByteArrayView(m_buffer.get(), m_used)));
    m_used = 0;
}

bool TextOut::finish() {
    pass();
    return m_taken;
}

void TextOut::add(QByteArrayView text) {
    while (!text.isEmpty()) {
        const qsizetype some = std::min(text.size(), capacity);
        std::memcpy(room(some), text.data(), size_t(some));
        m_used += some;
        text = text.sliced(some);
    }
}

void TextOut::spaces(int count) {
    std::memset(room(count), ' ', size_t(count));
    m_used += count;
}

void TextOut::number(int value) {
    char *at = room(16);
    m_used += std::to_chars(at, at + 16, value).ptr - at;
}

void TextOut::number(float value) {
    // Between these the shortest decimal is written out in full both here and
    // by QJsonDocument. Beyond them the two differ in when they turn to
    // exponents, so there it is done Qt's way.
    const float size = std::abs(value);
    if ((size >= 0.001f && size < 100000) || (size == 0 && !std::signbit(value))) {
        char *at = room(32);
        m_used += std::to_chars(at, at + 32, value).ptr - at;
        return;
    }
    const double same = shortest(value);
    if (!std::isfinite(same))
        add("null");
    else if (size >= 1 && size <= 9007199254740992.0f && same == std::floor(same))
        add(QByteArray::number(qint64(same)));
    else
        add(QByteArray::number(same, 'g', QLocale::FloatingPointShortest));
}

namespace {

// "key": [ ... ] with each of count entries on a line of its own.
template <typename Entry>
void writeLines(const char *key, qsizetype count, int indent, TextOut *out, const Entry &entry) {
    out->spaces(indent);
    out->add('"');
    out->add(key);
    out->add("\": [");
    for (qsizetype i = 0; i < count; ++i) {
        out->add(i ? QByteArrayView(",\n") : QByteArrayView("\n"));
        out->spaces(indent + 4);
        entry(i);
    }
    if (count) {
        out->add('\n');
        out->spaces(indent);
    }
    out->add(']');
}

// [1, 2, 3]
template <typename Number>
void writeList(const Number *numbers, qsizetype count, TextOut *out) {
    out->add('[');
    for (qsizetype i = 0; i < count; ++i) {
        if (i)
            out->add(", ");
        out->number(numbers[i]);
    }
    out->add(']');
}

void writeAttribute(const Attribute &attribute, const PolyMesh &mesh, int indent, TextOut *out) {
    const int width = attribute.width();
    const float *values = attribute.values.constData();
    // On edges only those it says something of are written. Which they are is
    // found first, as they are named before the values.
    QVector<qsizetype> said;
    const bool byEdge = attribute.on == AttributeOn::Edge;
    if (byEdge) {
        const QVector<MeshEdge> edges = meshEdges(mesh);
        for (qsizetype i = 0; i < edges.size(); ++i)
            if (std::any_of(values + i * width, values + (i + 1) * width, [](float value) { return value != 0; }))
                said << i;
        writeLines("edges", said.size(), indent, out, [&](qsizetype i) {
            const int ends[]{edges[said[i]].a, edges[said[i]].b};
            writeList(ends, 2, out);
        });
        out->add(",\n");
    }
    const QByteArray name = QJsonDocument(QJsonArray{attribute.name}).toJson(QJsonDocument::Compact);
    const auto word = [&](const char *key, QByteArrayView quoted) {
        out->spaces(indent);
        out->add('"');
        out->add(key);
        out->add("\": ");
        out->add(quoted);
        out->add(",\n");
    };
    word("name", QByteArrayView(name).sliced(1, name.size() - 2));
    word("on", '"' + attributeOnName(attribute.on).toUtf8() + '"');
    word("type", '"' + attributeTypeName(attribute.type).toUtf8() + '"');

    const qsizetype count = byEdge ? said.size() : attribute.values.size() / width;
    const auto at = [&](qsizetype i) { return values + (byEdge ? said[i] : i) * width; };
    if (width > 1) {
        writeLines("values", count, indent, out, [&](qsizetype i) { writeList(at(i), width, out); });
        return;
    }
    out->spaces(indent);
    out->add("\"values\": [");
    for (qsizetype i = 0; i < count; ++i) {
        if (i)
            out->add(", ");
        if (attribute.type == AttributeType::Flag)
            out->add(*at(i) != 0 ? QByteArrayView("true") : QByteArrayView("false"));
        else
            out->number(*at(i));
    }
    out->add(']');
}

} // namespace

// The fields in the order of their names, as QJsonObject keeps them.
void writeMesh(const PolyMesh &mesh, int indent, TextOut *out) {
    out->add("{\n");
    if (!mesh.attributes.isEmpty()) {
        writeLines("attributes", mesh.attributes.size(), indent + 4, out, [&](qsizetype i) {
            out->add("{\n");
            writeAttribute(mesh.attributes[i], mesh, indent + 12, out);
            out->add('\n');
            out->spaces(indent + 8);
            out->add('}');
        });
        out->add(",\n");
    }
    writeLines("faces", mesh.faces.size(), indent + 4, out, [&](qsizetype f) {
        const Face face = mesh.faces.at(f);
        writeList(face.constData(), face.size(), out);
    });
    out->add(",\n");
    if (!mesh.shapes.isEmpty()) {
        writeLines("shapes", mesh.shapes.size(), indent + 4, out, [&](qsizetype i) {
            const PackedShape shape = packed(mesh.shapes[i]);
            const QByteArray name = QJsonDocument(QJsonArray{mesh.shapes[i].name}).toJson(QJsonDocument::Compact);
            out->add("{\"moved\": ");
            out->number(int(shape.moved));
            out->add(", \"moves\": \"" + shape.moves + "\", \"name\": ");
            out->add(QByteArrayView(name).sliced(1, name.size() - 2));
            if (!shape.points.isEmpty())
                out->add(", \"points\": \"" + shape.points + '"');
            out->add(", \"step\": ");
            out->number(shape.step);
            out->add('}');
        });
        out->add(",\n");
    }
    writeLines("vertices", mesh.vertices.size(), indent + 4, out, [&](qsizetype v) {
        const QVector3D &vertex = mesh.vertices[v];
        const float parts[]{vertex.x(), vertex.y(), vertex.z()};
        writeList(parts, 3, out);
    });
    out->add('\n');
    out->spaces(indent);
    out->add('}');
}

void writeTidy(QByteArrayView json, TextOut *out) {
    const char *const end = json.data() + json.size();
    const char *from = json.data();
    const auto isSpace = [](char c) { return c == ' ' || c == '\n'; };
    const auto isNumber = [](char c) { return (c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == 'e' || c == 'E'; };
    // The end of the number, true or false that starts here, or null.
    const auto afterValue = [&](const char *at) -> const char * {
        for (const QByteArrayView word : {QByteArrayView("true"), QByteArrayView("false")})
            if (QByteArrayView(at, end).startsWith(word))
                return at + word.size();
        const char *const start = at;
        while (at < end && isNumber(*at))
            ++at;
        return at > start ? at : nullptr;
    };
    // The end of a list of nothing but those, or null.
    const auto afterList = [&](const char *at) -> const char * {
        for (bool first = true;; first = false) {
            while (at < end && isSpace(*at))
                ++at;
            if (at == end)
                return nullptr;
            if (*at == ']')
                return at + 1;
            if (!first && *at++ != ',')
                return nullptr;
            while (at < end && isSpace(*at))
                ++at;
            if (!(at = afterValue(at)))
                return nullptr;
        }
    };
    // A list opens with a line break, which a string can't hold unescaped, so
    // a name that looks like a list is never touched.
    for (const char *at = from; at < end;) {
        at = static_cast<const char *>(std::memchr(at, '[', size_t(end - at)));
        if (!at)
            break;
        ++at;
        const char *const after = at < end && *at == '\n' ? afterList(at) : nullptr;
        if (!after)
            continue;
        out->add(QByteArrayView(from, at));
        for (; at < after; ++at) {
            if (!isSpace(*at))
                out->add(*at);
            if (*at == ',')
                out->add(' ');
        }
        from = after;
    }
    out->add(QByteArrayView(from, end));
}

namespace {

// Walks JSON text, reading only what it is asked for. Each step is false, and
// where it stopped of no use, when the text isn't what the step is for.
class Walk {
public:
    explicit Walk(QByteArrayView text) : m_at(text.data()), m_end(text.data() + text.size()) {}

    const char *at() const { return m_at; }
    void goTo(const char *at) { m_at = at; }
    bool atEnd() {
        space();
        return m_at == m_end;
    }
    bool next(char letter) {
        space();
        return m_at < m_end && *m_at == letter;
    }
    bool take(char letter) { return next(letter) && (++m_at, true); }

    // The string's text as it is written, between its quotes.
    bool string(QByteArrayView *text) {
        if (!take('"'))
            return false;
        const char *const start = m_at;
        while (m_at < m_end && *m_at != '"')
            m_at += *m_at == '\\' ? 2 : 1;
        if (m_at >= m_end)
            return false;
        *text = QByteArrayView(start, m_at++);
        return true;
    }
    // A key and its colon. One with an escape in it could be any other key
    // written differently, so it isn't read.
    bool key(QByteArrayView *text) { return string(text) && !text->contains('\\') && take(':'); }

    bool boolean(bool *value) {
        space();
        const QByteArrayView left(m_at, m_end);
        *value = left.startsWith("true");
        if (!*value && !left.startsWith("false"))
            return false;
        m_at += *value ? 4 : 5;
        return true;
    }

    // A number as JSON writes one, to the very double QJsonDocument makes of
    // it.
    bool number(double *value) {
        space();
        const char *const start = m_at;
        const bool minus = m_at < m_end && *m_at == '-';
        if (minus)
            ++m_at;
        quint64 digits = 0;
        const char *const whole = m_at;
        while (isDigit())
            digits = digits * 10 + quint64(*m_at++ - '0');
        qsizetype count = m_at - whole;
        if (count == 0 || (count > 1 && *whole == '0'))
            return false;
        qsizetype decimals = 0;
        if (m_at < m_end && *m_at == '.') {
            const char *const after = ++m_at;
            while (isDigit())
                digits = digits * 10 + quint64(*m_at++ - '0');
            decimals = m_at - after;
            if (decimals == 0)
                return false;
        }
        count += decimals;
        const bool exponent = m_at < m_end && (*m_at == 'e' || *m_at == 'E');
        if (exponent) {
            if (++m_at < m_end && (*m_at == '-' || *m_at == '+'))
                ++m_at;
            const char *const power = m_at;
            while (isDigit())
                ++m_at;
            if (m_at == power)
                return false;
        }
        // Both numbers are exact in a double when they are this small, so one
        // division rounds as it should.
        static constexpr double tens[]{1, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15};
        if (!exponent && count <= 15) {
            *value = double(digits) / tens[decimals];
            // Qt reads every zero as the whole number, which has no sign.
            if (minus && digits)
                *value = -*value;
            return true;
        }
        const auto read = std::from_chars(start, m_at, *value);
        if (*value == 0)
            *value = 0;
        return read.ec == std::errc() && read.ptr == m_at;
    }

    // Any value at all. This only finds where it ends: what is wrong inside
    // it, if anything, is for QJsonDocument to say.
    bool skip() {
        int depth = 0;
        do {
            space();
            if (m_at >= m_end)
                return false;
            const char letter = *m_at;
            if (letter == '"') {
                if (QByteArrayView text; !string(&text))
                    return false;
            } else if (letter == '{' || letter == '[') {
                ++depth, ++m_at;
            } else if (letter == '}' || letter == ']') {
                if (--depth < 0)
                    return false;
                ++m_at;
            } else if (letter == ',' || letter == ':') {
                if (depth == 0)
                    return false;
                ++m_at;
            } else {
                while (m_at < m_end && !std::strchr(" \t\r\n,:\"{}[]", *m_at))
                    ++m_at;
                // A zero byte ends the list of letters above, and is no JSON.
                if (m_at < m_end && *m_at == '\0')
                    return false;
            }
        } while (depth > 0);
        return true;
    }

    // Each member of an object, or entry of a list, by calling back at it.
    template <typename Each>
    bool members(const Each &each) {
        if (!take('{'))
            return false;
        if (take('}'))
            return true;
        do {
            if (QByteArrayView name; !key(&name) || !each(name))
                return false;
        } while (take(','));
        return take('}');
    }
    template <typename Each>
    bool entries(const Each &each) {
        if (!take('['))
            return false;
        if (take(']'))
            return true;
        do {
            if (!each())
                return false;
        } while (take(','));
        return take(']');
    }

private:
    void space() {
        while (m_at < m_end && (*m_at == ' ' || *m_at == '\n' || *m_at == '\r' || *m_at == '\t'))
            ++m_at;
    }
    bool isDigit() const { return m_at < m_end && *m_at >= '0' && *m_at <= '9'; }

    const char *m_at, *m_end;
};

// A number a float can hold, though it may round it.
bool readFloat(Walk *walk, float *value) {
    double number;
    if (!walk->number(&number) || std::abs(number) > double(std::numeric_limits<float>::max()))
        return false;
    *value = float(number);
    return true;
}

bool readVertexNumber(Walk *walk, int *vertex) {
    double number;
    if (!walk->number(&number) || number != std::floor(number) || number < 0 || number > std::numeric_limits<int>::max())
        return false;
    *vertex = int(number);
    return true;
}

bool readVertices(Walk *walk, QVector<QVector3D> *vertices) {
    return walk->entries([&] {
        float parts[3];
        int count = 0;
        if (!walk->entries([&] { return count < 3 && readFloat(walk, &parts[count++]); }) || count != 3)
            return false;
        vertices->append({parts[0], parts[1], parts[2]});
        return true;
    });
}

bool readFaces(Walk *walk, FaceList *faces) {
    QVector<int> corners;
    return walk->entries([&] {
        corners.clear();
        const bool read = walk->entries([&] {
            int vertex;
            if (!readVertexNumber(walk, &vertex))
                return false;
            corners << vertex;
            return true;
        });
        if (read)
            faces->append(corners);
        return read;
    });
}

// An attribute as it is written, before its values are held up against its
// type and the mesh, which may both come after them.
struct WrittenAttribute {
    Attribute attribute; // Its values one after another, true as 1.
    int width = 0;       // How many numbers in each value's list, 0 when it is no list.
    bool flags = false, numbers = false;
    qsizetype count = 0;
    QVector<int> ends; // Two for each edge.
    QStringList fields;
};

bool readValues(Walk *walk, WrittenAttribute *written) {
    QVector<float> &values = written->attribute.values;
    return walk->entries([&] {
        ++written->count;
        if (walk->next('[')) {
            int width = 0;
            const bool read = walk->entries([&] {
                float value;
                if (++width > 4 || !readFloat(walk, &value))
                    return false;
                values << value;
                return true;
            });
            const bool alike = written->count == 1 || written->width == width;
            written->width = width;
            return read && alike && width > 0;
        }
        if (bool flag; walk->boolean(&flag)) {
            written->flags = true;
            values << (flag ? 1 : 0);
            return true;
        }
        float value;
        written->numbers = true;
        if (!readFloat(walk, &value))
            return false;
        values << value;
        return true;
    });
}

bool readAttribute(Walk *walk, WrittenAttribute *written) {
    const bool read = walk->members([&](QByteArrayView key) {
        const QString field = QString::fromUtf8(key);
        if (written->fields.contains(field))
            return false;
        written->fields << field;
        if (key == "values")
            return readValues(walk, written);
        if (key == "edges")
            return walk->entries([&] {
                int count = 0;
                return walk->entries([&] {
                    int vertex;
                    if (++count > 2 || !readVertexNumber(walk, &vertex))
                        return false;
                    written->ends << vertex;
                    return true;
                }) && count == 2;
            });
        QByteArrayView text;
        if ((key != "name" && key != "on" && key != "type") || !walk->string(&text))
            return false;
        // The name may have escapes, which Qt undoes.
        const QJsonDocument quoted = QJsonDocument::fromJson("[\"" + text.toByteArray() + "\"]");
        if (!quoted.isArray())
            return false;
        const QString word = quoted.array().at(0).toString();
        if (key == "name")
            written->attribute.name = word;
        return key == "name" || (key == "on" ? attributeOnFromName(word, &written->attribute.on)
                                             : attributeTypeFromName(word, &written->attribute.type));
    });
    return read && written->fields.contains("name") && written->fields.contains("on") && written->fields.contains("type")
        && written->fields.contains("values") && !written->attribute.name.isEmpty();
}

// A shape as it is written, before it is held up against the points.
bool readShape(Walk *walk, QString *name, PackedShape *shape) {
    QStringList fields;
    const auto whole = [&](double least, double most, double *number) { return walk->number(number) && *number == std::floor(*number) && *number >= least && *number <= most; };
    const bool read = walk->members([&](QByteArrayView key) {
        const QString field = QString::fromUtf8(key);
        if (fields.contains(field))
            return false;
        fields << field;
        double number = 0;
        if (key == "moved" || key == "step") {
            if (!whole(key == "step" ? -1000 : 0, std::numeric_limits<int>::max(), &number))
                return false;
            if (key == "step")
                shape->step = int(number);
            else
                shape->moved = qsizetype(number);
            return true;
        }
        QByteArrayView text;
        if ((key != "name" && key != "points" && key != "moves") || !walk->string(&text))
            return false;
        if (key == "name") {
            const QJsonDocument quoted = QJsonDocument::fromJson("[\"" + text.toByteArray() + "\"]");
            *name = quoted.array().at(0).toString();
            return quoted.isArray();
        }
        (key == "points" ? shape->points : shape->moves) = text.toByteArray();
        return true;
    });
    return read && fields.contains("name") && fields.contains("moved") && fields.contains("moves") && fields.contains("step");
}

// Gives the mesh the attribute, if all of it fits.
bool takeAttribute(WrittenAttribute *written, PolyMesh *mesh) {
    Attribute &attribute = written->attribute;
    const int width = attribute.width();
    const bool byEdge = attribute.on == AttributeOn::Edge, flag = attribute.type == AttributeType::Flag;
    if (attributeNamed(*mesh, attribute.name) || byEdge != written->fields.contains("edges"))
        return false;
    if (written->count > 0
        && (written->width != (width > 1 ? width : 0) || written->flags != flag || written->numbers != (width == 1 && !flag)))
        return false;
    if (attribute.type == AttributeType::Whole)
        for (float value : std::as_const(attribute.values))
            if (value != std::floor(value) || std::abs(value) > mostWhole)
                return false;
    if (!byEdge) {
        if (written->count != countOn(*mesh, attribute.on))
            return false;
    } else {
        if (written->ends.size() != written->count * 2)
            return false;
        const QVector<MeshEdge> edges = meshEdges(*mesh);
        QVector<float> values(edges.size() * width, 0);
        for (qsizetype i = 0; i < written->count; ++i) {
            const qsizetype to = edgeNumber(edges, makeEdge(written->ends[i * 2], written->ends[i * 2 + 1]));
            if (to < 0)
                return false;
            std::copy_n(attribute.values.cbegin() + i * width, width, values.begin() + to * width);
        }
        attribute.values = values;
    }
    mesh->attributes << attribute;
    return true;
}

// A mesh's vertices, faces and attributes and nothing else, all of it as it
// should be.
bool readMesh(Walk *walk, PolyMesh *mesh) {
    PolyMesh read;
    QVector<WrittenAttribute> attributes;
    QVector<QPair<QString, PackedShape>> shapes;
    bool vertices = false, faces = false, more = false, shaped = false;
    const bool whole = walk->members([&](QByteArrayView key) {
        if (key == "vertices")
            return !std::exchange(vertices, true) && readVertices(walk, &read.vertices);
        if (key == "faces")
            return !std::exchange(faces, true) && readFaces(walk, &read.faces);
        if (key == "attributes")
            return !std::exchange(more, true) && walk->entries([&] {
                attributes.emplaceBack();
                return readAttribute(walk, &attributes.last());
            });
        if (key == "shapes")
            return !std::exchange(shaped, true) && walk->entries([&] {
                shapes.emplaceBack();
                return shapes.size() <= maxShapeKeys && readShape(walk, &shapes.last().first, &shapes.last().second);
            });
        return false;
    });
    if (!whole || !vertices || !faces || !isValidMesh(read))
        return false;
    for (WrittenAttribute &attribute : attributes)
        if (!takeAttribute(&attribute, &read))
            return false;
    for (const auto &[name, held] : std::as_const(shapes)) {
        ShapeKey shape;
        shape.name = name;
        if (!unpacked(held, read.vertices.size(), &shape))
            return false;
        read.shapes << shape;
    }
    if (!shapesFit(read))
        return false;
    *mesh = withoutUnusedVertices(read);
    return true;
}

} // namespace

TakenMeshes takeMeshes(const QByteArray &json) {
    TakenMeshes taken;
    Walk walk(json);
    const char *kept = json.constData();
    // The mesh here, or, left in the text, whatever else is.
    const auto take = [&](const auto &keep) {
        if (!walk.next('{'))
            return walk.skip();
        const char *const start = walk.at();
        PolyMesh mesh;
        if (!readMesh(&walk, &mesh)) {
            walk.goTo(start);
            return walk.skip();
        }
        keep(mesh);
        taken.rest += QByteArrayView(kept, start);
        taken.rest += "{}";
        kept = walk.at();
        return true;
    };
    // What is said twice is only worth reading once it is clear which counts,
    // so it is left to QJsonDocument, with the whole of the text.
    bool table = false, objects = false;
    QSet<QByteArrayView> ids;
    const bool whole = walk.members([&](QByteArrayView key) {
        if (key == "meshes") {
            if (std::exchange(table, true))
                return false;
            if (!walk.next('{'))
                return walk.skip();
            return walk.members([&](QByteArrayView id) {
                if (ids.contains(id))
                    return false;
                ids.insert(id);
                return take([&](const PolyMesh &mesh) { taken.table.insert(QString::fromUtf8(id), mesh); });
            });
        }
        if (key != "objects")
            return walk.skip();
        if (std::exchange(objects, true))
            return false;
        if (!walk.next('['))
            return walk.skip();
        qsizetype place = -1;
        return walk.entries([&] {
            ++place;
            if (!walk.next('{'))
                return walk.skip();
            bool own = false;
            return walk.members([&](QByteArrayView field) {
                if (field != "mesh")
                    return walk.skip();
                return !std::exchange(own, true) && take([&](const PolyMesh &mesh) { taken.objects.insert(place, mesh); });
            });
        });
    });
    if (!whole || !walk.atEnd() || (taken.table.isEmpty() && taken.objects.isEmpty()))
        return {json, {}, {}};
    taken.rest += QByteArrayView(kept, json.constData() + json.size());
    return taken;
}

} // namespace scenefile
