#pragma once

#include <QQuick3DGeometry>

// A primitive from meshes.h as Qt Quick 3D geometry:
//   Model { geometry: PrimitiveGeometry { kind: "torus" } }
class PrimitiveGeometry : public QQuick3DGeometry {
    Q_OBJECT
    Q_PROPERTY(QString kind READ kind WRITE setKind NOTIFY kindChanged)

public:
    explicit PrimitiveGeometry(QQuick3DObject *parent = nullptr) : QQuick3DGeometry(parent) {}

    QString kind() const { return m_kind; }
    void setKind(const QString &kind);

signals:
    void kindChanged();

private:
    QString m_kind;
};
