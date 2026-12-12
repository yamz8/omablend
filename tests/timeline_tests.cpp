#include <QtTest>

// Placeholder until the timeline work lands.
class TimelineTests : public QObject {
    Q_OBJECT
private slots:
    void nothingYet() { QVERIFY(true); }
};

QTEST_MAIN(TimelineTests)
#include "timeline_tests.moc"
