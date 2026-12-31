#pragma once

#include <QJsonValue>
#include <QString>
#include <QStringList>

struct PolyMesh;

// Text: words made solid, for signs, titles and labels. The object's mesh is
// made from it and keeps it (PolyMesh::text), so the words, the font and the
// thickness can be changed at any time; to everything else it is a mesh like
// any other. Changing that mesh by hand makes it a plain one. Its faces carry
// the attributes "letter", "word" and "line", each counted from 1.
//
// In a scene file it stands where the mesh would:
//
//   "mesh": {"text": {"string": "Hello", "size": 1, "depth": 0.2}}
//
// "string" may have several lines. "size" is the letters' size as a font
// counts it, from the top of the tallest to the bottom of the lowest, near
// enough, in scene units; a capital is about 0.7 of it. "depth" is how thick
// they are. The text faces +Z and reads along X, its first line standing on
// y = 0, and "align" says which of its left, center and right is at x = 0.
// "width" breaks lines that would be longer. "lineSpacing" is the distance
// between lines beside the font's own, "letterSpacing" is added after each
// letter as a share of the size, and "steps" is how many pieces each bend of
// a letter is drawn with. What differs from the defaults is all that is
// written.
//
// "font" is a family, with "bold" and "italic". The font a text has with none
// named is part of the program, so that it is the same everywhere; one that
// isn't installed is drawn in that, and textWarning() says so.
struct Text {
    enum Align { Left, Center, Right };
    static constexpr int maxLength = 10000, maxSteps = 32;
    static constexpr float minSize = 1e-3f, maxSize = 1000, minDepth = 1e-4f;

    QString string;
    QString font;
    bool bold = false, italic = false;
    float size = 1;
    float depth = 0.2f;
    Align align = Center;
    float width = 0; // 0 breaks lines only where the string does.
    float lineSpacing = 1;
    float letterSpacing = 0;
    int steps = 6;

    bool operator==(const Text &other) const {
        return string == other.string && font == other.font && bold == other.bold && italic == other.italic
            && size == other.size && depth == other.depth && align == other.align && width == other.width
            && lineSpacing == other.lineSpacing && letterSpacing == other.letterSpacing && steps == other.steps;
    }
};

// The text's mesh, or an empty one with why, in plain English: nothing to be
// seen in the string, or no way to draw fonts. Needs a QGuiApplication. One of
// too many points is empty too, and still says which text it is. Two calls with
// the same text share the mesh's points, so a scene of copies holds them once.
PolyMesh textMesh(const Text &text, QString *why = nullptr);
// The attributes a text's faces have: "letter", "word" and "line".
const QStringList &textMarks();
// Whether the font it names is here, or it names none.
bool hasFont(const Text &text);
// What isn't drawn as it was asked for, in plain English, or empty: a font
// that isn't installed, or letters no font here has.
QString textWarning(const Text &text);

QJsonObject textToJson(const Text &text);
// Reads it, or false with why: a sentence naming what is wrong. It says
// nothing of whether the text makes a mesh.
bool textFromJson(const QJsonValue &value, Text *text, QString *why);
