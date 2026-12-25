#include "objimport.h"

#include "texcoords.h"

#include "fbximport.h"
#include "gltfimport.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <algorithm>
#include <charconv>
#include <climits>
#include <cmath>
#include <cstring>
#include <numeric>

#include "importparts.h"
#include "meshedit.h"
#include "objexport.h"

namespace {
// A run of bytes in the file, without copying it.
struct Span {
    const char *begin = nullptr;
    const char *end = nullptr;
    bool isEmpty() const { return begin == end; }
    bool operator==(const char *word) const {
        const size_t length = strlen(word);
        return size_t(end - begin) == length && std::equal(begin, end, word);
    }
    QString text() const { return QString::fromUtf8(begin, end - begin).trimmed(); }
};

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v'; }

// The words of a line, split at spaces and tabs.
QVector<Span> words(Span line) {
    QVector<Span> out;
    const char *p = line.begin;
    while (p < line.end) {
        while (p < line.end && isSpace(*p))
            ++p;
        const char *start = p;
        while (p < line.end && !isSpace(*p))
            ++p;
        if (p > start)
            out << Span{start, p};
    }
    return out;
}

// What follows the statement's keyword, as text: a name may hold spaces.
QString rest(Span line, const Span &keyword) { return Span{keyword.end, line.end}.text(); }

// std::from_chars reads numbers the same whatever the locale, so a file
// written with points reads the same on a Danish desktop, which writes
// commas. It takes no leading plus, which OBJ writers sometimes give.
template <typename T> bool parse(Span word, T *value) {
    if (word.begin < word.end && *word.begin == '+')
        ++word.begin;
    const auto [end, error] = std::from_chars(word.begin, word.end, *value);
    return error == std::errc() && end == word.end;
}

bool parseFloat(Span word, float *value) {
    double d = 0;
    if (!parse(word, &d) || !std::isfinite(d) || std::abs(d) > 1e30)
        return false;
    *value = float(d);
    return true;
}

// Calls take(line, number) for each logical line: comments cut off, a line
// ending in a backslash joined to the next, and Windows line endings taken
// the same as Unix ones. The number is the line's first in the file.
template <typename Take> void eachLine(const QByteArray &data, Take take) {
    const char *p = data.constData(), *end = p + data.size();
    // A byte order mark, which some Windows tools write, would otherwise
    // hide the first statement.
    if (data.startsWith("\xEF\xBB\xBF"))
        p += 3;
    QByteArray joined;
    int number = 0, first = 0;
    while (p < end) {
        const char *newline = static_cast<const char *>(memchr(p, '\n', size_t(end - p)));
        const char *lineEnd = newline ? newline : end;
        ++number;
        Span line{p, lineEnd};
        p = newline ? newline + 1 : end;
        if (const char *hash = static_cast<const char *>(memchr(line.begin, '#', size_t(line.end - line.begin))))
            line.end = hash;
        while (line.end > line.begin && isSpace(line.end[-1]))
            --line.end;
        const bool continues = line.end > line.begin && line.end[-1] == '\\';
        if (continues || !joined.isEmpty()) {
            if (joined.isEmpty())
                first = number;
            joined.append(line.begin, line.end - line.begin - (continues ? 1 : 0));
            joined.append(' ');
            if (continues && p < end)
                continue;
            take(Span{joined.constData(), joined.constData() + joined.size()}, first);
            joined.clear();
            continue;
        }
        take(line, number);
    }
}

// The materials of an .mtl file by name: Kd as the colour, d as its opacity,
// and in *order the names as they come. A file that can't be read gives none,
// and objects keep the default colour.
QHash<QString, QColor> readMaterials(const QString &path, qint64 limit, QStringList *order) {
    QHash<QString, QColor> materials;
    QFile file(path);
    if (file.size() > limit || !file.open(QIODevice::ReadOnly))
        return materials;
    const QByteArray data = file.read(limit);
    QString current;
    float rgb[3] = {0.72f, 0.74f, 0.77f};
    float opacity = 1;
    bool hasColor = false;
    auto finish = [&] {
        if (!current.isEmpty() && hasColor)
            materials.insert(current, QColor::fromRgb(qRound(std::clamp(rgb[0], 0.0f, 1.0f) * 255),
                                                      qRound(std::clamp(rgb[1], 0.0f, 1.0f) * 255),
                                                      qRound(std::clamp(rgb[2], 0.0f, 1.0f) * 255),
                                                      qRound(std::clamp(opacity, 0.0f, 1.0f) * 255)));
    };
    eachLine(data, [&](Span line, int) {
        const QVector<Span> w = words(line);
        if (w.isEmpty())
            return;
        if (w[0] == "newmtl") {
            finish();
            current = rest(line, w[0]);
            *order << current;
            opacity = 1;
            hasColor = false;
        } else if (w[0] == "Kd" && w.size() >= 4) {
            float read[3];
            if (parseFloat(w[1], &read[0]) && parseFloat(w[2], &read[1]) && parseFloat(w[3], &read[2])) {
                std::copy(read, read + 3, rgb);
                hasColor = true;
            }
        } else if (w[0] == "d" && w.size() >= 2) {
            parseFloat(w[1], &opacity);
        }
    });
    finish();
    return materials;
}

// An object as the file builds it up: faces in the file's vertex numbers.
struct Group {
    QString name;
    bool namedByObject = false; // By `o`, which a `g` doesn't rename.
    // What its faces use, in the order they do, and the place there of each
    // face's.
    QStringList materials;
    QVector<int> ofFaces;
    QVector<QVector<int>> faces;
    // For each face its corners' texture coordinates, by number, -1 for a
    // corner given none.
    QVector<QVector<int>> texcoords;
};
} // namespace

ObjImport readObj(const QString &path, qint64 limit) {
    ObjImport result;
    const QFileInfo info(path);
    const QString name = info.fileName().isEmpty() ? path : info.fileName();
    result.file = name;
    auto fail = [&](SceneError::Kind kind, const QStringList &args = {}) {
        result.objects.clear();
        result.error = {kind, QStringList{name} + args};
        return result;
    };
    const QString limitText = QString::number(limit / (1024 * 1024));
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return fail(SceneError::ReadFailed, {file.errorString()});
    if (file.size() > limit)
        return fail(SceneError::ImportTooLarge, {limitText});
    // Read one byte past the limit, so a file that grew since it was
    // measured is caught too.
    const QByteArray data = file.read(limit + 1);
    if (data.size() > limit)
        return fail(SceneError::ImportTooLarge, {limitText});
    if (file.error() != QFileDevice::NoError)
        return fail(SceneError::ReadFailed, {file.errorString()});

    QVector<QVector3D> vertices;
    QVector<QVector2D> texcoords;
    QVector<Group> groups(1);
    QVector<int> faceLines; // The line of each face in the file, for errors.
    QStringList libraries;
    QString material;
    QHash<QString, int> placeOf; // Among the materials of the last group.
    int badVertex = 0, badIndex = 0;

    auto addFace = [&](const QVector<int> &face, const QVector<int> &uvs, int line) {
        Group &group = groups.last();
        // Runs of one are long, and a group may have any number.
        if (group.ofFaces.isEmpty() || group.materials[group.ofFaces.last()] != material) {
            auto known = placeOf.constFind(material);
            if (known == placeOf.constEnd()) {
                known = placeOf.insert(material, int(group.materials.size()));
                group.materials << material;
            }
            group.ofFaces << *known;
        } else {
            group.ofFaces << group.ofFaces.last();
        }
        group.faces << face;
        group.texcoords << uvs;
        faceLines << line;
    };
    auto startGroup = [&](const QString &groupName, bool byObject) {
        if (!groups.last().faces.isEmpty()) {
            groups.append(Group());
            placeOf.clear();
        }
        Group &group = groups.last();
        if (byObject || !group.namedByObject) {
            group.name = groupName;
            group.namedByObject = byObject;
        }
    };

    eachLine(data, [&](Span line, int number) {
        if (badVertex || badIndex)
            return;
        const QVector<Span> w = words(line);
        if (w.isEmpty())
            return;
        const Span &keyword = w[0];
        if (keyword == "v") {
            float x, y, z;
            if (w.size() < 4 || !parseFloat(w[1], &x) || !parseFloat(w[2], &y) || !parseFloat(w[3], &z)) {
                badVertex = number;
                return;
            }
            vertices << QVector3D(x, y, z);
        } else if (keyword == "vt") {
            // V may be left out, and is then 0.
            float u = 0, v = 0;
            if (w.size() < 2 || !parseFloat(w[1], &u) || (w.size() > 2 && !parseFloat(w[2], &v)))
                u = v = 0;
            texcoords << QVector2D(u, v);
        } else if (keyword == "f" || keyword == "fo") {
            QVector<int> face, uvs;
            face.reserve(w.size() - 1);
            for (qsizetype i = 1; i < w.size(); ++i) {
                // The position's number comes first, then the texture
                // coordinates' after a slash; the normal's, after another,
                // is Omablend's own business.
                Span index = w[i];
                int uv = -1;
                if (const char *slash = static_cast<const char *>(memchr(index.begin, '/', size_t(index.end - index.begin)))) {
                    Span second = index;
                    second.begin = slash + 1;
                    if (const char *next = static_cast<const char *>(memchr(second.begin, '/', size_t(second.end - second.begin))))
                        second.end = next;
                    index.end = slash;
                    long long at = 0;
                    if (second.begin < second.end && parse(second, &at) && at != 0) {
                        at = at < 0 ? texcoords.size() + at : at - 1;
                        if (at >= 0 && at <= INT_MAX)
                            uv = int(at);
                    }
                }
                long long value = 0;
                if (!parse(index, &value) || value == 0) {
                    badIndex = number;
                    return;
                }
                // Negative numbers count back from the last vertex so far;
                // positive ones are checked once the whole file is read.
                const long long resolved = value < 0 ? vertices.size() + value : value - 1;
                if (resolved < 0 || resolved > INT_MAX) {
                    badIndex = number;
                    return;
                }
                face << int(resolved);
                uvs << uv;
            }
            addFace(face, uvs, number);
        } else if (keyword == "o") {
            startGroup(rest(line, keyword), true);
        } else if (keyword == "g") {
            startGroup(rest(line, keyword), false);
        } else if (keyword == "usemtl") {
            material = rest(line, keyword);
        } else if (keyword == "mtllib") {
            for (qsizetype i = 1; i < w.size(); ++i)
                libraries << w[i].text();
        }
    });
    if (badVertex)
        return fail(SceneError::ImportBadVertex, {QString::number(badVertex)});
    if (badIndex)
        return fail(SceneError::ImportBadIndex, {QString::number(badIndex)});

    // Every face's corners must be vertices the file has.
    int line = 0;
    for (const Group &group : std::as_const(groups)) {
        for (const Face face : group.faces) {
            for (int corner : face) {
                if (corner >= vertices.size())
                    return fail(SceneError::ImportBadIndex, {QString::number(faceLines[line])});
            }
            ++line;
        }
    }

    QHash<QString, QColor> materials;
    QStringList listed;
    const QDir folder = info.absoluteDir();
    if (libraries.isEmpty())
        libraries << QFileInfo(mtlPathFor(path)).fileName();
    for (const QString &library : std::as_const(libraries)) {
        const QHash<QString, QColor> read = readMaterials(folder.filePath(library), limit, &listed);
        for (auto it = read.cbegin(); it != read.cend(); ++it)
            materials.insert(it.key(), it.value());
    }

    QHash<QString, int> listedAt;
    for (const QString &one : std::as_const(listed))
        if (!listedAt.contains(one))
            listedAt.insert(one, int(listedAt.size()));
    QStringList crowded;

    // Each object takes the vertices its faces use, in the file's order, so
    // a mesh written by Omablend comes back numbered as it was.
    QVector<int> local(vertices.size(), -1);
    for (const Group &group : std::as_const(groups)) {
        QVector<QVector<int>> faces;
        QVector<int> used, ofFaces;
        QVector<float> uvValues;
        bool hasUv = false;
        for (qsizetype f = 0; f < group.faces.size(); ++f) {
            // A corner repeated straight after itself adds nothing; one
            // repeated further on folds the face, which can't be drawn.
            QVector<int> face, uvs;
            for (qsizetype c = 0; c < group.faces[f].size(); ++c) {
                if (!face.isEmpty() && face.last() == group.faces[f][c])
                    continue;
                face << group.faces[f][c];
                uvs << group.texcoords[f][c];
            }
            while (face.size() > 1 && face.first() == face.last()) {
                face.removeLast();
                uvs.removeLast();
            }
            QVector<int> sorted = face;
            std::sort(sorted.begin(), sorted.end());
            if (face.size() < 3 || std::adjacent_find(sorted.cbegin(), sorted.cend()) != sorted.cend()) {
                ++result.droppedFaces;
                continue;
            }
            for (int corner : std::as_const(face)) {
                if (local[corner] < 0) {
                    local[corner] = 0;
                    used << corner;
                }
            }
            faces << face;
            ofFaces << group.ofFaces[f];
            for (int uv : std::as_const(uvs)) {
                const bool given = uv >= 0 && uv < texcoords.size();
                hasUv = hasUv || given;
                uvValues << (given ? texcoords[uv].x() : 0) << (given ? texcoords[uv].y() : 0);
            }
        }
        if (faces.isEmpty())
            continue;
        std::sort(used.begin(), used.end());
        SceneObject object;
        object.kind = importedKind;
        object.name = group.name.isEmpty() ? info.completeBaseName() : group.name;
        if (object.name.isEmpty())
            object.name = QStringLiteral("Mesh");
        QVector3D low = vertices[used.first()], high = low;
        for (qsizetype i = 0; i < used.size(); ++i) {
            local[used[i]] = int(i);
            const QVector3D &v = vertices[used[i]];
            low = QVector3D(std::min(low.x(), v.x()), std::min(low.y(), v.y()), std::min(low.z(), v.z()));
            high = QVector3D(std::max(high.x(), v.x()), std::max(high.y(), v.y()), std::max(high.z(), v.z()));
        }
        const QVector3D center = (low + high) / 2;
        object.position = center;
        object.mesh.vertices.reserve(used.size());
        for (int vertex : std::as_const(used))
            object.mesh.vertices << vertices[vertex] - center;
        for (QVector<int> &face : faces) {
            for (int &corner : face)
                corner = local[corner];
        }
        object.mesh.faces = faces;
        if (hasUv)
            object.mesh.attributes << Attribute{uvName, AttributeOn::Corner, AttributeType::Vector2, uvValues};
        for (int vertex : std::as_const(used))
            local[vertex] = -1;
        // The object's own is the one named as it is, as writeObj() has it, or
        // the first its faces use; its parts are in the library's order, and
        // after them those it doesn't have.
        QVector<int> order(group.materials.size()), placeIn(group.materials.size());
        std::iota(order.begin(), order.end(), 0);
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
            return listedAt.value(group.materials[a], INT_MAX) < listedAt.value(group.materials[b], INT_MAX);
        });
        QVector<ImportedLook> looks;
        for (const int at : std::as_const(order)) {
            placeIn[at] = int(looks.size());
            ImportedLook look;
            look.name = group.materials[at];
            look.color = materials.value(look.name, look.color);
            looks << look;
        }
        const qsizetype named = group.namedByObject ? group.materials.indexOf(group.name) : -1;
        const int own = placeIn[named >= 0 && ofFaces.contains(int(named)) ? int(named) : ofFaces.first()];
        for (int &at : ofFaces)
            at = placeIn[at];
        if (!wearLooks(&object, looks, ofFaces, own))
            crowded << object.name;
        result.objects << object;
    }
    if (!crowded.isEmpty())
        result.leftOut << crowdedObjects(crowded);
    if (result.objects.isEmpty())
        return fail(SceneError::ImportNoFaces);
    return result;
}

ObjImport readModel(const QString &path) {
    ObjImport result;
    if (isGltfPath(path)) {
        QStringList leftOut;
        readGltf(path, &result, nullptr, &leftOut);
        result.leftOut = leftOut;
        return result;
    }
    if (isFbxPath(path))
        return readFbx(path);
    result = readObj(path);
    const bool named = QFileInfo(path).suffix().compare("obj", Qt::CaseInsensitive) == 0;
    if (!named && !result.ok() && result.error.kind != SceneError::ReadFailed)
        result.error = {SceneError::ImportFormat, {QFileInfo(path).fileName()}};
    return result;
}
