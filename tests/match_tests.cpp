// How a scene lies on a picture, and fitting it to one: scenes are made and
// traced as the "photograph", then put out of place, and what match says and
// finds is held against what was done to them. See match.h and matchfit.h.

#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>
#include <map>

#include "backend.h"
#include "match.h"
#include "matchfit.h"
#include "matchfitter.h"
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

QImage traced(const Backend &backend, const QSize &size = {640, 480}, bool transparent = false, int samples = 24) {
    PathTrace::Settings settings;
    settings.size = size;
    settings.samples = samples;
    settings.transparent = transparent;
    settings.background = "#ffffff";
    SceneObject camera;
    for (const SceneObject &object : backend.objects())
        if (object.isCamera())
            camera = object;
    return PathTrace::render(backend.objects(), camera, backend.environment(), settings).image;
}
// Grain, the same each time.
QImage grainy(QImage picture, int most) {
    picture = picture.convertToFormat(QImage::Format_RGB888);
    quint32 chance = 7;
    const auto next = [&] { return chance = chance * 1664525 + 1013904223, double(chance >> 8) / double(1 << 24); };
    for (int y = 0; y < picture.height(); ++y) {
        uchar *line = picture.scanLine(y);
        for (int i = 0; i < picture.width() * 3; ++i)
            line[i] = uchar(std::clamp(line[i] + int(std::lround((next() + next() - 1) * most)), 0, 255));
    }
    return picture;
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

struct Outcome {
    bool ok = false;
    QString error;
    int failedAt = -1;
    Match::Fitted fitted;
    std::map<QString, Match::FittedNumber> numbers;
    double now(const QString &name) const { return numbers.count(name) ? numbers.at(name).now : NAN; }
    Match::FittedNumber::State state(const QString &name) const { return numbers.at(name).state; }
    QByteArray text() const { return ok ? Match::toText(fitted).join('\n').toUtf8() : error.toUtf8(); }
};
Outcome fitted(const Backend &backend, const QByteArray &ops, std::vector<Match::Sight> sights) {
    Outcome outcome;
    outcome.ok = Match::fit(backend, 0, list(ops), sights, &outcome.fitted, &outcome.error, &outcome.failedAt);
    for (const Match::FittedNumber &number : std::as_const(outcome.fitted.numbers))
        outcome.numbers[number.name] = number;
    return outcome;
}
Outcome fitted(const Backend &backend, const QByteArray &ops, const QImage &picture) {
    std::vector<Match::Sight> sights;
    sights.push_back(sightOf(picture));
    return fitted(backend, ops, std::move(sights));
}
} // namespace

#define NEAR(outcome, name, value, within) \
    QVERIFY2(std::abs((outcome).now(name) - (value)) <= (within), (QByteArray(name) + " should be " + QByteArray::number(value) + "\n" + (outcome).text()).constData())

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
    // Told from the header, before the picture is unpacked.
    void aPictureTooLargeIsRefusedByItsHeader() {
        QByteArray bytes("BM");
        QDataStream out(&bytes, QIODevice::Append);
        out.setByteOrder(QDataStream::LittleEndian);
        out << quint32(1054) << quint32(0) << quint32(54) << quint32(40) << qint32(9000) << qint32(9000) << quint16(1) << quint16(24);
        for (int i = 0; i < 6; ++i)
            out << quint32(0);
        bytes += QByteArray(1000, '\0');
        QTemporaryDir dir;
        QFile file(dir.filePath("large.bmp"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(bytes);
        file.close();
        Match::Picture picture;
        QString error;
        QVERIFY(!picture.read(file.fileName(), &error));
        QVERIFY2(error.contains("9000 × 9000"), qPrintable(error));
    }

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
    }

    // The scene's forms in the picture's light: the same where they are right, and
    // told apart where one is another form of the same outline.
    void theFormsAreDrawnInThePicturesLight() {
        const QByteArray camera = ",{'op': 'add', 'kind': 'sun', 'rotation': [-40, 50, 0]}, {'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0, 5], 'rotation': [0, 0, 0], 'height': 1.4}]";
        Backend round, flat, blue;
        QVERIFY(apply(round, "[{'op': 'add', 'kind': 'sphere', 'name': 'Form', 'color': '#a08060'}" + camera));
        // As seen from the front a disc is as wide.
        QVERIFY(apply(flat, "[{'op': 'add', 'kind': 'cylinder', 'name': 'Form', 'rotation': [90, 0, 0], 'color': '#a08060'}" + camera));
        QVERIFY(apply(blue, "[{'op': 'add', 'kind': 'sphere', 'name': 'Form', 'color': '#2030ff'}" + camera));
        const Match::Sight sight = sightOf(traced(round, {320, 240}, true));
        const auto formsOf = [&](const Backend &backend) {
            Match::Shapes shapes;
            const Match::Scene scene(PathTrace::SceneCopy::of(backend.objects(), backend.environment()), shapes);
            Match::View view;
            QString error;
            if (!sight.resolve(backend.objects(), scene, &view, &error))
                qWarning("%s", qPrintable(error));
            return Match::formsOf(scene, view, sight.picture, {160, 120});
        };
        // How far the difference is from grey, of the pixels both have.
        const auto coloured = [](const QImage &image) {
            int count = 0, far = 0;
            for (int y = 20; y < 100; ++y)
                for (int x = 40; x < 120; ++x)
                    if (const QRgb rgb = image.pixel(x, y); qAlpha(rgb)) {
                        ++count;
                        far += std::abs(qRed(rgb) - qBlue(rgb)) > 50;
                    }
            return double(far) / std::max(1, count);
        };
        const Match::Forms right = formsOf(round), wrong = formsOf(flat), other = formsOf(blue);
        QVERIFY2(right.told > 0.9 && !right.difference.isNull(), QByteArray::number(right.told));
        QVERIFY2(coloured(right.difference) < 0.08, QByteArray::number(coloured(right.difference)));
        // The scene's own colour doesn't matter.
        QCOMPARE(other.scene, right.scene);
        QVERIFY(qAlpha(right.scene.pixel(80, 60)) == 255 && qAlpha(right.scene.pixel(2, 2)) == 0);
        QVERIFY2(wrong.told < 0.5 || coloured(wrong.difference) > 0.3, QByteArray::number(wrong.told));
        // It is the picture's own light that it is drawn in.
        const QRgb drawn = right.scene.pixel(66, 46), shown = sight.picture.image.pixel(133, 93);
        QVERIFY2(std::abs(qRed(drawn) - qRed(shown)) < 16 && std::abs(qBlue(drawn) - qBlue(shown)) < 16, qPrintable(QColor(drawn).name() + " " + QColor(shown).name()));
    }

    // One picture is as large as it is, and many are small enough for one look.
    void theSheetIsReadable() {
        Match::Shapes shapes;
        const Match::Scene scene(PathTrace::SceneCopy::of(m_table.objects(), m_table.environment()), shapes);
        const Match::Sight sight = sightOf(m_photo);
        const Match::ViewMatch match = compared(m_table, m_photo);
        const Match::Compared one{&match, &sight.picture};
        const QImage single = Match::sheet(scene, {one});
        QVERIFY(single.width() >= 2 * m_photo.width() && single.width() <= 1600 && single.height() > m_photo.height() * 1.5);
        // Below the edges are the picture and, to its right, the scene's forms.
        int filled = 0;
        for (int y = 0; y < m_photo.height() / 2; ++y)
            for (int x = m_photo.width() + 40; x < single.width() - 10; ++x)
                filled += single.pixelColor(x, m_photo.height() + 60 + y) != QColor("#16181d");
        QVERIFY2(filled > m_photo.width() * m_photo.height() / 4, qPrintable(QString::number(filled)));
        for (const int count : {2, 5, 8}) {
            const QImage many = Match::sheet(scene, QVector<Match::Compared>(count, one));
            QVERIFY2(many.width() <= Match::widestSheet && many.height() <= Match::tallestSheet, qPrintable(QString("%1 %2").arg(many.width()).arg(many.height())));
            QVERIFY2(many.width() > 1000, qPrintable(QString::number(many.width())));
        }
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

    // Particles and hair aren't compared, and that is said.
    void whatIsLeftOutIsSaid() {
        Backend scene;
        scene.startFrom(m_table);
        QVERIFY(apply(scene, "[{'op': 'particles', 'object': 'Tin'}, {'op': 'hair', 'object': 'Ball'}]"));
        const Match::ViewMatch match = compared(scene, m_photo);
        QVERIFY2(of(match, "Tin").verdict == Match::ObjectMatch::Fits && of(match, "Ball").verdict == Match::ObjectMatch::Fits, told(match).constData());
        QVERIFY(scene.saveAs(at("furry.omablend")));
        int code = -1;
        const QJsonArray left = run({"furry.omablend", "photo.png", "--json"}, &code).value("leftOut").toArray();
        QCOMPARE(left, (QJsonArray{"the hair of Ball", "the particles of Tin"}));
        QVERIFY(run({"table.omablend", "photo.png", "--json"}, &code).value("leftOut").toArray().isEmpty());
        const QByteArray ops = "[{\"op\": \"set\", \"object\": \"Tin\", \"position\": {\"fit\": [0.1, 0, 0]}}]";
        QCOMPARE(run({"furry.omablend", "photo.png", "--json", "--dry-run", "--fit", "-"}, &code, nullptr, ops).value("leftOut").toArray(), left);
    }

    // A case full of books is still known by its own outline.
    void muchInsideLeavesTheOutlineItsSay() {
        Backend scene;
        QVERIFY(apply(scene, "[{'op': 'add', 'kind': 'cube', 'name': 'Case'},"
                             "{'op': 'modifier', 'object': 'Case', 'type': 'recipe', 'recipe': 'builtin:bookcase', 'inputs': {'width': 1.1, 'height': 1.5}},"
                             "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0.8, 1.4, 3.6], 'lookAt': [0, 0.75, 0], 'fov': 42}]"));
        const Match::ViewMatch match = compared(scene, m_photo);
        int outer = 0, all = 0;
        for (const Match::Edge &edge : match.edges)
            all += edge.kind != Match::Edge::Shadow, outer += edge.kind == Match::Edge::Outline;
        QVERIFY2(outer > 60 && outer * 10 > all * 4, qPrintable(QString("%1 of %2").arg(outer).arg(all)));
    }

    // Camera, sun and things at once, in grain, with a thing in the picture
    // that the scene hasn't.
    void aSceneIsLaidOnAPicture_data() {
        QTest::addColumn<int>("grain");
        QTest::addColumn<bool>("extra");
        QTest::newRow("clean") << 0 << false;
        QTest::newRow("grain and a stranger") << 20 << true;
    }
    void aSceneIsLaidOnAPicture() {
        QFETCH(int, grain);
        QFETCH(bool, extra);
        Backend real;
        real.startFrom(m_table);
        if (extra)
            QVERIFY(apply(real, "[{'op': 'add', 'kind': 'cone', 'name': 'Stranger', 'position': [-0.15, 0.31, -0.6], 'scale': [0.35, 0.6, 0.35], 'color': '#dddddd'}]"));
        const QImage photo = grain || extra ? grainy(traced(real), grain) : m_photo;
        Backend scene;
        scene.startFrom(m_table);
        QVERIFY(apply(scene, "[{'op': 'set', 'object': 'Camera', 'position': [1.05, 1.6, 2.8], 'rotation': [-22, 19, 0], 'fov': 44},"
                             "{'op': 'set', 'object': 'Sun', 'rotation': [-58, 25, 0]},"
                             "{'op': 'set', 'object': 'Box', 'move': [0.07, 0, 0.05], 'rotation': [0, 33, 0]},"
                             "{'op': 'set', 'object': 'Ball', 'move': [-0.06, 0, 0.04]},"
                             "{'op': 'set', 'object': 'Tin', 'scale': [0.34, 0.44, 0.34]}]"));
        const Outcome outcome = fitted(scene, "[{'op': 'set', 'object': 'Camera', 'position': {'fit': 0.5}, 'rotation': {'fit': [10, 10, 0]}, 'fov': {'fit': 10}},"
                                              "{'op': 'set', 'object': 'Sun', 'rotation': {'fit': [20, 25, 0]}},"
                                              "{'op': 'set', 'object': 'Box', 'position': {'fit': [0.3, 0, 0.3]}, 'rotation': {'fit': [0, 20, 0]}},"
                                              "{'op': 'set', 'object': 'Ball', 'position': {'fit': [0.3, 0, 0.3]}},"
                                              "{'op': 'set', 'object': 'Tin', 'scale': [{'fit': 0.1, 'name': 'wide'}, {'fit': 0.15}, {'as': 'wide'}]}]",
                                       photo);
        QVERIFY2(outcome.ok && outcome.fitted.matches && outcome.fitted.better, outcome.text().constData());
        NEAR(outcome, "Camera.position.x", 0.9, 0.012);
        NEAR(outcome, "Camera.position.y", 1.5, 0.012);
        NEAR(outcome, "Camera.position.z", 3.0, 0.03);
        NEAR(outcome, "Camera.rotation.x", -20, 0.2);
        NEAR(outcome, "Camera.rotation.y", 16, 0.2);
        NEAR(outcome, "Camera.fov", 40, 0.4);
        NEAR(outcome, "Sun.rotation.x", -50, 1.5);
        NEAR(outcome, "Sun.rotation.y", 35, 1.5);
        NEAR(outcome, "Box.position.x", -0.6, 0.006);
        NEAR(outcome, "Box.position.z", 0, 0.01);
        NEAR(outcome, "Box.rotation.y", 25, 0.8);
        NEAR(outcome, "Ball.position.x", 0.15, 0.006);
        NEAR(outcome, "Ball.position.z", 0.35, 0.01);
        NEAR(outcome, "wide", 0.3, 0.006);
    }

    // Named by where it is in the picture, a camera from quite elsewhere is
    // found, though the places are some pixels wrong. So it is by a picture too
    // large to be matched as it is, whose pins are in its own pixels.
    void pinsSayWhereToBegin_data() {
        QTest::addColumn<int>("larger");
        QTest::newRow("as it is") << 1;
        QTest::newRow("a phone's") << 3 * Match::mostMatched / 2 / m_photo.width();
    }
    void pinsSayWhereToBegin() {
        QFETCH(int, larger);
        const QImage photo = larger == 1 ? m_photo : m_photo.scaled(m_photo.size() * larger, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        QCOMPARE(std::max(photo.width(), photo.height()) > Match::mostMatched, larger > 1);
        Backend scene;
        scene.startFrom(m_table);
        QVERIFY(apply(scene, "[{'op': 'set', 'object': 'Camera', 'position': [-1.2, 2.4, 3.4], 'rotation': [-32, -20, 0], 'fov': 52}]"));
        // Where the true camera has four corners of the rug and one of the shelf.
        const QVector<SceneObject> real = m_table.objects();
        SceneObject camera;
        for (const SceneObject &object : real)
            if (object.isCamera())
                camera = object;
        const Match::View view = Match::View::through(PathTrace::Eye::of(camera, real), photo.size());
        QByteArray ops = "[{'op': 'set', 'object': 'Camera', 'position': {'fit': 3}, 'rotation': {'fit': [30, 60, 0]}, 'fov': {'fit': 20}}";
        const auto pin = [&](const char *name, const QVector3D &middle, const QVector3D &size, const QVector3D &corner, int wrong) {
            const QVector3D point = middle + size * corner / 2;
            double x = 0, y = 0;
            QVERIFY(view.project({point.x(), point.y(), point.z()}, &x, &y));
            ops += QString(",{'op': 'pin', 'object': '%1', 'point': [%2, %3, %4], 'at': [%5, %6]}").arg(name).arg(corner.x()).arg(corner.y()).arg(corner.z()).arg(int(x) + wrong * larger).arg(int(y) - wrong * larger).toUtf8();
        };
        const QVector3D rug(0, 0.005f, 0.1f), rugSize(2.4f, 0.01f, 1.6f);
        pin("Rug", rug, rugSize, {-1, 1, 1}, 4);
        pin("Rug", rug, rugSize, {1, 1, -1}, -5);
        pin("Rug", rug, rugSize, {-1, 1, -1}, 3);
        pin("Shelf", {0.2f, 1.05f, -1.4f}, {1.3f, 0.06f, 0.3f}, {1, 1, 1}, -3);
        pin("Shelf", {0.2f, 1.05f, -1.4f}, {1.3f, 0.06f, 0.3f}, {-1, 1, 1}, 5);
        const Outcome outcome = fitted(scene, ops + "]", photo);
        QVERIFY2(outcome.ok && outcome.fitted.matches, outcome.text().constData());
        NEAR(outcome, "Camera.position.x", 0.9, 0.012);
        NEAR(outcome, "Camera.position.y", 1.5, 0.012);
        NEAR(outcome, "Camera.position.z", 3.0, 0.03);
        NEAR(outcome, "Camera.fov", 40, 0.4);
        QCOMPARE(outcome.fitted.after.first().whole, photo.size());
        QCOMPARE(outcome.fitted.pins.size(), 5);
        for (const Match::FittedPin &one : outcome.fitted.pins)
            QVERIFY2(one.off > larger && one.off < 12 * larger, outcome.text().constData());
    }

    // What can't be told is said not to be, and what is let go no farther is too.
    void whatIsNotKnownIsSaid() {
        Backend scene;
        scene.startFrom(m_table);
        QVERIFY(apply(scene, "[{'op': 'set', 'object': 'Tin', 'move': [0.1, 0, 0]}, {'op': 'add', 'kind': 'cube', 'name': 'Behind', 'position': [0, 1, -4]}]"));
        const Outcome outcome = fitted(scene, "[{'op': 'set', 'object': 'Tin', 'position': [{'fit': 0.06}, 0.26, -0.1]},"
                                              "{'op': 'set', 'object': 'Behind', 'position': [{'fit': 0.5}, 1, -4]},"
                                              "{'op': 'set', 'object': 'Sun', 'strength': {'fit': [0.5, 2]}}]",
                                       m_photo);
        QVERIFY2(outcome.ok, outcome.text().constData());
        QVERIFY2(outcome.state("Tin.position[0]") == Match::FittedNumber::AtBound, outcome.text().constData());
        NEAR(outcome, "Tin.position[0]", 0.79, 1e-6);
        QCOMPARE(outcome.state("Behind.position[0]"), Match::FittedNumber::Unsure);
        QCOMPARE(outcome.state("Sun.strength"), Match::FittedNumber::Unsure);
        NEAR(outcome, "Behind.position[0]", 0, 1e-6);
    }

    // A ball against nothing: how far and how large it is come to the same.
    void whatOnlyGoesTogetherIsSaid() {
        Backend real;
        QVERIFY(apply(real, "[{'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'position': [0.2, 0, 0], 'color': '#4477aa'},"
                            "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0, 5], 'rotation': [0, 0, 0], 'fov': 40}]"));
        const QImage photo = traced(real, {320, 240}, true);
        const Outcome outcome = fitted(real, "[{'op': 'set', 'object': 'Ball', 'position': [{'fit': 0.5, 'from': 0.05}, {'fit': 0.5}, {'fit': 2, 'from': 0.4}], 'scaleBy': {'fit': [0.5, 2]}}]", photo);
        QVERIFY2(outcome.ok && outcome.fitted.matches, outcome.text().constData());
        QCOMPARE(outcome.state("Ball.position[2]"), Match::FittedNumber::Unsure);
        QCOMPARE(outcome.state("Ball.scaleBy"), Match::FittedNumber::Unsure);
        QVERIFY(outcome.numbers.at("Ball.scaleBy").with.contains("Ball.position[2]"));
        QCOMPARE(outcome.state("Ball.position[1]"), Match::FittedNumber::Found);
    }

    // A turned form by the points of its profile, from drawings of two sides
    // that say neither how large they are nor what is in their middle, and a
    // third taken by a camera.
    void severalPicturesTellMore() {
        const QByteArray vase = "{'op': 'lathe', 'name': 'Vase', 'profile': [[0, 0], [%1, 0], [%2, 0.5], [0.12, 0.8], [%3, 1]], 'color': '#777777', 'shading': 'smooth'},"
                                "{'op': 'add', 'kind': 'cube', 'name': 'Foot', 'position': [0.1, -0.1, 0], 'scale': [%4, 0.2, 0.5], 'color': '#444444'}";
        const auto with = [&](const char *a, const char *b, const char *c, const char *d) { return QByteArray(vase).replace("%1", a).replace("%2", b).replace("%3", c).replace("%4", d); };
        Backend real, scene;
        const QByteArray camera = "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0.8, 1.2, 3], 'lookAt': [0, 0.4, 0], 'fov': 40}";
        QVERIFY(apply(real, "[" + with("0.25", "0.4", "0.2", "0.9") + "," + camera + "]"));
        QVERIFY(apply(scene, "[" + camera + "]"));
        // A long lens, for want of a camera with no perspective.
        const auto drawn = [&](const QByteArray &from) {
            Backend far;
            far.startFrom(real);
            if (!apply(far, "[{'op': 'set', 'object': 'Camera', 'position': " + from + ", 'lookAt': [0.05, 0.42, 0], 'fov': 5}]"))
                return QImage();
            return traced(far, {360, 360}, true);
        };
        std::vector<Match::Sight> sights;
        const auto side = [&](const QImage &picture, const QVector3D &from, const char *name) {
            sights.push_back(sightOf(picture, name));
            sights.back().file = QByteArray(name) + ".png", sights.back().side = from;
        };
        side(drawn("[0.05, 0.42, 60]"), {0, 0, 1}, "front");
        side(drawn("[60, 0.42, 0]"), {1, 0, 0}, "right");
        sights.push_back(sightOf(traced(real, {320, 240}, true), "Camera"));
        const Outcome outcome = fitted(scene, "[" + with("{'fit': [0.1, 0.5], 'name': 'low'}", "{'fit': [0.2, 0.6], 'from': 0.28, 'name': 'belly'}", "{'fit': [0.1, 0.4], 'name': 'lip'}",
                                                         "{'fit': [0.5, 1.2], 'name': 'foot'}") + "]", std::move(sights));
        QVERIFY2(outcome.ok && outcome.fitted.matches && outcome.fitted.after.size() == 3, outcome.text().constData());
        NEAR(outcome, "low", 0.25, 0.01);
        NEAR(outcome, "belly", 0.4, 0.006);
        NEAR(outcome, "lip", 0.2, 0.006);
        NEAR(outcome, "foot", 0.9, 0.012);
    }

    // Parts that flow into one another, whose mesh is made anew for each try:
    // seen from two sides, with where one part is pointed at. The wing begins
    // too far out: within the body nothing would be seen of it.
    void aBlendsPartsAreFound() {
        const QByteArray bird = "{'op': 'blend', 'name': 'Bird', 'soft': 0.08, 'detail': 0.04, 'color': '#777777', 'parts': ["
                                "{'name': 'body', 'ball': [%1, 0.33, 0.3], 'at': [0, 0.5, 0], 'rotation': [0, 0, 15]},"
                                "{'name': 'neck', 'from': [0.3, 0.6, 0], 'to': [%2, %3, 0], 'radius': [0.14, 0.1]},"
                                "{'name': 'wing', 'ball': [0.35, 0.18, 0.06], 'at': [-0.05, 0.55, %4], 'soft': 0.03, 'mirror': 'z'}]}";
        const auto with = [&](const char *a, const char *b, const char *c, const char *d) { return QByteArray(bird).replace("%1", a).replace("%2", b).replace("%3", c).replace("%4", d); };
        const QByteArray cameras = "{'op': 'add', 'kind': 'camera', 'name': 'Side', 'position': [0, 0.6, 4], 'lookAt': [0, 0.6, 0], 'fov': 24},"
                                   "{'op': 'add', 'kind': 'camera', 'name': 'Front', 'position': [4, 0.6, 0], 'lookAt': [0, 0.6, 0], 'fov': 24}";
        Backend real, scene;
        QVERIFY(apply(real, "[" + with("0.5", "0.45", "0.95", "0.27") + "," + cameras + "]"));
        QVERIFY(apply(scene, "[" + with("0.42", "0.36", "0.84", "0.34") + "," + cameras + "]"));
        std::vector<Match::Sight> sights;
        for (const QString &name : {QString("Side"), QString("Front")}) {
            SceneObject camera;
            for (const SceneObject &object : real.objects())
                if (object.name == name)
                    camera = object;
            PathTrace::Settings settings;
            settings.size = {320, 320}, settings.samples = 24, settings.transparent = true;
            sights.push_back(sightOf(PathTrace::render(real.objects(), camera, real.environment(), settings).image, name));
            sights.back().file = name.toUtf8() + ".png";
        }
        // Half the picture is 4 tan 12 degrees; the neck's box reaches from its
        // lower ball to its upper one.
        const double scale = 160 / (4 * std::tan(12 * M_PI / 180));
        const double x = (0.16 + 0.55) / 2, y = (0.46 + 1.05) / 2;
        const QByteArray pin = QString(",{'op': 'pin', 'object': 'Bird', 'part': 'neck', 'at': [%1, %2], 'view': 'Side.png'}").arg(160 + x * scale, 0, 'f', 1).arg(160 - (y - 0.6) * scale, 0, 'f', 1).toUtf8();
        const Outcome outcome = fitted(scene, "[{'op': 'blend', 'object': 'Bird', 'part': 'body', 'ball': [{'fit': 0.15, 'name': 'long'}, 0.33, 0.3]},"
                                              "{'op': 'blend', 'object': 'Bird', 'part': 'neck', 'to': [{'fit': 0.2, 'name': 'ahead'}, {'fit': 0.2, 'name': 'up'}, 0]},"
                                              "{'op': 'blend', 'object': 'Bird', 'part': 'wing', 'at': [-0.05, 0.55, {'fit': 0.12, 'name': 'out'}]}" + pin + "]", std::move(sights));
        QVERIFY2(outcome.ok && outcome.fitted.matches, outcome.text().constData());
        QCOMPARE(outcome.fitted.pins.size(), 1);
        NEAR(outcome, "long", 0.5, 0.006);
        NEAR(outcome, "ahead", 0.45, 0.006);
        NEAR(outcome, "up", 0.95, 0.006);
        NEAR(outcome, "out", 0.27, 0.006);
    }

    // A bump that faces the eye has no outline, and all that tells how far it stands out is
    // its light and dark. That is said of the scene as it is as well, with where and by which part.
    void aFormIsFoundByItsShade() {
        const auto head = [](double out, double soft) {
            return QString("[{'op': 'blend', 'name': 'Head', 'soft': 0.05, 'detail': 0.03, 'color': '#a08060', 'shading': 'smooth', 'parts': [{'name': 'skull', 'ball': [0.5, 0.5, 0.5]},"
                           "{'name': 'cheek', 'ball': [0.22, 0.2, 0.15], 'at': [0.08, -0.05, %1], 'soft': %2}]},"
                           "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [-35, 50, 0], 'shadows': false},"
                           "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0, 4], 'rotation': [0, 0, 0], 'fov': 18}]").arg(out).arg(soft).toUtf8();
        };
        Backend real, scene;
        QVERIFY(apply(real, head(0.44, 0.1)) && apply(scene, head(0.34, 0.16)));
        const QImage photo = traced(real, {480, 480}, true);
        const auto shading = [&](const Backend &backend, QString *text) {
            const QVector<SceneObject> objects = backend.objects();
            Match::Sight sight = sightOf(photo);
            Match::Shapes shapes;
            const Match::Scene copy(PathTrace::SceneCopy::of(objects, backend.environment()), shapes);
            Match::View view;
            QString error;
            if (!sight.resolve(objects, copy, &view, &error))
                return Match::Shading();
            const Match::ViewMatch match = Match::compare(copy, view, sight.picture, Match::named(objects));
            *text = Match::toText(match, true).join('\n') + QJsonDocument(Match::toJson(match)).toJson(QJsonDocument::Compact);
            return match.objects.value(0).shading;
        };
        QString text;
        const Match::Shading right = shading(real, &text);
        QVERIFY2(right.tells && right.told > 0.97 && right.places.isEmpty(), qPrintable(text));
        const Match::Shading wrong = shading(scene, &text);
        QVERIFY2(wrong.tells && wrong.told < right.told && !wrong.places.isEmpty(), qPrintable(text));
        QVERIFY2(wrong.places.first().parts.contains("cheek"), qPrintable(text));
        QVERIFY2(text.contains("its form explains") && text.contains("cheek)") && text.contains("\"parts\":["), qPrintable(text));

        const Outcome outcome = fitted(scene, "[{'op': 'blend', 'object': 'Head', 'part': 'cheek', 'at': [0.08, -0.05, {'fit': 0.15, 'name': 'out'}], 'soft': {'fit': [0.02, 0.3], 'name': 'soft'}}]", photo);
        QVERIFY2(outcome.ok && outcome.fitted.matches, outcome.text().constData());
        NEAR(outcome, "out", 0.44, 0.02);
        NEAR(outcome, "soft", 0.1, 0.03);
        QVERIFY2(!outcome.text().contains("UNDETERMINED"), outcome.text().constData());
        // By the slopes at each step alone it takes three times as many.
        QVERIFY2(outcome.fitted.rounds < 14, qPrintable(QString("%1 rounds").arg(outcome.fitted.rounds)));
    }

    // Three sides of a box may be as light as they like: no form is told by that.
    void aBoxHasNoShadeToGoBy() {
        for (const bool round : {false, true}) {
            Backend scene;
            QVERIFY(apply(scene, QByteArray("[{'op': 'add', 'kind': '") + (round ? "sphere" : "cube") + "', 'name': 'Thing', 'color': '#a08060'},"
                                 "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [-50, 20, 0], 'shadows': false},"
                                 "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [2, 1.6, 2.6], 'lookAt': [0, 0, 0], 'fov': 30}]"));
            const Match::ViewMatch match = compared(scene, traced(scene, {320, 320}, true));
            QCOMPARE(of(match, "Thing").shading.tells, round);
        }
    }

    // What the picture hardly tells of a blend stays about as it was written down. By itself
    // it would go a long way for some hundredths of a pixel.
    void whatHardlyShowsStaysAsItWas() {
        const auto bird = [](double long_, double high) {
            return QString("[{'op': 'blend', 'name': 'Bird', 'soft': 0.1, 'detail': 0.03, 'color': '#a08060', 'parts': [{'name': 'body', 'ball': [%1, 0.33, 0.3], 'at': [0, 0.5, 0], 'rotation': [0, 0, 15]},"
                           "{'name': 'chest', 'ball': [0.28, 0.3, 0.26], 'at': [0.2, 0.58, 0]}, {'name': 'neck', 'from': [0.2, 0.6, 0], 'to': [0.42, 0.95, 0], 'radius': [0.2, 0.1]},"
                           "{'name': 'head', 'ball': 0.17, 'at': [0.45, %2, 0]}]},"
                           "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0.6, 5], 'rotation': [0, 0, 0], 'fov': 20}]").arg(long_).arg(high).toUtf8();
        };
        Backend real, scene;
        QVERIFY(apply(real, bird(0.54, 1.02)) && apply(scene, bird(0.5, 0.99)));
        // All of one colour, so that its shade tells nothing.
        QImage photo = traced(real, {480, 480}, true).convertToFormat(QImage::Format_ARGB32);
        for (int y = 0; y < photo.height(); ++y)
            for (int x = 0; x < photo.width(); ++x)
                photo.setPixel(x, y, qRgba(120, 90, 60, qAlpha(photo.pixel(x, y))));
        const Outcome outcome = fitted(scene, "[{'op': 'blend', 'object': 'Bird', 'part': 'body', 'ball': [{'fit': 0.2, 'name': 'long'}, 0.33, 0.3]},"
                                              "{'op': 'blend', 'object': 'Bird', 'part': 'chest', 'ball': [{'fit': 0.2, 'name': 'wide'}, {'fit': 0.2, 'name': 'tall'}, 0.26], 'at': [{'fit': 0.2, 'name': 'ahead'}, {'fit': 0.2, 'name': 'up'}, 0], 'soft': {'fit': [0, 0.5], 'from': 0.1, 'name': 'soft'}},"
                                              "{'op': 'blend', 'object': 'Bird', 'part': 'neck', 'from': [{'fit': 0.2, 'name': 'x'}, {'fit': 0.2, 'name': 'y'}, 0], 'radius': [{'fit': 0.15, 'name': 'thick'}, 0.1], 'soft': {'fit': [0, 0.5], 'from': 0.1, 'name': 'flow'}},"
                                              "{'op': 'blend', 'object': 'Bird', 'part': 'head', 'at': [0.45, {'fit': 0.2, 'name': 'high'}, 0]}]", photo);
        QVERIFY2(outcome.ok && outcome.fitted.matches, outcome.text().constData());
        NEAR(outcome, "long", 0.54, 0.01);
        NEAR(outcome, "high", 1.02, 0.01);
        NEAR(outcome, "x", 0.2, 0.05);
        NEAR(outcome, "y", 0.6, 0.05);
        NEAR(outcome, "thick", 0.2, 0.05);
        NEAR(outcome, "soft", 0.1, 0.08);
        NEAR(outcome, "flow", 0.1, 0.08);
    }

    // Numbers a scene is made from, seen only by what follows them; and an
    // object with a point in its name.
    void numbersThatOthersFollowAreFound() {
        Backend scene;
        scene.startFrom(m_table);
        QVERIFY(apply(scene, "[{'op': 'set', 'object': 'Box', 'name': 'Box.001'}, {'op': 'number', 'object': 'Tin', 'numbers': {'tall': 0.42}},"
                             "{'op': 'drive', 'object': 'Tin', 'drives': {'scale.y': 'tall', 'position.y': 'tall / 2 + 0.01'}},"
                             "{'op': 'set', 'object': 'Box.001', 'move': [0.05, 0, 0]}]"));
        const Outcome outcome = fitted(scene, "[{'op': 'number', 'object': 'Tin', 'numbers': {'tall': {'fit': 0.2}}}, {'op': 'set', 'object': 'Box.001', 'move': [{'fit': 0.2}, 0, 0]}]", m_photo);
        QVERIFY2(outcome.ok && outcome.fitted.matches, outcome.text().constData());
        NEAR(outcome, "Tin.numbers.tall", 0.5, 0.004);
        NEAR(outcome, "Box.001.move[0]", -0.05, 0.004);
    }

    // A side that has nothing near it is looked for by itself, and led to where most of
    // it lies together.
    void aSideFarFromItsOwnIsFound() {
        const QByteArray scene = "[{'op': 'add', 'kind': 'cube', 'name': 'Wall', 'position': [0, 1, -0.05], 'scale': [6, 4, 0.1], 'color': '#c4ccd4'},"
                                 "{'op': 'add', 'kind': 'cube', 'name': 'Board', 'position': [0, 1.2, 0.05], 'scale': [%1, 0.7, 0.1], 'color': '#b06a30'},"
                                 "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [-20, 0, 0], 'shadows': false},"
                                 "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 1.2, 2.6], 'rotation': [0, 0, 0], 'fov': 38}]";
        Backend there, guessed;
        QVERIFY(apply(there, QByteArray(scene).replace("%1", "1")));
        QVERIFY(apply(guessed, QByteArray(scene).replace("%1", "1.08")));
        Match::Sight sight = sightOf(grainy(traced(there), 6));
        Match::Shapes shapes;
        const Match::Scene made(PathTrace::SceneCopy::of(guessed.objects(), guessed.environment()), shapes);
        Match::View view;
        QString error;
        QVERIFY(sight.resolve(guessed.objects(), made, &view, &error));
        const QVector<Match::Edge> edges = made.look(view, 0, 1, 120).edges;
        QVector<int> right;
        for (int i = 0; i < int(edges.size()); ++i)
            if (edges[i].owner == 1 && edges[i].kind == Match::Edge::Outline && std::abs(edges[i].nx) > 0.95f && edges[i].x > view.size.width() / 2.0)
                right << i;
        std::vector<Match::Pull> pulls(size_t(edges.size()));
        bool led = false;
        for (Match::OwnSide &side : Match::sidesOf(edges, right)) {
            if (side.places.size() < 8)
                continue;
            Match::judgeSide(sight.picture, edges, 32, &pulls, &side);
            QVERIFY(side.lost && side.led);
            led = true;
            // 0.04 of the board at 2.5 to 2.6 from a picture 0.69 times that high.
            for (const int i : std::as_const(side.places))
                QVERIFY2(!pulls[size_t(i)].found || std::abs(std::abs(pulls[size_t(i)].at) - 11) < 3, qPrintable(QString::number(pulls[size_t(i)].at)));
        }
        QVERIFY(led);
    }

    // Where half of what tells a number isn't found, the other half may lie on
    // something else, so it isn't called found.
    void whatIsHalfHiddenIsDoubted() {
        const QByteArray rest = "{'op': 'add', 'kind': 'cube', 'name': 'Floor', 'position': [0, -0.05, 0], 'scale': [6, 0.1, 6], 'color': '#a09080'},"
                                "{'op': 'add', 'kind': 'cube', 'name': 'Wall', 'position': [0, 1.2, -1.6], 'scale': [6, 2.6, 0.1], 'color': '#c4ccd4'},"
                                "{'op': 'add', 'kind': 'cube', 'name': 'Board', 'position': [0, 0.6, -0.5], 'scale': [0.9, 0.6, 0.1], 'color': '#b06a30'},"
                                "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [-50, 35, 0], 'shadows': false},"
                                "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0.9, 3], 'rotation': [-5, 0, 0], 'fov': 38}";
        const QByteArray ops = "[{'op': 'set', 'object': 'Board', 'position': [{'fit': 0.2, 'from': 0.02}, 0.6, -0.5]}]";
        Backend bare, hidden;
        QVERIFY(apply(bare, "[" + rest + "]"));
        QVERIFY(apply(hidden, "[" + rest + ",{'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'position': [0.38, 0.65, 0], 'scale': 0.7, 'color': '#40608a'}]"));
        const Outcome whole = fitted(bare, ops, grainy(traced(bare), 6)), half = fitted(bare, ops, grainy(traced(hidden), 6));
        QVERIFY2(whole.state("Board.position[0]") == Match::FittedNumber::Found, whole.text().constData());
        NEAR(whole, "Board.position[0]", 0, 0.003);
        QVERIFY2(half.state("Board.position[0]") == Match::FittedNumber::Doubtful, half.text().constData());
    }

    // Sides that are seen to lie off all along, as of a board that isn't quite as wide as
    // the scene has it, tell where it is no better than by so much.
    void whatSidesAreOffByIsCountedWith() {
        const auto made = [](double wide) {
            return QString("[{'op': 'add', 'kind': 'cube', 'name': 'Wall', 'position': [0, 1.2, -1.6], 'scale': [6, 4, 0.1], 'color': '#c4ccd4'},"
                           "{'op': 'add', 'kind': 'cube', 'name': 'Board', 'position': [0, 0.9, -0.5], 'scale': [%1, 0.6, 0.1], 'color': '#b06a30'},"
                           "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [-50, 35, 0], 'shadows': false},"
                           "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0.9, 3], 'rotation': [0, 0, 0], 'fov': 38}]").arg(wide).toUtf8();
        };
        Backend exact, narrow;
        QVERIFY(apply(exact, made(0.9)) && apply(narrow, made(0.885)));
        const QByteArray ops = "[{'op': 'set', 'object': 'Board', 'position': [{'fit': 0.2, 'from': 0.02}, 0.9, -0.5]}]";
        const QImage photo = grainy(traced(exact, {640, 480}, false, 8), 6);
        const Outcome well = fitted(exact, ops, photo), off = fitted(narrow, ops, photo);
        QVERIFY2(well.ok && off.ok, off.text().constData());
        // Each side is 1.5 pixels off, of 0.0049 each.
        const double surely = well.numbers.at("Board.position[0]").giveOrTake, hardly = off.numbers.at("Board.position[0]").giveOrTake;
        QVERIFY2(surely < 0.0035 && hardly > 0.0049, qPrintable(QString("%1 %2").arg(surely).arg(hardly)));
    }

    // A real lens bends what is straight, and the camera of a scene doesn't.
    void aLensIsCountedWith() {
        const QImage straight = m_photo.convertToFormat(QImage::Format_RGB32);
        QImage bent(straight.size(), QImage::Format_RGB32);
        const double half = bent.height() / 2.0, bend = 0.02;
        for (int y = 0; y < bent.height(); ++y)
            for (int x = 0; x < bent.width(); ++x) {
                const double dx = (x + 0.5) / half - double(bent.width()) / bent.height(), dy = (y + 0.5) / half - 1, by = 1 + bend * (dx * dx + dy * dy - 1);
                const double px = (dx * by + double(bent.width()) / bent.height()) * half - 0.5, py = (dy * by + 1) * half - 0.5;
                const int left = int(std::floor(px)), top = int(std::floor(py));
                const auto at = [&](int i, int j) { return straight.pixel(std::clamp(i, 0, bent.width() - 1), std::clamp(j, 0, bent.height() - 1)); };
                const auto mixed = [&](int shift) {
                    const auto one = [&](int i, int j) { return double(at(i, j) >> shift & 255); };
                    const double fx = px - left, fy = py - top;
                    return int((one(left, top) * (1 - fx) + one(left + 1, top) * fx) * (1 - fy) + (one(left, top + 1) * (1 - fx) + one(left + 1, top + 1) * fx) * fy + 0.5);
                };
                bent.setPixel(x, y, qRgb(mixed(16), mixed(8), mixed(0)));
            }
        const QByteArray ops = "[{'op': 'set', 'object': 'Camera', 'position': {'fit': 0.3}, 'rotation': {'fit': [6, 6, 0]}, 'fov': {'fit': 6}}, {'op': 'set', 'object': 'Tin', 'position': [{'fit': 0.2, 'from': 0.8}, 0.26, {'fit': 0.2, 'from': -0.05}]}]";
        const Outcome outcome = fitted(m_table, ops, bent);
        QVERIFY2(outcome.ok && outcome.fitted.matches, outcome.text().constData());
        NEAR(outcome, "Camera.fov", 40, 0.4);
        NEAR(outcome, "Camera.position.z", 3, 0.04);
        NEAR(outcome, "Tin.position[0]", 0.75, 0.005);
        // At a corner it is 2% of 16/9 of the 400 pixels to there.
        QVERIFY2(std::abs(outcome.fitted.bent.value(0) + 13) < 3, qPrintable(QString::number(outcome.fitted.bent.value(0))));
        QVERIFY(outcome.text().contains("A lens bends"));
        // And where there is none, nothing is said of one.
        const Outcome without = fitted(m_table, ops, m_photo);
        QVERIFY2(!without.text().contains("lens") && std::abs(without.fitted.bent.value(0)) < 1, without.text().constData());
    }

    // A dark frame has no edge where its own shadow begins: the line nearest to it is
    // that of the shadow, which the scene has too.
    void aShadowsLineIsntTakenForTheFrames() {
        Backend scene;
        QVERIFY(apply(scene, "[{'op': 'add', 'kind': 'cube', 'name': 'Wall', 'position': [0, 1, -0.05], 'scale': [6, 4, 0.1], 'color': '#c4ccd4'},"
                             "{'op': 'add', 'kind': 'cube', 'name': 'Frame', 'position': [0, 1.2, 0.05], 'scale': [1, 0.7, 0.1], 'color': '#0c0d0e', 'roughness': 1},"
                             "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [-55, 20, 0], 'strength': 1.6},"
                             "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 1.2, 2.6], 'rotation': [0, 0, 0], 'fov': 38}]"));
        Match::Sight sight = sightOf(traced(scene));
        Match::Shapes shapes;
        const Match::Scene made(PathTrace::SceneCopy::of(scene.objects(), scene.environment()), shapes);
        Match::View view;
        QString error;
        QVERIFY(sight.resolve(scene.objects(), made, &view, &error));
        const QVector<Match::Edge> edges = made.look(view, 0, 1, 120).edges;
        QVector<Match::OwnSide> sides;
        std::vector<Match::Pull> pulls(size_t(edges.size()));
        // As if the frame had been taken to lie lower: its lower side on its shadow's.
        double frame = 0, shadow = 0;
        QVector<int> low, dark;
        for (int i = 0; i < int(edges.size()); ++i) {
            if (edges[i].ny < 0.95f || edges[i].owner != 1)
                continue;
            if (edges[i].kind == Match::Edge::Outline)
                low << i, frame = std::max(frame, double(edges[i].y));
            else if (edges[i].kind == Match::Edge::Shadow)
                dark << i, shadow = std::max(shadow, double(edges[i].y));
        }
        QVERIFY(low.size() >= 8 && dark.size() >= 8);
        QVERIFY2(shadow - frame > 5, qPrintable(QString("%1 %2").arg(frame).arg(shadow)));
        for (const int i : std::as_const(low))
            pulls[size_t(i)] = {true, float(shadow - frame), 0};
        for (const int i : std::as_const(dark))
            pulls[size_t(i)] = {true, 0, 0};
        for (const QVector<int> &places : {low, dark})
            for (Match::OwnSide &side : Match::sidesOf(edges, places)) {
                Match::judgeSide(sight.picture, edges, 0, &pulls, &side);
                sides << side;
            }
        QVector<Match::OwnSide *> all;
        for (Match::OwnSide &side : sides)
            all << &side;
        Match::settleClaims(edges, all, &pulls);
        QVERIFY(std::none_of(low.cbegin(), low.cend(), [&](int i) { return pulls[size_t(i)].found; }));
        QVERIFY(std::all_of(dark.cbegin(), dark.cend(), [&](int i) { return pulls[size_t(i)].found; }));
    }

    // Where only the light was guessed, what stays put throws shadows that the picture
    // hasn't, and where it was taken from isn't to be found by those.
    void aGuessedLightLeadsNoEyeAstray() {
        const QByteArray rest = "[{'op': 'add', 'kind': 'cube', 'name': 'Floor', 'position': [0, -0.05, 0], 'scale': [6, 0.1, 6], 'color': '#a09080'},"
                                "{'op': 'add', 'kind': 'cube', 'name': 'Wall', 'position': [0, 1.2, -1.6], 'scale': [6, 2.6, 0.1], 'color': '#c4ccd4'},"
                                "{'op': 'add', 'kind': 'cube', 'name': 'Skirting', 'position': [0, 0.06, -1.54], 'scale': [6, 0.12, 0.02], 'color': '#5a2416'},"
                                "{'op': 'add', 'kind': 'cube', 'name': 'Shelf', 'position': [0.5, 1.2, -1.4], 'scale': [0.9, 0.04, 0.3], 'color': '#6b4a30'},"
                                "{'op': 'add', 'kind': 'cube', 'name': 'Frame', 'position': [-0.6, 1.3, -1.5], 'scale': [0.6, 0.5, 0.1], 'color': '#3c4250'},"
                                "{'op': 'add', 'kind': 'cube', 'name': 'Box', 'position': [0.1, 0.2, 0], 'scale': 0.4, 'color': '#3f6fae'},"
                                "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0.3, 1.3, 3.0], 'rotation': [-12, 5, 0], 'fov': 40},";
        const QByteArray sun = "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [-50, 35, 0]}]", flat = "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [-50, 35, 0], 'shadows': false}]";
        Backend lit, unlit;
        QVERIFY(apply(lit, rest + sun) && apply(unlit, rest + flat));
        for (const bool thrown : {false, true}) {
            Match::OpenOps open;
            QString error;
            int failedAt = -1;
            QVERIFY2(open.read(list("[{'op': 'set', 'object': 'Camera', 'position': [{'fit': 0.5, 'from': 0.45}, {'fit': 0.5, 'from': 1.2}, {'fit': 0.5, 'from': 3.2}], 'rotation': [{'fit': 10, 'from': -9}, {'fit': 10, 'from': 8}, 0], 'fov': {'fit': 8, 'from': 43}}, {'op': 'set', 'object': 'Box', 'position': [{'fit': 0.2, 'from': 0.15}, 0.2, {'fit': 0.2, 'from': 0.05}]}]"), lit, &error, &failedAt), qPrintable(error));
            std::vector<Match::Sight> sights;
            sights.push_back(sightOf(grainy(traced(thrown ? lit : unlit, {640, 480}, false, 8), 6)));
            Match::Fitter fitter(lit, 0, open, sights);
            Match::Values start;
            QVERIFY2(fitter.begin(&start, &error), qPrintable(error));
            Match::Part eyes = fitter.only({Match::Fitter::Eyes});
            eyes.shadows = eyes.farShadows = true, eyes.without = fitter.changing();
            // Real ones that aren't found yet, as from where it began, are no reason
            // to do without them where that gets no better.
            Match::Values with = start;
            fitter.settle(&with, eyes, 0.3, 1e9);
            Match::Values without = start;
            QCOMPARE(fitter.isBetterUnshadowed(&without, with, &eyes, 0.3, 1e9), !thrown);
            QCOMPARE(eyes.shadows, thrown);
            if (!thrown)
                QVERIFY2(fitter.finely(without, eyes).on > 0.85, qPrintable(QString::number(fitter.finely(without, eyes).on)));
        }
    }

    // One wrong step mustn't set it free of them: a pin pulls no less for being far off.
    void aFarPinPullsNoLess() {
        Match::OpenOps open;
        QString error;
        int failedAt = -1;
        QVERIFY2(open.read(list("[{'op': 'set', 'object': 'Box', 'position': [{'fit': 0.2}, 0.21, 0]}, {'op': 'pin', 'object': 'Box', 'point': [1, 1, 1], 'at': [300, 200]}]"), m_table, &error, &failedAt), qPrintable(error));
        std::vector<Match::Sight> sights;
        sights.push_back(sightOf(m_photo));
        Match::Fitter fitter(m_table, 0, open, sights);
        Match::Values start;
        QVERIFY2(fitter.begin(&start, &error), qPrintable(error));
        const auto pull = [&](double off) {
            std::vector<double> counts, weights;
            fitter.pinsAgainst({off, 0}, 100, &counts, &weights);
            return counts[0] * weights[0];
        };
        QCOMPARE(pull(m_photo.width() / 200.0), 0); // Nobody points to the pixel.
        QVERIFY(pull(60) > 0);
        QVERIFY2(pull(300) >= pull(60), qPrintable(QString("%1 %2").arg(pull(60)).arg(pull(300))));
    }

    // Somebody has seen where its corners are, so it isn't led to another thing that
    // has edges like its own.
    void pinsHoldWhatTheyLaid() {
        Backend scene;
        scene.startFrom(m_table);
        QVERIFY(apply(scene, "[{'op': 'set', 'object': 'Box', 'visible': false}]"));
        const QImage photo = traced(scene);
        // Pinned to where the box would stand, which the picture shows empty, beside the tin.
        const Outcome outcome = fitted(m_table, "[{'op': 'set', 'object': 'Box', 'position': [{'fit': [-1, 1.2], 'from': -0.1}, 0.21, {'fit': [-0.6, 0.6], 'from': 0.1}]},"
                                                "{'op': 'pin', 'object': 'Box', 'point': [-1, 1, 1], 'at': [152, 232]}, {'op': 'pin', 'object': 'Box', 'point': [1, 1, 1], 'at': [253, 227]}, {'op': 'pin', 'object': 'Box', 'point': [1, -1, 1], 'at': [255, 298]}]", photo);
        QVERIFY2(outcome.ok, outcome.error.toUtf8().constData());
        for (const Match::FittedPin &pin : outcome.fitted.pins)
            QVERIFY2(pin.off < 12, qPrintable(QString("%1 is %2 off").arg(pin.text).arg(pin.off)));
    }

    // The points of a path slide what is made of it along itself, which is no
    // move of its rim.
    void aBentPipeIsFound() {
        Backend scene;
        QVERIFY(apply(scene, "[{'op': 'add', 'kind': 'cube', 'name': 'Floor', 'position': [0, -0.05, 0], 'scale': [5, 0.1, 5], 'color': '#a09080'},"
                             "{'op': 'add', 'kind': 'cube', 'name': 'Block', 'position': [-0.9, 0.25, -0.3], 'scale': [0.5, 0.5, 0.5], 'color': '#40608a'},"
                             "{'op': 'sweep', 'name': 'Pipe', 'path': [[0, 0, 0], [0, 0.7, 0], [0.5, 0.9, 0.1], [0.9, 0.6, 0.2]], 'radius': 0.05, 'color': '#b04030'},"
                             "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [-50, 30, 0]},"
                             "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0.8, 1.4, 2.8], 'lookAt': [0, 0.35, 0], 'fov': 38}]"));
        // By the grain the picture happens to have, the first try comes to lie half on the pipe
        // and half on nothing, now a little more and now a little less of it.
        const QImage photos[] = {traced(scene), traced(scene, {640, 480}, false, 28)};
        QVERIFY(apply(scene, "[{'op': 'set', 'object': 'Camera', 'position': [1, 1.5, 2.6], 'lookAt': [0, 0.35, 0], 'fov': 41}]"));
        for (const QImage &photo : photos) {
            const Outcome outcome = fitted(scene, "[{'op': 'remove', 'object': 'Pipe'}, {'op': 'sweep', 'name': 'Pipe', 'path': [[0, 0, 0], [0, {'fit': [0.4, 0.9]}, 0],"
                                                  "[{'fit': [0.3, 0.7]}, {'fit': [0.7, 1.1], 'from': 0.8}, 0.1], [{'fit': [0.7, 1.1], 'from': 1}, {'fit': [0.4, 0.8], 'from': 0.7}, 0.2]],"
                                                  "'radius': {'fit': [0.03, 0.08]}, 'color': '#b04030'}, {'op': 'set', 'object': 'Camera', 'position': {'fit': 0.4}, 'lookAt': [0, {'fit': [0.1, 0.6]}, 0], 'fov': {'fit': 8}}]", photo);
            NEAR(outcome, "Pipe.path[1][1]", 0.7, 0.01);
            NEAR(outcome, "Pipe.path[2][0]", 0.5, 0.01);
            NEAR(outcome, "Pipe.path[2][1]", 0.9, 0.01);
        }
    }

    // The foot of a bottle turns from edge to edge, so no few of them run alike: it is
    // looked for as one.
    void aRoundFootIsFound() {
        const QByteArray rest = "[{'op': 'add', 'kind': 'cube', 'name': 'Floor', 'position': [0, -0.05, 0], 'scale': [6, 0.1, 6], 'color': '#a09080'},"
                                "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [-50, 30, 0], 'shadows': false},"
                                "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 1.6, 2.2], 'rotation': [-32, 0, 0], 'fov': 36},";
        const auto tin = [](double foot) { return QString("{'op': 'lathe', 'name': 'Tin', 'profile': [[0, %1], [0.2, %1], [0.2, 0.6], [0, 0.6]], 'segments': 64, 'color': '#3c7a8c'}]").arg(foot).toUtf8(); };
        Backend photo, scene;
        QVERIFY(apply(photo, rest + tin(0)) && apply(scene, rest + tin(0.06)));
        Match::Sight sight = sightOf(grainy(traced(photo, {640, 480}, false, 8), 6));
        Match::Shapes shapes;
        const Match::Scene made(PathTrace::SceneCopy::of(scene.objects(), scene.environment()), shapes);
        Match::View view;
        QString error;
        QVERIFY(sight.resolve(scene.objects(), made, &view, &error));
        const QVector<Match::Edge> edges = made.look(view, 0, 2, 60).edges;
        QVector<int> its;
        for (int i = 0; i < int(edges.size()); ++i)
            if (edges[i].kind == Match::Edge::Outline && scene.objects().at(edges[i].owner).name == "Tin")
                its << i;
        std::vector<Match::Pull> pulls(size_t(edges.size()));
        int feet = 0;
        for (Match::OwnSide &curve : Match::curvesOf(edges, Match::sidesOf(edges, its))) {
            double ny = 0;
            for (const int i : std::as_const(curve.places))
                ny += edges[i].ny / double(curve.places.size());
            if (ny < 0.7)
                continue;
            ++feet;
            Match::judgeSide(sight.picture, edges, 32, &pulls, &curve);
            QVERIFY(curve.led);
            // 0.06 of 480 pixels that are about 1.77 high there, seen from 32 degrees above.
            QVERIFY2(std::abs(curve.off - 14) < 3, qPrintable(QString::number(curve.off)));
        }
        QCOMPARE(feet, 1);
    }

    // A thin pole beside where it belongs, its left side on the picture's right one,
    // lies well as far as that side can tell. Its other side says it doesn't.
    void aPoleBesideItselfIsLaidOnIt() {
        const QByteArray rest = "[{'op': 'add', 'kind': 'cube', 'name': 'Floor', 'position': [0, -0.05, 0], 'scale': [6, 0.1, 6], 'color': '#a09080'},"
                                "{'op': 'add', 'kind': 'cube', 'name': 'Wall', 'position': [0, 1.2, -0.6], 'scale': [6, 2.6, 0.1], 'color': '#c4ccd4'},"
                                "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [-50, 30, 0], 'shadows': false},"
                                "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0.9, 3], 'rotation': [-5, 0, 0], 'fov': 36},";
        const auto pole = [](double x, double radius) { return QString("{'op': 'sweep', 'name': 'Pole', 'path': [[%1, 0.3, 0], [%1, 1.1, 0]], 'radius': %2, 'color': '#b04030'}]").arg(x).arg(radius).toUtf8(); };
        Backend photo, scene;
        QVERIFY(apply(photo, rest + pole(0, 0.03)) && apply(scene, rest + pole(0.05, 0.02)));
        Match::Sight sight = sightOf(grainy(traced(photo, {640, 480}, false, 8), 6));
        Match::Shapes shapes;
        const Match::Scene made(PathTrace::SceneCopy::of(scene.objects(), scene.environment()), shapes);
        Match::View view;
        QString error;
        QVERIFY(sight.resolve(scene.objects(), made, &view, &error));
        const QVector<Match::Edge> edges = made.look(view, 0, 1, 120).edges;
        const auto isPole = [&](int i) { return scene.objects().at(edges[i].owner).name == "Pole" && edges[i].kind == Match::Edge::Outline; };
        QVector<int> its;
        for (int i = 0; i < int(edges.size()); ++i)
            if (isPole(i) && std::abs(edges[i].nx) > 0.95f)
                its << i;
        QVERIFY(its.size() >= 20);
        // A pixel is 1.95 / 480 there: the picture's right side is under the left one, and 9.9 to the left of the right one.
        for (const bool slips : {false, true}) {
            std::vector<Match::Pull> pulls(size_t(edges.size()));
            for (const int i : std::as_const(its))
                pulls[size_t(i)] = {true, edges[i].nx < 0 ? 0.f : -9.9f, 0};
            QVector<Match::OwnSide> sides = Match::sidesOf(edges, its);
            QVector<Match::OwnSide *> all;
            for (Match::OwnSide &side : sides) {
                Match::judgeSide(sight.picture, edges, 0, &pulls, &side);
                all << &side;
            }
            const int slipped = Match::settleClaims(edges, all, &pulls, slips ? &sight.picture : nullptr, {edges[its.first()].owner});
            QCOMPARE(slipped, slips ? 1 : 0);
            if (slips)
                for (const int i : std::as_const(its))
                    QVERIFY2(!pulls[size_t(i)].found || std::abs(pulls[size_t(i)].at - (edges[i].nx < 0 ? 14.8f : -9.9f)) < 2, qPrintable(QString("%1 %2").arg(edges[i].nx).arg(pulls[size_t(i)].at)));
        }
        // And from there a fit gets to it, be the pole what it may.
        const Outcome outcome = fitted(scene, "[{'op': 'remove', 'object': 'Pole'}, {'op': 'sweep', 'name': 'Pole', 'path': [[{'fit': [-0.2, 0.2], 'from': 0.05}, 0.3, 0], [{'fit': [-0.2, 0.2], 'from': 0.05}, 1.1, 0]], 'radius': {'fit': [0.01, 0.05], 'from': 0.02}, 'color': '#b04030'}]", grainy(traced(photo, {640, 480}, false, 8), 6));
        NEAR(outcome, "Pole.path[0][0]", 0, 0.003);
        NEAR(outcome, "Pole.radius", 0.03, 0.002);
    }

    // The edge at a pipe's end is too short to say where it belongs, but its sides
    // are in the picture as far as the pipe goes and no farther.
    void anEndIsSoughtAlongItsSides() {
        const QByteArray rest = "{'op': 'add', 'kind': 'cube', 'name': 'Floor', 'position': [0, -0.05, 0], 'scale': [6, 0.1, 6], 'color': '#a09080'},"
                                "{'op': 'add', 'kind': 'cube', 'name': 'Wall', 'position': [0, 1.2, -0.6], 'scale': [6, 2.6, 0.1], 'color': '#c4ccd4'},"
                                "{'op': 'add', 'kind': 'cube', 'name': 'Shelf', 'position': [0, 1.14, -0.5], 'scale': [1.6, 0.03, 0.1], 'color': '#30343c'},"
                                "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [-50, 30, 0], 'shadows': false},"
                                "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0.9, 3], 'rotation': [-5, 0, 0], 'fov': 36}";
        const auto pipe = [](double top) { return QString(",{'op': 'sweep', 'name': 'Pipe', 'path': [[0.1, 0.3, 0], [0.1, %1, 0]], 'radius': 0.03, 'color': '#b04030'}").arg(top).toUtf8(); };
        // The pipe's upper end in the scene, sought in a picture of a pipe that goes up to `top`.
        std::map<double, QImage> photos;
        const auto sought = [&](double scene, double top, const QByteArray &more, int *count) {
            Backend made, photo;
            const bool good = apply(made, "[" + rest + pipe(scene) + more + "]") && apply(photo, "[" + rest + pipe(top) + "]");
            if (photos.count(top) == 0)
                photos[top] = grainy(traced(photo, {640, 480}, false, 8), 6);
            Match::Sight sight = sightOf(photos.at(top));
            Match::Shapes shapes;
            const Match::Scene copy(PathTrace::SceneCopy::of(made.objects(), made.environment()), shapes);
            Match::View view;
            QString error;
            *count = good && sight.resolve(made.objects(), copy, &view, &error) ? 0 : -1;
            double rays = 0;
            Match::EndPull pull;
            QSet<int> every;
            for (int row = 0; row < int(made.objects().size()); ++row)
                every.insert(row);
            for (const Match::Scene::End &end : copy.ends(view, 0, copy.look(view, 0, 2, 200), every, &rays))
                if (made.objects().at(end.row).name == "Pipe" && end.outY < -0.9)
                    ++*count, pull = Match::seekEnd(sight.picture, end, 60);
            return pull;
        };
        // 480 pixels are about 1.95 high where it stands. Where it reaches up to the
        // shelf, the shelf's edges go on past it.
        int count;
        for (const auto &[scene, top] : {std::pair{0.9, 0.9}, {0.9, 1.05}, {1.0, 1.05}, {1.04, 0.9}}) {
            const Match::EndPull pull = sought(scene, top, {}, &count);
            QCOMPARE(count, 1);
            QVERIFY2(pull.found && std::abs(pull.off - (top - scene) * 246) < 3, qPrintable(QString("from %1 to %2: %3 %4").arg(scene).arg(top).arg(pull.found).arg(pull.off)));
        }
        // One that isn't near isn't made up.
        QVERIFY(!sought(0.6, 1.05, {}, &count).found);
        QCOMPARE(count, 1);
        // What is hidden or cut off is no end.
        sought(0.9, 0.9, ",{'op': 'add', 'kind': 'cube', 'name': 'Card', 'position': [0.1, 0.9, 0.3], 'scale': [0.3, 0.2, 0.02]}", &count);
        QCOMPARE(count, 0);
        sought(2.4, 0.9, {}, &count);
        QCOMPARE(count, 0);
        // Nor is where it goes up into something: that is the other thing's edge.
        sought(0.9, 0.9, ",{'op': 'add', 'kind': 'cube', 'name': 'Seat', 'position': [0.1, 0.9, 0], 'scale': [0.5, 0.1, 0.061]}", &count);
        QCOMPARE(count, 0);
    }

    // Half as long again as it is, with nothing but its end to say so.
    void aPipesLengthIsFound() {
        const QByteArray rest = "[{'op': 'add', 'kind': 'cube', 'name': 'Floor', 'position': [0, -0.05, 0], 'scale': [6, 0.1, 6], 'color': '#a09080'},"
                                "{'op': 'add', 'kind': 'cube', 'name': 'Wall', 'position': [0, 1.2, -0.6], 'scale': [6, 2.6, 0.1], 'color': '#c4ccd4'},"
                                "{'op': 'add', 'kind': 'cube', 'name': 'Block', 'position': [-0.7, 0.25, 0], 'scale': [0.5, 0.5, 0.4], 'color': '#40608a'},"
                                "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [-50, 30, 0], 'shadows': false},"
                                "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0.9, 3], 'rotation': [-5, 0, 0], 'fov': 36},"
                                "{'op': 'sweep', 'name': 'Pipe', 'path': [[0.1, 0.5, 0], [0.5, 0.9, 0]], 'radius': 0.03, 'color': '#b04030'}]";
        Backend scene;
        QVERIFY(apply(scene, rest));
        const QImage photo = grainy(traced(scene, {640, 480}, false, 8), 6);
        const Outcome outcome = fitted(scene, "[{'op': 'remove', 'object': 'Pipe'}, {'op': 'sweep', 'name': 'Pipe', 'path': [[0.1, 0.5, 0], [{'fit': [0.2, 0.8], 'from': 0.7}, {'fit': [0.6, 1.2], 'from': 1.1}, 0]], 'radius': {'fit': [0.018, 0.051]}, 'color': '#b04030'}]", photo);
        NEAR(outcome, "Pipe.path[1][0]", 0.5, 0.01);
        NEAR(outcome, "Pipe.path[1][1]", 0.9, 0.01);
    }

    // On one processor a fit once came to rest some way off, where the picture
    // was the same but for its last figures. Where it begins mustn't matter then.
    void whereItBeginsMakesNoDifference() {
        Backend scene;
        scene.startFrom(m_table);
        QVERIFY(apply(scene, "[{'op': 'number', 'object': 'Tin', 'numbers': {'tall': 0.42}}, {'op': 'drive', 'object': 'Tin', 'drives': {'scale.y': 'tall', 'position.y': 'tall / 2 + 0.01'}}]"));
        for (const auto &[tall, move] : {std::pair{0.36, -0.12}, {0.41, 0.05}, {0.47, -0.08}, {0.5786, -0.0642}, {0.64, 0.09}}) {
            const QString ops = QString("[{'op': 'number', 'object': 'Tin', 'numbers': {'tall': {'fit': [0.3, 0.7], 'from': %1}}}, {'op': 'set', 'object': 'Box', 'move': [{'fit': 0.2, 'from': %2}, 0, 0]}]").arg(tall).arg(move);
            const Outcome outcome = fitted(scene, ops.toUtf8(), m_photo);
            QVERIFY2(outcome.ok && outcome.fitted.matches, outcome.text().constData());
            NEAR(outcome, "Tin.numbers.tall", 0.5, 0.002);
            NEAR(outcome, "Box.move[0]", 0, 0.002);
        }
    }

    // How each edge goes for a number is told without making the scene again. It
    // has to be what comes of making it again and looking where the edge went.
    void howEdgesGoIsToldAsItIsMade_data() {
        QTest::addColumn<QByteArray>("scene");
        QTest::addColumn<QByteArray>("ops");
        const QByteArray seen = "{'op': 'add', 'kind': 'cube', 'name': 'Floor', 'position': [0, -0.05, 0], 'scale': [8, 0.1, 8]},"
                                "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [-50, 35, 0]},"
                                "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0.9, 1.5, 3.0], 'rotation': [-20, 16, 0], 'fov': 40}]";
        QTest::newRow("a blend") << "[{'op': 'blend', 'name': 'Duck', 'position': [0, 0.4, 0], 'rotation': [0, 20, 0], 'scale': [1.1, 1, 0.9], 'soft': 0.08, 'detail': 0.015, 'parts': ["
                                    "{'name': 'body', 'ball': [0.5, 0.3, 0.32]}, {'name': 'neck', 'from': [0.3, 0.1, 0], 'to': [0.45, 0.5, 0.05], 'radius': [0.16, 0.1]},"
                                    "{'name': 'head', 'ball': 0.17, 'at': [0.5, 0.6, 0.06]}, {'name': 'tail', 'points': [[-0.4, 0.05, 0], [-0.7, 0.2, 0.05], [-0.8, 0.45, 0]], 'radius': [0.12, 0.08, 0.04]},"
                                    "{'name': 'perch', 'box': [0.3, 0.3, 0.3], 'at': [0, -0.25, 0.1], 'rotation': [0, 30, 0], 'soft': 0.02}, {'name': 'eye', 'ball': 0.1, 'at': [0.6, 0.65, 0.2], 'cut': true, 'soft': 0.03}]}," + seen
                                 << QByteArray("[{'op': 'blend', 'object': 'Duck', 'part': 'body', 'ball': {'fit': [0.1, 0.1, 0.1]}, 'at': {'fit': 0.1}},"
                                               "{'op': 'blend', 'object': 'Duck', 'part': 'neck', 'from': {'fit': 0.1}, 'to': {'fit': 0.1}, 'radius': [{'fit': 0.05}, {'fit': 0.05}], 'soft': {'fit': [0.02, 0.2]}},"
                                               "{'op': 'blend', 'object': 'Duck', 'part': 'head', 'ball': {'fit': [0.05, 0.05, 0.05]}, 'at': {'fit': 0.1}},"
                                               "{'op': 'blend', 'object': 'Duck', 'part': 'tail', 'points': [[-0.4, 0.05, 0], [{'fit': [-0.8, -0.6]}, {'fit': [0.1, 0.3]}, 0.05], [-0.8, 0.45, 0]]},"
                                               "{'op': 'blend', 'object': 'Duck', 'part': 'perch', 'box': {'fit': [0.1, 0.1, 0.1]}, 'at': {'fit': 0.1}, 'rotation': {'fit': 20}},"
                                               "{'op': 'blend', 'object': 'Duck', 'part': 'eye', 'ball': {'fit': [0.03, 0.03, 0.03]}, 'at': {'fit': 0.05}},"
                                               "{'op': 'set', 'object': 'Duck', 'position': {'fit': 0.2}, 'rotation': {'fit': 20}, 'scale': {'fit': [0.2, 0.2, 0.2]}},"
                                               "{'op': 'set', 'object': 'Sun', 'rotation': {'fit': 20}}, {'op': 'set', 'object': 'Camera', 'position': {'fit': 0.3}, 'rotation': {'fit': 5}, 'fov': {'fit': 5}}]");
        QTest::newRow("a lathe, a sweep and things that stand in others") << "[{'op': 'lathe', 'name': 'Vase', 'profile': [[0, 0], [0.3, 0.02], [0.42, 0.35], [0.2, 0.7], [0.27, 0.9]], 'position': [-0.5, 0.01, 0]},"
                                    "{'op': 'sweep', 'name': 'Pipe', 'path': [[0.2, 0.1, 0.2], [0.5, 0.6, 0.1], [1.0, 0.5, 0.3]], 'radius': 0.07},"
                                    "{'op': 'add', 'kind': 'sphere', 'name': 'Sunk', 'position': [0.7, 0.05, 0.6], 'scale': 0.5},"
                                    "{'op': 'add', 'kind': 'cube', 'name': 'Block', 'position': [0.3, 0.151, -0.7], 'rotation': [0, 30, 0], 'scale': [0.5, 0.3, 0.4]},"
                                    "{'op': 'modifier', 'object': 'Block', 'type': 'bevel', 'width': 0.04, 'segments': 3}," + seen
                                 << QByteArray("[{'op': 'set', 'object': 'Vase', 'position': {'fit': 0.2}, 'rotation': {'fit': 10}, 'scale': {'fit': [0.2, 0.2, 0.2]}},"
                                               "{'op': 'set', 'object': 'Sunk', 'position': {'fit': 0.1}, 'rotation': {'fit': 20}, 'scale': {'fit': [0.4, 0.6]}},"
                                               "{'op': 'set', 'object': 'Block', 'position': {'fit': 0.1}, 'rotation': {'fit': 20}, 'scale': {'fit': [0.1, 0.1, 0.1]}},"
                                               "{'op': 'modifier', 'object': 'Block', 'index': 0, 'width': {'fit': [0.01, 0.08]}},"
                                               "{'op': 'set', 'object': 'Pipe', 'position': {'fit': 0.2}}, {'op': 'set', 'object': 'Floor', 'position': {'fit': 0.05}, 'rotation': {'fit': 3}},"
                                               "{'op': 'set', 'object': 'Sun', 'rotation': {'fit': 20}}, {'op': 'set', 'object': 'Camera', 'position': {'fit': 0.3}, 'rotation': {'fit': 5}, 'fov': {'fit': 5}}]");
        QTest::newRow("what is made of points and what follows a number") << "[{'op': 'add', 'kind': 'cylinder', 'name': 'Post', 'position': [0.75, 0.26, -0.3], 'scale': [0.3, 0.5, 0.3]}, {'op': 'number', 'object': 'Post', 'numbers': {'tall': 0.5, 'lean': 5}},"
                                    "{'op': 'drive', 'object': 'Post', 'drives': {'scale.y': 'tall', 'position.y': 'tall / 2', 'rotation.z': 'lean'}}," + seen
                                 << QByteArray("[{'op': 'lathe', 'name': 'Jug', 'position': [-0.4, 0, 0.1], 'shading': 'smooth', 'profile': [[0, 0], [{'fit': [0.2, 0.4]}, 0], [{'fit': [0.3, 0.5]}, {'fit': [0.2, 0.3]}],"
                                               "[{'fit': [0.3, 0.5]}, {'fit': [0.5, 0.7]}], [{'fit': [0.1, 0.3]}, {'fit': [0.8, 0.9]}], [{'fit': [0.2, 0.4]}, {'fit': [0.95, 1.1]}]]},"
                                               "{'op': 'sweep', 'name': 'Hose', 'path': [[0.2, 0.1, 0.4], [{'fit': [0.4, 0.6]}, {'fit': [0.5, 0.7]}, {'fit': [0.2, 0.4]}], [1, 0.4, 0.5]], 'radius': {'fit': [0.04, 0.09]}},"
                                               "{'op': 'number', 'object': 'Post', 'numbers': {'tall': {'fit': 0.1}, 'lean': {'fit': 5}}}]");
    }
    void howEdgesGoIsToldAsItIsMade() {
        QFETCH(QByteArray, scene);
        QFETCH(QByteArray, ops);
        Backend backend;
        QVERIFY(apply(backend, scene));
        Match::OpenOps open;
        QString error;
        int failedAt = -1;
        QVERIFY2(open.read(list(ops), backend, &error, &failedAt), qPrintable(error));
        std::vector<Match::Sight> sights;
        sights.push_back(sightOf(traced(backend)));
        Match::Fitter fitter(backend, 0, open, sights);
        Match::Values start;
        QVERIFY2(fitter.begin(&start, &error), qPrintable(error));
        const Match::Try now = fitter.attempt(start);
        Match::Asked asked = fitter.ask(now, 0, 1, fitter.everything());
        std::fill(asked.trusted.begin(), asked.trusted.end(), 1);
        QVERIFY(asked.edges.size() > 200);
        const size_t n = start.size(), count = size_t(asked.edges.size());
        // How a lens bends is only open once it has been found to, and is told all the same.
        Match::Part all = fitter.everything();
        std::fill(all.open.begin(), all.open.end(), 1);
        const std::vector<float> told = fitter.slopes(now, start, asked, true, all);
        std::vector<float> made(told.size(), 0);
        fitter.madeSlopes(start, asked, true, std::vector<char>(n, 0), &made);
        QByteArray wrong;
        for (size_t k = 0; k < n; ++k) {
            const Match::OpenNumber &number = fitter.numbers()[qsizetype(k)];
            // Where it is made again an edge is found to some hundredths of a
            // pixel, more on a ball that turns, so what hardly moves can't be told
            // apart by that.
            const double tenth = (number.most - number.least) / 10;
            std::vector<double> sizes, off;
            for (size_t i = 0; i < count; ++i)
                if (made[i * n + k] != 0)
                    sizes.push_back(double(std::abs(made[i * n + k])) * tenth);
            const double size = std::max(1.25, sizes.empty() ? 0 : Match::middleOf(sizes, 0.7));
            for (size_t i = 0; i < count; ++i)
                if (made[i * n + k] != 0 || told[i * n + k] != 0)
                    off.push_back(double(std::abs(made[i * n + k] - told[i * n + k])) * tenth / size);
            if (off.empty())
                continue;
            const double middle = Match::middleOf(off, 0.5), most = Match::middleOf(off, 0.8);
            if (middle > 0.1 || most > 0.3)
                wrong += QString("%1: %2 %3 of %4 px; ").arg(number.name).arg(middle, 0, 'f', 3).arg(most, 0, 'f', 3).arg(size, 0, 'f', 1).toUtf8();
        }
        QVERIFY2(wrong.isEmpty(), wrong.constData());
    }

    // It ends when it has done what it may, with the best so far, and says so;
    // and since that is counted and not timed it is the same each time.
    void aFitEndsWhenItHasDoneItsShare() {
        Backend scene;
        scene.startFrom(m_table);
        QVERIFY(apply(scene, "[{'op': 'set', 'object': 'Box', 'move': [0.06, 0, 0.03]}, {'op': 'set', 'object': 'Ball', 'move': [-0.05, 0, 0.04]}]"));
        const QByteArray ops = "[{'op': 'set', 'object': 'Box', 'move': [{'fit': 0.2}, 0, {'fit': 0.2}]}, {'op': 'set', 'object': 'Ball', 'move': [{'fit': 0.2}, 0, {'fit': 0.2}]}]";
        const auto cut = [&](double effort) {
            Outcome outcome;
            std::vector<Match::Sight> sights;
            sights.push_back(sightOf(m_photo));
            outcome.ok = Match::fit(scene, 0, list(ops), sights, &outcome.fitted, &outcome.error, &outcome.failedAt, {}, effort);
            for (const Match::FittedNumber &number : std::as_const(outcome.fitted.numbers))
                outcome.numbers[number.name] = number;
            return outcome;
        };
        const Outcome whole = cut(1), some = cut(0.01), again = cut(0.01);
        QVERIFY2(whole.ok && some.ok && again.ok, some.text().constData());
        QVERIFY(!whole.fitted.early && !whole.text().contains("STOPPED EARLY"));
        QVERIFY2(some.fitted.early && some.text().contains("STOPPED EARLY"), some.text().constData());
        QVERIFY(some.fitted.rounds < whole.fitted.rounds);
        QVERIFY(some.fitted.foundAfter >= some.fitted.foundBefore);
        for (const auto &[name, number] : some.numbers)
            QCOMPARE(number.now, again.now(name));
    }

    // A form that covers what the picture shows, with few of its edges in place,
    // is told as that, not as one that matches and is not matched at once.
    void aFormIsToldAsTakingShape() {
        Match::Fitted fitted;
        fitted.matches = fitted.forming = fitted.better = true;
        fitted.covered = 0.96, fitted.foundAfter = 0.42, fitted.foundBefore = 0.25, fitted.byChance = 0.05;
        fitted.astray = fitted.doubtful = QStringList{"Duck"};
        fitted.numbers << Match::FittedNumber{"Duck.body.at.x", 0, 0.1, 0.01, Match::FittedNumber::Forming, {}};
        const QString text = Match::toText(fitted).join('\n');
        QVERIFY2(text.startsWith("TAKING SHAPE") && text.contains("96%") && text.contains("STILL OFF in places: Duck.") && text.contains("so far"), qPrintable(text));
        QVERIFY2(!text.contains("NOT MATCHED") && !text.contains("DOUBTFUL") && !text.contains("matches"), qPrintable(text));
        QCOMPARE(Match::toJson(fitted).value("forming").toBool(), true);
    }

    // What takes a while says meanwhile how it goes.
    void aFitSaysHowItGoes() {
        Match::OpenOps open;
        QString error;
        int failedAt = -1;
        QVERIFY2(open.read(list("[{'op': 'set', 'object': 'Box', 'move': [{'fit': 0.2}, 0, {'fit': 0.2}]}]"), m_table, &error, &failedAt), qPrintable(error));
        std::vector<Match::Sight> sights;
        sights.push_back(sightOf(m_photo));
        Match::Fitter fitter(m_table, 0, open, sights);
        QStringList lines;
        fitter.quiet = fitter.between = 0;
        fitter.tell = [&](const QString &line) { lines << line; };
        Match::Values values;
        QVERIFY2(fitter.begin(&values, &error), qPrintable(error));
        values[0] += 0.05;
        fitter.settle(&values, fitter.everything(), 0.1);
        QVERIFY(lines.size() > 2);
        QVERIFY2(lines.last().contains("fitting 2 numbers") && lines.last().contains("% of the edges in place"), qPrintable(lines.last()));
        fitter.quiet = 1000;
        const qsizetype said = lines.size();
        fitter.settle(&values, fitter.everything(), 0.1);
        QCOMPARE(lines.size(), said);
    }

    // Agents write the least of three and then the most of three, and may use
    // a number before the operation that opens it.
    void bothWaysToWriteThemAreRead() {
        const auto read = [&](const QByteArray &ops, Match::OpenOps *open) {
            QString error;
            int failedAt = -1;
            return open->read(list(ops), m_table, &error, &failedAt) ? QString() : error;
        };
        Match::OpenOps box;
        QCOMPARE(read("[{'op': 'set', 'object': 'Ball', 'position': {'fit': [[-1, 0, -2], [1, 0.5, 2]], 'from': [0.5, 0.25, 1]}}]", &box), QString());
        QCOMPARE(box.numbers().size(), 3);
        const double least[] = {-1, 0, -2}, most[] = {1, 0.5, 2}, from[] = {0.5, 0.25, 1};
        for (int axis = 0; axis < 3; ++axis) {
            QCOMPARE(box.numbers()[axis].least, least[axis]);
            QCOMPARE(box.numbers()[axis].most, most[axis]);
            QCOMPARE(box.numbers()[axis].start, from[axis]);
        }
        Match::OpenOps ahead;
        QCOMPARE(read("[{'op': 'set', 'object': 'Ball', 'position': [{'as': 'x', 'times': 2}, 0, 0]}, {'op': 'set', 'object': 'Box', 'position': [{'fit': [0, 1], 'name': 'x'}, 0, 0]}]", &ahead), QString());
        QCOMPARE(ahead.numbers().size(), 1);
        QCOMPARE(ahead.numbers()[0].op, 1);
        const QJsonArray with = ahead.with({0.25});
        QCOMPARE(with[0].toObject().value("position").toArray()[0].toDouble(), 0.5);
        QCOMPARE(with[1].toObject().value("position").toArray()[0].toDouble(), 0.25);
    }

    void theSameComesOutEachTime() {
        Backend scene;
        scene.startFrom(m_table);
        QVERIFY(apply(scene, "[{'op': 'set', 'object': 'Camera', 'move': [0.1, 0.05, 0]}, {'op': 'set', 'object': 'Ball', 'move': [0.05, 0, 0]}]"));
        const QByteArray ops = "[{'op': 'set', 'object': 'Camera', 'position': {'fit': 0.3}}, {'op': 'set', 'object': 'Ball', 'position': {'fit': [0.2, 0, 0.2]}}]";
        const QJsonObject once = Match::toJson(fitted(scene, ops, m_photo).fitted), again = Match::toJson(fitted(scene, ops, m_photo).fitted);
        QVERIFY(once.value("matches").toBool());
        QCOMPARE(QJsonDocument(again).toJson(), QJsonDocument(once).toJson());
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

    void whatIsWrittenWrongIsSaid_data() {
        QTest::addColumn<QByteArray>("ops");
        QTest::addColumn<QString>("why");
        QTest::addColumn<int>("at");
        QTest::newRow("nothing open") << QByteArray("[{'op': 'set', 'object': 'Box', 'position': [0, 1, 0]}]") << "no open number" << -1;
        QTest::newRow("no such object") << QByteArray("[{'op': 'set', 'object': 'Bax', 'position': {'fit': 1}}]") << "Bax" << 0;
        QTest::newRow("the wrong way round") << QByteArray("[{'op': 'set', 'object': 'Camera', 'fov': {'fit': [50, 30]}}]") << "put the least first" << 0;
        QTest::newRow("no such field") << QByteArray("[{'op': 'set', 'object': 'Camera', 'fov': {'fit': 5, 'to': 3}}]") << "\"to\"" << 0;
        QTest::newRow("as nothing") << QByteArray("[{'op': 'set', 'object': 'Ball', 'position': [{'as': 'x'}, 0, 0]}]") << "has that name" << 0;
        QTest::newRow("whole steps") << QByteArray("[{'op': 'set', 'object': 'Ball', 'scaleBy': {'fit': 0.1}}, {'op': 'add', 'kind': 'sphere', 'segments': {'fit': [8, 20]}}]") << "" << 1;
        QTest::newRow("a pin on no part") << QByteArray("[{'op': 'set', 'object': 'Ball', 'scaleBy': {'fit': 0.1}}, {'op': 'pin', 'object': 'Ball', 'part': 'neck', 'at': [1, 2]}]") << "part" << 1;
        QTest::newRow("a pin on nothing") << QByteArray("[{'op': 'set', 'object': 'Ball', 'scaleBy': {'fit': 0.1}}, {'op': 'pin', 'object': 'Ball', 'at': [1, 2]}]") << "\"point\"" << 1;
    }
    void whatIsWrittenWrongIsSaid() {
        QFETCH(QByteArray, ops);
        QFETCH(QString, why);
        QFETCH(int, at);
        const Outcome outcome = fitted(m_table, ops, m_photo);
        QVERIFY(!outcome.ok);
        QVERIFY2(outcome.error.contains(why), qPrintable(outcome.error));
        QCOMPARE(outcome.failedAt, at);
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
                                             {QStringList{"table.omablend", "photo.png", "--camera", "Box"}, "no camera"}, {QStringList{"table.omablend", "photo.png", "--dry-run"}, "goes with --fit"}, {QStringList{"table.omablend", "photo.png", "--effort", "2"}, "goes with --fit"},
                                             {QStringList{"table.omablend", "photo.png", "--fit", "-", "--effort", "much"}, "--effort is how many times"},
                                             {QStringList{"table.omablend", "--view", "photo.png"}, "--view takes"}, {QStringList{"table.omablend", "--view", "photo.png=front"}, "height="}}) {
            run(arguments, &code, &errors);
            QCOMPARE(code, 1);
            QVERIFY2(errors.contains(why), errors.constData());
        }
    }

    void outputsKeepTheSceneAndPicturesIntact() {
        QVERIFY(QFile::link(at("table.omablend"), at("scene.png")));
        QVERIFY(QFile::link(at("photo.png"), at("alias.png")));
        QVERIFY(QFile::link(at("new.png"), at("future.png")));
        QFile ops(at("fit.json"));
        QVERIFY(ops.open(QIODevice::WriteOnly));
        QCOMPARE(ops.write("[]"), 2);
        ops.close();
        const auto bytes = [&](const QString &name) {
            QFile file(at(name));
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        const QByteArray scene = bytes("table.omablend"), photo = bytes("photo.png");
        const QStringList compare{"table.omablend", "photo.png", "--json"};
        const QStringList fit = compare + QStringList{"--fit", "fit.json"};
        for (const auto &[args, why] : {
                 std::pair{compare + QStringList{"--out", "scene.png"}, "over the scene"},
                 {compare + QStringList{"--out", "./photo.png"}, "over the picture"},
                 {QStringList{"table.omablend", "--view", "photo.png=Camera", "--out", "alias.png", "--json"}, "over the picture"},
                 {fit + QStringList{"--dry-run", "--ops-out", "table.omablend"}, "over the scene"},
                 {fit + QStringList{"--ops-out", "alias.png"}, "over the picture"},
                 {fit + QStringList{"--ops-out", "fit.json"}, "over the operations"},
                 {fit + QStringList{"--save-as", "photo.png"}, "over the picture"},
                 {fit + QStringList{"--save-as", ""}, "--save-as"},
                 {fit + QStringList{"--save-as", "new.png", "--out", "./new.png"}, "different files"},
                 {fit + QStringList{"--save-as", "new.png", "--out", "future.png"}, "different files"},
                 {fit + QStringList{"--save-as", "new.png", "--ops-out", "./new.png"}, "different files"},
                 {fit + QStringList{"--out", "new.png", "--ops-out", "./new.png"}, "different files"}}) {
            int code = -1;
            QByteArray errors;
            const QJsonObject result = run(args, &code, &errors);
            QCOMPARE(code, 1);
            QVERIFY2(errors.contains(why), errors.constData());
            QVERIFY(!result.value("ok").toBool(true));
            QVERIFY(result.value("error").toString().contains(why));
        }
        QCOMPARE(bytes("table.omablend"), scene);
        QCOMPARE(bytes("photo.png"), photo);
        QCOMPARE(bytes("fit.json"), QByteArray("[]"));
        QVERIFY(!QFile::exists(at("new.png")));
    }

    // It is saved as edit saves; and a picture of something else changes nothing.
    void theCommandFits() {
        Backend moved;
        moved.startFrom(m_table);
        QVERIFY(apply(moved, "[{'op': 'set', 'object': 'Tin', 'move': [0.08, 0, 0]}]"));
        QVERIFY(moved.saveAs(at("moved.omablend")));
        const auto bytes = [&](const char *name) {
            QFile file(at(name));
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        const QByteArray before = bytes("moved.omablend"), ops = "[{\"op\": \"set\", \"object\": \"Tin\", \"position\": {\"fit\": [0.2, 0, 0]}}]";
        const auto tin = [&](const char *name) {
            Backend scene;
            if (scene.open(at(name)))
                for (const SceneObject &object : scene.objects())
                    if (object.name == "Tin")
                        return double(object.position.x());
            return double(NAN);
        };
        int code = -1;
        QJsonObject result = run({"moved.omablend", "photo.png", "--fit", "-", "--json", "--dry-run", "--ops-out", "found.json"}, &code, nullptr, ops);
        QCOMPARE(code, 0);
        QVERIFY(result.value("ok").toBool() && !result.value("written").toBool());
        QCOMPARE(bytes("moved.omablend"), before);
        QVERIFY(QJsonDocument::fromJson(bytes("found.json")).array().at(0).toObject().value("position").isArray());

        result = run({"moved.omablend", "photo.png", "--fit", "-", "--json", "--save-as", "other.omablend"}, &code, nullptr, ops);
        QCOMPARE(code, 0);
        QVERIFY(result.value("written").toBool());
        QCOMPARE(bytes("moved.omablend"), before);
        QVERIFY(std::abs(tin("other.omablend") - 0.75) < 0.004);

        result = run({"moved.omablend", "photo.png", "--fit", "-", "--json"}, &code, nullptr, ops);
        QCOMPARE(code, 0);
        QVERIFY(std::abs(tin("moved.omablend") - 0.75) < 0.004);

        // Another scene's picture.
        Backend other;
        QVERIFY(apply(other, "[{'op': 'add', 'kind': 'cube', 'name': 'Ground', 'position': [0, -0.5, 0], 'scale': [20, 1, 20], 'color': '#556644'},"
                             "{'op': 'add', 'kind': 'cone', 'name': 'Tent', 'position': [-1, 1, 0], 'scale': [2, 2, 2], 'color': '#cc7722'},"
                             "{'op': 'add', 'kind': 'torus', 'name': 'Tyre', 'position': [1.4, 0.4, 0.8], 'color': '#222222'},"
                             "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [-30, -50, 0]},"
                             "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [2, 3, 6], 'lookAt': [0, 0.5, 0], 'fov': 45}]"));
        QVERIFY(traced(other).save(at("other.png")));
        const QByteArray kept = bytes("moved.omablend");
        QByteArray errors;
        result = run({"moved.omablend", "other.png", "--fit", "-", "--json"}, &code, &errors, ops);
        QCOMPARE(code, 1);
        QVERIFY(!result.value("ok").toBool() && !result.value("matches").toBool() && !result.value("written").toBool());
        QVERIFY2(errors.contains("Nothing was written"), errors.constData());
        for (const QJsonValue &number : result.value("numbers").toArray())
            QCOMPARE(number.toObject().value("state").toString(), "not in the picture");
        QCOMPARE(bytes("moved.omablend"), kept);
    }
};
QTEST_MAIN(MatchTests)
#include "match_tests.moc"
