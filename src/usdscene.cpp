#include "usdscene.h"

#include <QDir>
#include <QFile>
#include <QtEndian>
#include <algorithm>
#include <cmath>

namespace {
constexpr int maxLayers = 5000;
// References in references in one prim, and how many it may come to.
constexpr int maxArcDepth = 64;
constexpr int maxGroups = 5000;
constexpr int mostMissing = 200;
// As much of a name as is kept, in bytes.
constexpr int longestName = 1000;

bool isUnder(const QByteArray &path, const QByteArray &above) {
    return above == "/" || path == above || (path.startsWith(above) && path.size() > above.size() && path[above.size()] == '/');
}

QByteArray parentPath(const QByteArray &path) {
    const qsizetype slash = path.lastIndexOf('/');
    return slash <= 0 ? QByteArray("/") : path.left(slash);
}

// A path without the choices of variants it may be said by, "/A{size=big}B".
QByteArray plainPath(const QByteArray &path) {
    if (!path.contains('{'))
        return path;
    QByteArray out;
    for (qsizetype at = 0; at < path.size(); ++at) {
        if (path[at] != '{') {
            out += path[at];
            continue;
        }
        const qsizetype end = path.indexOf('}', at);
        if (end < 0)
            break;
        at = end;
        if (at + 1 < path.size() && path[at + 1] != '/' && path[at + 1] != '.' && path[at + 1] != '{')
            out += '/';
    }
    return out;
}

// One said from the prim it is in, "../Paint", from the top.
QByteArray wholePath(const QByteArray &path, const QByteArray &from) {
    if (path.startsWith('/'))
        return path;
    QByteArray at = from;
    const char *text = path.constData(); // Which ends in a nought.
    qsizetype gone = 0;
    for (; text[gone] == '.' && text[gone + 1] == '.'; gone += text[gone + 2] == '/' ? 3 : 2)
        if (at != "/")
            at = parentPath(at);
    const QByteArray rest = path.mid(gone);
    if (rest.isEmpty())
        return at;
    return rest.startsWith('.') ? at + rest : (at == "/" ? QByteArray() : at) + '/' + rest;
}
} // namespace

void UsdScene::miss(const QByteArray &what, const QString &why) {
    const QString said = QString::fromUtf8(what).left(80) + " (" + why + ")";
    if (missing.size() < mostMissing && !missing.contains(said))
        missing << said;
}

// The list of files a zip archive ends with. Nothing in a .usdz is compressed,
// so each file is a piece of it.
bool UsdScene::unpack(const QByteArray &bytes, Package *out, QString *why) {
    const auto word = [&](qint64 at) { return qint64(qFromLittleEndian<quint32>(bytes.constData() + at)); };
    const auto half = [&](qint64 at) { return qint64(qFromLittleEndian<quint16>(bytes.constData() + at)); };
    const auto broken = [&] {
        *why = "its package is damaged.";
        return false;
    };
    // It is at the very end but for a remark of up to 64 KB.
    const qsizetype end = bytes.lastIndexOf("PK\5\6");
    if (end < 0 || end + 22 > bytes.size()) {
        *why = "its package is cut short.";
        return false;
    }
    const qint64 count = half(end + 10);
    qint64 at = word(end + 16), all = 0;
    for (qint64 i = 0; i < count; ++i) {
        if (at + 46 > bytes.size() || word(at) != 0x02014b50)
            return broken();
        const qint64 flags = half(at + 8), method = half(at + 10), small = word(at + 20), size = word(at + 24), header = word(at + 42);
        const qint64 name = half(at + 28), extra = half(at + 30), remark = half(at + 32);
        if (at + 46 + name + extra + remark > bytes.size() || header + 30 > bytes.size() || word(header) != 0x04034b50)
            return broken();
        if (method != 0 || small != size || flags & 1) {
            *why = "its package is compressed, which a .usdz never is.";
            return false;
        }
        const qint64 data = header + 30 + half(header + 26) + half(header + 28);
        if (data > bytes.size() || size > bytes.size() - data)
            return broken();
        // Files that are all the same piece of it would be read one by one.
        if ((all += size) > bytes.size())
            return broken();
        const QString called = QDir::cleanPath(QString::fromUtf8(bytes.constData() + at + 46, name));
        if (!out->files.contains(called) && !bytes.mid(at + 46, name).endsWith('/')) {
            if (out->files.isEmpty())
                out->first = called;
            out->files.insert(called, {data, size});
        }
        at += 46 + name + extra + remark;
    }
    if (out->files.isEmpty()) {
        *why = "its package is empty.";
        return false;
    }
    out->bytes = bytes;
    return true;
}

int UsdScene::package(const QString &disk, QString *why) {
    if (const auto found = m_packageAt.constFind(disk); found != m_packageAt.constEnd()) {
        if (*found < 0)
            *why = "its package is damaged";
        return *found;
    }
    m_packageAt.insert(disk, -1);
    QByteArray bytes;
    if (!bytesOf({-1, disk}, &bytes, why))
        return -1;
    Package made;
    if (!unpack(bytes, &made, why)) {
        if (why->endsWith('.'))
            why->chop(1);
        return -1;
    }
    m_packages.push_back(made);
    m_packageAt.insert(disk, int(m_packages.size()) - 1);
    return int(m_packages.size()) - 1;
}

// Where the file an asset names is, seen from another, or why it may not be had.
bool UsdScene::resolve(const Place &from, const QByteArray &asset, Place *out, QString *why) {
    QString name = QString::fromUtf8(asset).replace('\\', '/');
    if (name.isEmpty() || name.contains(QChar(0))) {
        *why = "it names no file";
        return false;
    }
    // "box.usdz[part.usda]" is a file in a package.
    QString inside;
    if (name.endsWith(']') && name.contains('[')) {
        inside = name.section('[', 1).chopped(1);
        name = name.section('[', 0, 0);
    }
    if (name.section('/', 0, 0).contains(':') || name.startsWith("//")) {
        *why = "it is a URL; Omablend reads only files beside this one";
        return false;
    }
    if (name.contains("<UDIM>")) {
        *why = "it is one image for each tile";
        return false;
    }
    if (from.package >= 0) {
        const Package &package = m_packages[size_t(from.package)];
        const QString folder = from.path.contains('/') ? from.path.section('/', 0, -2) + '/' : QString();
        for (const QString &one : {QDir::cleanPath(folder + name), QDir::cleanPath(name)})
            if (package.files.contains(one)) {
                *out = {from.package, one};
                if (inside.isEmpty())
                    return true;
                *why = "it is in a package in a package";
                return false;
            }
        *why = "it isn't in the package";
        return false;
    }
    const QDir folder = m_info.absoluteDir();
    if (QDir::isAbsolutePath(name)) {
        *why = "it isn't in this file's folder";
        return false;
    }
    QString path = QDir::cleanPath(QFileInfo(from.path).absoluteDir().filePath(name));
    const auto isInside = [&](const QString &path) {
        const QString relative = folder.relativeFilePath(path);
        return relative != ".." && !relative.startsWith("../") && !QDir::isAbsolutePath(relative);
    };
    if (!isInside(path)) {
        *why = "it isn't in this file's folder";
        return false;
    }
    // One named without a dot before it may be looked for from the top.
    if (!QFileInfo::exists(path) && !name.startsWith('.'))
        if (const QString other = QDir::cleanPath(folder.filePath(name)); isInside(other) && QFileInfo::exists(other))
            path = other;
    if (!inside.isEmpty()) {
        const int in = package(path, why);
        if (in < 0)
            return false;
        *out = {in, QDir::cleanPath(inside)};
        if (m_packages[size_t(in)].files.contains(out->path))
            return true;
        *why = "it isn't in the package";
        return false;
    }
    *out = {-1, path};
    return true;
}

bool UsdScene::bytesOf(const Place &place, QByteArray *out, QString *why) {
    if (place.package >= 0) {
        const Package &package = m_packages[size_t(place.package)];
        const auto [at, size] = package.files.value(place.path);
        // Not copied: the package outlives every use of it.
        *out = QByteArray::fromRawData(package.bytes.constData() + at, size);
        return true;
    }
    if (const auto found = m_files.constFind(place.path); found != m_files.constEnd()) {
        *out = *found;
        return true;
    }
    const QFileInfo info(place.path);
    // Something that isn't a plain file might never end.
    if (!info.exists() || !info.isFile()) {
        *why = "it is missing";
        return false;
    }
    if (info.size() > m_limit - m_bytes) {
        *why = "it is too large";
        return false;
    }
    QFile file(place.path);
    if (!file.open(QIODevice::ReadOnly)) {
        *why = "it can't be read";
        return false;
    }
    *out = file.read(m_limit - m_bytes);
    m_bytes += out->size();
    m_files.insert(place.path, *out);
    return true;
}

int UsdScene::layerAt(const Place &place, QString *why) {
    const QString key = QString::number(place.package) + ':' + place.path;
    if (const auto found = m_layerAt.constFind(key); found != m_layerAt.constEnd()) {
        if (*found < 0)
            *why = "it can't be read";
        return *found;
    }
    m_layerAt.insert(key, -1);
    if (m_layers.size() >= size_t(maxLayers)) {
        *why = "there are too many files";
        return -1;
    }
    QByteArray bytes;
    if (!bytesOf(place, &bytes, why))
        return -1;
    Place at = place;
    if (bytes.startsWith("PK\3\4") && place.package < 0) {
        at.package = package(place.path, why);
        if (at.package < 0)
            return -1;
        at.path = m_packages[size_t(at.package)].first;
        if (!bytesOf(at, &bytes, why))
            return -1;
    }
    auto layer = readUsdLayer(bytes, &m_meter, why);
    if (!layer) {
        if (!m_meter.exceeded.isEmpty())
            refuse(m_meter.exceeded);
        if (why->endsWith('.'))
            why->chop(1);
        return -1;
    }
    m_layers.push_back({std::move(layer), at, -1});
    m_layerAt.insert(key, int(m_layers.size()) - 1);
    return int(m_layers.size()) - 1;
}

double UsdScene::speedOf(int layer) const {
    const UsdLayer &one = *m_layers[size_t(layer)].layer;
    const double speed = one.timeCodesPerSecond > 0 ? one.timeCodesPerSecond : one.framesPerSecond;
    return speed > 0 && std::isfinite(speed) ? speed : 24;
}

// A layer with those under it, the strongest first.
int UsdScene::stackOf(int layer) {
    if (m_layers[size_t(layer)].stack >= 0)
        return m_layers[size_t(layer)].stack;
    std::vector<Use> uses, waiting{{layer, 0, 1}};
    QSet<int> met;
    while (!waiting.empty()) {
        const Use use = waiting.back();
        waiting.pop_back();
        if (met.contains(use.layer))
            continue;
        met.insert(use.layer);
        uses.push_back(use);
        std::vector<Use> next;
        const QVector<UsdSubLayer> under = m_layers[size_t(use.layer)].layer->subLayers;
        for (const UsdSubLayer &one : under) {
            if (!spend(4 + one.file.size() / 64))
                break;
            Place place;
            QString why;
            int at = -1;
            if (resolve(m_layers[size_t(use.layer)].place, one.file, &place, &why))
                at = layerAt(place, &why);
            if (at < 0) {
                miss(one.file, why);
                continue;
            }
            const double speed = one.scale * speedOf(use.layer) / speedOf(at);
            next.push_back({at, use.offset + use.scale * one.offset, use.scale * speed});
        }
        waiting.insert(waiting.end(), next.rbegin(), next.rend());
    }
    m_stacks.push_back(uses);
    m_layers[size_t(layer)].stack = int(m_stacks.size()) - 1;
    return int(m_stacks.size()) - 1;
}

bool UsdScene::open(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return refuse(file.errorString());
    const QString disk = QDir::cleanPath(m_info.absoluteFilePath());
    // One byte past the limit, for a file still growing.
    const QByteArray bytes = file.size() > m_limit ? QByteArray() : file.read(m_limit + 1);
    if (file.size() > m_limit || bytes.size() > m_limit) {
        tooLarge = true;
        return refuse("it is too large.");
    }
    if (file.error() != QFileDevice::NoError)
        return refuse(file.errorString());
    m_bytes = bytes.size();
    m_files.insert(disk, bytes);
    QString why;
    const int layer = layerAt({-1, disk}, &why);
    if (layer < 0)
        return refuse(why + '.');
    const int stack = stackOf(layer);
    const std::vector<Source> *first = composed(stack, "/");
    if (!first)
        return false;
    Prim top;
    top.sources = *first;
    m_prims.push_back(top);
    return error.isEmpty();
}

// What the same layers say of the prim of this name in theirs.
std::vector<UsdScene::Source> UsdScene::below(const std::vector<Source> &sources, const QByteArray &name) {
    std::vector<Source> out;
    if (!spend((1 + qint64(sources.size()) / 8) * (1 + name.size() / 128)))
        return out;
    for (const Source &source : sources) {
        const int at = m_layers[size_t(source.layer)].layer->specs[size_t(source.spec)].childNamed.value(name, -1);
        if (at < 0)
            continue;
        out.push_back(source);
        out.back().spec = at;
    }
    return out;
}

void UsdScene::flatten(const std::vector<Group> &groups, const std::vector<int> &from, std::vector<Source> *out) {
    std::vector<int> waiting(from.rbegin(), from.rend());
    while (!waiting.empty()) {
        const Group &group = groups[size_t(waiting.back())];
        waiting.pop_back();
        out->insert(out->end(), group.sources.cbegin(), group.sources.cend());
        waiting.insert(waiting.end(), group.under.rbegin(), group.under.rend());
    }
}

void UsdScene::addArc(std::vector<Group> *groups, int owner, const Source &by, Group::Kind kind, const UsdArc &arc) {
    // Kept, as more groups move those there are.
    const QByteArray within = (*groups)[size_t(owner)].path;
    const int depth = (*groups)[size_t(owner)].depth;
    // Finding a file asks the disk for it.
    if (!spend((arc.file.isEmpty() ? 0 : 16) + (arc.file.size() + arc.prim.size()) / 64))
        return;
    const QByteArray called = arc.file.isEmpty() ? '<' + arc.prim + '>' : arc.file;
    int stack = by.stack;
    QByteArray target = plainPath(arc.prim);
    int root = -1;
    if (!arc.file.isEmpty()) {
        Place place;
        QString why;
        if (resolve(m_layers[size_t(by.layer)].place, arc.file, &place, &why))
            root = layerAt(place, &why);
        if (root < 0) {
            miss(arc.file, why);
            return;
        }
        stack = stackOf(root);
    } else {
        root = m_stacks[size_t(stack)].front().layer;
    }
    if (target.isEmpty()) {
        target = m_layers[size_t(root)].layer->defaultPrim;
        if (target.isEmpty()) {
            miss(called, "it has no default prim, and none is named");
            return;
        }
        if (!target.startsWith('/'))
            target.prepend('/');
    }
    target = wholePath(target, within);
    bool loops = depth >= maxArcDepth || groups->size() >= size_t(maxGroups);
    for (int at = owner; at >= 0 && !loops; at = (*groups)[size_t(at)].owner) {
        const Group &above = (*groups)[size_t(at)];
        loops = above.stack == stack && isUnder(above.path, target);
    }
    if (loops) {
        miss(called, "it refers to itself");
        return;
    }
    const std::vector<Source> *whole = composed(stack, parentPath(target));
    if (!whole)
        return;
    std::vector<Source> found = below(*whole, target.mid(target.lastIndexOf('/') + 1));
    if (found.empty()) {
        if (error.isEmpty())
            miss(arc.file.isEmpty() ? called : arc.file + '<' + target + '>', "it isn't there");
        return;
    }
    if (!spend(qint64(found.size())))
        return;
    const double speed = arc.file.isEmpty() ? 1 : speedOf(by.layer) / speedOf(root);
    m_maps.push_back({target, within, arc.file.isEmpty(), by.offset + by.scale * arc.offset, by.scale * arc.scale * speed, by.map});
    const int outer = int(m_maps.size()) - 1;
    // What they are said by goes on through this one. They are few.
    QHash<int, int> remade{{-1, outer}};
    const auto remake = [&](int map) {
        QVector<int> chain;
        while (!remade.contains(map)) {
            chain << map;
            map = m_maps[size_t(map)].outer;
        }
        int on = remade.value(map);
        for (auto one = chain.crbegin(); one != chain.crend(); ++one) {
            Map copy = m_maps[size_t(*one)];
            copy.outer = on;
            m_maps.push_back(copy);
            on = int(m_maps.size()) - 1;
            remade.insert(*one, on);
        }
        return on;
    };
    Group made;
    int last = -1;
    const auto put = [&] {
        if (made.sources.empty())
            return;
        made.kind = kind;
        made.owner = owner;
        made.depth = depth + 1;
        made.stack = made.sources.front().stack;
        made.path = layerPath(made.sources.front());
        // After those of its own strength, before weaker ones.
        std::vector<int> &under = (*groups)[size_t(owner)].under;
        auto at = under.begin();
        while (at != under.end() && (*groups)[size_t(*at)].kind <= kind)
            ++at;
        const int number = int(groups->size());
        under.insert(at, number);
        groups->push_back(made);
        made = Group();
        ++m_groups;
    };
    for (Source source : found) {
        if (source.group != last) {
            put();
            last = source.group;
        }
        source.map = remake(source.map);
        source.group = m_groups;
        made.sources.push_back(source);
    }
    put();
}

// Works in what those layers say the prim is made of besides.
bool UsdScene::expand(std::vector<Source> *sources) {
    if (!error.isEmpty())
        return false;
    const auto specOf = [&](const Source &source) -> const UsdSpec & {
        return m_layers[size_t(source.layer)].layer->specs[size_t(source.spec)];
    };
    const auto isPlain = [&](const Source &source) {
        const UsdSpec &spec = specOf(source);
        return spec.references.items.isEmpty() && spec.payloads.items.isEmpty() && spec.inherits.items.isEmpty() && spec.specializes.items.isEmpty()
            && spec.variants.isEmpty();
    };
    if (std::all_of(sources->cbegin(), sources->cend(), isPlain))
        return true;
    std::vector<Group> groups;
    std::vector<int> roots;
    for (const Source &source : *sources) {
        if (groups.empty() || groups.back().sources.back().group != source.group) {
            Group own;
            own.stack = source.stack;
            own.path = layerPath(source);
            roots.push_back(int(groups.size()));
            groups.push_back(own);
        }
        groups.back().sources.push_back(source);
    }
    size_t done = 0;
    for (;;) {
        for (; done < groups.size(); ++done) {
            const std::vector<Source> own = groups[done].sources;
            // Each kind's list as these layers leave it, the strongest first.
            const auto arcs = [&](auto UsdSpec::*edit, Group::Kind kind, const auto &arcOf) {
                auto removed = (specOf(own.front()).*edit).removed;
                auto met = removed;
                for (const Source &source : own) {
                    const auto &here = specOf(source).*edit;
                    for (const auto &item : here.items) {
                        // Each is held against all those before it, letter by
                        // letter where they are of one length.
                        const UsdArc arc = arcOf(item);
                        if (!spend(1 + (met.size() + removed.size()) / 8 + (arc.file.size() + arc.prim.size()) / 64))
                            return;
                        if (!removed.contains(item) && !met.contains(item)) {
                            met << item;
                            addArc(&groups, int(done), source, kind, arc);
                        }
                        if (!error.isEmpty())
                            return;
                    }
                    if (here.explicitly)
                        break;
                    removed += here.removed;
                }
            };
            const auto whole = [](const UsdArc &arc) { return arc; };
            const auto within = [](const QByteArray &path) { return UsdArc{{}, path, 0, 1}; };
            arcs(&UsdSpec::inherits, Group::Inherited, within);
            arcs(&UsdSpec::references, Group::Referred, whole);
            arcs(&UsdSpec::payloads, Group::Paid, whole);
            arcs(&UsdSpec::specializes, Group::Specialized, within);
            if (!error.isEmpty())
                return false;
        }
        // The strongest word on which variant is chosen, wherever it is.
        std::vector<Source> flat;
        flatten(groups, roots, &flat);
        const size_t before = groups.size();
        for (size_t g = 0; g < before; ++g) {
            QVector<QByteArray> sets;
            for (const Source &source : groups[g].sources)
                for (const auto &[set, variants] : specOf(source).variants)
                    if (!sets.contains(set) && !groups[g].chosen.contains(set))
                        sets << set;
            for (const QByteArray &set : std::as_const(sets)) {
                if (!spend(1 + qint64(flat.size() + size_t(sets.size())) / 8))
                    return false;
                QByteArray choice;
                for (const Source &source : flat)
                    if (choice.isEmpty())
                        choice = specOf(source).selections.value(set);
                if (choice.isEmpty())
                    continue;
                groups[g].chosen.insert(set);
                Group made;
                for (Source source : groups[g].sources)
                    for (const auto &[name, variants] : specOf(source).variants)
                        if (const int at = name == set ? variants.value(choice, -1) : -1; at >= 0) {
                            source.spec = at;
                            source.group = m_groups;
                            made.sources.push_back(source);
                            break;
                        }
                if (made.sources.empty() || groups.size() >= size_t(maxGroups))
                    continue;
                ++m_groups;
                made.kind = Group::Variant;
                made.owner = int(g);
                made.depth = groups[g].depth;
                made.stack = groups[g].stack;
                made.path = groups[g].path;
                std::vector<int> &under = groups[g].under;
                auto at = under.begin();
                while (at != under.end() && groups[size_t(*at)].kind <= Group::Variant)
                    ++at;
                under.insert(at, int(groups.size()));
                groups.push_back(made);
            }
        }
        if (groups.size() == before)
            break;
    }
    sources->clear();
    flatten(groups, roots, sources);
    return spend(qint64(sources->size()));
}

// A prim of a file's own, everything it is made of worked in; what refers to
// what is in it starts from that. Null when a limit is passed.
const std::vector<UsdScene::Source> *UsdScene::composed(int stack, const QByteArray &path) {
    static const std::vector<Source> none;
    // From the top down, so that only a reference calls this from within it.
    QVector<QByteArray> steps;
    for (QByteArray at = path; !m_composed.contains({stack, at}); at = parentPath(at)) {
        steps << at;
        if (!spend(1 + at.size() / 64))
            return nullptr;
        if (at == "/")
            break;
        if (steps.size() > maxUsdDepth)
            return &none;
    }
    for (auto step = steps.crbegin(); step != steps.crend(); ++step) {
        const QPair<int, QByteArray> key(stack, *step);
        auto made = std::make_shared<std::vector<Source>>();
        if (*step == "/") {
            for (const Use &use : m_stacks[size_t(stack)]) {
                Source source;
                source.layer = use.layer;
                source.stack = stack;
                source.group = m_groups;
                source.offset = use.offset, source.scale = use.scale;
                made->push_back(source);
            }
            ++m_groups;
        } else {
            // Asked for again by what it is itself made of.
            if (m_composing.contains(key) || m_composing.size() >= maxArcDepth)
                return &none;
            *made = below(*m_composed.value({stack, parentPath(*step)}), step->mid(step->lastIndexOf('/') + 1));
            m_composing.insert(key);
            const bool fine = expand(made.get());
            m_composing.remove(key);
            if (!fine)
                return nullptr;
        }
        m_composed.insert(key, made);
        // What isn't there has nothing in it, however far down is asked for.
        if (made->empty())
            return &none;
    }
    return m_composed.value({stack, path}).get();
}

int UsdScene::make(int parent, const QByteArray &name) {
    if (const auto found = m_prims[size_t(parent)].known.constFind(name); found != m_prims[size_t(parent)].known.constEnd())
        return *found;
    Prim made;
    made.name = name;
    made.parent = parent;
    made.depth = m_prims[size_t(parent)].depth + 1;
    if (made.depth > maxUsdDepth) {
        refuse(QString("its prims are more than %1 deep, more than Omablend imports.").arg(maxUsdDepth));
        return -1;
    }
    made.sources = below(m_prims[size_t(parent)].sources, name);
    if (made.sources.empty() || !expand(&made.sources)) {
        if (error.isEmpty())
            m_prims[size_t(parent)].known.insert(name, -1);
        return -1;
    }
    signed char active = -1;
    QByteArray shown;
    bool isSaid = false;
    // One word as long as the file may be the type or the name of every prim.
    for (const Source &source : made.sources) {
        const UsdSpec &spec = m_layers[size_t(source.layer)].layer->specs[size_t(source.spec)];
        if (made.type.isEmpty())
            made.type = spec.type.left(longestName);
        if (active < 0)
            active = spec.active;
        if (shown.isEmpty())
            shown = spec.displayName;
        if (spec.specifier != UsdSpecifier::Over && !isSaid && !spec.isVariant) {
            isSaid = true;
            made.isDefined = spec.specifier == UsdSpecifier::Def;
            made.isClass = spec.specifier == UsdSpecifier::Class;
        }
        hasClips = hasClips || spec.clips;
    }
    made.isActive = active != 0;
    made.displayName = QString::fromUtf8(shown.left(longestName));
    if (m_prims.size() > 400 * 1000) {
        refuse("its references bring more prims than Omablend imports.");
        return -1;
    }
    m_prims.push_back(made);
    m_prims[size_t(parent)].known.insert(name, int(m_prims.size()) - 1);
    return int(m_prims.size()) - 1;
}

const QVector<int> *UsdScene::childrenOf(int at) {
    if (!m_prims[size_t(at)].hasChildren) {
        // The weakest layer's come first, and what the others add after it.
        QVector<QByteArray> names;
        QSet<QByteArray> met;
        const std::vector<Source> sources = m_prims[size_t(at)].sources;
        for (auto source = sources.crbegin(); source != sources.crend(); ++source) {
            const UsdLayer &layer = *m_layers[size_t(source->layer)].layer;
            for (const int child : layer.specs[size_t(source->spec)].children)
                if (const QByteArray &name = layer.specs[size_t(child)].name; !met.contains(name)) {
                    met.insert(name);
                    names << name;
                }
        }
        QVector<int> children;
        for (const QByteArray &name : std::as_const(names)) {
            const int child = make(at, name);
            if (!error.isEmpty())
                return nullptr;
            if (child >= 0)
                children << child;
        }
        m_prims[size_t(at)].children = children;
        m_prims[size_t(at)].hasChildren = true;
    }
    return &m_prims[size_t(at)].children;
}

int UsdScene::find(const QByteArray &path) {
    if (!spend(path.size() / 64))
        return -1;
    int at = top;
    for (const QByteArray &name : path.mid(1).split('/')) {
        if (name.isEmpty())
            continue;
        at = make(at, name);
        if (at < 0)
            return -1;
    }
    return at;
}

QByteArray UsdScene::pathOf(int at) const {
    QVector<QByteArray> names;
    for (; at > 0; at = m_prims[size_t(at)].parent)
        names << m_prims[size_t(at)].name;
    QByteArray out;
    for (auto name = names.crbegin(); name != names.crend(); ++name)
        out += '/' + *name;
    return out.isEmpty() ? QByteArray("/") : out;
}

const UsdProperty *UsdScene::property(int at, const QByteArray &name, What what, const Source **from) const {
    for (const Source &source : m_prims[size_t(at)].sources) {
        const auto &properties = m_layers[size_t(source.layer)].layer->specs[size_t(source.spec)].properties;
        const auto found = properties.constFind(name);
        if (found == properties.constEnd())
            continue;
        const bool fits = what == Any ? true
            : what == Value           ? found->value.given || found->samples.given
            : what == Targets         ? found->hasTargets
                                      : found->samples.given || found->value.given;
        if (!fits)
            continue;
        if (from)
            *from = &source;
        return &*found;
    }
    return nullptr;
}

QByteArray UsdScene::typeOf(int at, const QByteArray &name) const {
    const UsdProperty *found = property(at, name, Any);
    return found ? found->type : QByteArray();
}

QByteArray UsdScene::interpolationOf(int at, const QByteArray &name) const {
    for (const Source &source : m_prims[size_t(at)].sources) {
        const auto &properties = m_layers[size_t(source.layer)].layer->specs[size_t(source.spec)].properties;
        if (const auto found = properties.constFind(name); found != properties.constEnd() && !found->interpolation.isEmpty())
            return found->interpolation;
    }
    return {};
}

int UsdScene::elementSizeOf(int at, const QByteArray &name) const {
    const UsdProperty *found = property(at, name, Any);
    return found ? found->elementSize : 1;
}

bool UsdScene::isSpline(int at, const QByteArray &name) const {
    for (const Source &source : m_prims[size_t(at)].sources) {
        const auto &properties = m_layers[size_t(source.layer)].layer->specs[size_t(source.spec)].properties;
        if (const auto found = properties.constFind(name); found != properties.constEnd() && found->spline)
            return true;
    }
    return false;
}

QVector<QByteArray> UsdScene::propertiesOf(int at) {
    // Asked for several times in a row for one prim.
    if (at == m_listed)
        return m_list;
    QVector<QByteArray> out;
    qint64 letters = 0;
    for (const Source &source : m_prims[size_t(at)].sources) {
        const auto &properties = m_layers[size_t(source.layer)].layer->specs[size_t(source.spec)].properties;
        // Each is sorted here, and then looked up a few times by who asks.
        if (!spend(3 * properties.size()))
            return {};
        for (auto one = properties.constBegin(); one != properties.constEnd(); ++one) {
            letters += one.key().size();
            out << one.key();
        }
    }
    if (!spend(letters / 256))
        return {};
    // As a hash has them in another order each time.
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    m_listed = at;
    m_list = out;
    return out;
}

bool UsdScene::samplesOf(UsdLayer &layer, const UsdProperty &property) {
    if (m_sampled == &property)
        return m_meter.takeValues(4 * m_times.size()) || refuse(m_meter.exceeded);
    m_sampled = nullptr;
    if (!layer.readSamples(property.samples, &m_times, &m_raws))
        return refuse(layer.error);
    m_sampled = &property;
    return true;
}

bool UsdScene::value(int at, const QByteArray &name, UsdValue *out) {
    *out = UsdValue();
    const Source *from = nullptr;
    const UsdProperty *found = property(at, name, Value, &from);
    if (!found)
        return true;
    UsdLayer &layer = *m_layers[size_t(from->layer)].layer;
    UsdRaw raw = found->value;
    if (!raw.given) {
        if (!samplesOf(layer, *found))
            return false;
        if (m_raws.isEmpty())
            return true;
        raw = m_raws.constFirst();
    }
    return layer.read(raw, found->type, out) || refuse(layer.error);
}

QByteArray UsdScene::identityOf(int at, const QByteArray &name) const {
    const Source *from = nullptr;
    const UsdProperty *found = property(at, name, Value, &from);
    if (!found)
        return "-;";
    const UsdRaw &raw = found->value.given ? found->value : found->samples;
    return QByteArray::number(from->layer) + ':' + QByteArray::number(raw.at) + ':' + QByteArray::number(raw.end) + ';';
}

double UsdScene::timeOf(const Source &source, double time) const {
    time = source.offset + source.scale * time;
    for (int map = source.map; map >= 0; map = m_maps[size_t(map)].outer)
        time = m_maps[size_t(map)].offset + m_maps[size_t(map)].scale * time;
    return time;
}

bool UsdScene::samples(int at, const QByteArray &name, Samples *out) {
    *out = Samples();
    const Source *from = nullptr;
    const UsdProperty *found = property(at, name, Samples_, &from);
    if (!found || !found->samples.given)
        return true;
    UsdLayer &layer = *m_layers[size_t(from->layer)].layer;
    if (!samplesOf(layer, *found))
        return false;
    out->times = m_times, out->raws = m_raws;
    out->layer = from->layer;
    out->type = found->type;
    for (double &time : out->times) {
        time = timeOf(*from, time);
        if (!std::isfinite(time))
            return refuse("it has a time that isn't a number.");
    }
    if (out->times.size() > 1 && out->times.first() > out->times.last()) {
        std::reverse(out->times.begin(), out->times.end());
        std::reverse(out->raws.begin(), out->raws.end());
    }
    return true;
}

bool UsdScene::sampleAt(const Samples &samples, qsizetype at, UsdValue *out) {
    UsdLayer &layer = *m_layers[size_t(samples.layer)].layer;
    return layer.read(samples.raws[at], samples.type, out) || refuse(layer.error);
}

QByteArray UsdScene::mapped(const Source &source, const QByteArray &from, QByteArray path) const {
    path = wholePath(plainPath(path), from);
    qsizetype dot = path.indexOf('.', path.lastIndexOf('/') + 1);
    const QByteArray property = dot < 0 ? QByteArray() : path.mid(dot);
    if (dot >= 0)
        path.truncate(dot);
    for (int at = source.map; at >= 0; at = m_maps[size_t(at)].outer) {
        const Map &map = m_maps[size_t(at)];
        if (isUnder(path, map.from))
            path = (map.to == "/" ? QByteArray() : map.to) + (map.from == "/" ? path : path.mid(map.from.size()));
        else if (!map.wholeToo)
            return {};
    }
    return path + property;
}

QVector<QByteArray> UsdScene::targets(int at, const QByteArray &name) {
    QVector<QByteArray> out;
    const Source *from = nullptr;
    const UsdProperty *found = property(at, name, Targets, &from);
    if (!found)
        return out;
    const QByteArray within = layerPath(*from);
    for (const QByteArray &target : found->targets) {
        if (!spend(1 + (target.size() + within.size()) / 64))
            return {};
        if (const QByteArray path = mapped(*from, within, target); !path.isEmpty())
            out << path;
    }
    return out;
}

bool UsdScene::file(int at, const QByteArray &name, const QByteArray &asset, QByteArray *out, QString *why) {
    const Source *from = nullptr;
    if (!property(at, name, Value, &from)) {
        *why = "it names no file";
        return false;
    }
    Place place;
    return resolve(m_layers[size_t(from->layer)].place, asset, &place, why) && bytesOf(place, out, why);
}
