#include "agentcommands.h"

#include <QCommandLineParser>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>

#include "backend.h"
#include "describe.h"
#include "describeframes.h"
#include "describeremarks.h"
#include "framelist.h"
#include "livesession.h"
#include "motionmeasure.h"
#include "motionreport.h"
#include "scenediff.h"

// omablend describe: the scene in numbers, worked out by describeScene()
// with no window and no GPU. See agentcommands.h for the shape it prints.

namespace {
void print(FILE *stream, const QString &text) { fprintf(stream, "%s\n", qPrintable(text)); }
void print(const QJsonObject &object) { fprintf(stdout, "%s", QJsonDocument(object).toJson().constData()); }

// A description longer than this is told in short unless it is asked for.
constexpr int mostFullLines = 80;

// Says on stderr that there is work going on, once that has taken some seconds.
class StillWorking {
public:
    explicit StillWorking(const QString &message)
        : m_waits([this, message] {
              std::unique_lock lock(m_lock);
              if (!m_woken.wait_for(lock, std::chrono::seconds(3), [this] { return m_done; }))
                  print(stderr, message);
          }) {}
    ~StillWorking() {
        {
            const std::lock_guard lock(m_lock);
            m_done = true;
        }
        m_woken.notify_all();
        m_waits.join();
    }

private:
    std::mutex m_lock;
    std::condition_variable m_woken;
    bool m_done = false;
    // Last, as it uses the others from when it begins.
    std::thread m_waits;
};
} // namespace

int describeCommand(const QStringList &arguments) {
    QCommandLineParser parser;
    parser.setApplicationDescription(
        "Say what is in a scene in numbers, at a frame (the scene's first by default), with no window and no GPU: "
        "each object's world-space bounds (of its mesh with modifiers applied), its parts, whether it is on the floor "
        "or rests on another object and what it floats above, what overlaps or touches what, what the camera sees "
        "and where on the render, the lights, and warnings worth acting on. A scene that would take more than a "
        "screenful is told in short: what is likeliest a mistake first, then what there is, and how to ask for the "
        "rest. --object, --tree and --collection limit what is told to those named, by place (from 0) or by name; "
        "repeat them for more.");
    parser.addHelpOption();
    parser.addPositionalArgument("describe", "Say what is in a scene in numbers", "describe");
    parser.addPositionalArgument("scene", "An .omablend scene", "<scene>");
    parser.addOption({"frame", "Describe the scene as shown at this frame", "N"});
    parser.addOption({"frames", "Say what moves, touches and overlaps over the scene's range, or over these frames: 1-48, 1,40,90 or 1-216/24", "FRAMES"});
    parser.addOption({"motion", "Say what an animator would see wrong over the scene's range, or over --frames 1-48: feet that slide, jumps, "
                                "things that go into each other, what hangs in the air, joints that lose their form"});
    parser.addOption({"loop", "With --motion: the end is to meet the beginning, so say where it doesn't"});
    parser.addOption({"object", "List only this object, by place or name (repeatable)", "ref"});
    parser.addOption({"collection", "List only what is in this collection, by name (repeatable)", "name"});
    parser.addOption({"tree", "List only this object and its children, by place or name (repeatable)", "ref"});
    parser.addOption({"list", "Print every line of one kind, the likeliest mistake first: " + listKinds().join(", ") + " (repeatable)", "kind"});
    parser.addOption({"brief", "Tell it in short, however small it is"});
    parser.addOption({"all", "Tell everything, however long it is"});
    parser.addOption({"json", "Print the result as JSON"});
    parser.process(withFramesValue(arguments));
    const bool json = parser.isSet("json");
    const QString path = parser.positionalArguments().value(1);
    auto refuse = [&](const QString &message, const QString &file) {
        if (json)
            print({{"ok", false}, {"file", file}, {"error", message}});
        print(stderr, message);
        return 1;
    };
    if (path.isEmpty())
        return refuse("Name an .omablend scene.", QString());
    if (parser.positionalArguments().size() > 2)
        return refuse("Describe one scene at a time.", QFileInfo(path).absoluteFilePath());
    Backend backend;
    if (!openAsShown(&backend, path))
        return refuse(backend.error(), QFileInfo(path).absoluteFilePath());
    const QString file = backend.filePath();
    const Timing timing = backend.timing();
    int frame = timing.first;
    if (parser.isSet("frame")) {
        bool number = false;
        frame = parser.value("frame").toInt(&number);
        if (!number || frame < Timing::minFrame || frame > Timing::maxFrame)
            return refuse(QString("--frame takes a frame from %1 to %2.").arg(Timing::minFrame).arg(Timing::maxFrame), file);
    }
    for (const QString &kind : parser.values("list"))
        if (!listKinds().contains(kind))
            return refuse(QString("--list takes %1.%2").arg(listKinds().join(", "), didYouMean(kind, listKinds())), file);
    if (parser.isSet("brief") && parser.isSet("all"))
        return refuse("Give --brief or --all, not both.", file);
    QVector<int> only;
    for (const QString &reference : parser.values("object")) {
        QString error;
        const int row = resolveObject(backend.storedObjects(), reference, &error);
        if (row < 0)
            return refuse(error, file);
        if (!only.contains(row))
            only << row;
    }
    for (const QString &reference : parser.values("tree")) {
        QString error;
        const int row = resolveObject(backend.storedObjects(), reference, &error);
        if (row < 0)
            return refuse(error, file);
        QList<int> rows{row};
        for (int id : backend.descendantsOf({backend.storedObjects()[row].id}))
            rows << backend.rowOf(id);
        std::sort(rows.begin(), rows.end());
        for (int one : std::as_const(rows))
            if (!only.contains(one))
                only << one;
    }
    for (const QString &reference : parser.values("collection")) {
        QString error;
        const QString key = resolveCollection(backend.collections(), reference, &error);
        if (key.isEmpty())
            return refuse("--collection: " + error + ".", file);
        const QList<int> inside = backend.collectionObjects(key);
        // To list none is to list all, which was not asked.
        if (inside.isEmpty())
            return refuse(QString("The collection \"%1\" is empty.").arg(reference), file);
        for (int id : inside)
            if (const int row = backend.rowOf(id); !only.contains(row))
                only << row;
    }
    if (parser.isSet("loop") && !parser.isSet("motion"))
        return refuse("--loop goes with --motion.", file);
    if (parser.isSet("motion")) {
        for (const char *option : {"frame", "list", "brief", "all"})
            if (parser.isSet(option))
                return refuse(QString("--motion looks at a stretch of frames; leave out --%1.").arg(option), file);
        MotionOptions options;
        options.first = timing.first;
        options.last = timing.last;
        options.only = only;
        options.loop = parser.isSet("loop");
        options.rules = backend.rules();
        if (const QString text = parser.value("frames"); !text.isEmpty()) {
            const QList<int> frames = parseFrames(text);
            if (frames.size() < 2 || frames.last() - frames.first() + 1 != frames.size())
                return refuse("With --motion, --frames takes one range without gaps, like 1-48.", file);
            options.first = frames.first();
            options.last = frames.last();
        }
        if (options.last - options.first >= motion::mostFrames)
            return refuse(QString("--motion looks at %1 frames at most in one go: give a range, as --frames %2-%3.")
                              .arg(motion::mostFrames).arg(options.first).arg(options.first + motion::mostFrames - 1), file);
        // It may take half a minute, and says so rather than seem to hang.
        const StillWorking working(QString("Looking at frames %1 to %2. This may take half a minute.").arg(options.first).arg(options.last));
        const QJsonObject report = motionReport(backend.storedObjects(), timing, options, file);
        print(stdout, json ? QString::fromUtf8(QJsonDocument(report).toJson(QJsonDocument::Compact)) : motionText(report));
        return 0;
    }
    if (parser.isSet("frames")) {
        for (const char *option : {"frame", "list", "brief", "all"})
            if (parser.isSet(option))
                return refuse(QString("--frames sums up a stretch of frames; leave out --%1.").arg(option), file);
        const QString text = parser.value("frames");
        QList<int> frames = parseFrames(text);
        if (text.isEmpty())
            for (int each = timing.first; each <= timing.last && frames.size() <= describeMostFrames; ++each)
                frames << each;
        if (frames.isEmpty())
            return refuse("--frames takes a range like 1-48, frames like 1,40,90, or every 24th as 1-216/24.", file);
        if (frames.size() > describeMostFrames)
            return refuse(QString("--frames looks at %1 frames at most in one go: take every so many, as 1-9000/10.").arg(describeMostFrames), file);
        const QJsonObject report = describeFrames(backend.storedObjects(), timing, frames, file, describeOptions(backend), only);
        // On one line, as it is for a script and long.
        print(stdout, json ? QString::fromUtf8(QJsonDocument(report).toJson(QJsonDocument::Compact)) : framesReportText(report));
        return 0;
    }
    // Of the whole scene whatever is asked for, as what holds an object up may
    // be something that isn't.
    const QJsonObject whole = describeScene(backend.storedObjects(), timing, frame, file, describeOptions(backend));
    const SceneReading reading = readScene(whole, backend.rules(), only);
    QJsonObject description = only.isEmpty() ? whole : onlyRows(whole, only);
    const QJsonArray rules = rulesReport(SceneState::of(backend));
    if (json) {
        description.insert("rules", rules);
        description.insert("reading", readingJson(whole, reading));
        print(description);
        return 0;
    }
    if (parser.isSet("list")) {
        for (const QString &kind : parser.values("list"))
            print(stdout, listText(kind, description, reading));
        return 0;
    }
    QString text = parser.isSet("brief") ? QString() : describeText(description, quietOf(reading), acceptedCases(reading));
    // Named one by one, objects are told in full however much there is of them.
    const bool inFull = parser.isSet("all") || (parser.isSet("object") && !parser.isSet("tree") && !parser.isSet("collection"));
    if (parser.isSet("brief") || (!inFull && text.count('\n') >= mostFullLines))
        text = briefText(whole, reading, only);
    QStringList lines{text};
    lines << rulesText(rules, true);
    print(stdout, lines.join('\n'));
    return 0;
}
