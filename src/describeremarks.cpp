#include "describeremarks.h"

#include <QHash>
#include <QJsonArray>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>
#include <numeric>

#include "describe.h"
#include "describeparts.h"

// What in a description is worth a look; see describeremarks.h. How it is
// told is in describebrief.cpp.

using namespace describing;

namespace {

// The description's objects by their place in the scene's list, with what is
// asked of them over and over taken out of the JSON once.
struct Body {
    QJsonObject json;
    QString key, name, collection;
    int parent = -1;
    // Drawn, with a shape to be somewhere.
    bool there = false;
    bool glows = false;
    float tolerance = describeTolerance;
    Box box;
    float longest() const { return std::max({box.size().x(), box.size().y(), box.size().z()}); }
};

QVector3D vectorOf(const QJsonValue &value) {
    const QJsonArray a = value.toArray();
    return QVector3D(float(a[0].toDouble()), float(a[1].toDouble()), float(a[2].toDouble()));
}

int rowIn(const QJsonValue &ref) { return ref.isObject() ? ref.toObject().value("index").toInt(-1) : -1; }

QVector<Body> bodiesOf(const QJsonObject &description) {
    const QJsonArray objects = description.value("objects").toArray();
    QVector<Body> bodies(objects.size());
    for (int row = 0; row < objects.size(); ++row) {
        Body &body = bodies[row];
        body.json = objects[row].toObject();
        body.key = body.json.value("id").toString();
        body.name = body.json.value("name").toString();
        body.collection = body.json.value("collection").toString();
        body.parent = rowIn(body.json.value("parent"));
        body.glows = body.json.value("material").toObject().value("emission").toDouble() > 0;
        body.tolerance = float(body.json.value("tolerance").toDouble(describeTolerance));
        if (const QJsonObject bounds = body.json.value("bounds").toObject(); !bounds.isEmpty()) {
            body.box.add(vectorOf(bounds.value("min")));
            body.box.add(vectorOf(bounds.value("max")));
            body.there = body.json.value("visible").toBool();
        }
    }
    return bodies;
}

int rootOf(const QVector<Body> &bodies, int row) {
    for (int steps = 0; bodies[row].parent >= 0 && steps < bodies.size(); ++steps)
        row = bodies[row].parent;
    return row;
}

// "Leaf 7" and "Leaf 12" are alike, and so are "Book 3 pages" and "Book 9 pages".
QString pattern(const QString &name) {
    static const QRegularExpression numbers("\\d+(\\.\\d+)*");
    return QString(name).replace(numbers, "#");
}

// Sets joined two by two, each told by one of its own.
struct Groups {
    QVector<int> up;
    explicit Groups(qsizetype count) : up(count) { std::iota(up.begin(), up.end(), 0); }
    int of(int one) {
        while (up[one] != one)
            one = up[one] = up[up[one]];
        return one;
    }
    void join(int a, int b) { up[of(a)] = of(b); }
};

// How far apart two boxes are, 0 when they meet.
float boxDistance(const Box &a, const Box &b) {
    QVector3D away;
    for (int i = 0; i < 3; ++i)
        away[i] = std::max({0.0f, a.min[i] - b.max[i], b.min[i] - a.max[i]});
    return away.length();
}

QString named(const QVector<Body> &bodies, int row) { return QString("%1 [%2]").arg(bodies[row].name).arg(row); }

QString keyOf(const QVector<Body> &bodies, const QString &kind, int a, int b, bool eitherWay = false) {
    QString first = a >= 0 ? bodies[a].key : "-", second = b >= 0 ? bodies[b].key : "-";
    if (eitherWay && second < first)
        std::swap(first, second);
    return kind + ' ' + first + ' ' + second;
}

// Everything the description says, each with its key and its sentence, but
// not yet how likely it is a mistake.
QVector<Finding> findingsOf(const QJsonObject &description, const QVector<Body> &bodies) {
    QVector<Finding> list;
    const auto add = [&](const QString &kind, int a, int b, double amount, const QString &text) {
        Finding one;
        one.kind = kind;
        one.a = a;
        one.b = b;
        one.amount = amount;
        one.key = keyOf(bodies, kind, a, b, kind == "overlaps");
        one.text = text;
        list << one;
    };
    for (const QJsonValue &value : description.value("warnings").toArray()) {
        const QJsonObject warning = value.toObject();
        const QJsonArray about = warning.value("objects").toArray();
        const int a = rowIn(about.at(0)), b = rowIn(about.at(1));
        add("warnings", a, b, 0, warning.value("message").toString());
        list.last().code = warning.value("code").toString();
        list.last().key = keyOf(bodies, "warnings:" + list.last().code, a, b);
    }
    for (int row = 0; row < bodies.size(); ++row) {
        const Body &body = bodies[row];
        if (!body.there)
            continue;
        const QString me = named(bodies, row);
        if (const QJsonObject below = body.json.value("below").toObject();
            !below.isEmpty() && !body.json.value("onFloor").toBool() && body.json.value("restsOn").toArray().isEmpty()) {
            const int under = rowIn(below.value("object"));
            const double gap = below.value("gap").toDouble();
            const QString what = under >= 0 ? named(bodies, under) : QString("the floor");
            if (gap > 0)
                add("floats", row, under, gap, QString("%1 floats %2 above %3").arg(me, gapText(gap), what));
            else
                add("sunk", row, under, -gap, QString("%1 is sunk %2 into %3").arg(me, gapText(-gap), what));
        }
        if (const QJsonObject above = body.json.value("above").toObject(); !above.isEmpty()) {
            const double gap = above.value("gap").toDouble(), height = body.box.size().y();
            const int over = rowIn(above.value("object"));
            if (std::abs(gap) > body.tolerance && std::abs(gap) <= std::max(0.05, 0.1 * height)) {
                if (gap > 0)
                    add("short", row, over, gap, QString("%1 is %2 short of %3 above").arg(me, gapText(gap), named(bodies, over)));
                else
                    add("pokes", row, over, -gap, QString("%1 pokes %2 into %3 above").arg(me, gapText(-gap), named(bodies, over)));
            }
        }
    }
    for (const QJsonValue &value : description.value("relations").toObject().value("overlaps").toArray()) {
        const QJsonObject pair = value.toObject();
        const int a = rowIn(pair.value("a")), b = rowIn(pair.value("b"));
        const double depth = pair.value("depth").toDouble();
        // The smaller is what went into the other.
        const bool swap = bodies[a].longest() > bodies[b].longest();
        const int small = swap ? b : a, large = swap ? a : b;
        add("overlaps", small, large, depth,
            QString("%1 and %2 overlap, %3 deep%4").arg(named(bodies, small), named(bodies, large), gapText(depth),
                                                        pair.contains("madeWith") ? ", one made with the other" : ""));
    }
    return list;
}

// How likely each kind of warning is something to put right.
double warningWeight(const QString &code) {
    static const QHash<QString, double> weights{
        {"recipe", 100}, {"formula", 100}, {"camera-sees-nothing", 95}, {"camera-inside", 90}, {"missing-image", 90}, {"no-such-material", 80}, {"environment-image", 90}, {"boolean", 85},
        {"coincident", 85}, {"zero-size", 85}, {"nothing-in-focus", 80}, {"unknown-field", 80}, {"empty-mesh", 80},
        {"inside-out", 75}, {"cut-short", 70}, {"below-floor", 65}, {"no-camera", 60}, {"flat", 60}, {"curve-folds", 60}, {"text", 60},
        {"studio-light-with-glow", 55}, {"two-suns", 50}, {"image-squeezed", 50}, {"clear-drawn-solid", 60}, {"idle-picture", 55}, {"duplicate-name", 45}, {"no-light", 30}, {"tiny", 30}, {"enormous", 20}};
    return weights.value(code, 50);
}

// The objects its modifiers are given, as a boolean's and a recipe's are.
QVector<int> usedBy(const Body &body) {
    QVector<int> rows;
    for (const QJsonValue &value : body.json.value("modifiers").toArray()) {
        const QJsonObject modifier = value.toObject();
        if (!modifier.value("enabled").toBool())
            continue;
        QJsonArray given{modifier.value("with")};
        for (const QJsonValue &input : modifier.value("inputs").toObject())
            given << input;
        for (const QJsonValue &one : std::as_const(given))
            if (const int row = rowIn(one); row >= 0)
                rows << row;
    }
    return rows;
}

// Weighs the findings, knowing the whole scene.
class Judge {
public:
    Judge(const QJsonObject &description, const QVector<Body> &bodies) : m_bodies(bodies), m_held(bodies.size()), m_nearby(bodies.size()) {
        const QJsonObject relations = description.value("relations").toObject();
        for (const char *kind : {"touching", "overlaps"})
            for (const QJsonValue &value : relations.value(QLatin1String(kind)).toArray())
                meet(rowIn(value.toObject().value("a")), rowIn(value.toObject().value("b")));
        for (int row = 0; row < bodies.size(); ++row)
            for (const QJsonValue &under : bodies[row].json.value("restsOn").toArray())
                meet(row, rowIn(under));
        // What is made with another keeps to it, touching or not.
        for (int row = 0; row < bodies.size(); ++row)
            for (int other : usedBy(bodies[row])) {
                m_made << qMakePair(std::min(row, other), std::max(row, other));
                if (bodies[row].there && bodies[other].there)
                    meet(row, other);
            }
        // What stands on the floor or reaches below it is held, and so is the
        // largest thing, as a scene may have no floor at 0.
        int largest = -1;
        for (int row = 0; row < bodies.size(); ++row) {
            if (!bodies[row].there)
                continue;
            m_members[m_held.of(row)] << row;
            if (bodies[row].box.min.y() <= bodies[row].tolerance)
                m_grounded << m_held.of(row);
            if (largest < 0 || bodies[row].longest() > bodies[largest].longest())
                largest = row;
        }
        if (largest >= 0)
            m_grounded << m_held.of(largest);
    }

    void judge(Finding &one) {
        if (one.kind == "warnings")
            one.weight = warning(one);
        else if (one.kind == "floats")
            floats(one);
        else if (one.kind == "overlaps")
            one.weight = overlap(one);
        else if (one.kind == "short")
            one.weight = shortOf(one);
        else
            // Told of by the overlap as well, which weighs it.
            one.weight = 5;
    }

private:
    void meet(int a, int b) {
        m_held.join(a, b);
        m_nearby[a] << b;
        m_nearby[b] << a;
    }

    // Whether one of the two is made with the other.
    bool made(const Finding &one) const { return m_made.contains(qMakePair(std::min(one.a, one.b), std::max(one.a, one.b))); }

    double warning(const Finding &one) {
        double weight = warningWeight(one.code);
        // One that is hidden is out of the way on purpose, and one that hangs
        // on to what stands on the floor is meant to reach below it.
        if (one.code == "below-floor" && one.a >= 0
            && (!m_bodies[one.a].there || m_members.value(m_held.of(one.a)).size() > 1))
            weight = 10;
        return weight;
    }

    void floats(Finding &one) {
        const int group = m_held.of(one.a);
        one.weight = 5;
        if (m_grounded.contains(group)) {
            if (!m_nearby[one.a].isEmpty())
                one.text += ", held by what it touches";
            return;
        }
        one.loose = true;
        const QVector<int> &members = m_members[group];
        // Told once for all that hang together, by the lowest of them.
        const int lowest = *std::min_element(members.cbegin(), members.cend(), [&](int a, int b) {
            return m_bodies[a].box.min.y() < m_bodies[b].box.min.y();
        });
        if (one.a != lowest)
            return;
        Box all;
        bool glows = true;
        for (int row : members) {
            all.add(m_bodies[row].box);
            glows = glows && m_bodies[row].glows;
        }
        int nearest = one.b;
        double away = one.amount;
        for (int row = 0; row < m_bodies.size(); ++row) {
            if (!m_bodies[row].there || m_held.of(row) == group)
                continue;
            if (const float gap = boxDistance(m_bodies[row].box, all); gap > 0 && gap < away) {
                nearest = row;
                away = gap;
            }
        }
        one.text += " and touches nothing";
        if (members.size() > 1)
            one.text += QString(" but %1 that hang%2 with it").arg(members.size() - 1).arg(members.size() == 2 ? "s" : "");
        if (nearest != one.b)
            one.text += QString("; %1 is %2 away").arg(named(m_bodies, nearest), gapText(away));
        // Something a hair away was meant to touch; something far from
        // everything was put there.
        const QVector3D size = all.size();
        const double share = away / std::max(1e-6f, std::max({size.x(), size.y(), size.z()}));
        one.weight = share < 0.1 ? 80 : share < 0.5 ? 55 : share < 1 ? 42 : 25;
        if (glows)
            one.weight *= 0.5;
        // What has a parent moves with it, whether or not it touches it.
        else if (const int root = rootOf(m_bodies, one.a); root != one.a && !members.contains(root))
            one.weight *= 0.7;
    }

    double overlap(const Finding &one) {
        const Body &small = m_bodies[one.a], &large = m_bodies[one.b];
        if (made(one))
            return 5;
        if (rootOf(m_bodies, one.a) == rootOf(m_bodies, one.b))
            return 5;
        const auto thinnest = [](const Body &body) {
            const QVector3D size = body.box.size();
            return double(std::max(1e-6f, std::min({size.x(), size.y(), size.z()})));
        };
        // Trees go into the ground, however thin it is.
        const QJsonObject below = small.json.value("below").toObject();
        const bool planted = rowIn(below.value("object")) == one.b && below.value("gap").toDouble() < 0;
        const double thin = planted ? thinnest(small) : std::min(thinnest(small), thinnest(large));
        double weight = 20 + 60 * std::min(1.0, one.amount / thin);
        if (planted && one.amount < 0.25 * small.box.size().y())
            weight *= 0.6;
        if (!small.collection.isEmpty() && small.collection == large.collection)
            weight *= 0.55;
        return weight;
    }

    // A leg that stands under a seat and doesn't reach it.
    double shortOf(const Finding &one) {
        if (made(one))
            return 5;
        const Body &leg = m_bodies[one.a], &seat = m_bodies[one.b];
        const bool narrower = leg.box.size().x() * leg.box.size().z() < seat.box.size().x() * seat.box.size().z();
        const bool standsAlone = m_nearby[one.a].size() <= 1;
        return standsAlone && narrower && one.amount <= 0.05 * leg.box.size().y() ? 45 : 10;
    }

    const QVector<Body> &m_bodies;
    // Those that touch, one through another.
    Groups m_held;
    QHash<int, QVector<int>> m_members;
    QSet<int> m_grounded;
    QVector<QSet<int>> m_nearby;
    QSet<QPair<int, int>> m_made;
};

// Has the rules quieten what they accept, as long as it is as it was.
void accept(QVector<Finding> &findings, const QVector<Body> &bodies, const Rules &rules) {
    QHash<QString, double> cases;
    for (const Rule &rule : rules)
        for (auto it = rule.cases.cbegin(); it != rule.cases.cend(); ++it)
            cases.insert(it.key(), it.value());
    if (cases.isEmpty())
        return;
    for (Finding &one : findings) {
        auto known = cases.constFind(one.key);
        if (known == cases.constEnd()) {
            // Sunk into it is the overlap with it, told another way and
            // measured another way.
            one.accepted = one.retold = (one.kind == "sunk" || one.kind == "pokes") && cases.contains(keyOf(bodies, "overlaps", one.a, one.b, true));
            continue;
        }
        const double slack = std::max(0.1 * std::abs(*known), double(one.a >= 0 ? bodies[one.a].tolerance : 0));
        if (std::abs(one.amount - *known) <= slack) {
            one.accepted = true;
            one.weight = 0;
        } else {
            one.was = *known;
            one.weight = std::min(99.0, one.weight + 50);
            one.text += QString(" (accepted at %1)").arg(gapText(*known));
        }
    }
}

// The finding's likes: the same said of things named or grouped alike.
QString alike(const Finding &one, const QVector<Body> &bodies) {
    if (one.was)
        return one.key;
    // "Book" is the first of "Book 1" and "Book 2" as often as not.
    static const QRegularExpression last("[\\s_.-]*#$");
    const auto side = [&](int row) { return row < 0 ? QString("-") : pattern(bodies[row].name).remove(last); };
    return one.kind + one.code + '|' + side(one.a) + '|' + (one.kind == "warnings" ? QString() : side(one.b));
}

QVector<Remark> remarksOf(const QVector<Finding> &findings, const QVector<Body> &bodies) {
    QVector<Remark> remarks;
    QHash<QString, int> placeOf;
    for (int i = 0; i < findings.size(); ++i) {
        const Finding &one = findings[i];
        if (one.accepted)
            continue;
        const QString key = alike(one, bodies);
        if (!placeOf.contains(key)) {
            placeOf.insert(key, int(remarks.size()));
            remarks << Remark{one.kind, {}, 0, {}};
        }
        remarks[placeOf.value(key)].findings << i;
    }
    for (Remark &remark : remarks) {
        std::stable_sort(remark.findings.begin(), remark.findings.end(),
                         [&](int a, int b) { return findings[a].weight > findings[b].weight; });
        const Finding &worst = findings[remark.findings.first()];
        remark.weight = worst.weight;
        remark.text = worst.text;
        // Only those as likely wrong are told of with it.
        const auto same = std::count_if(remark.findings.cbegin(), remark.findings.cend(),
                                        [&](int i) { return (findings[i].weight >= worthALook) == (worst.weight >= worthALook); });
        if (same > 1)
            remark.text += QString(", and %1 more like it").arg(same - 1);
    }
    std::stable_sort(remarks.begin(), remarks.end(), [](const Remark &a, const Remark &b) { return a.weight > b.weight; });
    return remarks;
}

// The things a scene is made of, at most about this many, a collection opened
// into those in it while there is room.
constexpr int mostThings = 20;

class Things {
public:
    Things(const QVector<Body> &bodies, const QSet<int> &rows) : m_bodies(bodies) {
        for (int row = 0; row < bodies.size(); ++row)
            if (rows.contains(row) && bodies[row].json.value("bounds").isObject())
                m_rows << row;
    }

    QVector<Thing> list() const {
        QVector<Thing> things = under(QString(), m_rows);
        for (;;) {
            // The collection with the most in it is opened first.
            int widest = -1;
            QVector<Thing> opened;
            for (int i = 0; i < things.size(); ++i) {
                if (!things[i].ask.startsWith("--collection") || (widest >= 0 && things[i].rows.size() <= things[widest].rows.size()))
                    continue;
                if (!holdsCollections(things[i]))
                    continue;
                const QVector<Thing> inside = under(things[i].name, things[i].rows);
                if (things.size() - 1 + inside.size() > mostThings)
                    continue;
                widest = i;
                opened = inside;
            }
            if (widest < 0)
                return things.size() > mostThings ? alikeTogether(things) : things;
            things.remove(widest);
            for (const Thing &one : std::as_const(opened))
                things.insert(widest++, one);
        }
    }

private:
    // A wood of twenty trees, each a parent with its crown, is one thing too.
    static QVector<Thing> alikeTogether(const QVector<Thing> &things) {
        QVector<Thing> together;
        QHash<QString, int> placeOf;
        QHash<int, int> counts;
        for (const Thing &thing : things) {
            const QString key = pattern(thing.name);
            if (!key.contains('#') || !placeOf.contains(key)) {
                placeOf.insert(key, int(together.size()));
                together << thing;
                continue;
            }
            const int at = placeOf.value(key);
            together[at].rows << thing.rows;
            ++counts[at];
        }
        for (auto it = counts.cbegin(); it != counts.cend(); ++it)
            together[it.key()].name += QString(" and %1 like it").arg(it.value());
        return together;
    }

    bool holdsCollections(const Thing &thing) const {
        return std::any_of(thing.rows.cbegin(), thing.rows.cend(), [&](int row) { return m_bodies[row].collection != thing.name; });
    }

    // What is directly in the collection of that path, or in none.
    QVector<Thing> under(const QString &path, const QVector<int> &rows) const {
        QVector<Thing> things;
        QHash<QString, int> placeOf;
        const auto put = [&](const QString &key, const QString &name, const QString &ask, int row) {
            if (!placeOf.contains(key)) {
                placeOf.insert(key, int(things.size()));
                things << Thing{name, ask, {}};
            }
            things[placeOf.value(key)].rows << row;
        };
        for (int row : rows) {
            QString inner = m_bodies[row].collection;
            if (!path.isEmpty())
                inner = inner == path ? QString() : inner.mid(path.size() + 3);
            if (!inner.isEmpty()) {
                const QString first = inner.section(" / ", 0, 0), whole = path.isEmpty() ? first : path + " / " + first;
                put("c" + whole, whole, "--collection \"" + whole + "\"", row);
                continue;
            }
            const int root = rootOf(m_bodies, row);
            if (root != row || m_bodies[row].json.value("children").toArray().size() > 0)
                put(QString("p%1").arg(root), m_bodies[root].name, QString("--tree %1").arg(root), row);
            else
                put("n" + pattern(m_bodies[row].name).section('#', 0, 0), m_bodies[row].name, QString("--object %1").arg(row), row);
        }
        return things;
    }

    const QVector<Body> &m_bodies;
    QVector<int> m_rows;
};

QSet<int> scopeOf(const QVector<int> &rows, qsizetype count) {
    if (!rows.isEmpty())
        return QSet<int>(rows.cbegin(), rows.cend());
    QSet<int> all;
    for (int row = 0; row < count; ++row)
        all << row;
    return all;
}

} // namespace

QStringList findingKinds() { return {"floats", "sunk", "short", "pokes", "overlaps", "warnings"}; }

QStringList listKinds() { return findingKinds() + QStringList{"touches", "objects", "view", "accepted"}; }

SceneReading readScene(const QJsonObject &description, const Rules &rules, const QVector<int> &scope) {
    const QVector<Body> bodies = bodiesOf(description);
    const QSet<int> asked = scopeOf(scope, bodies.size());
    SceneReading reading;
    Judge judge(description, bodies);
    for (Finding &one : findingsOf(description, bodies)) {
        // What is said of the scene as a whole is said whatever is asked for.
        if (one.a >= 0 && !asked.contains(one.a) && !asked.contains(one.b))
            continue;
        judge.judge(one);
        reading.findings << one;
    }
    accept(reading.findings, bodies, rules);
    reading.remarks = remarksOf(reading.findings, bodies);
    reading.things = Things(bodies, asked).list();
    return reading;
}

QSet<QString> quietOf(const SceneReading &reading) {
    QSet<QString> quiet;
    for (const Finding &one : reading.findings)
        if (one.accepted)
            quiet << (one.kind == "warnings" ? one.text : QString("%1 %2 %3").arg(one.kind).arg(std::min(one.a, one.b)).arg(std::max(one.a, one.b)));
    return quiet;
}

int acceptedCases(const SceneReading &reading) {
    return int(std::count_if(reading.findings.cbegin(), reading.findings.cend(), [](const Finding &one) { return one.accepted && !one.retold; }));
}

QMap<QString, double> casesFor(const Rule &rule, const QJsonObject &description, const QSet<int> &rows) {
    const QVector<Body> bodies = bodiesOf(description);
    QMap<QString, double> cases;
    for (const Finding &one : findingsOf(description, bodies)) {
        if (rule.what != "all" && one.kind != rule.what)
            continue;
        const bool about = rows.contains(one.a) || (one.b >= 0 && rows.contains(one.b));
        if (!about && !(rule.object.isEmpty() && rule.collection.isEmpty()))
            continue;
        if (!rule.with.isEmpty() && !((one.a >= 0 && bodies[one.a].key == rule.with) || (one.b >= 0 && bodies[one.b].key == rule.with)))
            continue;
        cases.insert(one.key, one.amount);
    }
    return cases;
}

QJsonObject onlyRows(QJsonObject description, const QVector<int> &rows) {
    const QSet<int> asked(rows.cbegin(), rows.cend());
    QJsonArray objects;
    for (const QJsonValue &object : description.value("objects").toArray())
        if (asked.contains(object.toObject().value("index").toInt()))
            objects << object;
    description.insert("objects", objects);
    QJsonObject relations = description.value("relations").toObject();
    for (const QString kind : {"overlaps", "touching"}) {
        QJsonArray pairs;
        for (const QJsonValue &pair : relations.value(kind).toArray())
            if (asked.contains(rowIn(pair.toObject().value("a"))) || asked.contains(rowIn(pair.toObject().value("b"))))
                pairs << pair;
        relations.insert(kind, pairs);
    }
    description.insert("relations", relations);
    return description;
}
