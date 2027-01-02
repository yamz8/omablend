#include "describeparts.h"

#include <QHash>
#include <QJsonArray>
#include <QStringList>
#include <algorithm>
#include <cmath>
#include <unordered_set>

#include "backend.h"
#include "describe.h"

// The description in words.

using namespace describing;

namespace describing {

QString num(double value) {
    const double rounded = std::round(value * 1000) / 1000;
    return QString::number(rounded == 0 ? 0.0 : rounded);
}

QString gapText(double value) {
    return std::abs(value) < 0.01 ? QString::number(std::round(value * 1e5) / 1e5, 'g', 4) : num(value);
}

QString lensText(const QJsonObject &camera) {
    return camera.contains("height") ? "no perspective, height " + num(camera.value("height").toDouble())
                                     : "field of view " + num(camera.value("fieldOfView").toDouble());
}

QString vecText(const QJsonValue &value) {
    const QJsonArray a = value.toArray();
    QStringList parts;
    for (const QJsonValue &c : a)
        parts << num(c.toDouble());
    return parts.join(' ');
}

QString sizeText(const QJsonValue &value) {
    const QJsonArray a = value.toArray();
    return QString("%1 × %2 × %3").arg(num(a[0].toDouble()), num(a[1].toDouble()), num(a[2].toDouble()));
}

} // namespace describing

namespace {

// A blend's parts by name, and what each is as long as they are few: that is
// what a change to one begins from.
QString blendText(const QJsonObject &blend) {
    const QJsonArray parts = blend.value("parts").toArray();
    constexpr int inFull = 12, most = 60;
    QStringList each;
    for (const QJsonValue &value : parts) {
        if (each.size() >= most) {
            each << QString("and %1 more").arg(parts.size() - most);
            break;
        }
        const QJsonObject part = value.toObject();
        QString text = part.value("name").toString();
        if (part.contains("hidden"))
            text += " (can't be seen)";
        for (const char *field : {"cut", "flat"})
            if (part.contains(field))
                text += QString(" ") + field;
        if (parts.size() <= inFull) {
            for (const char *field : {"ball", "box", "from", "to", "points", "radius", "round", "at", "rotation", "soft", "mirror"}) {
                const QJsonValue number = part.value(field);
                if (QString(field) == "points" && number.isArray())
                    text += QString(" through %1 points").arg(number.toArray().size());
                else if (!number.isUndefined())
                    text += QString(" %1 %2").arg(field, number.isArray() ? vecText(number) : number.isString() ? number.toString() : num(number.toDouble()));
            }
        }
        each << text;
    }
    return QString("blend, soft %1, detail %2, of %3 part%4: %5")
        .arg(num(blend.value("soft").toDouble())).arg(blend.value("detail").toDouble()).arg(parts.size()).arg(parts.size() == 1 ? "" : "s", each.join("; "));
}

QVector3D toVector(const QJsonValue &value) {
    const QJsonArray a = value.toArray();
    return QVector3D(float(a[0].toDouble()), float(a[1].toDouble()), float(a[2].toDouble()));
}

QString refsText(const QJsonArray &refs) {
    QStringList names;
    for (const QJsonValue &r : refs)
        names << refText(r);
    return names.join(", ");
}

} // namespace

namespace describing {

QString headText(const QJsonObject &d) {
    QString head = QString("%1 at frame %2").arg(d.value("file").toString()).arg(d.value("frame").toInt());
    if (d.value("bounds").isObject()) {
        const QJsonObject b = d.value("bounds").toObject();
        head += QString(": visible meshes span %1, x %2 to %3, y %4 to %5, z %6 to %7")
                    .arg(sizeText(b.value("size")))
                    .arg(num(b.value("min").toArray()[0].toDouble()), num(b.value("max").toArray()[0].toDouble()),
                         num(b.value("min").toArray()[1].toDouble()), num(b.value("max").toArray()[1].toDouble()),
                         num(b.value("min").toArray()[2].toDouble()), num(b.value("max").toArray()[2].toDouble()));
    } else {
        head += ": no visible mesh";
    }
    return head;
}

QStringList stageText(const QJsonObject &d) {
    QStringList lines;
    const QJsonArray lights = d.value("lights").toArray();
    if (!lights.isEmpty()) {
        QStringList names;
        for (const QJsonValue &value : lights) {
            const QJsonObject l = value.toObject();
            names << QString("%1 %2 %3%4").arg(refText(l), l.value("kind").toString(), num(l.value("strength").toDouble()),
                                               l.value("visible").toBool() ? "" : " hidden");
        }
        lines << "lights " + names.join(", ");
    }
    if (const QJsonObject picture = d.value("picture").toObject(); picture.value("exposure").toDouble() != 0
        || picture.value("view").toString() != "standard" || picture.value("whiteBalance").toDouble() != PictureView::neutral)
        lines << QString("picture %1, exposure %2 stops, white balance %3 K")
                     .arg(picture.value("view").toString(), num(picture.value("exposure").toDouble()),
                          num(picture.value("whiteBalance").toDouble()));
    if (const double shutter = d.value("picture").toObject().value("shutter").toDouble(); shutter > 0)
        lines << QString("shutter open for %1 of a frame: renders blur what moves").arg(num(shutter));
    const QJsonObject environment = d.value("environment").toObject();
    if (environment.value("kind").toString() != "studio" || environment.value("strength").toDouble() != 1
        || environment.value("rotation").toDouble() != 0 || environment.value("visible").toBool()) {
        QString line = "environment " + environment.value("kind").toString();
        if (environment.contains("image"))
            line += " " + environment.value("image").toString();
        if (environment.contains("sunHeight"))
            line += " sun " + num(environment.value("sunHeight").toDouble()) + " degrees up";
        line += QString(", strength %1, rotation %2").arg(num(environment.value("strength").toDouble()),
                                                           num(environment.value("rotation").toDouble()));
        if (environment.value("visible").toBool())
            line += ", visible";
        lines << line;
        const QJsonObject sun = environment.value("sun").toObject();
        if (!sun.isEmpty())
            lines << QString("  its sun shines %1, %2, brightness %3")
                         .arg(vecText(sun.value("direction")), sun.value("color").toString(),
                              num(sun.value("brightness").toDouble()));
    }
    const QJsonObject animation = d.value("animation").toObject();
    if (animation.value("animatedObjects").toInt() > 0)
        lines << QString("animation frames %1-%2 at %3 fps, %4 animated")
                     .arg(animation.value("first").toInt())
                     .arg(animation.value("last").toInt())
                     .arg(animation.value("fps").toInt())
                     .arg(animation.value("animatedObjects").toInt());
    QStringList cuts;
    for (const QJsonValue &value : animation.value("cuts").toArray())
        cuts << QString("to %1 at %2").arg(value.toObject().value("camera").toObject().value("name").toString())
                    .arg(value.toObject().value("frame").toInt());
    if (!cuts.isEmpty())
        lines << "cuts " + cuts.join(", ");
    return lines;
}

// What is said when there were too many pairs to tell them all.
QStringList leftOutText(const QJsonObject &d) {
    const QJsonObject relations = d.value("relations").toObject();
    QStringList lines;
    for (const auto &[key, what] : {std::pair("overlapsLeftOut", "overlap"), std::pair("touchingLeftOut", "touch")})
        if (const int count = relations.value(QLatin1String(key)).toInt())
            lines << QString("%1 more pairs %2 and aren't listed: each object keeps the first of its own%3.")
                         .arg(count).arg(what, key[0] == 'o' ? ", the deepest first" : "");
    return lines;
}

} // namespace describing

QString describeText(const QJsonObject &d, const QSet<QString> &quiet, int accepted) {
    const auto isQuiet = [&](const QString &kind, int a, const QJsonValue &b) {
        const int other = b.isObject() ? b.toObject().value("index").toInt() : -1;
        return quiet.contains(QString("%1 %2 %3").arg(kind).arg(std::min(a, other)).arg(std::max(a, other)));
    };
    QStringList lines{headText(d)};
    const QJsonArray objects = d.value("objects").toArray();
    // What each meets, as what floats over the ground may hang on a wall.
    QHash<int, QStringList> touched, entered;
    for (const auto &[kind, met] : {std::pair("touching", &touched), std::pair("overlaps", &entered)}) {
        for (const QJsonValue &value : d.value("relations").toObject().value(QLatin1String(kind)).toArray()) {
            const QJsonValue a = value.toObject().value("a"), b = value.toObject().value("b");
            (*met)[a.toObject().value("index").toInt()] << refText(b);
            (*met)[b.toObject().value("index").toInt()] << refText(a);
        }
    }
    const auto alsoMeets = [&](int row) {
        QString said;
        for (const auto &[word, met] : {std::pair("touching", &touched), std::pair("overlapping", &entered)}) {
            const QStringList names = met->value(row);
            if (!names.isEmpty())
                said += QString(", %1 %2").arg(word, names.mid(0, 3).join(", ")) + (names.size() > 3 ? QString(" and %1 more").arg(names.size() - 3) : QString());
        }
        return said;
    };
    for (const QJsonValue &value : objects) {
        const QJsonObject o = value.toObject();
        QString line = QString("%1  %2  %3").arg(o.value("index").toInt()).arg(o.value("name").toString(), o.value("kind").toString());
        if (o.value("bounds").isObject()) {
            const QJsonObject b = o.value("bounds").toObject();
            line += QString("  size %1  at %2  y %3 to %4")
                        .arg(sizeText(b.value("size")), vecText(b.value("center")))
                        .arg(num(b.value("min").toArray()[1].toDouble()), num(b.value("max").toArray()[1].toDouble()));
            if ((toVector(b.value("center")) - toVector(o.value("position"))).length() > o.value("tolerance").toDouble(describeTolerance))
                line += QString("  (origin %1)").arg(vecText(o.value("position")));
            const QVector3D r = toVector(o.value("rotation"));
            if (!r.isNull())
                line += QString("  turned %1").arg(vecText(o.value("rotation")));
            const QJsonArray rests = o.value("restsOn").toArray();
            QStringList support;
            if (o.value("onFloor").toBool())
                support << "on the floor";
            if (!rests.isEmpty())
                support << "rests on " + refsText(rests)
                        + (o.contains("restsOnLeftOut") ? QString(" and %1 more").arg(o.value("restsOnLeftOut").toInt()) : QString());
            if (support.isEmpty()) {
                const QJsonObject below = o.value("below").toObject();
                const double gap = below.value("gap").toDouble();
                const QString what = below.value("object").isObject() ? refText(below.value("object")) : QString("the floor");
                if (isQuiet(gap > 0 ? "floats" : "sunk", o.value("index").toInt(), below.value("object")))
                    line += "  accepted as it is";
                else if (gap > 0)
                    line += QString("  floats %1 above %2").arg(gapText(gap), what) + alsoMeets(o.value("index").toInt());
                else
                    line += QString("  sunk %1 into %2").arg(gapText(-gap), what);
            } else {
                line += "  " + support.join(", ");
            }
            // A gap or a clash just over its top, as a leg a little short
            // of the seat it holds up: small next to its height.
            if (o.value("above").isObject()) {
                const QJsonObject above = o.value("above").toObject();
                const double gap = above.value("gap").toDouble();
                const double height = b.value("size").toArray()[1].toDouble();
                if (std::abs(gap) > o.value("tolerance").toDouble(describeTolerance) && std::abs(gap) <= std::max(0.05, 0.1 * height)
                    && !isQuiet(gap > 0 ? "short" : "pokes", o.value("index").toInt(), above.value("object")))
                    line += gap > 0 ? QString("  %1 short of %2 above").arg(gapText(gap), refText(above.value("object")))
                                    : QString("  pokes %1 into %2 above").arg(gapText(-gap), refText(above.value("object")));
            }
        } else if (o.value("position").isArray()) {
            line += QString("  at %1").arg(vecText(o.value("position")));
            if (o.value("bounds").isNull() && o.value("material").isObject())
                line += "  no faces";
            // Where a bone ends says more than how it is turned.
            if (o.value("bone").isObject())
                line += QString("  to %1").arg(vecText(o.value("bone").toObject().value("tail")));
            else if (!toVector(o.value("rotation")).isNull())
                line += QString("  turned %1").arg(vecText(o.value("rotation")));
            if (o.value("light").isObject()) {
                const QJsonObject l = o.value("light").toObject();
                line += QString("  strength %1").arg(num(l.value("strength").toDouble()));
                if (l.contains("direction"))
                    line += "  pointing " + vecText(l.value("direction"));
            }
            if (o.value("camera").isObject()) {
                const QJsonObject c = o.value("camera").toObject();
                line += QString("  %1  looking %2%3")
                            .arg(lensText(c), vecText(c.value("direction")),
                                 c.value("renders").toBool() ? "  renders" : "");
            }
        }
        // A primitive, a curve and a text are what they are; a mesh that was given or cut may have come out with a gap.
        if (o.value("kind").toString() == "mesh" && o.contains("closed") && !o.contains("curve") && !o.contains("blend")) {
            const qint64 loose = o.value("looseEdges").toInteger();
            line += o.value("closed").toBool() ? QString("  closed, volume %1").arg(QString::number(o.value("volume").toDouble(), 'g', 5))
                                               : QString("  open, %1 loose edge%2").arg(loose).arg(loose == 1 ? "" : "s");
        }
        const QString view = o.value("inCameraView").toString();
        if (view == "partial")
            line += "  partly in view";
        else if (view == "none")
            line += "  out of view";
        if (!o.value("visible").toBool())
            line += o.value("hiddenByCollection").toBool() ? "  hidden by its collection" : "  hidden";
        if (o.contains("collection"))
            line += "  in " + o.value("collection").toString();
        if (o.value("parent").isObject())
            line += "  parent " + refText(o.value("parent"));
        if (const QJsonObject follow = o.value("follow").toObject(); !follow.isEmpty())
            line += QString("  follows %1 at %2 of %3").arg(refText(follow.value("path"))).arg(follow.value("along").toDouble()).arg(follow.value("length").toDouble());
        if (const QJsonObject aim = o.value("aim").toObject(); !aim.isEmpty())
            line += "  aims at " + refText(aim.value("target"));
        if (const QJsonObject reach = o.value("reach").toObject(); !reach.isEmpty()) {
            line += QString("  reaches for %1 with %2 bones").arg(refText(reach.value("target"))).arg(reach.value("bones").toInt());
            if (reach.contains("pole"))
                line += ", bent towards " + refText(reach.value("pole"));
        }
        const auto named = [](const QJsonObject &all) {
            QStringList said;
            for (auto it = all.begin(); it != all.end(); ++it) {
                const QJsonObject one = it.value().toObject();
                if (const QJsonObject read = one.value("read").toObject(); !read.isEmpty()) {
                    const QString what = read.contains("distance")
                        ? QString("distance from %1 to %2").arg(refText(read["distance"][0]), refText(read["distance"][1]))
                        : QString("%1 of %2").arg(read.contains("number") ? read.value("number").toString() : read.value("channel").toString(), refText(read.value("object")))
                            + (read.contains("space") ? QString(" in the world") : read.contains("from") ? " measured from " + refText(read.value("from")) : QString());
                    said << it.key() + " = " + what + (one.value("value").isDouble() ? QString(" (%1)").arg(one.value("value").toDouble()) : QString(" (unknown)"));
                    continue;
                }
                said << it.key() + " = " + (it.value().isObject() ? one.value("formula").toString() + QString(" (%1)").arg(one.value("value").toDouble())
                                            : it.value().isString() ? it.value().toString() : QString::number(it.value().toDouble()));
            }
            return said.join(", ");
        };
        if (o.contains("numbers"))
            line += "  numbers " + named(o.value("numbers").toObject());
        if (const QJsonObject shapes = o.value("shapes").toObject(); !shapes.isEmpty()) {
            QStringList said;
            // Of many, as cloth has one for every frame, only those that show.
            const bool many = shapes.size() > 12;
            for (auto it = shapes.begin(); it != shapes.end(); ++it) {
                const QJsonObject one = it.value().toObject();
                if (many && one.value("weight").toDouble() == 0 && !one.contains("formula"))
                    continue;
                said << it.key() + ' ' + QString::number(one.value("weight").toDouble()) + (one.contains("formula") ? " = " + one.value("formula").toString() : QString());
            }
            line += (many ? QString("  %1 shapes, showing ").arg(shapes.size()) : QString("  shapes ")) + (said.isEmpty() ? QString("none") : said.join(", "));
        }
        if (o.contains("drives"))
            line += "  driven " + named(o.value("drives").toObject());
        for (const QJsonValue &wrong : o.value("trouble").toArray())
            line += "  TROUBLE " + wrong.toString();
        if (o.value("animated").toBool()) {
            QStringList frames;
            // Keys on every frame, as cloth has, are a stretch.
            const QJsonArray keyed = o.value("keyFrames").toArray();
            for (qsizetype first = 0, last; first < keyed.size(); first = last + 1) {
                for (last = first; last + 1 < keyed.size() && keyed[last + 1].toInt() == keyed[last].toInt() + 1;)
                    ++last;
                if (last - first < 3)
                    last = first;
                frames << (last > first ? QString("%1-%2").arg(keyed[first].toInt()).arg(keyed[last].toInt()) : QString::number(keyed[first].toInt()));
            }
            // One without keys goes by its parent, or by what it aims at, follows or is told by a formula.
            line += frames.isEmpty() ? QString(o.value("parent").isNull() || o.value("parent").isUndefined() ? "  moves without keys of its own" : "  moves with its parent") : "  keys at " + frames.join(", ");
            QStringList eases;
            for (const QJsonValue &track : o.value("tracks").toArray())
                for (const QJsonValue &ease : track.toObject().value("eases").toArray())
                    if (Ease one; easeFromJson(ease, &one) && !eases.contains(easeName(one)))
                        eases << easeName(one);
            if (!eases.isEmpty())
                line += " (" + eases.join(", ") + ")";
        }
        lines << line;
        // The second line: what it is made of, when it isn't one piece.
        QStringList detail;
        const QJsonArray parts = o.value("parts").toArray();
        if (o.value("material").isObject())
            detail << QString("%1 vertices, %2 faces").arg(o.value("vertices").toInt()).arg(o.value("faces").toInt());
        const int mesh = o.value("sharesMeshWith").toInt(), material = o.value("sharesMaterialWith").toInt();
        if (mesh > 0 && mesh == material)
            detail << QString("shares its mesh and material with %1 other%2").arg(mesh).arg(mesh == 1 ? "" : "s");
        else {
            if (mesh > 0)
                detail << QString("shares its mesh with %1 other%2").arg(mesh).arg(mesh == 1 ? "" : "s");
            if (material > 0)
                detail << QString("shares its material with %1 other%2").arg(material).arg(material == 1 ? "" : "s");
        }
        const QString texture = textureText(o.value("material").toObject().value("texture"));
        if (!texture.isEmpty())
            detail << texture;
        QStringList worn;
        for (const QJsonValue &one : o.value("materials").toArray()) {
            const QString images = textureText(one["texture"]);
            worn << QString("%1 on %2 face%3%4").arg(one["name"].isNull() ? "its own" : '"' + one["name"].toString() + "\" " + one["color"].toString())
                        .arg(one["faces"].toInt()).arg(one["faces"].toInt() == 1 ? "" : "s", images.isEmpty() ? QString() : " (" + images + ")");
        }
        if (!worn.isEmpty())
            detail << "materials " + worn.join(", ");
        if (o.contains("curve")) {
            const QJsonObject curve = o.value("curve").toObject();
            detail << QString("%1curve through %2 points, %3 long, %4")
                          .arg(curve.value("closed").toBool() ? "closed " : "").arg(curve.value("pointCount").toInt())
                          .arg(num(curve.value("length").toDouble()),
                               curve.contains("radius") ? "radius " + num(curve.value("radius").toDouble())
                                                        : QString("a section of %1 corners").arg(curve.value("profileCorners").toInt()));
        }
        if (o.contains("text")) {
            const QJsonObject text = o.value("text").toObject();
            const QString words = text.value("string").toString().simplified();
            detail << QString("text \"%1\", size %2, %3 deep%4")
                          .arg(words.size() > 60 ? words.left(59) + QChar(0x2026) : words, num(text.value("size").toDouble()),
                               num(text.value("depth").toDouble()),
                               text.contains("font") ? ", in " + text.value("font").toString() : QString());
        }
        if (o.contains("blend"))
            detail << blendText(o.value("blend").toObject());
        const QJsonArray attributes = o.value("attributes").toArray();
        if (o.contains("onlyEmits"))
            line += "  only gives off particles";
        if (o.contains("onlyShapes")) {
            QStringList names;
            for (const QJsonValue &one : o.value("onlyShapes").toArray())
                names << refText(one);
            detail << "not drawn: only shapes " + names.join(", ");
        }
        if (!attributes.isEmpty()) {
            QStringList names;
            for (const QJsonValue &attribute : attributes)
                names << QString("%1 (%2 on each %3%4)")
                             .arg(attribute["name"].toString(), attribute["type"].toString(), attribute["on"].toString(),
                                  attribute["marked"].isDouble() ? QString(", %1 marked").arg(attribute["marked"].toInt()) : QString());
            detail << "attributes " + names.join(", ");
        }
        if (!o.value("modifiers").toArray().isEmpty()) {
            QStringList mods;
            for (const QJsonValue &m : o.value("modifiers").toArray()) {
                const QJsonObject mod = m.toObject();
                QString text = mod.value("type").toString();
                if (text == "array")
                    text += QString(" %1 × (%2)").arg(mod.value("count").toInt()).arg(vecText(mod.value("offset")));
                else if (text == "subdivision")
                    text += QString(" %1").arg(mod.value("levels").toInt());
                else if (text == "boolean") {
                    text = mod.value("how").toString() + " with " + refText(mod.value("with"));
                    if (mod.contains("trouble"))
                        text += " (does nothing: " + mod.value("trouble").toString() + ")";
                }
                else if (text == "recipe") {
                    QStringList given;
                    const QJsonObject inputs = mod.value("inputs").toObject();
                    for (auto it = inputs.begin(); it != inputs.end(); ++it)
                        given << it.key() + ' ' + (it.value().isDouble() ? QString::number(it.value().toDouble()) : it.value().isNull() ? QString("none")
                                              : it.value().toObject().contains("formula") ? QString("= %1, %2").arg(it.value().toObject().value("formula").toString()).arg(it.value().toObject().value("value").toDouble())
                                              : refText(it.value()));
                    text += QString(" \"%1\" (%2)").arg(mod.value("recipe").toString(), given.join(", "));
                    if (mod.contains("trouble"))
                        text += " (does nothing: " + mod.value("trouble").toString() + ")";
                }
                else if (text == "bevel" || text == "solidify") {
                    text += ' ' + num(mod.value(text == "bevel" ? "width" : "thickness").toDouble());
                    if (mod.value("segments").toInt() > 1)
                        text += QString(" in %1 segments").arg(mod.value("segments").toInt());
                    if (mod.contains("trouble"))
                        text += " (" + mod.value("trouble").toString() + ")";
                }
                else if (text == "mirror") {
                    const QJsonArray axes = mod.value("axes").toArray();
                    for (int a = 0; a < 3; ++a)
                        if (axes[a].toBool())
                            text += QString(" ") + "XYZ"[a];
                }
                if (!mod.value("enabled").toBool())
                    text += " (off)";
                mods << text;
            }
            detail << "modifiers " + mods.join(", ");
        }
        if (o.contains("hair")) {
            QStringList grows;
            for (const QJsonValue &one : o.value("hair").toArray())
                grows << QString("\"%1\" %2, %3").arg(one["name"].toString(), one["grows"].toString(), one["color"].toString());
            detail << "hair " + grows.join("; ");
        }
        for (const QJsonValue &one : o.value("particles").toArray()) {
            const QJsonObject now = one["now"].toObject();
            QStringList says{QString("%1 alive, %2 born").arg(now["alive"].toInteger()).arg(now["born"].toInteger())};
            if (now.contains("low"))
                says << QString("%1 to %2").arg(vecText(now["low"]), vecText(now["high"])) << QString("speed %1, at most %2").arg(now["speed"].toDouble()).arg(now["fastest"].toDouble());
            for (const char *what : {"hits", "resting", "splash", "burst", "trail"})
                if (now.contains(QLatin1String(what)))
                    says << QString("%1 %2").arg(QLatin1String(what)).arg(now[QLatin1String(what)].toInteger());
            if (now.contains("drawnInRender"))
                says << QString("about %1 drawn in a plain render").arg(now["drawnInRender"].toInteger());
            if (now.contains("drawnInWindow"))
                says << QString("about %1 drawn in the window").arg(now["drawnInWindow"].toInteger());
            detail << QString("particles \"%1\" %2").arg(one["name"].toString(), says.join(", "));
        }
        if (parts.size() > 1 || o.contains("partsTruncated")) {
            const int total = int(parts.size()) + o.value("partsTruncated").toInt();
            QStringList where;
            for (int p = 0; p < std::min(int(parts.size()), 8); ++p) {
                const QJsonObject part = parts[p].toObject();
                where << QString("%1 at %2").arg(sizeText(part.value("size")), vecText(part.value("center")));
            }
            if (total > where.size())
                where << QString("and %1 more").arg(total - where.size());
            detail << QString("%1 parts: %2").arg(total).arg(where.join("; "));
        }
        if (!detail.isEmpty() && (parts.size() > 1 || !o.value("modifiers").toArray().isEmpty() || !texture.isEmpty() || !attributes.isEmpty() || !worn.isEmpty() || o.contains("onlyShapes") || o.contains("curve") || o.contains("blend") || o.contains("hair") || o.contains("particles")))
            lines << "   " + detail.join("  ");
    }

    const QJsonObject relations = d.value("relations").toObject();
    const QJsonArray overlaps = relations.value("overlaps").toArray(), touching = relations.value("touching").toArray();
    if (overlaps.isEmpty() && touching.isEmpty()) {
        lines << "Nothing overlaps or touches.";
    } else {
        for (const QJsonValue &value : overlaps) {
            const QJsonObject o = value.toObject();
            if (isQuiet("overlaps", o.value("a").toObject().value("index").toInt(), o.value("b")))
                continue;
            lines << QString("overlap  %1 and %2, %3 deep%4").arg(refText(o.value("a")), refText(o.value("b")), num(o.value("depth").toDouble()),
                                                                  o.contains("madeWith") ? ", one made with the other" : "");
        }
        for (const QJsonValue &value : touching) {
            const QJsonObject o = value.toObject();
            lines << QString("touch    %1 and %2").arg(refText(o.value("a")), refText(o.value("b")));
        }
    }
    lines << leftOutText(d);
    const auto byHull = [](const QJsonArray &pairs) {
        return std::count_if(pairs.begin(), pairs.end(), [](const QJsonValue &pair) { return pair.toObject().contains("byHull"); });
    };
    QString how = QString("(contact within %1 units, tested part by part on the meshes themselves").arg(num(relations.value("tolerance").toDouble()));
    if (const auto hulls = byHull(overlaps) + byHull(touching); hulls > 0)
        how += QString("; %1 of these by the hull of a mesh too large for that, full where it is hollow").arg(hulls);
    lines << how + ")";

    if (d.value("camera").isObject()) {
        const QJsonObject c = d.value("camera").toObject();
        QStringList seen;
        // Where each of many is in the picture is seldom asked; that they are all in it, and where they are together, is.
        constexpr int toldOneByOne = 6;
        int whole = 0;
        double low[2] = {1, 1}, high[2] = {0, 0};
        const QJsonArray sees = c.value("sees").toArray();
        for (const QJsonValue &value : sees) {
            const QJsonObject s = value.toObject();
            const QJsonArray lo = s.value("screen").toObject().value("min").toArray(), hi = s.value("screen").toObject().value("max").toArray();
            if (sees.size() > toldOneByOne && s.value("view").toString() == "full") {
                ++whole;
                for (int i = 0; i < 2; ++i)
                    low[i] = std::min(low[i], lo[i].toDouble()), high[i] = std::max(high[i], hi[i].toDouble());
                continue;
            }
            seen << QString("%1 %2 (x %3-%4, y %5-%6)")
                        .arg(refText(s), s.value("view").toString(), num(lo[0].toDouble()), num(hi[0].toDouble()),
                             num(lo[1].toDouble()), num(hi[1].toDouble()));
        }
        if (whole > 0)
            seen.prepend(QString("%1 in full, together x %2-%3, y %4-%5 (--list view has each)")
                             .arg(whole == sees.size() ? QString("all %1").arg(whole) : QString::number(whole), num(low[0]), num(high[0]), num(low[1]), num(high[1])));
        lines << QString("camera %1 at %2 looking %3, %4 (%5 across)")
                     .arg(refText(c), vecText(c.value("position")), vecText(c.value("direction")),
                          lensText(c), num(c.value(c.contains("height") ? "width" : "horizontalFieldOfView").toDouble()));
        lines << "  sees " + (seen.isEmpty() ? QString("nothing") : seen.join(", "));
        if (c.value("depthOfField").isObject()) {
            const QJsonObject f = c.value("depthOfField").toObject();
            const QJsonArray sharp = f.value("sharp").toArray();
            QStringList blurs;
            for (const QJsonValue &value : f.value("objects").toArray())
                blurs << QString("%1 %2").arg(refText(value.toObject()), num(value.toObject().value("blur").toDouble()));
            lines << QString("  depth of field: blur %1, focus %2%3 (%4), sharp from %5 to %6")
                         .arg(num(f.value("blur").toDouble()), num(f.value("focus").toDouble()),
                              f.value("focusSet").toBool() ? QString() : QString(" (none set: what is in the middle)"),
                              f.value("atFocus").toArray().isEmpty() ? QString("nothing there") : "on " + refsText(f.value("atFocus").toArray()),
                              num(sharp[0].toDouble()), sharp[1].isNull() ? QString("the horizon") : num(sharp[1].toDouble()));
            if (!blurs.isEmpty())
                lines << "  blurred by (share of the picture's height): " + blurs.join(", ");
        }
        if (!c.value("misses").toArray().isEmpty())
            lines << "  misses " + refsText(c.value("misses").toArray());
        lines << "  (frustum only, not what hides what; screen 0 to 1 from the top left)";
    } else {
        lines << "no camera";
    }
    lines << stageText(d);
    for (const QJsonValue &value : d.value("warnings").toArray())
        if (const QString message = value.toObject().value("message").toString(); !quiet.contains(message))
            lines << "warning: " + message;
    if (accepted)
        lines << QString("%1 accepted by the scene's rules  (--list accepted)").arg(accepted);
    return lines.join('\n');
}
