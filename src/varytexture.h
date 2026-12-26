#pragma once

#include <QQuick3DTextureData>

#include "vary.h"

// A material's steps (see varysteps.h) as the graphics card has them: a picture
// one pixel high, a pixel for each step, of whole numbers and not of shades.
//   Texture { textureData: VarySteps { steps: itemVary.steps } }
class VarySteps : public QQuick3DTextureData {
    Q_OBJECT
    Q_PROPERTY(QByteArray steps READ steps WRITE setSteps NOTIFY stepsChanged)

public:
    explicit VarySteps(QQuick3DObject *parent = nullptr);
    QByteArray steps() const { return m_steps; }
    void setSteps(const QByteArray &steps);

signals:
    void stepsChanged();

private:
    QByteArray m_steps;
};

// What is known of each corner of a surface (VaryCorners in vary.h), in the same
// way: four pixels for each corner, its place, how it faces, and what is painted.
// MeshGeometry makes one where its triangles alone don't say it.
class VaryPoints : public QQuick3DTextureData {
    Q_OBJECT

public:
    static constexpr int across = 4096;
    explicit VaryPoints(QQuick3DObject *parent = nullptr) : QQuick3DTextureData(parent) {}
    void put(const VaryCorners &corners);

private:
    QByteArray m_numbers;
};
