#include "sceneindex.h"

#include <QCryptographicHash>
#include <QRandomGenerator>
#include <QtEndian>
#include <algorithm>
#include <utility>

#include "backend.h"
#include "cuts.h"
#include "hair.h"

namespace {
// Spells a number as an id, a letter first.
QString spelled(quint64 number) {
    static const QString letters = QStringLiteral("abcdefghjkmnpqrstuvwxyz");
    static const QString all = letters + QStringLiteral("23456789");
    QString id(letters[qsizetype(number % quint64(letters.size()))]);
    number /= quint64(letters.size());
    while (id.size() < 8) {
        id += all[qsizetype(number % quint64(all.size()))];
        number /= quint64(all.size());
    }
    return id;
}

// The same id from the same words on every machine, which qHash() doesn't
// promise.
QString idFrom(const QString &words) {
    const QByteArray hash = QCryptographicHash::hash(words.toUtf8(), QCryptographicHash::Sha256);
    return spelled(qFromLittleEndian<quint64>(hash.constData()));
}
} // namespace

QString freshId() { return spelled(QRandomGenerator::global()->generate64()); }

bool isId(const QString &text) {
    return !text.isEmpty() && text.size() <= 64 && std::all_of(text.cbegin(), text.cend(), [](QChar c) {
        return (c >= u'a' && c <= u'z') || (c >= u'A' && c <= u'Z') || (c >= u'0' && c <= u'9') || c == u'-' || c == u'_';
    });
}

void giveIds(QVector<SceneObject> *objects, NewIds from) {
    // Those the objects bring come first, so none is given out twice.
    QSet<QString> taken;
    for (const SceneObject &object : std::as_const(*objects))
        taken << object.key << object.meshId << object.materialId;
    const auto give = [&](const QString &what) {
        QString id = from == NewIds::Random ? freshId() : idFrom(what);
        for (int n = 2; taken.contains(id); ++n)
            id = from == NewIds::Random ? freshId() : idFrom(what + QString::number(n));
        taken << id;
        return id;
    };
    QSet<QString> keys;
    for (qsizetype row = 0; row < objects->size(); ++row) {
        SceneObject &object = (*objects)[row];
        if (object.key.isEmpty() || keys.contains(object.key))
            object.key = give(QString("object %1 %2 ").arg(row).arg(object.name));
        keys << object.key;
        if (!object.hasMesh())
            continue;
        if (object.meshId.isEmpty())
            object.meshId = give("mesh " + object.key + ' ');
        if (object.materialId.isEmpty())
            object.materialId = give("material " + object.key + ' ');
    }
}

void SceneIndex::make(const QVector<SceneObject> &objects) {
    *this = SceneIndex();
    m_made = true;
    m_rows.reserve(objects.size());
    m_seen.reserve(objects.size());
    for (int row = 0; row < objects.size(); ++row)
        add(objects[row], row);
}

void SceneIndex::add(const SceneObject &object, int row) {
    m_rows.insert(object.id, row);
    enter(object);
}

void SceneIndex::enter(const SceneObject &object) {
    m_seen.insert(object.id, {object.name, object.key, object.meshId, object.materialId, object.parent});
    m_names.insert(object.name, object.id);
    m_keys.insert(object.key, object.id);
    if (object.parent > 0)
        m_children[object.parent].insert(object.id);
    if (!object.meshId.isEmpty())
        m_meshes[object.meshId].insert(object.id);
    if (!object.materialId.isEmpty())
        m_materials[object.materialId].insert(object.id);
    if (changesWithFrame(object))
        m_animated.insert(object.id);
    if (hasRig(object))
        m_rigged.insert(object.id);
    if (!cutBy(object).isEmpty())
        m_cut.insert(object.id);
    if (onlyEmits(object))
        m_emits.insert(object.id);
    if (hairSways(object))
        m_sways.insert(object.id);
}

void SceneIndex::leave(int id, const Seen &seen) {
    m_names.remove(seen.name, id);
    // A name that is free again may be the first free one.
    if (const qsizetype space = seen.name.lastIndexOf(u' '); space > 0) {
        bool number = false;
        const int n = seen.name.mid(space + 1).toInt(&number);
        if (const auto from = m_from.find(seen.name.left(space)); number && from != m_from.end())
            *from = std::min(*from, std::max(n, 2));
    }
    if (m_keys.value(seen.key, -1) == id)
        m_keys.remove(seen.key);
    const auto drop = [id](auto &sets, const auto &of) {
        const auto set = sets.find(of);
        if (set == sets.end())
            return;
        set->remove(id);
        if (set->isEmpty())
            sets.erase(set);
    };
    drop(m_children, seen.parent);
    drop(m_meshes, seen.mesh);
    drop(m_materials, seen.material);
    m_animated.remove(id);
    m_cut.remove(id);
    m_rigged.remove(id);
    m_emits.remove(id);
    m_sways.remove(id);
}

void SceneIndex::note(const SceneObject &object) {
    const Seen seen = m_seen.value(object.id);
    if (seen.name == object.name && seen.key == object.key && seen.mesh == object.meshId
        && seen.material == object.materialId && seen.parent == object.parent
        && m_animated.contains(object.id) == changesWithFrame(object) && m_rigged.contains(object.id) == hasRig(object) && m_cut.contains(object.id) == !cutBy(object).isEmpty()
        && m_emits.contains(object.id) == onlyEmits(object) && m_sways.contains(object.id) == hairSways(object))
        return;
    leave(object.id, seen);
    enter(object);
}

QString SceneIndex::freeName(const QString &base) const {
    if (!hasName(base))
        return base;
    int &from = m_from[base];
    from = std::max(from, 2);
    while (hasName(base + u' ' + QString::number(from)))
        ++from;
    return base + u' ' + QString::number(from);
}
