#include "variantboard.h"

#include <QJsonArray>
#include <QQmlEngine>
#include <utility>

#include "changepicture.h"

VariantBoard::VariantBoard(QObject *parent) : QObject(parent) {
    // A save is a few changes to the folder, and several may come at once.
    m_settle.setSingleShot(true);
    m_settle.setInterval(200);
    connect(&m_settle, &QTimer::timeout, this, &VariantBoard::read);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, &m_settle, qOverload<>(&QTimer::start));
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, &m_settle, qOverload<>(&QTimer::start));
}

void VariantBoard::setScene(Backend *scene) {
    if (scene == m_scene)
        return;
    m_scene = scene;
    emit sceneChanged();
}

int VariantBoard::open() {
    read();
    return int(m_entries.size()) + m_more;
}

void VariantBoard::close() {
    m_settle.stop();
    if (const QStringList watched = m_watcher.files() + m_watcher.directories(); !watched.isEmpty())
        m_watcher.removePaths(watched);
    m_entries.clear();
    m_more = 0;
    emit entriesChanged();
    letGo(std::exchange(m_open, {}));
}

void VariantBoard::read() {
    if (!m_scene || m_scene->filePath().isEmpty())
        return;
    Opened open;
    QVariantList entries;
    LookBox box = lookBounds(m_scene->objects());
    const QVector<Variant> all = variantsOf(m_scene->filePath());
    int broken = 0;
    for (const Variant &one : all) {
        if (int(open.size()) == mostShown)
            break;
        auto variant = std::make_shared<OpenVariant>();
        QQmlEngine::setObjectOwnership(&variant->scene, QQmlEngine::CppOwnership);
        QString error;
        // One that can't be read, as when it is being written by hand, is
        // left out until it can.
        if (!openVariant(m_scene->filePath(), one.name, variant.get(), &error)) {
            ++broken;
            continue;
        }
        const QJsonObject diff = diffScenes(variant->begun, SceneState::of(variant->scene), false);
        int count = 0;
        for (const char *kind : {"added", "removed", "changed"})
            count += int(diff.value(QLatin1String(kind)).toArray().size());
        box.add(lookBounds(variant->scene.objects()));
        entries << QVariantMap{{"name", one.name},
                               {"note", one.note},
                               {"taken", variant->wasTaken},
                               {"scene", QVariant::fromValue(&variant->scene)},
                               {"items", changeItems(diff, variant->begun.objects, variant->scene.objects(), 200)},
                               {"count", count}};
        open.push_back(std::move(variant));
    }
    const Opened gone = std::exchange(m_open, open);
    m_entries = entries;
    m_more = int(all.size()) - int(entries.size()) - broken;
    m_center = box.center();
    m_radius = std::max(0.5f, box.radius());
    emit entriesChanged();
    letGo(gone);
    watch();
}

// The views that drew them are gone a little after they are told to go, and
// until then may ask for what they draw.
void VariantBoard::letGo(Opened opened) {
    QTimer::singleShot(1000, this, [opened] {});
}

void VariantBoard::watch() {
    const QString folder = variantsFolder(m_scene->filePath());
    // A saved file is another one in its place, which has to be watched anew.
    QStringList paths{folder};
    for (const auto &one : m_open)
        paths << one->variant.path;
    m_watcher.addPaths(paths);
}

QVariantMap VariantBoard::take(int index, const QStringList &keys, const QString &prefer) {
    if (!m_scene || index < 0 || index >= int(m_open.size()))
        return {{"ok", false}};
    TakeOptions options;
    options.prefer = prefer;
    for (const QString &key : keys)
        options.only << "#" + key;
    QJsonObject result;
    if (takeInWindow(*m_open[index], m_scene, options, &result))
        return {{"ok", true}};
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

bool VariantBoard::drop(int index) {
    if (!m_scene || index < 0 || index >= int(m_open.size()))
        return false;
    QString error;
    const bool dropped = dropVariant(m_scene->filePath(), m_open[index]->variant.name, &error);
    read();
    return dropped;
}
