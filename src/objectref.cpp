#include "agentcommands.h"

#include <QStringList>
#include <algorithm>
#include <cmath>

#include "backend.h"

namespace {
QString placesOf(const QVector<SceneObject> &objects, const QString &name) {
    QStringList places;
    for (int row = 0; row < objects.size(); ++row)
        if (objects[row].name == name)
            places << QString::number(row);
    return places.join(", ");
}

int byName(const QVector<SceneObject> &objects, const QString &name, QString *error) {
    int found = -1, count = 0;
    for (int row = 0; row < objects.size(); ++row) {
        if (objects[row].name != name)
            continue;
        found = row;
        ++count;
    }
    if (count == 1)
        return found;
    // A lasting id, which nothing else begins like but a name that does.
    if (count == 0 && name.startsWith('#'))
        for (int row = 0; row < objects.size(); ++row)
            if (objects[row].key == QStringView(name).mid(1))
                return row;
    if (error)
        *error = count == 0 && name.startsWith('#') ? QString("No object has the id \"%1\".").arg(name.mid(1))
               : count == 0 ? QString("No object is named \"%1\".").arg(name)
                            : QString("%1 objects are named \"%2\" (at %3): name one by its place in the list.")
                                  .arg(count)
                                  .arg(name, placesOf(objects, name));
    return -1;
}

int byPlace(const QVector<SceneObject> &objects, double place, QString *error) {
    if (place == std::floor(place) && place >= 0 && place < objects.size())
        return int(place);
    if (error)
        *error = objects.isEmpty() ? QString("The scene has no objects.")
                                   : QString("No object is at %1: the scene's objects are 0 to %2.")
                                         .arg(place)
                                         .arg(objects.size() - 1);
    return -1;
}
} // namespace

int resolveObject(const QVector<SceneObject> &objects, const QJsonValue &reference, QString *error) {
    if (reference.isDouble())
        return byPlace(objects, reference.toDouble(), error);
    if (reference.isString())
        return byName(objects, reference.toString(), error);
    if (error)
        *error = "An object is named by its place in the list (a whole number) or by its name (a string).";
    return -1;
}

int resolveObject(const QVector<SceneObject> &objects, const QString &reference, QString *error) {
    bool digits = !reference.isEmpty();
    for (const QChar c : reference)
        digits = digits && c.isDigit();
    if (digits)
        return byPlace(objects, reference.toDouble(), error);
    return byName(objects, reference, error);
}

namespace {
// The edit distance, case aside, for "did you mean".
int distance(const QString &a, const QString &b) {
    const QString x = a.toLower(), y = b.toLower();
    QVector<int> row(y.size() + 1);
    for (int j = 0; j <= y.size(); ++j)
        row[j] = j;
    for (int i = 1; i <= x.size(); ++i) {
        int diagonal = row[0];
        row[0] = i;
        for (int j = 1; j <= y.size(); ++j) {
            const int up = row[j];
            row[j] = std::min({row[j] + 1, row[j - 1] + 1, diagonal + (x[i - 1] == y[j - 1] ? 0 : 1)});
            diagonal = up;
        }
    }
    return row[y.size()];
}

// The candidate nearest to what was typed, when it is near enough to be a
// slip; empty otherwise.
QString nearest(const QString &typed, const QStringList &candidates) {
    QString best;
    int bestDistance = 0;
    for (const QString &candidate : candidates) {
        const int d = distance(typed, candidate);
        if (best.isEmpty() || d < bestDistance)
            best = candidate, bestDistance = d;
    }
    const bool contained = !best.isEmpty() && (best.contains(typed, Qt::CaseInsensitive) || typed.contains(best, Qt::CaseInsensitive));
    return bestDistance <= std::max<int>(2, int(typed.size()) / 3) || contained ? best : QString();
}
} // namespace

QString didYouMean(const QString &typed, const QStringList &candidates) {
    const QString best = nearest(typed, candidates);
    return best.isEmpty() ? QString() : QString(" Did you mean \"%1\"?").arg(best);
}

QString slipFor(const QString &typed, const QStringList &candidates) {
    const auto plain = [](const QString &name) {
        QString left;
        for (QChar c : name)
            if (c.isLetter())
                left += c.toLower();
        return left;
    };
    const auto digits = [](const QString &name) {
        QString left;
        for (QChar c : name)
            if (c.isDigit())
                left += c;
        return left;
    };
    const QString word = plain(typed);
    QString best;
    int bestDistance = std::max(1, int(word.size()) / 4) + 1;
    for (const QString &candidate : candidates) {
        // Names told apart by their numbers, or by one letter as "Row A" and "Row B" are, are meant to be.
        if (digits(candidate) != digits(typed) || std::min(word.size(), plain(candidate).size()) < 4)
            continue;
        const QString last = typed.section(' ', -1), other = candidate.section(' ', -1);
        if (typed != last && candidate != other && last.size() == 1 && other.size() == 1 && last.toLower() != other.toLower())
            continue;
        if (const int d = distance(word, plain(candidate)); d < bestDistance)
            best = candidate, bestDistance = d;
    }
    return best;
}

QString findCollection(const Collections &collections, const QString &reference, QString *error) {
    error->clear();
    const QString text = reference.trimmed();
    if (text.startsWith('#') && collectionRow(collections, text.mid(1)) >= 0)
        return text.mid(1);
    const auto parts = [](const QString &path) {
        QStringList names = path.split('/');
        for (QString &name : names)
            name = name.trimmed();
        return names;
    };
    const QStringList wanted = parts(text);
    QStringList keys, paths;
    for (const Collection &collection : collections) {
        const QString path = collectionPath(collections, collection.key);
        if (collection.name == text || parts(path) == wanted) {
            keys << collection.key;
            paths << path;
        }
    }
    if (keys.size() == 1)
        return keys.first();
    // One at the top is named by its name alone, whatever others have it.
    for (qsizetype i = 0; i < keys.size(); ++i)
        if (parts(paths[i]) == wanted && paths.count(paths[i]) == 1)
            return keys[i];
    if (keys.size() > 1)
        *error = QString("%1 collections are named \"%2\"; say which by its path: %3").arg(keys.size()).arg(text, paths.join(", "));
    return {};
}

QString resolveCollection(const Collections &collections, const QString &reference, QString *error) {
    const QString key = findCollection(collections, reference, error);
    if (!key.isEmpty() || !error->isEmpty())
        return key;
    QStringList names;
    for (const Collection &collection : collections)
        names << collection.name;
    *error = QString("there is no collection \"%1\".%2 %3")
                 .arg(reference, didYouMean(reference, names),
                      names.isEmpty() ? QString("The scene has none; the operation \"collection\" makes one")
                                      : "The scene has " + names.mid(0, 20).join(", "));
    return {};
}
