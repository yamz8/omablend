#pragma once

#include <QByteArray>
#include <QFileInfo>
#include <QHash>
#include <QSet>
#include <QStringList>
#include <QVector>
#include <memory>
#include <vector>

#include "usdlayer.h"

// A USD scene as its files make it together: every prim with what each layer
// says of it, the strongest first. Sublayers, inherits, variants as they are
// chosen, references, payloads and specializes are worked in, in that order of
// strength. A prim is put together when it is first asked for.
//
// A file may name others beside it or in a folder below, and one in a .usdz
// only those in the same package. Nothing else is opened, whatever it asks for.
// What it names that can't be had is gone without, and said.
//
// Simpler than OpenUSD's in a few ways: an edit to a list is held against the
// layers of its own file only, a class that a referenced file inherits isn't
// looked for in the one that refers to it, and specializes are weaker than what
// stands beside them but not than everything else.
class UsdScene {
public:
    UsdScene(const QString &path, qint64 limit) : m_info(path), m_limit(limit) {}

    // False with error said, or tooLarge, when the file itself can't be read.
    bool open(const QString &path);
    QString error;
    bool tooLarge = false;

    // One layer's word on a prim.
    struct Source {
        int layer = 0;
        int spec = 0;
        int stack = 0;
        int map = -1;  // How its paths and times are said in the scene.
        int group = 0; // Those that one reference brought have the same.
        double offset = 0, scale = 1; // Of the layer's times in its stack.
    };
    struct Prim {
        QByteArray name;
        int parent = -1;
        int depth = 0;
        std::vector<Source> sources;
        bool isDefined = false, isClass = false, isActive = true;
        QByteArray type;
        QString displayName;
        bool hasChildren = false; // Whether these are worked out.
        QVector<int> children;
        QHash<QByteArray, int> known; // By name, -1 for none.
    };

    const Prim &prim(int at) const { return m_prims[size_t(at)]; }
    // The one at the top, over the first prims.
    static constexpr int top = 0;
    // Null with error said when a limit is passed.
    const QVector<int> *childrenOf(int prim);
    // The prim at a path, -1 for none or, with error said, past a limit.
    int find(const QByteArray &path);
    QByteArray pathOf(int prim) const;

    bool has(int prim, const QByteArray &name) const { return property(prim, name, Any); }
    QByteArray typeOf(int prim, const QByteArray &name) const;
    QByteArray interpolationOf(int prim, const QByteArray &name) const;
    int elementSizeOf(int prim, const QByteArray &name) const;
    bool isSpline(int prim, const QByteArray &name) const;
    // Empty past a limit, with error said, and so is targets().
    QVector<QByteArray> propertiesOf(int prim);
    // The value when nothing moves: the one said without a time, or the first
    // of those with one. Empty when there is none, false when it is broken.
    bool value(int prim, const QByteArray &name, UsdValue *out);
    // Something that is the same whenever that would be the same.
    QByteArray identityOf(int prim, const QByteArray &name) const;
    // The times, as the scene counts them, and values of one that changes.
    struct Samples {
        QVector<double> times;
        QVector<UsdRaw> raws;
        int layer = -1;
        QByteArray type;
    };
    bool samples(int prim, const QByteArray &name, Samples *out);
    bool sampleAt(const Samples &samples, qsizetype at, UsdValue *out);
    // What a relationship or a connection names, each a prim and, after a dot,
    // a property.
    QVector<QByteArray> targets(int prim, const QByteArray &name);

    // The bytes of the file an asset names, seen from the layer that says so.
    // False with why, a clause.
    bool file(int prim, const QByteArray &name, const QByteArray &asset, QByteArray *out, QString *why);

    const UsdLayer &root() const { return *m_layers.front().layer; }
    QStringList missing; // "chair.usda (it is missing)"
    bool hasClips = false;

private:
    enum What { Any, Value, Targets, Samples_ };
    struct Place {
        int package = -1; // Of m_packages, or a file by itself.
        QString path;     // In the package, or on disk.
    };
    struct Layer {
        std::unique_ptr<UsdLayer> layer;
        Place place;
        int stack = -1; // The one it is the root of, once that is made.
    };
    struct Use {
        int layer;
        double offset, scale;
    };
    struct Package {
        QByteArray bytes;
        QHash<QString, QPair<qint64, qint64>> files; // Where each begins, and its size.
        QString first;
    };
    // What a path or a time is in what refers to it.
    struct Map {
        QByteArray from, to;
        bool wholeToo; // Whether other paths are the same in both.
        double offset, scale;
        int outer;
    };
    struct Group {
        enum Kind { Own, Inherited, Variant, Referred, Paid, Specialized };
        Kind kind = Own;
        std::vector<Source> sources;
        std::vector<int> under;
        int owner = -1, depth = 0;
        int stack = 0;
        QByteArray path; // In that stack.
        QSet<QByteArray> chosen;
    };

    bool refuse(const QString &why) {
        if (error.isEmpty())
            error = why;
        return false;
    }
    bool spend(qint64 count) { return m_meter.takeWork(count) || refuse(m_meter.exceeded); }
    void miss(const QByteArray &what, const QString &why);
    // The path a layer has a prim at, which is put together each time.
    QByteArray layerPath(const Source &source) {
        const QByteArray path = m_layers[size_t(source.layer)].layer->pathOf(source.spec);
        return spend(path.size() / 64) ? path : QByteArray("/");
    }

    bool resolve(const Place &from, const QByteArray &asset, Place *out, QString *why);
    bool bytesOf(const Place &place, QByteArray *out, QString *why);
    int package(const QString &disk, QString *why);
    bool unpack(const QByteArray &bytes, Package *out, QString *why);
    int layerAt(const Place &place, QString *why);
    int stackOf(int layer);

    const UsdProperty *property(int prim, const QByteArray &name, What what, const Source **from = nullptr) const;
    QByteArray mapped(const Source &source, const QByteArray &from, QByteArray path) const;
    // readSamples() of the property's layer, kept for when it is asked for
    // again, as it is for its value at rest and then for how it moves.
    bool samplesOf(UsdLayer &layer, const UsdProperty &property);
    double timeOf(const Source &source, double time) const;
    double speedOf(int layer) const;

    std::vector<Source> below(const std::vector<Source> &sources, const QByteArray &name);
    bool expand(std::vector<Source> *sources);
    void addArc(std::vector<Group> *groups, int owner, const Source &by, Group::Kind kind, const UsdArc &arc);
    const std::vector<Source> *composed(int stack, const QByteArray &path);
    static void flatten(const std::vector<Group> &groups, const std::vector<int> &from, std::vector<Source> *out);
    int make(int parent, const QByteArray &name);

    QFileInfo m_info;
    qint64 m_limit;
    qint64 m_bytes = 0; // Read from disk, in all.
    UsdMeter m_meter;
    std::vector<Layer> m_layers;
    std::vector<Package> m_packages;
    QHash<QString, int> m_packageAt, m_layerAt;
    QHash<QString, QByteArray> m_files;
    std::vector<std::vector<Use>> m_stacks;
    std::vector<Map> m_maps;
    std::vector<Prim> m_prims;
    // Prims as one file's own layers have them, by the stack and the path.
    QHash<QPair<int, QByteArray>, std::shared_ptr<std::vector<Source>>> m_composed;
    QSet<QPair<int, QByteArray>> m_composing;
    int m_groups = 0;
    const UsdProperty *m_sampled = nullptr; // Layers don't change once read.
    QVector<double> m_times;
    QVector<UsdRaw> m_raws;
    int m_listed = -1; // The prim whose properties were listed last.
    QVector<QByteArray> m_list;
};
