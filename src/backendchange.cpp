// What another program changed, for the window to show: see change() in
// backend.h.

#include "backend.h"
#include "changepicture.h"
#include "scenediff.h"
#include "shownscene.h"

namespace {
// Boxes for more objects than this say no more than that it was many.
constexpr int maxItems = 200;

QVariant boxOf(const LookBox &box) {
    return box.empty ? QVariant() : QVariant(QVariantMap{{"center", box.center()}, {"size", box.size()}});
}
} // namespace

void Backend::noteChange(qsizetype from) {
    const Snapshot &before = m_undo.at(from);
    const SceneState old{before.objects, before.render, before.timing, before.collections, before.rules};
    QJsonObject diff = diffScenes(old, SceneState::of(*this), false);
    // Edits that took each other back.
    if (diff.value("same").toBool() && before.rules == m_rules)
        return;
    QVariantMap change;
    int room = maxItems;
    // How many there are in all, and the first of them.
    for (const char *kind : {"added", "removed", "changed"}) {
        const QJsonArray all = diff.value(QLatin1String(kind)).toArray();
        change.insert(kind, int(all.size()));
        QJsonArray first;
        for (qsizetype i = 0; i < all.size() && room > 0; ++i, --room)
            first << all[i];
        diff.insert(QLatin1String(kind), first);
    }
    const QJsonObject groups = diff.value("collections").toObject();
    change.insert("settings", !diff.value("scene").toObject().isEmpty());
    change.insert("groups", !groups.value("added").toArray().isEmpty() || !groups.value("removed").toArray().isEmpty()
                                || !groups.value("changed").toArray().isEmpty());
    change.insert("rules", before.rules != m_rules);
    change.insert("steps", int(m_undo.size() - from));
    change.insert("before", false);
    change.insert("frame", m_frame);

    const QVector<ChangeMark> marks = changeMarks(diff, shownScene(before.objects, m_frame), objects());
    QHash<QString, int> ids;
    for (const SceneObject &object : before.objects)
        ids.insert(object.key, object.id);
    for (const SceneObject &object : std::as_const(m_objects))
        ids.insert(object.key, object.id);
    QVariantList items;
    for (const auto &[kind, how] : {std::pair("added", ChangeMark::Added), std::pair("removed", ChangeMark::Removed),
                                    std::pair("changed", ChangeMark::Changed)})
        for (const QJsonValue &value : diff.value(QLatin1String(kind)).toArray()) {
            const ChangeMark &mark = marks[items.size()];
            items << QVariantMap{{"name", mark.name},
                                 {"id", ids.value(value.toObject().value("id").toString(), -1)},
                                 {"how", QLatin1String(kind)},
                                 {"deeds", value.toObject().value("how").toArray().toVariantList()},
                                 {"moved", !mark.before.empty && !mark.after.empty
                                               && ((mark.before.min - mark.after.min).length() + (mark.before.max - mark.after.max).length()) > 1e-4f},
                                 {"old", boxOf(mark.before)},
                                 {"now", boxOf(mark.after)}};
        }
    change.insert("items", items);
    m_changeFrom = from;
    m_changeTo = m_undo.size();
    m_change = change;
    emit changeNoted();
}

// After a step back or forward: whether the change shows, or its before. In
// between its steps it is neither, and is told of again once it is.
void Backend::followChange() {
    if (m_togglingChange || m_change.isEmpty())
        return;
    const qsizetype steps = m_undo.size();
    const bool before = steps <= m_changeFrom;
    if (m_change.value("before").toBool() == before)
        return;
    m_change.insert("before", before);
    emit changeNoted();
}

void Backend::toggleChange() {
    if (m_change.isEmpty() || m_editing || !m_dragIds.isEmpty())
        return;
    const qsizetype target = m_undo.size() <= m_changeFrom ? m_changeTo : m_changeFrom;
    // A look at it leaves the selection as it was, as far as it is there.
    const QSet<int> selected = m_selected;
    const int active = m_selectedId;
    m_togglingChange = true;
    while (m_undo.size() > target)
        undo();
    while (m_undo.size() < target && !m_redo.isEmpty())
        redo();
    m_togglingChange = false;
    setSelection(selected, active);
    followChange();
}

void Backend::dismissChange() {
    if (m_change.isEmpty())
        return;
    m_change.clear();
    m_changeFrom = m_changeTo = -1;
    emit changeNoted();
}
