#include "matchfit.h"

#include <QSet>
#include <algorithm>
#include <cmath>

#include "matchfitter.h"

// The order a fit goes in, and what it says of how it went (see matchfit.h).

namespace Match {
namespace {
double onOf(const QVector<ViewMatch> &matches, double *byChance) {
    double on = 0, chance = 0, edges = 0;
    for (const ViewMatch &match : matches) {
        on += match.on * match.all.edges, chance += match.onByChance * match.all.edges, edges += match.all.edges;
    }
    *byChance = edges > 0 ? chance / edges : 1;
    return edges > 0 ? on / edges : 0;
}

// Where the pictures are of things on nothing, how much of what they and the
// scene cover both do, and else 0.
double coveredBy(const QVector<ViewMatch> &matches) {
    double sum = 0;
    for (const ViewMatch &match : matches) {
        if (match.shared < 0)
            return 0;
        sum += match.shared / double(matches.size());
    }
    return sum;
}
} // namespace

bool fit(const Backend &backend, double frame, const QJsonArray &ops, std::vector<Sight> &sights, Fitted *fitted, QString *error, int *failedAt,
         const std::function<void(const QString &)> &tell, double effort) {
    OpenOps open;
    if (!open.read(ops, backend, error, failedAt))
        return false;
    Fitter fitter(backend, frame, open, sights);
    fitter.tell = tell, fitter.mostWork *= effort;
    Values start;
    if (!fitter.begin(&start, error))
        return false;
    fitted->before = fitter.compareAll(start);
    double chance = 0;
    fitted->foundBefore = onOf(fitted->before, &chance);

    fitted->starts = 1;
    // Everything at once could lay a thing on the picture by turning the whole
    // scene under it. So where the pictures are taken from is found first, by
    // what stays where it is, then the things, then the light by their shadows,
    // and only then all of it together, from where that leads.
    constexpr double rough = 0.3; // Pixels of a last step, for what is gone over again.
    const bool pinned = !open.pins().isEmpty();
    // `search`: also looks about for eyes and lights that are far off, which
    // takes most of the time and needn't be done twice.
    const auto settle = [&](Values *values, bool search) {
        Part eyes = [&] {
            Part part = fitter.only({Fitter::Eyes});
            // Where the light stays too, the shadows of what stays are as good as its edges.
            part.shadows = part.farShadows = !fitter.has(Fitter::Lights);
            part.without = fitter.changing();
            return part;
        }();
        const bool fixed = fitter.hasFixed();
        if (fitter.has(Fitter::Eyes) && fixed) {
            talk("where it is seen from");
            Values other = *values;
            fitted->rounds += fitter.settle(&other, eyes, rough, pinned ? std::max(24.0, 3 * fitter.pinsOff(other)) : 1e9);
            if (Values without = *values; eyes.shadows && fitter.isBetterUnshadowed(&without, other, &eyes, rough, pinned ? std::max(24.0, 3 * fitter.pinsOff(without)) : 1e9))
                other = without;
            const Fitter::Share near = fitter.finely(other, eyes);
            // What doesn't move lies there nearly whole when the eye is right. A
            // half of it may as well do so from a wrong place.
            if (const bool sure = near.good() && near.on > 0.65 && !fitter.isBelied(other); search && (pinned || !sure)) {
                talk("%.3f of it is on, %.3f by chance", near.on, near.byChance);
                for (size_t v = 0; v < sights.size(); ++v)
                    if (Values far = near.good() ? other : *values; (fitter.isPinned(v) || !sure) && fitter.searchEye(&far, eyes, v)) {
                        ++fitted->starts;
                        fitted->rounds += fitter.settle(&far, eyes, rough, 60);
                        other = far;
                    }
            }
            *values = other;
        }
        if (fitter.has(Fitter::Things) && (fitter.has(Fitter::Lights) || (fitter.has(Fitter::Eyes) && fixed))) {
            talk("the things");
            Part things = fitter.only({Fitter::Things});
            things.shadows = !fitter.has(Fitter::Lights);
            fitted->rounds += fitter.settle(values, things, rough);
        }
        const auto light = [&](bool first) {
            if (!fitter.has(Fitter::Lights))
                return;
            talk("the light");
            Part lights = fitter.only({Fitter::Lights});
            lights.outlines = false, lights.farShadows = true;
            if (first) {
                fitted->rounds += fitter.settle(values, lights, rough);
                if (search && fitter.finely(*values, lights).on < 0.75 && fitter.searchLight(values, lights))
                    ++fitted->starts;
            } else {
                fitted->rounds += fitter.settle(values, lights, 0.04, 16);
            }
        };
        light(true);
        // The light by itself again at the end: shadows are few and soft, and
        // were they to have a say together with the rest, a light could run to
        // where it throws none that disagree.
        talk("all of it");
        Part both = fitter.only({Fitter::Eyes, Fitter::Things});
        both.shade = true;
        fitted->rounds += fitter.settle(values, both, 0.04);
        light(false);
    };

    Values best = start;
    if (pinned)
        fitter.pinned(&best);
    const Values led = best;
    settle(&best, true);
    if (fitter.slip(&best))
        ++fitted->starts;
    fitted->after = fitter.compareAll(best);
    double on = onOf(fitted->after, &fitted->byChance);
    if (isFound(on, fitted->byChance) && fitter.findBends(&best)) {
        fitted->after = fitter.compareAll(best);
        on = onOf(fitted->after, &fitted->byChance);
    }

    // Where that went astray, from elsewhere: all the numbers when most of the
    // picture isn't met, or those of the objects that aren't.
    QSet<int> astray, partly, badly;
    for (const ViewMatch &match : std::as_const(fitted->after))
        for (const ObjectMatch &object : match.objects)
            if (object.verdict != ObjectMatch::Fits && object.verdict != ObjectMatch::Little)
                astray.insert(object.row);
            // One that fits but for a part of it may lie on edges beside its
            // own, as a board's outer edge on its inner one.
            else if (object.verdict == ObjectMatch::Fits && object.found < 0.9) {
                partly.insert(object.row);
                if (object.found < 0.75)
                    badly.insert(object.row);
            }
    // What covers the picture's things is where it belongs, however much of it
    // is still to be formed.
    const bool covers = coveredBy(fitted->after) > 0.9, all = !isFound(on, fitted->byChance) && !covers;
    Values other = best;
    bool elsewhere = false;
    if (fitter.spent(0.7)) {
        // Nothing is left for it.
    } else if (all) {
        elsewhere = fitter.wander(&other, 500);
        if (elsewhere)
            settle(&other, false);
    } else if (const bool far = !covers && astray.intersects(fitter.changing()); far || (astray + partly).intersects(fitter.changing())) {
        // With those that are before or behind them, which may have made up for it.
        QSet<int> about = astray + partly;
        for (const ViewMatch &match : std::as_const(fitted->after))
            for (const ObjectMatch &one : match.objects)
                for (const ObjectMatch &object : match.objects)
                    if (astray.contains(one.row) && !one.box.isNull() && one.box.intersects(object.box))
                        about.insert(object.row);
        std::vector<char> which;
        for (int k = 0; k < int(fitter.numbers().size()); ++k)
            // A blend that covers what it should has no other hollow to come to lie in.
            which.push_back(fitter.isThing(k) && about.intersects(fitter.changedBy(k)) && !(covers && fitter.isSkin(k)));
        elsewhere = fitter.shake(&other, led, which, far, !covers && badly.intersects(fitter.changing()));
        if (elsewhere)
            fitted->rounds += fitter.settle(&other, fitter.only({Fitter::Eyes, Fitter::Things}), 0.04);
    }
    if (elsewhere) {
        ++fitted->starts;
        const QVector<ViewMatch> after = fitter.compareAll(other);
        double otherChance = 0;
        if (const double otherOn = onOf(after, &otherChance); otherOn - otherChance > on - fitted->byChance + 0.002)
            on = otherOn, best = other, fitted->after = after, fitted->byChance = otherChance;
    }

    fitted->early = fitter.spent();
    for (const ViewMatch &match : std::as_const(fitted->after)) {
        double right = double(match.size.width()) / match.size.height(), up = 1;
        const double far = std::hypot(right, up);
        match.view.bent(&right, &up);
        fitted->bent << (std::hypot(right, up) - far) * match.size.height() / 2;
    }
    fitted->foundAfter = on;
    fitted->better = on > fitted->foundBefore + 0.005 || (on > fitted->foundBefore - 0.02 && best != start && isFound(on, fitted->byChance));
    // What is only laid out as yet, with much still to be formed, has few of its
    // edges just where they are to be, and yet covers what it should.
    fitted->covered = coveredBy(fitted->after);
    fitted->forming = !isFound(on, fitted->byChance) && fitted->covered > 0.9 && on > 2 * fitted->byChance + 0.1;
    fitted->matches = isFound(on, fitted->byChance) || fitted->forming;
    fitted->ops = open.with(fitter.ownOf(best));
    const std::vector<double> off = fitter.pins(best);
    for (qsizetype i = 0; i < open.pins().size(); ++i)
        fitted->pins << FittedPin{open.pins()[i].text, std::hypot(off[size_t(2 * i)], off[size_t(2 * i + 1)]) / fitter.pinnedIn(i).smaller};
    // What lies on edges, but far from every place where somebody saw its
    // corners, may well lie on another thing's.
    for (ViewMatch &match : fitted->after)
        for (ObjectMatch &object : match.objects) {
            int pinnedAt = 0, near = 0;
            for (qsizetype i = 0; i < open.pins().size(); ++i)
                if (open.pins()[i].who == object.name)
                    ++pinnedAt, near += fitted->pins[i].off < fitter.pinnedIn(i).whole.width() / 40.0;
            if (object.verdict == ObjectMatch::Fits && pinnedAt >= 2 && near == 0)
                object.verdict = ObjectMatch::Doubtful;
        }
    for (const ViewMatch &match : std::as_const(fitted->after))
        for (const ObjectMatch &object : match.objects)
            if (object.verdict == ObjectMatch::Off || object.verdict == ObjectMatch::Missing || object.verdict == ObjectMatch::Doubtful)
                if (QStringList &list = object.verdict == ObjectMatch::Doubtful ? fitted->doubtful : fitted->astray; !list.contains(object.name))
                    list << object.name;
    fitter.judge(best, start, fitted->after, &fitted->numbers);
    // Edges that lie well on something else make a number look sure.
    if (!fitted->matches)
        for (FittedNumber &number : fitted->numbers)
            number.state = FittedNumber::Unmatched;
    if (fitted->forming)
        for (FittedNumber &number : fitted->numbers)
            if (number.state == FittedNumber::Unmatched || number.state == FittedNumber::Doubtful)
                number.state = FittedNumber::Forming;
    return true;
}

QString stateName(FittedNumber::State state) {
    switch (state) {
    case FittedNumber::Found: return "found";
    case FittedNumber::AtBound: return "at its bound";
    case FittedNumber::Unsure: return "undetermined";
    case FittedNumber::Doubtful: return "doubtful";
    case FittedNumber::Unmatched: return "not in the picture";
    case FittedNumber::Forming: return "so far";
    }
    return {};
}

namespace {
// As short as it is sure: to a tenth of what it may be off by.
QString shortly(double value, double giveOrTake) {
    const int decimals = giveOrTake > 0 ? std::clamp(int(std::ceil(-std::log10(giveOrTake))) + 1, 0, 6) : 6;
    return QString::number(value, 'f', decimals);
}
} // namespace

QJsonObject toJson(const Fitted &fitted) {
    QJsonArray numbers, before, after;
    const auto tidy = [](double value) { return QString::number(value, 'g', 7).toDouble(); };
    for (const FittedNumber &number : fitted.numbers) {
        QJsonObject one{{"name", number.name}, {"was", tidy(number.was)}, {"now", tidy(number.now)}, {"giveOrTake", tidy(number.giveOrTake)}, {"state", stateName(number.state)}};
        if (!number.with.isEmpty())
            one.insert("with", QJsonArray::fromStringList(number.with));
        numbers << one;
    }
    for (const ViewMatch &match : fitted.after)
        after << toJson(match);
    QJsonArray bent;
    for (const double one : fitted.bent)
        bent << QString::number(one, 'f', 1).toDouble();
    QJsonArray pins;
    for (const FittedPin &pin : fitted.pins)
        pins << QJsonObject{{"pin", pin.text}, {"off", QString::number(pin.off, 'f', 1).toDouble()}};
    return {{"matches", fitted.matches}, {"forming", fitted.forming}, {"better", fitted.better}, {"notMatched", QJsonArray::fromStringList(fitted.astray)}, {"doubtful", QJsonArray::fromStringList(fitted.doubtful)}, {"numbers", numbers}, {"pins", pins}, {"ops", fitted.ops}, {"views", after},
            {"onBefore", tidy(fitted.foundBefore)}, {"onAfter", tidy(fitted.foundAfter)}, {"byChance", tidy(fitted.byChance)}, {"bentAtCorners", bent}, {"rounds", fitted.rounds}, {"starts", fitted.starts}, {"early", fitted.early}};
}

QStringList toText(const Fitted &fitted) {
    QStringList lines;
    const auto percent = [](double share) { return QString::number(share * 100, 'f', 0) + "%"; };
    const QString told = QString("%1 of the scene's edges lie on the picture's, %2 before; chance gives %3").arg(percent(fitted.foundAfter), percent(fitted.foundBefore), percent(fitted.byChance));
    if (fitted.forming)
        lines << QString("TAKING SHAPE: the scene and what the pictures show share %1 of what they cover, but only ").arg(percent(fitted.covered)) + told + ". Go on from it with another fit.";
    else
        lines << (!fitted.matches ? "NO MATCH: " : fitted.astray.isEmpty() && fitted.doubtful.isEmpty() ? "The scene matches: " : "Most of the scene matches: ") + told + '.';
    if (fitted.early)
        lines << "STOPPED EARLY, as it had done all the work one fit may: this is the best so far. Go on from it with another fit, let it do more (--effort 3), or open fewer numbers at a time.";
    if (fitted.forming) {
        // Much of each is still off, so which it is of the two says little.
        QStringList left = fitted.astray + fitted.doubtful;
        left.removeDuplicates();
        if (!left.isEmpty())
            lines << "STILL OFF in places: " + left.join(", ") + ". The sheet shows where.";
    } else if (fitted.matches && !fitted.astray.isEmpty())
        lines << "NOT MATCHED: " + fitted.astray.join(", ") + ". What that says of the rest is less sure: see below.";
    if (fitted.matches && !fitted.forming && !fitted.doubtful.isEmpty())
        lines << "DOUBTFUL: " + fitted.doubtful.join(", ") + ". Only part of their edges is found, so look at the sheet.";
    if (!fitted.matches)
        lines << "  What the numbers ended at means nothing, so it isn't listed; --json has it.";
    for (const FittedNumber &number : fitted.matches ? fitted.numbers : QVector<FittedNumber>()) {
        QString line = QString("  %1: %2 → %3").arg(number.name, shortly(number.was, number.giveOrTake), shortly(number.now, number.giveOrTake));
        switch (number.state) {
        case FittedNumber::Found: line += QString(", give or take %1").arg(number.giveOrTake, 0, 'g', 2); break;
        case FittedNumber::AtBound: line += ", at its bound: it may belong farther"; break;
        case FittedNumber::Unsure:
            line += ", UNDETERMINED: the picture hardly tells";
            if (!number.with.isEmpty())
                line += " it apart from " + number.with.mid(0, 4).join(", ");
            break;
        case FittedNumber::Doubtful: line += QString(", give or take %1, but DOUBTFUL: little of what it changes is found in the picture").arg(number.giveOrTake, 0, 'g', 2); break;
        case FittedNumber::Unmatched: line += ", NOT TO BE TRUSTED: what it changes isn't found in the picture"; break;
        case FittedNumber::Forming: line += ", so far"; break;
        }
        lines << line;
    }
    for (qsizetype v = 0; fitted.matches && v < fitted.bent.size(); ++v)
        if (std::abs(fitted.bent[v]) >= 1)
            lines << QString("  A lens bends %1, by %2 px at its corners. That is counted with here; the scene's camera is straight, so a render, or a match without --fit, is off by that toward the corners.")
                         .arg(fitted.after[v].picture).arg(std::abs(fitted.bent[v]), 0, 'f', 0);
    if (!fitted.pins.isEmpty()) {
        QStringList each;
        for (const FittedPin &pin : fitted.pins)
            each << QString("%1 %2 px").arg(pin.text).arg(pin.off, 0, 'f', 0);
        lines << "  The pins are off by: " + each.join(", ");
    }
    return lines;
}

} // namespace Match
