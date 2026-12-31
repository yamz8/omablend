#include "agentcommands.h"
#include "cli.h"

#include <QCommandLineParser>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImageWriter>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSet>
#include <QUuid>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <memory>
#include <vector>

#include "animation.h"
#include "backend.h"
#include "bake.h"
#include "editsave.h"
#include "heldimages.h"
#include "livesession.h"
#include "materialparts.h"
#include "modelling.h"
#include "modifiers.h"
#include "pathtrace.h"
#include "scenelock.h"
#include "sceneops.h"
#include "texture.h"
#include "variants.h"

// omablend bake: see agentcommands.h for the contract, and bake.h for how it is
// done.

namespace {
using Bake::Map;

void print(FILE *stream, const QString &text) { fprintf(stream, "%s\n", qPrintable(text)); }
QString quoted(const QString &name) { return '"' + name + '"'; }
QString inWords(const QStringList &names) {
    return names.size() < 2 ? names.join("") : names.mid(0, names.size() - 1).join(", ") + " and " + names.last();
}
QString percent(double share) {
    if (share > 0 && share < 0.0005)
        return "Less than 0.1 %";
    return QString::number(share * 100, 'f', share < 0.0995 && share > 0 ? 1 : 0) + " %";
}
double rounded(double value) { return QString::number(value, 'g', 4).toDouble(); }

// Set by Ctrl+C or a polite kill, so that nothing is left half written.
std::atomic<bool> toldToStop{false};
extern "C" void tellToStop(int) { toldToStop = true; }

// By its lasting id, as the scene may change while the pictures are made.
QJsonValue referenceTo(const SceneObject &object, int row) { return object.key.isEmpty() ? QJsonValue(row) : QJsonValue('#' + object.key); }

// The pictures on their way to the disk: all of them are put where they belong
// together, and taken away again unless the scene comes to wear them.
class Files {
public:
    ~Files() {
        if (!m_kept)
            undo();
    }
    // The first set of names that is free, or with `replace` the plain ones,
    // unless one of them is among those kept, as others wear them.
    static QHash<Map, QString> names(const QDir &folder, const QString &base, const QVector<Map> &maps, bool replace, const QSet<QString> &kept) {
        QHash<Map, QString> names;
        for (int n = 1;; ++n) {
            names.clear();
            bool available = true;
            for (Map map : maps) {
                const QString path = folder.absoluteFilePath(n == 1 ? QString("%1-%2.png").arg(base, Bake::mapName(map))
                                                                    : QString("%1-%2-%3.png").arg(base).arg(n).arg(Bake::mapName(map)));
                // QSaveFile follows a link, but the rollback would move the link itself.
                const QFileInfo file(path);
                if (file.isSymLink() || (file.exists() && (!replace || !file.isFile() || kept.contains(file.canonicalFilePath())))) {
                    available = false;
                    break;
                }
                names.insert(map, path);
            }
            if (available)
                return names;
        }
    }
    bool write(const QDir &folder, const QHash<Map, QString> &names, const QVector<Bake::Picture> &pictures, QString *error) {
        for (QString made = folder.absolutePath(); !QFileInfo::exists(made); made = QFileInfo(made).path())
            m_folders << made;
        if (!folder.mkpath(".")) {
            *error = QString("The folder %1 could not be made.").arg(folder.absolutePath());
            return false;
        }
        // On the disk under other names first, as that is what can fail.
        std::vector<std::pair<QString, std::unique_ptr<QSaveFile>>> waiting;
        for (const Bake::Picture &picture : pictures) {
            if (picture.image.isNull())
                continue;
            const QString path = names.value(picture.map);
            auto file = std::make_unique<QSaveFile>(path);
            file->setDirectWriteFallback(false);
            QImageWriter writer(file.get(), "png");
            if (!file->open(QIODevice::WriteOnly) || !writer.write(picture.image)) {
                *error = QString("%1 could not be written: %2.").arg(path, file->error() == QFileDevice::NoError ? writer.errorString() : file->errorString());
                return false;
            }
            waiting.push_back({path, std::move(file)});
        }
        for (auto &[path, file] : waiting) {
            QString before;
            if (QFileInfo::exists(path)) {
                // A copy left behind by an earlier bake may be the only one.
                before = path + ".before-bake-" + QUuid::createUuid().toString(QUuid::Id128);
                if (!QFile::rename(path, before)) {
                    *error = QString("%1 could not be replaced.").arg(path);
                    return false;
                }
            }
            m_written.push_back({path, before});
            if (!file->commit()) {
                *error = QString("%1 could not be written: %2.").arg(path, file->errorString());
                return false;
            }
        }
        return true;
    }
    void keep() {
        m_kept = true;
        for (const auto &[path, before] : m_written)
            if (!before.isEmpty())
                QFile::remove(before);
        removeFolders(); // Nothing went into them when every map is a number.
    }

private:
    // Only those made here, and only if nothing has come into them.
    void removeFolders() {
        for (const QString &folder : std::as_const(m_folders))
            QDir().rmdir(folder);
    }
    void undo() {
        for (const auto &[path, before] : m_written) {
            QFile::remove(path);
            if (!before.isEmpty())
                QFile::rename(before, path);
        }
        removeFolders();
    }
    std::vector<std::pair<QString, QString>> m_written; // Each with where what was there is meanwhile.
    QStringList m_folders;
    bool m_kept = false;
};

// Letters and digits of any language, and a dash for what comes between them.
QString fileNameFor(const QString &name) {
    QString plain;
    for (const QChar c : name)
        if (c.isLetterOrNumber() || c == '_')
            plain += c;
        else if (!plain.isEmpty() && !plain.endsWith('-'))
            plain += '-';
    while (plain.endsWith('-'))
        plain.chop(1);
    plain.truncate(60);
    return plain.isEmpty() ? QStringLiteral("baked") : plain;
}

// The fields of a material that no picture is made of: the same for all of what
// is baked, they are carried over, and otherwise they are lost.
QJsonObject uncarried(const SurfaceMaterial &material) {
    const MaterialLayers &layers = material.layers;
    QJsonObject fields{{"transmission", rounded(material.transmission)}, {"clearcoat", rounded(layers.clearcoat)}, {"sheen", rounded(layers.sheen)}, {"subsurface", rounded(layers.subsurface)}};
    // What a thing without it has beside it is no difference.
    if (material.transmission > 0)
        fields.insert("ior", rounded(material.ior));
    if (layers.clearcoat > 0)
        fields.insert("clearcoatRoughness", rounded(layers.clearcoatRoughness));
    if (layers.sheen > 0)
        fields.insert("sheenRoughness", rounded(layers.sheenRoughness)), fields.insert("sheenColor", layers.sheenColor.name());
    if (layers.subsurface > 0)
        fields.insert("subsurfaceRadius", rounded(layers.subsurfaceRadius)), fields.insert("subsurfaceColor", layers.subsurfaceColor.name());
    return fields;
}
} // namespace

int bakeCommand(const QStringList &arguments) {
    QCommandLineParser parser;
    parser.setApplicationDescription(
        "Work out pictures of an object's surface from the traced scene and put them on it, so that a detailed object with recipes, several materials and lights "
        "becomes a light one that looks the same, in Omablend and in any other program. The pictures are the object's own, or with --from those of detailed objects "
        "put onto a simple one that stands in the same place. Needs no GPU. All or nothing, as edit is, and one step to undo in an open window.");
    parser.addHelpOption();
    parser.addPositionalArgument("bake", "Put an object's look in pictures", "bake");
    parser.addPositionalArgument("scene", "An .omablend scene", "<scene>");
    parser.addOption({"object", "The object that gets the pictures, by index or name; again for more, which then share them", "ref"});
    parser.addOption({"from", "Bake from this object, or all of this collection, instead of the object itself; again for more", "ref"});
    parser.addOption({"maps", "What to bake, of " + Bake::mapNames().join(", ") + " (default: all but the last two, and opacity where something is clear). light: the light that "
                              "falls on it, by itself, a file and no more. look: all of what is seen, light and colour together, which the object then gives off by itself",
                      "names"});
    parser.addOption({"size", QString("The pictures' side in pixels, %1 to %2 (default 1024)").arg(Bake::minSize).arg(Bake::maxSize), "px"});
    parser.addOption({"samples", QString("Rays for each pixel, 1 to %1 (default 64)").arg(Bake::maxSamples), "N"});
    parser.addOption({"reach", "With --from: how far from the object's surface to look, in scene units (default: found from the shapes)", "distance"});
    parser.addOption({"margin", "Pixels between the pieces of a new layout (default: a 128th of the size, so that smaller copies of the picture keep them apart too)", "px"});
    parser.addOption({"unwrap", "Lay the object out anew, though it has coordinates of its own"});
    parser.addOption({"frame", "The frame of the animation to bake (default: the first)", "N"});
    parser.addOption({"hide", "With --from: hide those objects afterwards"});
    parser.addOption({"pictures", "The folder for the pictures (default: textures, beside the scene)", "folder"});
    parser.addOption({"name", "What the pictures' names begin with (default: the object's name)", "name"});
    parser.addOption({"replace", "Write over pictures of the same names, which are otherwise left and the new ones numbered"});
    parser.addOption({"out", "Save the scene to this file and leave the one it came from as it was", "file"});
    parser.addOption({"dry-run", "Say how it would be laid out and what would be written, but bake nothing"});
    parser.addOption({"json", "Print the result as JSON"});
    int failed = 0;
    if (!takeCommandArguments(parser, arguments, &failed))
        return failed;

    const bool json = parser.isSet("json"), dry = parser.isSet("dry-run");
    const auto failWith = [&](const QString &message, const QJsonObject &extra = {}) {
        if (json) {
            QJsonObject result{{"ok", false}, {"error", message}};
            for (auto it = extra.begin(); it != extra.end(); ++it)
                result.insert(it.key(), it.value());
            fprintf(stdout, "%s", QJsonDocument(result).toJson().constData());
        }
        print(stderr, message);
        return 1;
    };
    const QStringList positional = parser.positionalArguments().mid(1);
    if (positional.isEmpty())
        return failWith("Name an .omablend scene. See omablend bake --help.");
    if (positional.size() > 1)
        return failWith(QString("%1 is extra: name one scene, and what to bake with --object.").arg(positional[1]));
    if (parser.isSet("out") && parser.value("out").isEmpty())
        return failWith("Name a file with --out.");
    if (!PathTrace::available())
        return failWith("This Omablend was built without Embree, which bake needs.");
    if (!parser.isSet("object"))
        return failWith("Say which object gets the pictures with --object.");

    // A number an option gives, or a sentence that says what it takes.
    QString wrong;
    const auto number = [&](const QString &option, double least, double most, bool whole, double otherwise) {
        if (!parser.isSet(option))
            return otherwise;
        bool ok = false;
        const double value = parser.value(option).toDouble(&ok);
        if (!ok || !(value >= least && value <= most) || (whole && value != std::floor(value)))
            wrong = QString("--%1 takes a %2 from %3 to %4.").arg(option, whole ? "whole number" : "number").arg(least).arg(most);
        return value;
    };
    Bake::Job job;
    job.size = int(number("size", Bake::minSize, Bake::maxSize, true, 1024));
    job.samples = int(number("samples", 1, Bake::maxSamples, true, 64));
    job.reach = number("reach", 1e-6, 1e6, false, 0);
    const int margin = int(number("margin", 1, 256, true, Bake::marginFor(job.size)));
    const int frame = int(number("frame", Timing::minFrame, Timing::maxFrame, true, 0));
    if (!wrong.isEmpty())
        return failWith(wrong);
    if (parser.isSet("margin") && margin > job.size / 20)
        return failWith(QString("--margin can be no more than a twentieth of the picture's side, which is %1 pixels here.").arg(job.size / 20));
    job.fromOthers = parser.isSet("from");
    for (const char *option : {"reach", "hide"})
        if (parser.isSet(option) && !job.fromOthers)
            return failWith(QString("--%1 goes with --from.").arg(option));

    QVector<Map> asked;
    for (const QString &value : parser.values("maps"))
        for (const QString &part : value.split(',')) {
            const QString name = part.trimmed().toLower();
            const int at = int(Bake::mapNames().indexOf(name));
            if (at < 0)
                return failWith(QString("There is no map %1. The maps are %2.").arg(quoted(part.trimmed()), Bake::mapNames().join(", ")));
            if (!asked.contains(Map(at)))
                asked << Map(at);
        }
    if (asked.contains(Map::Look))
        for (Map map : asked)
            if (map != Map::Look && map != Map::Opacity && map != Map::Light)
                return failWith(QString("look has the light and the colour in it already, so it can't be worn with %1: bake them by themselves.").arg(Bake::mapName(map)));

    bool inWindow = false;
    Backend backend;
    backend.keepNoHistory();
    if (!openAsShown(&backend, positional[0], &inWindow))
        return failWith(backend.error());
    if (parser.isSet("frame"))
        backend.setCurrentFrame(frame);
    job.scene = backend.objects();
    job.environment = backend.environment();

    // Who gets them, and whose they are.
    QString error;
    QVector<int> targets, sources;
    for (const QString &reference : parser.values("object")) {
        const int row = resolveObject(job.scene, reference, &error);
        if (row < 0)
            return failWith(error);
        if (!job.scene[row].hasMesh() || drawnMesh(job.scene[row]).isEmpty())
            return failWith(QString("%1 has no surface to put pictures on.").arg(quoted(job.scene[row].name)));
        if (!targets.contains(row))
            targets << row;
    }
    for (const QString &reference : parser.values("from")) {
        QVector<int> rows;
        QString no;
        if (const int row = resolveObject(job.scene, reference, &error); row >= 0) {
            rows << row;
        } else if (const QString key = resolveCollection(backend.collections(), reference, &no); !key.isEmpty()) {
            const QSet<QString> in = collectionTree(backend.collections(), key);
            for (int i = 0; i < job.scene.size(); ++i)
                if (in.contains(job.scene[i].collection) && job.scene[i].hasMesh() && !targets.contains(i))
                    rows << i;
            if (rows.isEmpty())
                return failWith(QString("Nothing in %1 has a surface to bake from.").arg(quoted(reference)));
        } else {
            return failWith(error);
        }
        for (int row : std::as_const(rows)) {
            if (targets.contains(row))
                return failWith(QString("%1 can't be baked from itself onto itself: leave --from out for that.").arg(quoted(job.scene[row].name)));
            if (!job.scene[row].hasMesh() || drawnMesh(job.scene[row]).isEmpty())
                return failWith(QString("%1 has no surface to bake from.").arg(quoted(job.scene[row].name)));
            if (!sources.contains(row))
                sources << row;
        }
    }
    // Who shares with each. Those that share its mesh and its material are laid
    // out and dressed with it. One that shares only the mesh would have what it
    // wears laid another way, and one that shares only the material would wear
    // pictures laid for another shape: from those it is unlinked.
    struct Sharers {
        QStringList both, mesh, material;
        QString unlinks(bool anew) const {
            const bool ownMesh = anew && !mesh.isEmpty(), ownMaterial = !material.isEmpty();
            return !ownMesh && !ownMaterial ? QString() : (ownMesh && ownMaterial) || !both.isEmpty() ? QString("both") : ownMesh ? QString("mesh") : QString("material");
        }
    };
    QVector<Sharers> sharers;
    QStringList targetNames, sourceNames, warnings;
    QVector<int> ids;
    for (int row : std::as_const(targets)) {
        targetNames << job.scene[row].name;
        ids << job.scene[row].id;
        for (int other : std::as_const(targets))
            if (other < row && job.scene[other].meshId == job.scene[row].meshId && !job.scene[row].meshId.isEmpty())
                return failWith(QString("%1 and %2 share one mesh, so they can't have places of their own in the pictures: bake one of them, which the other then wears too, or unlink them first.")
                                    .arg(quoted(job.scene[other].name), quoted(job.scene[row].name)));
        Sharers with;
        for (int other = 0; other < job.scene.size(); ++other) {
            const SceneObject &one = job.scene[other];
            const bool mesh = one.meshId == job.scene[row].meshId && !one.meshId.isEmpty(), material = one.materialId == job.scene[row].materialId && !one.materialId.isEmpty();
            if (!targets.contains(other) && (mesh || material))
                (mesh && material ? with.both : mesh ? with.mesh : with.material) << quoted(one.name);
        }
        sharers << with;
    }
    if (!job.fromOthers)
        sources = targets;
    for (int row : std::as_const(sources)) {
        sourceNames << job.scene[row].name;
        job.of << job.scene[row];
        if (!job.scene[row].hairs.isEmpty())
            warnings << QString("The hair on %1 isn't baked, only the surface under it.").arg(quoted(job.scene[row].name));
    }
    job.rows = sources;
    if (job.fromOthers)
        job.leftOut = targets;

    // What the sources wear, for what no picture says.
    QVector<QJsonObject> others;
    bool anyClear = false, anySoft = false;
    for (const SceneObject &object : std::as_const(job.of))
        for (const WornMaterial &worn : wornMaterials(object).list) {
            others << uncarried(worn.material);
            anyClear = anyClear || worn.material.texture.isClear();
            anySoft = anySoft || (worn.material.texture.isClear() && worn.material.texture.alpha == TextureAlpha::Soft);
        }
    job.maps = asked;
    if (asked.isEmpty()) {
        job.maps = {Map::Color, Map::Normal, Map::Roughness, Map::Metallic, Map::Emission, Map::Occlusion};
        if (anyClear)
            job.maps << Map::Opacity;
    }
    std::sort(job.maps.begin(), job.maps.end());
    const auto wants = [&](Map map) { return job.maps.contains(map); };
    const bool look = wants(Map::Look), whole = look || (wants(Map::Color) && wants(Map::Roughness) && wants(Map::Metallic));
    // Light by itself is only a file: the object stays as it is.
    const bool worn = std::any_of(job.maps.cbegin(), job.maps.cend(), [](Map map) { return map != Map::Light; });
    for (int row : std::as_const(targets))
        for (const Track &track : job.scene[row].tracks) {
            const Channel channel = track.of().channel;
            if ((channel == Channel::Color && (look || wants(Map::Color))) || (channel == Channel::Metallic && (look || wants(Map::Metallic)))
                || (channel == Channel::Roughness && (look || wants(Map::Roughness))) || (channel == Channel::Emission && (look || wants(Map::Emission))))
                return failWith(QString("%1 has keys on %2, and a picture is the same in every frame: take the keys away with the unkey operation first, or leave that map out with --maps.")
                                    .arg(quoted(job.scene[row].name), keyedName(track.of())));
        }

    // Laid out on a copy of the scene, by the operations that then change the
    // real one, so that what they do is known before the long work begins.
    Backend tried;
    QJsonArray ops;
    int islands = 0;
    Bake::Layout layout;
    const auto shownNow = [&] {
        QVector<SceneObject> now;
        for (int id : std::as_const(ids))
            for (const SceneObject &object : tried.objects())
                if (object.id == id)
                    now << object;
        return now;
    };
    const auto rowIn = [&](const Backend &scene, int id) {
        const QVector<SceneObject> &all = scene.objects();
        for (int i = 0; i < all.size(); ++i)
            if (all[i].id == id)
                return i;
        return -1;
    };
    const auto applied = [&](Backend *scene, const QJsonArray &batch) {
        QJsonArray results;
        int failedAt = -1;
        return applyOps(*scene, batch, &results, &error, &failedAt);
    };
    // Those whose modifiers are done for good first: what a recipe or a joined
    // solid wears can't be told to wear anything else while it is live, and one
    // that repeats the mesh repeats its coordinates.
    QSet<int> done;
    for (int i = 0; i < targets.size(); ++i)
        if (worn && shownParts(job.scene[targets[i]]).size() > job.scene[targets[i]].parts.size())
            done << i;
    bool anew = parser.isSet("unwrap");
    for (;;) {
        ops = {};
        tried.keepNoHistory();
        tried.startFrom(backend);
        tried.setCurrentFrame(backend.currentFrame());
        for (int i = 0; worn && i < targets.size(); ++i)
            if (const QString share = sharers[i].unlinks(anew); !share.isEmpty())
                ops << QJsonObject{{"op", "unlink"}, {"object", referenceTo(job.scene[targets[i]], targets[i])}, {"share", share}};
        for (int i = 0; i < targets.size(); ++i) {
            const SceneObject &object = job.scene[targets[i]];
            if (const int last = lastToBake(object); done.contains(i) && last >= 0)
                ops << QJsonObject{{"op", "modifier"}, {"object", referenceTo(object, targets[i])}, {"index", last}, {"apply", true}};
        }
        if (!applied(&tried, ops))
            return failWith(QString("The modifiers can't be applied, which this needs: %1").arg(error));
        if (anew) {
            QVector<QVector<QVector2D>> coordinates;
            if (!Bake::layOut(shownNow(), job.size, margin, &coordinates, &islands, &error))
                return failWith(QString("%1 can't be laid out flat: %2.").arg(inWords(targetNames), error));
            QJsonArray laying;
            for (int i = 0; i < targets.size(); ++i) {
                QJsonArray values;
                for (const QVector2D &at : std::as_const(coordinates[i]))
                    values << QJsonArray{at.x(), at.y()};
                laying << QJsonObject{{"op", "attribute"}, {"object", referenceTo(job.scene[targets[i]], rowIn(tried, ids[i]))}, {"name", "uv"}, {"on", "corner"}, {"type", "vector2"}, {"values", values}};
            }
            if (!applied(&tried, laying))
                return failWith(error);
            for (const QJsonValue &op : std::as_const(laying))
                ops << op;
        }
        layout = Bake::layoutOf(shownNow());
        if (layout.good())
            break;
        const auto isBad = [&](int i) { return i == layout.without || i == layout.outside || layout.over.value(i) > Bake::Layout::mostOver; };
        if (!anew) {
            // One that has none, or several that were each laid out for
            // themselves, are laid out here. One that was laid out by somebody
            // for a reason isn't, unless they say so.
            if (layout.without < 0 && targets.size() == 1) {
                const QString name = quoted(targetNames[0]);
                const QString how = " Bake with --unwrap to have it laid out anew, or lay it out so yourself (omablend guide materials).";
                if (layout.outside >= 0)
                    return failWith(QString("The coordinates of %1 go outside the picture, where it would repeat.").arg(name) + how);
                return failWith(QString("The coordinates of %1 overlap: %2 of what they cover is used by more than one place of it%3, and a pixel can only be of one.")
                                        .arg(name, percent(layout.over[0]), lastToBake(job.scene[targets[0]]) >= 0 ? ", which its modifiers may have repeated" : "")
                                    + how,
                                {{"overlap", rounded(layout.over[0])}});
            }
            anew = true;
            continue;
        }
        bool more = false;
        for (int i = 0; i < targets.size(); ++i)
            if (isBad(i) && !done.contains(i) && lastToBake(job.scene[targets[i]]) >= 0)
                done << i, more = true;
        if (!more)
            return failWith(QString("%1 can't be laid out flat without overlapping.").arg(inWords(targetNames)));
    }
    job.onto = shownNow();
    for (int i = 0; worn && i < targets.size(); ++i) {
        const auto few = [](const QStringList &all) { return all.size() > 5 ? all.mid(0, 5).join(", ") + " and others" : inWords(all); };
        const Sharers &with = sharers[i];
        if (const QString share = with.unlinks(anew); !share.isEmpty())
            warnings << QString("%1 no longer shares its %2 with %3, which the pictures would have changed.")
                            .arg(quoted(targetNames[i]), share == "both" ? "mesh and material" : share,
                                 few(with.both + (share == "material" ? QStringList() : with.mesh) + (share == "mesh" ? QStringList() : with.material)));
        else if (!with.both.isEmpty())
            warnings << QString("%1 shares its mesh and material with %2, so the pictures are worn there too.").arg(quoted(targetNames[i]), few(with.both));
    }
    for (int i : std::as_const(done))
        if (lastToBake(job.scene[targets[i]]) >= 0)
            warnings << QString("The modifiers of %1 are applied, as what they make needs coordinates of its own.").arg(quoted(targetNames[i]));

    // What is worn already stays only where it was laid as the new ones are.
    QVector<QJsonObject> textures;
    for (int i = 0; worn && i < job.onto.size(); ++i) {
        const SceneObject &object = job.onto[i];
        const SceneTexture &texture = object.material.texture;
        const bool several = !shownParts(object).isEmpty();
        const bool stays = !anew && !several && !look && texture.fit != TextureFit::Face && !liesOnce(texture.fit) && texture.rotation == 0 && texture.tileSize() == 1;
        QStringList lost;
        forEachTexture(object, [&](const SceneTexture &one) {
            for (const TexturePicture &picture : texturePictures()) {
                const Map map = picture.field == "image" ? Map::Color : Map(std::max(qsizetype(0), Bake::mapNames().indexOf(picture.field)));
                if (!(one.*picture.path).isEmpty() && !wants(map) && !lost.contains(Bake::mapName(map)))
                    lost << Bake::mapName(map);
            }
        });
        if (!whole && several)
            return failWith(QString("%1 wears several materials, which become one: bake color, roughness and metallic as well.").arg(quoted(object.name)));
        if (!stays && !look && !job.fromOthers && !lost.isEmpty())
            return failWith(QString("%1 wears a picture for %2 that is laid another way than the new ones will be: bake that as well, or leave --maps out.").arg(quoted(object.name), inWords(lost)));
        textures << (stays && texture.isSet() ? textureToJson(texture) : QJsonObject());
    }

    // What the scene comes to wear, by the pictures or, when nothing is baked
    // yet, by none.
    const auto wearing = [&](const QVector<Bake::Picture> &pictures, const QHash<Map, QString> &names) {
        QJsonArray batch = ops;
        for (int i = 0; worn && i < job.onto.size(); ++i) {
            const QJsonValue who = referenceTo(job.scene[targets[i]], rowIn(tried, ids[i]));
            for (const MaterialPart &part : job.onto[i].parts)
                batch << QJsonObject{{"op", "paint"}, {"object", who}, {"material", part.name}, {"remove", true}};
            QJsonObject set{{"op", "set"}, {"object", who}}, texture = textures[i];
            bool clear = false;
            for (const Bake::Picture &picture : pictures) {
                if (picture.map == Map::Light)
                    continue;
                const QString field = picture.map == Map::Color ? "image" : picture.map == Map::Look ? "emission" : Bake::mapName(picture.map);
                texture.remove(field);
                if (!picture.image.isNull())
                    texture.insert(field, names.value(picture.map));
                const double value = rounded(picture.value.redF());
                switch (picture.map) {
                case Map::Color: set.insert("color", picture.image.isNull() ? picture.value.name() : "#ffffff"); break;
                case Map::Roughness:
                case Map::Metallic: set.insert(field, picture.image.isNull() ? value : 1); break;
                case Map::Emission: set.insert(field, std::min(double(SurfaceMaterial::maxEmission), rounded(picture.strength))); break;
                case Map::Opacity: clear = !picture.image.isNull(); break;
                case Map::Look:
                    set.insert("color", "#000000"), set.insert("roughness", 1), set.insert("metallic", 0);
                    set.insert("emission", std::min(double(SurfaceMaterial::maxEmission), rounded(picture.strength)));
                    break;
                default: break;
                }
            }
            if (clear)
                texture.insert("alpha", anySoft ? "soft" : "cut");
            else if (wants(Map::Opacity) || wants(Map::Color))
                if (!texture.contains("opacity"))
                    texture.remove("alpha"), texture.remove("cutoff");
            if (whole) {
                // Given by all of them alike, or taken from all.
                const QJsonObject none = uncarried({});
                const bool alike = !look && std::all_of(others.cbegin(), others.cend(), [&](const QJsonObject &one) { return one == others.first(); });
                const QJsonObject &carried = alike ? others.first() : none;
                for (auto it = carried.begin(); it != carried.end(); ++it)
                    set.insert(it.key(), it.value());
                // What varied by itself is in the pictures now.
                set.insert("vary", QJsonValue::Null);
            }
            const bool pictured = std::any_of(texturePictures().cbegin(), texturePictures().cend(), [&](const TexturePicture &one) { return texture.contains(one.field); });
            set.insert("texture", pictured ? QJsonValue(texture) : QJsonValue(QJsonValue::Null));
            batch << set;
        }
        if (parser.isSet("hide"))
            for (int row : std::as_const(sources))
                batch << QJsonObject{{"op", "set"}, {"object", referenceTo(job.scene[row], rowIn(tried, job.scene[row].id))}, {"visible", false}};
        return batch;
    };
    {
        const auto brings = [](const QVector<SceneObject> &objects, bool MaterialVary::Made::*what) {
            for (const SceneObject &object : objects)
                for (const WornMaterial &worn : wornMaterials(object).list)
                    if (worn.material.vary.isSet() && (!what || worn.material.vary.made().*what))
                        return true;
            return false;
        };
        QStringList lost;
        if (whole && !look && !wants(Map::Normal) && brings(job.of, &MaterialVary::Made::bumps))
            lost << "bumps";
        if (whole && !look && !wants(Map::Emission) && brings(job.of, &MaterialVary::Made::glows))
            lost << "emission";
        if (!lost.isEmpty())
            warnings << QString("Lost: the %1 that varied by formulas, as there is no picture of it among the maps.").arg(inWords(lost));
        if (worn && !whole && brings(job.onto, nullptr))
            warnings << "What the material varies by formulas goes on over these pictures; bake color, roughness and metallic as well to have it in pictures instead.";
    }
    if (whole && !look && !std::all_of(others.cbegin(), others.cend(), [&](const QJsonObject &one) { return one == others.first(); })) {
        QStringList fields;
        for (const QJsonObject &one : std::as_const(others))
            for (const char *field : {"transmission", "clearcoat", "sheen", "subsurface"})
                if (one.value(field).toDouble() > 0 && !fields.contains(field))
                    fields << field;
        if (!fields.isEmpty())
            warnings << QString("Lost: %1, which only some of what is baked has and no picture says.").arg(inWords(fields));
    }
    {
        // Tried with nothing in the pictures' places, so that a scene that
        // wouldn't take them says so now.
        Backend trial;
        trial.keepNoHistory();
        trial.startFrom(backend);
        QVector<Bake::Picture> blank;
        for (Map map : std::as_const(job.maps))
            blank << Bake::Picture{map, {}, Qt::white, 1};
        if (!applied(&trial, wearing(blank, {})))
            return failWith(error);
    }

    const QString scene = parser.isSet("out") ? parser.value("out") : positional[0];
    const QDir folder(parser.isSet("pictures") ? QFileInfo(parser.value("pictures")).absoluteFilePath() : texturesFolder(scene));
    const QString base = fileNameFor(parser.isSet("name") ? parser.value("name") : targets.size() > 1 ? targetNames[0] + " atlas" : targetNames[0]);

    Bake::Baked baked;
    QElapsedTimer clock;
    clock.start();
    double seconds = 0;
    if (dry) {
        if (job.fromOthers) {
            baked.reachOut = baked.reachIn = job.reach;
            if (job.reach <= 0)
                Bake::findReach(job.onto, job.of, &baked.reachOut, &baked.reachIn);
        }
    } else {
        // From here on a stop leaves everything as it was.
        std::signal(SIGINT, tellToStop);
        std::signal(SIGTERM, tellToStop);
        QStringList names;
        for (Map map : std::as_const(job.maps))
            names << Bake::mapName(map);
        print(stderr, QString("Baking %1 at %2 × %2, up to %3 rays a pixel, over %4 of the picture.").arg(inWords(names)).arg(job.size).arg(job.samples).arg(percent(layout.coverage)));
        qint64 told = 0;
        baked = Bake::bake(job, [&](double share) {
            if (toldToStop)
                return false;
            if (share > 0.01 && share < 1 && clock.elapsed() - told > 5000) {
                told = clock.elapsed();
                const int left = int(std::ceil(told / 1000.0 / share * (1 - share)));
                print(stderr, QString("Baked %1 %, about %2 left").arg(int(share * 100)).arg(left < 60 ? QString("%1 s").arg(left) : QString("%1 min %2 s").arg(left / 60).arg(left % 60)));
            }
            return true;
        });
        seconds = clock.elapsed() / 1000.0;
        if (baked.stopped || toldToStop)
            return failWith("Stopped; nothing was changed.");
        if (!baked.problem.isEmpty())
            return failWith(baked.problem);
        if (baked.missed >= 1)
            return failWith(QString("Nothing of %1 lies within %2 of %3's surface, so there is nothing to bake. The simple object belongs in the same place as the detailed ones; if it is there, give a larger --reach.")
                                .arg(inWords(sourceNames)).arg(rounded(std::max(baked.reachOut, baked.reachIn))).arg(targetNames[0]));
        if (baked.missed > 0.02 && !wants(Map::Opacity))
            warnings << (job.fromOthers ? QString("%1 of the surface found nothing of %2 within reach, and is filled from what lies beside it: give a larger --reach, or a simple object that lies closer.")
                                                .arg(percent(baked.missed), inWords(sourceNames))
                                        : QString("%1 of the surface is clear, and is filled from what lies beside it.").arg(percent(baked.missed)));
        if (!PathTrace::canDenoise() && (wants(Map::Light) || look || wants(Map::Occlusion)))
            warnings << "The grain isn't cleaned, as this Omablend was built without Open Image Denoise: give more --samples.";
    }

    // Pictures that something else wears aren't written over: another object
    // of the scene, or, as they all keep theirs in one folder, the scene a
    // variant is of or another variant of it.
    QSet<QString> kept;
    const bool replace = parser.isSet("replace"), copy = !sameSceneFile(scene, positional[0]);
    if (replace || (copy && QFileInfo::exists(scene))) {
        const auto keep = [&](const SceneObject &object) {
            forEachTexture(object, [&](const SceneTexture &texture) {
                for (const TexturePicture &picture : texturePictures())
                    if (const QString path = QFileInfo(texture.*picture.path).canonicalFilePath(); !path.isEmpty())
                        kept << path;
            });
        };
        // With --out even the targets still wear their pictures in the original.
        for (int i = 0; i < job.scene.size(); ++i) {
            const auto shares = [&](int row) { return !job.scene[i].materialId.isEmpty() && job.scene[i].materialId == job.scene[row].materialId; };
            if (copy || (!targets.contains(i) && std::none_of(targets.cbegin(), targets.cend(), shares)))
                keep(job.scene[i]);
        }
        const QString of = sceneOfVariant(positional[0]), whole = of.isEmpty() ? positional[0] : of;
        QStringList files{whole};
        for (const Variant &variant : variantsOf(whole))
            files << variant.path;
        for (const QString &path : std::as_const(files))
            if (Backend other; ((copy && inWindow) || !sameSceneFile(path, positional[0])) && QFileInfo::exists(path) && other.open(path))
                for (const SceneObject &object : other.storedObjects())
                    keep(object);
        if (copy && kept.contains(QFileInfo(scene).canonicalFilePath()))
            return failWith(QString("--out would write over the picture %1.").arg(scene));
    }
    const QHash<Map, QString> names = Files::names(folder, base, job.maps, replace, kept);
    for (const QString &path : names)
        if (sameSceneFile(path, scene) || (copy && sameSceneFile(path, positional[0])))
            return failWith(QString("The picture %1 would be written over the scene. Give another --name.").arg(path));
    if (replace && !kept.isEmpty() && names != Files::names(folder, base, job.maps, true, {}))
        warnings << "The pictures of that name are worn by something else too, so they are left and the new ones are numbered.";
    EditJob edit;
    // What took minutes isn't thrown away because the person is in a dialog.
    edit.waitMilliseconds = 600000, edit.givenUp = [] { return toldToStop.load(); };
    edit.path = positional[0], edit.out = parser.value("out"), edit.inWindow = inWindow;
    QJsonObject saved, extra;
    Files files;
    if (!dry) {
        if (!files.write(folder, names, baked.pictures, &error))
            return failWith(error);
        if (toldToStop)
            return failWith("Stopped; nothing was changed.");
        // Light alone changes nothing in the scene, unless it is to be saved elsewhere.
        if (const QJsonArray batch = wearing(baked.pictures, names); (!batch.isEmpty() || !edit.out.isEmpty()) && !editAndSave(backend, edit, batch, &saved, &error, &extra))
            return failWith(error + " Nothing was changed, and no picture is left.", extra);
        files.keep();
    }

    const bool changed = !saved.isEmpty(), live = saved.contains("saved"), written = changed && saved.value("saved").toBool(true);
    const QString file = QFileInfo(changed ? edit.target : scene).absoluteFilePath();
    const QString laidHow = !anew ? "its own" : "new";
    if (json) {
        QJsonArray maps, objects;
        for (const Bake::Picture &picture : std::as_const(baked.pictures)) {
            QJsonObject one{{"map", Bake::mapName(picture.map)}, {"file", picture.image.isNull() ? QJsonValue() : QJsonValue(names.value(picture.map))}};
            const bool lit = picture.map == Map::Emission || picture.map == Map::Light || picture.map == Map::Look;
            if (lit)
                one.insert("strength", rounded(picture.strength));
            else if (picture.image.isNull())
                one.insert("value", picture.map == Map::Color ? QJsonValue(picture.value.name()) : picture.map == Map::Normal ? QJsonValue("flat") : QJsonValue(rounded(picture.value.redF())));
            maps << one;
        }
        if (dry)
            for (Map map : std::as_const(job.maps))
                maps << QJsonObject{{"map", Bake::mapName(map)}, {"file", names.value(map)}};
        for (int i = 0; i < targets.size(); ++i)
            objects << QJsonObject{{"index", rowIn(tried, ids[i])}, {"name", targetNames[i]}, {"faces", int(drawnMesh(job.onto[i]).faces.size())}};
        QJsonObject result{{"ok", true}, {"file", file}, {"written", written}, {"inWindow", live}, {"dryRun", dry}, {"objects", objects}, {"maps", maps}, {"size", job.size}, {"samples", job.samples},
                           {"layout", QJsonObject{{"new", anew}, {"covers", rounded(layout.coverage)}}}, {"warnings", QJsonArray::fromStringList(warnings)}};
        if (anew) {
            QJsonObject laid = result.value("layout").toObject();
            laid.insert("islands", islands), laid.insert("margin", margin);
            result.insert("layout", laid);
        }
        if (job.fromOthers) {
            result.insert("from", QJsonArray::fromStringList(sourceNames));
            result.insert("reach", QJsonObject{{"out", rounded(baked.reachOut)}, {"in", rounded(baked.reachIn)}, {"found", job.reach <= 0}});
        }
        if (!dry) {
            result.insert("missed", rounded(baked.missed));
            result.insert("pixelsPerUnit", rounded(baked.texelsAUnit));
            result.insert("denoised", baked.denoised);
            result.insert("seconds", rounded(seconds));
        }
        if (changed)
            result.insert("changes", saved.value("changes"));
        fprintf(stdout, "%s", QJsonDocument(result).toJson().constData());
        return 0;
    }
    print(stdout, QString("%1%2: %3 layout%4, covering %5 of the picture").arg(inWords(targetNames), job.fromOthers ? " from " + inWords(sourceNames) : QString(), laidHow)
                      .arg(anew ? QString(" of %1 piece%2, %3 pixels apart").arg(islands).arg(islands == 1 ? "" : "s").arg(margin) : QString(), percent(layout.coverage)));
    if (job.fromOthers)
        print(stdout, QString("Looked %1 out from the surface and %2 in%3").arg(rounded(baked.reachOut)).arg(rounded(baked.reachIn)).arg(job.reach > 0 ? "" : ", found from the shapes"));
    if (dry) {
        for (Map map : std::as_const(job.maps))
            print(stdout, QString("Would write %1, unless it is the same all over").arg(names.value(map)));
    } else {
        for (const Bake::Picture &picture : std::as_const(baked.pictures)) {
            const QString name = Bake::mapName(picture.map);
            const bool lit = picture.map == Map::Emission || picture.map == Map::Light || picture.map == Map::Look;
            if (!picture.image.isNull())
                print(stdout, QString("  %1: %2").arg(name, names.value(picture.map)) + (lit ? QString(", times %1").arg(rounded(picture.strength)) : QString()));
            else if (lit)
                print(stdout, QString("  %1: none, so no picture").arg(name));
            else if (picture.map == Map::Normal)
                print(stdout, "  normal: nothing but the shape itself, so no picture");
            else
                print(stdout, QString("  %1: %2 all over, so no picture").arg(name, picture.map == Map::Color ? picture.value.name() : QString::number(rounded(picture.value.redF()))));
        }
        if (job.fromOthers)
            print(stdout, QString("%1 of the surface found nothing").arg(percent(baked.missed)));
        print(stdout, QString("%1 pixels to a scene unit, in %2 s").arg(rounded(baked.texelsAUnit)).arg(rounded(seconds)));
    }
    for (const QString &warning : std::as_const(warnings))
        print(stdout, warning);
    print(stdout, dry        ? QString("Would save (dry run) %1").arg(scene)
                  : !changed ? QString("The scene is as it was")
                  : !live    ? QString("Saved %1").arg(edit.target)
                  : written  ? QString("Changed in the open window, and saved %1").arg(edit.target)
                             : QString("Changed in the open window, which has unsaved changes of the person's, so %1 is not saved yet").arg(edit.target));
    return 0;
}
