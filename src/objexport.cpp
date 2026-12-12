#include "objexport.h"

#include <QFileInfo>
#include <QMatrix4x4>
#include <QQuaternion>
#include <QSaveFile>
#include <QSet>

#include "meshes.h"

namespace {
// QString::number never uses the locale, so a Danish desktop still writes
// 0.5 and not 0,5.
QString number(float value) {
    return QString::number(value, 'f', 6);
}

// OBJ and MTL names end at whitespace, and an importer joins equal ones, so
// each object's name is made one word and kept apart from the others.
QString uniqueName(const QString &name, QSet<QString> *taken) {
    QString base = name.simplified().replace(' ', '_');
    if (base.isEmpty())
        base = "object";
    QString candidate = base;
    for (int n = 2; taken->contains(candidate); ++n)
        candidate = QString("%1_%2").arg(base).arg(n);
    taken->insert(candidate);
    return candidate;
}
} // namespace

QString mtlPathFor(const QString &objPath) {
    const QFileInfo info(objPath);
    if (info.suffix().compare("obj", Qt::CaseInsensitive) == 0)
        return objPath.left(objPath.size() - 3) + "mtl";
    return objPath + ".mtl";
}

ObjCounts countObj(const QVector<SceneObject> &objects) {
    ObjCounts counts;
    for (const SceneObject &object : objects) {
        const Mesh mesh = makeMesh(object.kind);
        counts.vertices += int(mesh.positions.size());
        counts.triangles += int(mesh.indices.size() / 3);
    }
    return counts;
}

bool writeObj(const QVector<SceneObject> &objects, const QString &objPath, QString *detail) {
    const QString mtlPath = mtlPathFor(objPath);
    QString obj = "# Omablend\nmtllib " + QFileInfo(mtlPath).fileName() + "\n";
    QString mtl = "# Omablend\n";
    QSet<QString> names;
    int base = 1; // OBJ indices count from 1 across the whole file.
    for (const SceneObject &object : objects) {
        const QString name = uniqueName(object.name, &names);
        const QColor color = object.color.toRgb();
        mtl += QString("\nnewmtl %1\nKa 0 0 0\nKd %2 %3 %4\nKs 0 0 0\nd %5\nillum 1\n")
                   .arg(name, number(color.redF()), number(color.greenF()), number(color.blueF()),
                        number(color.alphaF()));

        // Scale, then rotate, then translate, as Qt Quick 3D's Node does.
        const QQuaternion rotation = QQuaternion::fromEulerAngles(object.rotation);
        QMatrix4x4 model;
        model.translate(object.position);
        model.rotate(rotation);
        model.scale(object.scale);

        // Normals take the inverse transpose, which for a rotation after a
        // scale is the rotation after dividing by the scale: a sphere
        // squashed flat gets normals that point up and down, not sideways.
        // Written as the cofactor, scaled by the determinant's sign, so a
        // zero scale doesn't divide by zero and a mirror keeps normals out.
        const QVector3D s = object.scale;
        const float determinant = s.x() * s.y() * s.z();
        const float sign = determinant < 0 ? -1.0f : 1.0f;
        const QVector3D cofactor(s.y() * s.z() * sign, s.x() * s.z() * sign, s.x() * s.y() * sign);

        const Mesh mesh = makeMesh(object.kind);
        obj += "\no " + name + "\nusemtl " + name + "\n";
        for (const QVector3D &p : mesh.positions) {
            const QVector3D v = model.map(p);
            obj += "v " + number(v.x()) + ' ' + number(v.y()) + ' ' + number(v.z()) + '\n';
        }
        for (const QVector3D &n : mesh.normals) {
            QVector3D normal = rotation.rotatedVector(n * cofactor);
            // Squashed to a line or a point, a surface has no direction left;
            // keep the rotated one rather than writing a zero normal.
            if (normal.lengthSquared() < 1e-12f)
                normal = rotation.rotatedVector(n);
            normal.normalize();
            obj += "vn " + number(normal.x()) + ' ' + number(normal.y()) + ' ' + number(normal.z()) + '\n';
        }
        // A mirroring scale turns the triangles inside out, so they are wound
        // the other way to keep their front faces outside.
        const bool mirrored = determinant < 0;
        for (qsizetype i = 0; i + 2 < mesh.indices.size(); i += 3) {
            const int a = base + int(mesh.indices[i]);
            const int b = base + int(mesh.indices[mirrored ? i + 2 : i + 1]);
            const int c = base + int(mesh.indices[mirrored ? i + 1 : i + 2]);
            obj += QString("f %1//%1 %2//%2 %3//%3\n").arg(a).arg(b).arg(c);
        }
        base += int(mesh.positions.size());
    }

    // Both files are written to temporary ones first and only then put in
    // place, so a failure leaves neither half-written.
    QSaveFile mtlFile(mtlPath), objFile(objPath);
    mtlFile.setDirectWriteFallback(false);
    objFile.setDirectWriteFallback(false);
    for (QSaveFile *file : {&mtlFile, &objFile}) {
        if (!file->open(QIODevice::WriteOnly)) {
            *detail = file->errorString();
            return false;
        }
    }
    if (mtlFile.write(mtl.toUtf8()) < 0) {
        *detail = mtlFile.errorString();
        return false;
    }
    if (objFile.write(obj.toUtf8()) < 0) {
        *detail = objFile.errorString();
        return false;
    }
    for (QSaveFile *file : {&mtlFile, &objFile}) {
        if (!file->commit()) {
            *detail = file->errorString();
            return false;
        }
    }
    return true;
}
