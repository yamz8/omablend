#include "variantboard.h"

#include <QFileInfo>
#include <QJsonArray>
#include <QQmlEngine>
#include <algorithm>

#include "changepicture.h"
#include "shownscene.h"

VariantBoard::VariantBoard(QObject *parent) : QObject(parent) {
    // A save is a few changes to the folder, and several may come at once.
    m_settle.setSingleShot(true);
    m_settle.setInterval(200);
    connect(&m_settle, &QTimer::timeout, this, &VariantBoard::list);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, &m_settle, qOverload<>(&QTimer::start));
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, &m_settle, qOverload<>(&QTimer::start));
    // Each holds a large scene three times over while it reads.
    m_threads.setMaxThreadCount(3);
}

VariantBoard::~VariantBoard() {
    m_threads.clear();
    m_threads.waitForDone();
}

void VariantBoard::setScene(Backend *scene) {
    if (scene == m_scene)
        return;
    disconnect(m_moved);
    m_scene = scene;
    // Each is seen at the frame the scene is.
    if (m_scene)
        m_moved = connect(m_scene, &Backend::currentFrameChanged, this, [this] {
            for (const Shown &one : m_shown)
                if (one.scene)
                    one.scene->setCurrentFrame(m_scene->currentFrame());
            // While it plays the view stays, or it would sway with them.
            if (m_following && !m_scene->playing())
                look();
        });
    emit sceneChanged();
}

int VariantBoard::open() {
    if (!m_scene || m_scene->filePath().isEmpty())
        return 0;
    m_following = true;
    list();
    return int(m_shown.size()) + m_more;
}

void VariantBoard::close() {
    m_following = false;
    m_settle.stop();
    m_threads.clear();
    if (const QStringList watched = m_watcher.files() + m_watcher.directories(); !watched.isEmpty())
        m_watcher.removePaths(watched);
    // The views that draw them are gone a little after they are told to go,
    // and until then may ask for what they draw.
    QTimer::singleShot(1000, this, [gone = std::exchange(m_shown, {})] {});
    m_more = 0;
    tell();
}

void VariantBoard::list() {
    if (!m_following)
        return;
    const QVector<Variant> all = variantsOf(m_scene->filePath());
    std::vector<Shown> before = std::exchange(m_shown, {});
    QStringList paths{variantsFolder(m_scene->filePath())};
    for (const Variant &one : all.first(std::min(int(all.size()), mostShown))) {
        const auto was = std::find_if(before.begin(), before.end(), [&](const Shown &shown) {
            return shown.variant.path == one.path && shown.variant.made == one.made;
        });
        const QDateTime stamp = QFileInfo(one.path).lastModified();
        // The one shown stays until the new one is read.
        m_shown.push_back(was == before.end() ? Shown{} : *was);
        m_shown.back().variant = one;
        if (m_shown.back().stamp != stamp) {
            m_shown.back().stamp = stamp;
            ask(one);
        }
        paths << one.path;
    }
    m_more = int(all.size() - qsizetype(m_shown.size()));
    // A saved file is another one in its place, which has to be watched anew.
    m_watcher.addPaths(paths);
    QTimer::singleShot(1000, this, [gone = std::move(before)] {});
    tell();
}

void VariantBoard::ask(const Variant &variant) {
    const QDateTime stamp = m_shown.back().stamp;
    m_threads.start([this, path = m_scene->filePath(), name = variant.name, stamp] {
        const auto read = std::make_shared<Read>();
        if (openVariant(path, name, &read->variant, &read->error)) {
            const OpenVariant &one = read->variant;
            read->items = changeItems(diffScenes(one.begun, one.now, false), one.begun.objects, one.now.objects, 200);
        }
        // Meshes worked out here are the thread's; what it hands over it has
        // no more to do with.
        QMetaObject::invokeMethod(this, [this, name, stamp, read] { take(name, stamp, read); }, Qt::QueuedConnection);
    });
}

void VariantBoard::take(const QString &name, const QDateTime &stamp, const std::shared_ptr<const Read> &read) {
    for (Shown &one : m_shown) {
        // One asked for again since is still to come.
        if (one.variant.name != name || one.stamp != stamp)
            continue;
        // Half written, it is read again when it is whole.
        if (!read->error.isEmpty() && one.read && one.read->error.isEmpty())
            return;
        const std::shared_ptr<Backend> old = one.scene;
        one.read = read;
        one.scene.reset();
        if (read->error.isEmpty()) {
            one.scene = std::make_shared<Backend>();
            QQmlEngine::setObjectOwnership(one.scene.get(), QQmlEngine::CppOwnership);
            one.scene->startWith(read->variant.now);
            one.scene->setCurrentFrame(m_scene->currentFrame());
        }
        tell();
        QTimer::singleShot(1000, this, [old] {});
        return;
    }
}

void VariantBoard::tell() {
    m_entries.clear();
    for (const Shown &one : m_shown)
        m_entries << QVariantMap{{"name", one.variant.name},
                                 {"note", one.variant.note},
                                 {"ready", one.scene != nullptr},
                                 {"scene", QVariant::fromValue(one.scene.get())},
                                 {"items", one.read ? one.read->items : QVariantList()},
                                 {"error", one.read ? one.read->error : QString()}};
    look();
    emit entriesChanged();
}

// Has the scene and all of them in view, as they are at the frame shown.
void VariantBoard::look() {
    LookBox box = lookBounds(m_scene->objects());
    for (const Shown &one : m_shown)
        if (one.scene)
            if (const LookBox own = lookBounds(one.scene->objects()); !own.empty)
                box.add(own);
    m_center = box.center();
    m_radius = std::max(0.5f, box.radius());
    emit viewChanged();
}

QVariantMap VariantBoard::take(int index, const QStringList &keys, const QString &prefer) {
    if (!m_scene || index < 0 || index >= int(m_shown.size()) || !m_shown[index].scene)
        return {{"ok", false}};
    TakeOptions options;
    options.prefer = prefer;
    for (const QString &key : keys)
        options.only << "#" + key;
    QJsonObject result;
    if (takeInWindow(m_shown[index].read->variant, m_scene, options, &result))
        return {{"ok", true}, {"ungrounded", int(result.value("ungrounded").toArray().size())}};
    QStringList both, rules;
    if (prefer.isEmpty())
        for (const QJsonValue &one : result.value("conflicts").toArray())
            if (const QString name = one.toObject().value("name").toString(); !both.contains(name))
                both << name;
    for (const QJsonValue &one : result.value("changes").toObject().value("rules").toObject().value("broken").toArray())
        if (one.toObject().value("must").toBool())
            rules << one.toObject().value("id").toString();
    return {{"ok", false}, {"both", both}, {"rules", rules}, {"error", result.value("error").toString()}};
}
