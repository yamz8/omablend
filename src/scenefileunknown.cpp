#include "scenefileparts.h"

#include <QJsonObject>
#include <QStringList>
#include <algorithm>
#include <charconv>
#include <utility>

#include "cuts.h"
#include "scenefile.h"

// The fields the file may have, and those it has that Omablend doesn't know.

using namespace scenefile;

namespace scenefile {

// What json has beyond these fields, those of its parts under the part's
// own name.
QJsonObject unknownIn(const QJsonObject &json, const QStringList &fields, const Parts &parts) {
    QJsonObject unknown;
    for (auto it = json.begin(); it != json.end(); ++it)
        if (!fields.contains(it.key()))
            unknown.insert(it.key(), it.value());
    for (const auto &[part, known] : parts)
        if (const QJsonObject inside = unknownIn(json.value(part).toObject(), known, {}); !inside.isEmpty())
            unknown.insert(part, inside);
    return unknown;
}

// Puts back what unknownIn() took, never over a field that is written.
void addUnknown(QJsonObject *json, const QJsonObject &unknown, const Parts &parts) {
    for (auto it = unknown.begin(); it != unknown.end(); ++it) {
        const bool part = std::any_of(parts.begin(), parts.end(), [&](const auto &p) { return p.first == it.key(); });
        if (!part) {
            json->insert(it.key(), it.value());
            continue;
        }
        QJsonObject inside = json->value(it.key()).toObject();
        addUnknown(&inside, it.value().toObject(), {});
        json->insert(it.key(), inside);
    }
}

} // namespace scenefile

namespace {

// How many letters to add, drop or change to get from one word to the other.
int lettersApart(const QString &a, const QString &b) {
    QVector<int> row(b.size() + 1);
    for (int j = 0; j <= b.size(); ++j)
        row[j] = j;
    for (int i = 1; i <= a.size(); ++i) {
        int corner = std::exchange(row[0], i);
        for (int j = 1; j <= b.size(); ++j) {
            const int change = corner + (a[i - 1].toLower() == b[j - 1].toLower() ? 0 : 1);
            corner = row[j];
            row[j] = std::min({row[j] + 1, row[j - 1] + 1, change});
        }
    }
    return row[b.size()];
}

void describeUnknown(const QString &where, const QJsonObject &unknown, const QStringList &fields, const Parts &parts,
                     QStringList *lines) {
    for (auto it = unknown.begin(); it != unknown.end(); ++it) {
        const auto part = std::find_if(parts.begin(), parts.end(), [&](const auto &p) { return p.first == it.key(); });
        if (part != parts.end()) {
            describeUnknown(where + "'s " + it.key(), it.value().toObject(), part->second, {}, lines);
            continue;
        }
        QString near;
        int best = it.key().size() > 4 ? 3 : 2;
        for (const QString &field : fields)
            if (const int apart = lettersApart(it.key(), field); apart < best)
                best = apart, near = field;
        *lines << QString("%1 has a field \"%2\" that Omablend doesn't know%3. It is kept in the file but does nothing.")
                      .arg(where, it.key(), near.isEmpty() ? QString() : QString(" (did you mean \"%1\"?)").arg(near));
    }
}

} // namespace

QStringList unknownFields(const QVector<SceneObject> &objects, const QJsonObject &extra) {
    QStringList lines;
    describeUnknown("The scene", extra, rootFields, rootParts, &lines);
    for (qsizetype row = 0; row < objects.size(); ++row)
        describeUnknown(QString("Object %1 \"%2\"").arg(row).arg(objects[row].name), objects[row].extra, objectFields, objectParts,
                        &lines);
    return lines;
}
