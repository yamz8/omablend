#include "stlexport.h"

#include <QMatrix4x4>
#include <QQuaternion>
#include <QSaveFile>
#include <QtEndian>
#include <algorithm>
#include <cstring>

#include "meshes.h"

namespace {
void append(QByteArray *bytes, quint32 value) {
    const quint32 little = qToLittleEndian(value);
    bytes->append(reinterpret_cast<const char *>(&little), 4);
}

void append(QByteArray *bytes, const QVector3D &v) {
    for (float value : {v.x(), v.y(), v.z()}) {
        quint32 bits;
        memcpy(&bits, &value, 4);
        append(bytes, bits);
    }
}

// Y up to Z up, a quarter turn about X; see stlexport.h.
QVector3D zUp(const QVector3D &v) { return {v.x(), -v.z(), v.y()}; }
} // namespace

QByteArray stlBytes(const QVector<SceneObject> &objects, int *triangles, float scale, QVector3D *size) {
    QByteArray facets;
    QVector3D low, high;
    quint32 count = 0;
    for (const SceneObject &object : objects) {
        // Scale, then rotate, then translate, as Qt Quick 3D's Node does.
        QMatrix4x4 model;
        model.translate(object.position);
        model.rotate(QQuaternion::fromEulerAngles(object.rotation));
        model.scale(object.scale);
        // A mirroring scale turns the triangles inside out, so they are
        // wound the other way to keep their fronts outside.
        const bool mirrored = object.scale.x() * object.scale.y() * object.scale.z() < 0;
        const Mesh mesh = triangulate(evaluatedMesh(object));
        for (qsizetype t = 0; t + 2 < mesh.indices.size(); t += 3) {
            QVector3D corners[3];
            for (int c = 0; c < 3; ++c)
                corners[c] = zUp(model.map(mesh.positions[mesh.indices[t + c]])) * scale;
            if (mirrored)
                std::swap(corners[1], corners[2]);
            // The facet's own normal, from where its corners ended up; zero
            // for one squashed flat, which readers take as "work it out".
            const QVector3D cross = QVector3D::crossProduct(corners[1] - corners[0], corners[2] - corners[0]);
            append(&facets, unitVector(cross));
            for (const QVector3D &corner : corners) {
                append(&facets, corner);
                for (int i = 0; i < 3; ++i) {
                    low[i] = count == 0 && &corner == corners ? corner[i] : std::min(low[i], corner[i]);
                    high[i] = count == 0 && &corner == corners ? corner[i] : std::max(high[i], corner[i]);
                }
            }
            facets.append(2, '\0'); // No attributes.
            ++count;
        }
    }
    // A header starting "solid" makes some readers take the file for text.
    QByteArray stl = QByteArray("Omablend binary STL, Z up").leftJustified(80, '\0');
    append(&stl, count);
    stl += facets;
    if (triangles)
        *triangles = int(count);
    if (size)
        *size = high - low;
    return stl;
}

bool writeStl(const QVector<SceneObject> &objects, const QString &path, QString *detail) { return writeStl(objects, path, 1, detail); }

bool writeStl(const QVector<SceneObject> &objects, const QString &path, float scale, QString *detail, int *triangles, QVector3D *size) {
    const QByteArray data = stlBytes(objects, triangles, scale, size);
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
        *detail = file.errorString();
        return false;
    }
    return true;
}
