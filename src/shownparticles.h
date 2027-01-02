#pragma once

#include <QList>
#include <QPointer>
#include <QQuick3DGeometry>
#include <QQuickItem>
#include <QVariantList>

#include <vector>

#include "objectgroups.h"
#include "particlescene.h"

class Backend;

// What particles are drawn as where they aren't traced: one of the shapes, a
// unit across, of which there is an instance for each.
class GrainGeometry : public QQuick3DGeometry {
    Q_OBJECT
    // "ball", "streak", "flake", "square" or "puff".
    Q_PROPERTY(QString shape READ shape WRITE setShape NOTIFY shapeChanged)
    // Fewer triangles, for when there are very many.
    Q_PROPERTY(bool rough READ rough WRITE setRough NOTIFY shapeChanged)

public:
    explicit GrainGeometry(QQuick3DObject *parent = nullptr) : QQuick3DGeometry(parent) {}
    QString shape() const { return m_shape; }
    void setShape(const QString &shape);
    bool rough() const { return m_rough; }
    void setRough(bool rough);

signals:
    void shapeChanged();

private:
    void rebuild();
    QString m_shape;
    bool m_rough = false;
};

// Those of one kind that one set gives off, to be drawn in one go.
class GrainGroup : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString shape READ shape NOTIFY lookChanged)
    Q_PROPERTY(InstanceTable *table READ table CONSTANT)
    Q_PROPERTY(bool rough READ rough NOTIFY lookChanged)
    Q_PROPERTY(double roughness READ roughness NOTIFY lookChanged)
    Q_PROPERTY(double metallic READ metallic NOTIFY lookChanged)
    Q_PROPERTY(double transmission READ transmission NOTIFY lookChanged)
    // Of copies: how much they glow, taken together, and what they are copies
    // of, as a map of the object's roles.
    Q_PROPERTY(double glow READ glow NOTIFY lookChanged)
    Q_PROPERTY(bool tinted READ tinted NOTIFY lookChanged)
    Q_PROPERTY(QVariantMap object READ object NOTIFY objectChanged)
    // How those coloured one by one are, taken together; white for the others.
    Q_PROPERTY(QColor tint READ tint NOTIFY lookChanged)
    // Of smoke and of what is clear: the least and the most of each axis they
    // are in, and whether they are copies of glass; empty for what is solid.
    Q_PROPERTY(QVariantList softBox READ softBox NOTIFY lookChanged)

public:
    explicit GrainGroup(QObject *parent) : QObject(parent), m_table(new InstanceTable) { m_table->setParent(this); }
    QString shape() const { return m_shape; }
    InstanceTable *table() const { return m_table; }
    bool rough() const { return m_rough; }
    double roughness() const { return m_cloud.look.roughness; }
    double metallic() const { return m_cloud.look.metallic; }
    double transmission() const { return m_cloud.look.transmission; }
    double glow() const { return m_glow; }
    bool tinted() const { return m_cloud.look.tints(); }
    QColor tint() const { return m_tint; }
    QVariantMap object() const { return m_object; }
    QVariantList softBox() const { return m_softBox; }

    // Whether it can be for this cloud with nothing made anew.
    bool isFor(const ParticleCloud &cloud) const { return m_shape == shapeOf(cloud.look.look); }
    // ahead is how many seconds each has gone straight on since.
    // Of more than most, about so many stand for all: as much is covered by
    // them, and hidden behind them where they are smoke.
    void show(const ParticleCloud &cloud, const QVariantMap &object, qsizetype most, double ahead = 0);
    static QString shapeOf(Particles::Look look);

signals:
    void lookChanged();
    void objectChanged();

private:
    QString m_shape;
    InstanceTable *m_table;
    ParticleCloud m_cloud;
    double m_ahead = 0;
    qsizetype m_most = 0;
    QVariantMap m_object;
    QVariantList m_softBox;
    bool m_rough = false;
    float m_glow = 0;
    QColor m_tint = Qt::white;
};

// The particles (particles.h) of a scene at the frame it is at, for a view that
// is drawn rather than traced:
//
//   ShownParticles { id: particles; scene: backend; patient: true }
//   ParticleClouds { from: particles }
//
// A scene without any draws nothing more than it did. It is an Item so that
// its work is done once before each frame, however much changed.
class ShownParticles : public QQuickItem {
    Q_OBJECT
    Q_PROPERTY(QAbstractItemModel *scene READ scene WRITE setScene NOTIFY sceneChanged)
    // For the window: a frame that takes long to work out is worked on a
    // little at a time, and what was shown stays until it is there.
    Q_PROPERTY(bool patient MEMBER m_patient NOTIFY patientChanged)
    Q_PROPERTY(bool working READ working NOTIFY workingChanged)
    Q_PROPERTY(QList<QObject *> groups READ groups NOTIFY groupsChanged)

public:
    using QQuickItem::QQuickItem;
    QAbstractItemModel *scene() const { return m_scene; }
    void setScene(QAbstractItemModel *scene);
    bool working() const { return m_working; }
    QList<QObject *> groups() const { return QList<QObject *>(m_groups.cbegin(), m_groups.cend()); }

    // A sentence where a scene has more at its frame than a plain render draws,
    // or none, and how many more.
    static QString notAllDrawn(const Backend &backend, qint64 *leftOut = nullptr);
    // How many of each of a scene's clouds are drawn at most, in the window or
    // in a plain render.
    static std::vector<qsizetype> mostDrawn(const std::vector<ParticleCloud> &clouds, const QVector<SceneObject> &shown, bool window);

    // Milliseconds at a time.
    static constexpr int slice = 25;
    // About as many triangles as a graphics card of its time turns at ease.
    static constexpr qsizetype mostTriangles = 24000000;
    // And in a render, which may take some seconds.
    static constexpr qsizetype mostTrianglesDrawn = 96000000;

signals:
    void sceneChanged();
    void patientChanged();
    void workingChanged();
    void groupsChanged();

protected:
    void updatePolish() override;
    void itemChange(ItemChange change, const ItemChangeData &data) override;

private:
    QPointer<QAbstractItemModel> m_scene;
    QVector<GrainGroup *> m_groups;
    // Those of the frame, for its moments (see Backend::showMoment()).
    std::vector<ParticleCloud> m_clouds;
    bool m_patient = false, m_working = false;
    int m_shownFrame = 0;
};
