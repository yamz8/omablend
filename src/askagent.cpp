#include "askagent.h"

#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QStringList>

#include "backend.h"
#include "curve.h"

namespace {
// Enough to name; past that the agent asks `omablend session` itself.
constexpr int maxNamed = 12;
} // namespace

QString agentPrompt(const Backend &backend, const QString &request) {
    const QVector<SceneObject> &objects = backend.storedObjects();
    QStringList selected;
    for (int row = 0; row < objects.size(); ++row)
        if (backend.isSelected(objects[row].id))
            selected << QString("%1 \"%2\"").arg(row).arg(objects[row].name) + (objects[row].id == backend.selectedId() && backend.selectedCount() > 1 ? " (active)" : "");
    QString about = "I have nothing selected.";
    if (!selected.isEmpty()) {
        const int more = int(selected.size()) - maxNamed;
        about = "I have selected: " + selected.mid(0, maxNamed).join(", ") + (more > 0 ? QString(" and %1 more").arg(more) : QString()) + '.';
    }
    if (const Curve *curve = backend.editCurve()) {
        about += QString(" I am editing the points of its curve, %1 of %2 selected.")
                     .arg(backend.curve().value("chosen").toInt())
                     .arg(curve->points.size());
    } else if (backend.sculpting()) {
        about += " I am sculpting it with brushes.";
    } else if (backend.editing()) {
        const ElementSelection &elements = backend.elements();
        about += QString(" I am editing its mesh, with %1 vertices, %2 edges and %3 faces selected.")
                     .arg(elements.vertices.size())
                     .arg(elements.edges.size())
                     .arg(elements.faces.size());
    }
    // As one shell word, so the commands can be run as they stand.
    const QString path = "'" + QString(backend.filePath()).replace("'", "'\\''") + "'";
    return request
        + QString("\n\nThis is about the 3D scene %1, which I have open in Omablend. %2\n\n"
                  "Read `omablend skill` first: it says how to work on a scene. `omablend session %1` says what I have selected "
                  "and am looking at now. Change the scene with `omablend edit %1`: the change appears in my window at once, as "
                  "one step I can undo. Don't write the file yourself.")
              .arg(path, about);
}

bool startAgent(const Backend &backend, const QString &request) {
    const QString launcher = QStandardPaths::findExecutable("omarchy-agent-prompt");
    return !launcher.isEmpty()
        && QProcess::startDetached(launcher, {agentPrompt(backend, request)}, QFileInfo(backend.filePath()).absolutePath());
}
