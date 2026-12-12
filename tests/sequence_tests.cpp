#include <QtTest>

// Placeholder until the sequence work lands.
class SequenceTests : public QObject {
    Q_OBJECT
private slots:
    void nothingYet() { QVERIFY(true); }
};

QTEST_MAIN(SequenceTests)
#include "sequence_tests.moc"
