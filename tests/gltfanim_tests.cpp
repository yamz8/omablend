#include <QtTest>

// Placeholder until the gltfanim work lands.
class GltfanimTests : public QObject {
    Q_OBJECT
private slots:
    void nothingYet() { QVERIFY(true); }
};

QTEST_MAIN(GltfanimTests)
#include "gltfanim_tests.moc"
