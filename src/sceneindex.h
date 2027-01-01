#pragma once

#include <QHash>
#include <QMultiHash>
#include <QSet>
#include <QString>
#include <QVector>

struct SceneObject;

// A lasting id for an object, a mesh or a material: eight letters and digits
// chosen at random, so two agents adding things to copies of one scene don't
// choose the same. None looks like a number, and the letters and digits
// that are read for each other (l and 1, o and 0) aren't used.
QString freshId();
// Whether text can be an id in a file: 1 to 64 letters, digits, - and _.
bool isId(const QString &text);

// Gives every object an id of its own where it has none, or one an earlier
// object has, and one with a surface an id for its mesh and its material.
// New ones are chosen at random. Those a file left out are worked out from
// the object's place and name instead, so every program that reads the file
// gives the same: what `describe` calls an object, the next `edit` finds.
enum class NewIds { Random, FromPlace };
void giveIds(QVector<SceneObject> *objects, NewIds from);

// Finds the objects of a list without walking it: by the running app's
// number, by lasting id, by name, by parent, and by the mesh or the material
// they use. The Backend tells it of each object that is added or changed, and
// forgets it when rows go or move; it is then made again when next asked.
class SceneIndex {
public:
    void forget() { m_made = false; }
    bool made() const { return m_made; }
    void make(const QVector<SceneObject> &objects);
    // An object added at the end, and one that is as it now is.
    void add(const SceneObject &object, int row);
    void note(const SceneObject &object);

    int row(int id) const { return m_rows.value(id, -1); }
    // The object with the lasting id, or -1.
    int withKey(const QString &key) const { return m_keys.value(key, -1); }
    QList<int> named(const QString &name) const { return m_names.values(name); }
    bool hasName(const QString &name) const { return m_names.contains(name); }
    QSet<int> childrenOf(int id) const { return m_children.value(id); }
    QSet<int> usersOfMesh(const QString &mesh) const { return m_meshes.value(mesh); }
    QSet<int> usersOfMaterial(const QString &material) const { return m_materials.value(material); }
    bool animated() const { return !m_animated.isEmpty(); }
    // Whether any object is cut by or joined with another (see cuts.h), and
    // those that are.
    bool cuts() const { return !m_cut.isEmpty(); }
    const QSet<int> &cut() const { return m_cut; }
    // Whether any object is there only to give off particles.
    bool emits() const { return !m_emits.isEmpty(); }
    // Whether wind has the hair of any sway.
    bool sways() const { return !m_sways.isEmpty(); }
    // Those that have numbers, formulas or a path (see rig.h).
    const QSet<int> &rigged() const { return m_rigged; }
    // base, or base and the first number from 2 that no object is named.
    QString freeName(const QString &base) const;

private:
    struct Seen {
        QString name, key, mesh, material;
        int parent = 0;
    };
    void enter(const SceneObject &object);
    void leave(int id, const Seen &seen);

    bool m_made = false;
    QHash<int, int> m_rows;
    QHash<int, Seen> m_seen;
    QHash<QString, int> m_keys;
    QMultiHash<QString, int> m_names;
    QHash<int, QSet<int>> m_children;
    QHash<QString, QSet<int>> m_meshes, m_materials;
    QSet<int> m_animated, m_cut, m_rigged, m_emits, m_sways;
    // For each base a free name was asked of, a number below which none is
    // free, so thousands of copies don't each count from 2.
    mutable QHash<QString, int> m_from;
};
