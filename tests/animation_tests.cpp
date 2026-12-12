#include <QtTest>

// Placeholder until the animation work lands.
class AnimationTests : public QObject {
    Q_OBJECT
private slots:
    void nothingYet() { QVERIFY(true); }
};

QTEST_MAIN(AnimationTests)
#include "animation_tests.moc"
