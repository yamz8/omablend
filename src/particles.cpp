#include "particles.h"

#include <QJsonArray>

#include <algorithm>
#include <cmath>

#include "backend.h"
#include "sceneindex.h"

namespace {
// Every number a set has, for the file, the operation and its bounds.
struct Number {
    const char *name;
    float Particles::*field;
    float low, high;
};
const Number numbers[] = {
    {"life", &Particles::life, 0.01f, 1000},
    {"lifeSpread", &Particles::lifeSpread, 0, 1},
    {"speed", &Particles::speed, 0, 1000},
    {"speedSpread", &Particles::speedSpread, 0, 1},
    {"cone", &Particles::cone, 0, 180},
    {"inherit", &Particles::inherit, -2, 2},
    {"gravity", &Particles::gravity, -10, 10},
    {"turbulence", &Particles::turbulence, 0, 100},
    {"turbulenceSize", &Particles::turbulenceSize, 0.001f, 1000},
    {"drag", &Particles::drag, 0, 1000},
    {"bounce", &Particles::bounce, 0, 1},
    {"friction", &Particles::friction, 0, 10},
    {"size", &Particles::size, 0, 1000},
    {"sizeSpread", &Particles::sizeSpread, 0, 1},
    {"glow", &Particles::glow, 0, 1000},
    {"opacity", &Particles::opacity, 0, 0.99f},
    {"roughness", &Particles::roughness, 0, 1},
    {"metallic", &Particles::metallic, 0, 1},
    {"transmission", &Particles::transmission, 0, 1},
    {"streak", &Particles::streak, 0, 10},
    {"spin", &Particles::spin, 0, 100},
};

struct Word {
    const char *name;
    int value;
};
const Word emits[] = {{"surface", int(Particles::Emit::Surface)}, {"volume", int(Particles::Emit::Volume)}, {"point", int(Particles::Emit::Point)}};
const Word hits[] = {{"bounce", int(Particles::Hit::Bounce)}, {"stick", int(Particles::Hit::Stick)}, {"die", int(Particles::Hit::Die)}};
const Word looks[] = {{"ball", int(Particles::Look::Ball)},     {"streak", int(Particles::Look::Streak)}, {"flake", int(Particles::Look::Flake)},
                      {"square", int(Particles::Look::Square)}, {"puff", int(Particles::Look::Puff)},     {"copies", int(Particles::Look::Copies)}};
const Word borns[] = {{"splash", int(Particles::Born::Splash)}, {"burst", int(Particles::Born::Burst)}, {"trail", int(Particles::Born::Trail)}};

template <size_t N>
QString nameIn(const Word (&words)[N], int value) {
    for (const Word &word : words)
        if (word.value == value)
            return QLatin1String(word.name);
    return {};
}
template <size_t N>
QString listed(const Word (&words)[N]) {
    QStringList names;
    for (const Word &word : words)
        names << QLatin1String(word.name);
    return names.mid(0, names.size() - 1).join(", ") + " or " + names.last();
}

// What those born of others start as, where that isn't as an object's own do.
Particles usualOf(Particles::Born born) {
    Particles usual;
    usual.born = born;
    if (born == Particles::Born::Own)
        return usual;
    usual.name = bornName(born);
    usual.count = born == Particles::Born::Trail ? 0 : 6;
    usual.rate = 30;
    usual.life = 0.4f;
    usual.speed = born == Particles::Born::Trail ? 0 : 1;
    usual.onHit = Particles::Hit::Die;
    return usual;
}

QJsonValue shortNumber(float value) { return QString::number(double(value), 'g', 7).toDouble(); }

bool colorFrom(const QJsonValue &value, QColor *color) {
    const QColor read(value.toString());
    if (!value.isString() || !read.isValid() || !value.toString().startsWith('#'))
        return false;
    *color = read;
    return true;
}
} // namespace

QString lookName(Particles::Look look) { return nameIn(looks, int(look)); }
QString bornName(Particles::Born born) { return nameIn(borns, int(born)); }

float Particles::ownCone() const {
    if (cone >= 0)
        return cone;
    if (born == Born::Splash)
        return direction.isNull() ? 60 : 20;
    if (!direction.isNull())
        return 0;
    // From a point or from inside there is no surface to leave: every way.
    return born == Born::Own && emitFrom == Emit::Surface ? 0 : 180;
}

double Particles::aliveAtMost() const {
    const double longest = double(life) * (1 + double(lifeSpread));
    return count > 0 ? count : rate * longest + 1;
}

const Particles *Particles::bornOf(Born kind) const {
    for (const Particles &one : children)
        if (one.born == kind)
            return &one;
    return nullptr;
}

bool Particles::operator==(const Particles &o) const {
    return name == o.name && emitFrom == o.emitFrom && look == o.look && color == o.color && colors == o.colors && colorOverLife == o.colorOverLife
        && glowOverLife == o.glowOverLife && opacityOverLife == o.opacityOverLife && glow == o.glow && opacity == o.opacity && roughness == o.roughness
        && metallic == o.metallic && transmission == o.transmission && streak == o.streak && ahead == o.ahead && showEmitter == o.showEmitter && size == o.size && sizeSpread == o.sizeSpread
        && copies == o.copies && sameMotion(o) && children == o.children;
}

// The size counts, as large ones touch things sooner; what comes of that is
// for whoever asks to add for copies, whose object has a size too.
bool Particles::sameMotion(const Particles &o) const {
    return born == o.born && emitFrom == o.emitFrom && where == o.where && part == o.part && rate == o.rate && count == o.count && from == o.from && to == o.to
        && life == o.life && lifeSpread == o.lifeSpread && speed == o.speed && speedSpread == o.speedSpread && direction == o.direction && cone == o.cone
        && inherit == o.inherit && gravity == o.gravity && wind == o.wind && turbulence == o.turbulence && turbulenceSize == o.turbulenceSize
        && drag == o.drag && over == o.over && onHit == o.onHit && bounce == o.bounce && friction == o.friction && spin == o.spin && seed == o.seed
        && children.size() == o.children.size()
        && (over.isEmpty() || (ownSize() == o.ownSize() && sizeSpread == o.sizeSpread && look == o.look && copies == o.copies))
        && std::equal(children.cbegin(), children.cend(), o.children.cbegin(), [](const Particles &a, const Particles &b) { return a.sameMotion(b); });
}

QJsonObject particlesToJson(const Particles &one) {
    const Particles usual = usualOf(one.born);
    const bool own = one.born == Particles::Born::Own;
    QJsonObject json;
    if (own)
        json["name"] = one.name;
    // How many is always told, one way or the other.
    if (one.count > 0)
        json["count"] = one.count;
    else
        json["rate"] = shortNumber(float(one.rate));
    if (own) {
        if (one.emitFrom != usual.emitFrom)
            json["emitFrom"] = nameIn(emits, int(one.emitFrom));
        if (!one.where.isEmpty())
            json["where"] = one.where;
        if (!one.part.isEmpty())
            json["part"] = one.part;
        if (one.from != Particles::unset)
            json["from"] = one.from;
        if (one.to != Particles::unset)
            json["to"] = one.to;
        if (!one.showEmitter)
            json["showEmitter"] = false;
        if (one.seed != usual.seed)
            json["seed"] = one.seed;
        if (!one.over.isEmpty()) {
            QJsonArray over;
            for (const QString &key : one.over)
                over << key;
            json["over"] = over;
        }
    }
    for (const Number &number : numbers)
        if (one.*number.field != usual.*number.field)
            json[QLatin1String(number.name)] = shortNumber(one.*number.field);
    const auto vector = [](const QVector3D &v) { return QJsonArray{shortNumber(v.x()), shortNumber(v.y()), shortNumber(v.z())}; };
    if (!one.direction.isNull())
        json["direction"] = vector(one.direction);
    if (!one.wind.isNull())
        json["wind"] = vector(one.wind);
    if (one.onHit != usual.onHit)
        json["onHit"] = nameIn(hits, int(one.onHit));
    if (one.look != usual.look)
        json["look"] = lookName(one.look);
    if (!one.copies.isEmpty())
        json["copies"] = one.copies;
    if (one.color.isValid())
        json["color"] = one.color.name();
    if (one.ahead)
        json["ahead"] = true;
    const auto palette = [&](const char *name, const QVector<QColor> &list) {
        QJsonArray all;
        for (const QColor &color : list)
            all << color.name();
        if (!all.isEmpty())
            json[QLatin1String(name)] = all;
    };
    palette("colors", one.colors);
    palette("colorOverLife", one.colorOverLife);
    const auto shares = [&](const char *name, const QVector<float> &list) {
        QJsonArray all;
        for (const float share : list)
            all << shortNumber(share);
        if (!all.isEmpty())
            json[QLatin1String(name)] = all;
    };
    shares("sizeOverLife", one.sizeOverLife);
    shares("glowOverLife", one.glowOverLife);
    shares("opacityOverLife", one.opacityOverLife);
    for (const Particles &child : one.children)
        json[bornName(child.born)] = particlesToJson(child);
    return json;
}

bool particlesFromJson(const QJsonObject &json, Particles *one, QString *why) {
    const auto refuse = [&](const QString &text) {
        if (why)
            *why = text;
        return false;
    };
    const bool own = one->born == Particles::Born::Own;
    const Particles usual = usualOf(one->born);
    static const QStringList ownOnly{"name", "emitFrom", "where", "part", "from", "to", "showEmitter", "seed", "over", "splash", "burst", "trail"};
    if (json.contains("rate") && json.contains("count"))
        return refuse(QStringLiteral("rate is how many a second and count how many in all: give one"));
    if (one->born == Particles::Born::Trail ? json.contains("count") : !own && json.contains("rate"))
        return refuse(one->born == Particles::Born::Trail ? QStringLiteral("a trail has a rate, so many a second behind each, and no count")
                                                          : QStringLiteral("a %1 has a count, so many at each, and no rate").arg(bornName(one->born)));
    int palettes = 0;
    for (const char *field : {"color", "colors", "colorOverLife"})
        palettes += json.contains(QLatin1String(field)) && !json.value(QLatin1String(field)).isNull();
    if (palettes > 1)
        return refuse(QStringLiteral("color is one for all, colors one of them for each, and colorOverLife what each goes through: give one of the three"));
    for (auto it = json.begin(); it != json.end(); ++it) {
        const QString field = it.key();
        const QJsonValue value = it.value();
        // Nothing for a value puts it back as it starts.
        const bool none = value.isNull();
        if (!own && ownOnly.contains(field))
            return refuse(field == "over" ? QStringLiteral("a %1 hits what the ones it is born of hit, so it has no over of its own").arg(bornName(one->born))
                                          : QStringLiteral("a %1 has no %2").arg(bornName(one->born), field));
        const auto number = std::find_if(std::begin(numbers), std::end(numbers), [&](const Number &n) { return field == QLatin1String(n.name); });
        if (number != std::end(numbers)) {
            const double given = value.isDouble() ? value.toDouble() : qQNaN();
            if (!none && !(given >= double(number->low) && given <= double(number->high)))
                return refuse(QStringLiteral("%1 must be a number from %2 to %3").arg(field, QString::number(double(number->low)), QString::number(double(number->high))));
            one->*(number->field) = none ? usual.*(number->field) : float(given);
            continue;
        }
        const auto whole = [&](double low, double high, int unset, int *into) {
            const double given = value.isDouble() ? value.toDouble() : qQNaN();
            if (none)
                *into = unset;
            else if (given >= low && given <= high && given == std::floor(given))
                *into = int(given);
            else
                return refuse(QStringLiteral("%1 must be a whole number from %2 to %3").arg(field, QString::number(low, 'f', 0), QString::number(high, 'f', 0)));
            return true;
        };
        const auto word = [&](const auto &words, int start, int *into) {
            if (none) {
                *into = start;
                return true;
            }
            for (const Word &w : words)
                if (value.toString() == QLatin1String(w.name)) {
                    *into = w.value;
                    return true;
                }
            return refuse(QStringLiteral("%1 must be %2").arg(field, listed(words)));
        };
        const auto vector = [&](QVector3D *into) {
            const QJsonArray list = value.toArray();
            QVector3D v;
            for (int a = 0; a < 3 && list.size() == 3; ++a)
                v[a] = list[a].isDouble() ? float(list[a].toDouble()) : float(qQNaN());
            if (!none && (list.size() != 3 || !std::isfinite(v.length()) || v.length() > 1e6f))
                return refuse(QStringLiteral("%1 must be three numbers [x, y, z]").arg(field));
            *into = v;
            return true;
        };
        const auto shares = [&](QVector<float> *into) {
            into->clear();
            const QJsonArray list = value.toArray();
            for (const QJsonValue &v : list)
                *into << (v.isDouble() ? float(v.toDouble()) : -1);
            if (!none && (list.isEmpty() || list.size() > 32 || std::any_of(into->cbegin(), into->cend(), [](float v) { return !(v >= 0 && v <= 1000); })))
                return refuse(QStringLiteral("%1 must be a list of up to 32 numbers from 0, as [0, 1, 1, 0], from its birth to its end").arg(field));
            return true;
        };
        const auto palette = [&](QVector<QColor> *into) {
            into->clear();
            const QJsonArray list = value.toArray();
            for (const QJsonValue &v : list) {
                QColor color;
                if (!colorFrom(v, &color))
                    return refuse(QStringLiteral("%1 must be a list of colours, [\"#rrggbb\", ...]").arg(field));
                *into << color;
            }
            if (!none && (list.isEmpty() || list.size() > 32))
                return refuse(QStringLiteral("%1 must be a list of 1 to 32 colours, [\"#rrggbb\", ...]").arg(field));
            return true;
        };
        const auto flag = [&](bool start, bool *into) {
            if (!none && !value.isBool())
                return refuse(QStringLiteral("%1 must be true or false").arg(field));
            *into = value.toBool(start);
            return true;
        };
        if (field == "name") {
            const QString name = value.toString().trimmed();
            if (!value.isString() || name.isEmpty() || name.size() > 100)
                return refuse(QStringLiteral("name must be 1 to 100 characters"));
            one->name = name;
        } else if (field == "rate") {
            const double given = none ? usual.rate : value.isDouble() ? value.toDouble() : qQNaN();
            const double high = own ? 1e8 : maxTrailRate;
            if (!(given > 0 && given <= high))
                return refuse(QStringLiteral("rate must be a number above 0 and at most %1, so many a second").arg(QString::number(high, 'f', 0)));
            one->rate = given;
            one->count = 0;
        } else if (field == "count") {
            if (!whole(1, own ? maxParticles : maxBornAtEach, usual.count, &one->count))
                return false;
        } else if (field == "emitFrom") {
            int found = 0;
            if (!word(emits, int(usual.emitFrom), &found))
                return false;
            one->emitFrom = Particles::Emit(found);
        } else if (field == "onHit") {
            int found = 0;
            if (!word(hits, int(usual.onHit), &found))
                return false;
            one->onHit = Particles::Hit(found);
        } else if (field == "look") {
            int found = 0;
            if (!word(looks, int(usual.look), &found))
                return false;
            one->look = Particles::Look(found);
            if (one->look != Particles::Look::Copies)
                one->copies.clear();
        } else if (field == "copies") {
            if (!none && !isId(value.toString()))
                return refuse(QStringLiteral("copies must be an object's id"));
            one->copies = value.toString();
            // It is what they look like, so nothing else need be said.
            if (!none)
                one->look = Particles::Look::Copies;
            else if (one->look == Particles::Look::Copies)
                one->look = usual.look;
        } else if (field == "where" || field == "part") {
            if (!none && !value.isString())
                return refuse(QStringLiteral("%1 must be a name").arg(field));
            (field == "where" ? one->where : one->part) = value.toString();
        } else if (field == "from" || field == "to") {
            if (!whole(-100000, 100000, Particles::unset, field == "from" ? &one->from : &one->to))
                return false;
        } else if (field == "seed") {
            if (!whole(0, 1e9, usual.seed, &one->seed))
                return false;
        } else if (field == "over") {
            one->over.clear();
            for (const QJsonValue &v : value.toArray()) {
                if (!isId(v.toString()))
                    return refuse(QStringLiteral("over must be a list of objects' ids"));
                if (!one->over.contains(v.toString()))
                    one->over << v.toString();
            }
            if (!none && !value.isArray())
                return refuse(QStringLiteral("over must be a list of objects' ids"));
        } else if (field == "direction") {
            if (!vector(&one->direction))
                return false;
        } else if (field == "wind") {
            if (!vector(&one->wind))
                return false;
        } else if (field == "showEmitter") {
            if (!flag(true, &one->showEmitter))
                return false;
        } else if (field == "ahead") {
            if (!flag(false, &one->ahead))
                return false;
        } else if (field == "color") {
            one->color = QColor();
            if (!none && !colorFrom(value, &one->color))
                return refuse(QStringLiteral("color must be a colour as \"#rrggbb\""));
            one->colors.clear(), one->colorOverLife.clear();
        } else if (field == "colors") {
            if (!palette(&one->colors))
                return false;
            one->color = QColor(), one->colorOverLife.clear();
        } else if (field == "colorOverLife") {
            if (!palette(&one->colorOverLife))
                return false;
            one->color = QColor(), one->colors.clear();
        } else if (field == "sizeOverLife") {
            if (!shares(&one->sizeOverLife))
                return false;
        } else if (field == "glowOverLife") {
            if (!shares(&one->glowOverLife))
                return false;
        } else if (field == "opacityOverLife") {
            if (!shares(&one->opacityOverLife))
                return false;
        } else if (field == "splash" || field == "burst" || field == "trail") {
            const Particles::Born born = field == "splash" ? Particles::Born::Splash : field == "burst" ? Particles::Born::Burst : Particles::Born::Trail;
            const auto at = std::find_if(one->children.begin(), one->children.end(), [&](const Particles &child) { return child.born == born; });
            if (none) {
                if (at != one->children.end())
                    one->children.erase(at);
                continue;
            }
            if (!value.isObject())
                return refuse(QStringLiteral("%1 must be settings of its own, as {\"count\": 5, \"size\": 0.01}, or null for none").arg(field));
            Particles child = at != one->children.end() ? *at : usualOf(born);
            QString inner;
            if (!particlesFromJson(value.toObject(), &child, &inner))
                return refuse(field + ": " + inner);
            if (at != one->children.end()) {
                *at = child;
            } else {
                // In one order, so that saying the same makes the same file.
                const auto place = std::find_if(one->children.begin(), one->children.end(), [&](const Particles &had) { return had.born > born; });
                one->children.insert(place, child);
            }
        } else {
            return refuse(QStringLiteral("particles have no field \"%1\"").arg(field));
        }
    }
    if (one->look == Particles::Look::Copies && one->copies.isEmpty())
        return refuse(QStringLiteral("copies must name the object they are copies of"));
    if (one->from != Particles::unset && one->to != Particles::unset && one->to < one->from)
        return refuse(QStringLiteral("to (%1) is before from (%2)").arg(one->to).arg(one->from));
    if (const double most = one->aliveAtMost(); own && most > maxParticles + 1.0)
        return refuse(QStringLiteral("a rate of %1 a second for up to %2 seconds each is about %3 alive at once, and %4 is the most: give a lower rate or a shorter life")
                          .arg(QString::number(one->rate), QString::number(double(one->life) * (1 + double(one->lifeSpread)), 'g', 3), QString::number(most, 'f', 0), QString::number(maxParticles)));
    // How many a trail leaves is known beforehand as well, unlike how often
    // something is hit.
    if (const Particles *trail = own ? one->bornOf(Particles::Born::Trail) : nullptr) {
        const double behind = trail->rate * double(trail->life), most = one->aliveAtMost() * behind;
        if (most > maxParticles)
            return refuse(QStringLiteral("trail: about %1 behind each of up to %2 is about %3 alive at once, and %4 is the most: give the trail a lower rate or a shorter life, or have fewer that leave one")
                              .arg(QString::number(behind, 'g', 6), QString::number(one->aliveAtMost(), 'f', 0), QString::number(most, 'f', 0), QString::number(maxParticles)));
    }
    return true;
}

void exchangeParticles(QVector<Particles> *sets, const QHash<QString, QString> &keys) {
    for (Particles &set : *sets) {
        for (QString &key : set.over)
            key = keys.value(key, key);
        set.copies = keys.value(set.copies, set.copies);
        exchangeParticles(&set.children, keys);
    }
}

QJsonObject particlesNamed(QJsonObject json, const std::function<QString(const QString &)> &nameOf) {
    if (json.contains("copies"))
        json["copies"] = nameOf(json.value("copies").toString());
    if (json.contains("over")) {
        QJsonArray names;
        for (const QJsonValue &key : json.value("over").toArray())
            names << nameOf(key.toString());
        json["over"] = names;
    }
    for (const char *child : {"splash", "burst", "trail"})
        if (const QString field = QLatin1String(child); json.contains(field))
            json[field] = particlesNamed(json.value(field).toObject(), nameOf);
    return json;
}

bool onlyEmits(const SceneObject &object) {
    return std::any_of(object.particles.cbegin(), object.particles.cend(), [](const Particles &one) { return !one.showEmitter; });
}

bool particlesSeen(const SceneObject &shown) { return !shown.particles.isEmpty() && (shown.visible || (shown.outlined && onlyEmits(shown))); }
