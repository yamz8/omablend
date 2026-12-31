#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

#include "animationrender.h"
#include "backend.h"
#include "qmltypes.h"
#include "theme.h"
#include "translator.h"

namespace {

bool write(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

int lines(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : 0;
}

// The window's item with this objectName. What a Repeater, ListView or Loader
// makes isn't a QObject child of the window, so findChild never finds it; walk
// the items instead. Popups aren't items: find those with findChild.
QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

// A hyprctl that answers with response.json beside it and counts its calls.
QString fakeHyprctl(const QString &directory) {
    const QString command = directory + "/hyprctl";
    write(command, "#!/bin/bash\necho >> '" + directory.toUtf8() + "/calls'\ncat '" + directory.toUtf8()
                       + "/response.json'\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
}

QJsonObject readCatalog(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

// The placeholders in a text, sorted: %1 to %99, and the count (%n, %Ln).
QStringList placeholders(const QString &text) {
    static const QRegularExpression placeholder("%L?(?:[1-9][0-9]?|n)");
    QStringList found;
    for (auto it = placeholder.globalMatch(text); it.hasNext();)
        found << it.next().captured();
    found.sort();
    return found;
}

// Every text the sources hand to qsTr() or tr(), and whether a call passes it
// a count. It walks the code a token at a time, so a string never hides a
// comment or the other way round, C++'s adjacent literals join, and QML's
// single quotes count. A text that isn't a literal can't be in a catalog.
QMap<QString, bool> translatables(const QString &folder, QStringList *problems) {
    QMap<QString, bool> found;
    for (const QFileInfo &info : QDir(folder).entryInfoList({"*.qml", "*.js", "*.cpp", "*.h"}, QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QString code = QString::fromUtf8(file.readAll());
        qsizetype i = 0;
        auto literal = [&](QString *text) {
            const QChar quote = code[i++];
            for (; i < code.size() && code[i] != quote; ++i) {
                if (code[i] == '\\' && i + 1 < code.size()) {
                    const QChar escaped = code[++i];
                    const int digits = escaped == 'u' ? 4 : escaped == 'x' ? 2 : 0;
                    bool hex = false;
                    const ushort unit = code.mid(i + 1, digits).toUShort(&hex, 16);
                    if (digits && hex) {
                        *text += QChar(unit);
                        i += digits;
                    } else {
                        *text += escaped == 'n' ? QChar('\n') : escaped == 't' ? QChar('\t') : escaped;
                    }
                } else {
                    *text += code[i];
                }
            }
            ++i;
        };
        auto skipSpace = [&] {
            while (i < code.size() && code[i].isSpace())
                ++i;
        };
        while (i < code.size()) {
            const QChar c = code[i];
            if (code.mid(i, 2) == "//") {
                i = code.indexOf('\n', i);
                if (i < 0)
                    break;
            } else if (code.mid(i, 2) == "/*") {
                i = code.indexOf("*/", i + 2);
                if (i < 0)
                    break;
                i += 2;
            } else if (c == '"' || c == '\'') {
                QString skipped;
                literal(&skipped);
            } else if (c.isLetter() || c == '_') {
                const qsizetype start = i;
                while (i < code.size() && (code[i].isLetterOrNumber() || code[i] == '_'))
                    ++i;
                const QString word = code.mid(start, i - start);
                skipSpace();
                if ((word != "qsTr" && word != "tr") || i >= code.size() || code[i] != '(')
                    continue;
                ++i;
                skipSpace();
                if (i >= code.size() || (code[i] != '"' && code[i] != '\'')) {
                    *problems << info.fileName() + ": not a literal: " + code.mid(start, 40);
                    continue;
                }
                QString text;
                do {
                    literal(&text);
                    skipSpace();
                } while (i < code.size() && code[i] == '"');
                // The arguments after the text, to the call's closing parenthesis.
                int depth = 0, commas = 0;
                while (i < code.size()) {
                    const QChar d = code[i];
                    if (d == '"' || d == '\'') {
                        QString skipped;
                        literal(&skipped);
                        continue;
                    }
                    if (d == '(' || d == '[' || d == '{')
                        ++depth;
                    else if ((d == ')' || d == ']' || d == '}') && depth-- == 0)
                        break;
                    else if (d == ',' && depth == 0)
                        ++commas;
                    ++i;
                }
                found[text] = found.value(text) || commas >= 2;
            } else {
                ++i;
            }
        }
    }
    return found;
}

// The real window: Main.qml with the real Theme, Translator (reading a temp
// language file, so a desktop set to another language doesn't change what
// the tests see) and Backend, collecting every QML warning.
struct WindowUnderTest {
    QTemporaryDir dir;
    Translator translator;
    Theme theme;
    Backend backend;
    QQmlApplicationEngine engine;
    QStringList warnings;
    QQuickWindow *window = nullptr;

    explicit WindowUnderTest(const QByteArray &language = "en")
        : translator((write(dir.filePath("language"), language + "\n"), dir.filePath("language"))),
          theme(dir.path()) {
        QCoreApplication::installTranslator(&translator);
        QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [this](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
    }
    ~WindowUnderTest() {
        QCoreApplication::removeTranslator(&translator);
        // The Translator sets the default locale and the layout direction;
        // the next test starts from English again.
        QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
        QGuiApplication::setLayoutDirection(Qt::LeftToRight);
    }

    bool load() {
        registerQmlTypes();
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.rootContext()->setContextProperty("animationRender", new AnimationRender(&backend, nullptr, &engine));
        engine.load(QUrl("qrc:/Main.qml"));
        if (engine.rootObjects().isEmpty())
            return false;
        window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        if (!window || !QTest::qWaitForWindowExposed(window))
            return false;
        window->requestActivate();
        return QTest::qWaitForWindowActive(window);
    }

    QQuickItem *item(const QString &name) const { return ::item(window->contentItem(), name) ? ::item(window->contentItem(), name) : overlayItem(name); }
    // Popups' content lives in the window's overlay, not under contentItem.
    QQuickItem *overlayItem(const QString &name) const {
        auto *overlay = window->contentItem()->parentItem();
        return overlay ? ::item(overlay, name) : nullptr;
    }
    QQuickItem *viewport() const { return item("viewport"); }
    QObject *popup(const QString &name) const { return window->findChild<QObject *>(name); }

    QPoint center(QQuickItem *target) const {
        return target->mapToScene(QPointF(target->width() / 2, target->height() / 2)).toPoint();
    }
    void click(QQuickItem *target) const {
        QVERIFY(target);
        // Layouts settle on the next frame: let a change made just before
        // (a selection that shows the properties) be laid out first.
        QTest::qWait(50);
        QTest::mouseClick(window, Qt::LeftButton, {}, center(target));
    }

    // QTest types into widgets only; a window takes its keys one at a time.
    void type(const char *text) const {
        for (const char *c = text; *c; ++c)
            QTest::keyClick(window, *c);
    }

    // No QML warning, printed when there is one.
    bool clean() const {
        if (!warnings.isEmpty())
            qWarning().noquote() << warnings.join('\n');
        return warnings.isEmpty();
    }
};

} // namespace

class OmablendTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { QQuickStyle::setStyle("Material"); }

    void themeFallsBack() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QColor("black"));
        QVERIFY(!theme.light());
        QCOMPARE(theme.radius(), 0);
    }

    void themeReadsThePalette() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml", "mode = \"light\"\n"
                                                         "theme_type = \"dark\"\n"
                                                         "accent = \"#112233\"\n"
                                                         "bg = #fafafa # paper\n"
                                                         "foreground = '#202020'\n"
                                                         "color1 = \"#aa0000\"\n"));

        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#112233"));
        QCOMPARE(theme.accentForeground(), QColor("white"));
        QCOMPARE(theme.background(), QColor("#fafafa"));
        QCOMPARE(theme.foreground(), QColor("#202020"));
        QCOMPARE(theme.colors().value("red").value<QColor>(), QColor("#aa0000"));
        QVERIFY(theme.light());
    }

    void themeAsksHyprlandAgainOnlyWhenItReloads() {
        // The fake Hyprland lives outside the theme directory, whose changes
        // the Theme also follows.
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));

        // Once on start, and once more when the event socket connects.
        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QTRY_VERIFY(events.hasPendingConnections());
        QLocalSocket *hyprland = events.nextPendingConnection();
        QTRY_COMPARE(lines(hypr.filePath("calls")), 2);
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":10}"));
        QTest::qWait(300);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        // Events arrive in pieces; only a whole configreloaded line counts.
        hyprland->write("activewindow>>kitty,~\nconfigrel");
        hyprland->flush();
        QTest::qWait(100);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        hyprland->write("oaded>>\n");
        // Counted first: on a busy computer the second answer may be read as
        // late as this, and say 10 already.
        QTRY_COMPARE(lines(hypr.filePath("calls")), 3);
        QTRY_COMPARE(theme.radius(), 10);
    }

    void themeReachesHyprlandOnceItListens() {
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        Theme theme(dir.path(), nullptr, command, hypr.filePath("events.sock"));
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":8}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));
        QTRY_VERIFY_WITH_TIMEOUT(events.hasPendingConnections(), 5000);
        QTRY_COMPARE(theme.radius(), 8);
    }

    void translatorFallsBackToEnglish() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "pt-BR\n"));
        QVERIFY(write(dir.path() + "/pt.json", R"({"Save": "Guardar", "Open": "Abrir"})"));
        QVERIFY(write(dir.path() + "/pt-BR.json", R"({"Save": "Salvar"})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorSeesAFirstPick() {
        // Before the first pick there is no ~/.config/omarchy to watch.
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/da.json", R"({"Save": "Gem"})"));
        Translator translator(dir.path() + "/omarchy/language", dir.path());
        QVERIFY(QDir(dir.path()).mkpath("omarchy"));
        QVERIFY(write(dir.path() + "/omarchy/language", "da\n"));
        QTRY_COMPARE(translator.translate("Main", "Save"), QString("Gem"));
    }

    void translatorPicksPluralForms() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "ru\n"));
        QVERIFY(write(dir.path() + "/en.json", R"({"%n clips": {"one": "%n clip", "other": "%n clips"},
                                                   "%n files": {"one": "%n file", "other": "%n files"}})"));
        QVERIFY(write(dir.path() + "/ru.json", R"({"%n clips": {"one": "%n клип", "few": "%n клипа", "many": "%n клипов", "other": "%n клипа"}})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 21), QString("%n клип"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 22), QString("%n клипа"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 25), QString("%n клипов"));
        // An untranslated counted string falls back to English, with English rules.
        QCOMPARE(translator.translate("Main", "%n files", nullptr, 21), QString("%n files"));
    }

    void englishCatalogListsEveryString() {
        // en.json is what translators work from: every text the sources
        // translate is in it, as itself or, when counted, as its English
        // plural forms, and nothing else is.
        const QString sources = QFileInfo(QFINDTESTDATA("../src/Main.qml")).absolutePath();
        QStringList problems;
        const QMap<QString, bool> used = translatables(sources, &problems);
        const QJsonObject english = readCatalog(sources + "/i18n/en.json");
        for (auto it = used.begin(); it != used.end(); ++it) {
            const QJsonValue value = english.value(it.key());
            if (value.isUndefined())
                problems << "missing from en.json: " + it.key();
            else if (it.value() && (value.toObject().keys() != QStringList{"one", "other"}
                                    || value.toObject().value("other").toString() != it.key()))
                problems << "counted, so needs its one and other forms: " + it.key();
            else if (!it.value() && value.toString() != it.key())
                problems << "should be itself: " + it.key();
        }
        for (const QString &key : english.keys())
            if (!used.contains(key))
                problems << "in en.json but no source translates it: " + key;
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void catalogsMatchTheEnglishOne() {
        // A catalog may lack a string (it shows in English meanwhile), but what
        // it has translates something in en.json, with the same placeholders,
        // and a counted string has every form its language uses.
        const QString folder = QFileInfo(QFINDTESTDATA("../src/i18n/en.json")).absolutePath();
        const QJsonObject english = readCatalog(folder + "/en.json");
        QStringList problems;
        for (const QFileInfo &file : QDir(folder).entryInfoList({"*.json"}, QDir::Files)) {
            const QString code = file.completeBaseName();
            const QJsonObject catalog = readCatalog(file.filePath());
            if (catalog.isEmpty())
                problems << code + ": not a JSON object, or empty";
            // Some languages reach a form only at a million ("many" in French).
            QSet<QString> categories{"other", Translator::pluralCategory(code, 1000000)};
            for (long long n = 0; n <= 1000; ++n)
                categories << Translator::pluralCategory(code, n);
            for (auto it = catalog.begin(); it != catalog.end(); ++it) {
                const QString where = code + ": " + it.key() + ": ";
                const QJsonValue source = english.value(it.key());
                if (source.isUndefined()) {
                    problems << where + "not in en.json";
                } else if (source.isString()) {
                    if (!it.value().isString() || it.value().toString().isEmpty())
                        problems << where + "needs a translation";
                    else if (placeholders(it.value().toString()) != placeholders(it.key()))
                        problems << where + "has other placeholders than the English";
                } else {
                    const QJsonObject forms = it.value().toObject();
                    const QStringList wanted = placeholders(source.toObject().value("other").toString());
                    for (const QString &category : categories)
                        if (forms.value(category).toString().isEmpty())
                            problems << where + "needs its " + category + " form";
                    // A form other than "other" may say its number in words.
                    for (auto form = forms.begin(); form != forms.end(); ++form) {
                        const QStringList has = placeholders(form.value().toString());
                        QStringList needed = wanted;
                        if (form.key() != "other")
                            needed.removeIf([&](const QString &p) { return p.endsWith('n') && !has.contains(p); });
                        if (has != needed)
                            problems << where + form.key() + " has other placeholders than the English";
                    }
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    // The window tests share a window: the real Main.qml with the real
    // Theme, Translator and Backend, each a fresh one per test.

    void windowAddsThroughTheMenu() {
        WindowUnderTest w;
        QVERIFY(w.load());
        QObject *menu = w.popup("addMenu");

        // A new scene has no file, and says how to start.
        QCOMPARE(w.item("statusFile")->property("text").toString(), QString("Untitled"));
        QVERIFY(w.item("emptyList")->isVisible());
        QVERIFY(w.item("noSelection")->isVisible());

        // Space opens the menu; Down twice and Return picks the third kind.
        QTest::keyClick(w.window, Qt::Key_Space);
        QTRY_VERIFY(menu->property("opened").toBool());
        QCOMPARE(w.window->property("typing").toBool(), true);
        QCOMPARE(w.viewport()->property("keysEnabled").toBool(), false);
        QTest::keyClick(w.window, Qt::Key_Down);
        QTest::keyClick(w.window, Qt::Key_Down);
        QTest::keyClick(w.window, Qt::Key_Return);
        QTRY_VERIFY(!menu->property("visible").toBool());
        QCOMPARE(w.backend.count(), 1);
        QCOMPARE(w.backend.selected().value("kind").toString(), w.backend.kinds().at(2));
        QVERIFY(!w.item("emptyList")->isVisible());
        QVERIFY(w.viewport()->property("keysEnabled").toBool());

        // A digit picks straight away.
        QTest::keyClick(w.window, Qt::Key_Space);
        QTRY_VERIFY(menu->property("opened").toBool());
        QTest::keyClick(w.window, Qt::Key_5);
        QTRY_VERIFY(!menu->property("visible").toBool());
        QCOMPARE(w.backend.count(), 2);
        QCOMPARE(w.backend.selected().value("kind").toString(), w.backend.kinds().at(4));

        // A click on an entry picks it.
        QTest::keyClick(w.window, Qt::Key_Space);
        QTRY_VERIFY(menu->property("opened").toBool());
        w.click(w.item("add_" + w.backend.kinds().at(0)));
        QTRY_VERIFY(!menu->property("visible").toBool());
        QCOMPARE(w.backend.count(), 3);
        QCOMPARE(w.backend.selected().value("kind").toString(), w.backend.kinds().at(0));

        // Escape closes it, adding nothing and keeping the selection.
        const int selected = w.backend.selectedId();
        QTest::keyClick(w.window, Qt::Key_Space);
        QTRY_VERIFY(menu->property("opened").toBool());
        QTest::keyClick(w.window, Qt::Key_Escape);
        QTRY_VERIFY(!menu->property("visible").toBool());
        QCOMPARE(w.backend.count(), 3);
        QCOMPARE(w.backend.selectedId(), selected);
        QVERIFY(w.clean());
    }

    void keysDontSlipPastAnOpeningPopup() {
        // A popup animates open; keys pressed straight away belong to it.
        WindowUnderTest w;
        QVERIFY(w.load());
        QTest::keyClick(w.window, Qt::Key_Space);
        QTest::keyClick(w.window, Qt::Key_2);
        QTRY_COMPARE(w.backend.count(), 1);
        QCOMPARE(w.backend.selected().value("kind").toString(), w.backend.kinds().at(1));
        QTRY_VERIFY(!w.popup("addMenu")->property("visible").toBool());

        QTest::keyClick(w.window, '?');
        QTest::keyClick(w.window, Qt::Key_Q);
        QTest::keyClick(w.window, Qt::Key_Delete);
        QTest::qWait(300);
        QVERIFY(w.window->isVisible());
        QCOMPARE(w.backend.count(), 1);
        QVERIFY(w.popup("help")->property("opened").toBool());
        QVERIFY(w.clean());
    }

    void fieldsScrollIntoView() {
        WindowUnderTest w;
        QVERIFY(w.load());
        w.window->resize(640, 460);
        w.backend.add("cube");
        QTest::qWait(100);
        // Tab from the name walks down to the color, which the short window
        // has scrolled out of sight.
        QTest::keyClick(w.window, Qt::Key_F2);
        for (int i = 0; i < 11; ++i)
            QTest::keyClick(w.window, Qt::Key_Tab);
        QQuickItem *color = w.item("colorField");
        QVERIFY(color->hasActiveFocus());
        QTest::qWait(50);
        const QPointF top = color->mapToScene(QPointF(0, 0));
        QVERIFY2(top.y() + color->height() <= w.window->height() - 28, qPrintable(QString::number(top.y())));
        // On through the material, to the shading at the very bottom.
        for (int i = 0; i < 8; ++i)
            QTest::keyClick(w.window, Qt::Key_Tab);
        QQuickItem *shading = w.item("shadingChoice");
        QVERIFY(shading->hasActiveFocus());
        QTest::qWait(50);
        const QPointF corner = shading->mapToScene(QPointF(0, 0));
        QVERIFY2(corner.y() >= 0 && corner.y() + shading->height() <= w.window->height() - 28,
                 qPrintable(QString::number(corner.y())));
        // And it stays clear of the scroll bar.
        QVERIFY(corner.x() + shading->width() <= w.window->width() - 12);
        QTest::keyClick(w.window, Qt::Key_Escape);
        QVERIFY(w.clean());
    }

    void addMenuOpensAtThePointer() {
        WindowUnderTest w;
        QVERIFY(w.load());
        QObject *menu = w.popup("addMenu");

        // Over the viewport, the menu opens where the pointer is.
        QTest::mouseMove(w.window, QPoint(120, 100));
        QTRY_VERIFY(w.window->property("pointerOverView").toBool());
        QTest::keyClick(w.window, Qt::Key_Space);
        QTRY_VERIFY(menu->property("opened").toBool());
        QCOMPARE(menu->property("x").toReal(), 120.0);
        QCOMPARE(menu->property("y").toReal(), 100.0);
        QTest::keyClick(w.window, Qt::Key_Escape);
        QTRY_VERIFY(!menu->property("visible").toBool());

        // Anywhere else, in the middle of the window.
        QTest::mouseMove(w.window, w.center(w.item("objectList")));
        QTRY_VERIFY(!w.window->property("pointerOverView").toBool());
        QTest::keyClick(w.window, Qt::Key_Space);
        QTRY_VERIFY(menu->property("opened").toBool());
        const qreal width = menu->property("width").toReal(), height = menu->property("height").toReal();
        QVERIFY(qAbs(menu->property("x").toReal() - (w.window->width() - width) / 2) < 1);
        QVERIFY(qAbs(menu->property("y").toReal() - (w.window->height() - height) / 2) < 1);
        QVERIFY(w.clean());
    }

    void windowSelectsFromTheListAndTheKeyboard() {
        WindowUnderTest w;
        QVERIFY(w.load());
        const int first = w.backend.add("cube");
        const int second = w.backend.add("sphere");
        const int third = w.backend.add("cone");

        QTRY_VERIFY(w.item("row0"));
        w.click(w.item("row0"));
        QCOMPARE(w.backend.selectedId(), first);
        QVERIFY(!w.item("noSelection")->isVisible());
        QTest::keyClick(w.window, Qt::Key_Down);
        QCOMPARE(w.backend.selectedId(), second);
        QTest::keyClick(w.window, Qt::Key_Down);
        QCOMPARE(w.backend.selectedId(), third);
        QTest::keyClick(w.window, Qt::Key_Up);
        QCOMPARE(w.backend.selectedId(), second);
        QTest::keyClick(w.window, Qt::Key_Up);
        QCOMPARE(w.backend.selectedId(), first);
        w.click(w.item("row2"));
        QCOMPARE(w.backend.selectedId(), third);

        // Escape clears the selection, and the properties say so.
        QTest::keyClick(w.window, Qt::Key_Escape);
        QCOMPARE(w.backend.selectedId(), -1);
        QVERIFY(w.item("noSelection")->isVisible());

        // The status line counts the objects.
        QCOMPARE(w.item("statusCount")->property("text").toString(), QString("3 objects"));
        w.backend.remove(first);
        w.backend.remove(second);
        QCOMPARE(w.item("statusCount")->property("text").toString(), QString("1 object"));
        QVERIFY(w.clean());
    }

    void windowDuplicatesAndRemoves() {
        WindowUnderTest w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube");
        w.backend.setColor(cube, QColor("#123456"));

        QTest::keyClick(w.window, Qt::Key_D, Qt::ShiftModifier);
        QCOMPARE(w.backend.count(), 2);
        QVERIFY(w.backend.selectedId() != cube);
        QCOMPARE(w.backend.selected().value("color").value<QColor>(), QColor("#123456"));

        QTest::keyClick(w.window, Qt::Key_Delete);
        QCOMPARE(w.backend.count(), 1);
        QCOMPARE(w.backend.selectedId(), -1);
        // With nothing selected there is nothing to remove.
        QTest::keyClick(w.window, Qt::Key_Delete);
        QCOMPARE(w.backend.count(), 1);
        w.backend.select(cube);
        QTest::keyClick(w.window, Qt::Key_Backspace);
        QCOMPARE(w.backend.count(), 0);
        QTRY_VERIFY(w.item("emptyList")->isVisible());
        QVERIFY(w.clean());
    }

    void editingAFieldChangesTheBackend() {
        WindowUnderTest w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube", QVector3D(1, 0.5f, 0));
        QQuickItem *x = w.item("positionX");
        QCOMPARE(x->property("text").toString(), QString("1.00"));

        // Return commits the number and gives the keyboard back.
        w.click(x);
        QVERIFY(x->hasActiveFocus());
        QVERIFY(w.window->property("typing").toBool());
        QTest::keyClick(w.window, Qt::Key_A, Qt::ControlModifier);
        w.type("2.5");
        QTest::keyClick(w.window, Qt::Key_Return);
        QCOMPARE(w.backend.get(cube).value("position").value<QVector3D>(), QVector3D(2.5f, 0.5f, 0));
        QVERIFY(!x->hasActiveFocus());
        QVERIFY(!w.window->property("typing").toBool());
        QCOMPARE(x->property("text").toString(), QString("2.50"));

        // Leaving a field commits it too.
        QQuickItem *scaleZ = w.item("scaleZ");
        w.click(scaleZ);
        QTest::keyClick(w.window, Qt::Key_A, Qt::ControlModifier);
        w.type("3");
        w.click(w.item("rotationY"));
        QCOMPARE(w.backend.get(cube).value("scale").value<QVector3D>(), QVector3D(1, 1, 3));
        QTest::keyClick(w.window, Qt::Key_A, Qt::ControlModifier);
        w.type("45");
        QTest::keyClick(w.window, Qt::Key_Return);
        QCOMPARE(w.backend.get(cube).value("rotation").value<QVector3D>(), QVector3D(0, 45, 0));

        // Something that isn't a number changes nothing.
        w.click(x);
        QTest::keyClick(w.window, Qt::Key_A, Qt::ControlModifier);
        w.type("abc");
        QTest::keyClick(w.window, Qt::Key_Return);
        QCOMPARE(w.backend.get(cube).value("position").value<QVector3D>(), QVector3D(2.5f, 0.5f, 0));
        QCOMPARE(x->property("text").toString(), QString("2.50"));

        // F2 puts the keyboard in the name, all of it selected.
        QTest::keyClick(w.window, Qt::Key_F2);
        QVERIFY(w.item("nameField")->hasActiveFocus());
        w.type("Box");
        QTest::keyClick(w.window, Qt::Key_Return);
        QCOMPARE(w.backend.get(cube).value("name").toString(), QString("Box"));

        // The color, as hex and from a swatch.
        w.click(w.item("colorField"));
        QTest::keyClick(w.window, Qt::Key_A, Qt::ControlModifier);
        w.type("#ff8000");
        QTest::keyClick(w.window, Qt::Key_Return);
        QCOMPARE(w.backend.get(cube).value("color").value<QColor>(), QColor("#ff8000"));
        w.click(w.item("swatch0"));
        QCOMPARE(w.backend.get(cube).value("color").value<QColor>(), w.theme.colors().value("red").value<QColor>());

        // An edit belongs to the object it started on, even when a click in
        // the list selects another before it is committed.
        const int sphere = w.backend.add("sphere");
        w.click(w.item("positionY"));
        QTest::keyClick(w.window, Qt::Key_A, Qt::ControlModifier);
        w.type("7");
        w.click(w.item("row0"));
        QCOMPARE(w.backend.selectedId(), cube);
        QCOMPARE(w.backend.get(sphere).value("position").value<QVector3D>().y(), 7.0f);
        QCOMPARE(w.backend.get(cube).value("position").value<QVector3D>().y(), 0.5f);
        QCOMPARE(w.item("positionY")->property("text").toString(), QString("0.50"));
        QVERIFY(w.clean());
    }

    void aClickInTheViewportEndsTyping() {
        WindowUnderTest w;
        QVERIFY(w.load());
        // A viewport that says nothing about rendering counts as able to.
        if (!w.viewport()->property("canRender").isValid())
            QVERIFY(!w.item("noRenderer")->isVisible());
        const int cube = w.backend.add("cube");
        w.click(w.item("positionZ"));
        QTest::keyClick(w.window, Qt::Key_A, Qt::ControlModifier);
        w.type("4");
        QVERIFY(w.window->property("typing").toBool());
        QTest::mouseClick(w.window, Qt::LeftButton, {}, QPoint(100, 100));
        QVERIFY(w.viewport()->hasActiveFocus());
        QVERIFY(!w.window->property("typing").toBool());
        QCOMPARE(w.backend.get(cube).value("position").value<QVector3D>().z(), 4.0f);
        QVERIFY(w.clean());
    }

    void escapeRestoresAField() {
        WindowUnderTest w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube");
        QQuickItem *y = w.item("positionY");
        w.click(y);
        QTest::keyClick(w.window, Qt::Key_A, Qt::ControlModifier);
        w.type("9");
        QCOMPARE(y->property("text").toString(), QString("9"));

        // Escape puts the old value back, changes nothing, and gives the
        // keyboard back to the window, keeping the selection.
        QTest::keyClick(w.window, Qt::Key_Escape);
        QCOMPARE(y->property("text").toString(), QString("0.00"));
        QVERIFY(!y->hasActiveFocus());
        QCOMPARE(w.backend.get(cube).value("position").value<QVector3D>(), QVector3D());
        QCOMPARE(w.backend.selectedId(), cube);
        // And the window's keys work again: the next Escape clears it.
        QTest::keyClick(w.window, Qt::Key_Escape);
        QCOMPARE(w.backend.selectedId(), -1);

        w.backend.select(cube);
        QTest::keyClick(w.window, Qt::Key_F2);
        w.type("Gone");
        QTest::keyClick(w.window, Qt::Key_Escape);
        QCOMPARE(w.item("nameField")->property("text").toString(), QString("Cube"));
        QCOMPARE(w.backend.get(cube).value("name").toString(), QString("Cube"));
        QVERIFY(w.clean());
    }

    void shortcutsAreDeadWhileTyping() {
        WindowUnderTest w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube");
        QTest::keyClick(w.window, Qt::Key_F2);
        QQuickItem *name = w.item("nameField");
        QVERIFY(name->hasActiveFocus());
        QCOMPARE(w.viewport()->property("keysEnabled").toBool(), false);

        // Every key goes into the name: none quits, opens a menu, or removes.
        QTest::keyClick(w.window, Qt::Key_End);
        w.type("q? gsrx");
        QTest::keyClick(w.window, Qt::Key_D, Qt::ShiftModifier);
        QTest::keyClick(w.window, Qt::Key_Backspace);
        QTest::keyClick(w.window, Qt::Key_Tab);
        QVERIFY(w.window->isVisible());
        QVERIFY(!w.popup("help")->property("opened").toBool());
        QVERIFY(!w.popup("addMenu")->property("opened").toBool());
        QCOMPARE(w.backend.count(), 1);
        QCOMPARE(w.backend.selectedId(), cube);
        // Tab moved on to the next field, committing the name.
        QCOMPARE(w.backend.get(cube).value("name").toString(), QString("Cubeq? gsrx"));
        QVERIFY(w.item("positionX")->hasActiveFocus());
        QTest::keyClick(w.window, Qt::Key_Escape);
        QVERIFY(w.viewport()->property("keysEnabled").toBool());
        QVERIFY(w.clean());
    }

    void helpOpensAndCloses() {
        WindowUnderTest w;
        QVERIFY(w.load());
        QObject *help = w.popup("help");
        QTest::keyClick(w.window, '?');
        QTRY_VERIFY(help->property("opened").toBool());
        QVERIFY(!w.viewport()->property("keysEnabled").toBool());
        // At the smallest window it still fits, scrolling what doesn't.
        QCOMPARE(help->property("height").toReal() <= w.window->height(), true);
        // A Material popup animates out: `opened` drops at once, `visible` after.
        QTest::keyClick(w.window, Qt::Key_Escape);
        QTRY_VERIFY(!help->property("visible").toBool());
        QTest::keyClick(w.window, '?');
        QTRY_VERIFY(help->property("opened").toBool());
        QTest::keyClick(w.window, '?');
        QTRY_VERIFY(!help->property("visible").toBool());

        w.window->resize(640, 460);
        QTest::keyClick(w.window, '?');
        QTRY_VERIFY(help->property("opened").toBool());
        QVERIFY(help->property("height").toReal() <= 460 - 32);
        QVERIFY(help->property("width").toReal() <= 640 - 32);
        QTest::keyClick(w.window, Qt::Key_Escape);
        QTRY_VERIFY(!help->property("visible").toBool());
        QVERIFY(w.clean());
    }

    void unsavedWorkIsAskedAbout() {
        // The foundation's backend is never dirty, so the window's own
        // `unsaved` stands in for it here.
        WindowUnderTest w;
        QVERIFY(w.load());
        QObject *dialog = w.popup("unsavedDialog");
        w.backend.add("cube");
        w.window->setProperty("unsaved", true);

        // Escape keeps the scene.
        QTest::keyClick(w.window, Qt::Key_N, Qt::ControlModifier);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QTest::keyClick(w.window, Qt::Key_Escape);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(w.backend.count(), 1);

        // So does Cancel, and closing the window asks too.
        w.window->close();
        QTRY_VERIFY(dialog->property("opened").toBool());
        QVERIFY(w.window->isVisible());
        w.click(w.item("cancelButton"));
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QVERIFY(w.window->isVisible());

        // Discard goes ahead.
        QTest::keyClick(w.window, Qt::Key_N, Qt::ControlModifier);
        QTRY_VERIFY(dialog->property("opened").toBool());
        w.click(w.item("discardButton"));
        QTRY_COMPARE(w.backend.count(), 0);

        // Nothing unsaved, nothing asked.
        w.backend.add("cube");
        w.window->setProperty("unsaved", false);
        QTest::keyClick(w.window, Qt::Key_N, Qt::ControlModifier);
        QCOMPARE(w.backend.count(), 0);
        QVERIFY(!dialog->property("opened").toBool());
        QVERIFY(w.clean());
    }

    void numbersFollowTheLanguage() {
        WindowUnderTest w("da");
        QVERIFY(w.load());
        const int cube = w.backend.add("cube", QVector3D(1.5f, 0, 0));
        QQuickItem *x = w.item("positionX");
        QCOMPARE(x->property("text").toString(), QString("1,50"));
        QCOMPARE(w.item("statusCount")->property("text").toString(), QString("1 objekt"));

        w.click(x);
        QTest::keyClick(w.window, Qt::Key_A, Qt::ControlModifier);
        w.type("-2,25");
        QTest::keyClick(w.window, Qt::Key_Return);
        QCOMPARE(w.backend.get(cube).value("position").value<QVector3D>().x(), -2.25f);
        QCOMPARE(x->property("text").toString(), QString("-2,25"));

        // A switch to English re-renders the numbers.
        QVERIFY(write(w.dir.filePath("language"), "en\n"));
        QTRY_COMPARE(x->property("text").toString(), QString("-2.25"));
        QVERIFY(w.clean());
    }

    // The quiet eye used to be 0.25 of the foreground, about 2:1 on the panel.
    void theIdleEyeIsDarkEnoughToSee() {
        WindowUnderTest w;
        w.backend.add("cube");
        QVERIFY(w.load());
        // Adding selects it, and a selected eye is drawn stronger. Idle is the quiet one.
        w.backend.select(-1);
        QQuickItem *mark = nullptr;
        QVERIFY(QTest::qWaitFor([&] { return mark = w.item("eyeMark0"); }));
        QVERIFY2(mark->opacity() >= 0.7, qPrintable(QString::number(mark->opacity())));
        QVERIFY(w.clean());
    }
};

QTEST_MAIN(OmablendTests)
#include "omablend_tests.moc"
