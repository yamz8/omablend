// The viewport on its own: Viewport.qml in a window with the real Theme and
// Backend, driven with QTest, failing on any QML warning.

#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickView>
#include <QTemporaryDir>
#include <QTest>

#include "backend.h"
#include "qmltypes.h"
#include "theme.h"

class ViewportTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { registerQmlTypes(); }

    void loadsAndDrawsTheScene() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        Backend backend;

        QQuickView view;
        QStringList warnings;
        connect(view.engine(), &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        view.rootContext()->setContextProperty("theme", &theme);
        view.rootContext()->setContextProperty("backend", &backend);
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.resize(800, 600);
        view.setSource(QUrl("qrc:/Viewport.qml"));
        QCOMPARE(view.status(), QQuickView::Ready);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        backend.add("torus", view.rootObject()->property("mode").toString().isEmpty() ? QVector3D(0, 0.5f, 0) : QVector3D());
        QVariant point;
        QVERIFY(QMetaObject::invokeMethod(view.rootObject(), "dropPoint", Q_RETURN_ARG(QVariant, point)));
        QVERIFY(point.canConvert<QVector3D>());

        // Tests run on Qt Quick's software renderer, where Qt Quick 3D draws
        // nothing (and says so on stderr), as it does on CI, which has no
        // GPU. So nothing here may depend on pixels or on View3D.pick():
        // what the viewport computes is computed in C++ and tested there.
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
    }
};

QTEST_MAIN(ViewportTests)
#include "viewport_tests.moc"
