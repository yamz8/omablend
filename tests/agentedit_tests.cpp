// Placeholder until the command is built.

#include <QTest>

class Placeholder : public QObject {
    Q_OBJECT
private slots:
    void nothingYet() { QVERIFY(true); }
};

QTEST_GUILESS_MAIN(Placeholder)
#include "agentedit_tests.moc"
