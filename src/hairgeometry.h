#pragma once

#include <QAbstractListModel>
#include <QPointer>
#include <QQuick3DGeometry>
#include <QQuickItem>
#include <QVector3D>
#include <QVector>

#include "hair.h"

// Strands of hair (hair.h) as Qt Quick 3D geometry: a ribbon along each, both
// its edges in one place, which hair.vert parts towards whichever eye is
// looking, so that it is as wide from every side and nothing is made anew as
// the view turns. It takes the material HairStrands.qml gives it.
class HairGeometry : public QQuick3DGeometry {
    Q_OBJECT
    // The strands of this row of a ShownHair's rows, had from there: handed
    // over in QML they would be JavaScript's, which sees no more of them than a
    // few bytes and would hold those of a hundred frames before it tidied up.
    Q_PROPERTY(QAbstractItemModel *rows READ rows WRITE setRows NOTIFY rowsChanged)
    Q_PROPERTY(int row READ row WRITE setRow NOTIFY rowChanged)
    // The most strands that are drawn. Where there are more it is the first of
    // them, which are spread as evenly as all, each as much wider as there are
    // fewer, up to three times.
    Q_PROPERTY(int most READ most WRITE setMost NOTIFY mostChanged)
    Q_PROPERTY(int drawn READ drawn NOTIFY drawnChanged)

public:
    explicit HairGeometry(QQuick3DObject *parent = nullptr) : QQuick3DGeometry(parent) {}

    QAbstractItemModel *rows() const { return m_rows; }
    void setRows(QAbstractItemModel *rows);
    int row() const { return m_row; }
    void setRow(int row);
    int most() const { return m_most; }
    void setMost(int most);
    int drawn() const { return m_drawn; }

    // Of all the strands drawn: curls have many, and fill the graphics card.
    static constexpr int mostPoints = 500000;

signals:
    void rowsChanged();
    void rowChanged();
    void mostChanged();
    void drawnChanged();

private:
    int toDraw() const;
    void take();
    void rebuild();
    QPointer<QAbstractItemModel> m_rows;
    int m_row = -1;
    std::shared_ptr<const HairStrands> m_strands;
    int m_most = maxShownStrands, m_drawn = 0;
};

// The hair of a scene's objects as shown, a row for each hair that is seen:
//
//   ShownHair { id: hair; scene: backend }
//   Repeater3D { model: hair.rows; ... }
//
// An object without any adds no row, so a scene without any draws nothing more
// than it did. It is an Item so that its work is done once before each frame,
// however much changed.
class HairRows : public QAbstractListModel {
    Q_OBJECT

public:
    enum Role { StrandsRole = Qt::UserRole + 1, PositionRole, RotationRole, ScaleRole, ColorRole, TipRole, RoughnessRole, OtherColorRole, OtherTipRole, ShadesRole };
    struct Row {
        std::shared_ptr<const HairStrands> strands;
        QVector3D position, rotation, scale;
        HairColors colors;
        float roughness = 0;
        bool operator==(const Row &other) const {
            return strands == other.strands && position == other.position && rotation == other.rotation && scale == other.scale
                && colors == other.colors && roughness == other.roughness;
        }
    };
    using QAbstractListModel::QAbstractListModel;
    int rowCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : int(m_rows.size()); }
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    void put(const QVector<Row> &rows);

private:
    QVector<Row> m_rows;
};

class ShownHair : public QQuickItem {
    Q_OBJECT
    Q_PROPERTY(QAbstractItemModel *scene READ scene WRITE setScene NOTIFY sceneChanged)
    Q_PROPERTY(QAbstractItemModel *rows READ rows CONSTANT)

public:
    explicit ShownHair(QQuickItem *parent = nullptr) : QQuickItem(parent), m_rows(new HairRows(this)) {}

    QAbstractItemModel *scene() const { return m_scene; }
    void setScene(QAbstractItemModel *scene);
    QAbstractItemModel *rows() const { return m_rows; }

signals:
    void sceneChanged();

protected:
    void updatePolish() override;
    void itemChange(ItemChange change, const ItemChangeData &data) override;

private:
    QPointer<QAbstractItemModel> m_scene;
    HairRows *m_rows;
};
