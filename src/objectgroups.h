#pragma once

#include <QAbstractItemModel>
#include <QColor>
#include <QHash>
#include <QPointer>
#include <QQuaternion>
#include <QQuick3DGeometry>
#include <QQuick3DInstancing>
#include <QQuickItem>
#include <QSet>
#include <QSortFilterProxyModel>
#include <QVariantMap>
#include <memory>
#include <vector>

#include "meshes.h"

// A scene has a few meshes and many objects. A Model for each object costs
// the view time and memory for every one, so ten thousand chairs can't be
// turned; the graphics card draws them in one go when it is told once what a
// chair is and given a list of where each stands and its colour. ObjectGroups
// finds the objects of a scene that look alike but for their place and
// colour, and keeps such a list for each kind of them:
//
//   ObjectGroups { id: groups; scene: backend; camera: orbit }
//   Repeater3D { model: groups.singles; ... }  // a Model each, as ever
//   Repeater3D { model: groups.groups; ... }   // a Model for each group
//
// Whatever is alone in its looks, or is drawn in a way of its own (the edited
// object, glass, one turned inside out by its scale), is among the singles.
// With a camera, what is out of its view is left out and what is small in it
// is drawn with fewer triangles.
//
// It is an Item so that its work is done once before each frame, whatever
// number of changes there were, and always before that frame is drawn.

// A list of instances for one Model.
class InstanceTable : public QQuick3DInstancing {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countChanged)

public:
    using QQuick3DInstancing::QQuick3DInstancing;
    using Entry = InstanceTableEntry;
    static Entry entry(const QVector3D &position, const QVector3D &rotation, const QVector3D &scale, const QColor &color) {
        return calculateTableEntry(position, scale, rotation, color);
    }
    int count() const { return m_count; }
    const Entry &at(int i) const { return reinterpret_cast<const Entry *>(m_data.constData())[i]; }
    void put(const std::vector<Entry> &entries);
    // The same of entries that lie in the bytes as they would in a list, which
    // needn't be copied, as very many of them are best not.
    void put(const QByteArray &entries);

signals:
    void countChanged();

protected:
    QByteArray getInstanceBuffer(int *count) override {
        if (count)
            *count = m_count;
        return m_data;
    }

private:
    QByteArray m_data;
    int m_count = 0;
};

// All that objects drawn together have in common.
struct ObjectLook {
    PolyMesh mesh;
    QString shading;
    QVariantMap texture;
    // The pictures of what varies over the surface by itself (see drawMap() in
    // varypictures.h). Empty for a material that doesn't.
    QVariantMap vary;
    // How the texture lies depends on these; not set without one.
    QString kind;
    QVector3D scale{1, 1, 1};
    float metallic = 0, roughness = 0.5f, emission = 0, ior = 1.5f, clearcoat = 0, clearcoatRoughness = 0;
    // The colour of what glows, which a list of instances can't give.
    QColor glow;
    bool operator==(const ObjectLook &other) const;
    size_t hash() const;
};

class ObjectGroup : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariant mesh READ mesh NOTIFY lookChanged)
    Q_PROPERTY(QString shading READ shading NOTIFY lookChanged)
    Q_PROPERTY(QVariantMap texture READ texture NOTIFY lookChanged)
    Q_PROPERTY(QVariantMap vary READ vary NOTIFY lookChanged)
    Q_PROPERTY(QString kind READ kind NOTIFY lookChanged)
    Q_PROPERTY(QVector3D objectScale READ objectScale NOTIFY lookChanged)
    Q_PROPERTY(double metallic READ metallic NOTIFY lookChanged)
    Q_PROPERTY(double roughness READ roughness NOTIFY lookChanged)
    Q_PROPERTY(double emission READ emission NOTIFY lookChanged)
    Q_PROPERTY(double ior READ ior NOTIFY lookChanged)
    Q_PROPERTY(double clearcoat READ clearcoat NOTIFY lookChanged)
    Q_PROPERTY(double clearcoatRoughness READ clearcoatRoughness NOTIFY lookChanged)
    // The material's colour, which each instance's own is multiplied with.
    Q_PROPERTY(QColor color READ color NOTIFY lookChanged)
    // The copies drawn in full, and those far enough for fewer triangles.
    Q_PROPERTY(InstanceTable *near READ near CONSTANT)
    Q_PROPERTY(InstanceTable *middle READ middle CONSTANT)
    Q_PROPERTY(InstanceTable *far READ far CONSTANT)
    Q_PROPERTY(InstanceTable *tiny READ tiny CONSTANT)
    // Made when they are first wanted.
    Q_PROPERTY(QQuick3DGeometry *middleShape READ middleShape NOTIFY shapesChanged)
    Q_PROPERTY(QQuick3DGeometry *farShape READ farShape NOTIFY shapesChanged)
    Q_PROPERTY(QQuick3DGeometry *tinyShape READ tinyShape NOTIFY shapesChanged)

public:
    struct Item {
        int id = 0;
        QVector3D position, rotation, scale{1, 1, 1};
        QColor color;
        bool visible = true, selected = false, active = false;
        // How it stands at rest, where its material varies.
        InstanceTable::Entry entry;
        // The ball round it in the scene.
        QVector3D middle;
        float radius = 0;
        // How long its longest side is, by the scale the simpler shapes are
        // made for: one stretched otherwise counts as larger, by as much as
        // it stretches what they are off by.
        float size = 0;
    };

    explicit ObjectGroup(QObject *parent);
    QVariant mesh() const { return QVariant::fromValue(m_look.mesh); }
    QString shading() const { return m_look.shading; }
    QVariantMap texture() const { return m_look.texture; }
    QVariantMap vary() const { return m_look.vary; }
    QString kind() const { return m_look.kind; }
    QVector3D objectScale() const { return m_look.scale; }
    double metallic() const { return m_look.metallic; }
    double roughness() const { return m_look.roughness; }
    double emission() const { return m_look.emission; }
    double ior() const { return m_look.ior; }
    double clearcoat() const { return m_look.clearcoat; }
    double clearcoatRoughness() const { return m_look.clearcoatRoughness; }
    QColor color() const { return m_look.emission > 0 ? m_look.glow : QColor(Qt::white); }
    InstanceTable *near() const { return m_tables[0]; }
    InstanceTable *middle() const { return m_tables[1]; }
    InstanceTable *far() const { return m_tables[2]; }
    InstanceTable *tiny() const { return m_tables[3]; }
    QQuick3DGeometry *middleShape() const { return m_shapes[0]; }
    QQuick3DGeometry *farShape() const { return m_shapes[1]; }
    QQuick3DGeometry *tinyShape() const { return m_shapes[2]; }

    // In full, then with fewer and fewer triangles.
    static constexpr int levels = 4;

signals:
    void lookChanged();
    void shapesChanged();

private:
    friend class ObjectGroups;
    void setLook(const ObjectLook &look, const QVector3D &scale);
    void settle(Item *item) const;
    void needShapes();

    ObjectLook m_look;
    size_t m_hash = 0;
    QVector3D m_low, m_high;
    // The scale of one of them, for the simpler shapes.
    QVector3D m_scale{1, 1, 1};
    std::vector<Item> m_items;
    bool m_changed = true;
    InstanceTable *m_tables[levels];
    QQuick3DGeometry *m_shapes[levels - 1] = {};
    bool m_shaped = false;
};

class ObjectGroups : public QQuickItem {
    Q_OBJECT
    // A list model with the Backend's roles.
    Q_PROPERTY(QAbstractItemModel *scene READ scene WRITE setScene NOTIFY sceneChanged)
    // The OrbitCamera it is seen from; none draws everything in full.
    Q_PROPERTY(QObject *camera READ camera WRITE setCamera NOTIFY cameraChanged)
    // Whether what is out of view may be left out. Not where it may cast a
    // shadow into it.
    Q_PROPERTY(bool cull MEMBER m_cull WRITE setCull NOTIFY cullChanged)
    // The object that is drawn on its own whatever it looks like, or -1.
    Q_PROPERTY(int apart READ apart WRITE setApart NOTIFY apartChanged)
    // Colours by row in place of the objects' own.
    Q_PROPERTY(QVariantList colors READ colors WRITE setColors NOTIFY colorsChanged)
    // With these the instances have the colours of their wireframes, as
    // wireColor() gives them, and are never drawn with fewer edges.
    Q_PROPERTY(bool wires MEMBER m_wires WRITE setWires NOTIFY wiresChanged)
    Q_PROPERTY(QColor background MEMBER m_background WRITE setBackground NOTIFY paletteChanged)
    Q_PROPERTY(QColor foreground MEMBER m_foreground WRITE setForeground NOTIFY paletteChanged)
    Q_PROPERTY(QColor accent MEMBER m_accent WRITE setAccent NOTIFY paletteChanged)

    Q_PROPERTY(QAbstractItemModel *singles READ singles CONSTANT)
    Q_PROPERTY(QList<QObject *> groups READ groups NOTIFY groupsChanged)
    // A box, one unit across, for each selected object in a group.
    Q_PROPERTY(InstanceTable *boxes READ boxes CONSTANT)

public:
    // This many that look alike are drawn together. Fewer gain nothing.
    static constexpr int fewest = 12;

    explicit ObjectGroups(QQuickItem *parent = nullptr);
    ~ObjectGroups() override;

    QAbstractItemModel *scene() const { return m_scene; }
    void setScene(QAbstractItemModel *scene);
    QObject *camera() const { return m_camera; }
    void setCamera(QObject *camera);
    void setCull(bool cull);
    int apart() const { return m_apart; }
    void setApart(int id);
    QVariantList colors() const { return m_colors; }
    void setColors(const QVariantList &colors);
    void setWires(bool wires);
    void setBackground(const QColor &color);
    void setForeground(const QColor &color);
    void setAccent(const QColor &color);
    QAbstractItemModel *singles() const { return m_singlesModel; }
    QList<QObject *> groups() const;
    InstanceTable *boxes() const { return m_boxes; }

    // The colour an object's wireframe has: its own, or toward the text's
    // where it would hardly show against the background.
    Q_INVOKABLE QColor wireColor(const QColor &color) const;
    // Whether the object is drawn with others.
    Q_INVOKABLE bool grouped(int id) const;
    // Does now what is done before the next frame.
    void bringUpToDate();

signals:
    void sceneChanged();
    void cameraChanged();
    void cullChanged();
    void apartChanged();
    void colorsChanged();
    void wiresChanged();
    void paletteChanged();
    void groupsChanged();

private slots:
    void lookAgain();

protected:
    void updatePolish() override { bringUpToDate(); }
    void itemChange(ItemChange change, const ItemChangeData &data) override;

private:
    class Singles;
    struct Record {
        ObjectLook look;
        size_t hash = 0;
        bool alike = false; // Whether it may be drawn with others.
        ObjectGroup *group = nullptr;
        int at = 0;
        // The group it has just left, whose Models its new one may take over.
        ObjectGroup *left = nullptr;
        ObjectGroup::Item item;
    };
    struct Seen;

    QVariant value(int row, const char *role) const;
    void readAll();
    void read(int row, bool added);
    bool readPlace(int row);
    void join(Record *record, ObjectGroup *group);
    void leave(Record *record);
    // Tells the singles unless it is for them to hear first what changed.
    void regroup(bool tell = true);
    void fill(ObjectGroup *group, const Seen &seen);
    void fillBoxes();
    void redraw();

    QPointer<QAbstractItemModel> m_scene;
    QPointer<QObject> m_camera;
    QHash<QByteArray, int> m_roles;
    // Those asked for of every object at every step of a drag, found once.
    int m_idRole = -1, m_positionRole = -1, m_rotationRole = -1, m_scaleRole = -1;
    Singles *m_singles;
    QAbstractItemModel *m_singlesModel;
    InstanceTable *m_boxes;
    QHash<int, std::shared_ptr<Record>> m_records;
    QVector<int> m_ids; // Each row's.
    // Those the singles leave out: in a group, or on the way to one.
    QSet<int> m_held;
    QVector<ObjectGroup *> m_groups;
    QVariantList m_colors;
    int m_apart = -1;
    bool m_cull = false, m_wires = false;
    QColor m_background, m_foreground, m_accent;
    bool m_regroup = false, m_seenChanged = true, m_boxesChanged = false, m_singlesBehind = false;
};

// The rows of a scene that are lights and cameras.
class StagedObjects : public QSortFilterProxyModel {
    Q_OBJECT
    Q_PROPERTY(QAbstractItemModel *scene READ sourceModel WRITE setScene NOTIFY sceneChanged)

public:
    using QSortFilterProxyModel::QSortFilterProxyModel;
    void setScene(QAbstractItemModel *scene);

signals:
    void sceneChanged();

protected:
    bool filterAcceptsRow(int row, const QModelIndex &parent) const override;

private:
    int m_kindRole = -1;
};
