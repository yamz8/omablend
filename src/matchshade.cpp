#include "matchshade.h"

#include <QMap>
#include <algorithm>
#include <cmath>

#include "matchfitter.h"
#include "parallel.h"

namespace Match {
namespace {
// How much light a pixel shows, of 1 for white.
double lightOf(QRgb rgb) {
    static const std::array<double, 256> of = [] {
        std::array<double, 256> made;
        for (int k = 0; k < 256; ++k)
            made[size_t(k)] = double(PathTrace::parts::toLinear(float(k) / 255));
        return made;
    }();
    return 0.2126 * of[size_t(qRed(rgb))] + 0.7152 * of[size_t(qGreen(rgb))] + 0.0722 * of[size_t(qBlue(rgb))];
}
double drawn(double light) { return light <= 0.0031308 ? 12.92 * light : 1.055 * std::pow(light, 1 / 2.4) - 0.055; }
constexpr double grazing = 0.25; // Where a surface is seen so much from the side, its outline says more.
} // namespace

Surfaces::Surfaces(std::shared_ptr<const Scene> scene, Laying laying) : m_scene(std::move(scene)), m_laying(std::move(laying)) {
    for (const std::shared_ptr<const Blend> &blend : m_laying.blends)
        m_fields.push_back(blend ? std::make_unique<const BlendField>(*blend) : nullptr);
}

Surfaces::Spot Surfaces::at(int number, double x, double y, int row) const {
    Spot spot;
    const View &view = m_laying.views[size_t(number)];
    const Hit hit = m_scene->hit(view, x, y);
    if (hit.nothing() || hit.row != row)
        return spot;
    V3 start, along;
    view.ray(x, y, &start, &along);
    along = PathTrace::parts::unit(along);
    spot.body = m_scene->numberOf(hit.body);
    V3 way = hit.smooth;
    if (const BlendField *field = m_fields[size_t(spot.body)].get()) {
        const PathTrace::SceneCopy::Body &body = m_laying.copy.bodies[spot.body];
        const QMatrix4x4 inward = body.place.inverted();
        const auto into = [&](V3 p, double w) {
            BlendVector own;
            for (int r = 0; r < 3; ++r)
                own[size_t(r)] = double(inward(r, 0)) * double(p.x) + double(inward(r, 1)) * double(p.y) + double(inward(r, 2)) * double(p.z) + double(inward(r, 3)) * w;
            return own;
        };
        spot.place = into(hit.point, 1), spot.ray = into(along, 0);
        spot.near = field->near(spot.place);
        const double little = m_laying.blends[size_t(spot.body)]->detail * 0.1 / std::max(std::hypot(spot.ray[0], spot.ray[1], spot.ray[2]), 1e-12);
        const auto distance = [&](double t, BlendVector *out) {
            return field->at({spot.place[0] + spot.ray[0] * t, spot.place[1] + spot.ray[1] * t, spot.place[2] + spot.ray[2] * t}, spot.near, out);
        };
        // From the flat face that was met onto the surface itself.
        for (int step = 0; step < 2; ++step) {
            spot.falls = (distance(little, nullptr) - distance(-little, nullptr)) / (2 * little);
            if (!(spot.falls < 0))
                return Spot();
            const double by = std::clamp(-distance(0, nullptr) / spot.falls, -20 * little, 20 * little);
            for (size_t k = 0; k < 3; ++k)
                spot.place[k] += spot.ray[k] * by;
        }
        BlendVector own;
        distance(0, &own);
        const QMatrix3x3 upright = body.place.normalMatrix();
        const auto turned = [&](int r) { return float(double(upright(r, 0)) * own[0] + double(upright(r, 1)) * own[1] + double(upright(r, 2)) * own[2]); };
        way = PathTrace::parts::unit({turned(0), turned(1), turned(2)});
    }
    if (-PathTrace::parts::dot(way, along) < float(grazing) * 0.5f)
        return Spot();
    spot.way[0] = double(way.x), spot.way[1] = double(way.y), spot.way[2] = double(way.z);
    return spot;
}

bool Surfaces::turned(const Spot &spot, const BlendField &other, const std::vector<char> &parts, double way[3]) const {
    if (std::none_of(spot.near.cbegin(), spot.near.cend(), [&](const auto &piece) { return parts[size_t(other.partOf(piece.first))]; }))
        return false;
    const double by = -other.at(spot.place, spot.near) / spot.falls;
    BlendVector there = spot.place, own;
    for (size_t k = 0; k < 3; ++k)
        there[k] += spot.ray[k] * by;
    other.at(there, spot.near, &own);
    const QMatrix3x3 upright = m_laying.copy.bodies[spot.body].place.normalMatrix();
    double size = 0;
    for (int r = 0; r < 3; ++r)
        way[r] = double(upright(r, 0)) * own[0] + double(upright(r, 1)) * own[1] + double(upright(r, 2)) * own[2], size += way[r] * way[r];
    for (int r = 0; r < 3; ++r)
        way[r] /= std::sqrt(size);
    return true;
}

Shade::Basis Shade::Group::basisOf(const double n[3]) const {
    const double x = n[0], y = n[1], z = n[2];
    Basis basis{1, x, y, z, x * y, y * z, z * x, x * x - y * y, 3 * z * z - 1, x * y * z, x * (5 * z * z - 1), y * (5 * z * z - 1), z * (5 * z * z - 3), z * (x * x - y * y), x * (x * x - 3 * y * y), y * (3 * x * x - y * y)};
    for (size_t k = 0; k < to.size(); ++k) {
        basis[size_t(smooth) + k] = std::max(0.0, x * to[k][0] + y * to[k][1] + z * to[k][2]);
        if (to[k] == std::array<double, 3>{})
            continue;
        const double half[3] = {to[k][0] + eye[0], to[k][1] + eye[1], to[k][2] + eye[2]};
        const double size = std::hypot(half[0], half[1], half[2]);
        basis[size_t(smooth + lamps) + k] = size > 0.1 ? std::pow(std::max(0.0, (x * half[0] + y * half[1] + z * half[2]) / size), 30) : 0;
    }
    return basis;
}

double Shade::Group::at(const Basis &basis) const {
    double sum = 0;
    for (size_t k = 0; k < basis.size(); ++k)
        sum += light[k] * basis[k];
    return sum;
}

void Shade::take(const Picture &picture, const View &view, int number, const Scene::Seen &seen, const QSet<int> *wanted, int most) {
    const int wide = seen.size.width(), high = seen.size.height();
    const double stepX = double(view.size.width()) / wide, stepY = double(view.size.height()) / high;
    const int around = std::max(1, int(std::ceil(2.5 / std::min(stepX, stepY))));
    QMap<int, std::vector<Point>> each;
    for (auto it = seen.counts.cbegin(); it != seen.counts.cend(); ++it)
        if ((!wanted || wanted->contains(it.key())) && it.value() >= 40)
            each.insert(it.key(), {});
    for (auto it = each.begin(); it != each.end(); ++it) {
        const int net = std::max(1, int(std::sqrt(double(seen.counts.value(it.key())) / most)));
        for (int y = net / 2; y < high; y += net)
            for (int x = net / 2; x < wide; x += net) {
                const Hit &hit = seen.hits[qsizetype(y) * wide + x];
                if (hit.row != it.key() || x < around || y < around || x + around >= wide || y + around >= high)
                    continue;
                const double atX = (x + 0.5) * stepX, atY = (y + 0.5) * stepY;
                V3 start, along;
                view.ray(atX, atY, &start, &along);
                if (-PathTrace::parts::dot(hit.smooth, PathTrace::parts::unit(along)) < float(grazing))
                    continue;
                // Beside an edge the picture is of both sides, and the least shift changes all.
                bool inside = true;
                for (int b = -around; inside && b <= around; ++b)
                    for (int a = -around; inside && a <= around; ++a) {
                        const Hit &there = seen.hits[qsizetype(y + b) * wide + x + a];
                        inside = there.row == hit.row && there.body == hit.body && PathTrace::parts::dot(there.smooth, hit.smooth) > 0.8f
                            && std::abs(there.depth - hit.depth) < 8 * around * std::max(stepX, stepY) * view.pixel(double(hit.depth));
                    }
                const int px = std::min(int(atX), view.size.width() - 1), py = std::min(int(atY), view.size.height() - 1);
                double sum = 0;
                int count = 0;
                for (int b = std::max(py - 2, 0); inside && b <= std::min(py + 2, view.size.height() - 1); ++b)
                    for (int a = std::max(px - 2, 0); inside && a <= std::min(px + 2, view.size.width() - 1); ++a) {
                        inside = picture.cover.empty() || picture.cover[size_t(b) * size_t(view.size.width()) + size_t(a)] > 0.99f;
                        sum += lightOf(picture.image.pixel(a, b)), ++count;
                    }
                // In the dark a little light is drawn as much, and grain as much again.
                if (const double light = sum / std::max(count, 1); inside)
                    it->push_back({number, 0, float(atX), float(atY), drawn(light), light, 1.055 / 2.4 * std::pow(std::max(light, 0.01), 1 / 2.4 - 1)});
            }
    }
    for (auto it = each.cbegin(); it != each.cend(); ++it) {
        Group group;
        V3 start, along;
        view.ray(view.size.width() / 2.0, view.size.height() / 2.0, &start, &along);
        along = PathTrace::parts::unit(along);
        group.eye = {-double(along.x), -double(along.y), -double(along.z)};
        group.view = number, group.row = it.key(), group.first = points.size(), group.count = it->size();
        for (Point point : *it)
            point.group = int(groups.size()), points.push_back(point);
        groups.push_back(group);
    }
}

namespace {
// The points of a group that have a surface, and the light that suits them.
struct Lit {
    Shade::Group *group;
    std::vector<const double *> ways;
    std::vector<double> light, steep, weight;
    std::vector<Shade::Basis> bases;

    double away(size_t i) const { return steep[i] * (light[i] - group->at(bases[i])); }

    void face() {
        for (size_t i = 0; i < ways.size(); ++i)
            bases[i] = group->basisOf(ways[i]);
    }

    // What doesn't go by the ways, as a shadow or an eye on a head, counts for little in the end.
    bool fit() {
        constexpr size_t n = size_t(Shade::terms);
        double wide = 0, mean = 0;
        for (const double one : light)
            mean += one / double(light.size());
        for (int round = 0; round < 6; ++round) {
            std::vector<double> m(n * n, 0), b(n, 0), found, far;
            double sum = 0;
            for (size_t i = 0; i < ways.size(); ++i) {
                const double share = wide > 0 ? 1 + away(i) * away(i) / (wide * wide) : 1;
                weight[i] = steep[i] * steep[i] / (share * share), sum += weight[i];
                for (size_t k = 0; k < n; ++k) {
                    b[k] += weight[i] * bases[i][k] * (light[i] - mean);
                    for (size_t j = 0; j <= k; ++j)
                        m[k * n + j] += weight[i] * bases[i][k] * bases[i][j];
                }
            }
            // The finer a light is, the less of it there is.
            for (size_t k = 0; k < n; ++k)
                m[k * n + k] += sum * (k < 4 || k >= size_t(Shade::smooth) ? 1e-5 : k < 9 ? 1e-4 : 1e-3);
            if (!solve(m, b, n, &found))
                return false;
            std::copy(found.cbegin(), found.cend(), group->light.begin());
            group->light[0] += mean;
            for (size_t i = 0; i < ways.size(); ++i)
                far.push_back(std::abs(away(i)));
            wide = std::max(Shade::unit, 3 * middleOf(far));
        }
        return true;
    }

    // Where one more lamp would tell most of what is left, and how much of it, 0 to 1.
    double lamp(std::array<double, 3> *to) const {
        constexpr size_t n = size_t(Shade::terms);
        const size_t step = std::max<size_t>(1, ways.size() / 300);
        std::vector<double> m(n * n, 0);
        double all = 0, sum = 0;
        for (size_t i = 0; i < ways.size(); i += step) {
            all += weight[i] * (light[i] - group->at(bases[i])) * (light[i] - group->at(bases[i])), sum += weight[i];
            for (size_t k = 0; k < n; ++k)
                for (size_t j = 0; j <= k; ++j)
                    m[k * n + j] += weight[i] * bases[i][k] * bases[i][j];
        }
        for (size_t k = 0; k < n; ++k)
            m[k * n + k] += sum * 1e-4;
        double best = 0;
        const auto look = [&](std::array<double, 3> at) {
            const double size = std::hypot(at[0], at[1], at[2]);
            for (double &one : at)
                one /= size;
            const auto of = [&](size_t i) { return std::max(0.0, ways[i][0] * at[0] + ways[i][1] * at[1] + ways[i][2] * at[2]); };
            std::vector<double> b(n, 0), like;
            for (size_t i = 0; i < ways.size(); i += step)
                for (size_t k = 0; k < n; ++k)
                    b[k] += weight[i] * bases[i][k] * of(i);
            if (!solve(m, b, n, &like))
                return;
            double with = 0, own = sum * 1e-5;
            for (size_t i = 0; i < ways.size(); i += step) {
                double left = of(i);
                for (size_t k = 0; k < n; ++k)
                    left -= like[k] * bases[i][k];
                with += weight[i] * left * (light[i] - group->at(bases[i])), own += weight[i] * left * left;
            }
            // A lamp gives light and takes none.
            if (const double told = with > 0 && all > 0 ? with * with / own / all : 0; told > best)
                best = told, *to = at;
        };
        for (int k = 0; k < 80; ++k) {
            const double up = 1 - (2 * k + 1) / 80.0, round = k * 2.399963, out = std::sqrt(1 - up * up);
            look({out * std::cos(round), up, out * std::sin(round)});
        }
        for (double by = 0.15; best > 0 && by > 0.01; by /= 2) {
            const std::array<double, 3> from = *to;
            for (int k = 0; k < 6; ++k) {
                std::array<double, 3> at = from;
                at[size_t(k / 2)] += k % 2 ? by : -by;
                look(at);
            }
        }
        return best;
    }
};
} // namespace

std::vector<double> Shade::off(const std::vector<Surfaces::Spot> &spots, bool seek) {
    std::vector<double> left(points.size(), NAN);
    inRuns(qsizetype(groups.size()), 1, [&](qsizetype from, qsizetype to, int) {
        for (qsizetype g = from; g < to; ++g) {
            Group &group = groups[size_t(g)];
            group.light = {}, group.told = group.spread = group.off = 0, group.ways = 0;
            if (seek)
                group.to = {};
            Lit lit{&group, {}, {}, {}, {}, {}};
            std::vector<size_t> which;
            double mean = 0;
            for (size_t i = group.first; i < group.first + group.count; ++i)
                if (spots[i].body >= 0) {
                    which.push_back(i), mean += points[i].seen;
                    lit.ways.push_back(spots[i].way), lit.light.push_back(points[i].light), lit.steep.push_back(points[i].steep);
                }
            if (which.size() < size_t(2 * terms))
                continue;
            QSet<int> ways;
            for (const double *way : lit.ways)
                ways.insert((int(way[0] * 8 + 8.5) * 20 + int(way[1] * 8 + 8.5)) * 20 + int(way[2] * 8 + 8.5));
            group.ways = int(ways.size());
            mean /= double(which.size());
            lit.bases.resize(which.size()), lit.weight.resize(which.size());
            lit.face();
            if (!lit.fit())
                continue;
            for (size_t k = 0; seek && k < size_t(lamps); ++k) {
                std::array<double, 3> at{};
                if (lit.lamp(&at) < 0.1)
                    break;
                group.to[k] = at;
                lit.face();
                lit.fit();
            }
            double spread = 0, untold = 0;
            std::vector<double> far;
            for (size_t i = 0; i < which.size(); ++i) {
                const double away = lit.away(i);
                left[which[i]] = away, far.push_back(std::abs(away));
                spread += (points[which[i]].seen - mean) * (points[which[i]].seen - mean), untold += away * away;
            }
            group.spread = std::sqrt(spread / double(which.size()));
            group.told = spread > 0 ? std::max(0.0, 1 - untold / spread) : 0;
            group.off = middleOf(far);
        }
    });
    return left;
}

void shade(const Scene &scene, const View &view, const Picture &picture, const Scene::Seen &seen, const QVector<Named> &objects, ViewMatch *match) {
    Shade shade;
    shade.take(picture, view, 0, seen, nullptr, 3000);
    std::vector<Surfaces::Spot> spots(shade.points.size());
    std::vector<V3> places(shade.points.size());
    for (size_t i = 0; i < spots.size(); ++i) {
        const Shade::Point &point = shade.points[i];
        const Hit hit = scene.hit(view, double(point.x), double(point.y));
        if (hit.row == shade.groups[size_t(point.group)].row)
            spots[i].body = 0, places[i] = hit.point, spots[i].way[0] = double(hit.smooth.x), spots[i].way[1] = double(hit.smooth.y), spots[i].way[2] = double(hit.smooth.z);
    }
    const std::vector<double> off = shade.off(spots, true);
    for (const Shade::Group &group : shade.groups) {
        const auto object = std::find_if(match->objects.begin(), match->objects.end(), [&](const ObjectMatch &one) { return one.row == group.row; });
        if (!group.tells() || object == match->objects.end())
            continue;
        object->shading.tells = true, object->shading.told = group.told;
        // By squares, as what differs in one point alone is grain.
        struct Square {
            double off = 0, x = 0, y = 0, count = 0;
            V3 place{0, 0, 0};
            double worst = 0;
        };
        const double size = std::max({12.0, object->box.width() / 14.0, object->box.height() / 14.0});
        QMap<QPair<int, int>, Square> squares;
        for (size_t i = group.first; i < group.first + group.count; ++i)
            if (!std::isnan(off[i])) {
                Square &square = squares[{int(double(shade.points[i].y) / size), int(double(shade.points[i].x) / size)}];
                square.off += off[i], square.x += double(shade.points[i].x), square.y += double(shade.points[i].y), ++square.count;
                if (std::abs(off[i]) > square.worst)
                    square.worst = std::abs(off[i]), square.place = places[i];
            }
        std::vector<Square> sorted;
        for (Square square : std::as_const(squares))
            if (square.count >= 4) {
                square.off /= square.count, square.x /= square.count, square.y /= square.count;
                if (std::abs(square.off) > std::max(0.03, 3 * group.off))
                    sorted.push_back(square);
            }
        std::stable_sort(sorted.begin(), sorted.end(), [](const Square &a, const Square &b) { return std::abs(a.off) > std::abs(b.off); });
        const Named &named = objects[group.row];
        std::vector<Square> told;
        for (const Square &square : sorted) {
            if (told.size() >= 3)
                break;
            if (std::any_of(told.cbegin(), told.cend(), [&](const Square &one) { return std::hypot(one.x - square.x, one.y - square.y) < 2.5 * size; }))
                continue;
            told.push_back(square);
            Shading::Place place{{int(square.x), int(square.y)}, -square.off, {}};
            if (named.blend) {
                const QVector3D own = named.inward.map(QVector3D(square.place.x, square.place.y, square.place.z));
                QVector<QPair<double, QString>> near;
                for (const BlendPart &part : named.blend->parts) {
                    Blend alone = *named.blend;
                    alone.parts = {part}, alone.parts[0].cut = false;
                    const double far = std::abs(blendDistance(alone, {double(own.x()), double(own.y()), double(own.z())}));
                    near.emplace_back(far / std::max(part.soft < 0 ? named.blend->soft : part.soft, named.blend->detail), part.name);
                }
                std::stable_sort(near.begin(), near.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
                for (const auto &[far, name] : std::as_const(near))
                    if (place.parts.isEmpty() || (place.parts.size() < 2 && far < 1))
                        place.parts << name;
            }
            object->shading.places << place;
        }
    }
}

} // namespace Match
