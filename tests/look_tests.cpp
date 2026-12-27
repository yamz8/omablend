// omablend look: the views' placement, the scale the side views share,
// where a scene point lands in a tile and whether its caption tells the
// truth about it, the sheet's layout, the labels kept apart, the sheet
// composed from fake pictures, a crowded sheet's groups, labels and legend,
// and the command through the built binary:
// its refusals, and one sheet drawn on the GPU, which skips where Qt has no
// GPU renderer, as cli_tests' render test does.

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <QElapsedTimer>
#include <QRegularExpression>
#include <algorithm>
#include <numeric>

#include "agentcommands.h"
#include "backend.h"
#include "changepicture.h"
#include "gpu.h"
#include "scenediff.h"
#include "look.h"
#include "meshes.h"
#include "orbitcamera.h"
#include "picking.h"
#include "slower.h"

namespace {
SceneObject object(const QString &name, const QString &kind, const QVector3D &position,
                   const QVector3D &scale = {1, 1, 1}) {
    SceneObject o;
    o.name = name;
    o.kind = kind;
    o.position = position;
    o.scale = scale;
    o.mesh = makePrimitive(kind);
    return o;
}

const QStringList sides{"front", "back", "right", "left", "top", "bottom"};
const QSize picture(384, 360);

// The axis a caption says runs right ("right") or up ("up"), as a unit
// direction: "front · +X → · +Y ↑ · grid 0.5".
QVector3D captionAxis(const QString &caption, bool right) {
    const QStringList parts = caption.split(" · ");
    const QString token = parts.value(right ? 1 : 2).section(' ', 0, 0);
    QVector3D direction;
    direction[int(QString("XYZ").indexOf(token.back()))] = token.startsWith('-') ? -1 : 1;
    return direction;
}

bool write(const QString &path, const QByteArray &data) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

QByteArray read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// Rows of chairs, each a seat, four legs and a back, on a floor: far more
// objects than a tile has room to label.
QVector<SceneObject> chairs(int count) {
    QVector<SceneObject> objects{object("Floor", "plane", {8, 0, 8}, {20, 1, 20})};
    for (int i = 0; i < count; ++i) {
        const float x = (i % 6) * 3, z = (i / 6) * 3;
        objects << object("Chair seat", "cube", {x, 0.5f, z}, {1, 0.1f, 1});
        for (int leg = 0; leg < 4; ++leg)
            objects << object("Chair leg", "cube", {x + (leg % 2 ? 0.45f : -0.45f), 0.225f, z + (leg / 2 ? 0.45f : -0.45f)},
                              {0.1f, 0.45f, 0.1f});
        objects << object("Chair back", "cube", {x, 1, z - 0.45f}, {1, 0.9f, 0.1f});
    }
    return objects;
}

// A sheet of these views, its pictures plain, with what is seen in each
// crowded one, as the command makes it.
LookSheet sheetOf(const QVector<SceneObject> &objects, const QStringList &names, const QVector<int> &focus = {}) {
    LookSheet sheet;
    sheet.layout = sheetLayout(int(names.size()) + 1, QSize(384, 384), 24);
    const QSize area = sheet.layout.pictures.first().size();
    const LookBox box = lookBounds(objects, focus), all = lookBounds(objects);
    const double scale = commonPixelsPerUnit(box, names, area);
    for (const QString &name : names)
        sheet.views << (name == "persp" ? perspectiveView(box, all, area) : orthographicView(name, box, all, scale, area));
    sheet.marks = lookMarks(objects);
    sheet.focus = focus;
    const QVector<LookSolid> solids = lookSolids(objects);
    for (int i = 0; i < names.size(); ++i) {
        sheet.behind << behindOthers(solids, sheet.marks, sheet.views[i]);
        sheet.seen << (crowdedTile(sheet, i) ? rowsSeen(solids, sheet.views[i]) : QVector<int>());
    }
    return sheet;
}

QVector<QImage> plainPictures(const LookSheet &sheet) {
    QImage image(sheet.layout.pictures.first().size(), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::darkGray);
    return QVector<QImage>(sheet.views.size(), image);
}

// Every row a marking has, in order: each object's once when it is whole.
QVector<int> allRows(const LookMarking &marking) {
    QVector<int> rows = marking.labelled + marking.tagged + marking.grouped + marking.leftOut + marking.hidden
                        + marking.outOfView;
    std::sort(rows.begin(), rows.end());
    return rows;
}

QVector<int> upTo(int count) {
    QVector<int> rows(count);
    std::iota(rows.begin(), rows.end(), 0);
    return rows;
}

struct Result {
    int code = -1;
    QByteArray out, err;
    QJsonObject json() const { return QJsonDocument::fromJson(out).object(); }
};
} // namespace

class LookTests : public QObject {
    Q_OBJECT

    QTemporaryDir m_dir;
    QString path(const QString &name) const { return m_dir.filePath(name); }

    // The built binary with no display, as cli_tests runs it.
    Result run(const QStringList &arguments, const QHash<QString, QString> &extra = {}) {
        QProcess process;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.remove("DISPLAY");
        environment.remove("WAYLAND_DISPLAY");
        environment.insert("QT_QPA_PLATFORM", "wayland");
        environment.insert("HOME", path("home"));
        environment.insert("XDG_CONFIG_HOME", path("home/.config"));
        for (auto it = extra.cbegin(); it != extra.cend(); ++it)
            environment.insert(it.key(), it.value());
        process.setProcessEnvironment(environment);
        process.setWorkingDirectory(m_dir.path());
        process.start(qEnvironmentVariable("OMABLEND"), arguments);
        Result result;
        if (!process.waitForFinished(30000)) {
            process.kill();
            process.waitForFinished();
            return result;
        }
        result.code = process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1;
        result.out = process.readAllStandardOutput();
        result.err = process.readAllStandardError();
        return result;
    }

    static QByteArray scene(bool withCamera) {
        auto entry = [](const QString &name, const QString &kind, QJsonArray position) {
            return QJsonObject{{"name", name},        {"kind", kind},
                               {"position", position}, {"rotation", QJsonArray{0, 0, 0}},
                               {"scale", QJsonArray{1, 1, 1}}, {"color", "#b8bcc4"}};
        };
        QJsonArray objects{entry("Cube", "cube", {0, 0.5, 0}), entry("Leg", "cube", {2, 0.5, 0})};
        if (withCamera)
            objects << entry("Eye", "camera", {0, 1, 5});
        return QJsonDocument(QJsonObject{{"format", "omablend"}, {"version", 1}, {"objects", objects}}).toJson();
    }

private slots:
    // Glass is drawn see-through, so it hides nothing, and still shows in
    // part of its own pixels.
    void glassHidesNothingBehindIt() {
        QVector<SceneObject> objects{object("Hand", "cube", {0, 0, 0}, {0.5f, 0.5f, 0.5f}), object("Crystal", "cube", {0, 0, 1}, {2, 2, 0.1f})};
        const LookBox box = lookBounds(objects);
        const LookView view = orthographicView("front", box, box, 50, picture);
        QVERIFY(behindOthers(lookSolids(objects), lookMarks(objects), view)[0]);
        QVERIFY(!rowsSeen(lookSolids(objects), view).contains(0));
        objects[1].material.transmission = 0.9f;
        QVERIFY(!behindOthers(lookSolids(objects), lookMarks(objects), view)[0]);
        const QVector<int> seen = rowsSeen(lookSolids(objects), view);
        QVERIFY(seen.contains(0) && seen.contains(1));
    }

    // Recolouring marks a thing as changed in its looks alone; those moved in
    // one piece get one box between them.
    void whatMovedTogetherIsOneMark() {
        QVector<SceneObject> old{object("Table", "cube", {0, 0, 0}), object("Leg", "cube", {0, -1, 0}), object("Ball", "sphere", {5, 0, 0})};
        Backend before, after;
        for (int i = 0; i < 3; ++i) {
            for (Backend *backend : {&before, &after}) {
                const int id = backend->add(old[i].kind);
                backend->rename(id, old[i].name);
                backend->setTransform(id, old[i].position, {}, {1, 1, 1});
            }
        }
        QVERIFY(before.saveAs(m_dir.filePath("together.omablend")) && after.open(m_dir.filePath("together.omablend")));
        before.open(m_dir.filePath("together.omablend"));
        const auto idOf = [](const Backend &backend, const QString &name) {
            for (const SceneObject &one : backend.storedObjects())
                if (one.name == name)
                    return one.id;
            return -1;
        };
        for (Backend *backend : {&before, &after})
            backend->setParent({idOf(*backend, "Leg")}, idOf(*backend, "Table"));
        after.setTransform(idOf(after, "Table"), {0, 3, 0}, {}, {1, 1, 1});
        after.setColor(idOf(after, "Ball"), QColor("#ff0000"));
        const QJsonObject diff = diffScenes(SceneState::of(before), SceneState::of(after));
        const QVector<ChangeMark> marks = changeMarks(diff, before.storedObjects(), after.storedObjects());
        QCOMPARE(marks.size(), qsizetype(3));
        for (const ChangeMark &mark : marks)
            QCOMPARE(mark.looksOnly, mark.name == "Ball");
        const QVector<ChangeMark> together = marksTogether(diff, marks, before, after);
        QCOMPARE(together.size(), qsizetype(2));
    }

    void initTestCase() { QVERIFY(m_dir.isValid()); }

    // A unit cube at the origin, framed on itself, is in the middle of every
    // side view; a cube at +X is right of the middle from the front and from
    // above, left of it from the back.
    void theOriginIsInTheMiddleOfEverySideView() {
        const QVector<SceneObject> objects{object("Cube", "cube", {0, 0, 0}), object("Right", "cube", {3, 0, 0})};
        const LookBox box = lookBounds(objects, {0});
        QCOMPARE(box.center(), QVector3D(0, 0, 0));
        QCOMPARE(box.size(), QVector3D(1, 1, 1));
        const LookBox scene = lookBounds(objects);
        const double scale = commonPixelsPerUnit(box, sides, picture);
        for (const QString &name : sides) {
            const LookView view = orthographicView(name, box, scene, scale, picture);
            const QPointF middle = projectToTile(view, {0, 0, 0});
            QVERIFY2(std::abs(middle.x() - 192) < 1e-3 && std::abs(middle.y() - 180) < 1e-3, qPrintable(name));
            // The eye is outside the whole scene, looking at it.
            QVERIFY(QVector3D::dotProduct(QVector3D(3, 0, 0) - view.position, view.forward()) > 0.5);
        }
        const auto x = [&](const QString &name) {
            return projectToTile(orthographicView(name, box, scene, scale, picture), objects[1].position).x();
        };
        QVERIFY(x("front") > 192 + 100);
        QVERIFY(x("top") > 192 + 100);
        QVERIFY(x("bottom") > 192 + 100);
        QVERIFY(x("back") < 192 - 100);
        // From the right +X is toward the eye: in the middle across.
        QVERIFY(std::abs(x("right") - 192) < 1e-3);
    }

    // What each caption says runs right and up is where a point that way
    // lands, in every view, the right view's Z included.
    void captionsTellTheTruth() {
        const QVector<SceneObject> objects{object("Cube", "cube", {0, 0, 0})};
        const LookBox box = lookBounds(objects);
        const double scale = commonPixelsPerUnit(box, sides, picture);
        for (const QString &name : sides) {
            const LookView view = orthographicView(name, box, box, scale, picture);
            const QString caption = lookCaption(view, 0.5);
            QVERIFY2(caption.startsWith(name + " · "), qPrintable(caption));
            QVERIFY2(caption.endsWith(" · grid 0.5"), qPrintable(caption));
            const QPointF middle = projectToTile(view, box.center());
            const QPointF right = projectToTile(view, box.center() + captionAxis(caption, true));
            const QPointF up = projectToTile(view, box.center() + captionAxis(caption, false));
            QVERIFY2(right.x() > middle.x() + 10 && std::abs(right.y() - middle.y()) < 1e-3, qPrintable(caption));
            QVERIFY2(up.y() < middle.y() - 10 && std::abs(up.x() - middle.x()) < 1e-3, qPrintable(caption));
        }
        const auto caption = [&](const QString &name) {
            return lookCaption(orthographicView(name, box, box, scale, picture), 1);
        };
        QCOMPARE(caption("front"), QString("front · +X → · +Y ↑ · grid 1"));
        QCOMPARE(caption("right"), QString("right · -Z → · +Y ↑ · grid 1"));
        QCOMPARE(caption("top"), QString("top · +X → · -Z ↑ · grid 1"));
        QCOMPARE(caption("back"), QString("back · -X → · +Y ↑ · grid 1"));
        QCOMPARE(caption("left"), QString("left · +Z → · +Y ↑ · grid 1"));
        QCOMPARE(caption("bottom"), QString("bottom · +X → · +Z ↑ · grid 1"));
        LookView camera = cameraView({0, 1, 5}, {0, 0, 0}, 40, 16.0 / 9, picture, box);
        camera.cameraName = "Eye";
        QCOMPARE(lookCaption(camera, 1), QString("camera \"Eye\" · 40° · as rendered"));
        QCOMPARE(lookCaption(perspectiveView(box, box, picture), 0.2), QString("persp · from +X +Y +Z · grid 0.2"));
    }

    // The side views turn as the viewport's front, right and top views do.
    void sideViewsTurnAsTheViewportsDo() {
        OrbitCamera orbit;
        for (const QString name : {"front", "right", "top"}) {
            orbit.view(name);
            const QQuaternion ours = lookRotation(name), theirs = orbit.rotation();
            QVERIFY2((ours.rotatedVector({0, 0, -1}) - theirs.rotatedVector({0, 0, -1})).length() < 1e-5, qPrintable(name));
            QVERIFY2((ours.rotatedVector({1, 0, 0}) - theirs.rotatedVector({1, 0, 0})).length() < 1e-5, qPrintable(name));
        }
    }

    // A perspective view lands a point where OrbitCamera would, for the
    // same eye: the projection Qt Quick 3D draws with.
    void perspectiveAgreesWithTheOrbitCamera() {
        OrbitCamera orbit;
        orbit.setViewWidth(picture.width());
        orbit.setViewHeight(picture.height());
        orbit.setTarget({0.5f, 0.2f, -0.3f});
        orbit.setYaw(35);
        orbit.setPitch(-30);
        orbit.setDistance(6);
        LookView view;
        view.orthographic = false;
        view.rotation = lookRotation("persp");
        view.position = orbit.position();
        view.fieldOfView = orbit.fieldOfView();
        view.area = QRect(QPoint(0, 0), picture);
        QVERIFY((view.rotation.rotatedVector({0, 0, -1}) - orbit.forward()).length() < 1e-5);
        for (const QVector3D &point : {QVector3D(0, 0, 0), QVector3D(1, 2, -1), QVector3D(-2, 0.5f, 1)}) {
            bool front = false;
            const QPointF ours = projectToTile(view, point, &front), theirs = orbit.project(point);
            QVERIFY(front);
            QVERIFY2(QLineF(ours, theirs).length() < 1e-3, qPrintable(QString("%1 %2").arg(ours.x()).arg(theirs.x())));
        }
        bool front = true;
        projectToTile(view, view.position - view.forward(), &front);
        QVERIFY(!front);
    }

    // The three-quarter view fits every corner of what it frames, with room.
    void theThreeQuarterViewFits() {
        const QVector<SceneObject> objects{object("Long", "cube", {0, 0, 0}, {6, 0.5f, 1}),
                                           object("Tall", "cube", {2, 1, 0}, {0.2f, 3, 0.2f})};
        const LookBox box = lookBounds(objects);
        const LookView view = perspectiveView(box, box, picture);
        const QRectF inside(QPointF(0, 0), picture);
        double widest = 0, tallest = 0;
        for (int i = 0; i < 8; ++i) {
            bool front = false;
            const QPointF at = projectToTile(view,
                                             QVector3D(i & 1 ? box.max.x() : box.min.x(), i & 2 ? box.max.y() : box.min.y(),
                                                       i & 4 ? box.max.z() : box.min.z()),
                                             &front);
            QVERIFY(front);
            QVERIFY(inside.contains(at));
            widest = qMax(widest, std::abs(at.x() - 192));
            tallest = qMax(tallest, std::abs(at.y() - 180));
        }
        // Framed close: one side comes near its margin.
        QVERIFY(widest > 192 * 0.8 || tallest > 180 * 0.8);
    }

    // Every side view has one scale, the largest the box fits all of them
    // at, so sizes compare from tile to tile.
    void sideViewsShareOneScale() {
        const QVector<SceneObject> objects{object("Plank", "cube", {0, 0, 0}, {4, 0.2f, 1})};
        const LookBox box = lookBounds(objects);
        const QStringList views{"front", "right", "top", "persp"};
        const double scale = commonPixelsPerUnit(box, views, picture, 0.1);
        // Four units across in 384 less the margins sets it.
        QVERIFY(std::abs(scale - 384 * 0.8 / 4) < 1e-6);
        for (const QString name : {"front", "right", "top"}) {
            const LookView view = orthographicView(name, box, box, scale, picture);
            QCOMPARE(view.pixelsPerUnit, scale);
            QCOMPARE(unitsPerPixel(view), 1 / scale);
            // Every corner inside the picture.
            for (int i = 0; i < 8; ++i) {
                const QPointF at = projectToTile(view, QVector3D(i & 1 ? box.max.x() : box.min.x(),
                                                                 i & 2 ? box.max.y() : box.min.y(),
                                                                 i & 4 ? box.max.z() : box.min.z()));
                QVERIFY(QRectF(QPointF(0, 0), picture).adjusted(-1e-3, -1e-3, 1e-3, 1e-3).contains(at));
            }
        }
        // A pixel is that many units at any distance from the middle.
        const LookView front = orthographicView("front", box, box, scale, picture);
        QVERIFY(std::abs(projectToTile(front, {1, 0, 0}).x() - projectToTile(front, {0, 0, 0}).x() - scale) < 1e-3);
        // A flat object still gets a scale; nothing at all, a unit's.
        QVERIFY(commonPixelsPerUnit(lookBounds({object("Floor", "plane", {0, 0, 0}, {2, 1, 2})}), views, picture) > 0);
        QVERIFY(lookBounds({}).size() == QVector3D(1, 1, 1));
    }

    void framingOnObjects() {
        QVector<SceneObject> objects{object("Big", "cube", {0, 0, 0}, {10, 1, 10}), object("Small", "cube", {3, 0, 0}, {0.5f, 0.5f, 0.5f})};
        SceneObject sun = object("Sun", "sun", {0, 5, 0});
        sun.mesh = {};
        objects << sun;
        objects[0].visible = true;
        const LookBox small = lookBounds(objects, {1});
        QCOMPARE(small.center(), QVector3D(3, 0, 0));
        // A light is framed as a unit about it.
        QCOMPARE(lookBounds(objects, {2}).size(), QVector3D(1, 1, 1));
        // A hidden object isn't framed unless named.
        objects[0].visible = false;
        QCOMPARE(lookBounds(objects).center(), QVector3D(3, 0, 0));
        QCOMPARE(lookBounds(objects, {0}).size(), QVector3D(10, 1, 10));
    }

    void cameraViewIsLetterboxed() {
        const LookBox box = lookBounds({object("Cube", "cube", {0, 0, 0})});
        const LookView wide = cameraView({0, 0, 5}, {0, 0, 0}, 40, 16.0 / 9, picture, box);
        QCOMPARE(wide.area, QRect(0, 72, 384, 216));
        const LookView tall = cameraView({0, 0, 5}, {0, 0, 0}, 40, 0.5, picture, box);
        QCOMPARE(tall.area, QRect(102, 0, 180, 360));
        // Looking down -Z at the origin: in the middle of the letterbox.
        QCOMPARE(projectToTile(wide, {0, 0, 0}), QPointF(192, 180));
        // The top of a 40 degree view at 5 units is tan(20°) * 5 up.
        const QPointF top = projectToTile(wide, QVector3D(0, float(std::tan(qDegreesToRadians(20.0)) * 5), 0));
        QVERIFY(std::abs(top.y() - 72) < 1e-3);
    }

    void viewsByName() {
        QStringList views;
        QString error;
        QVERIFY(parseLookViews("front, top,persp", false, &views, &error));
        QCOMPARE(views, QStringList({"front", "top", "persp"}));
        QVERIFY(!parseLookViews("front,side", false, &views, &error));
        QVERIFY2(error.contains("\"side\"") && error.contains("bottom"), qPrintable(error));
        QVERIFY(!parseLookViews("front,front", true, &views, &error));
        QVERIFY(error.contains("twice"));
        QVERIFY(!parseLookViews("camera", false, &views, &error));
        QVERIFY(error.contains("no camera"));
        QVERIFY(!parseLookViews(" , ", true, &views, &error));
        QCOMPARE(defaultLookViews(false), QStringList({"front", "right", "top", "persp"}));
        QCOMPARE(defaultLookViews(true), QStringList({"front", "right", "top", "persp", "camera"}));
    }

    void gridSpacingIsRound() {
        QCOMPARE(gridSpacingFor(100), 0.5);
        QCOMPARE(gridSpacingFor(10), 5.0);
        QCOMPARE(gridSpacingFor(220), 0.1);
        QCOMPARE(gridSpacingFor(1000), 0.05);
        QCOMPARE(gridSpacingFor(117), 0.2);
        QCOMPARE(gridSpacingFor(22), 1.0);
        QCOMPARE(shortNumber(0.2), QString("0.2"));
        QCOMPARE(shortNumber(-1e-12), QString("0"));
        QCOMPARE(axisName({0.1f, -0.9f, 0.2f}), QString("-Y"));
    }

    void sheetLayouts() {
        const QSize tile(384, 384);
        const auto layout = [&](int count) { return sheetLayout(count, tile, 24); };
        QCOMPARE(layout(1).sheet, QSize(384, 384));
        QCOMPARE(layout(2).sheet, QSize(768, 384));
        QCOMPARE(layout(3).sheet, QSize(1152, 384));
        QCOMPARE(layout(4).sheet, QSize(768, 768));
        QCOMPARE(layout(5).sheet, QSize(1152, 768));
        QCOMPARE(layout(6).sheet, QSize(1152, 768));
        QCOMPARE(layout(9).columns, 4);
        QCOMPARE(layout(9).rows, 3);
        const SheetLayout six = layout(6);
        QCOMPARE(six.tiles[4], QRect(384, 384, 384, 384));
        QCOMPARE(six.pictures[4], QRect(384, 408, 384, 360));
        for (int i = 0; i < six.tiles.size(); ++i) {
            QVERIFY(QRect(QPoint(0, 0), six.sheet).contains(six.tiles[i]));
            for (int j = i + 1; j < six.tiles.size(); ++j)
                QVERIFY(!six.tiles[i].intersects(six.tiles[j]));
        }
    }

    // Labels crowded on one spot spread out: none covers another or a
    // marker, and all stay in their tile.
    void labelsKeepApart() {
        const QRectF bounds(0, 24, 384, 360);
        QVector<QPointF> anchors;
        QVector<QSizeF> sizes;
        for (int i = 0; i < 14; ++i) {
            anchors << QPointF(180 + (i % 3) * 4, 200 + (i % 2) * 3);
            sizes << QSizeF(60 + (i % 4) * 15, 18);
        }
        // Some at the very edges too.
        anchors << QPointF(0, 24) << QPointF(384, 384) << QPointF(-50, 500);
        sizes << QSizeF(80, 18) << QSizeF(80, 18) << QSizeF(80, 18);
        const QVector<QRectF> avoid{QRectF(150, 170, 14, 14)};
        const QVector<QRectF> boxes = placeLabels(anchors, sizes, bounds, 2, avoid);
        QCOMPARE(boxes.size(), anchors.size());
        for (int i = 0; i < boxes.size(); ++i) {
            QCOMPARE(boxes[i].size(), sizes[i]);
            QVERIFY2(bounds.contains(boxes[i]), qPrintable(QString::number(i)));
            QVERIFY(!boxes[i].intersects(avoid[0]));
            for (int j = i + 1; j < boxes.size(); ++j)
                QVERIFY2(!boxes[i].intersects(boxes[j]), qPrintable(QString("%1 %2").arg(i).arg(j)));
        }
        // One with room stays on its anchor.
        const QVector<QRectF> alone = placeLabels({QPointF(100, 100)}, {QSizeF(40, 18)}, bounds);
        QCOMPARE(alone[0].center(), QPointF(100, 100));
    }

    // Which marks something else hides, by rays through the meshes.
    void marksBehindOthers() {
        const QVector<SceneObject> objects{object("Front", "cube", {0, 0, 2}), object("Back", "cube", {0, 0, -2}),
                                           object("Aside", "cube", {3, 0, 0})};
        const QVector<LookMark> marks = lookMarks(objects);
        const LookBox box = lookBounds(objects);
        const double scale = commonPixelsPerUnit(box, sides, picture);
        const auto behind = [&](const QString &name) {
            return behindOthers(objects, marks, orthographicView(name, box, box, scale, picture));
        };
        QCOMPARE(behind("front"), QVector<bool>({false, true, false}));
        QCOMPARE(behind("back"), QVector<bool>({true, false, false}));
        QCOMPARE(behind("top"), QVector<bool>({false, false, false}));
        // A ring's empty middle is shown unless something is in front.
        SceneObject ring = object("Ring", "torus", {0, 0, 0}, {2, 2, 2});
        QCOMPARE(behindOthers({ring}, lookMarks({ring}), orthographicView("top", box, box, scale, picture)),
                 QVector<bool>({false}));
    }

    // Only what is near a ray is asked, which must not change the answer:
    // the same as asking every mesh, in views of every sort.
    void behindOthersAsksEnough() {
        QVector<SceneObject> objects;
        const QStringList kinds{"cube", "sphere", "cone", "torus", "plane"};
        for (int i = 0; i < 60; ++i) {
            SceneObject o = object(QString::number(i), kinds[i % 5],
                                   {float((i * 37) % 11) - 5, float((i * 53) % 7) - 3, float((i * 71) % 13) - 6},
                                   {0.5f + (i % 4), 0.5f + (i % 3), 1});
            o.rotation = QVector3D(i * 40, i * 25, i * 70);
            objects << o;
        }
        QVector<Mesh> meshes;
        for (const SceneObject &o : std::as_const(objects))
            meshes << triangulate(o.mesh);
        const QVector<LookMark> marks = lookMarks(objects);
        const LookBox box = lookBounds(objects);
        QVector<LookView> views{perspectiveView(box, box, picture)};
        for (const QString &name : sides)
            views << orthographicView(name, box, box, commonPixelsPerUnit(box, sides, picture), picture);
        int hidden = 0;
        for (const LookView &view : std::as_const(views)) {
            const QVector<bool> behind = behindOthers(objects, marks, view);
            for (int row = 0; row < objects.size(); ++row) {
                const QVector3D from = view.orthographic ? marks[row].at - view.forward() * float(view.clipFar) : view.position;
                const float reach = (marks[row].at - from).length();
                const Ray ray{from, (marks[row].at - from) / reach};
                const auto hit = [&](int other) {
                    return rayHitsMesh(ray, meshes[other], objectTransform(objects[other]));
                };
                const float own = hit(row), limit = own >= 0 ? own : reach;
                bool expected = false;
                for (int other = 0; other < objects.size(); ++other)
                    if (const float t = other == row ? -1 : hit(other); t >= 0 && t < limit - 1e-4f * qMax(1.0f, limit))
                        expected = true;
                QVERIFY2(behind[row] == expected, qPrintable(QString("%1 in %2").arg(row).arg(view.name)));
                hidden += expected;
            }
        }
        QVERIFY(hidden > 50);
    }

    // The picture worked out from the meshes: an object is seen where it
    // projects and not through another, and a floor the eye stands on is
    // cut behind the eye rather than lost.
    void rowsSeenInAView() {
        const QVector<SceneObject> objects{object("Front", "cube", {0, 0, 2}), object("Back", "cube", {0, 0, -2}),
                                           object("Aside", "cube", {3, 0, 0})};
        const LookBox box = lookBounds(objects);
        const QVector<LookSolid> solids = lookSolids(objects);
        const auto at = [&](const LookView &view, const QVector3D &point) {
            const QPoint pixel = projectToTile(view, point).toPoint();
            return rowsSeen(solids, view)[pixel.y() * picture.width() + pixel.x()];
        };
        const double scale = commonPixelsPerUnit(box, sides, picture);
        const LookView front = orthographicView("front", box, box, scale, picture);
        QCOMPARE(at(front, {0, 0, 0}), 0);
        QCOMPARE(at(front, {3, 0, 0}), 2);
        QCOMPARE(at(front, {1.5f, 0, 0}), -1);
        QVERIFY(!rowsSeen(solids, front).contains(1));
        QCOMPARE(at(orthographicView("back", box, box, scale, picture), {0, 0, 0}), 1);
        // As many pixels as the scale says, a row or column aside.
        const double wide = std::sqrt(double(rowsSeen(solids, front).count(0)));
        QVERIFY2(std::abs(wide - scale) < 1.5, qPrintable(QString("%1 for %2").arg(wide).arg(scale)));
        const LookView persp = perspectiveView(box, box, picture);
        for (int row = 0; row < 3; ++row)
            QCOMPARE(at(persp, objects[row].position), row);

        const QVector<SceneObject> room{object("Floor", "plane", {0, 0, 0}, {20, 1, 20})};
        const LookView standing = cameraView({0, 1.6f, 0}, {0, 0, 0}, 50, 1, picture, lookBounds(room));
        const QVector<int> seen = rowsSeen(lookSolids(room), standing);
        const int width = standing.area.width(), height = standing.area.height();
        QCOMPARE(seen[(height - 2) * width + width / 2], 0);
        QCOMPARE(seen[width / 2], -1);
    }

    // What belongs together is one group, every row in exactly one.
    void groupsWhatBelongs() {
        const auto told = [](const QVector<SceneObject> &objects, const QVector<int> &apart = {}) {
            QStringList out;
            QVector<int> rows;
            for (const LookGroup &group : lookGroups(lookMarks(objects), apart)) {
                out << rowRanges(group.rows) + ' ' + group.name;
                rows << group.rows;
            }
            std::sort(rows.begin(), rows.end());
            return rows == upTo(int(objects.size())) ? out : QStringList{"rows lost or doubled"};
        };
        // By a shared first word, each chair on its own.
        QCOMPARE(told(chairs(2)), QStringList({"0 Floor", "1-6 Chair", "7-12 Chair"}));
        // One asked for by name, or hidden, stands alone, here the seat that
        // held the rest together.
        QCOMPARE(told(chairs(1), {1}), QStringList({"0 Floor", "1 Chair seat", "2 Chair leg", "3 Chair leg",
                                                           "4 Chair leg", "5 Chair leg", "6 Chair back"}));
        // By names that follow one another again and again.
        QVector<SceneObject> pots;
        for (int i = 0; i < 3; ++i)
            pots << object("Pot", "cube", {i * 5.0f, 0.5f, 0}) << object("Plant", "sphere", {i * 5.0f, 1.4f, 0});
        QCOMPARE(told(pots), QStringList({"0-1 Pot+Plant", "2-3 Pot+Plant", "4-5 Pot+Plant"}));
        // A name nearly all the scene has, or a primitive's own, says nothing.
        QVector<SceneObject> heap;
        for (int i = 0; i < 4; ++i)
            heap << object(QString("Object %1").arg(i + 1), "cube", {i * 0.5f, 0, 0});
        QCOMPARE(told(heap).size(), 4);
        heap << object("Lid", "cube", {9, 0, 0}) << object("Box", "cube", {9, 0, 5}) << object("Pin", "cube", {9, 0, 9});
        for (int i = 0; i < 2; ++i)
            heap[i].name = "Cube";
        QCOMPARE(told(heap).size(), 6); // The two left named Object, now few.
        // A parent and what is below it, whatever the names and places.
        QVector<SceneObject> cart{object("Ground", "plane", {0, 0, 0}, {30, 1, 30}), object("Cart", "cube", {0, 1, 0}),
                                  object("Wheel", "cylinder", {5, 1, 0}), object("Hub", "sphere", {9, 1, 0})};
        for (int i = 0; i < 4; ++i)
            cart[i].id = i + 1;
        cart[2].parent = 2;
        cart[3].parent = 3;
        QCOMPARE(told(cart), QStringList({"0 Ground", "1-3 Cart"}));
        cart[2].visible = false;
        QVERIFY(!told(cart).contains("1-3 Cart"));
    }

    void rangesReadAsWritten() {
        QCOMPARE(rowRanges({}), QString());
        QCOMPARE(rowRanges({4}), QString("4"));
        QCOMPARE(rowRanges({0, 1, 2, 3, 9, 12, 13}), QString("0-3, 9, 12-13"));
        QCOMPARE(rowRanges({0, 1, 5, 8}, 2), QString("0-1, 5, …"));
        QCOMPARE(rowRanges({0, 1, 5}, 2), QString("0-1, 5"));
    }

    // However many objects, the legend has them all in the lines it has.
    void legendHasEveryIndex() {
        QVector<LegendLine> lines = legendLines(lookMarks(chairs(30)), 36);
        QCOMPARE(lines.size(), 2);
        QCOMPARE(lines[0].text(), QString("0 Floor"));
        QCOMPARE(lines[1].text(), QString("1-180 Chair ×30, 180 objects"));
        QVector<SceneObject> objects;
        for (int i = 0; i < 200; ++i)
            objects << object(QString("Object %1").arg(i + 1), i < 150 ? "cube" : "sphere", {i * 3.0f, 0, 0});
        lines = legendLines(lookMarks(objects), 36);
        QCOMPARE(lines.size(), 2);
        QCOMPARE(lines[0].text(), QString("0-149 Object 1 … Object 150 (cube), 150 objects"));
        QCOMPARE(lines[0].text(2), QString("0-149 Object 1 … Object 150"));
        // Names with nothing in common share lines as far as they must.
        for (int i = 0; i < 200; ++i)
            objects[i].name = QString(QChar('a' + i % 26)) + QChar('a' + i / 26) + "x";
        objects[7].visible = false;
        for (int room : {36, 5, 1}) {
            lines = legendLines(lookMarks(objects), room);
            QCOMPARE(lines.size(), room);
            QVector<int> rows;
            for (const LegendLine &line : std::as_const(lines)) {
                rows << line.rows;
                // Nothing that shows is called hidden.
                QCOMPARE(line.text().endsWith("(hidden)"), line.rows == QVector<int>{7});
            }
            std::sort(rows.begin(), rows.end());
            QCOMPARE(rows, upTo(200));
        }
    }

    // A crowded tile still shows its scene: labels over a small part of it,
    // none on another or on what is hidden, and every object accounted for.
    void crowdedTilesStayInSight() {
        QVector<SceneObject> objects = chairs(30);
        const QStringList names{"front", "right", "top", "persp"};
        LookSheet sheet = sheetOf(objects, names);
        QVector<LookLabel> labels;
        QVector<LookMarking> markings;
        composeLookSheet(sheet, plainPictures(sheet), &labels, &markings);
        QCOMPARE(markings.size(), names.size());
        for (int i = 0; i < names.size(); ++i) {
            const LookMarking &marking = markings[i];
            QVERIFY(marking.crowded);
            QCOMPARE(marking.tile, names[i]);
            QCOMPARE(allRows(marking), upTo(int(objects.size())));
            double covered = 0;
            int here = 0, tags = 0;
            for (const LookLabel &label : std::as_const(labels)) {
                if (label.tile != names[i])
                    continue;
                ++here;
                tags += label.tag;
                covered += label.box.width() * label.box.height();
                QVERIFY(QRectF(sheet.layout.pictures[i]).contains(label.box));
                QCOMPARE(label.index, label.rows.first());
                // It points at something of its own that shows.
                const QPointF at = label.point - sheet.layout.pictures[i].topLeft();
                QVERIFY(label.rows.contains(sheet.seen[i][int(at.y()) * picture.width() + int(at.x())]));
                for (const LookLabel &other : std::as_const(labels))
                    if (&other != &label && other.tile == label.tile)
                        QVERIFY(!label.box.intersects(other.box));
            }
            QVERIFY(here >= 5); // The right view shows five rows of chairs.
            QVERIFY2(covered < 0.21 * picture.width() * picture.height(), qPrintable(names[i]));
            if (names[i] == "top")
                QVERIFY(tags > 0 && !marking.grouped.isEmpty());
        }
        // From the front only the chairs of the first row can be seen.
        QVERIFY(!markings[0].hidden.isEmpty() || !markings[0].leftOut.isEmpty());

        // What is asked for has its own label in every tile, hidden or not.
        const int seat = 1 + 6 * 14;
        sheet = sheetOf(objects, names, {seat});
        composeLookSheet(sheet, plainPictures(sheet), &labels, &markings);
        for (const LookMarking &marking : std::as_const(markings)) {
            QVERIFY2(marking.labelled.contains(seat), qPrintable(marking.tile));
            QCOMPARE(allRows(marking), upTo(int(objects.size())));
        }

        // A small scene is drawn as it was before there were crowded ones.
        objects = chairs(1);
        sheet = sheetOf(objects, names);
        const QImage now = composeLookSheet(sheet, plainPictures(sheet), &labels, &markings);
        for (int i = 0; i < names.size(); ++i) {
            QVERIFY(sheet.seen[i].isEmpty() && !markings[i].crowded);
            QCOMPARE(markings[i].labelled, upTo(7));
        }
        sheet.seen.clear();
        QCOMPARE(now, composeLookSheet(sheet, plainPictures(sheet)));
    }

    void marksAndShades() {
        QVector<SceneObject> objects{object("Cube", "cube", {0, 1, 0}), object("Ghost", "cube", {1, 0, 0})};
        objects[1].visible = false;
        SceneObject sun = object("Sun", "sun", {0, 5, 0});
        sun.mesh = {};
        objects << sun;
        const QVector<LookMark> marks = lookMarks(objects);
        QCOMPARE(marks.size(), 3);
        QCOMPARE(marks[0].at, QVector3D(0, 1, 0));
        QVERIFY(marks[0].visible && !marks[0].marker);
        QVERIFY(!marks[1].visible);
        QVERIFY(marks[2].marker && marks[2].visible);
        QCOMPARE(marks[2].at, QVector3D(0, 5, 0));
        // Neighbours of one colour come out apart; the middle one is its own.
        const QColor grey("#808080");
        QVERIFY(lookShade(grey, 0) != lookShade(grey, 1));
        QVERIFY(lookShade(grey, 1) != lookShade(grey, 2));
        QCOMPARE(lookShade(grey, 4), grey);
        QVERIFY(lookShade(QColor("#000000"), 0) != QColor("#000000"));
        QVERIFY(lookShade(QColor("#ffffff"), 2) != QColor("#ffffff"));
    }

    // The sheet from fake pictures: its size, each picture where the layout
    // put it, and the labels in their tiles.
    void composesFromFakePictures() {
        const QVector<SceneObject> objects{object("Cube", "cube", {0, 0.5f, 0}), object("Leg", "cube", {2, 0.25f, 0}, {0.1f, 0.5f, 0.1f})};
        const QStringList names{"front", "right", "top", "persp"};
        LookSheet sheet;
        sheet.layout = sheetLayout(int(names.size()) + 1, QSize(300, 280), 24);
        const QSize area = sheet.layout.pictures.first().size();
        const LookBox box = lookBounds(objects);
        const double scale = commonPixelsPerUnit(box, names, area);
        for (const QString &name : names)
            sheet.views << (name == "persp" ? perspectiveView(box, box, area) : orthographicView(name, box, box, scale, area));
        sheet.marks = lookMarks(objects);
        sheet.gridSpacing = gridSpacingFor(scale);
        const QVector<QColor> colors{Qt::red, Qt::green, Qt::blue, Qt::yellow};
        QVector<QImage> pictures;
        for (const QColor &color : colors) {
            QImage image(area, QImage::Format_ARGB32_Premultiplied);
            image.fill(color);
            pictures << image;
        }
        sheet.labels = false;
        QVector<LookLabel> labels;
        const QImage plain = composeLookSheet(sheet, pictures, &labels);
        QCOMPARE(plain.size(), QSize(900, 560));
        QVERIFY(labels.isEmpty());
        for (int i = 0; i < names.size(); ++i) {
            const QRect at = sheet.layout.pictures[i];
            QCOMPARE(plain.pixelColor(at.center()), colors[i]);
            QCOMPARE(plain.pixelColor(at.topLeft() + QPoint(5, 5)), colors[i]);
            // The caption strip is not the picture.
            QVERIFY(plain.pixelColor(sheet.layout.tiles[i].topLeft() + QPoint(4, 12)) != colors[i]);
        }

        sheet.labels = true;
        const QImage labelled = composeLookSheet(sheet, pictures, &labels);
        QCOMPARE(labelled.size(), plain.size());
        // Both objects in every view, each label in its own tile, none on
        // another.
        QCOMPARE(labels.size(), 2 * int(names.size()));
        for (const LookLabel &label : std::as_const(labels)) {
            const int tile = int(names.indexOf(label.tile));
            QVERIFY(tile >= 0);
            QVERIFY(QRectF(sheet.layout.pictures[tile]).contains(label.box));
            QVERIFY(QRectF(sheet.layout.pictures[tile]).contains(label.at));
            for (const LookLabel &other : std::as_const(labels))
                if (&other != &label && other.tile == label.tile)
                    QVERIFY(!label.box.intersects(other.box));
        }
        // The cube is where the front view projects it in the sheet.
        const LookLabel front = labels.first();
        QCOMPARE(front.index, 0);
        QCOMPARE(front.at, projectToTile(sheet.views[0], {0, 0.5f, 0}) + QPointF(sheet.layout.pictures[0].topLeft()));
        // A picture of the wrong size is scaled into place.
        pictures[0] = pictures[0].scaled(10, 10);
        QCOMPARE(composeLookSheet(sheet, pictures).pixelColor(sheet.layout.pictures[0].center()), colors[0]);
    }

    // The command's refusals, through the binary. None of these draws, so
    // none needs a GPU; drawing itself is checked by hand.
    void refusesCleanly() {
        QVERIFY2(QFileInfo(qEnvironmentVariable("OMABLEND")).isExecutable(), "Set OMABLEND to the built binary.");
        QVERIFY(write(path("plain.omablend"), scene(false)));
        QVERIFY(write(path("eye.omablend"), scene(true)));
        const QByteArray before = read(path("eye.omablend"));
        const auto refused = [&](const QStringList &arguments, const QString &says) {
            const Result result = run(QStringList{"look"} + arguments);
            if (result.code != 1 || !result.err.contains(says.toUtf8())) {
                qWarning() << arguments << result.code << result.err;
                return false;
            }
            return true;
        };
        QVERIFY(run({"help"}).out.contains("look <scene> <out.png>"));
        QVERIFY(run({"help", "look"}).out.contains("--no-labels"));
        QVERIFY(refused({"missing.omablend", "x.png"}, "missing.omablend"));
        QVERIFY(refused({"eye.omablend", "x.jpg"}, "ending in .png"));
        QVERIFY(refused({"eye.omablend"}, "ending in .png"));
        QVERIFY(refused({}, "Name an .omablend scene"));
        QVERIFY(refused({"eye.omablend", "x.png", "--size", "100x100"}, "--size"));
        QVERIFY(refused({"eye.omablend", "x.png", "--size", "wide"}, "--size"));
        QVERIFY(refused({"eye.omablend", "x.png", "--frame", "x"}, "--frame"));
        QVERIFY(refused({"eye.omablend", "x.png", "--views", "front,side"}, "No view is called \"side\""));
        QVERIFY(refused({"plain.omablend", "x.png", "--views", "camera"}, "no camera"));
        QVERIFY(refused({"eye.omablend", "x.png", "--object", "Table"}, "No object is named \"Table\""));
        QVERIFY(refused({"eye.omablend", "x.png", "--object", "7"}, "No object is at 7"));
        // An output that would be the scene, however it is named.
        QVERIFY(write(path("scene.png"), scene(false)));
        QVERIFY(refused({"scene.png", "scene.png"}, "over the scene"));
        QVERIFY(QDir().mkpath(path("sub")));
        QVERIFY(refused({"sub/../scene.png", "./scene.png"}, "over the scene"));
        // A folder that can't be written.
        QVERIFY(QDir().mkpath(path("locked")));
        QVERIFY(QFile::setPermissions(path("locked"), QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        QVERIFY(refused({"eye.omablend", "locked/x.png"}, "Can't write to"));
        QFile::setPermissions(path("locked"), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        // Qt's software renderer draws no 3D: said, with the same advice
        // as render, and no picture.
        const Result blind = run({"look", "eye.omablend", "out.png", "--json"}, {{"QT_QUICK_BACKEND", "software"}});
        QCOMPARE(blind.code, 1);
        QVERIFY2(blind.err.contains("needs a GPU") && blind.err.contains("DISPLAY"), blind.err.constData());
        QVERIFY(!blind.json().value("ok").toBool());
        QVERIFY(blind.json().value("error").toString().contains("GPU"));
        QVERIFY(!QFile::exists(path("out.png")));
        // And the scene is as it was.
        QCOMPARE(read(path("eye.omablend")), before);
        QVERIFY(!QFile::exists(path("x.png")));
    }

    // The sheet drawn for real. It needs a GPU renderer, as render's
    // pixel test in cli_tests does, and skips, saying so, where Qt has none.
    void drawsTheSheet() {
        QVERIFY(write(path("draw.omablend"), scene(true)));
        const QByteArray before = read(path("draw.omablend"));
        QHash<QString, QString> gpu{{"QT_QUICK_BACKEND", "rhi"}};
        if (qEnvironmentVariableIsSet("DISPLAY"))
            gpu.insert("DISPLAY", qEnvironmentVariable("DISPLAY"));
        const Result result = run({"look", "draw.omablend", "sheet/look.png", "--json", "--no-labels"}, gpu);
        if (result.code == 1 && result.err.contains("GPU"))
            SKIP_WITHOUT_GPU(qPrintable("No GPU renderer here, so the sheet isn't drawn: " + result.err.trimmed()));
        QVERIFY2(result.code == 0, result.err.constData());
        const QJsonObject json = result.json();
        QVERIFY(json.value("ok").toBool());
        QCOMPARE(json.value("width").toInt(), 1152);
        QCOMPARE(json.value("height").toInt(), 768);
        QCOMPARE(json.value("frame").toInt(), 1);
        QCOMPARE(json.value("columns").toInt(), 3);
        QCOMPARE(json.value("legend").toArray(), (QJsonArray{768, 384, 384, 384}));
        QVERIFY(json.value("labels").toArray().isEmpty());
        const QJsonArray tiles = json.value("tiles").toArray();
        QStringList views;
        for (const QJsonValue &tile : tiles)
            views << tile["view"].toString();
        QCOMPARE(views, QStringList({"front", "right", "top", "persp", "camera"}));
        QCOMPARE(tiles[1]["right"].toString(), QString("-Z"));
        QVERIFY(tiles[3]["right"].isNull());
        QCOMPARE(tiles[4]["camera"]["name"].toString(), QString("Eye"));
        const QImage image(path("sheet/look.png"));
        QCOMPARE(image.size(), QSize(1152, 768));

        // The cube in the front view is where the numbers say and as wide as
        // they say: a unit is 1 / unitsPerPixel pixels.
        const QJsonObject front = tiles[0].toObject();
        const double perPixel = front["unitsPerPixel"].toDouble();
        const QJsonArray picture = front["picture"].toArray(), center = front["center"].toArray();
        const auto pixel = [&](double x, double y) {
            return QPointF(picture[0].toDouble() + picture[2].toDouble() / 2 + (x - center[0].toDouble()) / perPixel,
                           picture[1].toDouble() + picture[3].toDouble() / 2 - (y - center[1].toDouble()) / perPixel);
        };
        const QPoint middle = pixel(0, 0.5).toPoint();
        const QColor cube = image.pixelColor(middle);
        QVERIFY2(cube.saturation() < 60 && cube.value() > 90, qPrintable(cube.name()));
        int left = middle.x(), right = middle.x();
        // The face's own colour, give or take the shading's dither.
        const auto same = [&](int x) {
            const QColor c = image.pixelColor(x, middle.y());
            return std::abs(c.red() - cube.red()) + std::abs(c.green() - cube.green()) + std::abs(c.blue() - cube.blue()) < 30;
        };
        while (same(left - 1))
            --left;
        while (same(right + 1))
            ++right;
        QVERIFY2(std::abs((right - left + 1) - 1 / perPixel) <= 2,
                 qPrintable(QString("%1 px for %2").arg(right - left + 1).arg(1 / perPixel)));
        QVERIFY(std::abs((left + right) / 2.0 - pixel(0, 0.5).x()) <= 1.5);

        // Framed on the leg, the views are closer in.
        const Result close = run({"look", "draw.omablend", "sheet/leg.png", "--json", "--object", "Leg", "--views", "front"}, gpu);
        QVERIFY2(close.code == 0, close.err.constData());
        QVERIFY(close.json()["tiles"][0]["unitsPerPixel"].toDouble() < perPixel);
        QCOMPARE(close.json()["framedOn"][0]["name"].toString(), QString("Leg"));
        // The leg labelled in the middle; the cube's middle is out of the
        // tile, so it has none there.
        const QJsonArray labels = close.json()["labels"].toArray();
        QCOMPARE(labels.size(), 1);
        QCOMPARE(labels[0]["name"].toString(), QString("Leg"));
        QCOMPARE(labels[0]["at"].toArray(), (QJsonArray{192, 204}));
        QCOMPARE(labels[0]["style"].toString(), QString("label"));
        QCOMPARE(labels[0]["objects"].toString(), QString("1"));
        const QJsonValue marking = close.json()["tiles"][0]["marking"];
        QCOMPARE(marking["crowded"].toBool(true), false);
        QCOMPARE(marking["labelled"].toString(), QString("1"));
        QCOMPARE(marking["outOfView"].toString(), QString("0, 2"));

        // Where there is no room for every label the command says so, and how
        // to see more.
        QJsonObject many = QJsonDocument::fromJson(scene(false)).object();
        QJsonArray objects;
        for (int i = 0; i < 300; ++i) {
            QJsonObject one = many["objects"][0].toObject();
            one["name"] = QString("Block %1").arg(i);
            one["position"] = QJsonArray{(i % 20) * 1.5, 0.5, (i / 20) * 1.5};
            objects << one;
        }
        many["objects"] = objects;
        QVERIFY(write(path("many.omablend"), QJsonDocument(many).toJson()));
        const Result crowded = run({"look", "many.omablend", "many.png", "--views", "top"}, gpu);
        QVERIFY2(crowded.code == 0, crowded.err.constData());
        QVERIFY2(crowded.out.contains("no room for a label: top (") && crowded.out.contains("--object"), crowded.out.constData());
        // Never a change to the scene.
        QCOMPARE(read(path("draw.omablend")), before);
    }

    // Many objects with many names: what is behind what, the groups and the
    // legend mustn't ask each about every other, which took minutes.
    void manyAreQuick() {
        QVector<SceneObject> objects;
        const int across = 200, count = across * across;
        const SceneObject cube = object("Cube", "cube", {0, 0, 0});
        for (int i = 0; i < count; ++i) {
            SceneObject one = cube;
            one.name = QString("Thing%1 part").arg(QString::number(i, 36).replace(QRegularExpression("[0-9]"), "x"));
            one.position = {float(i % across) * 1.5f, 0, float(i / across) * 1.5f};
            objects << one;
        }
        // One hangs over another, seen from the top.
        objects[7].position = objects[3].position + QVector3D(0, 5, 0);
        QElapsedTimer timer;
        timer.start();
        const QVector<LookMark> marks = lookMarks(objects);
        const LookBox box = lookBounds(objects);
        const LookView top = orthographicView("top", box, box, commonPixelsPerUnit(box, {"top"}, picture), picture);
        const QVector<bool> behind = behindOthers(lookSolids(objects), marks, top);
        QCOMPARE(behind.count(true), 1);
        QVERIFY(behind[3]);
        const QVector<LegendLine> lines = legendLines(marks, 20);
        QCOMPARE(lines.size(), 20);
        qsizetype rows = 0;
        for (const LegendLine &line : lines)
            rows += line.rows.size();
        QCOMPARE(rows, count);
        QVERIFY2(timer.elapsed() < 20000 * slower, qPrintable(QString::number(timer.elapsed())));
        qInfo("%lld ms", timer.elapsed());
    }

    // Drawn with no GPU: the marks, what they are framed on, and where the
    // outlines land on two plain pictures.
    void aChangeIsOutlined() {
        Backend before, after;
        const int stays = before.add("cube", {0, 0.5f, 0}), moves = before.add("cube", {-3, 0.5f, 0}), goes = before.add("cube", {3, 0.5f, 0});
        Q_UNUSED(stays);
        after.startFrom(before);
        const QString movedKey = before.storedObjects()[1].key;
        after.setTransform(moves, {-1, 2.5f, 0}, {}, {1, 1, 1});
        after.select(goes);
        after.removeSelected();
        after.add("sphere", {3, 2.5f, 0});
        const QJsonObject diff = diffScenes(SceneState::of(before), SceneState::of(after));
        const QVector<ChangeMark> marks = changeMarks(diff, before.objects(), after.objects());
        QCOMPARE(marks.size(), 3);
        QCOMPARE(int(marks[0].how), int(ChangeMark::Added));
        QVERIFY(marks[0].before.empty && !marks[0].after.empty);
        QCOMPARE(int(marks[1].how), int(ChangeMark::Removed));
        QVERIFY(!marks[1].before.empty && marks[1].after.empty);
        QCOMPARE(int(marks[2].how), int(ChangeMark::Changed));
        QCOMPARE(marks[2].before.center(), QVector3D(-3, 0.5f, 0));
        QCOMPARE(marks[2].after.center(), QVector3D(-1, 2.5f, 0));

        const LookBox box = changeBounds(marks, {});
        for (const ChangeMark &mark : marks)
            for (const LookBox &one : {mark.before, mark.after})
                QVERIFY(one.empty || (one.min.x() > box.min.x() && one.max.x() < box.max.x() && one.max.y() < box.max.y()));
        LookBox whole;
        whole.add({-9, 0, -9});
        whole.add({9, 1, 9});
        QCOMPARE(changeBounds({}, whole).max, whole.max);

        const QSize area(400, 300);
        const QVector<LookView> views{orthographicView("front", box, box, commonPixelsPerUnit(box, {"front"}, area), area)};
        QImage plain(area, QImage::Format_ARGB32_Premultiplied);
        plain.fill(QColor("#404040"));
        const QImage image = composeChange(plain, plain, views, views, {QRect(QPoint(0, 0), area)}, marks, "moved 1");
        QCOMPARE(image.size(), QSize(800, 300 + changeHeader));
        // The pixels of a colour on the left and on the right.
        const auto count = [&](const char *name) {
            const QColor want(name);
            QPair<int, int> found;
            for (int y = changeHeader; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x)
                    if (const QColor c = image.pixelColor(x, y);
                        std::abs(c.red() - want.red()) + std::abs(c.green() - want.green()) + std::abs(c.blue() - want.blue()) < 24)
                        ++(x < 400 ? found.first : found.second);
            return found;
        };
        const auto green = count("#9ece6a"), red = count("#f7768e"), amber = count("#e0af68");
        QVERIFY(green.first == 0 && green.second > 100);
        QVERIFY(red.first > 100 && red.second == 0);
        QVERIFY(amber.first > 100 && amber.second > 100);
        QCOMPARE(after.storedObjects()[1].key, movedKey);
    }

    void editAndDiffDrawTheChange() {
        QVERIFY(write(path("was.omablend"), scene(true)));
        const QByteArray was = read(path("was.omablend"));
        QHash<QString, QString> gpu{{"QT_QUICK_BACKEND", "rhi"}};
        if (qEnvironmentVariableIsSet("DISPLAY"))
            gpu.insert("DISPLAY", qEnvironmentVariable("DISPLAY"));
        QVERIFY(write(path("ops.json"), "[{\"op\": \"set\", \"object\": 0, \"move\": [0, 1, 0]}]"));
        QVERIFY(run({"edit", "was.omablend", "--ops", "ops.json", "--picture", "change.jpg"}, gpu).code == 1);
        QVERIFY(QFile::link(path("was.omablend"), path("alias.png")));
        QVERIFY(run({"edit", "was.omablend", "--ops", "ops.json", "--out", "copy.omablend", "--picture", "alias.png"}).err.contains("over the scene"));
        QVERIFY(!QFile::exists(path("copy.omablend")));
        QVERIFY(run({"edit", "was.omablend", "--ops", "ops.json", "--out", "copy.png", "--picture", "./copy.png"}).err.contains("over the scene"));
        QVERIFY(!QFile::exists(path("copy.png")));
        QCOMPARE(read(path("was.omablend")), was);

        // A picture that can't be drawn doesn't undo the edit it is of.
        const Result none = run({"edit", "was.omablend", "--ops", "ops.json", "--out", "now.omablend", "--picture", "none.png", "--json"},
                                {{"QT_QUICK_BACKEND", "software"}});
        QCOMPARE(none.code, 0);
        QVERIFY(none.json()["pictureError"].toString().contains("GPU"));
        QVERIFY(QFileInfo::exists(path("now.omablend")) && !QFileInfo::exists(path("none.png")));
        QVERIFY(run({"diff", "was.omablend", "now.omablend", "--picture", "alias.png"}).err.contains("over the scene"));
        QCOMPARE(read(path("was.omablend")), was);

        const Result dry = run({"edit", "was.omablend", "--ops", "ops.json", "--dry-run", "--picture", "change.png", "--json"}, gpu);
        QCOMPARE(dry.code, 0);
        if (dry.json()["pictureError"].toString().contains("GPU"))
            SKIP_WITHOUT_GPU("No GPU renderer here, so no picture is drawn.");
        QCOMPARE(read(path("was.omablend")), was);
        QCOMPARE(QImage(path("change.png")).width(), 768);
        const Result diff = run({"diff", "was.omablend", "now.omablend", "--picture", "two.png", "--views", "front,camera"}, gpu);
        QVERIFY2(diff.code == 0, diff.err.constData());
        QCOMPARE(QImage(path("two.png")).size(), QSize(768, 2 * 384 + changeHeader));
        QCOMPARE(run({"diff", "was.omablend", "now.omablend", "--views", "front"}, gpu).code, 1);
        QCOMPARE(run({"diff", "was.omablend", "now.omablend", "--picture", "two.png", "--views", "side"}, gpu).code, 1);
    }
};

QTEST_MAIN(LookTests)
#include "look_tests.moc"
