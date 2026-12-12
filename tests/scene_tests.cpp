// The scene without a window: the meshes and the Backend's objects,
// selection, undo, and files.

#include <QSignalSpy>
#include <QTest>

#include "backend.h"
#include "meshes.h"

class SceneTests : public QObject {
    Q_OBJECT

private slots:
    void everyKindHasAClosedUnitMesh() {
        QCOMPARE(meshKinds().size(), 6);
        for (const QString &kind : meshKinds()) {
            const Mesh mesh = makeMesh(kind);
            QVERIFY2(!mesh.positions.isEmpty(), qPrintable(kind));
            QCOMPARE(mesh.normals.size(), mesh.positions.size());
            QCOMPARE(mesh.indices.size() % 3, 0);
            for (const QVector3D &p : mesh.positions) {
                // One unit across, centered on the origin.
                QVERIFY2(qAbs(p.x()) <= 0.5001f && qAbs(p.y()) <= 0.5001f && qAbs(p.z()) <= 0.5001f, qPrintable(kind));
            }
            for (qsizetype i = 0; i < mesh.indices.size(); i += 3) {
                const quint32 a = mesh.indices[i], b = mesh.indices[i + 1], c = mesh.indices[i + 2];
                QVERIFY(a < quint32(mesh.positions.size()) && b < quint32(mesh.positions.size())
                        && c < quint32(mesh.positions.size()));
                // Front faces wind counter-clockwise: the face's own normal
                // agrees with the normals at its corners. A triangle squeezed
                // to a point at a pole has no normal to compare.
                const QVector3D face = QVector3D::crossProduct(mesh.positions[b] - mesh.positions[a],
                                                               mesh.positions[c] - mesh.positions[a]);
                if (face.length() < 1e-7f)
                    continue;
                const QVector3D corners = mesh.normals[a] + mesh.normals[b] + mesh.normals[c];
                QVERIFY2(QVector3D::dotProduct(face, corners) > 0, qPrintable(QString("%1, triangle %2").arg(kind).arg(i / 3)));
            }
        }
        QVERIFY(makeMesh("teapot").positions.isEmpty());
    }

    void addNamesAndSelects() {
        Backend backend;
        QSignalSpy counted(&backend, &Backend::countChanged);
        const int first = backend.add("cube", {1, 2, 3});
        const int second = backend.add("cube");
        QCOMPARE(counted.count(), 2);
        QCOMPARE(backend.get(first).value("name").toString(), QString("Cube"));
        QCOMPARE(backend.get(second).value("name").toString(), QString("Cube 2"));
        QCOMPARE(backend.get(first).value("position").value<QVector3D>(), QVector3D(1, 2, 3));
        QCOMPARE(backend.selectedId(), second);
        QCOMPARE(backend.add("teapot"), -1);
        QCOMPARE(backend.count(), 2);
    }

    void selectionWalksAndClears() {
        Backend backend;
        const int a = backend.add("cube"), b = backend.add("sphere");
        backend.selectNext();
        QCOMPARE(backend.selectedId(), a);
        backend.selectPrevious();
        QCOMPARE(backend.selectedId(), b);
        backend.remove(b);
        QCOMPARE(backend.selectedId(), -1);
        QVERIFY(backend.selected().isEmpty());
    }

    void transformReachesTheModel() {
        Backend backend;
        const int id = backend.add("cone");
        QSignalSpy selected(&backend, &Backend::selectedChanged);
        backend.setTransform(id, {1, 0, 0}, {0, 90, 0}, {2, 2, 2});
        QCOMPARE(selected.count(), 1);
        QCOMPARE(backend.data(backend.index(0), Backend::RotationRole).value<QVector3D>(), QVector3D(0, 90, 0));
        QCOMPARE(backend.selected().value("scale").value<QVector3D>(), QVector3D(2, 2, 2));
    }
};

QTEST_MAIN(SceneTests)
#include "scene_tests.moc"
