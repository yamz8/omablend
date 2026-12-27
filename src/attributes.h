#pragma once

#include <initializer_list>
#include <vector>

#include "meshedit.h"
#include "meshes.h"

// Attributes (see attribute.h) and how they come through an edit.
//
// Every operation that makes a mesh from another must end in carry() or
// carryByPlace(), or the values would no longer match what they are on. Both
// cost nothing for a mesh with no attributes.

QString attributeOnName(AttributeOn on);
bool attributeOnFromName(const QString &name, AttributeOn *on);
QString attributeTypeName(AttributeType type);
bool attributeTypeFromName(const QString &name, AttributeType *type);

// How many things of this sort the mesh has.
qsizetype countOn(const PolyMesh &mesh, AttributeOn on);
// Whether every attribute has a name of its own and as many values as it
// should, all of them numbers.
bool attributesFit(const PolyMesh &mesh);
// The attribute of this name, or null.
const Attribute *attributeNamed(const PolyMesh &mesh, const QString &name);
// Its place in the order of meshEdges(), or -1.
qsizetype edgeNumber(const QVector<MeshEdge> &edges, const MeshEdge &edge);

PolyMesh withoutAttributes(const PolyMesh &mesh);
// The mesh with every face turned to face the other way.
PolyMesh turnedOver(const PolyMesh &mesh);

// Where each vertex and face of a new mesh came from in the one before.
class Origins {
public:
    struct Share {
        int vertex;
        float weight;
    };

    Origins() = default;
    // Everything from itself, for an operation that then adds to the mesh.
    static Origins same(const PolyMesh &mesh);

    // The next vertex is one of before's, or at the middle of several.
    void addVertex(int vertex);
    void addVertexAmong(std::initializer_list<int> vertices) { addAmong(vertices.begin(), vertices.end()); }
    void addVertexAmong(const Face &vertices) { addAmong(vertices.begin(), vertices.end()); }
    // The same, nearer to some of them than to others: the weights add up to 1.
    void addVertexShared(std::initializer_list<Share> shares);
    // The next face is made of this one of before's; -1 for none.
    void addFace(int face) { m_faces.push_back(face); }
    void setFace(int face, int from) { m_faces[size_t(face)] = from; }

    qsizetype vertexCount() const { return qsizetype(m_firstAt.size()) - 1; }
    qsizetype faceCount() const { return qsizetype(m_faces.size()); }
    const Share *sharesBegin(int vertex) const { return m_shares.data() + m_firstAt[size_t(vertex)]; }
    const Share *sharesEnd(int vertex) const { return m_shares.data() + m_firstAt[size_t(vertex) + 1]; }
    int faceFrom(int face) const { return m_faces[size_t(face)]; }

private:
    void addAmong(const int *begin, const int *end);

    std::vector<int> m_firstAt{0};
    std::vector<Share> m_shares;
    std::vector<int> m_faces;
};

// Gives after the attributes of before, by where its parts came from: a
// vertex blends those it is among, a corner does the same within the face its
// face is from, and an edge that is all or part of an old one is as it was.
void carry(const PolyMesh &before, PolyMesh *after, const Origins &origins);

// The same for an operation that cuts surfaces up in ways too tangled to
// follow, and leaves them where they were: each face takes after what of the
// meshes before lies where it does. Attributes any of them has are kept, and
// are 0 on what comes from the others.
void carryByPlace(const QVector<const PolyMesh *> &before, PolyMesh *after);
