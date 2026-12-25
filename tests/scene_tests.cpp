// The scene without a window: the meshes and the Backend's objects,
// selection, undo, and files.

#include <QDir>
#include <QElapsedTimer>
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
#include "modifiers.h"
#include "objexport.h"
#include "picking.h"
#include "scenediff.h"
#include "subdivision.h"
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
    void importModel(const QString &folder) override { asked = "import", suggested = folder; }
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

// A cube one unit across with its middle at `middle`, in its own space.
PolyMesh cubeAt(const QVector3D &middle) {
    PolyMesh mesh = makePrimitive("cube");
    for (QVector3D &v : mesh.vertices)
        v += middle;
    return mesh;
}

Modifier mirrorOf(bool x, bool y, bool z) {
    Modifier m;
    m.type = Modifier::Mirror;
    m.axes[0] = x, m.axes[1] = y, m.axes[2] = z;
    return m;
}

Modifier subdivisionOf(int levels) {
    Modifier m;
    m.type = Modifier::Subdivision;
    m.levels = levels;
    return m;
}

Modifier arrayOf(int count, const QVector3D &offset) {
    Modifier m;
    m.type = Modifier::Array;
    m.count = count;
    m.offset = offset;
    return m;
}

// Whether every edge of every face is met by exactly one other face going
// the other way: a closed surface, every face wound outward with the rest.
bool closed(const PolyMesh &mesh) {
    QHash<QPair<int, int>, int> directed;
    for (const QVector<int> &face : mesh.faces)
        for (qsizetype c = 0; c < face.size(); ++c)
            ++directed[{face[c], face[(c + 1) % face.size()]}];
    for (auto it = directed.cbegin(); it != directed.cend(); ++it)
        if (it.value() != 1 || directed.value({it.key().second, it.key().first}) != 1)
            return false;
    return true;
}

// How many steps undo holds, counted by taking them all back and redoing
// them, which leaves the scene as it was.
int undoSteps(Backend &backend) {
    int steps = 0;
    for (; backend.canUndo(); ++steps)
        backend.undo();
    for (int i = 0; i < steps; ++i)
        backend.redo();
    return steps;
}

QVector<Modifier> modifiersOf(const Backend &backend, int id) {
    for (const SceneObject &object : backend.objects())
        if (object.id == id)
            return object.modifiers;
    return {};
}

const SceneObject &objectOf(const Backend &backend, int id) {
    for (const SceneObject &object : backend.objects())
        if (object.id == id)
            return object;
    return backend.objects().first();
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

    // A large mesh edited for long would fill the memory: the oldest steps go
    // then, and the newest never does.
    void undoKeepsToItsMemory() {
        Backend backend;
        const int id = backend.addMesh(subdivided(makePrimitive("cube"), 5));
        const PolyMesh start = backend.storedObjects().last().mesh;
        // Only the points differ, so that is all a step may be counted as.
        const qint64 step = start.vertices.size() * qint64(sizeof(QVector3D));
        const auto edit = [&](int to) {
            PolyMesh mesh = backend.storedObjects().last().mesh;
            mesh.vertices[0] = QVector3D(to, 0, 0);
            QVERIFY(backend.setMesh(id, mesh));
        };
        const auto at = [&] { return int(backend.storedObjects().last().mesh.vertices[0].x()); };
        const qint64 before = backend.undoBytes();
        for (int i = 1; i <= 10; ++i)
            edit(i);
        const qint64 each = (backend.undoBytes() - before) / 10;
        QVERIFY2(each >= step && each < 2 * step, qPrintable(QString("%1 for %2").arg(each).arg(step)));
        // Many small steps are kept, whatever their number.
        for (int i = 0; i < 300; ++i)
            backend.rename(id, QString("Rock %1").arg(i));
        for (int i = 0; i < 300; ++i)
            backend.undo();
        QCOMPARE(at(), 10);
        backend.undo();
        QCOMPARE(at(), 9);
        backend.redo();

        backend.setUndoLimit(5 * each + each / 2);
        for (int i = 11; i <= 40; ++i) {
            edit(i);
            QVERIFY(backend.undoBytes() <= backend.undoLimit());
        }
        for (int i = 39; i >= 35; --i) {
            QVERIFY(backend.canUndo());
            backend.undo();
            QCOMPARE(at(), i);
        }
        QVERIFY(!backend.canUndo());
        for (int i = 36; i <= 40; ++i) {
            backend.redo();
            QCOMPARE(at(), i);
        }
        // Even one that is too much by itself can be taken back.
        backend.setUndoLimit(0);
        edit(41);
        QVERIFY(backend.canUndo());
        backend.undo();
        QCOMPARE(at(), 40);
        QVERIFY(!backend.canUndo());
    }

    // What modifiers made is let go before any step is, and made again when
    // one goes back that far.
    void undoGivesUpWhatCanBeMadeAgainFirst() {
        Backend backend;
        const int id = backend.addMesh(subdivided(makePrimitive("cube"), 3));
        backend.addModifier(id, "subdivision");
        const auto smooth = [&] { return evaluatedMesh(backend.objects().last()); };
        const qsizetype faces = smooth().faces.size();
        const auto edit = [&](int to) {
            PolyMesh mesh = backend.storedObjects().last().mesh;
            mesh.vertices[0] = QVector3D(to, 0, 0);
            QVERIFY(backend.setMesh(id, mesh));
            smooth();
        };
        for (int i = 1; i <= 4; ++i)
            edit(i);
        const qint64 full = backend.undoBytes();
        backend.setUndoLimit(full / 2);
        QVERIFY(backend.undoBytes() <= full / 2);
        for (int i = 3; i >= 1; --i) {
            QVERIFY(backend.canUndo());
            backend.undo();
            QCOMPARE(int(backend.storedObjects().last().mesh.vertices[0].x()), i);
            QCOMPARE(smooth().faces.size(), faces);
        }
        QVERIFY(backend.canUndo());
    }

    // A change another program made is shown with its before, which is a step
    // told by its place: that moves when older ones go.
    void aChangeIsShownThoughStepsGo() {
        Backend backend;
        const int id = backend.addMesh(subdivided(makePrimitive("cube"), 5));
        const auto edited = [&](int to) {
            SceneState state = SceneState::of(backend);
            state.objects.last().mesh.vertices[0] = QVector3D(to, 0, 0);
            return state;
        };
        for (int i = 1; i <= 3; ++i)
            QVERIFY(backend.setMesh(id, edited(i).objects.last().mesh));
        backend.setUndoLimit(backend.undoBytes());
        for (int i = 4; i <= 12; ++i) {
            backend.takeState(edited(i));
            QVERIFY(!backend.change().isEmpty());
        }
        const auto at = [&] { return int(backend.storedObjects().last().mesh.vertices[0].x()); };
        QCOMPARE(at(), 12);
        backend.toggleChange();
        QVERIFY(at() < 12);
        backend.toggleChange();
        QCOMPARE(at(), 12);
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
        QCOMPARE(root.value("version").toInt(), 3);
        // Floats are written as the shortest decimal that reads back the same.
        QVERIFY(read(path).contains("0.1,"));

        Backend other;
        other.add("cube");
        QVERIFY(other.open(path));
        QVERIFY(sameScene(other.objects(), backend.objects()));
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
        QCOMPARE(QJsonDocument::fromJson(read(path)).object().value("version").toInt(), 3);

        Backend other;
        QVERIFY(other.open(path));
        QVERIFY(sameScene(other.objects(), backend.objects()));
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
        QTest::newRow("newer version") << QByteArray(R"({"format": "omablend", "version": 4, "objects": []})") << int(SceneError::NewerVersion);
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
        QCOMPARE(QJsonDocument::fromJson(read(path)).object().value("version").toInt(), 3);

        Backend other;
        QVERIFY(other.open(path));
        QVERIFY(sameScene(other.objects(), backend.objects()));
        QVERIFY(!other.dirty());
        QCOMPARE(other.get(other.objects()[1].id).value("roughness").toFloat(), 0.15f);
    }

    void plainScenesAreWrittenAsBefore() {
        // A scene of plain objects, as written before there were materials,
        // opens and saves again with nothing added but the ids of version 3
        // and the mesh moved to the root, and naming the defaults is the
        // same as leaving them out.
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
                    [0.5, 0, -0.75],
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
        const SceneObject &plane = backend.storedObjects().first();
        const QByteArray after = QByteArray("{\n    \"format\": \"omablend\",\n    \"meshes\": {\n        \"MESH\": {\n"
                                            "            \"faces\": [\n                [0, 1, 2, 3]\n            ],\n"
                                            "            \"vertices\": [\n                [-0.5, 0, 0.5],\n                [0.5, 0, 0.5],\n"
                                            "                [0.5, 0, -0.75],\n                [-0.5, 0, -0.5]\n            ]\n        }\n    },\n"
                                            "    \"objects\": [\n        {\n            \"color\": \"#b8bcc4\",\n            \"id\": \"KEY\",\n"
                                            "            \"kind\": \"plane\",\n            \"mesh\": \"MESH\",\n            \"name\": \"Plane\",\n"
                                            "            \"position\": [0, 0, 0],\n            \"rotation\": [0, 0, 0],\n            \"scale\": [1, 1, 1]\n"
                                            "        }\n    ],\n    \"version\": 3\n}\n")
                                     .replace("MESH", plane.meshId.toUtf8()).replace("KEY", plane.key.toUtf8());
        QCOMPARE(read(dir.filePath("again.omablend")), after);

        QByteArray named = before;
        named.replace(R"("name": "Plane",)", R"("name": "Plane", "metallic": 0, "roughness": 0.6, "emission": 0, "shading": "auto",)");
        QVERIFY(write(path, named));
        QVERIFY(backend.open(path));
        QVERIFY(backend.objects().first().material.isDefault());
        QVERIFY(backend.saveAs(dir.filePath("again.omablend")));
        QCOMPARE(read(dir.filePath("again.omablend")), after);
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

    void manyCopiesGetNamesOfTheirOwn() {
        Backend backend;
        const int a = backend.add("cube"), b = backend.add("cube"), c = backend.add("cube");
        backend.rename(a, "Leg");
        backend.rename(b, "Leg 2 7");
        backend.rename(c, "Leg 5");
        backend.selectAll();
        backend.duplicateSelected();
        backend.selectAll();
        backend.duplicateSelected();
        QStringList names;
        for (const SceneObject &object : backend.objects())
            names << object.name;
        // The first number free, whichever of those copied asks for it.
        QCOMPARE(names.mid(0, 6), (QStringList{"Leg", "Leg 2 7", "Leg 5", "Leg 2", "Leg 2 2", "Leg 3"}));
        QCOMPARE(QSet<QString>(names.begin(), names.end()).size(), 12);
        // In a scene of its own order again after every other one went.
        const QVector<SceneObject> before = backend.objects();
        QList<int> odd;
        for (int row = 0; row < backend.count(); row += 2)
            odd << before[row].id;
        backend.selectObjects(odd, false);
        backend.removeSelected();
        QCOMPARE(backend.count(), 6);
        backend.undo();
        QCOMPARE(backend.objects(), before);
        QCOMPARE(backend.selectedIds(), odd);
    }

    void savingInADragLeavesNothingUnsaved() {
        QTemporaryDir dir;
        Backend backend;
        const int cube = backend.add("cube");
        QVERIFY(backend.saveAs(dir.filePath("drag.omablend")));
        backend.previewTransforms({{cube, {1, 0, 0}, {}, {1, 1, 1}}});
        QVERIFY(backend.dirty());
        QVERIFY(backend.save());
        QVERIFY(!backend.dirty());
        backend.previewTransforms({{cube, {2, 0, 0}, {}, {1, 1, 1}}});
        QVERIFY(backend.dirty());
        // The file has it at 1, so that is where nothing is unsaved.
        backend.previewTransforms({{cube, {1, 0, 0}, {}, {1, 1, 1}}});
        backend.commitTransforms();
        QVERIFY(!backend.dirty());
        // And back where the drag began it isn't what the file has.
        backend.undo();
        QVERIFY(backend.dirty());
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
        QCOMPARE(QJsonDocument::fromJson(read(path)).object().value("version").toInt(), 3);

        Backend other;
        other.add("cone");
        QVERIFY(other.open(path));
        QVERIFY(sameScene(other.objects(), backend.objects()));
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

    // Modifiers: the evaluated mesh.

    void aMirrorReflectsAboutTheOrigin() {
        // A cube two units out along X mirrors into a second at -2: twice
        // the vertices and faces, the original's first and in their order,
        // so its numbers still name the same elements.
        const PolyMesh base = cubeAt({2, 0, 0});
        const PolyMesh mirrored = applyModifiers(base, {mirrorOf(true, false, false)}, {1, 1, 1});
        QCOMPARE(mirrored.vertices.size(), qsizetype(16));
        QCOMPARE(mirrored.faces.size(), qsizetype(12));
        QCOMPARE(mirrored.vertices.mid(0, 8), base.vertices);
        QCOMPARE(mirrored.faces.mid(0, 6), base.faces);
        for (int v = 0; v < 8; ++v)
            QCOMPARE(mirrored.vertices[8 + v], QVector3D(-base.vertices[v].x(), base.vertices[v].y(), base.vertices[v].z()));
        // The copy of the face looking along +X looks along -X, out of
        // the mirrored cube, from its far side at -2.5.
        int outward = -1;
        for (int f = 0; f < 6; ++f)
            if (faceNormal(base, f).x() > 0.9f)
                outward = f;
        QVERIFY(outward >= 0);
        const QVector3D normal = faceNormal(mirrored, 6 + outward).normalized();
        QVERIFY((normal - QVector3D(-1, 0, 0)).length() < 1e-5f);
        QVERIFY((faceCenter(mirrored, 6 + outward) - QVector3D(-2.5f, 0, 0)).length() < 1e-5f);
        // Every face of the copy faces out of it.
        for (int f = 6; f < 12; ++f)
            QVERIFY(QVector3D::dotProduct(faceNormal(mirrored, f), faceCenter(mirrored, f) - QVector3D(-2, 0, 0)) > 0);
        QVERIFY(closed(mirrored));
    }

    void aMirrorWeldsWhatLiesOnItsPlane() {
        // Half a box: a cube from x = 0 to 1 with its face on x = 0
        // removed, 8 vertices and 5 faces. Its four vertices on the plane
        // are shared with the mirrored half rather than doubled, so the two
        // halves make one closed box from -1 to 1 with no seam: 8 + 4 = 12
        // vertices, 5 + 5 = 10 faces (the top, bottom, front and back each
        // in two halves), every edge shared by two faces.
        PolyMesh half = cubeAt({0.5f, 0, 0});
        for (int f = 0; f < half.faces.size(); ++f)
            if (faceNormal(half, f).x() < -0.9f)
                half = deleteFaces(half, {f});
        QCOMPARE(half.vertices.size(), qsizetype(8));
        QCOMPARE(half.faces.size(), qsizetype(5));
        QVERIFY(!closed(half));
        const PolyMesh whole = applyModifiers(half, {mirrorOf(true, false, false)}, {1, 1, 1});
        QCOMPARE(whole.vertices.size(), qsizetype(12));
        QCOMPARE(whole.faces.size(), qsizetype(10));
        QVERIFY(closed(whole));
        QVERIFY(isValidMesh(whole));
        // No two vertices in one place.
        for (int a = 0; a < whole.vertices.size(); ++a)
            for (int b = a + 1; b < whole.vertices.size(); ++b)
                QVERIFY(whole.vertices[a] != whole.vertices[b]);
        // Within the weld's reach counts as on the plane, and stays put.
        PolyMesh nudged = half;
        for (QVector3D &v : nudged.vertices)
            if (v.x() == 0)
                v.setX(mirrorWeld / 2);
        const PolyMesh welded = applyModifiers(nudged, {mirrorOf(true, false, false)}, {1, 1, 1});
        QCOMPARE(welded.vertices.size(), qsizetype(12));
        QCOMPARE(welded.vertices.mid(0, 8), nudged.vertices);
        // A face lying wholly on the plane isn't copied: a plane mirrored
        // across itself is still the one plane.
        const PolyMesh plane = makePrimitive("plane");
        QCOMPARE(applyModifiers(plane, {mirrorOf(false, true, false)}, {1, 1, 1}), plane);
    }

    void aMirrorAlongSeveralAxes() {
        // Each axis mirrors what the ones before it made: two axes give
        // four cubes, three give eight, one in each octant.
        const PolyMesh base = cubeAt({2, 2, 2});
        const PolyMesh two = applyModifiers(base, {mirrorOf(true, false, true)}, {1, 1, 1});
        QCOMPARE(two.vertices.size(), qsizetype(32));
        QCOMPARE(two.faces.size(), qsizetype(24));
        const PolyMesh three = applyModifiers(base, {mirrorOf(true, true, true)}, {1, 1, 1});
        QCOMPARE(three.vertices.size(), qsizetype(64));
        QCOMPARE(three.faces.size(), qsizetype(48));
        QVERIFY(closed(three));
        QSet<QString> octants;
        for (const QVector3D &v : three.vertices)
            octants.insert(QString("%1%2%3").arg(v.x() > 0).arg(v.y() > 0).arg(v.z() > 0));
        QCOMPARE(octants.size(), 8);
        // Every face still faces out of its own cube.
        for (int f = 0; f < three.faces.size(); f += 1) {
            const QVector3D c = faceCenter(three, f);
            const QVector3D cube(c.x() > 0 ? 2 : -2, c.y() > 0 ? 2 : -2, c.z() > 0 ? 2 : -2);
            QVERIFY(QVector3D::dotProduct(faceNormal(three, f), c - cube) > 0);
        }
        // No axis at all changes nothing.
        QCOMPARE(applyModifiers(base, {mirrorOf(false, false, false)}, {1, 1, 1}), base);
    }

    void anArrayStepsAlongItsOffset() {
        const PolyMesh base = makePrimitive("cube");
        const PolyMesh three = applyModifiers(base, {arrayOf(3, {2, 0, 1})}, {1, 1, 1});
        QCOMPARE(three.vertices.size(), qsizetype(24));
        QCOMPARE(three.faces.size(), qsizetype(18));
        QCOMPARE(three.vertices.mid(0, 8), base.vertices);
        QCOMPARE(three.faces.mid(0, 6), base.faces);
        for (int v = 0; v < 8; ++v) {
            QCOMPARE(three.vertices[8 + v], base.vertices[v] + QVector3D(2, 0, 1));
            QCOMPARE(three.vertices[16 + v], base.vertices[v] + QVector3D(4, 0, 2));
        }
        for (int f = 0; f < 6; ++f)
            for (int c = 0; c < base.faces[f].size(); ++c)
                QCOMPARE(three.faces[12 + f][c], base.faces[f][c] + 16);
        // A count of one is the original alone.
        QCOMPARE(applyModifiers(base, {arrayOf(1, {2, 0, 0})}, {1, 1, 1}), base);
    }

    void anArraysOffsetIsInSceneUnits() {
        // A table leg: scaled thin, its copy 2.2 units over is 2.2 units
        // over in the scene, not 0.22, whichever way the leg is turned.
        SceneObject leg;
        leg.kind = "cube";
        leg.mesh = makePrimitive("cube");
        leg.position = {1.1f, 0.48f, 0.6f};
        leg.scale = {0.1f, 0.96f, 0.1f};
        leg.modifiers = {arrayOf(2, {-2.2f, 0, 0})};
        for (const QVector3D &rotation : {QVector3D(), QVector3D(0, 90, 0)}) {
            leg.rotation = rotation;
            const PolyMesh mesh = evaluatedMesh(leg);
            const QMatrix4x4 placed = objectTransform(leg);
            const QVector3D along = QQuaternion::fromEulerAngles(rotation).rotatedVector({-2.2f, 0, 0});
            for (int v = 0; v < 8; ++v)
                QVERIFY((placed.map(mesh.vertices[8 + v]) - placed.map(mesh.vertices[v]) - along).length() < 1e-4f);
        }
        // An axis scaled to nothing moves nothing, rather than dividing by
        // zero; the others still move as asked.
        leg.rotation = {};
        leg.scale = {0, 2, 1};
        leg.modifiers = {arrayOf(2, {3, 1, 0})};
        const PolyMesh flat = evaluatedMesh(leg);
        QCOMPARE(flat.vertices[8], leg.mesh.vertices[0] + QVector3D(0, 0.5f, 0));
        for (const QVector3D &v : flat.vertices)
            QVERIFY(std::isfinite(v.x()) && std::isfinite(v.y()) && std::isfinite(v.z()));
    }

    void theStackRunsInOrder() {
        // Mirror then array: the pair is repeated. Array then mirror: the
        // row is mirrored. The same two modifiers make different shapes.
        const PolyMesh base = cubeAt({2, 0, 0});
        const Modifier mirror = mirrorOf(true, false, false), array = arrayOf(2, {10, 0, 0});
        auto middles = [](const PolyMesh &mesh) {
            QSet<float> xs;
            for (int f = 0; f < mesh.faces.size(); ++f)
                xs.insert(std::round(faceCenter(mesh, f).x()));
            QList<float> sorted(xs.cbegin(), xs.cend());
            std::sort(sorted.begin(), sorted.end());
            return sorted;
        };
        const PolyMesh mirrorFirst = applyModifiers(base, {mirror, array}, {1, 1, 1});
        const PolyMesh arrayFirst = applyModifiers(base, {array, mirror}, {1, 1, 1});
        QCOMPARE(mirrorFirst.faces.size(), qsizetype(24));
        QCOMPARE(arrayFirst.faces.size(), qsizetype(24));
        QVERIFY(middles(mirrorFirst).contains(8) && middles(mirrorFirst).contains(12) && !middles(mirrorFirst).contains(-12));
        QVERIFY(middles(arrayFirst).contains(-12) && middles(arrayFirst).contains(12) && !middles(arrayFirst).contains(8));
        // Either way the base comes first, its numbers unchanged.
        for (const PolyMesh &mesh : {mirrorFirst, arrayFirst}) {
            QCOMPARE(mesh.vertices.mid(0, base.vertices.size()), base.vertices);
            QCOMPARE(mesh.faces.mid(0, base.faces.size()), base.faces);
        }
        // A subdivision anywhere in the stack keeps the vertex numbers, each
        // base vertex's point moved toward the smooth surface but still
        // first and in its order, so vertex v of the result is the one
        // made from vertex v of the base. The faces are its quads, so the
        // base's face numbers no longer name anything in the result.
        for (const QVector<Modifier> &stack : {QVector<Modifier>{subdivisionOf(1), mirror, array},
                                               QVector<Modifier>{mirror, subdivisionOf(2), array}}) {
            const PolyMesh mesh = applyModifiers(base, stack, {1, 1, 1});
            const PolyMesh smooth = subdivided(base, stack[0].type == Modifier::Subdivision ? 1 : 0);
            QVERIFY(mesh.vertices.size() > base.vertices.size());
            QVERIFY(mesh.faces.mid(0, base.faces.size()) != base.faces);
            QVERIFY(std::all_of(mesh.faces.cbegin(), mesh.faces.cend(), [](const QVector<int> &f) { return f.size() == 4; }));
            if (stack[0].type == Modifier::Subdivision)
                QCOMPARE(mesh.vertices.mid(0, base.vertices.size()), smooth.vertices.mid(0, base.vertices.size()));
        }
        // Each base corner of a cube 2 over moves 4/9 of the way in toward
        // the cube's middle, still vertex v.
        const PolyMesh once = applyModifiers(base, {subdivisionOf(1)}, {1, 1, 1});
        for (int v = 0; v < 8; ++v)
            QVERIFY((once.vertices[v] - (QVector3D(2, 0, 0) + (base.vertices[v] - QVector3D(2, 0, 0)) * 5 / 9)).length() < 1e-5f);
        // A disabled modifier is passed over.
        Modifier off = mirror;
        off.enabled = false;
        QCOMPARE(applyModifiers(base, {off, array}, {1, 1, 1}), applyModifiers(base, {array}, {1, 1, 1}));
    }

    void withNothingEnabledTheMeshIsItsOwn() {
        // No modifier, or none enabled: the evaluated mesh is the object's
        // own, sharing its data, so comparing the two is instant.
        SceneObject object;
        object.kind = "cube";
        object.mesh = makePrimitive("cube");
        QVERIFY(evaluatedMesh(object).vertices.constData() == object.mesh.vertices.constData());
        Modifier off = arrayOf(5, {1, 0, 0});
        off.enabled = false;
        object.modifiers = {off};
        QVERIFY(evaluatedMesh(object).vertices.constData() == object.mesh.vertices.constData());
        QVERIFY(!object.evaluated);
        // Once worked out, it is kept until the mesh, the modifiers or the
        // scale change.
        object.modifiers[0].enabled = true;
        const PolyMesh first = evaluatedMesh(object);
        QCOMPARE(first.faces.size(), qsizetype(30));
        QVERIFY(evaluatedMesh(object).vertices.constData() == first.vertices.constData());
        object.scale = {2, 1, 1};
        QCOMPARE(evaluatedMesh(object).vertices[8], object.mesh.vertices[0] + QVector3D(0.5f, 0, 0));
        object.mesh.vertices[0] = {-1, -1, -1};
        QCOMPARE(evaluatedMesh(object).vertices[8], QVector3D(-0.5f, -1, -1));
        // A copy keeps the result, and a change to the copy is its own.
        SceneObject copy = object;
        copy.modifiers[0].count = 2;
        QCOMPARE(evaluatedMesh(copy).faces.size(), qsizetype(12));
        QCOMPARE(evaluatedMesh(object).faces.size(), qsizetype(30));
    }

    void stackedArraysStopAtTheCap() {
        // Three arrays of 100 would make a million cubes. The first two make
        // 10,000 (60,000 faces, 80,000 vertices); the third then has room
        // for three more copies of that under the face cap, 240,000 faces,
        // and stops there, saying so, rather than hanging.
        const PolyMesh base = makePrimitive("cube");
        const QVector<Modifier> stack{arrayOf(100, {1, 0, 0}), arrayOf(100, {0, 1, 0}), arrayOf(100, {0, 0, 1})};
        bool cut = false;
        const PolyMesh two = applyModifiers(base, stack.mid(0, 2), {1, 1, 1}, &cut);
        QVERIFY(!cut);
        QCOMPARE(two.faces.size(), qsizetype(60000));
        const PolyMesh three = applyModifiers(base, stack, {1, 1, 1}, &cut);
        QVERIFY(cut);
        QCOMPARE(three.faces.size(), qsizetype(240000));
        QVERIFY(three.faces.size() <= maxEvaluatedFaces && three.vertices.size() <= maxEvaluatedVertices);
        // A mirror that wouldn't fit is left out whole.
        const PolyMesh mirrored = applyModifiers(three, {mirrorOf(true, false, false)}, {1, 1, 1}, &cut);
        QVERIFY(cut);
        QCOMPARE(mirrored.faces.size(), three.faces.size());
    }

    void aSubdivisionRoundsTheEvaluatedMesh() {
        // A cube's 8 vertices and 6 faces through evaluatedMesh(), as an
        // object draws it: each level four times the faces, and a vertex
        // more for every edge and face, 26, 98 and 386. It stays closed and
        // shrinks inside the cube, the corners furthest in.
        SceneObject cube;
        cube.kind = "cube";
        cube.mesh = makePrimitive("cube");
        const int vertices[] = {8, 26, 98, 386}, faces[] = {6, 24, 96, 384};
        float lastCorner = 0.5f;
        for (int levels = 1; levels <= 3; ++levels) {
            cube.modifiers = {subdivisionOf(levels)};
            bool cut = true;
            const PolyMesh mesh = evaluatedMesh(cube, &cut);
            QVERIFY(!cut);
            QCOMPARE(mesh.vertices.size(), qsizetype(vertices[levels]));
            QCOMPARE(mesh.faces.size(), qsizetype(faces[levels]));
            QCOMPARE(mesh, subdivided(cube.mesh, levels));
            QVERIFY(closed(mesh));
            for (const QVector3D &v : mesh.vertices)
                QVERIFY(std::abs(v.x()) <= 0.5f && std::abs(v.y()) <= 0.5f && std::abs(v.z()) <= 0.5f);
            // Vertex 0 is still the corner, further in at every level.
            const float corner = std::abs(mesh.vertices[0].x());
            QVERIFY(corner < lastCorner);
            lastCorner = corner;
        }
        // Switched off, the cube is its own mesh again.
        cube.modifiers[0].enabled = false;
        QVERIFY(evaluatedMesh(cube).vertices.constData() == cube.mesh.vertices.constData());
    }

    void subdivisionTakesItsPlaceInTheStack() {
        // Subdivide then array: the smooth cube, then a copy of it. Array
        // then subdivide: two cubes, then both smoothed. Disjoint copies
        // smooth alike, so the same surface either way, 48 faces and 52
        // vertices, but numbered differently: the copy's vertices follow
        // all 26 of the first in one, and in the other the two cubes'
        // corners lead, then their edges, then their faces.
        const PolyMesh base = makePrimitive("cube");
        const QVector3D step(3, 0, 0);
        const PolyMesh smoothFirst = applyModifiers(base, {subdivisionOf(1), arrayOf(2, step)}, {1, 1, 1});
        const PolyMesh arrayFirst = applyModifiers(base, {arrayOf(2, step), subdivisionOf(1)}, {1, 1, 1});
        for (const PolyMesh &mesh : {smoothFirst, arrayFirst}) {
            QCOMPARE(mesh.vertices.size(), qsizetype(52));
            QCOMPARE(mesh.faces.size(), qsizetype(48));
            QVERIFY(closed(mesh));
        }
        const PolyMesh one = subdivided(base, 1);
        for (int v = 0; v < 26; ++v)
            QCOMPARE(smoothFirst.vertices[26 + v], one.vertices[v] + step);
        for (int v = 0; v < 8; ++v) {
            QCOMPARE(arrayFirst.vertices[v], one.vertices[v]);
            QCOMPARE(arrayFirst.vertices[8 + v], one.vertices[v] + step);
        }
        QVERIFY(smoothFirst != arrayFirst);
        auto pointsOf = [](const PolyMesh &mesh) {
            QList<QString> points;
            for (const QVector3D &v : mesh.vertices)
                points << QString("%1 %2 %3").arg(v.x(), 0, 'f', 4).arg(v.y(), 0, 'f', 4).arg(v.z(), 0, 'f', 4);
            std::sort(points.begin(), points.end());
            return points;
        };
        QCOMPARE(pointsOf(smoothFirst), pointsOf(arrayFirst));

        // Half a box, open on the mirror plane, subdivided alone stays
        // open. Mirrored first, its two halves share the plane's vertices,
        // so subdividing smooths across the seam into one closed surface:
        // every edge shared by exactly two faces, no point left on the
        // old box's corners.
        PolyMesh half = cubeAt({0.5f, 0, 0});
        for (int f = 0; f < half.faces.size(); ++f)
            if (faceNormal(half, f).x() < -0.9f)
                half = deleteFaces(half, {f});
        QVERIFY(!closed(applyModifiers(half, {subdivisionOf(2)}, {1, 1, 1})));
        const PolyMesh whole = applyModifiers(half, {mirrorOf(true, false, false), subdivisionOf(2)}, {1, 1, 1});
        QCOMPARE(whole.faces.size(), qsizetype(10 * 4 * 4));
        QVERIFY(closed(whole));
        QVERIFY(isValidMesh(whole));
        QHash<MeshEdge, int> uses;
        for (const QVector<int> &face : whole.faces)
            for (qsizetype c = 0; c < face.size(); ++c)
                ++uses[makeEdge(face[c], face[(c + 1) % face.size()])];
        for (auto it = uses.cbegin(); it != uses.cend(); ++it)
            QCOMPARE(it.value(), 2);
        for (const QVector3D &v : whole.vertices)
            QVERIFY(std::abs(v.x()) < 1 - 1e-3f && std::abs(v.y()) < 0.5f - 1e-3f);
        // The other way round, the half is smoothed on its own first, its
        // open side left flat on the plane, and mirrored after: a
        // different shape.
        QVERIFY(applyModifiers(half, {subdivisionOf(2), mirrorOf(true, false, false)}, {1, 1, 1}) != whole);
    }

    void aSubdivisionStopsAtTheCap() {
        // Two arrays of 100 make 10,000 cubes, 60,000 faces. Four levels
        // would make 15 million; two, 960,000. One level, 240,000, is the
        // most that fits, so that is what is made, cut, in moments: the
        // size is worked out before anything is.
        const PolyMesh base = makePrimitive("cube");
        const QVector<Modifier> grid{arrayOf(100, {1.5f, 0, 0}), arrayOf(100, {0, 1.5f, 0})};
        for (int levels : {4, 2}) {
            QElapsedTimer timer;
            timer.start();
            bool cut = false;
            const PolyMesh mesh = applyModifiers(base, grid + QVector<Modifier>{subdivisionOf(levels)}, {1, 1, 1}, &cut);
            QVERIFY(cut);
            QCOMPARE(mesh.faces.size(), qsizetype(240000));
            QVERIFY(mesh.faces.size() <= maxEvaluatedFaces && mesh.vertices.size() <= maxEvaluatedVertices);
            QVERIFY2(timer.elapsed() < 5000, qPrintable(QString::number(timer.elapsed())));
        }
        // One level that fits isn't cut.
        bool cut = true;
        applyModifiers(base, grid + QVector<Modifier>{subdivisionOf(1)}, {1, 1, 1}, &cut);
        QVERIFY(!cut);
        // When not even one level fits, the mesh is left as it was, cut:
        // 120,000 faces would make 480,000.
        const PolyMesh big = applyModifiers(base, {arrayOf(100, {1.5f, 0, 0}), arrayOf(100, {0, 1.5f, 0}), arrayOf(2, {0, 0, 1.5f})},
                                            {1, 1, 1});
        QCOMPARE(big.faces.size(), qsizetype(120000));
        bool smoothed = true;
        const PolyMesh same = applyModifiers(big, {subdivisionOf(1)}, {1, 1, 1}, &cut, &smoothed);
        QVERIFY(cut && !smoothed);
        QCOMPARE(same, big);
        // The vertices are held to their limit too, even where unused
        // vertices rather than faces would take it over.
        PolyMesh crowded = base;
        crowded.vertices.resize(maxEvaluatedVertices - 10);
        const PolyMesh kept = applyModifiers(crowded, {subdivisionOf(1)}, {1, 1, 1}, &cut);
        QVERIFY(cut);
        QCOMPARE(kept.vertices.size(), crowded.vertices.size());
        // The panel hears of it through `selected`.
        Backend backend;
        const int cube = backend.add("cube");
        for (const Modifier &modifier : grid) {
            const int index = backend.addModifier(cube, "array");
            backend.setArrayCount(cube, index, modifier.count);
            backend.setArrayOffset(cube, index, modifier.offset);
        }
        backend.addModifier(cube, "subdivision");
        backend.setSubdivisionLevels(cube, 2, 3);
        QVERIFY(backend.selected().value("modifiersCut").toBool());
        QCOMPARE(backend.selected().value("evaluatedFaces").toInt(), 240000);
        QCOMPARE(backend.selected().value("evaluatedFaceLimit").toInt(), maxEvaluatedFaces);
    }

    // Modifiers in the scene.

    void subdivisionIsAStepThatUndoesExactly() {
        QTemporaryDir dir;
        Backend backend;
        const int cube = backend.add("cube");
        QVERIFY(backend.saveAs(dir.filePath("plain.omablend")));
        const int before = undoSteps(backend);
        QVector<QVector<Modifier>> history{modifiersOf(backend, cube)};
        auto step = [&](const std::function<void()> &call) {
            call();
            history << modifiersOf(backend, cube);
            return undoSteps(backend) == before + int(history.size()) - 1 && history.last() != history[history.size() - 2];
        };
        // A new subdivision has one level.
        QVERIFY(step([&] { QCOMPARE(backend.addModifier(cube, "subdivision"), 0); }));
        QCOMPARE(history.last()[0].type, Modifier::Subdivision);
        QCOMPARE(history.last()[0].levels, 1);
        QCOMPARE(backend.selected().value("evaluatedFaces").toInt(), 24);
        QVERIFY(step([&] { backend.setSubdivisionLevels(cube, 0, 3); }));
        QCOMPARE(backend.selected().value("evaluatedFaces").toInt(), 384);
        QVERIFY(step([&] { backend.setModifierEnabled(cube, 0, false); }));
        QVERIFY(step([&] { backend.setModifierEnabled(cube, 0, true); }));
        QVERIFY(step([&] { QCOMPARE(backend.addModifier(cube, "array"), 1); }));
        QVERIFY(step([&] { backend.removeModifier(cube, 0); }));
        QCOMPARE(modifiersOf(backend, cube)[0].type, Modifier::Array);
        for (qsizetype i = history.size() - 2; i >= 0; --i) {
            backend.undo();
            QCOMPARE(modifiersOf(backend, cube), history[i]);
        }
        QVERIFY(!backend.dirty());
        backend.redo();
        backend.redo();
        QCOMPARE(modifiersOf(backend, cube), history[2]);

        // Levels are held to 1 to maxSubdivisionLevel; once there, asking
        // for more, the same, the wrong type or no such modifier is no step.
        const int steps = undoSteps(backend);
        backend.setSubdivisionLevels(cube, 0, 3);
        backend.setSubdivisionLevels(cube, 1, 2);
        backend.setSubdivisionLevels(999, 0, 2);
        backend.setArrayCount(cube, 0, 4);
        backend.setMirrorAxes(cube, 0, true, true, true);
        QCOMPARE(undoSteps(backend), steps);
        backend.setSubdivisionLevels(cube, 0, 9);
        QCOMPARE(modifiersOf(backend, cube)[0].levels, maxSubdivisionLevel);
        backend.setSubdivisionLevels(cube, 0, 50);
        QCOMPARE(undoSteps(backend), steps + 1);
        backend.setSubdivisionLevels(cube, 0, 0);
        QCOMPARE(modifiersOf(backend, cube)[0].levels, 1);
        backend.setSubdivisionLevels(cube, 0, -3);
        QCOMPARE(undoSteps(backend), steps + 2);
        // A light has none.
        QCOMPARE(backend.addModifier(backend.add("point"), "subdivision"), -1);
    }

    void applyBakesTheSubdivisionAsDrawn() {
        // A mirror then two levels: Apply on the subdivision bakes the
        // mesh exactly as it was drawn, in one step. The object was shaded
        // Auto, which drew the subdivided mesh smooth, so it becomes Smooth
        // in the same step and goes on looking the same.
        QTemporaryDir dir;
        Backend backend;
        const int cube = backend.add("cube");
        backend.setTransform(cube, {}, {}, {2, 1, 1});
        backend.addModifier(cube, "array");
        backend.addModifier(cube, "subdivision");
        backend.setSubdivisionLevels(cube, 1, 2);
        backend.addModifier(cube, "mirror");
        const PolyMesh base = objectOf(backend, cube).mesh;
        const PolyMesh drawn = evaluatedMesh(objectOf(backend, cube));
        const PolyMesh smoothed = applyModifiers(base, modifiersOf(backend, cube).mid(0, 2), {2, 1, 1});
        QCOMPARE(backend.data(backend.index(0), Backend::ShadingRole).toString(), QString("smooth"));
        const int steps = undoSteps(backend);
        QVERIFY(backend.applyModifier(cube, 1));
        QCOMPARE(objectOf(backend, cube).mesh, smoothed);
        QCOMPARE(objectOf(backend, cube).mesh.faces.size(), qsizetype(2 * 6 * 16));
        QCOMPARE(evaluatedMesh(objectOf(backend, cube)), drawn);
        QCOMPARE(modifiersOf(backend, cube).size(), qsizetype(1));
        QCOMPARE(objectOf(backend, cube).material.shading, Shading::Smooth);
        QCOMPARE(backend.data(backend.index(0), Backend::ShadingRole).toString(), QString("smooth"));
        QCOMPARE(undoSteps(backend), steps + 1);
        QVERIFY(isValidMesh(objectOf(backend, cube).mesh));
        QVERIFY(backend.saveAs(dir.filePath("baked.omablend")));
        Backend reopened;
        QVERIFY(reopened.open(dir.filePath("baked.omablend")));
        QVERIFY(sameScene(reopened.objects(), backend.objects()));
        // Undone, the stack and the shading are back as they were.
        backend.undo();
        QCOMPARE(objectOf(backend, cube).mesh, base);
        QCOMPARE(modifiersOf(backend, cube).size(), qsizetype(3));
        QCOMPARE(objectOf(backend, cube).material.shading, Shading::Auto);
        // Flat is kept as chosen: baked, it is drawn flat as before.
        backend.setShading({cube}, "flat");
        QVERIFY(backend.applyModifier(cube, 1));
        QCOMPARE(objectOf(backend, cube).material.shading, Shading::Flat);
        QCOMPARE(objectOf(backend, cube).mesh, smoothed);
    }

    void autoShadingDrawsASubdividedMeshSmooth() {
        // The angle rule would leave one level of a cube faceted, its
        // quads meeting at more than smoothAngle. Auto draws whatever a
        // subdivision smoothed as Smooth; Flat stays flat, and the setting
        // the panel and the file show stays Auto.
        Backend backend;
        const int cube = backend.add("cube");
        const int plain = backend.add("cube", {3, 0, 0});
        auto drawn = [&](int row) { return backend.data(backend.index(row), Backend::ShadingRole).toString(); };
        QCOMPARE(drawn(0), QString("auto"));
        backend.addModifier(cube, "subdivision");
        QCOMPARE(drawn(0), QString("smooth"));
        QCOMPARE(drawn(1), QString("auto"));
        QCOMPARE(backend.get(cube).value("shading").toString(), QString("auto"));
        QCOMPARE(drawnShading(objectOf(backend, cube)), Shading::Smooth);
        // Faceted under the angle rule, so the change shows: Auto would
        // split the normals at the old corners, Smooth shares one a vertex.
        const PolyMesh once = evaluatedMesh(objectOf(backend, cube));
        QVERIFY(triangulate(once, Shading::Auto).positions.size() > once.vertices.size());
        QCOMPARE(triangulate(once, Shading::Smooth).positions.size(), once.vertices.size());
        // Off, or not subdivided at all, it is the angle rule again; an
        // array alone changes nothing.
        backend.setModifierEnabled(cube, 0, false);
        QCOMPARE(drawn(0), QString("auto"));
        backend.setModifierEnabled(cube, 0, true);
        backend.addModifier(plain, "array");
        QCOMPARE(drawn(1), QString("auto"));
        // Flat and Smooth are as chosen.
        backend.setShading({cube}, "flat");
        QCOMPARE(drawn(0), QString("flat"));
        backend.setShading({cube}, "smooth");
        QCOMPARE(drawn(0), QString("smooth"));
        // A subdivision the cap cut down to no level at all smooths
        // nothing, so Auto keeps the angle rule.
        SceneObject big = objectOf(backend, plain);
        big.modifiers = {arrayOf(100, {1.5f, 0, 0}), arrayOf(100, {0, 1.5f, 0}), arrayOf(2, {0, 0, 1.5f}), subdivisionOf(1)};
        bool cut = false;
        QCOMPARE(evaluatedMesh(big, &cut).faces.size(), qsizetype(120000));
        QVERIFY(cut);
        QCOMPARE(drawnShading(big), Shading::Auto);
    }

    void modifiersAreStepsThatUndoExactly() {
        QTemporaryDir dir;
        Backend backend;
        const int cube = backend.add("cube", {0, 0.5f, 0});
        backend.setTransform(cube, {0, 0.5f, 0}, {}, {2, 1, 1});
        QVERIFY(backend.saveAs(dir.filePath("plain.omablend")));
        QVERIFY(!backend.dirty());
        const int before = undoSteps(backend);
        QVector<QVector<Modifier>> history{modifiersOf(backend, cube)};
        auto step = [&](const std::function<void()> &call) {
            call();
            history << modifiersOf(backend, cube);
            return undoSteps(backend) == before + int(history.size()) - 1 && history.last() != history[history.size() - 2];
        };
        QVERIFY(step([&] { QCOMPARE(backend.addModifier(cube, "mirror"), 0); }));
        // A new mirror mirrors along X.
        QVERIFY(history.last()[0].axes[0] && !history.last()[0].axes[1] && !history.last()[0].axes[2]);
        QVERIFY(backend.dirty());
        QVERIFY(step([&] { backend.setMirrorAxes(cube, 0, false, true, true); }));
        QVERIFY(step([&] { backend.setMirrorAxis(cube, 0, 0, true); }));
        QVERIFY(history.last()[0].axes[0] && history.last()[0].axes[1]);
        QVERIFY(step([&] { backend.setModifierEnabled(cube, 0, false); }));
        QVERIFY(step([&] { QCOMPARE(backend.addModifier(cube, "array"), 1); }));
        // A new array's copy is one object-width along its X: the cube is
        // one unit across, scaled 2.
        QCOMPARE(history.last()[1].count, 2);
        QCOMPARE(history.last()[1].offset, QVector3D(2, 0, 0));
        QVERIFY(step([&] { backend.setArrayCount(cube, 1, 5); }));
        QVERIFY(step([&] { backend.setArrayOffset(cube, 1, {0, 1.5f, 0}); }));
        QVERIFY(step([&] { backend.removeModifier(cube, 0); }));
        QCOMPARE(modifiersOf(backend, cube).size(), qsizetype(1));
        QCOMPARE(modifiersOf(backend, cube)[0].count, 5);
        // Each undo puts back exactly the list before it, and back at the
        // saved scene it is clean again.
        for (qsizetype i = history.size() - 2; i >= 0; --i) {
            backend.undo();
            QCOMPARE(modifiersOf(backend, cube), history[i]);
        }
        QVERIFY(!backend.dirty());
        backend.redo();
        QCOMPARE(modifiersOf(backend, cube), history[1]);
        QVERIFY(backend.dirty());
    }

    void unchangingModifiersAreNoSteps() {
        Backend backend;
        const int cube = backend.add("cube");
        backend.addModifier(cube, "mirror");
        backend.addModifier(cube, "array");
        const int steps = undoSteps(backend);
        const QVector<Modifier> start = modifiersOf(backend, cube);
        backend.setMirrorAxes(cube, 0, true, false, false); // As it is.
        backend.setMirrorAxis(cube, 0, 1, false);
        backend.setModifierEnabled(cube, 1, true);
        backend.setArrayCount(cube, 1, 2);
        backend.setArrayOffset(cube, 1, start[1].offset);
        // The wrong type, no such modifier, no such object.
        backend.setArrayCount(cube, 0, 4);
        backend.setMirrorAxes(cube, 1, true, true, true);
        backend.setArrayCount(cube, 2, 4);
        backend.removeModifier(cube, -1);
        backend.removeModifier(cube, 2);
        backend.setArrayCount(999, 1, 4);
        QCOMPARE(backend.addModifier(cube, "lattice"), -1);
        backend.setArrayOffset(cube, 1, {float(qQNaN()), 0, 0});
        QCOMPARE(undoSteps(backend), steps);
        QCOMPARE(modifiersOf(backend, cube), start);
        // Counts and offsets are held to their range; once there, asking
        // for more is no step.
        backend.setArrayCount(cube, 1, 500);
        QCOMPARE(modifiersOf(backend, cube)[1].count, maxArrayCount);
        backend.setArrayCount(cube, 1, 1000);
        backend.setArrayCount(cube, 1, 0);
        QCOMPARE(modifiersOf(backend, cube)[1].count, 1);
        backend.setArrayOffset(cube, 1, {1e9f, -1e9f, 0});
        QCOMPARE(modifiersOf(backend, cube)[1].offset, QVector3D(maxArrayOffset, -maxArrayOffset, 0));
        QCOMPARE(undoSteps(backend), steps + 3);
        // An object holds at most maxModifiers.
        while (modifiersOf(backend, cube).size() < maxModifiers)
            QVERIFY(backend.addModifier(cube, "mirror") >= 0);
        QCOMPARE(backend.addModifier(cube, "mirror"), -1);
    }

    void lightsAndCamerasHaveNoModifiers() {
        Backend backend;
        const int sun = backend.add("sun");
        const int camera = backend.add("camera");
        const int steps = undoSteps(backend);
        QCOMPARE(backend.addModifier(sun, "mirror"), -1);
        QCOMPARE(backend.addModifier(camera, "array"), -1);
        QCOMPARE(undoSteps(backend), steps);
        QVERIFY(modifiersOf(backend, sun).isEmpty());
        QVERIFY(!backend.get(sun).contains("modifiers"));
    }

    void duplicatesKeepTheModifiers() {
        Backend backend;
        const int cube = backend.add("cube");
        backend.addModifier(cube, "array");
        backend.setArrayCount(cube, 0, 3);
        backend.addModifier(cube, "mirror");
        backend.setModifierEnabled(cube, 1, false);
        const int copy = backend.duplicate(cube);
        QCOMPARE(modifiersOf(backend, copy), modifiersOf(backend, cube));
        backend.add("sphere");
        backend.selectAll();
        for (int id : backend.duplicateSelected())
            if (objectOf(backend, id).kind == "cube")
                QCOMPARE(modifiersOf(backend, id), modifiersOf(backend, cube));
    }

    void applyBakesTheEvaluatedMesh() {
        QTemporaryDir dir;
        Backend backend;
        const int cube = backend.add("cube");
        backend.setTransform(cube, {}, {}, {0.5f, 1, 1});
        backend.addModifier(cube, "mirror");
        backend.setMirrorAxes(cube, 0, false, true, false);
        backend.addModifier(cube, "array");
        backend.setArrayOffset(cube, 1, {0, 0, 3});
        backend.addModifier(cube, "array");
        const PolyMesh base = objectOf(backend, cube).mesh;
        const PolyMesh drawn = evaluatedMesh(objectOf(backend, cube));
        const QVariant role = backend.data(backend.index(0), Backend::MeshRole);
        QCOMPARE(role.value<PolyMesh>(), drawn);
        const int steps = undoSteps(backend);

        // Applying the second bakes the first two into the mesh and leaves
        // the third: what is drawn doesn't change, in one step.
        QVERIFY(backend.applyModifier(cube, 1));
        QCOMPARE(objectOf(backend, cube).mesh,
                 applyModifiers(base, {mirrorOf(false, true, false), arrayOf(2, {0, 0, 3})}, {0.5f, 1, 1}));
        QCOMPARE(modifiersOf(backend, cube).size(), qsizetype(1));
        QCOMPARE(modifiersOf(backend, cube)[0].offset, QVector3D(0.5f, 0, 0));
        QCOMPARE(evaluatedMesh(objectOf(backend, cube)), drawn);
        QCOMPARE(undoSteps(backend), steps + 1);
        // The baked mesh is a mesh like any other: saved, it reads back
        // the same.
        QVERIFY(isValidMesh(objectOf(backend, cube).mesh));
        QVERIFY(backend.saveAs(dir.filePath("baked.omablend")));
        Backend reopened;
        QVERIFY(reopened.open(dir.filePath("baked.omablend")));
        QVERIFY(sameScene(reopened.objects(), backend.objects()));
        // A disabled one can't be applied, as it shows nothing to bake.
        backend.setModifierEnabled(cube, 0, false);
        QVERIFY(!backend.applyModifier(cube, 0));
        QVERIFY(!backend.applyModifier(cube, 5));
        backend.setModifierEnabled(cube, 0, true);
        QVERIFY(backend.applyModifier(cube, 0));
        QVERIFY(modifiersOf(backend, cube).isEmpty());
        QCOMPARE(objectOf(backend, cube).mesh, drawn);
        // Undo takes the bakes back one at a time.
        backend.undo();
        backend.undo();
        backend.undo();
        QCOMPARE(modifiersOf(backend, cube).size(), qsizetype(1));
        backend.undo();
        QCOMPARE(objectOf(backend, cube).mesh, base);
        QCOMPARE(modifiersOf(backend, cube).size(), qsizetype(3));
    }

    void theDrawnMeshFollowsScaleAndEdits() {
        // The array's copies depend on the scale, so a new scale repaints
        // the mesh role, and so does a change to the base or the stack.
        Backend backend;
        const int cube = backend.add("cube");
        backend.addModifier(cube, "array");
        auto drawn = [&] { return backend.data(backend.index(0), Backend::MeshRole).value<PolyMesh>(); };
        QSignalSpy spy(&backend, &QAbstractItemModel::dataChanged);
        auto repainted = [&] {
            for (const QList<QVariant> &signal : std::as_const(spy)) {
                const QList<int> roles = signal.value(2).value<QList<int>>();
                if (roles.isEmpty() || roles.contains(Backend::MeshRole))
                    return true;
            }
            return false;
        };
        const QVector3D before = drawn().vertices[8];
        backend.setTransform(cube, {}, {}, {2, 2, 2});
        QVERIFY(repainted());
        QCOMPARE(drawn().vertices[8], before - QVector3D(0.5f, 0, 0));
        spy.clear();
        backend.setArrayCount(cube, 0, 3);
        QVERIFY(repainted());
        QCOMPARE(drawn().faces.size(), qsizetype(18));
        // An edit in edit mode shows in every copy at once.
        spy.clear();
        backend.setEditing(true);
        backend.selectElement(0);
        PolyMesh moved = objectOf(backend, cube).mesh;
        moved.vertices[0] += QVector3D(0, -1, 0);
        backend.previewMesh(cube, moved);
        QVERIFY(repainted());
        QCOMPARE(drawn().vertices[8], moved.vertices[0] + QVector3D(0.5f, 0, 0));
        QCOMPARE(drawn().vertices[16], moved.vertices[0] + QVector3D(1, 0, 0));
        backend.commitTransform(cube);
        // Deleting a face from the base deletes it from every copy, and
        // the base's own numbers still lead the drawn mesh.
        backend.setElementMode("face");
        backend.selectElement(0);
        QVERIFY(backend.deleteElements());
        QCOMPARE(drawn().faces.size(), qsizetype(15));
        QCOMPARE(drawn().faces.mid(0, 5), objectOf(backend, cube).mesh.faces);
        // Edit mode counts the base, which is what it edits.
        QCOMPARE(backend.editCounts().value("faces").toInt(), 5);
    }

    void theSelectedMapListsTheModifiers() {
        Backend backend;
        const int cube = backend.add("cube");
        QVERIFY(backend.selected().value("modifiers").toList().isEmpty());
        QCOMPARE(backend.selected().value("evaluatedFaces").toInt(), 6);
        backend.addModifier(cube, "mirror");
        backend.addModifier(cube, "array");
        backend.setArrayCount(cube, 1, 3);
        const QVariantList modifiers = backend.selected().value("modifiers").toList();
        QCOMPARE(modifiers.size(), qsizetype(2));
        QCOMPARE(modifiers[0].toMap().value("type").toString(), QString("mirror"));
        QCOMPARE(modifiers[0].toMap().value("axes").toList(), (QVariantList{true, false, false}));
        QCOMPARE(modifiers[1].toMap().value("type").toString(), QString("array"));
        QCOMPARE(modifiers[1].toMap().value("count").toInt(), 3);
        QCOMPARE(modifiers[1].toMap().value("offset").value<QVector3D>(), QVector3D(1, 0, 0));
        QVERIFY(modifiers[1].toMap().value("enabled").toBool());
        // Each lists its levels too, one for a new subdivision.
        QCOMPARE(modifiers[1].toMap().value("levels").toInt(), 1);
        // The centred cube's mirror doesn't weld (no vertex lies on the
        // plane), so 16 vertices, then three of those.
        QCOMPARE(backend.selected().value("evaluatedVertices").toInt(), 48);
        QCOMPARE(backend.selected().value("evaluatedFaces").toInt(), 36);
        QVERIFY(!backend.selected().value("modifiersCut").toBool());
        backend.setArrayCount(cube, 1, 100);
        backend.addModifier(cube, "array");
        backend.setArrayCount(cube, 2, 100);
        backend.addModifier(cube, "array");
        backend.setArrayCount(cube, 3, 100);
        QVERIFY(backend.selected().value("modifiersCut").toBool());
        // A subdivision lists its levels.
        backend.addModifier(cube, "subdivision");
        backend.setSubdivisionLevels(cube, 4, 3);
        QCOMPARE(backend.selected().value("modifiers").toList()[4].toMap().value("type").toString(), QString("subdivision"));
        QCOMPARE(backend.selected().value("modifiers").toList()[4].toMap().value("levels").toInt(), 3);
    }

    void modifiersRoundTrip() {
        QTemporaryDir dir;
        Backend backend;
        const int leg = backend.add("cube");
        backend.setTransform(leg, {1.1f, 0.48f, 0.6f}, {}, {0.1f, 0.96f, 0.1f});
        backend.addModifier(leg, "array");
        backend.setArrayOffset(leg, 0, {-2.2f, 0, 0});
        backend.addModifier(leg, "array");
        backend.setArrayOffset(leg, 1, {0, 0, -1.2f});
        backend.setArrayCount(leg, 1, 4);
        backend.addModifier(leg, "mirror");
        backend.setMirrorAxes(leg, 2, false, true, true);
        backend.setModifierEnabled(leg, 2, false);
        backend.addModifier(leg, "subdivision");
        backend.setSubdivisionLevels(leg, 3, 3);
        backend.add("sphere");
        QVERIFY(backend.saveAs(dir.filePath("legs.omablend")));
        const QByteArray file = read(dir.filePath("legs.omablend"));
        // Written as the format says, a list of numbers or switches on one
        // line, and "enabled" only where it is false.
        QVERIFY2(file.contains("\"offset\": [-2.2, 0, 0]"), file.constData());
        QVERIFY(file.contains("\"axes\": [false, true, true]"));
        QVERIFY(file.contains("\"levels\": 3"));
        QCOMPARE(file.count("\"levels\""), qsizetype(1));
        QCOMPARE(file.count("\"enabled\""), qsizetype(1));
        QCOMPARE(file.count("\"modifiers\""), qsizetype(1));
        Backend reopened;
        QVERIFY(reopened.open(dir.filePath("legs.omablend")));
        QVERIFY(sameScene(reopened.objects(), backend.objects()));
        QCOMPARE(reopened.objects()[0].modifiers, backend.objects()[0].modifiers);
        QVERIFY(!reopened.dirty());
        // Saved again, byte for byte the same.
        QVERIFY(reopened.saveAs(dir.filePath("again.omablend")));
        QCOMPARE(read(dir.filePath("again.omablend")), file);
    }

    void badModifiersAreRefused_data() {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<QByteArray>("modifiers");
        QTest::addColumn<QString>("message");
        const QString two = "bad.omablend: object 1's modifier 2 ";
        QTest::newRow("unknown type") << "cube" << QByteArray("[{\"type\": \"mirror\", \"axes\": [true, false, false]}, {\"type\": \"lattice\"}]")
                                      << two + "is a lattice, which Omablend doesn't know.";
        QTest::newRow("no type") << "cube" << QByteArray("[{\"type\": \"array\", \"count\": 2, \"offset\": [1, 0, 0]}, {}]")
                                 << two + "has no valid type.";
        QTest::newRow("count 0") << "cube" << QByteArray("[{\"type\": \"array\", \"count\": 0, \"offset\": [1, 0, 0]}]")
                                 << "bad.omablend: object 1's modifier 1 has no valid count.";
        QTest::newRow("count 101") << "cube" << QByteArray("[{\"type\": \"array\", \"count\": 101, \"offset\": [1, 0, 0]}]")
                                   << "bad.omablend: object 1's modifier 1 has no valid count.";
        QTest::newRow("count 2.5") << "cube" << QByteArray("[{\"type\": \"array\", \"count\": 2.5, \"offset\": [1, 0, 0]}]")
                                   << "bad.omablend: object 1's modifier 1 has no valid count.";
        QTest::newRow("no offset") << "cube" << QByteArray("[{\"type\": \"array\", \"count\": 2}]")
                                   << "bad.omablend: object 1's modifier 1 has no valid offset.";
        QTest::newRow("far offset") << "cube" << QByteArray("[{\"type\": \"array\", \"count\": 2, \"offset\": [1e6, 0, 0]}]")
                                    << "bad.omablend: object 1's modifier 1 has no valid offset.";
        QTest::newRow("two axes") << "cube" << QByteArray("[{\"type\": \"mirror\", \"axes\": [true, false]}]")
                                  << "bad.omablend: object 1's modifier 1 has no valid axes.";
        QTest::newRow("axes as numbers") << "cube" << QByteArray("[{\"type\": \"mirror\", \"axes\": [1, 0, 0]}]")
                                         << "bad.omablend: object 1's modifier 1 has no valid axes.";
        QTest::newRow("a mirror's count") << "cube" << QByteArray("[{\"type\": \"mirror\", \"axes\": [true, false, false], \"count\": 2}]")
                                          << "bad.omablend: object 1's modifier 1 has no valid count.";
        QTest::newRow("enabled as text") << "cube" << QByteArray("[{\"type\": \"mirror\", \"axes\": [true, false, false], \"enabled\": \"no\"}]")
                                         << "bad.omablend: object 1's modifier 1 has no valid enabled.";
        QTest::newRow("levels 0") << "cube" << QByteArray("[{\"type\": \"subdivision\", \"levels\": 0}]")
                                  << "bad.omablend: object 1's modifier 1 has no valid levels.";
        QTest::newRow("levels 5") << "cube" << QByteArray("[{\"type\": \"subdivision\", \"levels\": 5}]")
                                  << "bad.omablend: object 1's modifier 1 has no valid levels.";
        QTest::newRow("levels 1.5") << "cube" << QByteArray("[{\"type\": \"subdivision\", \"levels\": 1.5}]")
                                    << "bad.omablend: object 1's modifier 1 has no valid levels.";
        QTest::newRow("levels as text") << "cube" << QByteArray("[{\"type\": \"subdivision\", \"levels\": \"2\"}]")
                                        << "bad.omablend: object 1's modifier 1 has no valid levels.";
        QTest::newRow("no levels") << "cube" << QByteArray("[{\"type\": \"subdivision\"}]")
                                   << "bad.omablend: object 1's modifier 1 has no valid levels.";
        QTest::newRow("a subdivision's count") << "cube" << QByteArray("[{\"type\": \"subdivision\", \"levels\": 2, \"count\": 2}]")
                                               << "bad.omablend: object 1's modifier 1 has no valid count.";
        QTest::newRow("a subdivision's axes") << "cube" << QByteArray("[{\"type\": \"subdivision\", \"levels\": 2, \"axes\": [true, false, false]}]")
                                              << "bad.omablend: object 1's modifier 1 has no valid axes.";
        QTest::newRow("a mirror's levels") << "cube" << QByteArray("[{\"type\": \"mirror\", \"axes\": [true, false, false], \"levels\": 2}]")
                                           << "bad.omablend: object 1's modifier 1 has no valid levels.";
        QTest::newRow("an array's levels") << "cube" << QByteArray("[{\"type\": \"array\", \"count\": 2, \"offset\": [1, 0, 0], \"levels\": 1}]")
                                           << "bad.omablend: object 1's modifier 1 has no valid levels.";
        QTest::newRow("not a list") << "cube" << QByteArray("{\"type\": \"mirror\"}") << "bad.omablend: object 1 has no valid modifiers.";
        QByteArray many = "[";
        for (int i = 0; i <= maxModifiers; ++i)
            many += QByteArray(i ? "," : "") + "{\"type\": \"mirror\", \"axes\": [true, false, false]}";
        QTest::newRow("too many") << "cube" << many + "]" << "bad.omablend: object 1 has more than 16 modifiers.";
        QTest::newRow("on a light") << "sun" << QByteArray("[]")
                                    << "bad.omablend: object 1 is a light or a camera, which can't have modifiers.";
        QTest::newRow("on a camera") << "camera" << QByteArray("[{\"type\": \"mirror\", \"axes\": [true, false, false]}]")
                                     << "bad.omablend: object 1 is a light or a camera, which can't have modifiers.";
    }

    void badModifiersAreRefused() {
        QFETCH(QString, kind);
        QFETCH(QByteArray, modifiers);
        QFETCH(QString, message);
        QTemporaryDir dir;
        const QString path = dir.filePath("bad.omablend");
        const QByteArray scene = "{\"format\": \"omablend\", \"version\": 2, \"objects\": [{\"name\": \"Thing\", \"kind\": \"" + kind.toUtf8()
            + "\", \"position\": [0, 0, 0], \"rotation\": [0, 0, 0], \"scale\": [1, 1, 1], \"color\": \"#ffffff\", \"modifiers\": "
            + modifiers + "}]}";
        QVERIFY(write(path, scene));
        Backend backend;
        const int kept = backend.add("cube");
        QVERIFY(!backend.open(path));
        QCOMPARE(backend.error(), message);
        QCOMPARE(backend.count(), 1);
        QCOMPARE(backend.objects()[0].id, kept);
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
