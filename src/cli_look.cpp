#include "agentcommands.h"

#include <QCommandLineParser>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <cmath>
#include <cstdio>

#include "backend.h"
#include "livesession.h"
#include "look.h"
#include "offscreenrender.h"

// `omablend look`: the scene from several sides on one sheet, for an agent
// to see what it built. The views are worked out in look.cpp, drawn one
// after another in one offscreen window through LookScene.qml, and laid out
// with their grids, labels and captions by composeLookSheet(). The scene is
// opened into a Backend of its own and never saved, so the file, its
// active camera and its render settings stay as they were.

namespace {
void print(FILE *stream, const QString &text) { fprintf(stream, "%s\n", qPrintable(text)); }

// A tile is this size by default, its caption strip included: five tiles
// on three columns and two rows make a sheet of 1152 by 768.
constexpr int defaultTile = 384;
constexpr int captionHeight = 24;
constexpr int minTile = 160;
constexpr int maxTile = 2048;

// Numbers as short as they are exact: 0.1, not 0.10000000000000001.
double tidy(double value, int decimals) { return QString::number(value, 'f', decimals).toDouble(); }
QJsonArray toJson(const QVector3D &v) { return {tidy(v.x(), 5), tidy(v.y(), 5), tidy(v.z(), 5)}; }
QJsonArray toJson(const QRect &r) { return {r.x(), r.y(), r.width(), r.height()}; }
double rounded(double value) { return tidy(value, 1); }
} // namespace

int lookCommand(const QStringList &arguments) {
    QCommandLineParser parser;
    parser.setApplicationDescription(
        "Draw the scene from several sides on one PNG sheet, for an agent to see what it built: by default front, "
        "right and top (orthographic, all at one scale, framed on the objects), a three-quarter view from above, "
        "and the scene's camera as render draws it when it has one. The side views and the three-quarter view are "
        "lit as the viewport's solid view, whatever lights the scene has; each has a grid on its own plane (the "
        "ground, seen from the side, is the coloured line), with the spacing in its caption. Every visible object "
        "is labelled with its index and name at its middle; lights and cameras get a marker. Where that would "
        "cover the picture, what shows the most is labelled, parts that belong together as one (9-14 Chair), "
        "then by index alone, and the legend lists every index; --object looks closer. --json says where each "
        "tile is in the image, the scene units a pixel spans in it, where each label is, and which objects each "
        "tile labelled or left out. Never writes the scene. Needs a GPU, as render does.");
    parser.addHelpOption();
    parser.addPositionalArgument("look", "Draw the scene from several sides", "look");
    parser.addPositionalArgument("scene", "An .omablend scene", "<scene>");
    parser.addPositionalArgument("output", "The sheet to write, ending in .png", "<out.png>");
    parser.addOption({"json", "Print the result as JSON"});
    parser.addOption({"frame", "Show this frame of the animation (the one it opens on by default)", "N"});
    parser.addOption({"views", "Which views, in order: front, back, right, left, top, bottom, persp, camera", "list"});
    parser.addOption({"object", "Frame the views on this object (index or name), others still drawn; repeatable", "ref"});
    parser.addOption({"collection", "Frame the views on what is in this collection, by name; repeatable", "name"});
    parser.addOption({"size", QString("Each tile's size, caption included, like 512x512 (default %1x%1)").arg(defaultTile),
                      "WxH"});
    parser.addOption({"no-labels", "Leave out the objects' labels"});
    parser.process(arguments);

    const bool json = parser.isSet("json");
    const QString scenePath = parser.positionalArguments().value(1);
    const QString output = parser.positionalArguments().value(2);
    QString file = scenePath.isEmpty() ? QString() : QFileInfo(scenePath).absoluteFilePath();
    const auto fail = [&](const QString &message) {
        if (json)
            fprintf(stdout, "%s",
                    QJsonDocument(QJsonObject{{"ok", false}, {"file", file}, {"error", message}}).toJson().constData());
        print(stderr, message);
        return 1;
    };
    if (scenePath.isEmpty())
        return fail("Name an .omablend scene and the .png to draw it to.");
    if (QFileInfo(output).suffix().toLower() != "png")
        return fail("Name an output image ending in .png.");
    if (QFileInfo(output).absoluteFilePath() == file
        || (QFileInfo::exists(output) && QFileInfo(output).canonicalFilePath() == QFileInfo(scenePath).canonicalFilePath()))
        return fail("The output would be written over the scene: name another .png.");

    QSize tile(defaultTile, defaultTile);
    if (parser.isSet("size")) {
        const QStringList parts = parser.value("size").split('x');
        bool w = false, h = false;
        const int width = parts.value(0).toInt(&w), height = parts.value(1).toInt(&h);
        if (parts.size() != 2 || !w || !h || width < minTile || height < minTile + captionHeight || width > maxTile
            || height > maxTile)
            return fail(QString("--size takes each tile's width and height, %1 to %2 (the height at least %3, for the "
                                "caption), like 512x512.")
                            .arg(minTile)
                            .arg(maxTile)
                            .arg(minTile + captionHeight));
        tile = QSize(width, height);
    }
    int frame = 0;
    if (parser.isSet("frame")) {
        bool number = false;
        frame = parser.value("frame").toInt(&number);
        if (!number || frame < Timing::minFrame || frame > Timing::maxFrame)
            return fail(QString("--frame takes a frame from %1 to %2.").arg(Timing::minFrame).arg(Timing::maxFrame));
    }

    Backend backend;
    if (!openAsShown(&backend, scenePath))
        return fail(backend.error());
    file = backend.filePath();
    if (parser.isSet("frame"))
        backend.setCurrentFrame(frame);
    frame = backend.currentFrame();
    const QVector<SceneObject> objects = backend.objects();

    QVector<int> focus;
    for (const QString &reference : parser.values("object")) {
        QString error;
        const int row = resolveObject(objects, reference, &error);
        if (row < 0)
            return fail("--object " + reference + ": " + error);
        if (!focus.contains(row))
            focus << row;
    }
    for (const QString &reference : parser.values("collection")) {
        QString error;
        const QString key = resolveCollection(backend.collections(), reference, &error);
        if (key.isEmpty())
            return fail("--collection: " + error + ".");
        const QList<int> inside = backend.collectionObjects(key);
        if (inside.isEmpty())
            return fail(QString("The collection \"%1\" is empty.").arg(reference));
        for (int id : inside)
            if (const int row = backend.rowOf(id); !focus.contains(row))
                focus << row;
    }
    int cameraRow = -1;
    for (int row = 0; row < objects.size(); ++row)
        if (objects[row].id == backend.activeCameraId())
            cameraRow = row;
    QStringList names = defaultLookViews(cameraRow >= 0);
    if (parser.isSet("views")) {
        QString error;
        if (!parseLookViews(parser.value("views"), cameraRow >= 0, &names, &error))
            return fail(error);
    }
    const QString folder = QFileInfo(output).absolutePath();
    if (!QDir().mkpath(folder) || !QFileInfo(folder).isWritable())
        return fail("Can't write to " + folder + ".");

    // The views, the side views at one scale.
    // One slot more than the views, for the legend.
    const SheetLayout layout = sheetLayout(int(names.size()) + 1, tile, captionHeight);
    const QSize picture = layout.pictures.first().size();
    const LookBox box = lookBounds(objects, focus), scene = lookBounds(objects);
    LookBox all = scene;
    all.add(box);
    const double pixelsPerUnit = commonPixelsPerUnit(box, names, picture);
    QVector<LookView> views;
    for (const QString &name : std::as_const(names)) {
        if (name == "persp") {
            views << perspectiveView(box, all, picture);
        } else if (name == "camera") {
            const SceneObject &camera = objects[cameraRow];
            LookView view = cameraView(camera.position, camera.rotation, camera.fieldOfView,
                                       double(backend.renderWidth()) / backend.renderHeight(), picture, all);
            view.cameraName = camera.name;
            views << view;
        } else {
            views << orthographicView(name, box, all, pixelsPerUnit, picture);
        }
    }
    const double gridSpacing = gridSpacingFor(pixelsPerUnit);

    // Drawn one after another in the one window.
    OffscreenRenderer renderer(&backend, QUrl("qrc:/LookScene.qml"));
    QVariantList colors;
    for (int row = 0; row < objects.size(); ++row)
        colors << lookShade(objects[row].color, row);
    QVector<QImage> pictures;
    for (const LookView &view : std::as_const(views)) {
        const QVariantMap properties{
            {"view", view.name == "camera" ? "camera" : view.orthographic ? "orthographic" : "perspective"},
            {"eyePosition", view.position},
            {"eyeRotation", view.rotation},
            {"fieldOfView", view.fieldOfView},
            {"pixelsPerUnit", view.pixelsPerUnit},
            {"clipFar", view.clipFar},
            {"withCamera", names.contains("camera")},
            {"colors", colors}};
        SceneError::Kind problem = SceneError::None;
        QString detail;
        const QImage image = renderer.render(view.area.size(), properties, &problem, &detail);
        if (problem == SceneError::RenderNeedsGpu)
            return fail("Looking needs a GPU, and Qt found no GPU renderer here"
                        + (detail.isEmpty() ? QString(".")
                                            : " (" + detail.trimmed().chopped(detail.trimmed().endsWith('.') ? 1 : 0) + ").")
                        + " Offscreen, Qt reaches the GPU through an X display (XWayland on a Wayland desktop), so "
                          "DISPLAY must be set, and QT_QUICK_BACKEND must not be software.");
        if (image.isNull()) {
            backend.setRenderError(SceneError::RenderFailed);
            return fail(detail.isEmpty() ? backend.error() : backend.error() + " " + detail.trimmed());
        }
        pictures << image;
    }

    LookSheet contents;
    contents.layout = layout;
    contents.views = views;
    contents.marks = lookMarks(objects);
    contents.gridSpacing = gridSpacing;
    contents.labels = !parser.isSet("no-labels");
    contents.frame = frame;
    contents.focus = focus;
    if (contents.labels) {
        const QVector<LookSolid> solids = lookSolids(objects);
        for (int i = 0; i < views.size(); ++i) {
            contents.behind << behindOthers(solids, contents.marks, views[i]);
            contents.seen << (crowdedTile(contents, i) ? rowsSeen(solids, views[i]) : QVector<int>());
        }
    }
    QVector<LookLabel> labels;
    QVector<LookMarking> markings;
    const QImage sheet = composeLookSheet(contents, pictures, &labels, &markings);
    if (!backend.saveRender(sheet, output))
        return fail(backend.error());

    const QString image = QFileInfo(output).absoluteFilePath();
    if (!json) {
        print(stdout, QString("Drew %1 (%2x%3): %4, grid %5")
                          .arg(output)
                          .arg(sheet.width())
                          .arg(sheet.height())
                          .arg(names.join(", "), shortNumber(gridSpacing)));
        // Where labels were dropped, and how to see what they would say.
        QStringList dropped;
        for (const LookMarking &marking : std::as_const(markings))
            if (!marking.leftOut.isEmpty())
                dropped << QString("%1 (%2)").arg(marking.tile).arg(marking.leftOut.size());
        if (!dropped.isEmpty())
            print(stdout, QString("Objects that show but had no room for a label: %1. Look closer at some with --object "
                                  "<index or name>, repeatable; --json lists them per tile.")
                              .arg(dropped.join(", ")));
        return 0;
    }
    QJsonArray tiles;
    for (int i = 0; i < views.size(); ++i) {
        const LookView &view = views[i];
        const QRect area = view.area.translated(layout.pictures[i].topLeft());
        QJsonObject entry{{"view", view.name},
                          {"rect", toJson(layout.tiles[i])},
                          {"picture", toJson(area)},
                          // An axis only where one runs straight across or up.
                          {"right", view.orthographic ? QJsonValue(axisName(view.right())) : QJsonValue()},
                          {"up", view.orthographic ? QJsonValue(axisName(view.up())) : QJsonValue()},
                          {"rightVector", toJson(view.right())},
                          {"upVector", toJson(view.up())},
                          {"projection", view.orthographic ? "orthographic" : "perspective"}};
        if (view.orthographic) {
            entry.insert("unitsPerPixel", QString::number(1 / view.pixelsPerUnit, 'g', 6).toDouble());
            entry.insert("center", toJson(view.target));
        } else {
            entry.insert("unitsPerPixel", QJsonValue::Null);
            entry.insert("eye", toJson(view.position));
            entry.insert("fieldOfView", view.fieldOfView);
        }
        if (view.name == "camera")
            entry.insert("camera", QJsonObject{{"index", cameraRow}, {"name", view.cameraName}});
        // Every object is in one of these lists, written "0-3, 9", as a
        // list of a thousand numbers per tile would be.
        if (i < markings.size()) {
            const LookMarking &marking = markings[i];
            entry.insert("marking", QJsonObject{{"crowded", marking.crowded},
                                                {"labelled", rowRanges(marking.labelled)},
                                                {"tagged", rowRanges(marking.tagged)},
                                                {"grouped", rowRanges(marking.grouped)},
                                                {"leftOut", rowRanges(marking.leftOut)},
                                                {"hidden", rowRanges(marking.hidden)},
                                                {"outOfView", rowRanges(marking.outOfView)}});
        }
        tiles << entry;
    }
    QJsonArray labelList;
    for (const LookLabel &label : std::as_const(labels))
        labelList << QJsonObject{{"index", label.index},
                                 {"name", label.name},
                                 {"tile", label.tile},
                                 {"at", QJsonArray{rounded(label.at.x()), rounded(label.at.y())}},
                                 {"box", QJsonArray{rounded(label.box.x()), rounded(label.box.y()),
                                                    rounded(label.box.width()), rounded(label.box.height())}},
                                 {"behind", label.behind},
                                 {"style", label.tag ? "tag" : "label"},
                                 {"objects", rowRanges(label.rows)},
                                 {"point", QJsonArray{rounded(label.point.x()), rounded(label.point.y())}}};
    QJsonArray focusList;
    for (int row : std::as_const(focus))
        focusList << QJsonObject{{"index", row}, {"name", objects[row].name}};
    const QJsonObject result{{"ok", true},
                             {"file", file},
                             {"image", image},
                             {"width", sheet.width()},
                             {"height", sheet.height()},
                             {"frame", frame},
                             {"columns", layout.columns},
                             {"rows", layout.rows},
                             {"tile", QJsonArray{tile.width(), tile.height()}},
                             {"legend", toJson(QRect(QPoint(int(views.size()) % layout.columns * tile.width(),
                                                            int(views.size()) / layout.columns * tile.height()),
                                                     tile))},
                             {"gridSpacing", gridSpacing},
                             {"framedOn", focusList},
                             {"bounds", QJsonObject{{"min", toJson(box.min)}, {"max", toJson(box.max)}}},
                             {"tiles", tiles},
                             {"labels", labelList}};
    fprintf(stdout, "%s", QJsonDocument(result).toJson().constData());
    return 0;
}
