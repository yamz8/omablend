#include "leftout.h"

#include <QHash>

#include "cuts.h"
#include "shownscene.h"

QString namedShort(const QStringList &names) {
    constexpr int most = 3;
    QStringList said;
    for (const QString &name : names.mid(0, names.size() > most + 1 ? most : most + 1))
        said << u'"' + name + u'"';
    if (said.isEmpty())
        return {};
    const QString last = names.size() > said.size() ? QStringLiteral("%1 more").arg(names.size() - said.size()) : said.takeLast();
    return said.isEmpty() ? last : said.join(", ") + " and " + last;
}

QStringList cutWhileMoving(const QVector<SceneObject> &objects) {
    QStringList cut;
    const QVector<bool> animated = animatedRows(objects);
    QHash<QString, int> rows;
    for (int row = 0; row < objects.size(); ++row)
        rows.insert(objects[row].key, row);
    for (int row = 0; row < objects.size(); ++row) {
        if (!objects[row].isExported())
            continue;
        // Nor does a recipe whose numbers go by the frame or by a path.
        const bool remade = std::any_of(objects[row].modifiers.cbegin(), objects[row].modifiers.cend(), [&](const Modifier &one) {
            return std::any_of(one.formulas.cbegin(), one.formulas.cend(), [&](const RigNumber &number) {
                return number.formula.uses("frame") || (animated[row] && !number.formula.isConstant());
            });
        });
        if (remade) {
            cut << objects[row].name;
            continue;
        }
        // The bones a skin follows are no cut.
        if (objects[row].hasSkin())
            continue;
        for (const QString &tool : cutBy(objects[row]))
            if (animated[row] || animated[rows.value(tool, row)]) {
                cut << objects[row].name;
                break;
            }
    }
    return cut;
}
