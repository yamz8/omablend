#include "objimport.h"

#include "texcoords.h"
#include "usdimport.h"

#include "fbximport.h"
#include "gltfimport.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <algorithm>
#include <charconv>
#include <climits>
#include <cmath>
#include <cstring>
#include <numeric>
#include <optional>

#include "attributes.h"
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

// Where a comment starts in a line, or its end. A # inside a word is a part of
// it, as in the "Part_#2" that Blender writes for "Part #2".
const char *commentIn(const Span &line) {
    for (const char *p = line.begin; p < line.end; ++p)
        if (*p == '#' && (p == line.begin || isSpace(p[-1])))
            return p;
    return line.end;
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
        line.end = commentIn(line);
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

// An image a material names, and how it lies: a surface's coordinates times
// the scale, moved by the offset.
struct MapLine {
    QString name; // Empty for none.
    double scale[2] = {1, 1}, offset[2] = {0, 0};
    double strength = 1; // -bm, of a bump or normal map.
    bool clamped = false;

    bool liesLike(const MapLine &other) const {
        return std::equal(scale, scale + 2, other.scale) && std::equal(offset, offset + 2, other.offset);
    }
};

// A material as its .mtl has it, each number absent when the file has none.
struct MtlEntry {
    std::optional<Vector> color, glow, ambient, through;
    std::optional<float> opacity, roughness, metallic, ior, shininess, coat, coatRoughness, sheen;
    int illum = -1;
    MapLine colorMap, glowMap, normalMap, roughnessMap, metallicMap, opacityMap;
    bool isNormal = false; // The map was said to be of normals, not heights.
    bool cutout = false;
    QStringList otherMaps;
    // Who wrote it, which says what its numbers mean.
    bool blender = false, own = false;
    QDir folder;
};

// What follows a map's keyword: options, each with its numbers, then the name
// of the file, which may hold spaces.
MapLine mapLine(Span line, const QVector<Span> &w) {
    MapLine map;
    qsizetype at = 1;
    while (at + 1 < w.size() && *w[at].begin == '-') {
        const QByteArray option = QByteArray(w[at].begin, w[at].end - w[at].begin).toLower();
        ++at;
        if (option == "-o" || option == "-s" || option == "-t") {
            // One number to three, of which the first two are U and V.
            for (int i = 0; i < 3 && at + 1 < w.size(); ++i, ++at) {
                float value = 0;
                if (!parseFloat(w[at], &value))
                    break;
                if (i < 2 && option != "-t")
                    (option == "-o" ? map.offset : map.scale)[i] = value;
            }
            continue;
        }
        float value = 0;
        if (option == "-bm" && parseFloat(w[at], &value))
            map.strength = std::clamp(value, 0.0f, 100.0f);
        if (option == "-clamp")
            map.clamped = w[at] == "on";
        at += option == "-mm" ? 2 : 1;
    }
    if (at < w.size())
        map.name = Span{w[at].begin, line.end}.text();
    return map;
}

// The materials of an .mtl file by name, added to *entries, and in *order the
// names as they come. False for a file that can't be read, whose objects keep
// the default look.
bool readMaterials(const QString &path, qint64 limit, QStringList *order, QHash<QString, MtlEntry> *entries) {
    const QFileInfo info(path);
    QFile file(path);
    if (!info.isFile() || file.size() > limit || !file.open(QIODevice::ReadOnly))
        return false;
    const QByteArray data = file.read(limit);
    MtlEntry fresh;
    const QByteArray start = data.left(64);
    fresh.blender = start.startsWith("# Blender");
    fresh.own = start.startsWith("# Omablend");
    fresh.folder = info.absoluteDir();
    QString current;
    MtlEntry entry = fresh;
    const auto finish = [&] {
        if (!current.isEmpty())
            entries->insert(current, entry);
    };
    eachLine(data, [&](Span line, int) {
        const QVector<Span> w = words(line);
        if (w.isEmpty())
            return;
        const QByteArray keyword = QByteArray(w[0].begin, w[0].end - w[0].begin).toLower();
        const auto one = [&](std::optional<float> *into, qsizetype at = 1) {
            float value = 0;
            if (at > 0 && at < w.size() && parseFloat(w[at], &value))
                *into = value;
        };
        // A colour of one number is a grey.
        const auto three = [&](std::optional<Vector> *into) {
            Vector read{0, 0, 0};
            for (size_t i = 0; i < 3; ++i) {
                float value = 0;
                if (w.size() == 2 ? !parseFloat(w[1], &value) : (w.size() < 4 || !parseFloat(w[qsizetype(i) + 1], &value)))
                    return;
                read[i] = std::max(value, 0.0f);
            }
            *into = read;
        };
        if (keyword == "newmtl") {
            finish();
            current = rest(line, w[0]);
            *order << current;
            entry = fresh;
        } else if (keyword == "kd") {
            three(&entry.color);
        } else if (keyword == "ke") {
            three(&entry.glow);
        } else if (keyword == "ka") {
            three(&entry.ambient);
        } else if (keyword == "tf") {
            three(&entry.through);
        } else if (keyword == "d") {
            // "d -halo 0.5" has a word before the number.
            one(&entry.opacity, w.size() - 1);
        } else if (keyword == "tr") {
            // The other way round, and only where there is no d.
            std::optional<float> clear;
            one(&clear);
            if (clear && !entry.opacity)
                entry.opacity = 1 - *clear;
        } else if (keyword == "pr") {
            one(&entry.roughness);
        } else if (keyword == "pm") {
            one(&entry.metallic);
        } else if (keyword == "ps") {
            one(&entry.sheen);
        } else if (keyword == "pc") {
            one(&entry.coat);
        } else if (keyword == "pcr") {
            one(&entry.coatRoughness);
        } else if (keyword == "ni") {
            one(&entry.ior);
        } else if (keyword == "ns") {
            one(&entry.shininess);
        } else if (keyword == "illum") {
            std::optional<float> model;
            one(&model);
            entry.illum = model ? int(std::clamp(*model, 0.0f, 100.0f)) : -1;
        } else if (keyword == "map_kd") {
            entry.colorMap = mapLine(line, w);
        } else if (keyword == "map_ke") {
            entry.glowMap = mapLine(line, w);
        } else if (keyword == "map_pr") {
            entry.roughnessMap = mapLine(line, w);
        } else if (keyword == "map_bump" || keyword == "bump" || keyword == "map_kn" || keyword == "norm") {
            entry.normalMap = mapLine(line, w);
            entry.isNormal = keyword == "norm" || keyword == "map_kn";
        } else if (keyword == "map_pm") {
            entry.metallicMap = mapLine(line, w);
        } else if (keyword == "map_d") {
            entry.opacityMap = mapLine(line, w);
        } else if (keyword == "map_tr") {
            entry.cutout = true; // Some mean by white what is clear, and some what isn't.
        } else if (keyword.startsWith("map_") || keyword == "disp" || keyword == "decal" || keyword == "refl") {
            // An ambient image is most often the colour's own again.
            if (keyword != "map_ka")
                entry.otherMaps << QString::fromUtf8(w[0].begin, w[0].end - w[0].begin).left(20);
        }
    });
    finish();
    return true;
}

// A material as an object wears it, and how its image lies.
struct Worn {
    ImportedLook look;
    MapLine laying;
};

// The colour an entry's image is tinted with. Blender shows an image as it is,
// whatever colour is beside it, and a black one is there from programs that do
// the same; from this one it is black.
Vector tintOf(const MtlEntry &entry, const Vector &color) {
    return entry.blender || !entry.color || (!entry.own && std::max({color[0], color[1], color[2]}) <= 0) ? Vector{1, 1, 1} : color;
}

// Whether it glows with its colour's image, and in the colour that tints it.
bool glowsAsColored(const MtlEntry &entry) {
    if (entry.glowMap.name != entry.colorMap.name)
        return false;
    Vector color = entry.color.value_or(Vector{1, 1, 1});
    for (double &part : color)
        part = std::min(part, 1.0);
    return isGlowOf(entry.glow.value_or(Vector{1, 1, 1}), tintOf(entry, color));
}

// Makes looks of the .mtl's entries, with the images beside it.
class MtlLooks {
public:
    MtlLooks(QHash<QString, MtlEntry> entries, qint64 limit) : m_entries(std::move(entries)), m_limit(limit) {}
    const Worn &worn(const QString &name);

    ImageStore images;
    QStringList textures; // Those that can't be read.
    QStringList maps;     // Kinds there is no place for.
    bool cutouts = false, layings = false;

private:
    bool bytesOf(const MapLine &map, const MtlEntry &entry, QByteArray *out);
    void readTextures(const MtlEntry &entry, Worn *worn);
    void gone(const QString &name, const QString &why) {
        noteTexture(&textures, QString(name).replace('\\', '/').section('/', -1).left(60) + " (" + why + ")");
    }

    QHash<QString, MtlEntry> m_entries;
    qint64 m_limit, m_bytes = 0;
    QHash<QString, Worn> m_worn;
    QHash<QString, QByteArray> m_files; // By path.
};

// Only an image beside the .mtl, or in a folder below it, as readFbx() has it:
// a file from elsewhere may not name the user's other files.
bool MtlLooks::bytesOf(const MapLine &map, const MtlEntry &entry, QByteArray *out) {
    const QString clean = QDir::cleanPath(QString(map.name).replace('\\', '/')), last = clean.section('/', -1);
    if (map.name.contains(QChar(0)) || last.isEmpty() || last == "." || last == "..") {
        gone(map.name, "it names no file");
        return false;
    }
    const bool outside = clean.startsWith('/') || clean.section('/', 0, 0).contains(':') || clean.startsWith("../");
    QStringList places;
    if (!outside)
        places << clean;
    if (!last.contains(':'))
        places << last << "textures/" + last;
    for (const QString &place : std::as_const(places)) {
        const QString path = entry.folder.filePath(place);
        if (const auto found = m_files.constFind(path); found != m_files.constEnd()) {
            *out = *found;
            return true;
        }
        const QFileInfo info(path);
        // Something that isn't a plain file might never end.
        if (!info.isFile())
            continue;
        QFile file(path);
        if (info.size() > m_limit - m_bytes || !file.open(QIODevice::ReadOnly)) {
            gone(map.name, info.size() > m_limit - m_bytes ? "it is too large" : "it can't be read");
            return false;
        }
        *out = file.read(m_limit - m_bytes);
        m_bytes += out->size();
        m_files.insert(path, *out);
        return true;
    }
    gone(map.name, outside ? "it isn't in this file's folder" : "it is missing");
    return false;
}

void MtlLooks::readTextures(const MtlEntry &entry, Worn *worn) {
    SceneTexture texture;
    bool laid = false;
    // One image is laid like another, or not at all.
    const auto read = [&](const MapLine &map, QByteArray *bytes) {
        if (map.name.isEmpty() || !bytesOf(map, entry, bytes))
            return false;
        if (laid && !map.liesLike(worn->laying)) {
            layings = true;
            return false;
        }
        return true;
    };
    const auto lay = [&](const MapLine &map, const QString &mark, const QString &why) {
        if (mark.isEmpty()) {
            gone(map.name, why);
        } else if (!laid) {
            worn->laying = map;
            laid = true;
        }
        return mark;
    };
    const auto nameOf = [](const MapLine &map) { return QString(map.name).replace('\\', '/').section('/', -1); };
    QByteArray bytes;
    QString why;
    if (read(entry.colorMap, &bytes))
        texture.image = lay(entry.colorMap, images.add(nameOf(entry.colorMap), bytes, &why), why);
    if (read(entry.roughnessMap, &bytes))
        texture.roughness = lay(entry.roughnessMap, images.add(nameOf(entry.roughnessMap), bytes, &why), why);
    if (entry.normalMap.strength > 0 && read(entry.normalMap, &bytes)) {
        const bool sure = entry.isNormal || entry.own || entry.blender;
        const bool changed = std::abs(entry.normalMap.strength - 1) >= 0.01;
        const QImage pixels = sure && !changed ? QImage() : images.pixels(bytes, &why);
        if (sure && !changed)
            texture.normal = lay(entry.normalMap, images.add(nameOf(entry.normalMap), bytes, &why), why);
        else if (pixels.isNull())
            gone(entry.normalMap.name, why);
        else if (!sure && !looksLikeNormals(pixels))
            noteTexture(&maps, "bump"); // A map of heights.
        else if (!changed)
            texture.normal = lay(entry.normalMap, images.add(nameOf(entry.normalMap), bytes, &why), why);
        else // There is no strength to set here, so it is put into the map.
            texture.normal = lay(entry.normalMap, images.add(nameOf(entry.normalMap).section('.', 0, 0) + "-normal", strengthened(pixels, entry.normalMap.strength), &why), why);
    }
    if (read(entry.metallicMap, &bytes))
        texture.metallic = lay(entry.metallicMap, images.add(nameOf(entry.metallicMap), bytes, &why), why);
    if (read(entry.opacityMap, &bytes)) {
        // Of an image with an alpha it is that, as Blender has it, and most often
        // the colour's own; of a grey one, the grey.
        const QImage pixels = images.pixels(bytes, &why);
        const bool own = entry.opacityMap.name == entry.colorMap.name && !texture.image.isEmpty();
        const bool alpha = own || alphaOf(pixels, false) != TextureAlpha::Unsaid;
        texture.alpha = alphaOf(pixels, !alpha);
        if (pixels.isNull())
            gone(entry.opacityMap.name, why);
        else if (texture.alpha != TextureAlpha::Unsaid && !own)
            texture.opacity = lay(entry.opacityMap, images.add(alpha ? nameOfChannel(nameOf(entry.opacityMap), "opacity") : nameOf(entry.opacityMap),
                                                               greyOf(pixels, alpha ? 3 : 0), &why), why);
        if (!own && texture.opacity.isEmpty())
            texture.alpha = TextureAlpha::Unsaid;
    }
    cutouts = cutouts || (entry.cutout && entry.opacityMap.name.isEmpty());
    if (!glowsAsColored(entry) && read(entry.glowMap, &bytes)) {
        const Vector glow = entry.glow.value_or(Vector{1, 1, 1});
        texture.emission = glowImage(&images, nameOf(entry.glowMap), bytes, glow, &worn->look.material.emission, &why);
        if (!texture.emission.isEmpty() || !why.isEmpty())
            lay(entry.glowMap, texture.emission, why);
    }
    if (texture.isSet())
        worn->look.material.texture = texture;
    for (const QString &kind : entry.otherMaps)
        noteTexture(&maps, kind);
}

const Worn &MtlLooks::worn(const QString &name) {
    if (const auto found = m_worn.constFind(name); found != m_worn.constEnd())
        return *found;
    Worn made;
    made.look.name = name;
    const auto known = m_entries.constFind(name);
    if (known == m_entries.constEnd())
        return *m_worn.insert(name, made);
    const MtlEntry &entry = *known;
    const auto unit = [](float value) { return std::clamp(value, 0.0f, 1.0f); };
    readTextures(entry, &made);
    SurfaceMaterial &material = made.look.material;
    const bool imaged = material.texture.isSet() && !entry.colorMap.name.isEmpty();

    // Blender's numbers are linear light; ours, and what most others write, are
    // the colour as it is shown.
    const QColor plain = made.look.color;
    Vector color = entry.color.value_or(Vector{plain.redF(), plain.greenF(), plain.blueF()});
    for (double &part : color)
        part = std::min(part, 1.0);
    if (imaged)
        color = tintOf(entry, color);
    const Vector given = color;
    // One with an image of what glows has its glow by now.
    const bool glowsAlike = entry.glowMap.name.isEmpty() || (imaged && glowsAsColored(entry));
    if (glowsAlike) {
        const Vector full = entry.glowMap.name.isEmpty() ? Vector{0, 0, 0} : Vector{1, 1, 1};
        const Vector glow = entry.glow.value_or(full);
        takeGlow(glow, &color, &material);
        material.emission = std::min(material.emission, SurfaceMaterial::maxEmission);
        // A glow of another colour would tint the image too.
        if (imaged)
            color = given;
    }
    const float alpha = unit(entry.opacity.value_or(1));
    if (entry.color || imaged || material.emission > 0) {
        if (entry.blender)
            made.look.color = colorOf(color, alpha);
        else
            made.look.color = QColor::fromRgb(qRound(color[0] * 255), qRound(color[1] * 255), qRound(color[2] * 255), qRound(alpha * 255));
    } else {
        made.look.color.setAlpha(qRound(alpha * 255));
    }

    // Older files say how sharp a highlight is, up to 1000, which is taken as
    // Blender takes it.
    if (entry.roughness)
        material.roughness = unit(*entry.roughness);
    else if (entry.shininess)
        material.roughness = 1 - std::sqrt(std::clamp(*entry.shininess, 0.0f, 1000.0f) / 1000);
    // Blender doesn't mean the number beside an image of it.
    if (!material.texture.roughness.isEmpty() && (entry.blender || !entry.roughness || *entry.roughness <= 0))
        material.roughness = 1;
    if (!material.texture.metallic.isEmpty() && (entry.blender || !entry.metallic || *entry.metallic <= 0))
        material.metallic = 1;
    else if (entry.metallic)
        material.metallic = unit(*entry.metallic);
    else if (entry.blender && entry.illum == 3 && entry.ambient)
        material.metallic = unit(float((*entry.ambient)[0]));
    // Many files say 1 of what isn't glass at all, which would have no glint.
    if (entry.ior && *entry.ior > 1)
        material.ior = std::min(*entry.ior, SurfaceMaterial::maxIor);
    // Other programs write a Tf of 1 for what is as solid as can be.
    if (entry.through && (entry.blender || entry.own))
        material.transmission = unit(float(((*entry.through)[0] + (*entry.through)[1] + (*entry.through)[2]) / 3));
    // Blender's coat goes to 4, and so does ours, to come in whole there.
    if (entry.coat && *entry.coat > 0) {
        material.layers.clearcoat = unit(entry.blender || entry.own ? *entry.coat / 4 : *entry.coat);
        material.layers.clearcoatRoughness = unit(entry.coatRoughness.value_or(0));
    }
    if (entry.sheen)
        material.layers.sheen = unit(*entry.sheen);
    return *m_worn.insert(name, made);
}

// What `s` has said so far. Unstated until the first one; off shares with none.
struct Smooth {
    bool stated = false;
    QVector<int> groups; // Sorted. Empty, once stated, is off.
};

bool sharesGroup(const QVector<int> &a, const QVector<int> &b) {
    for (qsizetype i = 0, j = 0; i < a.size() && j < b.size();)
        if (a[i] == b[j])
            return true;
        else if (a[i] < b[j])
            ++i;
        else
            ++j;
    return false;
}

// A number is itself, not a mask of bits: group 3 does not share with group 1.
// Several on one line are a set. `off`, `0`, or anything that isn't a group
// makes the whole line off, which shares with nobody, including another off.
Smooth smoothOf(const QVector<Span> &w) {
    Smooth off{true, {}};
    if (w.size() < 2)
        return off;
    QVector<int> groups;
    for (qsizetype i = 1; i < w.size(); ++i) {
        long long value = 0;
        if (w[i] == "off" || !parse(w[i], &value) || value <= 0 || value > INT_MAX)
            return off;
        groups << int(value);
    }
    std::sort(groups.begin(), groups.end());
    groups.erase(std::unique(groups.begin(), groups.end()), groups.end());
    return {true, groups};
}

// Edges between groups are sharp, as an FBX's smoothing groups are (smoothingOf()):
// two faces share the edge where their sets overlap, and a border is not sharp.
// A face that names no group, as `s off` does, shares with nobody. Where none of
// them names one, that is flat. Where they do, it is smooth, and an edge they
// don't share is marked, even when that is every edge they meet on: group 1
// against group 3 is a mark, not a flat object.
void shadeByGroups(SceneObject *object, const QVector<QVector<int>> &groups) {
    const bool named = std::any_of(groups.cbegin(), groups.cend(), [](const QVector<int> &set) { return !set.isEmpty(); });
    if (!named) {
        shadeBy(object, {Shading::Flat, {}});
        return;
    }
    const PolyMesh &mesh = object->mesh;
    const QVector<MeshEdge> edges = meshEdges(mesh);
    QVector<float> sharp(edges.size(), 1);
    QVector<int> before(edges.size(), -1), sides(edges.size(), 0);
    for (qsizetype f = 0; f < mesh.faces.size(); ++f) {
        const Face face = mesh.faces[f];
        for (qsizetype c = 0; c < face.size(); ++c) {
            const qsizetype at = edgeNumber(edges, makeEdge(face[c], face[(c + 1) % face.size()]));
            if (at < 0)
                continue;
            ++sides[at];
            const int other = before[at];
            before[at] = int(f);
            if (other >= 0 && sharesGroup(groups.at(f), groups.at(other)))
                sharp[at] = 0;
        }
    }
    qsizetype marked = 0;
    for (qsizetype e = 0; e < edges.size(); ++e) {
        if (sides[e] < 2)
            sharp[e] = 0;
        marked += sharp[e] != 0;
    }
    shadeBy(object, {Shading::Smooth, marked > 0 ? sharp : QVector<float>{}});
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
    // The same for their normals, or nothing for a face given none.
    QVector<QVector<int>> normals;
    // Each face's smoothing groups, parallel to faces. stated is false for one
    // that came before any `s`.
    QVector<QVector<int>> groups;
    QVector<char> stated;
};
} // namespace

ObjImport readObj(const QString &path, qint64 limit) {
    ObjImport result;
    const QFileInfo info(path);
    const QString name = info.fileName().isEmpty() ? path : info.fileName();
    result.file = name;
    auto fail = [&](SceneError::Kind kind, const QStringList &args = {}) {
        result.objects.clear();
        result.images.clear();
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
    QVector<QVector3D> normals;
    QVector<Group> groups(1);
    QVector<int> faceLines; // The line of each face in the file, for errors.
    QStringList libraries;
    QString material;
    Smooth smoothing; // `s` holds until the next one, across objects as well as faces.
    QHash<QString, int> placeOf; // Among the materials of the last group.
    int badVertex = 0, badIndex = 0;
    bool lines = false, curves = false, colors = false;

    auto addFace = [&](const QVector<int> &face, const QVector<int> &uvs, const QVector<int> &ways, int line) {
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
        group.normals << ways;
        group.groups << smoothing.groups;
        group.stated << char(smoothing.stated);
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
            colors = colors || w.size() >= 7;
        } else if (keyword == "vt") {
            // V may be left out, and is then 0.
            float u = 0, v = 0;
            if (w.size() < 2 || !parseFloat(w[1], &u) || (w.size() > 2 && !parseFloat(w[2], &v)))
                u = v = 0;
            texcoords << QVector2D(u, v);
        } else if (keyword == "vn") {
            float x = 0, y = 0, z = 0;
            if (w.size() < 4 || !parseFloat(w[1], &x) || !parseFloat(w[2], &y) || !parseFloat(w[3], &z))
                x = y = z = 0;
            normals << fileNormal(double(x), double(y), double(z));
        } else if (keyword == "f" || keyword == "fo") {
            QVector<int> face, uvs, ways;
            face.reserve(w.size() - 1);
            for (qsizetype i = 1; i < w.size(); ++i) {
                // The position's number comes first, then the texture
                // coordinates' after a slash, and the normal's after another.
                Span index = w[i];
                int uv = -1, way = -1;
                if (const char *slash = static_cast<const char *>(memchr(index.begin, '/', size_t(index.end - index.begin)))) {
                    Span second = index;
                    second.begin = slash + 1;
                    if (const char *next = static_cast<const char *>(memchr(second.begin, '/', size_t(second.end - second.begin)))) {
                        const Span third{next + 1, second.end};
                        second.end = next;
                        if (long long at = 0; third.begin < third.end && parse(third, &at) && at != 0) {
                            at = at < 0 ? normals.size() + at : at - 1;
                            if (at >= 0 && at <= INT_MAX)
                                way = int(at);
                        }
                    }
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
                ways << way;
            }
            if (std::all_of(ways.cbegin(), ways.cend(), [](int way) { return way < 0; }))
                ways.clear();
            addFace(face, uvs, ways, number);
        } else if (keyword == "o") {
            startGroup(rest(line, keyword), true);
        } else if (keyword == "g") {
            startGroup(rest(line, keyword), false);
        } else if (keyword == "usemtl") {
            material = rest(line, keyword);
        } else if (keyword == "s") {
            smoothing = smoothOf(w);
        } else if (keyword == "mtllib") {
            // One name with spaces, as Blender writes it, or several names.
            const QString whole = rest(line, keyword);
            if (w.size() > 2 && !QFileInfo(info.absoluteDir().filePath(whole)).isFile())
                for (qsizetype i = 1; i < w.size(); ++i)
                    libraries << w[i].text();
            else
                libraries << whole;
        } else if (keyword == "l" || keyword == "p") {
            lines = true;
        } else if (keyword == "curv" || keyword == "curv2" || keyword == "surf") {
            curves = true;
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

    QHash<QString, MtlEntry> entries;
    QStringList listed, unread;
    const QDir folder = info.absoluteDir();
    const bool named = !libraries.isEmpty();
    if (!named)
        libraries << QFileInfo(mtlPathFor(path)).fileName();
    for (const QString &library : std::as_const(libraries)) {
        // Beside the file or below it, as its images are. One that names a
        // place on another computer is looked for beside it by its name.
        QString clean = QDir::cleanPath(QString(library).replace('\\', '/'));
        if (clean.startsWith('/') || clean.section('/', 0, 0).contains(':') || clean == ".." || clean.startsWith("../"))
            clean = clean.section('/', -1);
        if (!readMaterials(folder.filePath(clean), limit, &listed, &entries) && named)
            noteTexture(&unread, library.left(60));
    }
    MtlLooks looksOf(std::move(entries), limit);
    bool edges = false, unlaid = false;

    QHash<QString, int> listedAt;
    for (const QString &one : std::as_const(listed))
        if (!listedAt.contains(one))
            listedAt.insert(one, int(listedAt.size()));
    QStringList crowded, shadedNear;

    // Each object takes the vertices its faces use, in the file's order, so
    // a mesh written by Omablend comes back numbered as it was.
    QVector<int> local(vertices.size(), -1);
    for (const Group &group : std::as_const(groups)) {
        QVector<QVector<int>> faces;
        QVector<int> used, ofFaces;
        QVector<float> uvValues;
        bool hasUv = false, hasNormals = false, stated = false;
        QVector<QVector3D> cornerNormals;
        QVector<QVector<int>> keptGroups;
        for (qsizetype f = 0; f < group.faces.size(); ++f) {
            // A corner repeated straight after itself adds nothing; one
            // repeated further on folds the face, which can't be drawn.
            QVector<int> face, uvs, ways;
            for (qsizetype c = 0; c < group.faces[f].size(); ++c) {
                if (!face.isEmpty() && face.last() == group.faces[f][c])
                    continue;
                face << group.faces[f][c];
                uvs << group.texcoords[f][c];
                ways << (group.normals[f].isEmpty() ? -1 : group.normals[f][c]);
            }
            while (face.size() > 1 && face.first() == face.last()) {
                face.removeLast();
                uvs.removeLast();
                ways.removeLast();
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
            keptGroups << group.groups.at(f);
            stated = stated || group.stated.at(f);
            for (int way : std::as_const(ways)) {
                cornerNormals << (way >= 0 && way < normals.size() ? normals[way] : QVector3D());
                hasNormals = hasNormals || !cornerNormals.last().isNull();
            }
            const Worn &worn = looksOf.worn(group.materials[group.ofFaces[f]]);
            const bool imaged = worn.look.material.texture.isSet();
            for (int uv : std::as_const(uvs)) {
                const bool given = uv >= 0 && uv < texcoords.size();
                hasUv = hasUv || given;
                unlaid = unlaid || (imaged && !given);
                float u = given ? texcoords[uv].x() : 0, v = given ? texcoords[uv].y() : 0;
                if (imaged && given) {
                    const MapLine &laying = worn.laying;
                    u = float(u * laying.scale[0] + laying.offset[0]);
                    v = float(v * laying.scale[1] + laying.offset[1]);
                    const auto beyond = [](float at) { return at < -0.001f || at > 1.001f; };
                    edges = edges || (laying.clamped && (beyond(u) || beyond(v)));
                }
                uvValues << u << v;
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
            looks << looksOf.worn(group.materials[at]).look;
        }
        const qsizetype named = group.namedByObject ? group.materials.indexOf(group.name) : -1;
        const int own = placeIn[named >= 0 && ofFaces.contains(int(named)) ? int(named) : ofFaces.first()];
        for (int &at : ofFaces)
            at = placeIn[at];
        if (!wearLooks(&object, looks, ofFaces, own))
            crowded << object.name;
        // Normals win where any corner has one. Groups are what is left when it
        // has none, and a file that never says `s` stays auto.
        if (hasNormals) {
            const ShadingFound found = shadingBy(object.mesh, cornerNormals, plainShadings());
            shadeBy(&object, found);
            if (!found.near)
                shadedNear << object.name;
        } else if (stated) {
            shadeByGroups(&object, keptGroups);
        }
        result.objects << object;
    }
    result.images = looksOf.images.images;
    if (lines)
        result.leftOut << "Points and lines were left out.";
    if (curves)
        result.leftOut << "Curves and surfaces were left out; turn them into meshes before exporting to bring them in.";
    if (!unread.isEmpty())
        result.leftOut << QString("The materials are in a file that can't be read beside this one, so they were left out: %1.").arg(unread.join(", "));
    if (!looksOf.textures.isEmpty())
        result.leftOut << unreadTextures(looksOf.textures);
    if (!looksOf.maps.isEmpty())
        result.leftOut << QString("Images for what Omablend has no map of were left out: %1.").arg(looksOf.maps.join(", "));
    if (!crowded.isEmpty())
        result.leftOut << crowdedObjects(crowded);
    if (!shadedNear.isEmpty())
        result.leftOut << nearestShading(shadedNear);
    if (looksOf.cutouts)
        result.leftOut << "Images of what is see-through that say it by map_Tr were left out; those surfaces are solid.";
    if (looksOf.layings)
        result.leftOut << "Images laid differently from their surface's first one were left out.";
    if (unlaid)
        result.leftOut << "Some surfaces with images have no texture coordinates, and their images may not lie as they should.";
    if (edges)
        result.leftOut << "Images that shouldn't repeat do, where a surface reaches past their edge.";
    if (colors)
        result.leftOut << "Vertex colours were left out.";
    if (result.objects.isEmpty())
        return fail(SceneError::ImportNoFaces);
    return result;
}

static ObjImport readWhole(const QString &path) {
    ObjImport result;
    if (isGltfPath(path)) {
        QStringList leftOut;
        readGltf(path, &result, nullptr, &leftOut);
        result.leftOut = leftOut;
        return result;
    }
    if (isFbxPath(path))
        return readFbx(path);
    if (isUsdPath(path))
        return readUsd(path);
    result = readObj(path);
    const bool named = QFileInfo(path).suffix().compare("obj", Qt::CaseInsensitive) == 0;
    if (!named && !result.ok() && result.error.kind != SceneError::ReadFailed)
        result.error = {SceneError::ImportFormat, {QFileInfo(path).fileName()}};
    return result;
}

ObjImport readModel(const QString &path) {
    ObjImport result = readWhole(path);
    cutNames(&result);
    return result;
}
