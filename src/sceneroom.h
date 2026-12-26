#pragma once

#include <QHash>
#include <QMultiHash>
#include <QString>
#include <QStringList>
#include <QVector>
#include <memory>

#include "modifiers.h"

struct SceneObject;

// How much a scene may be in all. Each modifier, curve, text and blend has a
// limit of its own, and a small file can still ask for hundreds of them, each
// just below it, which take minutes and all the memory there is. So the scene
// as a whole has room for so many points and faces, counted together, and what
// goes past that isn't worked out: the object shows as it is without its
// modifiers (SceneObject::overRoom), or, for a curve, a text or a blend, with
// nothing to draw (SceneObject::unmade), and is told of by name. Nothing of it
// is lost, the scene opens and is saved as ever, and there is room again as soon
// as something is made lighter.
//
// Which are left out goes by the scene alone, never by the time or the memory
// there was: what has been let in counts, in the list's order, and what shapes
// another before that other. After the first that didn't fit only those are
// tried that are sure to, so no more is ever worked out than there is room for,
// and one object besides.
//
// What modifiers make has the room to itself, and so have curves, texts and
// blends. Every step of a modifier counts what it makes, some of them several
// times over as they take that much longer (see modifierWork()), and a shape
// that another object has already counts an eighth: it is held once, but drawn
// and measured for each. Meshes that a file holds whole count nothing, as the
// file is as large as they are.
//
// Sixteen million is some seven million faces: eighteen arrays that each reach
// their own limit, or a handful of bevels that do. It is twenty times what the
// largest scenes made with Omablend come to, takes some seconds to work out, and
// is what a laptop with 8 GB can still show and render.
// Nothing changes it but the tests, for which so much would take too long.
inline qint64 sceneRoom = 16000000;
constexpr int copiesPerRoom = 8;

// What is left of it, as one after another is let in.
class RoomLeft {
public:
    // Whether something was turned away, and so only what is sure to fit is
    // to be tried.
    bool closed() const { return m_closed; }
    qint64 left() const { return m_left; }
    bool takes(qint64 size) {
        if (size <= m_left) {
            m_left -= size;
            return true;
        }
        m_closed = true;
        return false;
    }

private:
    qint64 m_left = sceneRoom;
    bool m_closed = false;
};

inline qint64 roomOf(const PolyMesh &mesh) { return qint64(mesh.vertices.size()) + mesh.faces.size(); }

// Whether the mesh is made from a curve, a text or a blend that it keeps, and
// about the most room that takes, told without making it.
bool isMadeMesh(const PolyMesh &mesh);
qint64 madeAtMost(const PolyMesh &mesh);
// The mesh with only what it is made from left, and nothing to draw.
PolyMesh unmadeMesh(const PolyMesh &mesh);
// Leaves out the curves, texts and blends there is no room for, and makes those
// that there is room for again. The rows it changed.
QVector<int> settleMade(QVector<SceneObject> *objects);

// Which objects' modifiers there is room for, for settleCuts(): it asks of each
// object in turn, once those that shape it are settled.
class ModifierRoom {
public:
    // With ask false there is taken to be.
    explicit ModifierRoom(const QVector<SceneObject> &objects, bool ask = true);
    // Whether there is plainly room for all, and none need be asked about.
    bool plenty() const { return m_plenty; }
    // Works out what the object's modifiers make, and lets them in or not. One
    // that didn't fit is remembered with the object by how much it was, so that
    // it isn't worked out again at every change to the scene.
    bool takes(const SceneObject &object, int row);

private:
    struct Size {
        double points = 0, faces = 0, corners = 0, work = 0;
        bool known = false, asking = false;
    };
    // About the most an object's modifiers can come to.
    const Size &atMost(int row);

    const QVector<SceneObject> &m_objects;
    QVector<Size> m_sizes;
    QHash<QString, int> m_rows;
    bool m_plenty = false;
    RoomLeft m_room;
    struct Asked {
        std::shared_ptr<const EvaluatedMeshCache> made;
        bool in;
    };
    QMultiHash<size_t, Asked> m_asked;
};

// Whether anything of the object is left out for want of room, and the sentence
// that says so and what to do, in English.
bool isLeftOut(const SceneObject &object);
QString noRoomText(const SceneObject &object, const QString &name);
// Such a sentence for each object of the scene there is one for.
QStringList leftOutForRoom(const QVector<SceneObject> &objects);
