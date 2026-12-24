// The Backend's rules: see rules.h.

#include <QEventLoopLocker>
#include <QThread>
#include <cmath>
#include <memory>

#include "backend.h"
#include "scenediff.h"
#include "sceneindex.h"

void Backend::setRules(const Rules &rules) {
    if (rules == m_rules)
        return;
    finishDrag();
    const Snapshot before = snapshot();
    m_rules = rules;
    emit rulesChanged();
    record(before);
}

// Measuring many detailed objects takes a while, so it is done on a thread of
// its own, one at a time: a change meanwhile is checked after it.
void Backend::checkRulesNow() {
    if (m_checkingRules || dragging()) {
        m_ruleTimer.start();
        return;
    }
    QHash<QString, int> rowOfKey;
    for (int row = 0; row < m_objects.size(); ++row)
        rowOfKey.insert(m_objects.at(row).key, row);
    QVariantList list;
    for (const Rule &rule : std::as_const(m_rules)) {
        const int row = rowOfKey.value(rule.object, -1), with = rowOfKey.value(rule.with, -1);
        const bool many = !rule.collection.isEmpty();
        QVariantList amount;
        for (const std::optional<double> &one : {rule.is, rule.min, rule.max})
            amount << (one ? QVariant(*one) : QVariant());
        list << QVariantMap{{"key", rule.key}, {"kind", rule.kind}, {"many", many},
                            {"object", many ? collectionPath(m_collections, rule.collection) : row >= 0 ? m_objects.at(row).name : QString()},
                            {"id", row >= 0 ? m_objects.at(row).id : -1},
                            {"with", with >= 0 ? m_objects.at(with).name : QString()}, {"clear", rule.with.isEmpty()},
                            {"whole", rule.kind == "accept" && rule.object.isEmpty() && !many},
                            {"axis", rule.axis}, {"amount", amount}, {"must", rule.must}, {"note", rule.note}};
    }
    if (list.isEmpty()) {
        takeRuleStates({}, {});
        return;
    }
    m_checkingRules = true;
    auto states = std::make_shared<QVector<RuleState>>();
    QThread *thread = QThread::create([check = ruleCheck(SceneState::of(*this)), states] { *states = check(); });
    // As for an import: the app stays up until the thread is done.
    auto locker = std::make_shared<QEventLoopLocker>();
    connect(thread, &QThread::finished, this, [this, states, list, locker]() mutable {
        m_checkingRules = false;
        takeRuleStates(list, *states);
        locker.reset();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start(QThread::LowPriority);
}

void Backend::takeRuleStates(QVariantList list, const QVector<RuleState> &states) {
    int broken = 0;
    for (int i = 0; i < list.size(); ++i) {
        QVariantMap one = list[i].toMap();
        one.insert("ok", states[i].ok);
        one.insert("checked", states[i].checked);
        if (!states[i].ok && states[i].now)
            one.insert("now", *states[i].now);
        list[i] = one;
        broken += states[i].checked && !states[i].ok;
    }
    if (list == m_ruleList)
        return;
    m_ruleList = list;
    m_brokenRules = broken;
    emit rulesChecked();
}

bool Backend::keepRule(const QString &kind, int id, int withId, const QString &axis) {
    const int row = rowOf(id), with = rowOf(withId);
    if (row < 0 || (withId >= 0 && with < 0))
        return false;
    Rule rule;
    rule.kind = kind;
    rule.object = m_objects.at(row).key;
    rule.with = with >= 0 ? m_objects.at(with).key : QString();
    rule.axis = axis;
    if (kind == "place") {
        rule.at = rulePlace(SceneState::of(*this), row);
    } else if (kind == "size" || kind == "top" || kind == "gap") {
        // Measured by asking whether it is nothing.
        rule.is = 0;
        SceneState state = SceneState::of(*this);
        state.rules = {rule};
        const RuleState found = checkRules(state).first();
        if (!found.now)
            return false;
        rule.is = std::round(*found.now * 1e4) / 1e4;
    }
    if (!ruleProblem(rule).isEmpty())
        return false;
    for (Rule other : std::as_const(m_rules)) {
        other.key.clear();
        other.must = false;
        other.note.clear();
        if (other == rule)
            return false;
    }
    rule.key = freshId();
    Rules next = m_rules;
    next << rule;
    setRules(next);
    return true;
}

void Backend::removeRule(const QString &key) {
    Rules next = m_rules;
    next.removeIf([&](const Rule &rule) { return rule.key == key; });
    setRules(next);
}

void Backend::setRuleMust(const QString &key, bool must) {
    Rules next = m_rules;
    for (Rule &rule : next)
        if (rule.key == key)
            rule.must = must;
    setRules(next);
}
