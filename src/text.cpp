#include "text.h"

#include <QFile>
#include <QFontDatabase>
#include <QGlyphRun>
#include <QGuiApplication>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QPainterPath>
#include <QPolygonF>
#include <QRawFont>
#include <QTextLayout>

#include <QMutex>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <memory>

#include "attributes.h"
#include "meshes.h"
#include "meshshape.h"

namespace {
// The letters are laid out this many units to the size, fine enough that
// nothing the font says is lost.
constexpr int unitsPerSize = 2048;

double shortest(float value) {
    char buffer[32];
    const auto result = std::to_chars(buffer, buffer + sizeof buffer, value);
    return QByteArray(buffer, result.ptr - buffer).toDouble();
}

// The family of the font that is part of the program.
QString ownFamily() {
    static const QString family = [] {
        QString name;
        for (const char *file : {":/fonts/LiberationSans-Regular.ttf", ":/fonts/LiberationSans-Bold.ttf"}) {
            const int id = QFontDatabase::addApplicationFont(file);
            if (name.isEmpty())
                name = QFontDatabase::applicationFontFamilies(id).value(0);
        }
        return name;
    }();
    return family;
}

bool isInstalled(const QString &family) {
    return QFontDatabase::families().contains(family, Qt::CaseInsensitive);
}

QFont fontOf(const Text &text) {
    const QString own = ownFamily();
    QFont font(text.font.isEmpty() || !isInstalled(text.font) ? own : text.font);
    font.setPixelSize(unitsPerSize);
    font.setHintingPreference(QFont::PreferNoHinting);
    font.setBold(text.bold);
    font.setItalic(text.italic);
    if (text.letterSpacing != 0) {
        font.setLetterSpacing(QFont::AbsoluteSpacing, text.letterSpacing * unitsPerSize);
        // Letters that are drawn as one can't be spread.
        font.setStyleStrategy(QFont::PreferDefault);
    }
    return font;
}

// The letters in their places, X right and Y down, the first line on y = 0.
struct Placed {
    QRawFont font;
    quint32 glyph;
    QPointF at;
    // Which letter of the string it draws, or helps to, as an accent does;
    // and its word and its line, from 1.
    qsizetype letter;
    int word, line;
};
QVector<Placed> laidOut(const Text &text) {
    QVector<Placed> placed;
    const QFont font = fontOf(text);
    QTextOption option;
    option.setWrapMode(text.width > 0 ? QTextOption::WordWrap : QTextOption::NoWrap);
    const double wide = text.width / text.size * unitsPerSize;
    double baseline = 0;
    bool first = true;
    qsizetype before = 0; // Letters in the paragraphs before this one.
    int words = 0, lines = 0;
    for (const QString &paragraph : text.string.split('\n')) {
        QVector<int> wordAt(paragraph.size());
        for (qsizetype i = 0; i < paragraph.size(); ++i) {
            words += !paragraph[i].isSpace() && (i == 0 || paragraph[i - 1].isSpace());
            wordAt[i] = words;
        }
        QTextLayout layout(paragraph, font);
        layout.setTextOption(option);
        layout.beginLayout();
        for (QTextLine line = layout.createLine(); line.isValid(); line = layout.createLine()) {
            line.setLineWidth(text.width > 0 ? wide : 1e7);
            if (!first)
                baseline += line.height() * text.lineSpacing;
            first = false;
            ++lines;
            const double across = line.naturalTextWidth();
            const double left = text.align == Text::Left ? 0 : text.align == Text::Center ? -across / 2 : -across;
            // A line that reads from right to left starts at the far side.
            const double start = line.naturalTextRect().left();
            for (const QGlyphRun &run : line.glyphRuns(-1, -1, QTextLayout::RetrieveGlyphIndexes | QTextLayout::RetrieveGlyphPositions | QTextLayout::RetrieveStringIndexes)) {
                const QList<qsizetype> from = run.stringIndexes();
                const QList<quint32> glyphs = run.glyphIndexes();
                const QList<QPointF> places = run.positions();
                for (qsizetype i = 0; i < glyphs.size() && i < places.size(); ++i) {
                    const qsizetype letter = from.value(i);
                    placed.append({run.rawFont(), glyphs[i],
                                   {places[i].x() - start + left, places[i].y() - (line.y() + line.ascent()) + baseline},
                                   before + letter, wordAt.value(letter), lines});
                }
            }
        }
        layout.endLayout();
        before += paragraph.size() + 1;
    }
    return placed;
}

// An outline with every bend cut into so many straight pieces.
QPainterPath straightened(const QPainterPath &path, int steps) {
    QPainterPath straight;
    straight.setFillRule(Qt::WindingFill);
    for (int i = 0; i < path.elementCount(); ++i) {
        const QPainterPath::Element element = path.elementAt(i);
        if (element.isMoveTo()) {
            straight.closeSubpath();
            straight.moveTo(element);
        } else if (element.isLineTo()) {
            straight.lineTo(element);
        } else if (i + 2 < path.elementCount()) {
            const QPointF a = path.elementAt(i - 1), b = element, c = path.elementAt(i + 1), d = path.elementAt(i + 2);
            for (int step = 1; step <= steps; ++step) {
                const double t = double(step) / steps, s = 1 - t;
                straight.lineTo(step == steps ? d : a * (s * s * s) + b * (3 * s * s * t) + c * (3 * s * t * t) + d * (t * t * t));
            }
            i += 2;
        }
    }
    straight.closeSubpath();
    return straight;
}

// The outlines of a letter, none crossing another, Y up and one to the size.
QVector<QVector<QPointF>> outlinesOf(const QPainterPath &path, int steps) {
    QVector<QVector<QPointF>> outlines;
    // Many fonts draw a letter as parts that overlap, which are one here.
    for (const QPolygonF &polygon : straightened(path, steps).simplified().toSubpathPolygons()) {
        QVector<QPointF> outline;
        for (const QPointF &point : polygon) {
            const QPointF at(point.x() / unitsPerSize, -point.y() / unitsPerSize);
            if (outline.isEmpty() || (at - outline.last()).manhattanLength() > 1e-5)
                outline << at;
        }
        while (outline.size() > 1 && (outline.first() - outline.last()).manhattanLength() <= 1e-5)
            outline.removeLast();
        if (outline.size() >= 3)
            outlines << outline;
    }
    return outlines;
}

// A letter made solid, one to the size and `depth` thick. Its parts are
// apart, or one within a hole of another, as in an encircled letter.
PolyMesh letterMesh(const QPainterPath &path, int steps, float depth, bool *whole = nullptr) {
    const QVector<QVector<QPointF>> outlines = outlinesOf(path, steps);
    const auto isIn = [&](qsizetype inner, qsizetype outer) {
        return inner != outer && QPolygonF(outlines[outer]).containsPoint(outlines[inner].first(), Qt::OddEvenFill);
    };
    QVector<int> within(outlines.size(), 0);
    for (qsizetype i = 0; i < outlines.size(); ++i)
        for (qsizetype j = 0; j < outlines.size(); ++j)
            within[i] += isIn(i, j);
    PolyMesh mesh;
    for (qsizetype i = 0; i < outlines.size(); ++i) {
        if (within[i] % 2 != 0)
            continue;
        QVector<QVector<QPointF>> holes;
        for (qsizetype j = 0; j < outlines.size(); ++j)
            if (within[j] == within[i] + 1 && isIn(j, i))
                holes << outlines[j];
        const PolyMesh part = extrudeProfile(outlines[i], holes, depth).mesh;
        if (part.isEmpty() && whole)
            *whole = false;
        const int before = int(mesh.vertices.size());
        mesh.vertices += part.vertices;
        for (const Face face : part.faces) {
            QVector<int> corners;
            for (int corner : face)
                corners << corner + before;
            mesh.faces << corners;
        }
    }
    return mesh;
}

// A letter built once, for every text that draws it. Keyed by the font and
// how finely it is cut, not by where it stands.
struct GlyphKey {
    QString family, styleName; // Condensed and wide are the same family, and told by the style's name.
    int weight = 0, style = 0, steps = 0;
    quint32 glyph = 0;
    quint32 depth = 0;
    bool operator==(const GlyphKey &other) const {
        return glyph == other.glyph && steps == other.steps && depth == other.depth && weight == other.weight && style == other.style
            && family == other.family && styleName == other.styleName;
    }
};
GlyphKey glyphKey(const QRawFont &font, quint32 glyph, int steps, float depth) {
    GlyphKey key;
    key.family = font.familyName();
    key.styleName = font.styleName();
    key.weight = int(font.weight());
    key.style = int(font.style());
    key.steps = steps;
    key.glyph = glyph;
    std::memcpy(&key.depth, &depth, sizeof key.depth);
    return key;
}
size_t qHash(const GlyphKey &key, size_t seed = 0) {
    return qHashMulti(seed, key.family, key.styleName, key.weight, key.style, key.steps, key.glyph, key.depth);
}

QMutex glyphLock;
QHash<GlyphKey, PolyMesh> glyphCache;

// A letter scaled to a text's size, shared by every text that draws that letter
// at that size. The points are what an instance is translated from, so two
// texts of different words still hold one 'e' once.
struct ScaledGlyph {
    GlyphKey key;
    quint32 size = 0;
    bool operator==(const ScaledGlyph &other) const { return size == other.size && key == other.key; }
};
size_t qHash(const ScaledGlyph &key, size_t seed = 0) { return qHash(key.key, ::qHash(key.size, seed)); }
QHash<ScaledGlyph, QVector<QVector3D>> scaledGlyphs;

QVector<QVector3D> scaledVertices(const GlyphKey &key, const QVector<QVector3D> &vertices, float size) {
    ScaledGlyph scaled;
    scaled.key = key;
    std::memcpy(&scaled.size, &size, sizeof scaled.size);
    QVector<QVector3D> made;
    {
        const QMutexLocker lock(&glyphLock);
        const auto found = scaledGlyphs.constFind(scaled);
        if (found != scaledGlyphs.constEnd())
            return *found;
    }
    made.reserve(vertices.size());
    for (const QVector3D &vertex : vertices)
        made << vertex * size;
    const QMutexLocker lock(&glyphLock);
    const auto found = scaledGlyphs.constFind(scaled);
    if (found != scaledGlyphs.constEnd())
        return *found;
    if (scaledGlyphs.size() > 4096)
        scaledGlyphs.clear();
    return *scaledGlyphs.insert(scaled, made);
}

PolyMesh cachedGlyph(const QRawFont &font, quint32 glyph, int steps, float depth) {
    const GlyphKey key = glyphKey(font, glyph, steps, depth);
    {
        const QMutexLocker lock(&glyphLock);
        const auto found = glyphCache.constFind(key);
        if (found != glyphCache.constEnd())
            return *found;
    }
    PolyMesh mesh = letterMesh(font.pathForGlyph(glyph), steps, depth);
    const QMutexLocker lock(&glyphLock);
    // A few thousand distinct letters, and no more: a scene that uses every
    // glyph of a font still fits, and an old one makes room.
    if (glyphCache.size() > 4096)
        glyphCache.clear();
    return *glyphCache.insert(key, mesh);
}

// Below this a text is drawn whole: finding it costs more than making it
// again, and the points are few.
constexpr qsizetype longTextPoints = 8000;
// Points of whole texts kept so a scene can draw them as letters. A long sign
// is well under a couple of million points, so this holds the ones a scene is
// showing — several dozen long texts — and an older one is dropped whole once
// the newer ones fill it. The one just drawn is kept even past the limit, so
// a single sign is never thrown out before it is shown. A test may state a
// smaller limit in OMABLEND_HELD_TEXT_POINTS.
constexpr qsizetype heldTextVertices = 80000000;

qsizetype heldPointLimit() {
    bool ok = false;
    const int given = qEnvironmentVariableIntValue("OMABLEND_HELD_TEXT_POINTS", &ok);
    return ok && given >= longTextPoints ? qsizetype(given) : heldTextVertices;
}

// The finished mesh of a text, shared by every copy of those words. Holding
// the mesh here keeps its points alive, which is how a later copy is told to
// be the same one. Only long ones are worth it; a title is made again faster
// than it is found. One nobody holds any longer is dropped, so a scene of many
// different texts keeps the ones it still draws.
struct HeldText {
    Text text;
    PolyMesh mesh;
    QVector<LetterRun> runs;
    quint64 asked = 0;
};
QMutex textLock;
QVector<HeldText> heldTexts;
quint64 textAsked = 0;

// Drops the least recently asked texts, each one whole, until the points that
// remain fit. The newest is kept even if it alone is over the limit. Called
// with textLock held. Nothing is left half-written: an entry is moved out
// complete, or destroyed complete.
void dropUnasked() {
    if (heldTexts.isEmpty())
        return;
    const qsizetype limit = heldPointLimit();
    qsizetype newest = 0;
    for (qsizetype i = 1; i < heldTexts.size(); ++i)
        if (heldTexts[i].asked >= heldTexts[newest].asked)
            newest = i;
    QVector<qsizetype> older;
    older.reserve(heldTexts.size() - 1);
    for (qsizetype i = 0; i < heldTexts.size(); ++i)
        if (i != newest)
            older.append(i);
    std::sort(older.begin(), older.end(), [](qsizetype a, qsizetype b) { return heldTexts[a].asked > heldTexts[b].asked; });
    QVector<HeldText> kept;
    kept.reserve(heldTexts.size());
    qsizetype verts = heldTexts[newest].mesh.vertices.size();
    kept.append(std::move(heldTexts[newest]));
    for (qsizetype i : older) {
        const qsizetype count = heldTexts[i].mesh.vertices.size();
        if (verts + count > limit)
            continue;
        verts += count;
        kept.append(std::move(heldTexts[i]));
    }
    heldTexts = std::move(kept);
}

} // namespace

PolyMesh textMesh(const Text &text, QString *why) {
    const auto fail = [&](const QString &what) {
        if (why)
            *why = what;
        return PolyMesh();
    };
    if (!qGuiApp)
        return fail("there is no way to draw fonts here");
    quint64 asked = 0;
    {
        const QMutexLocker lock(&textLock);
        asked = ++textAsked;
        for (HeldText &one : heldTexts)
            if (one.text == text) {
                one.asked = asked;
                if (why)
                    *why = {};
                return one.mesh;
            }
    }
    PolyMesh mesh;
    // A letter that comes again is the same letter somewhere else.
    QVector<std::pair<QRawFont, QHash<quint32, PolyMesh>>> made;
    const float depth = text.depth / text.size;
    // Which letter, word and line each face is of, for a recipe to move them
    // by themselves (its "parts" node).
    QVector<qsizetype> letterOf;
    QVector<float> wordOf, lineOf;
    // Where each copy of a letter stands, so a long text can be drawn from the
    // letter once instead of from every point of every copy. exact stays true
    // only while an instance of the scaled letter lands on the expanded point,
    // but for rounding: at most sizes the two sums differ in their last digit,
    // which is a few millionths of a letter and no picture shows it. Where it
    // is more than that the letters are not drawn apart.
    QHash<GlyphKey, int> runOf;
    QVector<LetterRun> runs;
    bool exact = true;
    for (const Placed &letter : laidOut(text)) {
        auto of = std::find_if(made.begin(), made.end(), [&](const auto &entry) { return entry.first == letter.font; });
        if (of == made.end())
            of = made.insert(made.end(), {letter.font, {}});
        auto known = of->second.constFind(letter.glyph);
        if (known == of->second.constEnd())
            known = of->second.insert(letter.glyph, cachedGlyph(letter.font, letter.glyph, text.steps, depth));
        const int before = int(mesh.vertices.size());
        const QVector3D at(float(letter.at.x() / unitsPerSize), float(-letter.at.y() / unitsPerSize), 0);
        const GlyphKey key = glyphKey(letter.font, letter.glyph, text.steps, depth);
        const auto had = runOf.constFind(key);
        const int index = had == runOf.constEnd() ? int(runs.size()) : *had;
        if (had == runOf.constEnd()) {
            runOf.insert(key, index);
            LetterRun run;
            run.glyph.faces = known->faces;
            // The same letter at the same size is one set of points, whoever writes it.
            run.glyph.vertices = scaledVertices(key, known->vertices, text.size);
            runs << run;
        }
        const QVector3D scaledAt = at * text.size;
        runs[index].places << scaledAt;
        const QVector<QVector3D> &scaled = runs[index].glyph.vertices;
        int n = 0;
        for (const QVector3D &vertex : known->vertices) {
            const QVector3D expanded = (vertex + at) * text.size;
            if (exact && n < scaled.size()) {
                const QVector3D apart = scaled[n] + scaledAt;
                const float room = 1e-6f * (std::abs(scaledAt.x()) + std::abs(scaledAt.y()) + text.size);
                exact = std::abs(expanded.x() - apart.x()) <= room && std::abs(expanded.y() - apart.y()) <= room && std::abs(expanded.z() - apart.z()) <= room;
            } else {
                exact = false;
            }
            mesh.vertices << expanded;
            ++n;
        }
        for (const Face face : known->faces) {
            QVector<int> corners;
            for (int corner : face)
                corners << corner + before;
            mesh.faces << corners;
            letterOf << letter.letter;
            wordOf << float(letter.word);
            lineOf << float(letter.line);
        }
        if (mesh.vertices.size() > maxMadePoints) {
            PolyMesh none = fail(QString("the text would have more than %1 points: give fewer letters, or fewer steps (it has %2)").arg(maxMadePoints).arg(text.steps));
            none.text = std::make_shared<const Text>(text);
            return none;
        }
    }
    if (mesh.isEmpty())
        return fail("the text has no letters that can be seen");
    // Counted in the order they are read, those that can be seen.
    QVector<qsizetype> seen = letterOf;
    std::sort(seen.begin(), seen.end());
    seen.erase(std::unique(seen.begin(), seen.end()), seen.end());
    QVector<float> numbers;
    numbers.reserve(letterOf.size());
    for (qsizetype letter : letterOf)
        numbers << float(std::lower_bound(seen.cbegin(), seen.cend(), letter) - seen.cbegin() + 1);
    mesh.attributes = {{QStringLiteral("letter"), AttributeOn::Face, AttributeType::Whole, numbers},
                       {QStringLiteral("word"), AttributeOn::Face, AttributeType::Whole, wordOf},
                       {QStringLiteral("line"), AttributeOn::Face, AttributeType::Whole, lineOf}};
    mesh.text = std::make_shared<const Text>(text);
    // A short title is made again faster than it is found, and drawn whole.
    if (mesh.vertices.size() < longTextPoints)
        return mesh;
    // Runs that don't land on the mesh would draw a different picture.
    if (!exact)
        runs.clear();
    const QMutexLocker lock(&textLock);
    // Another thread may have finished this same text while it was built.
    // Its mesh is the one already handed out; ours is dropped whole, never
    // written over the entry a reader might be in.
    for (HeldText &one : heldTexts)
        if (one.text == text) {
            one.asked = std::max(one.asked, asked);
            if (why)
                *why = {};
            return one.mesh;
        }
    heldTexts.append(HeldText{text, mesh, std::move(runs), std::max(asked, textAsked)});
    dropUnasked();
    return mesh;
}

QVector<LetterRun> letterRuns(const PolyMesh &mesh) {
    // OMABLEND_WHOLE_TEXT draws the mesh as it was made, so a picture of the
    // letters apart can be compared with one of the mesh.
    if (!mesh.text || mesh.vertices.size() < longTextPoints || qEnvironmentVariableIsSet("OMABLEND_WHOLE_TEXT"))
        return {};
    const QMutexLocker lock(&textLock);
    // The very points the letters were taken from, and nothing said about them
    // since: a text bent by a skeleton has the same words and as many points.
    for (const HeldText &one : heldTexts)
        if (!one.runs.isEmpty() && one.mesh.vertices.constData() == mesh.vertices.constData() && one.mesh.vertices.size() == mesh.vertices.size()
            && one.mesh.faces.isSameAs(mesh.faces) && one.mesh.attributes == mesh.attributes)
            return one.runs;
    return {};
}

const QStringList &textMarks() {
    static const QStringList names{QStringLiteral("letter"), QStringLiteral("word"), QStringLiteral("line")};
    return names;
}

bool hasFont(const Text &text) { return text.font.isEmpty() || !qGuiApp || isInstalled(text.font); }

QString textWarning(const Text &text) {
    if (!qGuiApp)
        return {};
    QStringList warnings;
    const QString own = ownFamily();
    if (!hasFont(text))
        warnings << QString("the font \"%1\" isn't installed, so it is drawn in %2").arg(text.font, own);
    const QVector<Placed> letters = laidOut(text);
    // Glyph 0 is what a font draws for a letter it hasn't got.
    if (const auto missing = std::count_if(letters.cbegin(), letters.cend(), [](const Placed &letter) { return letter.glyph == 0; }))
        warnings << QString("%1 of its letters %2 in no font here").arg(missing).arg(missing == 1 ? "is" : "are");
    QVector<std::pair<QRawFont, quint32>> looked;
    int broken = 0;
    for (const Placed &letter : letters) {
        const std::pair one{letter.font, letter.glyph};
        if (looked.contains(one))
            continue;
        looked << one;
        bool whole = true;
        letterMesh(letter.font.pathForGlyph(letter.glyph), text.steps, text.depth / text.size, &whole);
        broken += !whole;
    }
    if (broken > 0)
        warnings << QString("%1 of its letters couldn't be made whole: try more steps, or another font").arg(broken);
    return warnings.join("; ");
}

QJsonObject textToJson(const Text &text) {
    static const Text plain;
    QJsonObject json{{"string", text.string}, {"size", shortest(text.size)}, {"depth", shortest(text.depth)}};
    if (!text.font.isEmpty())
        json.insert("font", text.font);
    if (text.bold)
        json.insert("bold", true);
    if (text.italic)
        json.insert("italic", true);
    if (text.align != plain.align)
        json.insert("align", text.align == Text::Left ? "left" : "right");
    if (text.width != plain.width)
        json.insert("width", shortest(text.width));
    if (text.lineSpacing != plain.lineSpacing)
        json.insert("lineSpacing", shortest(text.lineSpacing));
    if (text.letterSpacing != plain.letterSpacing)
        json.insert("letterSpacing", shortest(text.letterSpacing));
    if (text.steps != plain.steps)
        json.insert("steps", text.steps);
    return json;
}

bool textFromJson(const QJsonValue &value, Text *text, QString *why) {
    const auto fail = [&](const QString &what) {
        *why = what;
        return false;
    };
    static const QStringList fields{"string", "font", "bold", "italic", "size", "depth", "align", "width", "lineSpacing",
                                    "letterSpacing", "steps"};
    const QJsonObject json = value.toObject();
    if (!value.isObject() || !json.value("string").isString())
        return fail("a text needs a string: the words");
    for (const QString &field : json.keys())
        if (!fields.contains(field))
            return fail(QString("a text has no \"%1\": it has %2").arg(field, fields.join(", ")));
    Text read;
    read.string = json.value("string").toString();
    if (read.string.trimmed().isEmpty())
        return fail("string must have at least one letter");
    if (read.string.size() > Text::maxLength)
        return fail(QString("string can have at most %1 letters").arg(Text::maxLength));
    if (json.contains("font") && !json.value("font").isString())
        return fail("font must be the name of a font family");
    read.font = json.value("font").toString().trimmed();
    for (const auto &[field, out] : {std::pair{"bold", &read.bold}, std::pair{"italic", &read.italic}}) {
        if (json.contains(field) && !json.value(field).isBool())
            return fail(QString("%1 must be true or false").arg(field));
        *out = json.value(field).toBool();
    }
    const auto number = [&](const char *field, double low, double high, float *out) {
        if (!json.contains(field))
            return true;
        const double given = json.value(field).toDouble(NAN);
        // As a float, which is how it is held: a limit's own shortest decimal
        // may lie a hair past it.
        if (!std::isfinite(given) || float(given) < float(low) || float(given) > float(high))
            return fail(QString("%1 must be from %2 to %3").arg(field).arg(low).arg(high));
        *out = float(given);
        return true;
    };
    if (!number("size", Text::minSize, Text::maxSize, &read.size) || !number("depth", Text::minDepth, Text::maxSize, &read.depth)
        || !number("width", 0, 1e6, &read.width) || !number("lineSpacing", 0, 10, &read.lineSpacing)
        || !number("letterSpacing", -1, 10, &read.letterSpacing))
        return false;
    if (json.contains("align")) {
        const qsizetype side = QStringList{"left", "center", "right"}.indexOf(json.value("align").toString());
        if (side < 0)
            return fail("align must be left, center or right");
        read.align = Text::Align(side);
    }
    if (json.contains("steps")) {
        const double given = json.value("steps").toDouble(-1);
        if (given != std::floor(given) || given < 1 || given > Text::maxSteps)
            return fail(QString("steps must be a whole number from 1 to %1").arg(Text::maxSteps));
        read.steps = int(given);
    }
    *text = read;
    return true;
}
