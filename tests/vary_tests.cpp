// Materials that vary by formulas (vary.h): that the short steps come to what the
// formulas say, what is refused and warned of, that it is kept wherever a scene
// is, and that the quick and the traced render show the same.

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>

#include "backend.h"
#include "describeparts.h"
#include "gpu.h"
#include "materialparts.h"
#include "modifiers.h"
#include "pathtrace.h"
#include "scenefile.h"
#include "sceneops.h"
#include "vary.h"
#include "varynoise.h"

namespace {
QJsonArray list(const QString &text) {
    QJsonParseError bad;
    const QJsonDocument document = QJsonDocument::fromJson(QString(text).replace('\'', '"').toUtf8(), &bad);
    if (!document.isArray())
        qFatal("Bad test JSON: %s in %s", qPrintable(bad.errorString()), qPrintable(text));
    return document.array();
}
QString tried(Backend &backend, const QString &text) {
    QJsonArray results;
    QString why;
    int failedAt = -1;
    return applyOps(backend, list(text), &results, &why, &failedAt) ? QString() : why;
}

// A formula by chance, `deep` at most.
QString some(QRandomGenerator &chance, int deep) {
    const auto pick = [&](const QStringList &from) { return from[chance.bounded(from.size())]; };
    if (deep <= 0 || chance.bounded(5) == 0)
        return chance.bounded(3) ? pick({"x", "y", "z", "height", "up", "object", "wear"})
                                 : pick({"0", "1", "0.5", "-2", "3", "8", "1e20", "-1e20", "1e-30", "0.25", "360"});
    const auto more = [&] { return some(chance, deep - 1); };
    switch (chance.bounded(7)) {
    case 0:
    case 1: return '(' + more() + ' ' + pick({"+", "-", "*", "/", "%"}) + ' ' + more() + ')';
    case 2: return '(' + more() + ' ' + pick({"<", "<=", ">", ">=", "==", "!=", "and", "or"}) + ' ' + more() + ')';
    case 3: return pick({"sin", "cos", "tan", "asin", "acos", "atan", "sqrt", "abs", "sign", "floor", "ceil", "round", "exp", "log", "random", "noise"}) + '(' + more() + ')';
    case 4: return pick({"min", "max", "atan", "random", "noise"}) + '(' + more() + ", " + more() + ')';
    case 5: return pick({"clamp", "mix", "smooth", "if", "noise", "random"}) + '(' + more() + ", " + more() + ", " + more() + ')';
    default: return chance.bounded(2) ? "noise(x*" + pick({"2", "8", "0.3"}) + ", y*8, z*8)" : "(-" + more() + ")^" + pick({"2", "0.5", "-1", "3"});
    }
}
const QStringList names{"x", "y", "z", "height", "up", "object", "wear"};
int inputOf(const QString &name) { return name == "wear" ? int(vary::firstPainted) : int(varyNames().indexOf(name)); }
} // namespace

class VaryTests : public QObject {
    Q_OBJECT

private slots:
    // One formula in two ways: its steps by the machine every render has, in
    // small numbers, and itself, in large ones.
    void stepsSayWhatTheFormulaDoes() {
        QRandomGenerator chance(20261226);
        int made = 0, compared = 0, without = 0, held = 0, lost = 0;
        for (int n = 0; n < 6000; ++n) {
            const QString text = some(chance, 1 + n % 4);
            Formula formula;
            QString why;
            QVERIFY2(Formula::read(text, &formula, &why), qPrintable(text + ": " + why));
            QVector<int> inputs;
            for (const QString &name : formula.names())
                inputs << inputOf(name);
            QVector<vary::Step> steps;
            if (!vary::addSteps(formula, inputs, &steps)) {
                ++held;
                continue;
            }
            ++made;
            for (int spot = 0; spot < 12; ++spot) {
                vary::Inputs at{};
                for (int i = 0; i < 3; ++i)
                    at[size_t(i)].v = spot == 0 ? 0 : float(chance.bounded(6.0) - 3);
                at[vary::Height].v = spot == 1 ? 0 : float(chance.bounded(1.0));
                at[vary::Up].v = spot == 2 ? 1 : float(chance.bounded(2.0) - 1);
                at[vary::Object].v = float(chance.bounded(1 << 9));
                at[vary::firstPainted].v = spot == 3 ? 0 : float(chance.bounded(1.0));
                const auto value = [&](double by, bool *missing) {
                    QVector<double> values;
                    for (int input : std::as_const(inputs))
                        values << double(at[size_t(input)].v) * (1 + by) + by;
                    return formula.materialValue(values.constData(), missing);
                };
                bool none = false, gone = false;
                const double wanted = value(0, &none);
                QVERIFY2(std::isfinite(wanted) && std::abs(wanted) <= vary::most, qPrintable(text));
                const vary::Changing got = vary::number(steps, at, &gone);
                QVERIFY2(std::isfinite(got.v) && std::isfinite(got.s) && std::isfinite(got.t) && std::abs(got.v) <= float(vary::most), qPrintable(text));
                // Where a hair's breadth makes another number of it, small and
                // large numbers may well disagree.
                const double loose = 2e-3 * std::max(1.0, std::abs(wanted));
                bool other = false;
                double shift = 0;
                for (double by : {1e-6, -1e-6, 1e-5, -1e-5}) {
                    bool there = false;
                    shift = std::max(shift, std::abs(value(by, &there) - wanted));
                    other = other || there != none;
                }
                if (shift > loose / 4 || other)
                    continue;
                ++compared;
                without += none;
                // Small numbers lose what is beside a huge one, so a few of those with
                // both come out otherwise, as "1e15 + z - 1e15" does.
                if (std::abs(got.v - wanted) > loose && text.contains("1e20")) {
                    ++lost;
                    continue;
                }
                QVERIFY2(std::abs(got.v - wanted) <= loose, qPrintable(QString("%1 is %2 and not %3").arg(text).arg(got.v).arg(wanted)));
            }
        }
        qInfo("%d formulas, %d places compared, %d of them with no number, %d formulas that hold too much, %d places lost beside huge numbers", made, compared, without, held, lost);
        QVERIFY(lost < compared / 200);
        QVERIFY(made > 5000 && compared > 30000 && without > 1000);
    }

    // A sum of noises is a step each, as each step takes the graphics card time.
    void takesFewSteps() {
        const auto stepsOf = [](const QString &text) {
            Formula formula;
            QString why;
            QVector<vary::Step> steps;
            QVector<int> inputs;
            if (Formula::read(text, &formula, &why))
                for (const QString &name : formula.names())
                    inputs << inputOf(name);
            vary::addSteps(formula, inputs, &steps);
            return steps.size();
        };
        QCOMPARE(stepsOf("noise(x*2, y*2, z*2) + 0.5 * noise(x*4, y*4, z*4) + 0.25 * noise(x*8, y*8, z*8)"), 3);
        QCOMPARE(stepsOf("smooth(0.5, 0.8, up + 0.2 * noise(x*8, y*8, z*8))"), 3);
        QCOMPARE(stepsOf("0.5"), 1);
    }

    // The slopes that bumps are made of, against the difference of two places.
    void slopesAreRight() {
        for (const char *text : {"noise(x*3, y*2, z*5)", "noise(x + 2*y, z, 1) * x", "smooth(0.2, 0.9, height)", "sin(x*90) * y / (z + 5)", "sqrt(x*x + y*y)", "x^2 * 0.5 - y^3",
                                 "noise(noise(x*2) + y, z)", "mix(x, y, height)", "atan(x, y)", "exp(-x*x)", "max(x, 0.3*y)", "x % 0.7"}) {
            Formula formula;
            QString why;
            QVERIFY2(Formula::read(text, &formula, &why), qPrintable(why));
            QVector<int> inputs;
            for (const QString &name : formula.names())
                inputs << inputOf(name);
            QVector<vary::Step> steps;
            QVERIFY(vary::addSteps(formula, inputs, &steps));
            for (int spot = 0; spot < 20; ++spot) {
                vary::Inputs at{};
                const float base[4] = {0.31f + 0.13f * spot, 1.27f - 0.11f * spot, 0.83f + 0.07f * spot, 0.03f * spot + 0.21f};
                const float way[4] = {0.7f, -0.4f, 0.5f, 0.2f};
                for (int i = 0; i < 4; ++i)
                    at[size_t(i)] = {base[i], way[i], -way[3 - i]};
                const vary::Changing got = vary::number(steps, at);
                const auto along = [&](double by, bool second) {
                    QVector<double> values;
                    for (int input : std::as_const(inputs))
                        values << double(at[size_t(input)].v) + by * double(second ? at[size_t(input)].t : at[size_t(input)].s);
                    return formula.materialValue(values.constData());
                };
                constexpr double h = 1e-3;
                for (bool second : {false, true}) {
                    const double wanted = (along(h, second) - along(-h, second)) / (2 * h), near = (along(h, second) - along(0, second)) / h;
                    if (std::abs(wanted - near) > 0.05 * std::max(1.0, std::abs(wanted)))
                        continue; // A corner.
                    QVERIFY2(std::abs((second ? got.t : got.s) - wanted) < 0.03 * std::max(1.0, std::abs(wanted)),
                             qPrintable(QString("%1: %2 and not %3").arg(text).arg(second ? got.t : got.s).arg(wanted)));
                }
            }
        }
    }

    void refusesWhatIsWrong_data() {
        QTest::addColumn<QString>("vary");
        QTest::addColumn<QString>("said");
        const QVector<QPair<QString, QString>> all{
            {"[{'color': 'red'}]", "vary[0].color: must be a colour"},
            {"[{'where': 'up'}]", "changes nothing"},
            {"[{'wher': 'up', 'color': '#ffffff'}]", "\"where\""},
            {"[{'color': '#ffffff'}, {'where': 'up +', 'color': '#ffffff'}]", "vary[1].where"},
            {"[{'ramp': [[0, '#ffffff']]}]", "\"along\""},
            {"[{'along': 'x', 'color': '#ffffff'}]", "there is none"},
            {"[{'along': 'x', 'ramp': [[1, '#ffffff'], [0, '#000000']]}]", "rising order"},
            {"[{'color': '#ffffff', 'along': 'x', 'ramp': [[0, '#ffffff']]}]", "not both"},
            {"[{'roughness': 1.5}]", "from 0 to 1"},
            {"[{'color': '#ffffff'},{'color': '#ffffff'},{'color': '#ffffff'},{'color': '#ffffff'},{'color': '#ffffff'},{'color': '#ffffff'},{'color': '#ffffff'},{'color': '#ffffff'},"
             "{'color': '#ffffff'}]",
             "the most is 8"},
            {"[{'roughness': 'a1+a2+a3+a4+a5+a6+a7+a8+a9'}]", "8 painted numbers"},
            {QString("[{'roughness': '%1'}]").arg(QString("noise(x*3,y,z)+").repeated(60) + "1"), "fewer noises"},
            {"'mossy'", "a list of layers"}};
        int n = 0;
        for (const auto &[vary, said] : all)
            QTest::addRow("%d", n++) << vary << said;
    }
    void refusesWhatIsWrong() {
        QFETCH(QString, vary);
        QFETCH(QString, said);
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A'}]"), QString());
        const QString why = tried(backend, QString("[{'op': 'set', 'object': 'A', 'vary': %1}]").arg(vary));
        QVERIFY2(why.contains(said), qPrintable(why));
        QVERIFY(!backend.objects().last().material.vary.isSet());
    }

    void isKeptWithTheMaterial() {
        QTemporaryDir folder;
        const QString path = folder.filePath("a.omablend");
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'vary': [{'where': 'up', 'color': '#ffffff', 'bump': 0.01}]},"
                                " {'op': 'paint', 'object': 'A', 'material': 'Top', 'faces': 'top', 'vary': [{'roughness': 'height'}]},"
                                " {'op': 'duplicate', 'object': 'A', 'name': 'B'}]"),
                 QString());
        const auto named = [&](const Backend &scene, const QString &name) {
            for (const SceneObject &object : scene.objects())
                if (object.name == name)
                    return object;
            return SceneObject();
        };
        QCOMPARE(named(backend, "A").material.vary.made().layers, 1);
        QVERIFY(named(backend, "A").material.vary.made().bumps);
        QCOMPARE(named(backend, "B").material, named(backend, "A").material);
        QCOMPARE(named(backend, "A").parts.first().material.vary.json(), list("[{'roughness': 'height'}]"));
        QVERIFY(backend.saveAs(path));
        Backend again;
        QVERIFY(again.open(path));
        QCOMPARE(named(again, "A").material, named(backend, "A").material);
        QCOMPARE(named(again, "A").parts, named(backend, "A").parts);
        QCOMPARE(tried(again, "[{'op': 'set', 'object': 'A', 'vary': null}]"), QString());
        QVERIFY(!named(again, "A").material.vary.isSet());
        again.undo();
        QVERIFY(named(again, "A").material.vary.isSet());
        // Nothing else has a word of it.
        QVERIFY(tried(again, "[{'op': 'add', 'kind': 'sun', 'name': 'S', 'vary': [{'color': '#ffffff'}]}]").contains("vary"));
    }

    void warnsOfWhatDoesNothing() {
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'vary': [{'where': 'up - 1', 'color': '#ffffff'}, {'where': 'up', 'color': '#000000'},"
                                " {'roughness': 'heigth + 1/(x*0)'}, {'color': {'attribute': 'tint'}}]}]"),
                 QString());
        const QString said = varyFaults(backend.objects().last()).join('\n');
        QVERIFY2(said.contains("vary[0] is hardly to be seen") && !said.contains("vary[1] is"), qPrintable(said));
        QVERIFY2(said.contains("\"heigth\"") && said.contains("height"), qPrintable(said));
        QVERIFY2(said.contains("painted as \"tint\"") && said.contains("divides by zero"), qPrintable(said));
        QCOMPARE(tried(backend, "[{'op': 'set', 'object': 'A', 'vary': [{'where': 'up', 'color': '#ffffff'}]}]"), QString());
        QCOMPARE(varyFaults(backend.objects().last()), QStringList());
    }

    // Noise isn't the same in a recipe and in a material, which is told where both are.
    void tellsNoiseApart() {
        const auto notes = [&](const QString &more) {
            Backend backend;
            const QString wrong = tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', " + more + "}]");
            if (!wrong.isEmpty())
                return wrong;
            return QString::fromUtf8(QJsonDocument(describing::modifiersJson(backend.objects(), backend.objects().last())).toJson()).contains("other numbers here") ? QString("told") : QString("quiet");
        };
        const QString bumpy = "'modifiers': [{'type': 'recipe', 'recipe': {'name': 'Bumpy', 'nodes': {'all': {'node': 'move', 'of': 'base', 'by': [0, '0.1 * noise(1.3, 2.4)', 0]}}, 'result': 'all'}}]";
        QCOMPARE(notes(bumpy + ", 'vary': [{'roughness': 'noise(x, y, z)'}]"), QString("told"));
        QCOMPARE(notes(bumpy + ", 'vary': [{'roughness': 'up'}]"), QString("quiet"));
        QCOMPARE(notes("'vary': [{'roughness': 'noise(x, y, z)'}]"), QString("quiet"));
    }

    // It goes by the object as it is without its animation.
    void staysInPlace() {
        SceneObject rock;
        rock.rotation = {0, 0, 90};
        rock.scale = {2, 3, 4};
        const VaryStance lying = VaryStance::of(rock, {});
        QVERIFY((lying.up - QVector3D(1, 0, 0)).length() < 1e-5f);
        SceneObject tumbling = rock;
        tumbling.rested = true, tumbling.restRotation = rock.rotation, tumbling.restScale = rock.scale;
        tumbling.rotation = {40, 10, 200}, tumbling.scale = {1, 1, 1};
        QVERIFY(VaryStance::of(tumbling, {}) == lying);
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'rotation': [0, 0, 90], 'vary': [{'where': 'up', 'color': '#ffffff'}]},"
                                " {'op': 'key', 'object': 'A', 'channel': 'rotation', 'keys': [{'frame': 1, 'value': [0, 0, 90]}, {'frame': 20, 'value': [0, 0, 180]}]}]"),
                 QString());
        for (int frame : {1, 12, 20}) {
            backend.setCurrentFrame(frame);
            QVERIFY((VaryStance::of(backend.objects().last()).up - QVector3D(1, 0, 0)).length() < 1e-4f);
        }
    }

    // No other program knows the formulas, which every kind of file says.
    void exportsSayItIsLeftOut() {
        QTemporaryDir folder;
        const QString path = folder.filePath("a.omablend");
        Backend backend;
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Mossy', 'vary': [{'where': 'up', 'color': '#ffffff'}]}, {'op': 'add', 'kind': 'cube', 'name': 'Even'}]"), QString());
        QVERIFY(backend.saveAs(path));
        for (const char *kind : {"glb", "usda", "usdz", "obj", "stl"}) {
            QProcess run;
            run.start(OMABLEND, {"export", path, folder.filePath(QString("a.") + kind), "--json"});
            QVERIFY(run.waitForFinished(60000));
            QCOMPARE(run.exitCode(), 0);
            QString said;
            for (const QJsonValue &one : QJsonDocument::fromJson(run.readAllStandardOutput()).object()["leftOut"].toArray())
                said += one.toString() + '\n';
            QVERIFY2(said.contains("varies by formulas") && said.contains("\"Mossy\"") && !said.contains("\"Even\""), qPrintable(kind + (": " + said)));
        }
    }

    // What varies has a shader of its own, which has to draw all else as the one for
    // plain things does: its glow and the halo, its glass, varnish and metal.
    void looksTheSameWhenNothingVaries() {
        QTemporaryDir folder;
        const auto drawn = [&](const QString &how, const QString &vary) {
            Backend backend;
            const QString path = folder.filePath(vary.isEmpty() ? "plain.omablend" : "varied.omablend"), picture = path + how + ".png";
            const QString wrong = tried(backend, QString("[{'op': 'add', 'kind': 'sphere', 'name': 'Metal', 'position': [-2.4, 0.5, 0], 'metallic': 1, 'roughness': 0.3%1},"
                                                         " {'op': 'add', 'kind': 'sphere', 'name': 'Coat', 'position': [-1.2, 0.5, 0], 'clearcoat': 1, 'roughness': 0.6, 'color': '#a02020'%1},"
                                                         " {'op': 'add', 'kind': 'cube', 'name': 'Glass', 'position': [0, 0.5, 0], 'transmission': 0.9, 'roughness': 0.1%1},"
                                                         " {'op': 'add', 'kind': 'cube', 'name': 'Behind', 'position': [0.2, 0.5, -1.4], 'color': '#20a040'%1},"
                                                         " {'op': 'add', 'kind': 'cube', 'name': 'Lamp', 'position': [1.5, 0.5, 0], 'emission': 2, 'color': '#ffa040'%1},"
                                                         " {'op': 'add', 'kind': 'camera', 'name': 'Eye', 'position': [0, 1.5, 5], 'lookAt': [0, 0.5, 0]},"
                                                         " {'op': 'add', 'kind': 'sun', 'name': 'S', 'rotation': [-50, 30, 0], 'strength': 1}]").arg(vary));
            if (!wrong.isEmpty() || !backend.saveAs(path))
                qWarning("%s", qPrintable(wrong));
            QProcess run;
            run.start(OMABLEND, QStringList{how, path, picture} + (how == "render" ? QStringList{"--size", "320x180"} : QStringList()));
            run.waitForFinished(120000);
            return QImage(picture).convertToFormat(QImage::Format_RGB32);
        };
        for (const char *how : {"render", "look"}) {
            const QImage plain = drawn(how, {}), varied = drawn(how, ", 'vary': [{'where': '0', 'roughness': 0.5}]");
            if (plain.isNull())
                SKIP_WITHOUT_GPU("There is no GPU renderer here.");
            QCOMPARE(varied.size(), plain.size());
            int apart = 0;
            for (int y = 0; y < plain.height(); ++y)
                for (int x = 0; x < plain.width(); ++x) {
                    const QRgb a = plain.pixel(x, y), b = varied.pixel(x, y);
                    apart = std::max({apart, std::abs(qRed(a) - qRed(b)), std::abs(qGreen(a) - qGreen(b)), std::abs(qBlue(a) - qBlue(b))});
                }
            QVERIFY2(apart <= 6, qPrintable(QString("%1: %2").arg(how).arg(apart)));
        }
    }

    // The same picture by following light and by the graphics card, of things that
    // vary in every way there is, one of them bent and one with a part.
    void quickAndTracedAgree() {
        QTemporaryDir folder;
        const QString path = folder.filePath("a.omablend");
        Backend backend;
        QCOMPARE(tried(backend,
                       "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'position': [-1.3, 0.5, 0], 'scale': [1, 1, 1], 'vary': [{'where': 'smooth(-0.3, 0.3, noise(x*3, y*3, z*3))', 'color': '#c03010'}]},"
                       " {'op': 'add', 'kind': 'cube', 'name': 'B', 'position': [0, 0.6, 0], 'rotation': [0, 0, 20], 'scale': [1, 1.2, 1], 'vary': [{'along': 'height', 'ramp': [[0, '#103080'], [1, '#f0e080']]},"
                       "  {'where': 'up > 0.5', 'color': '#ffffff'}]},"
                       " {'op': 'add', 'kind': 'sphere', 'name': 'C', 'position': [1.4, 0.5, 0], 'vary': [{'where': 'x * 4 % 1 < 0.5', 'color': '#208040'}, {'bump': '0.03 * noise(x*6, y*6, z*6)'}]},"
                       " {'op': 'add', 'kind': 'camera', 'name': 'Eye', 'position': [0, 2, 5], 'lookAt': [0, 0.5, 0]},"
                       " {'op': 'add', 'kind': 'sun', 'name': 'S', 'rotation': [-50, 30, 0], 'strength': 1}]"),
                 QString());
        QVERIFY(backend.saveAs(path));
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        const auto drawn = [&](const QStringList &more, const QString &name, const QString &inADraw = {}) {
            QProcess run;
            QProcessEnvironment around = QProcessEnvironment::systemEnvironment();
            if (!inADraw.isEmpty())
                around.insert("OMABLEND_VARY_DRAW", inADraw);
            run.setProcessEnvironment(around);
            run.start(OMABLEND, QStringList{"render", path, folder.filePath(name), "--size", "240x135"} + more);
            run.waitForFinished(120000);
            if (run.exitCode() != 0)
                qWarning("%s", run.readAllStandardError().constData());
            return QImage(folder.filePath(name)).convertToFormat(QImage::Format_RGB32);
        };
        const QImage quick = drawn({}, "quick.png");
        if (quick.isNull())
            SKIP_WITHOUT_GPU("There is no GPU renderer here.");
        // In strips, as a large picture is, it is the same, shadows and all.
        const QImage strips = drawn({}, "strips.png", "50000");
        QCOMPARE(strips.size(), quick.size());
        int apart = 0;
        for (int y = 0; y < quick.height(); ++y)
            for (int x = 0; x < quick.width(); ++x) {
                const QRgb a = quick.pixel(x, y), b = strips.pixel(x, y);
                apart = std::max({apart, std::abs(qRed(a) - qRed(b)), std::abs(qGreen(a) - qGreen(b)), std::abs(qBlue(a) - qBlue(b))});
            }
        QVERIFY2(apart <= 1, qPrintable(QString::number(apart)));
        const QImage traced = drawn({"--traced", "--samples", "64"}, "traced.png");
        QCOMPARE(traced.size(), quick.size());
        // Which hue each place has, whatever the light: near the same but at edges.
        int looked = 0, other = 0;
        for (int y = 0; y < quick.height(); ++y)
            for (int x = 0; x < quick.width(); ++x) {
                const QColor a = quick.pixelColor(x, y), b = traced.pixelColor(x, y);
                if (a.saturation() < 60 && b.saturation() < 60)
                    continue;
                ++looked;
                const auto hue = [](const QColor &c) { return QVector3D(c.redF(), c.greenF(), c.blueF()).normalized(); };
                other += (hue(a) - hue(b)).length() > 0.35f;
            }
        qInfo("%d of %d coloured places differ", other, looked);
        QVERIFY(looked > 1000);
        QVERIFY2(other < looked * 0.06, qPrintable(QString("%1 of %2").arg(other).arg(looked)));
    }
};

QTEST_MAIN(VaryTests)
#include "vary_tests.moc"
