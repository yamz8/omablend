// How a scene lies on a picture: scenes are made and
// traced as the "photograph", then put out of place, and what match says
// is held against what was done to them. See match.h.

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>

#include "backend.h"
#include "match.h"
#include "matchview.h"
#include "pathtrace.h"
#include "sceneops.h"

namespace {
QJsonArray list(QByteArray json) {
    json.replace('\'', '"');
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(json, &error);
    if (!document.isArray())
        qWarning("%s: %s", qPrintable(error.errorString()), json.constData());
    return document.array();
}
bool apply(Backend &backend, const QByteArray &json) {
    QJsonArray results;
    QString why;
    int failedAt = -1;
    const bool ok = applyOps(backend, list(json), &results, &why, &failedAt);
    if (!ok)
        qWarning("%s %s", qPrintable(why), json.constData());
    return ok;
}

// A table's top with a few things on it, all of forms and colours of their own.
const QByteArray table =
    "[{'op': 'add', 'kind': 'cube', 'name': 'Floor', 'position': [0, -0.05, 0], 'scale': [6, 0.1, 6], 'color': '#9a8f80'},"
    "{'op': 'add', 'kind': 'cube', 'name': 'Wall', 'position': [0, 1.2, -1.6], 'scale': [6, 2.6, 0.1], 'color': '#c4ccd4'},"
    "{'op': 'add', 'kind': 'cube', 'name': 'Shelf', 'position': [0.2, 1.05, -1.4], 'scale': [1.3, 0.06, 0.3], 'color': '#6b4a30'},"
    "{'op': 'add', 'kind': 'cube', 'name': 'Rug', 'position': [0, 0.005, 0.1], 'scale': [2.4, 0.01, 1.6], 'color': '#7d3b3b'},"
    "{'op': 'add', 'kind': 'cube', 'name': 'Box', 'position': [-0.6, 0.21, 0], 'rotation': [0, 25, 0], 'scale': [0.5, 0.4, 0.3], 'color': '#3f6fae'},"
    "{'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'position': [0.15, 0.21, 0.35], 'scale': 0.4, 'color': '#d8b13c'},"
    "{'op': 'add', 'kind': 'cylinder', 'name': 'Tin', 'position': [0.75, 0.26, -0.1], 'scale': [0.3, 0.5, 0.3], 'color': '#58934f'},"
    "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [-50, 35, 0], 'strength': 1.1},"
    "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0.9, 1.5, 3.0], 'rotation': [-20, 16, 0], 'fov': 40}]";

QImage traced(const Backend &backend, const QSize &size = {640, 480}, bool transparent = false) {
    PathTrace::Settings settings;
    settings.size = size;
    settings.samples = 24;
    settings.transparent = transparent;
    settings.background = "#ffffff";
    SceneObject camera;
    for (const SceneObject &object : backend.objects())
        if (object.isCamera())
            camera = object;
    return PathTrace::render(backend.objects(), camera, backend.environment(), settings).image;
}
Match::Sight sightOf(const QImage &picture, const QString &from = {}) {
    Match::Sight sight;
    sight.file = "photo.png", sight.from = from;
    QString error;
    if (!sight.picture.take(picture, &error))
        qWarning("%s", qPrintable(error));
    return sight;
}

Match::ViewMatch compared(const Backend &backend, const QImage &picture) {
    Match::Sight sight = sightOf(picture);
    Match::Shapes shapes;
    const QVector<SceneObject> objects = backend.objects();
    const Match::Scene scene(PathTrace::SceneCopy::of(objects, backend.environment()), shapes);
    Match::View view;
    QString error;
    if (!sight.resolve(objects, scene, &view, &error))
        qWarning("%s", qPrintable(error));
    sight.fillWhenCovered(scene, view);
    return Match::compare(scene, view, sight.picture, Match::named(objects));
}
Match::ObjectMatch of(const Match::ViewMatch &match, const QString &name) {
    for (const Match::ObjectMatch &object : match.objects)
        if (object.name == name)
            return object;
    qWarning("no %s", qPrintable(name));
    return {};
}
QByteArray told(const Match::ViewMatch &match) { return Match::toText(match, true).join('\n').toUtf8(); }

} // namespace

class MatchTests : public QObject {
    Q_OBJECT

    QTemporaryDir m_folder;
    Backend m_table;
    QImage m_photo;

    QJsonObject run(const QStringList &arguments, int *code, QByteArray *errors = nullptr, const QByteArray &in = {}) {
        QProcess process;
        process.setWorkingDirectory(m_folder.path());
        process.start(qEnvironmentVariable("OMABLEND"), QStringList{"match"} + arguments);
        process.write(in);
        process.closeWriteChannel();
        process.waitForFinished(180000);
        *code = process.exitCode();
        if (errors)
            *errors = process.readAllStandardError();
        return QJsonDocument::fromJson(process.readAllStandardOutput()).object();
    }
    QString at(const QString &name) const { return m_folder.filePath(name); }

private slots:
    void initTestCase() {
        QVERIFY(m_folder.isValid());
        if (!Match::Scene::available())
            QSKIP("built without Embree");
        QVERIFY(apply(m_table, table));
        m_photo = traced(m_table);
        QVERIFY(!m_photo.isNull());
        QVERIFY(m_photo.save(at("photo.png")));
        QVERIFY(m_table.saveAs(at("table.omablend")));
    }

    void aSceneLiesOnItsOwnPicture() {
        const Match::ViewMatch match = compared(m_table, m_photo);
        for (const char *name : {"Box", "Ball", "Tin", "Rug", "Shelf"}) {
            const Match::ObjectMatch object = of(match, name);
            QVERIFY2(object.verdict == Match::ObjectMatch::Fits && object.off < 0.6, told(match).constData());
        }
        QVERIFY2(match.on > 0.85 && match.onByChance < 0.2, told(match).constData());
    }

    // What each thing is off by, in pixels and in the scene.
    void eachThingIsToldApart() {
        Backend scene;
        scene.startFrom(m_table);
        QVERIFY(apply(scene, "[{'op': 'set', 'object': 'Box', 'move': [-0.12, 0, 0]}, {'op': 'set', 'object': 'Ball', 'scaleBy': 1.15}]"));
        const Match::ViewMatch match = compared(scene, m_photo);
        const Match::ObjectMatch box = of(match, "Box"), ball = of(match, "Ball");
        QVERIFY2(box.verdict == Match::ObjectMatch::Off, told(match).constData());
        // It should go 0.12 to the right as the scene has it; the camera is turned 16 degrees.
        QVERIFY2(box.laid.right > 10 && std::abs(box.move.x() - 0.115) < 0.025, told(match).constData());
        QVERIFY2(ball.verdict == Match::ObjectMatch::Off && std::abs(ball.laid.larger + 0.13) < 0.03, told(match).constData());
        for (const char *name : {"Tin", "Rug", "Shelf"})
            QVERIFY2(of(match, name).verdict == Match::ObjectMatch::Fits, told(match).constData());
        const QImage sheet = Match::sheet(match, sightOf(m_photo).picture);
        QVERIFY(sheet.width() >= m_photo.width() && sheet.height() > m_photo.height());
    }

    // What isn't there is never said to fit, though the picture has edges near.
    void whatIsNotInThePictureIsSaid() {
        Backend scene;
        scene.startFrom(m_table);
        QVERIFY(apply(scene, "[{'op': 'add', 'kind': 'torus', 'name': 'Ring', 'position': [-0.1, 0.6, -0.4], 'rotation': [70, 0, 20], 'scale': 0.5},"
                             "{'op': 'add', 'kind': 'cube', 'name': 'Behind', 'position': [0, 1, -4]},"
                             "{'op': 'add', 'kind': 'cube', 'name': 'Aside', 'position': [30, 1, 0]}]"));
        const Match::ViewMatch match = compared(scene, m_photo);
        QVERIFY2(of(match, "Ring").verdict != Match::ObjectMatch::Fits && of(match, "Ring").verdict != Match::ObjectMatch::Doubtful, told(match).constData());
        QCOMPARE(of(match, "Behind").verdict, Match::ObjectMatch::Hidden);
        QCOMPARE(of(match, "Aside").verdict, Match::ObjectMatch::Outside);
    }

    // A thing before a plain wall in a scene that has the wall is no drawing
    // of a thing on nothing.
    void aPlainWallIsNoEmptyBackground() {
        QImage picture(320, 240, QImage::Format_RGB888);
        picture.fill(QColor("#e8e8e8"));
        for (int y = 80; y < 160; ++y)
            for (int x = 120; x < 200; ++x)
                picture.setPixelColor(x, y, QColor("#a03020"));
        Backend scene;
        QVERIFY(apply(scene, "[{'op': 'add', 'kind': 'cube', 'name': 'Block', 'color': '#a03020'}, {'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0, 5], 'rotation': [0, 0, 0], 'fov': 37}]"));
        QCOMPARE(compared(scene, picture).ground, Match::Picture::Plain);
        QVERIFY(apply(scene, "[{'op': 'add', 'kind': 'cube', 'name': 'Wall', 'position': [0, 0, -3], 'scale': [30, 30, 1], 'color': '#e8e8e8'}]"));
        const Match::ViewMatch match = compared(scene, picture);
        QCOMPARE(match.ground, Match::Picture::Full);
        QVERIFY2(of(match, "Block").found > 0.9, told(match).constData());
    }

    void theCommandCompares() {
        int code = -1;
        const QJsonObject result = run({"table.omablend", "photo.png", "--json", "--out", "sheet.png"}, &code);
        QCOMPARE(code, 0);
        QVERIFY(result.value("ok").toBool());
        const QJsonObject view = result.value("views").toArray().at(0).toObject();
        QCOMPARE(view.value("camera").toString(), "Camera");
        QVERIFY(QImage(at("sheet.png")).width() >= 640);
        QByteArray errors;
        for (const auto &[arguments, why] : {std::pair{QStringList{"table.omablend"}, "Name the picture"}, {QStringList{"table.omablend", "none.png"}, "none.png"},
                                             {QStringList{"table.omablend", "photo.png", "--camera", "Box"}, "no camera"}, {QStringList{"table.omablend", "--view", "photo.png"}, "--view takes"}, {QStringList{"table.omablend", "--view", "photo.png=front"}, "height="}}) {
            run(arguments, &code, &errors);
            QCOMPARE(code, 1);
            QVERIFY2(errors.contains(why), errors.constData());
        }
    }

};
QTEST_MAIN(MatchTests)
#include "match_tests.moc"
