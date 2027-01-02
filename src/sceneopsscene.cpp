#include "sceneopsparts.h"

#include <QFileInfo>
#include <QJsonObject>
#include <utility>

#include "agentcommands.h"
#include "backend.h"
#include "builtinimages.h"
#include "describe.h"
#include "describeremarks.h"
#include "environment.h"
#include "motionmeasure.h"
#include "motionreport.h"
#include "scenediff.h"
#include "sceneindex.h"
#include "sceneops.h"

// The operations on the scene as a whole: its settings, collections and
// rules.

using namespace sceneops;

namespace sceneops {

bool applyScene(Run &run, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    if (op.contains("camera")) {
        const int id = run.resolve(op.value("camera"), "camera", error);
        if (id < 0)
            return false;
        if (!run.object(id).isCamera()) {
            *error = QString("camera: %1 is %2, not a camera").arg(nameOf(run.object(id)), kindOf(run.object(id)));
            return false;
        }
        backend.setActiveCamera(id);
        outcome->ids << id;
    }
    Timing timing = backend.timing();
    if (op.contains("first"))
        timing.first = op.value("first").toInt();
    if (op.contains("last"))
        timing.last = op.value("last").toInt();
    if (op.contains("fps"))
        timing.fps = op.value("fps").toInt();
    if (timing.last < timing.first) {
        *error = QString("the last frame (%1) would be before the first (%2)").arg(timing.last).arg(timing.first);
        return false;
    }
    backend.setTiming(timing);
    RenderSettings render = backend.renderSettings();
    if (op.contains("width"))
        render.width = op.value("width").toInt();
    if (op.contains("height"))
        render.height = op.value("height").toInt();
    if (op.contains("background"))
        color(op.value("background"), &render.background);
    if (op.contains("transparent"))
        render.transparent = op.value("transparent").toBool();
    if (op.contains("exposure"))
        render.view.exposure = op.value("exposure").toDouble();
    if (op.contains("whiteBalance"))
        render.view.whiteBalance = op.value("whiteBalance").toDouble();
    if (op.contains("shutter"))
        render.shutter = op.value("shutter").toDouble();
    if (op.contains("halo"))
        render.halo = op.value("halo").toBool();
    if (op.contains("view"))
        viewFromName(op.value("view").toString(), &render.view.filmic);
    if (op.contains("environment")) {
        // The whole environment, as the file has it; its image read from
        // the scene's folder, and there now.
        ::Environment environment;
        QString field;
        if (!op.value("environment").isNull())
            EnvironmentFile::fromJson(op.value("environment"), &environment, &field);
        const QString folder = backend.imageFolder();
        // Whether the key light shines isn't put back by leaving it out: a new
        // scene that is given a sky and then the studio again is still new.
        if (environment.key.isEmpty())
            environment.key = render.environment.key;
        const QString given = environment.image;
        environment.image = EnvironmentFile::resolve(environment.image, folder);
        if (const QString problem = EnvironmentFile::imageProblem(environment); !problem.isEmpty()) {
            *error = QString("environment: the image %1 is %2 (looked for %3; a relative path is from the scene's "
                             "folder)").arg(given, problem, environment.image);
            return false;
        }
        render.environment = environment;
    }
    backend.setRenderSettings(render);
    backend.setCurrentFrame(backend.firstFrame());
    return true;
}

bool applyCollection(Run &run, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    QString name = op.value("name").toString().trimmed();
    const bool everything = op.contains("removeObjects"), removing = op.contains("remove") || everything;
    if (removing)
        for (const char *field : {"in", "objects", "visible", "rename"})
            if (op.contains(field)) {
                *error = QString("%1 can't go with removing it").arg(field);
                return false;
            }
    QString up;
    if (op.value("in").isString() && (up = run.groupToFill(op.value("in").toString(), "in", error)).isEmpty())
        return false;
    QVector<int> ids;
    if (op.contains("objects") && !run.resolveAll(op.value("objects").toArray(), "objects", &ids, error))
        return false;
    // One of the name in the collection given comes before one elsewhere,
    // which would be moved there.
    QString key;
    if (!up.isEmpty() && !name.startsWith('#') && !name.contains('/'))
        key = run.resolveGroup(collectionPath(backend.collections(), up) + " / " + name, "name", error);
    if (key.isEmpty() && error->isEmpty())
        key = run.resolveGroup(name, "name", error);
    if (!error->isEmpty())
        return false;
    const bool make = key.isEmpty();
    // A path makes its last part, in the one the rest of it names.
    if (const qsizetype slash = name.lastIndexOf('/'); make && slash > 0 && !op.contains("in")) {
        if ((up = (removing || op.contains("rename") ? run.needGroup(name.left(slash), "name", error) : run.groupToFill(name.left(slash), "name", error))).isEmpty())
            return false;
        name = name.mid(slash + 1).trimmed();
    }
    if (make) {
        if (removing || op.contains("rename") || name.isEmpty() || name.startsWith('#') || name.contains('/')) {
            run.needGroup(name, "name", error);
            return false;
        }
        key = backend.addCollection(name, up);
    } else if (op.contains("in") && !backend.moveCollection(key, up)) {
        *error = QString("in: %1 can't go in %2, which is in it").arg(quoted(name), quoted(op.value("in").toString()));
        return false;
    }
    if (removing) {
        outcome->extra.insert("collection", QJsonObject{{"id", key}, {"name", collectionPath(backend.collections(), key)}, {"removed", true}});
        if (everything)
            for (int id : backend.collectionObjects(key))
                outcome->removed << QJsonObject{{"index", run.rowOf(id)}, {"name", run.object(id).name}};
        backend.removeCollection(key, everything);
        return true;
    }
    if (op.contains("rename"))
        backend.renameCollection(key, op.value("rename").toString());
    if (op.contains("visible"))
        backend.setCollectionVisible(key, op.value("visible").toBool());
    if (!ids.isEmpty())
        backend.setCollection(QList<int>(ids.cbegin(), ids.cend()), key);
    outcome->ids = ids;
    outcome->extra.insert("collection", QJsonObject{{"id", key}, {"name", collectionPath(backend.collections(), key)}, {"made", make}});
    return true;
}

namespace {

// Fills an accept rule with what describe says now of what it is about.
bool takeCases(const Backend &backend, Rule *rule, QString *error) {
    QSet<int> rows;
    const int row = rule->object.isEmpty() ? -1 : backend.rowOf(backend.withKey(rule->object));
    if (row >= 0) {
        const int id = backend.storedObjects()[row].id;
        rows << row;
        for (int child : backend.descendantsOf({id}))
            rows << backend.rowOf(child);
    }
    if (!rule->collection.isEmpty())
        for (int id : backend.collectionObjects(rule->collection))
            rows << backend.rowOf(id);
    const Timing timing = backend.timing();
    if (rule->what == everyMotion || motionKinds().contains(rule->what)) {
        // What describe --motion says of the scene's range. Only those it is
        // about are measured, as that takes a while.
        MotionOptions options;
        options.first = timing.first;
        options.last = std::min(timing.last, timing.first + motion::mostFrames - 1);
        options.only = QVector<int>(rows.cbegin(), rows.cend());
        std::sort(options.only.begin(), options.only.end());
        options.loop = rule->what == "loops";
        rule->cases = motionCases(*rule, motionReport(backend.storedObjects(), timing, options, backend.filePath()), options.only, backend.storedObjects());
        if (rule->cases.isEmpty())
            *error = "describe --motion says nothing of that to accept";
        return !rule->cases.isEmpty();
    }
    rule->cases = casesFor(*rule, describeScene(backend.storedObjects(), timing, timing.first, backend.filePath(), describeOptions(backend)), rows);
    if (rule->cases.isEmpty())
        *error = "describe says nothing of that to accept";
    return !rule->cases.isEmpty();
}

} // namespace

bool applyRule(Run &run, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    Rules rules = backend.rules();
    if (op.contains("remove")) {
        if (op.size() > 2) {
            *error = "remove takes the rule away and goes with no other field";
            return false;
        }
        const QString key = op.value("remove").toString().trimmed().remove('#');
        for (int i = 0; i < rules.size(); ++i)
            if (rules[i].key == key) {
                outcome->extra.insert("rule", QJsonObject{{"id", key}, {"says", ruleText(rules[i], SceneState::of(backend))}, {"removed", true}});
                rules.remove(i);
                backend.setRules(rules);
                return true;
            }
        *error = QString("remove: there is no rule #%1; describe lists them").arg(key);
        return false;
    }
    Rule rule;
    rule.key = freshId();
    rule.kind = op.value("rule").toString();
    if (!ruleKinds().contains(rule.kind)) {
        *error = QString("rule is one of %1.%2").arg(ruleKinds().join(", "), didYouMean(rule.kind, ruleKinds()));
        return false;
    }
    for (const auto &[field, key] : {std::pair("object", &rule.object), std::pair("with", &rule.with)})
        if (op.contains(field)) {
            const int id = run.resolve(op.value(field), field, error);
            if (id < 0)
                return false;
            *key = run.object(id).key;
        }
    if (op.contains("collection") && (rule.collection = run.needGroup(op.value("collection").toString(), "collection", error)).isEmpty())
        return false;
    rule.axis = op.value("axis").toString().toLower();
    for (const auto &[field, amount] : {std::pair("is", &rule.is), std::pair("min", &rule.min), std::pair("max", &rule.max)})
        if (op.contains(field))
            *amount = op.value(field).toDouble();
    rule.within = op.value("within").toDouble(Rule::defaultWithin);
    rule.must = op.value("must").toBool();
    rule.note = op.value("note").toString().trimmed();
    if (rule.kind == "place") {
        if (rule.object.isEmpty()) {
            *error = "place is about one object";
            return false;
        }
        rule.at = op.contains("at") ? vec(op.value("at"))
                                    : rulePlace(SceneState::of(backend), backend.rowOf(run.resolve(op.value("object"), "object", error)));
    } else if (op.contains("at")) {
        *error = "at is for a rule of kind place";
        return false;
    }
    if (rule.kind == "accept")
        rule.what = op.value("what").toString("all").trimmed();
    else if (op.contains("what")) {
        *error = "what is for a rule of kind accept";
        return false;
    }
    if (*error = ruleProblem(rule); !error->isEmpty())
        return false;
    if (rule.kind == "accept" && !takeCases(backend, &rule, error))
        return false;
    rules << rule;
    backend.setRules(rules);
    outcome->extra.insert("rule", QJsonObject{{"id", rule.key}, {"says", ruleText(rule, SceneState::of(backend))}});
    return true;
}

} // namespace sceneops
