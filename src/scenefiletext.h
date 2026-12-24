#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QHash>
#include <QString>

#include <memory>

#include "backend.h"
#include "meshes.h"

// A scene file's meshes straight to text and back. Nearly all of a large
// scene is the numbers of its meshes, and a tree of JSON values takes many
// times the room of those numbers, so they never go through one: the rest of
// the file does, with the meshes put in, or taken out, around it. Shared by
// the files that read and write a scene; an export may use TextOut too, and
// nothing else should use the rest.

namespace scenefile {

// Text on its way out, handed on a good piece at a time, so a large scene is
// never held whole.
class TextOut {
public:
    explicit TextOut(const SceneSink &sink);
    void add(QByteArrayView text);
    void add(char letter) {
        *room(1) = letter;
        ++m_used;
    }
    void spaces(int count);
    // The numbers as QJsonDocument writes them, a float as its shortest().
    void number(int value);
    void number(float value);
    // Hands on what is left. False if any piece wasn't taken.
    bool finish();

private:
    static constexpr qsizetype capacity = 1 << 16;
    char *room(qsizetype count) {
        if (m_used + count > capacity)
            pass();
        return m_buffer.get() + m_used;
    }
    void pass();

    const SceneSink &m_sink;
    std::unique_ptr<char[]> m_buffer;
    qsizetype m_used = 0;
    bool m_taken = true;
};

// The mesh as the file has it, its closing brace this far in: vertices, faces
// and attributes, not one made from a curve or from text.
void writeMesh(const PolyMesh &mesh, int indent, TextOut *out);

// Indented JSON puts every number on a line of its own. A list of numbers (a
// position, a vertex, a face) reads better on one, and makes a mesh a few
// lines per face rather than a few dozen.
void writeTidy(QByteArrayView json, TextOut *out);

// A scene's text with its meshes read from it.
struct TakenMeshes {
    QByteArray rest;                     // The text with {} where each of them was.
    QHash<QString, PolyMesh> table;      // Those in the scene's "meshes", by id.
    QHash<qsizetype, PolyMesh> objects;  // Those in an object itself, by its place in the list.
};

// Takes out the meshes that are whole and hold nothing unexpected. Any other
// is left where it is, to be read, or refused with what is wrong with it, from
// the JSON tree, as is all that isn't a mesh.
TakenMeshes takeMeshes(const QByteArray &json);

} // namespace scenefile
