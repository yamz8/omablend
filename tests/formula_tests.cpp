#include <QtTest>

#include <cmath>

#include "formula.h"

class FormulaTests : public QObject {
    Q_OBJECT

    static double of(const QString &text, const QHash<QString, double> &names = {}) {
        Formula formula;
        QString why;
        if (!Formula::read(text, &formula, &why)) {
            qWarning().noquote() << text << why;
            return -12345;
        }
        QVector<double> values;
        for (const QString &name : formula.names())
            values << names.value(name, std::nan(""));
        return formula.value(values.constData());
    }

private slots:
    void worksOut_data() {
        QTest::addColumn<QString>("text");
        QTest::addColumn<double>("expected");
        const QVector<QPair<QString, double>> all{
            {"1 + 2 * 3", 7}, {"(1 + 2) * 3", 9}, {"10 - 3 - 2", 5}, {"-2^2", -4}, {"2^-1", 0.5}, {"2^3^2", 512},
            {"7 % 3", 1}, {"-1 % 3", 2}, {"1.5e2", 150}, {".5", 0.5}, {"--3", 3}, {"2 * -3", -6},
            {"1 < 2 and 3 >= 3", 1}, {"not 1 or 0", 0}, {"not (0 and 1)", 1}, {"1 == 1.0", 1}, {"1 != 1", 0},
            {"sin(30)", 0.5}, {"sin(180)", 0}, {"cos(90)", 0}, {"cos(-270)", 0}, {"atan(1, 1)", 45}, {"atan(1)", 45}, {"atan2(1, 1)", 45}, {"atan2(1, -1)", 135},
            {"min(3, 1, 2)", 1}, {"max(3, 1, 2)", 3}, {"clamp(5, 0, 2)", 2}, {"mix(10, 20, 0.25)", 12.5},
            {"smooth(0, 1, 0.5)", 0.5}, {"smooth(0, 1, 9)", 1}, {"if(2 > 1, 7, 8)", 7}, {"floor(-0.5)", -1},
            {"round(2.5)", 3}, {"sqrt(16)", 4}, {"steps * rise", 1.8}, {"order + android", 5}, {" 4 ", 4}};
        for (const auto &[text, expected] : all)
            QTest::newRow(qPrintable(text)) << text << expected;
    }
    void worksOut() {
        QFETCH(QString, text);
        QFETCH(double, expected);
        QVERIFY(std::abs(of(text, {{"steps", 10}, {"rise", 0.18}, {"order", 2}, {"android", 3}}) - expected) < 1e-12);
    }

    void saysWhatIsWrong_data() {
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("part");
        const QVector<QPair<QString, QString>> all{
            {"", "empty"}, {"1 +", "the end"}, {"(1 + 2", "isn't closed"}, {"1 2", "\"2\" at character 3"}, {"2x", "such as *"},
            {"wobble(1)", "no function \"wobble\""}, {"sin", "needs brackets"}, {"clamp(1)", "takes 3 and is given 1"},
            {"a = 1", "=="}, {"1 < x < 3", "and"}, {"1 + $", "\"$\" at character 5"}, {"min()", "is given 0"}, {"1e999", "isn't a number"},
            {QString(200, '(') + "1" + QString(200, ')'), "nested"}, {QString("1") + QString("^1").repeated(200), "nested"},
            {QString(3000, '1'), "longer"}};
        int n = 0;
        for (const auto &[text, part] : all)
            QTest::addRow("%d %s", n++, qPrintable(text.left(12))) << text << part;
    }
    void saysWhatIsWrong() {
        QFETCH(QString, text);
        QFETCH(QString, part);
        Formula formula;
        QString why;
        QVERIFY(!Formula::read(text, &formula, &why));
        QVERIFY2(why.contains(part), qPrintable(why));
    }

    void isNoNumberWhereThereIsNone() {
        QVERIFY(!std::isfinite(of("1 / 0")));
        QVERIFY(!std::isfinite(of("1 % 0")));
        QVERIFY(!std::isfinite(of("sqrt(-1)")));
        QVERIFY(!std::isfinite(of("noise(1 / 0)")));
    }

    void namesAreGivenOnce() {
        Formula formula;
        QString why;
        QVERIFY(Formula::read("a * b + a * index", &formula, &why));
        QCOMPARE(formula.names(), QStringList({"a", "b", "index"}));
        QVERIFY(!formula.isConstant());
        QVERIFY(isFormulaName("seat_height2"));
        for (const char *word : {"", "2a", "sin", "and", "pi", "a-b", "a b"})
            QVERIFY2(!isFormulaName(word), word);
    }

    void randomIsEvenAndAlwaysTheSame() {
        // Written down, so that a scene looks the same after an update.
        QCOMPARE(of("random(1)"), of("random(1)"));
        QVERIFY(of("random(1)") != of("random(2)"));
        QVERIFY(of("random(1, 1)") != of("random(1, 2)"));
        QCOMPARE(of("random(0)"), of("random(-0)"));
        double sum = 0;
        int low = 0;
        for (int i = 0; i < 10000; ++i) {
            const double r = of("random(i, 7)", {{"i", i}});
            QVERIFY(r >= 0 && r < 1);
            sum += r;
            low += r < 0.1;
        }
        QVERIFY(std::abs(sum / 10000 - 0.5) < 0.02);
        QVERIFY(std::abs(low - 1000) < 120);
    }

    void noiseIsSmooth() {
        double before = of("noise(x, 0.3)", {{"x", 0}});
        for (int i = 1; i <= 500; ++i) {
            const double now = of("noise(x, 0.3)", {{"x", i * 0.01}});
            QVERIFY(std::abs(now) <= 1 && std::abs(now - before) < 0.06);
            before = now;
        }
    }
};

QTEST_GUILESS_MAIN(FormulaTests)
#include "formula_tests.moc"
