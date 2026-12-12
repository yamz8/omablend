// The scene without a window: the meshes and the Backend's objects,
// selection, undo, and files.

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQuaternion>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <climits>
#include <cmath>
#include <algorithm>
#include <functional>
#include <QMatrix4x4>

#include "backend.h"
#include "filepicker.h"
#include "meshes.h"
#include "objexport.h"
#include "translator.h"

namespace {
// Answers in place of the desktop's dialog: it remembers what was asked, and
// the test answers through its signals.
class FakePicker : public FilePicker {
public:
    using FilePicker::FilePicker;
    void openScene(const QString &folder) override { asked = "open", suggested = folder; }
    void saveScene(const QString &path) override { asked = "save", suggested = path; }
    void exportObj(const QString &path) override { asked = "export", suggested = path; }
    void importObj(const QString &folder) override { asked = "import", suggested = folder; }
    void exportGltf(const QString &path) override { asked = "export", suggested = path; }
    void exportStl(const QString &path) override { asked = "export", suggested = path; }
    void saveRender(const QString &path) override { asked = "render", suggested = path; }
    QString asked, suggested;
};

bool write(const QString &path, const QByteArray &data) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

QByteArray read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// The scene's objects without their ids, which are the running app's. A
// parent is an id too, so it becomes its row, counting from 1 (0 is none):
// two scenes then compare equal however each numbered its objects.
QVector<SceneObject> withoutIds(QVector<SceneObject> objects) {
    const QVector<int> parents = parentRows(objects);
    for (qsizetype row = 0; row < objects.size(); ++row) {
        objects[row].id = 0;
        objects[row].parent = parents[row] + 1;
    }
    return objects;
}

struct Obj {
    QVector<QVector3D> positions, normals;
    QVector<QVector<int>> faces;   // Each corner's position, counted from 0.
    QVector<QVector<int>> normalsOf; // And each corner's normal.
    QStringList groups, materials, lines;
};

Obj parseObj(const QString &path) {
    Obj obj;
    obj.lines = QString::fromUtf8(read(path)).split('\n');
    for (const QString &line : std::as_const(obj.lines)) {
        const QStringList parts = line.split(' ', Qt::SkipEmptyParts);
        if (parts.isEmpty())
            continue;
        if (parts[0] == "v" || parts[0] == "vn") {
            const QVector3D v(parts[1].toFloat(), parts[2].toFloat(), parts[3].toFloat());
            (parts[0] == "v" ? obj.positions : obj.normals) << v;
        } else if (parts[0] == "f") {
            QVector<int> face, normals;
            for (int i = 1; i < parts.size(); ++i) {
                face << parts[i].section('/', 0, 0).toInt() - 1;
                normals << parts[i].section('/', 2, 2).toInt() - 1;
            }
            obj.faces << face;
            obj.normalsOf << normals;
        } else if (parts[0] == "o") {
            obj.groups << parts[1];
        } else if (parts[0] == "usemtl") {
            obj.materials << parts[1];
        }
    }
    return obj;
}

bool near(const QVector3D &a, const QVector3D &b) { return (a - b).length() < 1e-4f; }

QVector3D position(const Backend &backend, int id) { return backend.get(id).value("position").value<QVector3D>(); }
QVector3D rotation(const Backend &backend, int id) { return backend.get(id).value("rotation").value<QVector3D>(); }
} // namespace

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

    void severalObjectsCanBeSelected() {
        Backend backend;
        const int a = backend.add("cube"), b = backend.add("sphere"), c = backend.add("cone");
        QSignalSpy selection(&backend, &Backend::selectionChanged);
        QSignalSpy active(&backend, &Backend::selectedChanged);
        auto role = [&](int row, int role) { return backend.data(backend.index(row), role).toBool(); };

        // Toggling adds an object and makes it active; the rows say which
        // are selected and which is active.
        backend.select(a);
        backend.toggleSelected(c);
        QCOMPARE(backend.selectedIds(), (QList<int>{a, c}));
        QCOMPARE(backend.selectedCount(), 2);
        QCOMPARE(backend.selectedId(), c);
        QCOMPARE(backend.selected().value("name").toString(), QString("Cone"));
        QVERIFY(role(0, Backend::SelectedRole) && !role(1, Backend::SelectedRole) && role(2, Backend::SelectedRole));
        QVERIFY(!role(0, Backend::ActiveRole) && role(2, Backend::ActiveRole));
        QCOMPARE(backend.roleNames().value(Backend::ActiveRole), QByteArray("itemActive"));
        QCOMPARE(backend.roleNames().value(Backend::VisibleRole), QByteArray("itemVisible"));
        QVERIFY(selection.count() >= 2 && active.count() >= 2);

        // Toggling the active one out leaves the first of the rest active.
        backend.toggleSelected(c);
        QCOMPARE(backend.selectedIds(), QList<int>{a});
        QCOMPARE(backend.selectedId(), a);
        backend.toggleSelected(a);
        QCOMPARE(backend.selectedCount(), 0);
        QCOMPARE(backend.selectedId(), -1);

        // Several at once, replacing or added; the active one stays when it
        // is still selected. Unknown ids are passed over.
        backend.select(b);
        backend.selectObjects({c, 99}, true);
        QCOMPARE(backend.selectedIds(), (QList<int>{b, c}));
        QCOMPARE(backend.selectedId(), b);
        backend.selectObjects({a, c});
        QCOMPARE(backend.selectedIds(), (QList<int>{a, c}));
        QCOMPARE(backend.selectedId(), a);
        backend.selectObjects({});
        QCOMPARE(backend.selectedId(), -1);

        // All, or one alone again.
        backend.select(c);
        backend.selectAll();
        QCOMPARE(backend.selectedIds(), (QList<int>{a, b, c}));
        QCOMPARE(backend.selectedId(), c);
        backend.selectNext();
        QCOMPARE(backend.selectedIds(), QList<int>{a});
        backend.selectAll();
        backend.select(b);
        QCOMPARE(backend.selectedIds(), QList<int>{b});

        // Removing what is selected leaves the rest.
        backend.selectAll();
        backend.remove(a);
        QCOMPARE(backend.selectedIds(), (QList<int>{b, c}));
        // None of it is an undo step.
        backend.undo();
        backend.undo();
        QCOMPARE(backend.count(), 2);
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

    void undoAndRedoAnAdd() {
        Backend backend;
        QSignalSpy undoChanged(&backend, &Backend::undoChanged);
        QVERIFY(!backend.canUndo() && !backend.canRedo());
        const int id = backend.add("cube");
        QVERIFY(backend.canUndo());
        QVERIFY(undoChanged.count() > 0);
        backend.undo();
        QCOMPARE(backend.count(), 0);
        QCOMPARE(backend.selectedId(), -1);
        QVERIFY(!backend.canUndo() && backend.canRedo());
        backend.redo();
        QCOMPARE(backend.count(), 1);
        QCOMPARE(backend.objects().first().id, id);
        QVERIFY(backend.canUndo() && !backend.canRedo());
    }

    void aCopyIsNamedAfterItsOriginal() {
        Backend backend;
        const int leg = backend.add("cube");
        backend.rename(leg, "Leg");
        const int second = backend.duplicate(leg);
        QCOMPARE(backend.objects().last().name, QString("Leg 2"));
        // A copy of a copy counts on, and the selection's copies do too.
        backend.duplicate(second);
        QCOMPARE(backend.objects().last().name, QString("Leg 3"));
        backend.select(leg);
        backend.duplicateSelected();
        QCOMPARE(backend.objects().last().name, QString("Leg 4"));
        // An object still under its kind's name copies as it always did.
        backend.duplicate(backend.add("sphere"));
        QCOMPARE(backend.objects().last().name, QString("Sphere 2"));
    }

    void everyChangeIsOneStep() {
        Backend backend;
        const int id = backend.add("cube");
        const QVector<SceneObject> added = backend.objects();
        const int copy = backend.duplicate(id);
        backend.rename(copy, "Copy");
        backend.setColor(copy, QColor("#ff0000"));
        backend.setTransform(copy, {1, 2, 3}, {0, 45, 0}, {2, 1, 1});
        backend.remove(id);
        const QVector<SceneObject> done = backend.objects();
        for (int step = 0; step < 5; ++step)
            backend.undo();
        QCOMPARE(backend.objects(), added);
        QVERIFY(backend.canUndo()); // The add itself.
        for (int step = 0; step < 5; ++step)
            backend.redo();
        QCOMPARE(backend.objects(), done);
        QVERIFY(!backend.canRedo());
    }

    void oneUndoTakesBackEachChange() {
        // Each change on its own, so a step that recorded the scene after
        // the change instead of before can't hide behind its neighbours.
        QTemporaryDir dir;
        const QVector3D position(1, 2, 3), rotation(0, 45, 0), scale(2, 1, 1);
        const QList<std::function<void(Backend &, int)>> changes{
            [&](Backend &b, int id) { b.setTransform(id, position, rotation, scale); },
            [](Backend &b, int id) { b.rename(id, "Box"); },
            [](Backend &b, int id) { b.setColor(id, Qt::red); },
            [](Backend &b, int id) { b.duplicate(id); },
            [](Backend &b, int id) { b.remove(id); },
        };
        for (qsizetype i = 0; i < changes.size(); ++i) {
            Backend backend;
            const int id = backend.add("cube", {0.5f, 0, 0});
            QVERIFY(backend.saveAs(dir.filePath("step.omablend")));
            const QVector<SceneObject> saved = backend.objects();
            changes[i](backend, id);
            QVERIFY2(backend.objects() != saved, qPrintable(QString("change %1").arg(i)));
            backend.undo();
            QVERIFY2(backend.objects() == saved, qPrintable(QString("change %1").arg(i)));
            QVERIFY(!backend.dirty());
        }
    }

    void unchangingCallsAreNoSteps() {
        Backend backend;
        const int id = backend.add("cube");
        backend.undo();
        backend.redo();
        backend.rename(id, "Cube");
        backend.rename(id, "   ");
        backend.setColor(id, QColor("#b8bcc4"));
        backend.setColor(id, QColor());
        backend.setTransform(id, {}, {}, {1, 1, 1});
        backend.remove(12345);
        backend.commitTransform(id);
        backend.cancelTransform(id);
        // Redo survives only if none of those was a step.
        QVERIFY(!backend.canRedo());
        backend.undo();
        QVERIFY(!backend.canUndo());
        QVERIFY(backend.canRedo());
    }

    void aNewChangeDropsRedo() {
        Backend backend;
        backend.add("cube");
        backend.undo();
        QVERIFY(backend.canRedo());
        backend.add("sphere");
        QVERIFY(!backend.canRedo());
    }

    void aDragIsOneStep() {
        Backend backend;
        const int id = backend.add("cube");
        for (int x = 1; x <= 5; ++x)
            backend.previewTransform(id, {float(x), 0, 0}, {}, {1, 1, 1});
        QCOMPARE(backend.get(id).value("position").value<QVector3D>(), QVector3D(5, 0, 0));
        backend.commitTransform(id);
        backend.undo();
        QCOMPARE(backend.get(id).value("position").value<QVector3D>(), QVector3D(0, 0, 0));
        QCOMPARE(backend.count(), 1); // Only the drag came back, not the add.
        backend.redo();
        QCOMPARE(backend.get(id).value("position").value<QVector3D>(), QVector3D(5, 0, 0));
    }

    void aDragOfSeveralIsOneStep() {
        Backend backend;
        const int a = backend.add("cube"), b = backend.add("sphere");
        const QVector<SceneObject> before = backend.objects();
        backend.previewTransforms({{a, {1, 0, 0}, {}, {1, 1, 1}}, {b, {2, 0, 0}, {}, {1, 1, 1}}});
        QVERIFY(backend.dirty());
        backend.previewTransforms({{a, {3, 0, 0}, {}, {1, 1, 1}}, {b, {4, 0, 0}, {}, {2, 2, 2}}});
        backend.commitTransforms();
        QCOMPARE(backend.get(b).value("scale").value<QVector3D>(), QVector3D(2, 2, 2));
        backend.undo();
        QCOMPARE(backend.objects(), before);
        backend.redo();
        QCOMPARE(backend.get(a).value("position").value<QVector3D>(), QVector3D(3, 0, 0));
        backend.undo();

        // Cancelled, both go back and no step is left.
        backend.previewTransforms({{a, {1, 0, 0}, {}, {1, 1, 1}}, {b, {2, 0, 0}, {}, {1, 1, 1}}});
        backend.cancelTransforms();
        QCOMPARE(backend.objects(), before);
        QVERIFY(backend.canRedo());
        // Cancelling by either object's id does the same.
        backend.previewTransforms({{a, {1, 0, 0}, {}, {1, 1, 1}}, {b, {2, 0, 0}, {}, {1, 1, 1}}});
        backend.cancelTransform(b);
        QCOMPARE(backend.objects(), before);
        // Undo mid-drag takes back the drag alone.
        backend.previewTransforms({{a, {1, 0, 0}, {}, {1, 1, 1}}, {b, {2, 0, 0}, {}, {1, 1, 1}}});
        backend.undo();
        QCOMPARE(backend.objects(), before);
        QVERIFY(backend.canRedo());
        // A drag of other objects ends the first as a step of its own.
        backend.previewTransforms({{a, {1, 0, 0}, {}, {1, 1, 1}}, {b, {2, 0, 0}, {}, {1, 1, 1}}});
        backend.previewTransform(a, {5, 0, 0}, {}, {1, 1, 1});
        backend.commitTransform(a);
        backend.undo();
        QCOMPARE(backend.get(a).value("position").value<QVector3D>(), QVector3D(1, 0, 0));
        QCOMPARE(backend.get(b).value("position").value<QVector3D>(), QVector3D(2, 0, 0));
        backend.undo();
        QCOMPARE(backend.objects(), before);
    }

    void cancelingADragLeavesNoStep() {
        Backend backend;
        const int id = backend.add("cube", {1, 1, 1});
        backend.undo();
        backend.redo();
        QSignalSpy selected(&backend, &Backend::selectedChanged);
        backend.previewTransform(id, {4, 4, 4}, {0, 30, 0}, {2, 2, 2});
        backend.cancelTransform(id);
        QCOMPARE(backend.get(id).value("position").value<QVector3D>(), QVector3D(1, 1, 1));
        QCOMPARE(backend.get(id).value("scale").value<QVector3D>(), QVector3D(1, 1, 1));
        QCOMPARE(selected.count(), 2); // Moved, and moved back.
        // No step: the next undo takes back the add.
        QVERIFY(!backend.canRedo());
        backend.undo();
        QCOMPARE(backend.count(), 0);
    }

    void undoInADragTakesBackOnlyTheDrag() {
        Backend backend;
        const int id = backend.add("cube");
        backend.previewTransform(id, {3, 0, 0}, {}, {1, 1, 1});
        backend.undo();
        QCOMPARE(backend.count(), 1);
        QCOMPARE(backend.get(id).value("position").value<QVector3D>(), QVector3D(0, 0, 0));
        backend.commitTransform(id); // The drag is over: nothing to commit.
        backend.undo();
        QCOMPARE(backend.count(), 0);
    }

    void anotherChangeEndsADrag() {
        Backend backend;
        const int id = backend.add("cube");
        backend.previewTransform(id, {3, 0, 0}, {}, {1, 1, 1});
        backend.rename(id, "Box");
        backend.undo();
        QCOMPARE(backend.get(id).value("name").toString(), QString("Cube"));
        QCOMPARE(backend.get(id).value("position").value<QVector3D>(), QVector3D(3, 0, 0));
        backend.undo();
        QCOMPARE(backend.get(id).value("position").value<QVector3D>(), QVector3D(0, 0, 0));
    }

    void undoingARemovalSelectsWhatCameBack() {
        Backend backend;
        const int a = backend.add("cube"), b = backend.add("sphere"), c = backend.add("cone");
        backend.remove(b);
        QCOMPARE(backend.selectedId(), c);
        backend.undo();
        QCOMPARE(backend.selectedId(), b);
        QCOMPARE(backend.objects()[0].id, a);
        QCOMPARE(backend.objects()[1].id, b); // Back where it was.
        QCOMPARE(backend.objects()[2].id, c);
        backend.redo();
        QCOMPARE(backend.count(), 2);
        QCOMPARE(backend.selectedId(), c);
    }

    void removingDuplicatingAndColoringSeveral() {
        Backend backend;
        const int a = backend.add("cube"), b = backend.add("sphere"), c = backend.add("cone");
        backend.select(a);
        backend.toggleSelected(c);

        // A color for all of them is one step; one already that color, or
        // none selected, changes nothing.
        backend.setColors(backend.selectedIds(), QColor("#ff0000"));
        QCOMPARE(backend.get(a).value("color").value<QColor>(), QColor("#ff0000"));
        QCOMPARE(backend.get(c).value("color").value<QColor>(), QColor("#ff0000"));
        QVERIFY(backend.get(b).value("color").value<QColor>() != QColor("#ff0000"));
        backend.undo();
        QVERIFY(backend.get(a).value("color").value<QColor>() != QColor("#ff0000"));
        QVERIFY(backend.get(c).value("color").value<QColor>() != QColor("#ff0000"));
        backend.redo();
        QVERIFY(!backend.canRedo());
        backend.setColors(backend.selectedIds(), QColor("#ff0000"));
        backend.setColors({}, QColor("#00ff00"));
        QVERIFY(!backend.canRedo());
        backend.undo();
        QVERIFY(backend.get(a).value("color").value<QColor>() != QColor("#ff0000"));
        backend.redo();

        // Duplicating copies each, as one step, and the copies are selected,
        // the active one's copy active.
        const QList<int> copies = backend.duplicateSelected();
        QCOMPARE(copies.size(), 2);
        QCOMPARE(backend.count(), 5);
        QCOMPARE(backend.selectedIds(), copies);
        QCOMPARE(backend.selectedId(), copies[1]);
        QCOMPARE(backend.get(copies[0]).value("kind").toString(), QString("cube"));
        QCOMPARE(backend.get(copies[1]).value("color").value<QColor>(), QColor("#ff0000"));
        backend.undo();
        QCOMPARE(backend.count(), 3);
        // The originals are selected again, as they were.
        QCOMPARE(backend.selectedIds(), (QList<int>{a, c}));
        QCOMPARE(backend.selectedId(), c);

        // Removing them is one step, and undo brings them all back, selected,
        // where they were in the list.
        backend.removeSelected();
        QCOMPARE(backend.count(), 1);
        QCOMPARE(backend.selectedCount(), 0);
        backend.undo();
        QCOMPARE(backend.count(), 3);
        QCOMPARE(backend.objects()[0].id, a);
        QCOMPARE(backend.objects()[2].id, c);
        QCOMPARE(backend.selectedIds(), (QList<int>{a, c}));
        QCOMPARE(backend.selectedId(), c);
        backend.redo();
        QCOMPARE(backend.count(), 1);
        QCOMPARE(backend.selectedCount(), 0);

        // With nothing selected none of them does anything.
        QVERIFY(backend.duplicateSelected().isEmpty());
        backend.removeSelected();
        QCOMPARE(backend.count(), 1);
        QVERIFY(!backend.canRedo());
    }

    void hidingAndShowing() {
        Backend backend;
        const int a = backend.add("cube"), b = backend.add("sphere"), c = backend.add("cone");
        backend.selectAll();
        backend.toggleSelected(b);
        QVERIFY(backend.data(backend.index(0), Backend::VisibleRole).toBool());
        QVERIFY(backend.get(a).value("visible").toBool());

        // Hiding the selection is one step, and leaves nothing selected.
        backend.hideSelected();
        QVERIFY(!backend.get(a).value("visible").toBool());
        QVERIFY(backend.get(b).value("visible").toBool());
        QVERIFY(!backend.get(c).value("visible").toBool());
        QVERIFY(!backend.data(backend.index(0), Backend::VisibleRole).toBool());
        QCOMPARE(backend.selectedCount(), 0);
        // A hidden object can still be selected, but A passes over it, and
        // edit mode won't take it.
        backend.select(a);
        QCOMPARE(backend.selectedId(), a);
        backend.setEditing(true);
        QVERIFY(!backend.editing());
        backend.selectAll();
        QCOMPARE(backend.selectedIds(), QList<int>{b});
        backend.undo();
        QVERIFY(backend.get(a).value("visible").toBool());
        QVERIFY(backend.get(c).value("visible").toBool());
        // Redo hides them again, and takes them out of the selection as
        // hiding did.
        backend.selectObjects({a, b, c});
        backend.redo();
        QCOMPARE(backend.selectedIds(), QList<int>{b});

        // Showing everything is one step; with nothing hidden, none.
        backend.showAll();
        QVERIFY(backend.get(a).value("visible").toBool() && backend.get(c).value("visible").toBool());
        backend.showAll();
        backend.select(a);
        backend.undo();
        QVERIFY(!backend.get(a).value("visible").toBool());
        QVERIFY(!backend.selectedIds().contains(a));
        backend.redo();

        // One at a time, as the list's eye does. Hiding the edited object
        // leaves edit mode.
        backend.select(b);
        backend.setEditing(true);
        backend.setVisible(b, false);
        QVERIFY(!backend.editing());
        QCOMPARE(backend.selectedCount(), 0);
        backend.setVisible(b, false);
        backend.undo();
        QVERIFY(backend.get(b).value("visible").toBool());
        backend.undo();
        QVERIFY(!backend.get(a).value("visible").toBool());
    }

    void hidingMarksTheSceneUnsaved() {
        QTemporaryDir dir;
        Backend backend;
        const int id = backend.add("cube");
        QVERIFY(backend.saveAs(dir.filePath("a.omablend")));
        backend.hideSelected();
        QVERIFY(backend.dirty());
        backend.undo();
        QVERIFY(!backend.dirty());
        backend.setVisible(id, false);
        backend.setVisible(id, true);
        QVERIFY(!backend.dirty());
    }

    void undoingAnAddGoesBackToTheSelectionBefore() {
        Backend backend;
        const int a = backend.add("cube");
        backend.add("sphere");
        backend.undo();
        QCOMPARE(backend.selectedId(), a);
    }

    void undoKeepsTheRowsThatStay() {
        // The viewport keeps a delegate per row: undo must not reset the model.
        Backend backend;
        const int id = backend.add("cube");
        backend.add("sphere");
        backend.rename(id, "Box");
        QSignalSpy reset(&backend, &QAbstractItemModel::modelReset);
        QSignalSpy data(&backend, &QAbstractItemModel::dataChanged);
        QSignalSpy removed(&backend, &QAbstractItemModel::rowsRemoved);
        backend.undo();
        QCOMPARE(reset.count(), 0);
        QVERIFY(data.count() > 0);
        backend.undo();
        QCOMPARE(reset.count(), 0);
        QCOMPARE(removed.count(), 1);
    }

    void dirtyFollowsContent() {
        QTemporaryDir dir;
        Backend backend;
        QSignalSpy dirtyChanged(&backend, &Backend::dirtyChanged);
        QVERIFY(!backend.dirty());
        const int id = backend.add("cube");
        QVERIFY(backend.dirty());
        backend.undo();
        QVERIFY(!backend.dirty());
        backend.redo();
        QVERIFY(backend.saveAs(dir.filePath("a.omablend")));
        QVERIFY(!backend.dirty());
        backend.previewTransform(id, {1, 0, 0}, {}, {1, 1, 1});
        QVERIFY(backend.dirty());
        backend.cancelTransform(id);
        QVERIFY(!backend.dirty());
        backend.rename(id, "Box");
        backend.rename(id, "Cube");
        QVERIFY(!backend.dirty()); // Two edits, the same content.
        backend.setColor(id, QColor::fromHsl(0, 255, 128));
        QVERIFY(backend.dirty());
        backend.undo();
        QVERIFY(!backend.dirty());
        QVERIFY(dirtyChanged.count() >= 6);
    }

    void saveAndOpenRoundTrip() {
        QTemporaryDir dir;
        const QString path = dir.filePath("scene.omablend");
        Backend backend;
        const int id = backend.add("torus", {0.1f, -2.5f, 3});
        backend.setTransform(id, {0.1f, -2.5f, 3}, {10, 20.5f, -30}, {1, 0.3f, 2});
        backend.setColor(id, QColor(10, 20, 30, 128));
        backend.rename(id, "Ring \"one\"");
        backend.add("plane");
        QSignalSpy fileChanged(&backend, &Backend::fileChanged);
        QVERIFY(backend.saveAs(path));
        QCOMPARE(fileChanged.count(), 1);
        QCOMPARE(backend.filePath(), path);
        QCOMPARE(backend.fileName(), QString("scene.omablend"));

        const QJsonObject root = QJsonDocument::fromJson(read(path)).object();
        QCOMPARE(root.value("format").toString(), QString("omablend"));
        QCOMPARE(root.value("version").toInt(), 2);
        // Floats are written as the shortest decimal that reads back the same.
        QVERIFY(read(path).contains("0.1,"));

        Backend other;
        other.add("cube");
        QVERIFY(other.open(path));
        QCOMPARE(withoutIds(other.objects()), withoutIds(backend.objects()));
        QCOMPARE(other.filePath(), path);
        QVERIFY(!other.dirty());
        QVERIFY(!other.canUndo());
        QCOMPARE(other.selectedId(), -1);
        // Ids carry on rather than start over.
        QVERIFY(other.objects().first().id > 1);
    }

    void hiddenObjectsRoundTrip() {
        QTemporaryDir dir;
        const QString path = dir.filePath("scene.omablend");
        Backend backend;
        backend.add("cube");
        const int hidden = backend.add("sphere");
        QVERIFY(backend.saveAs(path));
        // A scene with nothing hidden doesn't mention it.
        QVERIFY(!read(path).contains("visible"));
        backend.setVisible(hidden, false);
        QVERIFY(backend.save());
        const QJsonArray objects = QJsonDocument::fromJson(read(path)).object().value("objects").toArray();
        QVERIFY(!objects[0].toObject().contains("visible"));
        QCOMPARE(objects[1].toObject().value("visible"), QJsonValue(false));
        QCOMPARE(QJsonDocument::fromJson(read(path)).object().value("version").toInt(), 2);

        Backend other;
        QVERIFY(other.open(path));
        QCOMPARE(withoutIds(other.objects()), withoutIds(backend.objects()));
        QVERIFY(other.objects()[0].visible);
        QVERIFY(!other.objects()[1].visible);
        QVERIFY(!other.dirty());

        // Saying it is visible is the same as saying nothing.
        QByteArray shown = read(path).replace("\"visible\": false", "\"visible\": true");
        QVERIFY(write(path, shown));
        QVERIFY(other.open(path));
        QVERIFY(other.objects()[1].visible);
    }

    void saveNeedsAFile() {
        QTemporaryDir dir;
        Backend backend;
        QSignalSpy errorChanged(&backend, &Backend::errorChanged);
        QVERIFY(!backend.save());
        QVERIFY(!backend.error().isEmpty());
        QCOMPARE(backend.errorKind().kind, SceneError::NoFile);
        QVERIFY(backend.saveAs(dir.filePath("a.omablend")));
        QVERIFY(backend.error().isEmpty());
        QCOMPARE(errorChanged.count(), 2);
        backend.add("cube");
        QVERIFY(backend.save());
        QVERIFY(!backend.dirty());
        QVERIFY(read(dir.filePath("a.omablend")).contains("\"cube\""));
    }

    void aFailedSaveLeavesTheFileAlone() {
        // With no direct-write fallback, a folder Omablend can't make its
        // temporary file in fails the save instead of rewriting in place.
        QTemporaryDir dir;
        const QString path = dir.filePath("locked/scene.omablend");
        QVERIFY(QDir().mkpath(dir.filePath("locked")));
        QVERIFY(write(path, "precious"));
        QVERIFY(QFile::setPermissions(dir.filePath("locked"), QFile::ReadOwner | QFile::ExeOwner));
        QVERIFY(QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner));
        Backend backend;
        backend.add("cube");
        const bool saved = backend.saveAs(path);
        QFile::setPermissions(dir.filePath("locked"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        QVERIFY(!saved);
        QCOMPARE(backend.errorKind().kind, SceneError::SaveFailed);
        QVERIFY(backend.error().contains("scene.omablend"));
        QCOMPARE(read(path), QByteArray("precious"));
        QVERIFY(backend.dirty());
        QVERIFY(backend.filePath().isEmpty());
    }

    void openRejectsWhatIsNotAScene_data() {
        QTest::addColumn<QByteArray>("contents");
        QTest::addColumn<int>("kind");
        const QByteArray cube = R"("name": "Cube", "kind": "cube", "position": [0, 0, 0], "rotation": [0, 0, 0], "scale": [1, 1, 1], "color": "#ffffff")";
        auto scene = [](const QByteArray &object) {
            return R"({"format": "omablend", "version": 1, "objects": [{)" + object + "}]}";
        };
        QTest::newRow("not JSON") << QByteArray("{ nope") << int(SceneError::NotJson);
        QTest::newRow("not an object") << QByteArray("[1, 2]") << int(SceneError::NotAScene);
        QTest::newRow("another format") << QByteArray(R"({"format": "blend", "version": 1, "objects": []})") << int(SceneError::NotAScene);
        QTest::newRow("no version") << QByteArray(R"({"format": "omablend", "objects": []})") << int(SceneError::NotAScene);
        QTest::newRow("version 0") << QByteArray(R"({"format": "omablend", "version": 0, "objects": []})") << int(SceneError::NotAScene);
        QTest::newRow("newer version") << QByteArray(R"({"format": "omablend", "version": 3, "objects": []})") << int(SceneError::NewerVersion);
        QTest::newRow("no objects") << QByteArray(R"({"format": "omablend", "version": 1})") << int(SceneError::NotAScene);
        QTest::newRow("unknown kind") << scene(QByteArray(cube).replace("\"cube\"", "\"teapot\"")) << int(SceneError::UnknownKind);
        QTest::newRow("no kind") << scene(QByteArray(cube).replace("\"kind\"", "\"sort\"")) << int(SceneError::BadField);
        QTest::newRow("no name") << scene(QByteArray(cube).replace("\"Cube\"", "\"\"")) << int(SceneError::BadField);
        QTest::newRow("short position") << scene(QByteArray(cube).replace("[0, 0, 0], \"rotation\"", "[0, 0], \"rotation\"")) << int(SceneError::BadField);
        QTest::newRow("text scale") << scene(QByteArray(cube).replace("[1, 1, 1]", "[1, \"1\", 1]")) << int(SceneError::BadField);
        QTest::newRow("bad color") << scene(QByteArray(cube).replace("#ffffff", "#ggg")) << int(SceneError::BadField);
        QTest::newRow("named color") << scene(QByteArray(cube).replace("#ffffff", "red")) << int(SceneError::BadField);
        QTest::newRow("text visible") << scene(QByteArray(cube) + R"(, "visible": "no")") << int(SceneError::BadField);
        QTest::newRow("object not an object") << QByteArray(R"({"format": "omablend", "version": 1, "objects": [3]})") << int(SceneError::BadField);
        QTest::newRow("text metallic") << scene(QByteArray(cube) + R"(, "metallic": "1")") << int(SceneError::BadField);
        QTest::newRow("metallic over 1") << scene(QByteArray(cube) + R"(, "metallic": 1.5)") << int(SceneError::BadField);
        QTest::newRow("negative roughness") << scene(QByteArray(cube) + R"(, "roughness": -0.1)") << int(SceneError::BadField);
        QTest::newRow("negative emission") << scene(QByteArray(cube) + R"(, "emission": -1)") << int(SceneError::BadField);
        QTest::newRow("huge emission") << scene(QByteArray(cube) + R"(, "emission": 1e9)") << int(SceneError::BadField);
        QTest::newRow("null emission") << scene(QByteArray(cube) + R"(, "emission": null)") << int(SceneError::BadField);
        QTest::newRow("unknown shading") << scene(QByteArray(cube) + R"(, "shading": "glossy")") << int(SceneError::BadField);
        QTest::newRow("number shading") << scene(QByteArray(cube) + R"(, "shading": 1)") << int(SceneError::BadField);
    }

    void openRejectsWhatIsNotAScene() {
        QFETCH(QByteArray, contents);
        QFETCH(int, kind);
        QTemporaryDir dir;
        const QString saved = dir.filePath("mine.omablend");
        const QString bad = dir.filePath("bad.omablend");
        QVERIFY(write(bad, contents));
        Backend backend;
        backend.add("cube");
        QVERIFY(backend.saveAs(saved));
        const int id = backend.add("sphere");
        const QVector<SceneObject> before = backend.objects();
        QSignalSpy reset(&backend, &QAbstractItemModel::modelReset);
        QVERIFY(!backend.open(bad));
        QCOMPARE(backend.errorKind().kind, SceneError::Kind(kind));
        QVERIFY(backend.error().startsWith("bad.omablend"));
        // The scene, its file, its undo, and the selection are as they were.
        QCOMPARE(backend.objects(), before);
        QCOMPARE(reset.count(), 0);
        QCOMPARE(backend.filePath(), saved);
        QVERIFY(backend.dirty());
        QVERIFY(backend.canUndo());
        QCOMPARE(backend.selectedId(), id);
    }

    void openingAMissingFileSaysSo() {
        QTemporaryDir dir;
        Backend backend;
        QVERIFY(!backend.open(dir.filePath("gone.omablend")));
        QCOMPARE(backend.errorKind().kind, SceneError::ReadFailed);
        QVERIFY(backend.error().contains("gone.omablend"));
    }

    void anErrorClearsOnTheNextSuccess() {
        QTemporaryDir dir;
        Backend backend;
        QVERIFY(!backend.open(dir.filePath("gone.omablend")));
        QVERIFY(backend.saveAs(dir.filePath("here.omablend")));
        QVERIFY(backend.error().isEmpty());
        QVERIFY(backend.save());
        QVERIFY(!backend.open(dir.filePath("gone.omablend")));
        QVERIFY(backend.open(dir.filePath("here.omablend")));
        QVERIFY(backend.error().isEmpty());
    }

    void theErrorFollowsTheLanguage() {
        QTemporaryDir dir;
        const QString language = dir.filePath("language");
        QVERIFY(write(language, "da\n"));
        Translator translator(language);
        QCoreApplication::installTranslator(&translator);
        Backend backend;
        connect(&translator, &Translator::changed, &backend, &Backend::errorChanged);
        QVERIFY(!backend.save());
        QCOMPARE(backend.error(), QString("Vælg først, hvor scenen skal gemmes."));
        QSignalSpy errorChanged(&backend, &Backend::errorChanged);
        QVERIFY(write(language, "en\n"));
        QTRY_VERIFY_WITH_TIMEOUT(errorChanged.count() > 0, 5000);
        QCOMPARE(backend.error(), QString("Choose where to save the scene first."));
        QCoreApplication::removeTranslator(&translator);
    }

    void newSceneStartsOver() {
        QTemporaryDir dir;
        Backend backend;
        backend.add("cube");
        QVERIFY(backend.saveAs(dir.filePath("a.omablend")));
        backend.add("cone");
        QVERIFY(!backend.open(dir.filePath("gone.omablend")));
        QSignalSpy fileChanged(&backend, &Backend::fileChanged);
        backend.newScene();
        QCOMPARE(backend.count(), 0);
        QCOMPARE(backend.selectedId(), -1);
        QVERIFY(backend.filePath().isEmpty() && backend.fileName().isEmpty());
        QCOMPARE(fileChanged.count(), 1);
        QVERIFY(!backend.canUndo() && !backend.canRedo());
        QVERIFY(!backend.dirty());
        QVERIFY(backend.error().isEmpty());
    }

    void exportAppliesEachTransform() {
        QTemporaryDir dir;
        const QString path = dir.filePath("out.obj");
        Backend backend;
        const int cube = backend.add("cube");
        const QVector3D position(1, 2, 3), rotation(30, 45, 60), scale(2, 0.5f, 1);
        backend.setTransform(cube, position, rotation, scale);
        backend.setColor(cube, QColor(255, 0, 0));
        const int sphere = backend.add("sphere");
        backend.setTransform(sphere, {0, 0, 0}, {}, {2, 1, 1});
        backend.rename(sphere, "Round thing");
        backend.setColor(sphere, QColor(0, 0, 255, 51));
        QVERIFY(backend.exportObj(path));
        QVERIFY(!QFileInfo::exists(dir.filePath("out.obj.mtl")));

        const Obj obj = parseObj(path);
        const PolyMesh cubeMesh = makePrimitive("cube"), sphereMesh = makePrimitive("sphere");
        QCOMPARE(obj.positions.size(), cubeMesh.vertices.size() + sphereMesh.vertices.size());
        QCOMPARE(obj.faces.size(), cubeMesh.faces.size() + sphereMesh.faces.size());
        QCOMPARE(obj.groups, QStringList({"Cube", "Round_thing"}));
        QCOMPARE(obj.materials, obj.groups);
        QVERIFY(obj.lines.contains("mtllib out.mtl"));

        // Scale, then rotate, then translate, with the rotation exactly as
        // QQuaternion::fromEulerAngles(x, y, z) gives it.
        const QQuaternion q = QQuaternion::fromEulerAngles(rotation.x(), rotation.y(), rotation.z());
        for (int i = 0; i < cubeMesh.vertices.size(); ++i) {
            const QVector3D expected = q.rotatedVector(cubeMesh.vertices[i] * scale) + position;
            QVERIFY2(near(obj.positions[i], expected), qPrintable(QString("vertex %1").arg(i)));
        }
        // The cube's faces are quads, as it has, each corner with its face's
        // own normal, as its edges are sharp.
        for (int f = 0; f < cubeMesh.faces.size(); ++f) {
            QCOMPARE(obj.faces[f], cubeMesh.faces[f]);
            const QVector3D normal = q.rotatedVector(faceNormal(cubeMesh, f) / scale).normalized();
            for (int corner : obj.normalsOf[f])
                QVERIFY2(near(obj.normals[corner], normal), qPrintable(QString("face %1").arg(f)));
        }
        // A sphere stretched along X: its normals lean away from X, so they
        // stay perpendicular to the stretched surface.
        const QVector<QVector<QVector3D>> sphereNormals = cornerNormals(sphereMesh);
        const qsizetype base = cubeMesh.faces.size();
        for (int f = 0; f < sphereMesh.faces.size(); ++f) {
            for (int c = 0; c < sphereMesh.faces[f].size(); ++c) {
                const QVector3D n = sphereNormals[f][c];
                QVERIFY(near(obj.normals[obj.normalsOf[base + f][c]], QVector3D(n.x() / 2, n.y(), n.z()).normalized()));
            }
        }
        // Indices count from 1 across the whole file: the sphere's start
        // after the cube's.
        int lowest = INT_MAX, highest = -1;
        for (const QVector<int> &face : obj.faces) {
            for (int corner : face) {
                lowest = qMin(lowest, corner);
                highest = qMax(highest, corner);
            }
        }
        QCOMPARE(lowest, 0);
        QCOMPARE(highest, int(obj.positions.size()) - 1);
        QCOMPARE(obj.faces[base][0], int(cubeMesh.vertices.size()) + sphereMesh.faces[0][0]);
        // A smooth sphere shares normals between faces; nothing is written
        // twice.
        QVERIFY(obj.normals.size() < obj.positions.size() + 6 * 4);

        const QStringList mtl = QString::fromUtf8(read(dir.filePath("out.mtl"))).split('\n');
        QVERIFY(mtl.contains("newmtl Cube"));
        QVERIFY(mtl.contains("Kd 1.000000 0.000000 0.000000"));
        QVERIFY(mtl.contains("newmtl Round_thing"));
        QVERIFY(mtl.contains("Kd 0.000000 0.000000 1.000000"));
        QVERIFY(mtl.contains("d 0.200000"));
    }

    void exportIncludesHiddenObjects() {
        // Hidden is how the scene is shown, not what it is made of.
        QTemporaryDir dir;
        Backend backend;
        backend.add("cube");
        const int sphere = backend.add("sphere");
        backend.setVisible(sphere, false);
        QVERIFY(backend.exportObj(dir.filePath("out.obj")));
        QCOMPARE(parseObj(dir.filePath("out.obj")).groups, QStringList({"Cube", "Sphere"}));
    }

    void exportKeepsMirroredFacesOutside() {
        QTemporaryDir dir;
        Backend backend;
        const int id = backend.add("cube");
        backend.setTransform(id, {}, {0, 20, 0}, {-1, 1, 2});
        const int flat = backend.add("cone");
        backend.setTransform(flat, {}, {}, {0, 1, 1}); // Squashed flat, no NaN.
        QVERIFY(backend.exportObj(dir.filePath("m.obj")));
        const Obj obj = parseObj(dir.filePath("m.obj"));
        for (const QVector3D &n : obj.normals)
            QVERIFY(qAbs(n.length() - 1) < 1e-3f);
        for (int i = 0; i < 6; ++i) {
            const QVector<int> &f = obj.faces[i];
            QVector3D face;
            for (int c = 0; c < f.size(); ++c)
                face += QVector3D::crossProduct(obj.positions[f[c]], obj.positions[f[(c + 1) % f.size()]]);
            QVector3D corners;
            for (int n : obj.normalsOf[i])
                corners += obj.normals[n];
            QVERIFY2(QVector3D::dotProduct(face, corners) > 0, qPrintable(QString("face %1").arg(i)));
        }
    }

    void exportWritesPointsWhateverTheLocale() {
        QTemporaryDir dir;
        const QLocale before;
        QLocale::setDefault(QLocale(QLocale::Danish, QLocale::Denmark));
        Backend backend;
        backend.add("plane", {0.5f, 0, 0});
        const bool exported = backend.exportObj(dir.filePath("p.obj"));
        QLocale::setDefault(before);
        QVERIFY(exported);
        QVERIFY(read(dir.filePath("p.obj")).contains("v 0.000000 0.000000"));
        QVERIFY(!read(dir.filePath("p.obj")).contains(","));
    }

    void exportNeverOverwritesTheScene() {
        QTemporaryDir dir;
        Backend backend;
        backend.add("cube");
        const QString scene = dir.filePath("scene.obj");
        QVERIFY(backend.saveAs(scene));
        const QByteArray saved = read(scene);
        QVERIFY(!backend.exportObj(scene));
        QCOMPARE(backend.errorKind().kind, SceneError::ExportOverScene);
        QVERIFY(QFile::rename(scene, dir.filePath("scene.mtl")));
        QVERIFY(backend.open(dir.filePath("scene.mtl")));
        QVERIFY(!backend.exportObj(scene));
        QCOMPARE(read(dir.filePath("scene.mtl")), saved);
    }

    void exportAfterTheSceneFileIsGone() {
        QTemporaryDir dir;
        Backend backend;
        backend.add("cube");
        QVERIFY(backend.saveAs(dir.filePath("scene.omablend")));
        QVERIFY(QFile::remove(dir.filePath("scene.omablend")));
        QVERIFY(backend.exportObj(dir.filePath("out.obj")));
    }

    void exportToAFolderThatIsntThereFails() {
        QTemporaryDir dir;
        Backend backend;
        backend.add("cube");
        QVERIFY(!backend.exportObj(dir.filePath("missing/out.obj")));
        QCOMPARE(backend.errorKind().kind, SceneError::ExportFailed);
        QVERIFY(!QFileInfo::exists(dir.filePath("missing/out.mtl")));
    }

    void theDialogSavesOpensAndExports() {
        QTemporaryDir dir;
        FakePicker picker;
        Backend backend(&picker);
        QSignalSpy finished(&backend, &Backend::finished);
        backend.add("cube");

        backend.chooseSaveAs();
        QCOMPARE(picker.asked, QString("save"));
        QVERIFY(picker.suggested.endsWith(".omablend"));
        const QString path = dir.filePath("chosen.omablend");
        emit picker.chosen(QUrl::fromLocalFile(path));
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.last(), QVariantList({"save", true}));
        QCOMPARE(backend.filePath(), path);

        backend.chooseExportObj();
        QCOMPARE(picker.asked, QString("export"));
        QCOMPARE(picker.suggested, dir.filePath("chosen.obj"));
        emit picker.chosen(QUrl::fromLocalFile(dir.filePath("chosen.obj")));
        QCOMPARE(finished.last(), QVariantList({"export", true}));
        QVERIFY(QFileInfo::exists(dir.filePath("chosen.mtl")));

        backend.newScene();
        backend.chooseOpen();
        QCOMPARE(picker.asked, QString("open"));
        emit picker.chosen(QUrl::fromLocalFile(path));
        QCOMPARE(finished.last(), QVariantList({"open", true}));
        QCOMPARE(backend.count(), 1);
        QCOMPARE(finished.count(), 3);

        // An answer nobody asked for is ignored.
        emit picker.chosen(QUrl::fromLocalFile(path));
        QCOMPARE(finished.count(), 3);
    }

    void aNameTypedWithoutExtensionGetsOne() {
        QTemporaryDir dir;
        FakePicker picker;
        Backend backend(&picker);
        backend.add("cube");
        backend.chooseSaveAs();
        emit picker.chosen(QUrl::fromLocalFile(dir.filePath("plain")));
        QCOMPARE(backend.filePath(), dir.filePath("plain.omablend"));
        backend.chooseExportObj();
        emit picker.chosen(QUrl::fromLocalFile(dir.filePath("plain")));
        QVERIFY(QFileInfo::exists(dir.filePath("plain.obj")));
        QVERIFY(QFileInfo::exists(dir.filePath("plain.mtl")));
        // Never onto a file the dialog didn't warn about.
        QVERIFY(write(dir.filePath("other.omablend"), "keep"));
        backend.chooseSaveAs();
        emit picker.chosen(QUrl::fromLocalFile(dir.filePath("other")));
        QCOMPARE(read(dir.filePath("other.omablend")), QByteArray("keep"));
        QCOMPARE(backend.filePath(), dir.filePath("other"));
    }

    void aDismissedDialogFinishesWithoutAnError() {
        QTemporaryDir dir;
        FakePicker picker;
        Backend backend(&picker);
        QSignalSpy finished(&backend, &Backend::finished);
        QVERIFY(!backend.open(dir.filePath("gone.omablend")));
        backend.chooseOpen();
        emit picker.canceled();
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.last(), QVariantList({"open", false}));
        QVERIFY(backend.error().isEmpty());
    }

    void aFailingDialogSaysWhy() {
        FakePicker picker;
        Backend backend(&picker);
        QSignalSpy finished(&backend, &Backend::finished);
        backend.chooseExportObj();
        emit picker.failed("No such interface");
        QCOMPARE(finished.last(), QVariantList({"export", false}));
        QCOMPARE(backend.errorKind().kind, SceneError::DialogFailed);
        QVERIFY(backend.error().contains("No such interface"));
        backend.chooseSaveAs();
        emit picker.failed(QString());
        QCOMPARE(backend.errorKind().kind, SceneError::NoDialog);
    }

    void aSecondDialogEndsTheFirst() {
        FakePicker picker;
        Backend backend(&picker);
        QSignalSpy finished(&backend, &Backend::finished);
        backend.chooseOpen();
        backend.chooseSaveAs();
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.last(), QVariantList({"open", false}));
        emit picker.canceled();
        QCOMPARE(finished.last(), QVariantList({"save", false}));
    }

    // Materials.

    void newObjectsHaveThePlainMaterial() {
        Backend backend;
        const int id = backend.add("cube");
        const QVariantMap object = backend.get(id);
        QCOMPARE(object.value("metallic").toFloat(), 0.0f);
        QCOMPARE(object.value("roughness").toFloat(), 0.6f);
        QCOMPARE(object.value("emission").toFloat(), 0.0f);
        QCOMPARE(object.value("shading").toString(), QString("auto"));
        const QModelIndex row = backend.index(0);
        QCOMPARE(backend.data(row, Backend::RoughnessRole).toFloat(), 0.6f);
        QCOMPARE(backend.data(row, Backend::ShadingRole).toString(), QString("auto"));
        QVERIFY(backend.roleNames().values().contains("itemMetallic"));
        QVERIFY(backend.roleNames().values().contains("itemEmission"));
        QVERIFY(backend.roleNames().values().contains("itemShading"));
    }

    void materialsGoToEveryListedObjectAsOneStep() {
        Backend backend;
        const int a = backend.add("cube"), b = backend.add("sphere"), c = backend.add("cone");
        const int steps = 3;
        QSignalSpy dataChanged(&backend, &QAbstractItemModel::dataChanged);
        backend.setMaterial({a, b}, "metallic", 0.8);
        QCOMPARE(backend.get(a).value("metallic").toFloat(), 0.8f);
        QCOMPARE(backend.get(b).value("metallic").toFloat(), 0.8f);
        QCOMPARE(backend.get(c).value("metallic").toFloat(), 0.0f);
        QCOMPARE(dataChanged.count(), 2);
        backend.setMaterial({a, b, c}, "roughness", 0.25);
        backend.setMaterial({c}, "emission", 3);
        backend.setShading({a, c}, "flat");
        QCOMPARE(backend.get(a).value("shading").toString(), QString("flat"));
        QCOMPARE(backend.get(b).value("shading").toString(), QString("auto"));
        QCOMPARE(backend.get(c).value("emission").toFloat(), 3.0f);

        // Each call is one step for all of them.
        backend.undo();
        QCOMPARE(backend.get(a).value("shading").toString(), QString("auto"));
        QCOMPARE(backend.get(c).value("shading").toString(), QString("auto"));
        backend.undo();
        backend.undo();
        QCOMPARE(backend.get(a).value("roughness").toFloat(), 0.6f);
        QCOMPARE(backend.get(c).value("roughness").toFloat(), 0.6f);
        backend.undo();
        QCOMPARE(backend.get(a).value("metallic").toFloat(), 0.0f);
        QCOMPARE(backend.get(b).value("metallic").toFloat(), 0.0f);
        QCOMPARE(backend.count(), steps);
        backend.redo();
        QCOMPARE(backend.get(b).value("metallic").toFloat(), 0.8f);
    }

    void unchangingMaterialsAreNoSteps() {
        Backend backend;
        const int a = backend.add("cube"), b = backend.add("sphere");
        backend.setMaterial({a, b}, "roughness", 0.3);
        QSignalSpy undoChanged(&backend, &Backend::undoChanged);
        QSignalSpy dataChanged(&backend, &QAbstractItemModel::dataChanged);
        backend.setMaterial({a, b}, "roughness", 0.3);
        backend.setMaterial({a}, "metallic", 0);
        backend.setShading({a, b}, "auto");
        // What isn't a field, a shading or a number changes nothing.
        backend.setMaterial({a}, "shininess", 0.5);
        backend.setShading({a}, "glossy");
        backend.setMaterial({a}, "metallic", qQNaN());
        backend.setMaterial({a}, "emission", qInf());
        backend.setMaterial({}, "metallic", 1);
        backend.setMaterial({999}, "metallic", 1);
        QCOMPARE(undoChanged.count(), 0);
        QCOMPARE(dataChanged.count(), 0);
        // Only the object that changes is touched.
        backend.setMaterial({a, b}, "metallic", 0.5);
        backend.setMaterial({a, b}, "emission", 0);
        backend.setMaterial({a}, "metallic", 1);
        QCOMPARE(dataChanged.count(), 3);
    }

    void materialsAreHeldToTheirRange() {
        Backend backend;
        const int id = backend.add("cube");
        backend.setMaterial({id}, "metallic", 1.7);
        QCOMPARE(backend.get(id).value("metallic").toFloat(), 1.0f);
        backend.setMaterial({id}, "roughness", -3);
        QCOMPARE(backend.get(id).value("roughness").toFloat(), 0.0f);
        backend.setMaterial({id}, "emission", -2);
        QCOMPARE(backend.get(id).value("emission").toFloat(), 0.0f);
        backend.setMaterial({id}, "emission", 12.5);
        QCOMPARE(backend.get(id).value("emission").toFloat(), 12.5f);
        backend.setMaterial({id}, "emission", 1e12);
        QCOMPARE(backend.get(id).value("emission").toFloat(), SurfaceMaterial::maxEmission);
    }

    void aSliderDragIsOneStep() {
        Backend backend;
        const int a = backend.add("cube"), b = backend.add("sphere");
        for (int i = 1; i <= 10; ++i)
            backend.previewMaterial({a, b}, "roughness", i / 10.0);
        QCOMPARE(backend.get(b).value("roughness").toFloat(), 1.0f);
        QVERIFY(backend.dirty());
        backend.commitMaterial();
        backend.undo();
        QCOMPARE(backend.get(a).value("roughness").toFloat(), 0.6f);
        QCOMPARE(backend.get(b).value("roughness").toFloat(), 0.6f);
        QCOMPARE(backend.count(), 2); // Only the drag came back, not the adds.
        backend.redo();
        QCOMPARE(backend.get(a).value("roughness").toFloat(), 1.0f);

        // Cancelled, it leaves no step; dragged back to where it began, none.
        backend.previewMaterial({a}, "metallic", 0.9);
        QSignalSpy undoChanged(&backend, &Backend::undoChanged);
        backend.cancelMaterial();
        QCOMPARE(backend.get(a).value("metallic").toFloat(), 0.0f);
        backend.previewMaterial({a}, "metallic", 0.9);
        backend.previewMaterial({a}, "metallic", 0);
        backend.commitMaterial();
        QCOMPARE(undoChanged.count(), 0);
        // Ending a material drag leaves a transform alone, and the other way.
        backend.commitTransforms();
        backend.cancelTransforms();
    }

    void aSliderDragNeverJoinsAGrab() {
        // A grab still open when a slider is dragged becomes its own step,
        // and the slider's drag another.
        Backend backend;
        const int id = backend.add("cube");
        backend.previewTransform(id, {2, 0, 0}, {}, {1, 1, 1});
        backend.previewMaterial({id}, "metallic", 1);
        backend.previewMaterial({id}, "metallic", 0.5);
        backend.commitMaterial();
        backend.undo();
        QCOMPARE(backend.get(id).value("metallic").toFloat(), 0.0f);
        QCOMPARE(backend.get(id).value("position").value<QVector3D>(), QVector3D(2, 0, 0));
        backend.undo();
        QCOMPARE(backend.get(id).value("position").value<QVector3D>(), QVector3D(0, 0, 0));
        QCOMPARE(backend.count(), 1);

        // And a grab after a slider drag left open ends that drag first.
        backend.redo();
        backend.redo();
        backend.previewMaterial({id}, "roughness", 0.1);
        backend.previewTransform(id, {4, 0, 0}, {}, {1, 1, 1});
        backend.commitTransform(id);
        backend.undo();
        QCOMPARE(backend.get(id).value("position").value<QVector3D>(), QVector3D(2, 0, 0));
        QCOMPARE(backend.get(id).value("roughness").toFloat(), 0.1f);
        backend.undo();
        QCOMPARE(backend.get(id).value("roughness").toFloat(), 0.6f);
    }

    void materialsAreContentForDirty() {
        QTemporaryDir dir;
        Backend backend;
        const int id = backend.add("cube");
        QVERIFY(backend.saveAs(dir.filePath("scene.omablend")));
        backend.setMaterial({id}, "emission", 2);
        QVERIFY(backend.dirty());
        backend.setMaterial({id}, "emission", 0);
        QVERIFY(!backend.dirty());
        backend.setShading({id}, "smooth");
        QVERIFY(backend.dirty());
        backend.undo();
        QVERIFY(!backend.dirty());
    }

    void duplicatesKeepTheMaterial() {
        Backend backend;
        const int a = backend.add("cube");
        backend.setMaterial({a}, "metallic", 0.75);
        backend.setMaterial({a}, "emission", 4);
        backend.setShading({a}, "flat");
        const int copy = backend.duplicate(a);
        QCOMPARE(backend.objects().last().material, backend.objects().first().material);
        backend.select(a);
        const QList<int> copies = backend.duplicateSelected();
        QCOMPARE(copies.size(), 1);
        QVERIFY(copies.first() != copy);
        QCOMPARE(backend.objects().last().material.shading, Shading::Flat);
        QCOMPARE(backend.objects().last().material.emission, 4.0f);
    }

    void materialsRoundTrip() {
        QTemporaryDir dir;
        const QString path = dir.filePath("scene.omablend");
        Backend backend;
        const int plain = backend.add("cube");
        const int metal = backend.add("sphere");
        const int glow = backend.add("torus");
        backend.setMaterial({metal}, "metallic", 1);
        backend.setMaterial({metal}, "roughness", 0.15);
        backend.setMaterial({glow}, "emission", 2.5);
        backend.setShading({glow}, "smooth");
        backend.setShading({plain}, "flat");
        QVERIFY(backend.saveAs(path));

        // Only what differs from the default is written, as the shortest
        // number that reads back the same.
        const QJsonArray objects = QJsonDocument::fromJson(read(path)).object().value("objects").toArray();
        const QJsonObject first = objects[0].toObject(), second = objects[1].toObject(), third = objects[2].toObject();
        QCOMPARE(first.value("shading").toString(), QString("flat"));
        for (const char *field : {"metallic", "roughness", "emission"})
            QVERIFY(!first.contains(field));
        QCOMPARE(second.value("metallic").toDouble(), 1.0);
        QVERIFY(read(path).contains("\"roughness\": 0.15,"));
        QVERIFY(!second.contains("emission") && !second.contains("shading"));
        QCOMPARE(third.value("emission").toDouble(), 2.5);
        QCOMPARE(third.value("shading").toString(), QString("smooth"));
        QCOMPARE(QJsonDocument::fromJson(read(path)).object().value("version").toInt(), 2);

        Backend other;
        QVERIFY(other.open(path));
        QCOMPARE(withoutIds(other.objects()), withoutIds(backend.objects()));
        QVERIFY(!other.dirty());
        QCOMPARE(other.get(other.objects()[1].id).value("roughness").toFloat(), 0.15f);
    }

    void plainScenesAreWrittenAsBefore() {
        // A scene of plain objects, as written before there were materials,
        // opens and saves again byte for byte, and naming the defaults is
        // the same as leaving them out.
        QTemporaryDir dir;
        const QByteArray before = R"({
    "format": "omablend",
    "objects": [
        {
            "color": "#b8bcc4",
            "kind": "plane",
            "mesh": {
                "faces": [
                    [0, 1, 2, 3]
                ],
                "vertices": [
                    [-0.5, 0, 0.5],
                    [0.5, 0, 0.5],
                    [0.5, 0, -0.5],
                    [-0.5, 0, -0.5]
                ]
            },
            "name": "Plane",
            "position": [0, 0, 0],
            "rotation": [0, 0, 0],
            "scale": [1, 1, 1]
        }
    ],
    "version": 2
}
)";
        const QString path = dir.filePath("plain.omablend");
        QVERIFY(write(path, before));
        Backend backend;
        QVERIFY(backend.open(path));
        QVERIFY(backend.objects().first().material.isDefault());
        QVERIFY(backend.saveAs(dir.filePath("again.omablend")));
        QCOMPARE(read(dir.filePath("again.omablend")), before);

        QByteArray named = before;
        named.replace(R"("name": "Plane",)", R"("name": "Plane", "metallic": 0, "roughness": 0.6, "emission": 0, "shading": "auto",)");
        QVERIFY(write(path, named));
        QVERIFY(backend.open(path));
        QVERIFY(backend.objects().first().material.isDefault());
        QVERIFY(backend.saveAs(dir.filePath("again.omablend")));
        QCOMPARE(read(dir.filePath("again.omablend")), before);
    }

    void shadingChoosesTheNormals() {
        const PolyMesh cube = makePrimitive("cube");
        const PolyMesh sphere = makePrimitive("sphere");
        // Auto keeps the cube's corners crisp and the sphere round.
        QCOMPARE(triangulate(cube).positions.size(), 24);
        QCOMPARE(triangulate(sphere).positions.size(), sphere.vertices.size());
        // Flat facets everything: every face its own corners, all with its
        // own normal.
        const Mesh flatSphere = triangulate(sphere, Shading::Flat);
        QVERIFY(flatSphere.positions.size() > sphere.vertices.size());
        const auto flat = cornerNormals(sphere, Shading::Flat);
        for (int f = 0; f < sphere.faces.size(); ++f)
            for (const QVector3D &normal : flat[f])
                QVERIFY((normal - faceNormal(sphere, f)).length() < 1e-5f);
        // Smooth blends across every edge: a cube's corner has one normal,
        // pointing out along its diagonal.
        QCOMPARE(triangulate(cube, Shading::Smooth).positions.size(), 8);
        const auto smooth = cornerNormals(cube, Shading::Smooth);
        for (const QVector3D &normal : smooth[0]) {
            QCOMPARE(std::abs(normal.x()), std::abs(normal.y()));
            QVERIFY(std::abs(std::abs(normal.x()) - 1 / std::sqrt(3.0f)) < 1e-5f);
        }
        Shading shading = Shading::Auto;
        QVERIFY(shadingFromName("smooth", &shading));
        QCOMPARE(shading, Shading::Smooth);
        QVERIFY(!shadingFromName("Smooth", &shading));
        QCOMPARE(shadingName(Shading::Flat), QString("flat"));
    }

    void withoutAPickerTheDialogFinishesAtOnce() {
        Backend backend;
        QSignalSpy finished(&backend, &Backend::finished);
        backend.chooseOpen();
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.last(), QVariantList({"open", false}));
        QCOMPARE(backend.errorKind().kind, SceneError::NoDialog);
    }

    // Parenting. Every object keeps its own place in the scene; a link only
    // makes moving the parent carry the child, and its children, along.

    void parentingIsALinkAndOneStep() {
        Backend backend;
        const int body = backend.add("cube", {0, 0.5f, 0});
        const int wheel = backend.add("cylinder", {1, 0.2f, 0});
        const int hub = backend.add("sphere", {1.2f, 0.2f, 0});
        QSignalSpy undoChanged(&backend, &Backend::undoChanged);

        QVERIFY(backend.setParent({wheel}, body));
        QCOMPARE(undoChanged.count(), 1);
        QVERIFY(backend.setParent({hub}, wheel));
        QCOMPARE(backend.parentOf(hub), wheel);
        QCOMPARE(backend.parentOf(body), -1);
        // Nothing moves when a link is made.
        QCOMPARE(position(backend, wheel), QVector3D(1, 0.2f, 0));
        // The list and the panel see the link by id and by name.
        const QModelIndex row = backend.index(1);
        QCOMPARE(backend.data(row, Backend::ParentRole).toInt(), body);
        QCOMPARE(backend.data(row, Backend::ParentNameRole).toString(), QString("Cube"));
        QCOMPARE(backend.data(backend.index(0), Backend::ParentRole).toInt(), -1);
        QCOMPARE(backend.get(hub).value("parentName").toString(), QString("Cylinder"));
        QCOMPARE(backend.get(body).value("parentId").toInt(), -1);

        // Renaming the parent repaints the child's row, which shows its name.
        QSignalSpy dataChanged(&backend, &QAbstractItemModel::dataChanged);
        backend.rename(body, "Body");
        QVERIFY(std::any_of(dataChanged.cbegin(), dataChanged.cend(),
                            [](const QList<QVariant> &args) { return args[0].toModelIndex().row() == 1; }));
        QCOMPARE(backend.data(row, Backend::ParentNameRole).toString(), QString("Body"));

        // Linking what is already linked, or unlinking what isn't, is no step.
        undoChanged.clear();
        QVERIFY(backend.setParent({wheel}, body));
        backend.clearParent({body});
        QCOMPARE(undoChanged.count(), 0);

        // An object can't be its own parent, nor its descendant's: either
        // would be a loop with no top. Refused, with no step and no change.
        QVERIFY(!backend.setParent({body}, body));
        QVERIFY(!backend.setParent({body}, hub));
        QVERIFY(!backend.setParent({wheel, body}, hub));
        QVERIFY(!backend.setParent({body}, 999));
        QCOMPARE(undoChanged.count(), 0);
        QCOMPARE(backend.parentOf(body), -1);
        QCOMPARE(backend.parentOf(wheel), body);

        // Clearing is one step for every listed object, and undone as one.
        backend.clearParent({wheel, hub});
        QCOMPARE(undoChanged.count(), 1);
        QCOMPARE(backend.parentOf(wheel), -1);
        QCOMPARE(backend.parentOf(hub), -1);
        backend.undo();
        QCOMPARE(backend.parentOf(wheel), body);
        QCOMPARE(backend.parentOf(hub), wheel);
    }

    void theKeysParentToTheActiveObjectAndSaySo() {
        Backend backend;
        const int body = backend.add("cube");
        const int wheel = backend.add("cylinder");
        const int hub = backend.add("sphere");
        QSignalSpy undoChanged(&backend, &Backend::undoChanged);

        // One object alone has nothing to parent: the notice says how.
        backend.select(body);
        QVERIFY(!backend.parentSelectedToActive());
        QCOMPARE(backend.notice(), QString("Select the children, then the parent last, and press Ctrl+P."));
        QCOMPARE(undoChanged.count(), 0);

        // The others go to the active one, the last clicked.
        backend.selectObjects({wheel, hub});
        backend.toggleSelected(body);
        QCOMPARE(backend.selectedId(), body);
        QVERIFY(backend.parentSelectedToActive());
        QCOMPARE(backend.parentOf(wheel), body);
        QCOMPARE(backend.parentOf(hub), body);
        QCOMPARE(backend.notice(), QString("Parented 2 objects to Cube."));

        // The other way round would be a loop: refused, saying so.
        backend.selectObjects({body});
        backend.toggleSelected(wheel);
        QCOMPARE(backend.selectedId(), wheel);
        undoChanged.clear();
        QVERIFY(!backend.parentSelectedToActive());
        QCOMPARE(backend.parentOf(body), -1);
        QCOMPARE(undoChanged.count(), 0);
        QCOMPARE(backend.notice(), QString("Cylinder is below one of them already: parenting would make a loop."));

        // Alt+P's half clears every selected object's parent as one step.
        backend.selectAll();
        backend.clearSelectedParents();
        QCOMPARE(backend.parentOf(wheel), -1);
        QCOMPARE(backend.parentOf(hub), -1);
        QCOMPARE(backend.notice(), QString("Cleared the parent of 2 objects."));
        backend.undo();
        QCOMPARE(backend.parentOf(hub), body);
        // Undoing takes the notice with it, as it is about the step undone.
        QVERIFY(backend.notice().isEmpty());
    }

    void movingAParentCarriesItsDescendants() {
        Backend backend;
        const int body = backend.add("cube", {0, 0.5f, 0});
        const int wheel = backend.add("cylinder", {1, 0.2f, 0});
        const int hub = backend.add("sphere", {1.5f, 0.2f, 0});
        const int other = backend.add("cone", {-3, 0.5f, 0});
        backend.setParent({wheel}, body);
        backend.setParent({hub}, wheel);
        // A hidden descendant is carried too, so showing it finds it in place.
        backend.setVisible(hub, false);
        QSignalSpy undoChanged(&backend, &Backend::undoChanged);

        backend.setTransform(body, {2, 0.5f, -1}, {0, 0, 0}, {1, 1, 1});
        QCOMPARE(undoChanged.count(), 1);
        QCOMPARE(position(backend, wheel), QVector3D(3, 0.2f, -1));
        QCOMPARE(position(backend, hub), QVector3D(3.5f, 0.2f, -1));
        QCOMPARE(position(backend, other), QVector3D(-3, 0.5f, 0));
        // Moving keeps every turn and size as it was, exactly.
        QCOMPARE(rotation(backend, wheel), QVector3D(0, 0, 0));
        QCOMPARE(backend.get(hub).value("scale").value<QVector3D>(), QVector3D(1, 1, 1));

        // Moving the child carries the grandchild but not the parent.
        backend.setTransform(wheel, {3, 1.2f, -1}, {0, 0, 0}, {1, 1, 1});
        QCOMPARE(position(backend, hub), QVector3D(3.5f, 1.2f, -1));
        QCOMPARE(position(backend, body), QVector3D(2, 0.5f, -1));

        // One step each, parent and children together.
        backend.undo();
        QCOMPARE(position(backend, hub), QVector3D(3.5f, 0.2f, -1));
        backend.undo();
        QCOMPARE(position(backend, body), QVector3D(0, 0.5f, 0));
        QCOMPARE(position(backend, wheel), QVector3D(1, 0.2f, 0));
        QCOMPARE(position(backend, hub), QVector3D(1.5f, 0.2f, 0));
    }

    void turningAParentCarriesItsDescendants() {
        Backend backend;
        const int body = backend.add("cube", {0, 0, 0});
        const int arm = backend.add("cube", {2, 0, 0});
        const int hand = backend.add("cube", {2, 1, 0});
        backend.setTransform(hand, {2, 1, 0}, {30, 0, 0}, {1, 1, 1});
        backend.setParent({arm}, body);
        backend.setParent({hand}, arm);

        // A quarter turn about Y swings each child round the parent and
        // adds the turn to its own Y angle: the numbers come out exactly as
        // one would write them, not as an equivalent but strange three.
        backend.setTransform(body, {0, 0, 0}, {0, 90, 0}, {1, 1, 1});
        QCOMPARE(position(backend, arm), QVector3D(0, 0, -2));
        QCOMPARE(rotation(backend, arm), QVector3D(0, 90, 0));
        QCOMPARE(position(backend, hand), QVector3D(0, 1, -2));
        QCOMPARE(rotation(backend, hand), QVector3D(30, 90, 0));
        // A light turned by its parent turns with it.
        const int lamp = backend.add("spot", {0, 3, 0});
        backend.setTransform(lamp, {0, 3, 0}, {-90, 0, 0}, {1, 1, 1});
        backend.setParent({lamp}, body);
        backend.setTransform(body, {0, 0, 0}, {0, 180, 0}, {1, 1, 1});
        QCOMPARE(position(backend, arm), QVector3D(-2, 0, 0));
        QCOMPARE(rotation(backend, arm), QVector3D(0, 180, 0));
        QCOMPARE(rotation(backend, lamp), QVector3D(-90, 90, 0));

        // A turn about X has no such shortcut. What matters is that the
        // child lands where its parent's turn takes it: every point of it
        // maps as the turn times where it was, and its angles read back as
        // the same turning.
        backend.setTransform(body, {0, 0, 0}, {0, 0, 0}, {1, 1, 1});
        const SceneObject armBefore = backend.objects()[1];
        backend.setTransform(body, {0, 0, 0}, {90, 0, 0}, {1, 1, 1});
        const SceneObject armAfter = backend.objects()[1];
        QMatrix4x4 turn;
        turn.rotate(QQuaternion::fromEulerAngles(90, 0, 0));
        for (const QVector3D &corner : armBefore.mesh.vertices) {
            QMatrix4x4 start;
            start.translate(armBefore.position);
            start.rotate(QQuaternion::fromEulerAngles(armBefore.rotation));
            start.scale(armBefore.scale);
            QMatrix4x4 now;
            now.translate(armAfter.position);
            now.rotate(QQuaternion::fromEulerAngles(armAfter.rotation));
            now.scale(armAfter.scale);
            QVERIFY(near(now.map(corner), (turn * start).map(corner)));
        }
        QCOMPARE(armAfter.position, QVector3D(2, 0, 0));
        QVERIFY(near(armAfter.rotation, QVector3D(90, 0, 0)));
        // The hand, turned 30° about X of its own, is now at 120° about X.
        // The quaternion says that with pitch within ±90°, as the equivalent
        // (60, 180, 180); the other way to say it is nearer the hand's own
        // (30, 0, 0), so the hand reads as one would write it.
        const SceneObject handAfter = backend.objects()[2];
        const QQuaternion expected = QQuaternion::fromEulerAngles(120, 0, 0);
        const QQuaternion got = QQuaternion::fromEulerAngles(handAfter.rotation);
        QVERIFY(std::abs(QQuaternion::dotProduct(expected, got)) > 0.99999f);
        QCOMPARE(handAfter.rotation, QVector3D(120, 0, 0));
        QCOMPARE(handAfter.position, QVector3D(2, 0, 1));
    }

    void scalingAParentCarriesItsDescendants() {
        Backend backend;
        const int body = backend.add("cube", {0, 0, 0});
        const int arm = backend.add("cube", {1, 1, 0});
        backend.setTransform(arm, {1, 1, 0}, {0, 45, 0}, {1, 0.5f, 1});
        const int lamp = backend.add("point");
        backend.setTransform(lamp, {0, 2, 0}, {0, 0, 0}, {1, 1, 1});
        backend.setParent({arm, lamp}, body);

        // Twice the size: each child twice as far, and twice its own size,
        // still turned as it was. A light has no size, and keeps its own.
        backend.setTransform(body, {0, 0, 0}, {0, 0, 0}, {2, 2, 2});
        QCOMPARE(position(backend, arm), QVector3D(2, 2, 0));
        QCOMPARE(rotation(backend, arm), QVector3D(0, 45, 0));
        QCOMPARE(backend.get(arm).value("scale").value<QVector3D>(), QVector3D(2, 1, 2));
        QCOMPARE(position(backend, lamp), QVector3D(0, 4, 0));
        QCOMPARE(backend.get(lamp).value("scale").value<QVector3D>(), QVector3D(1, 1, 1));

        // Stretched along X alone, a child turned 45° against it would be
        // sheared, which a scale can't say: it keeps its turn, and each of
        // its axes grows by what the stretch does to it, here √2.5 for X and
        // Z (half along the stretch) and nothing for Y.
        backend.setTransform(body, {0, 0, 0}, {0, 0, 0}, {1, 1, 1});
        QCOMPARE(backend.get(arm).value("scale").value<QVector3D>(), QVector3D(1, 0.5f, 1));
        backend.setTransform(body, {0, 0, 0}, {0, 0, 0}, {2, 1, 1});
        QVERIFY(near(backend.get(arm).value("scale").value<QVector3D>(), QVector3D(1.5811f, 0.5f, 1.5811f)));
        QCOMPARE(rotation(backend, arm), QVector3D(0, 45, 0));
        // Its place stretches with the parent's space all the same.
        QCOMPARE(position(backend, arm), QVector3D(2, 1, 0));
    }

    void aDragCarriesFromWhereItBegan() {
        QTemporaryDir dir;
        Backend backend;
        const int body = backend.add("cube", {0, 0, 0});
        const int arm = backend.add("cube", {2, 0, 0});
        const int hand = backend.add("cube", {3, 0, 0});
        backend.setParent({arm}, body);
        backend.setParent({hand}, arm);
        QVERIFY(backend.saveAs(dir.filePath("arm.omablend")));
        QVERIFY(!backend.dirty());
        const int steps = int(backend.canUndo());

        // Every preview is worked out from where the drag began, so going
        // back and forth many times lands the children exactly where one
        // preview would.
        for (int i = 0; i < 20; ++i) {
            backend.previewTransforms({{body, {0, 0, 0}, {0, float(17 * i), 0}, {1, 1, 1}}});
            backend.previewTransforms({{body, {1, 0, 0}, {0, 0, 0}, {1, 1, 1}}});
        }
        QCOMPARE(position(backend, arm), QVector3D(3, 0, 0));
        QCOMPARE(position(backend, hand), QVector3D(4, 0, 0));
        QCOMPARE(rotation(backend, hand), QVector3D(0, 0, 0));
        QVERIFY(backend.dirty());

        // Escape puts the children back with the parent, exactly.
        backend.cancelTransforms();
        QCOMPARE(position(backend, body), QVector3D(0, 0, 0));
        QCOMPARE(position(backend, arm), QVector3D(2, 0, 0));
        QCOMPARE(position(backend, hand), QVector3D(3, 0, 0));
        QVERIFY(!backend.dirty());
        // So does an undo in the middle of one.
        backend.previewTransforms({{body, {0, 5, 0}, {0, 0, 0}, {1, 1, 1}}});
        QCOMPARE(position(backend, hand), QVector3D(3, 5, 0));
        backend.undo();
        QCOMPARE(position(backend, hand), QVector3D(3, 0, 0));
        QCOMPARE(int(backend.canUndo()), steps);

        // Committed, the parent and every child it carried are one step,
        // and undoing it is the saved scene again, so nothing is unsaved.
        backend.previewTransforms({{body, {0, 0, 0}, {0, 90, 0}, {1, 1, 1}}});
        backend.commitTransforms();
        QCOMPARE(position(backend, hand), QVector3D(0, 0, -3));
        QVERIFY(backend.dirty());
        backend.undo();
        QCOMPARE(position(backend, arm), QVector3D(2, 0, 0));
        QCOMPARE(position(backend, hand), QVector3D(3, 0, 0));
        QVERIFY(!backend.dirty());
        QCOMPARE(int(backend.canUndo()), steps);
        backend.redo();
        QCOMPARE(position(backend, hand), QVector3D(0, 0, -3));

        // Placed back where it began, the drag changes nothing and is no step.
        backend.undo();
        backend.previewTransforms({{body, {4, 0, 0}, {0, 30, 0}, {1, 1, 1}}});
        backend.previewTransforms({{body, {0, 0, 0}, {0, 0, 0}, {1, 1, 1}}});
        QCOMPARE(position(backend, hand), QVector3D(3, 0, 0));
        backend.commitTransforms();
        QVERIFY(backend.canRedo());
        QVERIFY(!backend.dirty());
    }

    void aDescendantFollowsItsNearestPlacedAncestor() {
        Backend backend;
        const int body = backend.add("cube", {0, 0, 0});
        const int arm = backend.add("cube", {2, 0, 0});
        const int hand = backend.add("cube", {3, 0, 0});
        backend.setParent({arm}, body);
        backend.setParent({hand}, arm);
        // Both the parent and the child are placed, as when both are
        // selected: the child goes where it is placed, not carried as well,
        // and the grandchild follows the child alone.
        backend.previewTransforms({{body, {0, 1, 0}, {0, 0, 0}, {1, 1, 1}}, {arm, {2, 0, 5}, {0, 0, 0}, {1, 1, 1}}});
        QCOMPARE(position(backend, arm), QVector3D(2, 0, 5));
        QCOMPARE(position(backend, hand), QVector3D(3, 0, 5));
        backend.cancelTransforms();
        QCOMPARE(position(backend, hand), QVector3D(3, 0, 0));
    }

    void removingAParentKeepsItsChildrenInPlace() {
        Backend backend;
        const int root = backend.add("cube", {0, 0, 0});
        const int body = backend.add("cube", {1, 0, 0});
        const int arm = backend.add("cube", {2, 0, 0});
        const int hand = backend.add("cube", {3, 0, 0});
        backend.setParent({body}, root);
        backend.setParent({arm}, body);
        backend.setParent({hand}, arm);

        // The child of what goes takes its grandparent as parent, and stays
        // where it is.
        backend.remove(arm);
        QCOMPARE(backend.parentOf(hand), body);
        QCOMPARE(position(backend, hand), QVector3D(3, 0, 0));
        backend.undo();
        QCOMPARE(backend.parentOf(hand), arm);

        // Removing a parent and its child together links what stays to the
        // nearest ancestor that stays.
        backend.selectObjects({body, arm});
        backend.removeSelected();
        QCOMPARE(backend.parentOf(hand), root);
        backend.undo();
        backend.selectObjects({root, body, arm});
        backend.removeSelected();
        QCOMPARE(backend.parentOf(hand), -1);
        QCOMPARE(backend.objects().first().parent, 0);
        backend.undo();
        QCOMPARE(backend.parentOf(hand), arm);
        QCOMPARE(backend.parentOf(body), root);
    }

    void copiesKeepTheirLinks() {
        Backend backend;
        const int body = backend.add("cube", {0, 0, 0});
        const int arm = backend.add("cube", {2, 0, 0});
        const int hand = backend.add("cube", {3, 0, 0});
        backend.setParent({arm}, body);
        backend.setParent({hand}, arm);

        // A copy of a child is a child of the same parent.
        const int armCopy = backend.duplicate(arm);
        QCOMPARE(backend.parentOf(armCopy), body);
        // A copy of a parent has no children: they stay the original's.
        const int bodyCopy = backend.duplicate(body);
        QCOMPARE(backend.parentOf(arm), body);
        QCOMPARE(backend.parentOf(bodyCopy), -1);

        // Copied together, the copied child belongs to the copied parent,
        // and the copied grandchild to the copied child; a copy whose parent
        // wasn't copied keeps the original's.
        backend.selectObjects({arm, hand});
        const QList<int> copies = backend.duplicateSelected();
        QCOMPARE(copies.size(), 2);
        QCOMPARE(backend.parentOf(copies[0]), body);
        QCOMPARE(backend.parentOf(copies[1]), copies[0]);
        QCOMPARE(backend.parentOf(hand), arm);
        // And moving the copied parent carries the copied child, not the
        // original.
        backend.setTransform(copies[0], {2.5f, 5, 0.5f}, {0, 0, 0}, {1, 1, 1});
        QCOMPARE(position(backend, copies[1]), QVector3D(3.5f, 5, 0.5f));
        QCOMPARE(position(backend, hand), QVector3D(3, 0, 0));
    }

    void parentsRoundTrip() {
        QTemporaryDir dir;
        const QString path = dir.filePath("linked.omablend");
        Backend backend;
        // A removed object leaves the ids numbered unlike a fresh scene's,
        // so the links have to follow their objects, not their numbers.
        backend.remove(backend.add("torus"));
        backend.remove(backend.add("torus"));
        const int body = backend.add("cube", {0, 0, 0});
        const int arm = backend.add("cube", {2, 0, 0});
        const int hand = backend.add("cube", {3, 0, 0});
        backend.setParent({arm}, body);
        backend.setParent({hand}, arm);
        QVERIFY(backend.saveAs(path));
        const QJsonArray objects = QJsonDocument::fromJson(read(path)).object().value("objects").toArray();
        // By place in the list, from 0, and only for a linked object.
        QVERIFY(!objects[0].toObject().contains("parent"));
        QCOMPARE(objects[1].toObject().value("parent"), QJsonValue(0));
        QCOMPARE(objects[2].toObject().value("parent"), QJsonValue(1));
        QCOMPARE(QJsonDocument::fromJson(read(path)).object().value("version").toInt(), 2);

        Backend other;
        other.add("cone");
        QVERIFY(other.open(path));
        QCOMPARE(withoutIds(other.objects()), withoutIds(backend.objects()));
        QVERIFY(other.objects()[0].id != body);
        QCOMPARE(other.parentOf(other.objects()[2].id), other.objects()[1].id);
        QVERIFY(!other.dirty());
        // Opened, the links work: moving the parent carries both.
        other.setTransform(other.objects()[0].id, {0, 1, 0}, {0, 0, 0}, {1, 1, 1});
        QCOMPARE(other.objects()[2].position, QVector3D(3, 1, 0));
    }

    void aParentMadeAgainIsTheSavedScene() {
        // Dirty compares links by place in the list, not by id: a parent
        // removed and made again, just as it was, with the child linked to
        // it again, is the scene the file holds.
        QTemporaryDir dir;
        Backend backend;
        const int ball = backend.add("sphere", {2, 0, 0});
        const int box = backend.add("cube", {0, 0.5f, 0});
        backend.setParent({ball}, box);
        QVERIFY(backend.saveAs(dir.filePath("again.omablend")));
        backend.remove(box);
        const int again = backend.add("cube", {0, 0.5f, 0});
        QVERIFY(again != box);
        QVERIFY(backend.dirty());
        backend.setParent({ball}, again);
        QVERIFY(!backend.dirty());
    }

    void aChildMayComeBeforeItsParent() {
        QTemporaryDir dir;
        const QString path = dir.filePath("written.omablend");
        auto entry = [](const QString &name, double x) {
            return QJsonObject{{"name", name},        {"kind", "cube"},
                               {"position", QJsonArray{x, 0, 0}}, {"rotation", QJsonArray{0, 0, 0}},
                               {"scale", QJsonArray{1, 1, 1}},    {"color", "#b8bcc4"}};
        };
        QJsonObject hand = entry("Hand", 3), arm = entry("Arm", 2), body = entry("Body", 0);
        hand.insert("parent", 1);
        arm.insert("parent", 2);
        const QJsonObject root{{"format", "omablend"}, {"version", 2}, {"objects", QJsonArray{hand, arm, body}}};
        QVERIFY(write(path, QJsonDocument(root).toJson()));
        Backend backend;
        QVERIFY2(backend.open(path), qPrintable(backend.error()));
        const QVector<SceneObject> &objects = backend.objects();
        QCOMPARE(backend.parentOf(objects[0].id), objects[1].id);
        QCOMPARE(backend.parentOf(objects[1].id), objects[2].id);
        QCOMPARE(backend.parentOf(objects[2].id), -1);
        backend.setTransform(objects[2].id, {0, 0, 1}, {0, 0, 0}, {1, 1, 1});
        QCOMPARE(backend.objects()[0].position, QVector3D(3, 0, 1));
    }

    void badParentsAreRefused_data() {
        QTest::addColumn<QJsonValue>("first");
        QTest::addColumn<QJsonValue>("second");
        QTest::addColumn<QString>("message");
        const QString bad = "linked.omablend: object %1 has no valid parent.";
        QTest::newRow("past the end") << QJsonValue(2) << QJsonValue() << bad.arg(1);
        QTest::newRow("negative") << QJsonValue() << QJsonValue(-1) << bad.arg(2);
        QTest::newRow("not whole") << QJsonValue(0.5) << QJsonValue() << bad.arg(1);
        QTest::newRow("a name") << QJsonValue("Two") << QJsonValue() << bad.arg(1);
        const QString loop = "linked.omablend: object %1 is its own parent, or its parents lead back to it.";
        QTest::newRow("itself") << QJsonValue() << QJsonValue(1) << loop.arg(2);
        QTest::newRow("each other's") << QJsonValue(1) << QJsonValue(0) << loop.arg(1);
    }

    void badParentsAreRefused() {
        QFETCH(QJsonValue, first);
        QFETCH(QJsonValue, second);
        QFETCH(QString, message);
        QTemporaryDir dir;
        const QString path = dir.filePath("linked.omablend");
        QJsonArray objects;
        for (const QJsonValue &parent : {first, second}) {
            QJsonObject object{{"name", "Box"},
                               {"kind", "cube"},
                               {"position", QJsonArray{0, 0, 0}},
                               {"rotation", QJsonArray{0, 0, 0}},
                               {"scale", QJsonArray{1, 1, 1}},
                               {"color", "#b8bcc4"}};
            if (!parent.isUndefined() && !parent.isNull())
                object.insert("parent", parent);
            objects << object;
        }
        QVERIFY(write(path, QJsonDocument(QJsonObject{{"format", "omablend"}, {"version", 2}, {"objects", objects}}).toJson()));
        Backend backend;
        const int kept = backend.add("cube");
        QVERIFY(!backend.open(path));
        QCOMPARE(backend.error(), message);
        // Refused, the scene open before stays as it was.
        QCOMPARE(backend.count(), 1);
        QCOMPARE(backend.objects()[0].id, kept);
    }
};

QTEST_MAIN(SceneTests)
#include "scene_tests.moc"
