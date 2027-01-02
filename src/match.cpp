#include "match.h"

#include <QHash>
#include <QJsonArray>
#include <QMap>
#include <QSet>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>

#include "matchshade.h"
#include "parallel.h"

namespace Match {
namespace {
double middle(std::vector<double> values) {
    if (values.empty())
        return 0;
    std::nth_element(values.begin(), values.begin() + qsizetype(values.size() / 2), values.end());
    return values[values.size() / 2];
}

// What an edge is looked for in: the outline of what the picture shows for one
// with nothing behind it, where the picture tells, and its colours for the rest.
const Relief &reliefFor(const Picture &picture, const Edge &edge) {
    return picture.outline && edge.kind == Edge::Outline && edge.on < 0 ? *picture.outline : *picture.colours;
}

// The outline of the picture's things nearest to an edge, along its way across.
void nearestOutline(const Picture &picture, const Edge &edge, Pull *pull) {
    const double far = std::min(picture.size().width(), picture.size().height()) / 12.0;
    pull->found = false;
    for (const int scale : {1, 4}) {
        Peak peaks[6];
        const int count = picture.outline->peaks(scale, edge.x, edge.y, edge.nx, edge.ny, far, peaks, 6);
        for (int k = 0; k < count; ++k)
            if (!pull->found || std::abs(peaks[k].at) < std::abs(pull->at))
                pull->found = true, pull->at = peaks[k].at, pull->beyond = float(std::copysign(std::max(5.0f, std::abs(peaks[k].at)), peaks[k].at));
        if (pull->found)
            return;
    }
}

struct Middle {
    double x = 0, y = 0, radius = 1;
};
Middle middleOf(const QVector<Edge> &edges, const QVector<int> &places) {
    Middle middle;
    for (const int i : places)
        middle.x += edges[i].x, middle.y += edges[i].y;
    middle.x /= std::max<qsizetype>(places.size(), 1), middle.y /= std::max<qsizetype>(places.size(), 1);
    double squared = 0;
    for (const int i : places)
        squared += std::pow(edges[i].x - middle.x, 2) + std::pow(edges[i].y - middle.y, 2);
    middle.radius = std::max(2.0, std::sqrt(squared / double(std::max<qsizetype>(places.size(), 1))));
    return middle;
}
} // namespace

void eigen(std::vector<double> a, size_t n, std::vector<double> *values, std::vector<double> *vectors) {
    vectors->assign(n * n, 0);
    for (size_t i = 0; i < n; ++i)
        (*vectors)[i * n + i] = 1;
    for (int sweep = 0; sweep < 60; ++sweep) {
        double aside = 0, whole = 0;
        for (size_t i = 0; i < n; ++i)
            for (size_t j = 0; j < n; ++j)
                (i == j ? whole : aside) += a[i * n + j] * a[i * n + j];
        if (aside <= 1e-26 * whole || whole == 0)
            break;
        for (size_t p = 0; p < n; ++p)
            for (size_t q = p + 1; q < n; ++q) {
                const double off = a[p * n + q];
                if (std::abs(off) < 1e-300)
                    continue;
                const double theta = (a[q * n + q] - a[p * n + p]) / (2 * off);
                const double t = (theta >= 0 ? 1 : -1) / (std::abs(theta) + std::sqrt(theta * theta + 1));
                const double c = 1 / std::sqrt(t * t + 1), s = t * c;
                const auto turn = [&](double &x, double &y) {
                    const double was = x;
                    x = c * was - s * y, y = s * was + c * y;
                };
                for (size_t k = 0; k < n; ++k)
                    turn(a[k * n + p], a[k * n + q]);
                for (size_t k = 0; k < n; ++k)
                    turn(a[p * n + k], a[q * n + k]);
                for (size_t k = 0; k < n; ++k)
                    turn((*vectors)[k * n + p], (*vectors)[k * n + q]);
            }
    }
    values->resize(n);
    for (size_t i = 0; i < n; ++i)
        (*values)[i] = a[i * n + i];
}

void Laid::at(double x, double y, double *toX, double *toY) const {
    const double dx = x - middleX, dy = y - middleY;
    const double c = (1 + larger) * std::cos(turned), s = (1 + larger) * std::sin(turned);
    *toX = middleX + right + c * dx - s * dy;
    *toY = middleY + down + s * dx + c * dy;
}

Laid lay(const Picture &picture, const QVector<Edge> &edges, const QVector<int> &places, double reach, std::vector<Pull> *pulls, const Laid *start, int coarsest) {
    const Middle about = middleOf(edges, places);
    Laid laid;
    laid.middleX = about.x, laid.middleY = about.y;
    if (start) {
        double x, y;
        start->at(about.x, about.y, &x, &y);
        laid.right = x - about.x, laid.down = y - about.y;
        laid.larger = start->larger, laid.turned = start->turned;
    }
    const qsizetype count = places.size();
    if (count == 0)
        return laid;

    // From far: which shift puts the edges nearest to edges of their own
    // direction. A shift has to earn how far it goes.
    if (reach > 0 && picture.colours->levels().size() > 1) {
        const auto cost = [&](double right, double down, int scale) {
            const float most = 3.0f * scale;
            double sum = 0;
            for (const int i : places) {
                double x, y;
                laid.at(edges[i].x, edges[i].y, &x, &y);
                sum += reliefFor(picture, edges[i]).away(scale, x + right, y + down, edges[i].nx, edges[i].ny, most);
            }
            return sum / (double(count) * most) + 0.12 * (right * right + down * down) / (reach * reach);
        };
        double right = 0, down = 0;
        int scale = std::max(2, coarsest);
        double best = cost(0, 0, scale);
        const double stay = best;
        const int steps = int(reach / scale);
        for (int a = -steps; a <= steps; ++a)
            for (int b = -steps; b <= steps; ++b)
                if (a * a + b * b <= steps * steps)
                    if (const double here = cost(a * scale, b * scale, scale); here < best)
                        best = here, right = a * scale, down = b * scale;
        if (stay - best < 0.06)
            right = down = 0;
        while (scale > 2) {
            scale /= 2;
            const double aboutRight = right, aboutDown = down;
            best = 1e30;
            for (int a = -2; a <= 2; ++a)
                for (int b = -2; b <= 2; ++b)
                    if (const double here = cost(aboutRight + a * scale, aboutDown + b * scale, scale) + 1e-9 * (a * a + b * b); here < best)
                        best = here, right = aboutRight + a * scale, down = aboutDown + b * scale;
        }
        laid.right += right, laid.down += down;
        coarsest = std::min(coarsest, 4);
    }

    // Then with each edge finding its own way across, all of them agreeing on
    // the shift, the size and the turn they can tell.
    std::array<double, 4> sure{};
    for (int scale = std::max(1, coarsest); scale >= 1; scale /= 2)
        for (int round = 0; round < (scale == 1 ? 6 : 4); ++round) {
            const double wide = scale * (round == 0 ? 5 : scale == 1 && round > 2 ? 2.5 : 4);
            std::vector<double> normal(16, 0);
            std::array<double, 4> against{};
            double weights = 0;
            for (const int i : places) {
                const Edge &edge = edges[i];
                double x, y;
                laid.at(edge.x, edge.y, &x, &y);
                const double c = std::cos(laid.turned), s = std::sin(laid.turned);
                const double nx = c * edge.nx - s * edge.ny, ny = s * edge.nx + c * edge.ny;
                Peak peaks[6];
                const Relief &relief = reliefFor(picture, edge);
                const int found = relief.peaks(scale, x, y, nx, ny, wide, peaks, 6);
                double best = 0, off = 0;
                const float least = relief.level(scale).least;
                float strongest = 0;
                for (int k = 0; k < found; ++k)
                    strongest = std::max(strongest, peaks[k].strength);
                for (int k = 0; k < found; ++k) {
                    const double share = peaks[k].at / wide;
                    const double score = std::min(1.0, 0.4 + 0.15 * peaks[k].strength / least) * std::min(1.0, double(peaks[k].strength / (0.6f * strongest))) * std::pow(1 - share * share, 2);
                    if (score > best)
                        best = score, off = peaks[k].at;
                }
                if (best <= 0)
                    continue;
                const std::array<double, 4> slope{nx, ny, ((x - laid.middleX - laid.right) * nx + (y - laid.middleY - laid.down) * ny) / about.radius,
                                                  (-(y - laid.middleY - laid.down) * nx + (x - laid.middleX - laid.right) * ny) / about.radius};
                for (size_t a = 0; a < 4; ++a) {
                    against[a] += best * slope[a] * off;
                    for (size_t b = 0; b < 4; ++b)
                        normal[a * 4 + b] += best * slope[a] * slope[b];
                }
                weights += best;
            }
            if (weights <= 0)
                break;
            for (double &one : normal)
                one /= weights;
            for (double &one : against)
                one /= weights;
            std::vector<double> values, vectors;
            eigen(normal, 4, &values, &vectors);
            std::array<double, 4> step{};
            sure = {};
            for (size_t k = 0; k < 4; ++k) {
                // What hardly any of the edges speak for is left alone.
                if (values[k] < 0.04 || (count < 12 && values[k] < 0.15))
                    continue;
                double along = 0;
                for (size_t a = 0; a < 4; ++a)
                    along += vectors[a * 4 + k] * against[a];
                for (size_t a = 0; a < 4; ++a)
                    step[a] += vectors[a * 4 + k] * along / values[k], sure[a] += vectors[a * 4 + k] * vectors[a * 4 + k];
            }
            laid.right += step[0], laid.down += step[1];
            laid.larger = std::clamp((1 + laid.larger) * (1 + step[2] / about.radius) - 1, -0.6, 1.5);
            laid.turned += step[3] / about.radius;
        }
    laid.knowsRight = sure[0] > 0.7, laid.knowsDown = sure[1] > 0.7, laid.knowsLarger = sure[2] > 0.7, laid.knowsTurned = sure[3] > 0.7;

    if (!pulls)
        return laid;
    for (const int i : places) {
        const Edge &edge = edges[i];
        double x, y;
        laid.at(edge.x, edge.y, &x, &y);
        const double c = std::cos(laid.turned), s = std::sin(laid.turned);
        const double nx = c * edge.nx - s * edge.ny, ny = s * edge.nx + c * edge.ny;
        const Relief &relief = reliefFor(picture, edge);
        Peak peaks[6];
        const int found = relief.peaks(1, x, y, nx, ny, 5, peaks, 6);
        Pull &pull = (*pulls)[size_t(i)];
        pull = {};
        double best = 0;
        for (int k = 0; k < found; ++k) {
            const double share = peaks[k].at / 6;
            const double score = std::min(1.0, 0.4 + 0.15 * peaks[k].strength / relief.level(1).least) * (1 - share * share);
            if (score > best) {
                best = score;
                pull.found = true;
                pull.beyond = peaks[k].at;
                // Where the picture's edge meets this one's own way across.
                const double px = x + nx * peaks[k].at - edge.x, py = y + ny * peaks[k].at - edge.y;
                pull.at = float((px * nx + py * ny) / std::max(0.5, nx * edge.nx + ny * edge.ny));
            }
        }
        // The outline of all the picture shows has nothing beside it to be
        // taken for it, so one whose form is another finds it from far.
        if (!pull.found && &relief == picture.outline.get())
            nearestOutline(picture, edge, &pull);
    }
    return laid;
}

namespace {
constexpr double around = 10;   // Pixels to each side in which an edge has to hold its own,
constexpr float dwarfed = 0.3f; // by being this strong beside the strongest.
} // namespace

double shareFound(const Picture &picture, const QVector<Edge> &edges, const QVector<int> &places, const Laid &laid, double within, double *byChance) {
    const auto share = [&](double right, double down) {
        int found = 0;
        for (const int i : places) {
            double x, y;
            laid.at(edges[i].x, edges[i].y, &x, &y);
            Peak peaks[16];
            const int count = reliefFor(picture, edges[i]).peaks(1, x + right, y + down, edges[i].nx, edges[i].ny, around, peaks, 16);
            float strongest = 0, here = 0;
            for (int k = 0; k < count; ++k) {
                strongest = std::max(strongest, peaks[k].strength);
                if (std::abs(peaks[k].at) <= within)
                    here = std::max(here, peaks[k].strength);
            }
            // A faint line beside a clear one is grain, or a seam, or noise.
            found += here > 0 && here >= dwarfed * strongest;
        }
        return places.isEmpty() ? 0.0 : double(found) / double(places.size());
    };
    if (byChance) {
        // Far enough off not to find the same edges again, and near enough to
        // be in the same sort of place.
        *byChance = 0;
        constexpr int ways = 12;
        for (int way = 0; way < ways; ++way) {
            const double angle = 2 * M_PI * way / ways + 0.2, far = 13 + 7 * (way % 3);
            *byChance += share(far * std::cos(angle), far * std::sin(angle)) / ways;
        }
    }
    return share(0, 0);
}

QVector<OwnSide> sidesOf(const QVector<Edge> &edges, const QVector<int> &places) {
    // Those that face about the same way, and of them those in one line.
    QMap<QPair<int, int>, QVector<int>> alike;
    for (const int i : places)
        alike[{int(edges[i].kind), int(std::floor((std::atan2(edges[i].ny, edges[i].nx) / M_PI + 1) * 8 + 0.5)) % 16}] << i;
    QVector<OwnSide> sides;
    for (const QVector<int> &those : std::as_const(alike)) {
        double nx = 0, ny = 0;
        for (const int i : those)
            nx += edges[i].nx, ny += edges[i].ny;
        const double size = std::max(1e-9, std::hypot(nx, ny));
        std::vector<std::pair<double, int>> across;
        for (const int i : those)
            across.emplace_back((edges[i].x * nx + edges[i].y * ny) / size, i);
        std::sort(across.begin(), across.end());
        for (size_t k = 0; k < across.size(); ++k) {
            if (k == 0 || across[k].first - across[k - 1].first > 6)
                sides << OwnSide();
            sides.last().places << across[k].second;
        }
    }
    return sides;
}

QVector<OwnSide> curvesOf(const QVector<Edge> &edges, const QVector<OwnSide> &sides) {
    constexpr float apart = 24; // Pixels, from one piece to the next.
    const auto meet = [&](const OwnSide &one, const OwnSide &other) {
        for (const int i : one.places)
            for (const int j : other.places)
                if (edges[i].nx * edges[j].nx + edges[i].ny * edges[j].ny > 0.7f && std::hypot(edges[i].x - edges[j].x, edges[i].y - edges[j].y) < apart)
                    return true;
        return false;
    };
    std::vector<const OwnSide *> small;
    for (const OwnSide &side : sides)
        if (side.places.size() < 8 && edges[side.places.first()].kind == Edge::Outline)
            small.push_back(&side);
    QVector<OwnSide> curves;
    while (!small.empty()) {
        QVector<const OwnSide *> those{small.back()};
        small.pop_back();
        for (qsizetype k = 0; k < those.size(); ++k)
            for (size_t i = small.size(); i-- > 0;)
                if (meet(*those[k], *small[i]))
                    those << small[i], small.erase(small.begin() + qsizetype(i));
        OwnSide curve;
        double nx = 0, ny = 0;
        for (const OwnSide *side : std::as_const(those))
            for (const int i : side->places)
                curve.places << i, nx += edges[i].nx, ny += edges[i].ny;
        // What goes round has no way that it faces.
        const double size = std::hypot(nx, ny);
        if (those.size() < 2 || curve.places.size() < 8 || size < 0.7 * double(curve.places.size()))
            continue;
        // Where it has turned far from there it says little of how far that way it is off.
        curve.places.removeIf([&](int i) { return (edges[i].nx * nx + edges[i].ny * ny) / size < 0.5; });
        curve.curved = true;
        if (curve.places.size() >= 8)
            curves << curve;
    }
    return curves;
}

void judgeSide(const Picture &picture, const QVector<Edge> &edges, double reach, std::vector<Pull> *pulls, OwnSide *side, double least, double most) {
    const int count = int(side->places.size());
    int found = 0;
    for (const int i : std::as_const(side->places))
        found += (*pulls)[size_t(i)].found && std::abs((*pulls)[size_t(i)].beyond) <= 2 * onPixels;
    side->lost = found * 2 < count;
    double nx = 0, ny = 0;
    for (const int i : std::as_const(side->places))
        nx += edges[i].nx, ny += edges[i].ny;
    const double size = std::max(1e-9, std::hypot(nx, ny));
    // How much farther an edge finds it for each pixel that the whole is off.
    const auto slanted = [&](int i) { return side->curved ? (edges[i].nx * nx + edges[i].ny * ny) / size : 1.0; };
    const auto together = [&] {
        std::vector<double> at;
        for (const int i : std::as_const(side->places))
            if ((*pulls)[size_t(i)].found)
                at.push_back(double((*pulls)[size_t(i)].at) / slanted(i));
        const double usual = middle(at);
        const auto agree = std::count_if(at.cbegin(), at.cend(), [&](double one) { return std::abs(one - usual) <= onPixels; });
        side->agrees = count >= 8 && agree * 10 >= count * 6;
        side->off = side->agrees ? usual : 0;
    };
    together();
    if (found * 4 >= count * 3 || reach <= 0 || count < 8)
        return;
    // Where each edge of it has one of the picture's, and then the shift and the turn
    // most agree on: that of a pipe's last stretch turns as its end moves.
    const int scale = reach > 32 ? 4 : 2;
    const double close = scale;
    double x = 0, y = 0, half = 1;
    for (const int i : std::as_const(side->places))
        x += double(edges[i].x) / count, y += double(edges[i].y) / count;
    std::vector<double> along;
    for (const int i : std::as_const(side->places)) {
        along.push_back(((edges[i].y - y) * nx - (edges[i].x - x) * ny) / size);
        half = std::max(half, std::abs(along.back()));
    }
    std::vector<std::vector<double>> met(static_cast<size_t>(count));
    for (int k = 0; k < count; ++k) {
        const Edge &edge = edges[side->places[k]];
        Peak peaks[16];
        const int many = reliefFor(picture, edge).peaks(scale, edge.x, edge.y, edge.nx, edge.ny, reach, peaks, 16);
        float strongest = 0;
        for (int p = 0; p < many; ++p)
            strongest = std::max(strongest, peaks[p].strength);
        for (int p = 0; p < many; ++p)
            if (peaks[p].strength >= dwarfed * strongest && double(peaks[p].at) >= least && double(peaks[p].at) <= most)
                met[size_t(k)].push_back(double(peaks[p].at));
    }
    const double turn = side->curved ? 0 : std::min(reach / 2, 0.3 * half);
    double best = 0, share = 0, all = 0, shift = 0, tilt = 0;
    int tries = 0;
    for (double one = std::max(-reach, least); one <= std::min(reach, most); one += scale)
        for (double other = -std::floor(turn / scale) * scale; other <= turn; other += scale) {
            int agree = 0;
            for (int k = 0; k < count; ++k) {
                const double at = one * slanted(side->places[k]) + other * along[size_t(k)] / half;
                agree += std::any_of(met[size_t(k)].cbegin(), met[size_t(k)].cend(), [&](double peak) { return std::abs(peak - at) <= close; });
            }
            const double here = double(agree) / count, score = here - 0.2 * (std::abs(one) + std::abs(other)) / reach;
            all += here, ++tries;
            if (score > best)
                best = score, share = here, shift = one, tilt = other;
        }
    if (share < 0.6 || share < all / tries + 0.4 || share < double(found) / count + 0.25)
        return;
    side->led = true;
    std::vector<double> far;
    for (int k = 0; k < count; ++k) {
        const double at = shift * slanted(side->places[k]) + tilt * along[size_t(k)] / half;
        Pull &pull = (*pulls)[size_t(side->places[k])];
        pull = {};
        for (const double one : met[size_t(k)])
            if (std::abs(one - at) <= close && (!pull.found || std::abs(one - at) < std::abs(double(pull.at) - at)))
                pull = {true, float(one), 0};
        if (pull.found)
            far.push_back(std::abs(double(pull.at)));
    }
    together();
    if (!side->agrees)
        side->off = middle(far);
}

int settleClaims(const QVector<Edge> &edges, const QVector<OwnSide *> &sides, std::vector<Pull> *pulls, const Picture *slips, const QSet<int> &may) {
    int slipped = 0;
    QSet<const OwnSide *> moved;
    struct Claim {
        OwnSide *side;
        double nx = 0, ny = 0, x = 0, y = 0, radius = 0;
    };
    std::vector<Claim> claims;
    for (OwnSide *side : sides) {
        if (!side->agrees)
            continue;
        Claim claim{side};
        for (const int i : std::as_const(side->places))
            claim.nx += edges[i].nx, claim.ny += edges[i].ny, claim.x += edges[i].x / double(side->places.size()), claim.y += edges[i].y / double(side->places.size());
        const double size = std::max(1e-9, std::hypot(claim.nx, claim.ny));
        claim.nx /= size, claim.ny /= size;
        for (const int i : std::as_const(side->places))
            claim.radius = std::max(claim.radius, std::hypot(edges[i].x - claim.x, edges[i].y - claim.y));
        claims.push_back(claim);
    }
    std::stable_sort(claims.begin(), claims.end(), [](const Claim &a, const Claim &b) { return std::abs(a.side->off) > std::abs(b.side->off); });
    for (const Claim &mine : claims) {
        if (!mine.side->isAstray())
            break;
        if (moved.contains(mine.side))
            continue;
        const auto by = std::find_if(claims.cbegin(), claims.cend(), [&](const Claim &other) {
            if (moved.contains(other.side) || !other.side->agrees || std::abs(other.side->off) + onPixels > std::abs(mine.side->off) || std::abs(mine.nx * other.nx + mine.ny * other.ny) < 0.97
                || std::hypot(mine.x - other.x, mine.y - other.y) > mine.radius + other.radius + std::abs(mine.side->off) + 5)
                return false;
            int same = 0;
            // Where the picture has it, for an edge of one of them.
            const auto off = [&](const Claim &claim, int i) { return claim.side->off * (claim.side->curved ? edges[i].nx * claim.nx + edges[i].ny * claim.ny : 1); };
            for (const int i : std::as_const(mine.side->places)) {
                const double x = edges[i].x + edges[i].nx * off(mine, i), y = edges[i].y + edges[i].ny * off(mine, i);
                double nearest = 1e9, across = 0;
                for (const int j : std::as_const(other.side->places)) {
                    const double dx = edges[j].x + edges[j].nx * off(other, j) - x, dy = edges[j].y + edges[j].ny * off(other, j) - y;
                    if (const double away = std::hypot(dx, dy); away < nearest)
                        nearest = away, across = std::abs(dx * edges[j].nx + dy * edges[j].ny);
                }
                same += nearest < 40 && across <= 2;
            }
            return same * 10 >= mine.side->places.size() * 6;
        });
        if (by == claims.cend())
            continue;
        // Two sides of one thing that are beside one another, the one on the other's line:
        // then that one may belong on the next line that way.
        const double alike = mine.nx * by->nx + mine.ny * by->ny;
        if (const int owner = edges[mine.side->places.first()].owner; slips && alike < 0 && may.contains(owner) && edges[by->side->places.first()].owner == owner) {
            constexpr double reach = 64;
            OwnSide next;
            next.places = by->side->places;
            std::vector<Pull> own(pulls->size());
            const bool outward = mine.side->off * alike > 0;
            const double beyond = by->side->off + (outward ? 3 : -3);
            judgeSide(*slips, edges, reach, &own, &next, outward ? beyond : -reach, outward ? reach : beyond);
            if (next.led) {
                for (const int i : std::as_const(next.places))
                    (*pulls)[size_t(i)] = own[size_t(i)];
                moved.insert(by->side), moved.insert(mine.side);
                *by->side = next, mine.side->led = true, ++slipped;
                continue;
            }
        }
        for (const int i : std::as_const(mine.side->places))
            (*pulls)[size_t(i)] = {};
        mine.side->lost = true, mine.side->led = mine.side->agrees = false, mine.side->off = 0;
    }
    return slipped;
}

EndPull seekEnd(const Picture &picture, const Scene::End &end, double reach) {
    EndPull pull;
    pull.pulls.resize(size_t(end.edges.size()));
    const Relief &relief = reliefFor(picture, end.edges.first());
    const auto peakAt = [&](double x, double y, double nx, double ny, double within, double *at) {
        Peak peaks[8];
        const int count = relief.peaks(1, x, y, nx, ny, 8, peaks, 8);
        float strongest = 0;
        for (int k = 0; k < count; ++k)
            strongest = std::max(strongest, peaks[k].strength);
        bool found = false;
        for (int k = 0; k < count; ++k)
            if (std::abs(peaks[k].at) <= within && peaks[k].strength >= dwarfed * strongest && (!found || std::abs(peaks[k].at) < std::abs(*at)))
                found = true, *at = double(peaks[k].at);
        return found;
    };
    constexpr double step = 2, close = 2, beyond = 12;
    // How much of the two edges that run back the picture has, so far out.
    const int half = int((reach + beyond) / step);
    std::vector<double> runs(size_t(2 * half + 1), 0);
    for (const Scene::End::Flank &flank : end.flanks) {
        // They may lie a little to the side of where the scene has them as yet, but not so
        // far that one could be taken for the other.
        std::vector<char> best;
        double most = -1e9;
        const double wander = std::floor(std::min(8.0, end.wide / 3) / 2) * 2;
        for (double aside = -wander; aside <= wander; aside += 2) {
            std::vector<char> found;
            double sum = -0.2 * std::abs(aside);
            for (int k = -half; k <= half; ++k) {
                double at;
                found.push_back(peakAt(flank.x + flank.alongX * k * step + flank.nx * aside, flank.y + flank.alongY * k * step + flank.ny * aside, flank.nx, flank.ny, close, &at));
                sum += found.back();
            }
            if (sum > most)
                most = sum, best = std::move(found);
        }
        for (size_t k = 0; k < runs.size(); ++k)
            runs[k] += best[k] / 2.0;
    }
    const auto across = [&](double out) {
        int found = 0;
        double at;
        for (const Edge &edge : end.edges)
            found += peakAt(edge.x + end.outX * out, edge.y + end.outY * out, edge.nx, edge.ny, close, &at);
        // A line that goes on past both corners is something else's.
        double past[2] = {};
        for (const int side : {0, 1}) {
            const double way = side == 0 ? 1 : -1;
            for (double far = 4; far <= 16; far += 3)
                past[side] += peakAt(end.x + end.outX * out - way * end.outY * (end.wide / 2 + far), end.y + end.outY * out + way * end.outX * (end.wide / 2 + far), end.outX, end.outY, close, &at) / 5.0;
        }
        return double(found) / double(end.edges.size()) * (1 - std::min(past[0], past[1]));
    };
    const auto along = [&](double out) {
        double agree = 0, count = 0;
        for (int k = -half; k <= half; ++k) {
            const double at = k * step;
            if (at < std::min(0.0, out) - beyond || at > std::max(0.0, out) + beyond || std::abs(at - out) < step)
                continue;
            agree += at < out ? runs[size_t(k + half)] : 1 - runs[size_t(k + half)], ++count;
        }
        return agree / std::max(count, 1.0);
    };
    const double here = across(0) + along(0);
    double best = here, off = 0;
    for (double out = -std::floor(reach / step) * step; out <= reach; out += step)
        if (const double end = across(out), run = along(out), all = end + run - 0.2 * std::abs(out) / reach; end >= 0.5 && run >= 0.65 && all > best)
            best = all, off = out;
    // It stays where it is unless it is clearly elsewhere.
    if (best < here + 0.35)
        off = 0;
    if (off == 0 && (across(0) < 0.5 || along(0) < 0.5))
        return pull;
    pull.found = true;
    std::vector<double> offs;
    for (size_t i = 0; i < pull.pulls.size(); ++i) {
        const Edge &edge = end.edges[qsizetype(i)];
        const double x = edge.x + end.outX * off, y = edge.y + end.outY * off;
        double at;
        if (!peakAt(x, y, edge.nx, edge.ny, close + 1, &at))
            continue;
        pull.pulls[i] = {true, float(at + off * (end.outX * edge.nx + end.outY * edge.ny)), 0};
        offs.push_back(at + off);
    }
    pull.off = middle(offs);
    return pull;
}

namespace {
constexpr double near = onPixels;
constexpr int fewest = 10; // Edges, below which nothing is said.
} // namespace

bool isFound(double found, double byChance) { return found >= 0.45 && found >= byChance + 0.6 * (1 - byChance) * 0.5; }

// One that nothing in the picture is like where it is, looked for from its
// place outward: small shifts first, as what is far off and alike is likelier
// something else.
void place(const Picture &picture, const QVector<Edge> &edges, const QVector<int> &places, double reach, ObjectMatch *match, std::vector<Pull> *pulls,
           const Laid *from, int coarsest) {
    match->edges = int(places.size());
    if (places.size() < fewest)
        return;
    Laid best;
    double bestScore = -1, bestChance = 0, bestFound = 0;
    std::vector<Pull> kept;
    const auto attempt = [&](double far, int coarsest, const Laid *start) {
        std::vector<Pull> own(pulls->size());
        const Laid laid = lay(picture, edges, places, far, &own, start, coarsest);
        double chance = 0;
        const double found = shareFound(picture, edges, places, laid, near, &chance);
        // What was found by changing its size or turning it far is less to go by.
        const double score = found - chance - 0.25 * std::abs(laid.larger) - 0.2 * std::abs(laid.turned) - 0.2 * std::min(1.0, std::hypot(laid.right, laid.down) / 12);
        if (score > bestScore)
            bestScore = score, best = laid, bestChance = chance, bestFound = found, kept = std::move(own);
    };
    attempt(0, 1, nullptr);
    if (bestFound < 0.85 && coarsest > 1)
        attempt(0, coarsest, nullptr);
    if (bestFound < 0.85 && from)
        attempt(0, coarsest, from);
    if (bestFound < 0.8 && reach > 0)
        attempt(reach / 3, 8, nullptr);
    if (bestFound < 0.7 && reach > 0)
        attempt(reach, 8, nullptr);
    // A size that is off moves the edges of a round thing apart, which no shift
    // answers; so a few sizes are begun from too.
    if (bestFound < 0.8 && coarsest > 1) {
        const Laid so = best;
        for (const double size : {0.87, 1.15, 0.75, 1.33}) {
            Laid start = so;
            start.larger = (1 + so.larger) * size - 1;
            attempt(0, 2, &start);
            if (bestFound >= 0.9)
                break;
        }
    }
    match->laid = best, match->found = bestFound, match->byChance = bestChance;
    std::vector<double> off, left;
    for (const int i : places) {
        const Pull &pull = kept[size_t(i)];
        (*pulls)[size_t(i)] = pull;
        // What lies elsewhere than the rest of it met something else.
        if (pull.found && std::abs(pull.beyond) <= near)
            off.push_back(std::abs(pull.at));
        if (pull.found)
            left.push_back(std::abs(pull.beyond));
    }
    match->off = middle(off), match->left = middle(left);
    if (!isFound(bestFound, bestChance)) {
        match->verdict = ObjectMatch::Missing;
        return;
    }
    // Whether nearly as much of it lies on the picture as it is. Then it is in
    // place, whatever little more another size would find beside it.
    const double still = shareFound(picture, edges, places, Laid{}, near, nullptr);
    if (match->off > near && still >= 0.85 * bestFound) {
        off.clear();
        for (const int i : places) {
            Peak peaks[4];
            const int count = reliefFor(picture, edges[i]).peaks(1, edges[i].x, edges[i].y, edges[i].nx, edges[i].ny, near, peaks, 4);
            Pull &pull = (*pulls)[size_t(i)];
            for (int k = 0; k < count; ++k)
                if (k == 0 || std::abs(peaks[k].at) < std::abs(pull.at))
                    pull = {true, peaks[k].at, 0};
            if (count > 0)
                off.push_back(std::abs(pull.at));
        }
        const Laid stays = match->laid;
        match->laid = {}, match->off = match->left = middle(off), match->found = still;
        match->laid.middleX = stays.middleX, match->laid.middleY = stays.middleY;
        match->laid.knowsRight = stays.knowsRight, match->laid.knowsDown = stays.knowsDown, match->laid.knowsLarger = stays.knowsLarger, match->laid.knowsTurned = stays.knowsTurned;
    }
    match->verdict = match->off > near || still < 0.75 * bestFound ? ObjectMatch::Off : !isWellFound(match->found, match->byChance) ? ObjectMatch::Doubtful : ObjectMatch::Fits;
}

ViewMatch compare(const Scene &scene, const View &view, const Picture &picture, const QVector<Named> &objects) {
    ViewMatch match;
    match.camera = view.name, match.view = view;
    match.ground = picture.ground;
    match.size = picture.size(), match.whole = picture.whole;
    const Scene::Seen seen = scene.look(view, 0, view.size.width() > 2600 ? 2 : 1, 240);
    match.edges = seen.edges;
    match.pulls.resize(size_t(seen.edges.size()));
    const double reach = std::min(view.size.width(), view.size.height()) / 7.0;

    QHash<int, QVector<int>> own, shadows;
    QVector<int> every;
    for (int i = 0; i < int(seen.edges.size()); ++i) {
        const Edge &edge = seen.edges[i];
        if (edge.kind == Edge::Shadow)
            shadows[edge.owner] << i;
        else
            own[edge.owner] << i, every << i;
    }
    // What the object covers, for where it is and how far off.
    const int wide = seen.size.width(), high = seen.size.height();
    const double stepX = double(view.size.width()) / wide, stepY = double(view.size.height()) / high;
    QHash<int, QRect> boxes;
    for (int y = 0; y < high; ++y)
        for (int x = 0; x < wide; ++x)
            if (const int row = seen.rows[qsizetype(y) * wide + x]; row >= 0) {
                const auto at = boxes.find(row);
                if (at == boxes.end())
                    boxes.insert(row, {x, y, 1, 1});
                else if (!at->contains(x, y))
                    *at |= QRect(x, y, 1, 1);
            }
    const auto inPicture = [&](const QRect &box) {
        return QRect(QPoint(int(box.left() * stepX), int(box.top() * stepY)), QPoint(int((box.right() + 1) * stepX) - 1, int((box.bottom() + 1) * stepY) - 1));
    };

    QVector<int> rows;
    for (int row = 0; row < int(objects.size()); ++row)
        if (!objects[row].name.isNull())
            rows << row;
    match.objects.resize(rows.size());
    // Each on a thread of its own, into its own place, so that how many threads
    // there are changes nothing.
    ObjectMatch *all = match.objects.data();
    std::vector<std::vector<Pull>> pulls(size_t(rows.size()));
    std::atomic<int> next{0};
    inRuns(mostRuns(), 1, [&](qsizetype, qsizetype, int) {
        for (int k = next++; k < rows.size(); k = next++) {
            const int row = rows[k];
            ObjectMatch &one = all[k];
            one.row = row, one.name = objects[row].name, one.key = objects[row].key;
            const QVector<int> mine = own.value(row), cast = shadows.value(row);
            pulls[size_t(k)].resize(size_t(seen.edges.size()));
            if (!boxes.contains(row)) {
                one.verdict = ObjectMatch::Hidden;
            } else {
                one.box = inPicture(boxes.value(row));
                place(picture, seen.edges, mine, reach, &one, &pulls[size_t(k)]);
                std::vector<double> depths;
                for (const int i : mine)
                    depths.push_back(seen.edges[i].depth);
                one.depth = middle(depths);
                one.unitsPerPixel = view.pixel(one.depth);
                const V3 move = view.right * float(one.laid.knowsRight ? one.laid.right * one.unitsPerPixel : 0)
                              - view.up * float(one.laid.knowsDown ? one.laid.down * one.unitsPerPixel : 0);
                one.move = {move.x, move.y, move.z};
            }
            if (cast.size() >= fewest) {
                ObjectMatch shadow;
                place(picture, seen.edges, cast, reach, &shadow, &pulls[size_t(k)]);
                one.shadowEdges = shadow.edges, one.shadowFound = isFound(shadow.found, shadow.byChance) ? shadow.found : 0;
                one.shadowOff = shadow.off, one.shadow = shadow.laid;
            }
        }
    });
    for (qsizetype k = 0; k < rows.size(); ++k) {
        for (const auto &list : {own.value(rows[k]), shadows.value(rows[k])})
            for (const int i : list)
                match.pulls[size_t(i)] = pulls[size_t(k)][size_t(i)];
        // Behind the camera or to the side, or behind something.
        ObjectMatch &one = match.objects[k];
        if (one.verdict == ObjectMatch::Hidden && !scene.within(view, one.row))
            one.verdict = ObjectMatch::Outside;
    }
    std::vector<Pull> together(size_t(seen.edges.size()));
    place(picture, seen.edges, every, reach, &match.all, &together);
    shade(scene, view, picture, seen, objects, &match);
    Laid still;
    match.on = shareFound(picture, seen.edges, every, still, near, &match.onByChance);

    if (!picture.cover.empty()) {
        qint64 both = 0, onlyPicture = 0, onlyScene = 0;
        int left = view.size.width(), top = view.size.height(), right = -1, bottom = -1;
        for (int y = 0; y < high; ++y)
            for (int x = 0; x < wide; ++x) {
                const int px = std::min(view.size.width() - 1, int((x + 0.5) * stepX)), py = std::min(view.size.height() - 1, int((y + 0.5) * stepY));
                const bool shown = picture.cover[size_t(py) * size_t(view.size.width()) + size_t(px)] >= 0.5f, mine = seen.rows[qsizetype(y) * wide + x] >= 0;
                both += shown && mine, onlyPicture += shown && !mine, onlyScene += mine && !shown;
                if (shown)
                    left = std::min(left, px), right = std::max(right, px), top = std::min(top, py), bottom = std::max(bottom, py);
            }
        const double shown = double(std::max<qint64>(both + onlyPicture, 1));
        match.shared = double(both) / double(std::max<qint64>(both + onlyPicture + onlyScene, 1));
        match.onlyPicture = double(onlyPicture) / shown, match.onlyScene = double(onlyScene) / shown;
        if (right >= 0)
            match.pictureBox = QRect(QPoint(left, top), QPoint(right, bottom));
        for (const QRect &box : std::as_const(boxes))
            match.sceneBox |= inPicture(box);
    }
    return match;
}

QString verdictName(ObjectMatch::Verdict verdict) {
    switch (verdict) {
    case ObjectMatch::Fits: return "fits";
    case ObjectMatch::Doubtful: return "doubtful";
    case ObjectMatch::Off: return "off";
    case ObjectMatch::Missing: return "not found";
    case ObjectMatch::Little: return "too little to go by";
    case ObjectMatch::Hidden: return "hidden";
    case ObjectMatch::Outside: return "outside the picture";
    }
    return {};
}

namespace {
double tidy(double value, int decimals) { return QString::number(value, 'f', decimals).toDouble(); }
double degrees(double radians) { return radians * 180 / M_PI; }
QJsonArray toJson(const QRect &box) { return {box.x(), box.y(), box.width(), box.height()}; }

// What would lay it on the picture, only as far as its edges tell.
QJsonObject laidJson(const Laid &laid) {
    const auto known = [](bool knows, double value) { return knows ? QJsonValue(value) : QJsonValue(); };
    return {{"right", known(laid.knowsRight, tidy(laid.right, 2))},
            {"down", known(laid.knowsDown, tidy(laid.down, 2))},
            {"larger", known(laid.knowsLarger, tidy(laid.larger, 4))},
            {"clockwise", known(laid.knowsTurned, tidy(degrees(laid.turned), 2))}};
}

QString laidText(const Laid &laid, double unitsPerPixel) {
    QStringList parts;
    const auto length = [&](double pixels) {
        QString text = QString::number(std::abs(pixels), 'f', 1) + " px";
        if (unitsPerPixel > 0)
            text += " (" + QString::number(std::abs(pixels) * unitsPerPixel, 'g', 3) + ")";
        return text;
    };
    if (laid.knowsRight && std::abs(laid.right) >= 0.5)
        parts << length(laid.right) + (laid.right > 0 ? " right" : " left");
    if (laid.knowsDown && std::abs(laid.down) >= 0.5)
        parts << length(laid.down) + (laid.down > 0 ? " down" : " up");
    if (laid.knowsLarger && std::abs(laid.larger) >= 0.004)
        parts << QString::number(std::abs(laid.larger) * 100, 'f', 1) + (laid.larger > 0 ? "% larger" : "% smaller");
    if (laid.knowsTurned && std::abs(degrees(laid.turned)) >= 0.25)
        parts << QString::number(std::abs(degrees(laid.turned)), 'f', 1) + (laid.turned > 0 ? "° clockwise" : "° anticlockwise");
    return parts.join(", ");
}

// What its edges can't tell, where that is anything.
QString unsaid(const Laid &laid) {
    QStringList parts;
    if (!laid.knowsRight)
        parts << "left or right";
    if (!laid.knowsDown)
        parts << "up or down";
    return parts.join(" and ");
}
} // namespace

QJsonObject toJson(const ViewMatch &match) {
    const auto one = [](const ObjectMatch &object) {
        QJsonObject json{{"verdict", verdictName(object.verdict)}, {"edges", object.edges}};
        if (object.edges >= fewest) {
            json.insert("found", tidy(object.found, 3));
            json.insert("byChance", tidy(object.byChance, 3));
            json.insert("off", tidy(object.off, 2));
            json.insert("offAfter", tidy(object.left, 2));
            json.insert("lay", laidJson(object.laid));
        }
        return json;
    };
    QJsonArray objects;
    for (const ObjectMatch &object : match.objects) {
        QJsonObject json = one(object);
        json.insert("index", object.row), json.insert("name", object.name), json.insert("id", object.key);
        if (!object.box.isNull())
            json.insert("box", toJson(object.box));
        if (object.edges >= fewest) {
            json.insert("unitsPerPixel", tidy(object.unitsPerPixel, 7));
            json.insert("move", QJsonArray{tidy(object.move.x(), 5), tidy(object.move.y(), 5), tidy(object.move.z(), 5)});
        }
        if (object.shadowEdges >= fewest) {
            QJsonObject shadow{{"edges", object.shadowEdges}, {"found", tidy(object.shadowFound, 3)}};
            if (object.shadowFound > 0)
                shadow.insert("off", tidy(object.shadowOff, 2)), shadow.insert("lay", laidJson(object.shadow));
            json.insert("shadow", shadow);
        }
        if (object.shading.tells) {
            QJsonArray places;
            for (const Shading::Place &place : object.shading.places) {
                QJsonObject where{{"at", QJsonArray{place.at.x(), place.at.y()}}, {"lighter", tidy(place.lighter, 3)}};
                if (!place.parts.isEmpty())
                    where.insert("parts", QJsonArray::fromStringList(place.parts));
                places << where;
            }
            json.insert("shading", QJsonObject{{"explained", tidy(object.shading.told, 3)}, {"places", places}});
        }
        objects << json;
    }
    QJsonObject json{{"picture", match.picture}, {"size", QJsonArray{match.whole.width(), match.whole.height()}}, {"matchedAt", QJsonArray{match.size.width(), match.size.height()}}, {"camera", match.camera}, {"objects", objects}, {"all", one(match.all)},
                     {"background", match.ground == Picture::Clear ? "clear" : match.ground == Picture::Plain ? "plain" : "none"}};
    if (match.shared >= 0)
        json.insert("cover", QJsonObject{{"shared", tidy(match.shared, 4)}, {"onlyPicture", tidy(match.onlyPicture, 4)}, {"onlyScene", tidy(match.onlyScene, 4)},
                                         {"pictureBox", toJson(match.pictureBox)}, {"sceneBox", toJson(match.sceneBox)}});
    return json;
}

QStringList toText(const ViewMatch &match, bool all) {
    QStringList lines;
    if (match.size != match.whole)
        lines << QString("  matched at %1 × %2, which the pixels here are of").arg(match.size.width()).arg(match.size.height());
    const auto percent = [](double share) { return QString::number(share * 100, 'f', share > 0.995 || share < 0.005 ? 1 : 0) + "%"; };
    QVector<const ObjectMatch *> sorted;
    for (const ObjectMatch &object : match.objects)
        sorted << &object;
    const auto rank = [](const ObjectMatch *object) {
        switch (object->verdict) {
        case ObjectMatch::Off: return 0;
        case ObjectMatch::Missing: return 1;
        case ObjectMatch::Doubtful: return 2;
        case ObjectMatch::Fits: return 3;
        case ObjectMatch::Little: return 4;
        case ObjectMatch::Hidden: return 5;
        case ObjectMatch::Outside: return 6;
        }
        return 7;
    };
    std::stable_sort(sorted.begin(), sorted.end(), [&](const ObjectMatch *a, const ObjectMatch *b) {
        return rank(a) != rank(b) ? rank(a) < rank(b) : a->verdict == ObjectMatch::Off && a->off > b->off;
    });
    if (match.shared >= 0)
        lines << QString("  the scene and what the picture shows share %1 of what they cover; %2 is only in the picture, %3 only in the scene")
                     .arg(percent(match.shared), percent(match.onlyPicture), percent(match.onlyScene));
    if (match.all.verdict == ObjectMatch::Off)
        if (const QString text = laidText(match.all.laid, 0); !text.isEmpty())
            lines << QString("  all of it together: %1, which is the camera's to mend").arg(text);
    QStringList little, hidden, outside;
    constexpr int longList = 40;
    int untold = 0;
    for (const ObjectMatch *object : std::as_const(sorted)) {
        const QString who = QString("%1 \"%2\"").arg(object->row).arg(object->name);
        switch (object->verdict) {
        case ObjectMatch::Little: little << who; continue;
        case ObjectMatch::Hidden: hidden << who; continue;
        case ObjectMatch::Outside: outside << who; continue;
        default: break;
        }
        if (!all && lines.size() >= longList) {
            ++untold;
            continue;
        }
        QString line = "  " + who + ": ";
        if (object->verdict == ObjectMatch::Missing) {
            line += QString("not found: %1 of its edges have one of the picture's near, and chance gives %2").arg(percent(object->found), percent(object->byChance));
        } else {
            const QString text = laidText(object->laid, object->unitsPerPixel);
            if (object->verdict == ObjectMatch::Fits)
                line += QString("fits, %1 px off").arg(object->off, 0, 'f', 1);
            else if (object->verdict == ObjectMatch::Doubtful)
                line += QString("may fit, %1 px off where it is found").arg(object->off, 0, 'f', 1);
            else
                line += text.isEmpty() ? QString("in place, but %1 px off in its form").arg(object->off, 0, 'f', 1) : "to lie on it: " + text;
            line += QString(!isWellFound(object->found, object->byChance) ? "; only %1 of its edges found" : "; %1 of its edges found").arg(percent(object->found));
            if (object->verdict == ObjectMatch::Off && !text.isEmpty() && object->left > near)
                line += QString("; its form still %1 px off then").arg(object->left, 0, 'f', 1);
            if (const QString missing = unsaid(object->laid); !missing.isEmpty())
                line += "; can't tell " + missing;
        }
        if (object->shadowEdges >= fewest) {
            if (object->shadowFound <= 0)
                line += "; its shadow isn't found";
            else if (const QString text = laidText(object->shadow, 0); object->shadowOff > near && !text.isEmpty())
                line += "; its shadow: " + text;
        }
        lines << line;
        if (object->shading.tells) {
            QStringList where;
            for (const Shading::Place &place : object->shading.places)
                where << QString("%1% too %2 at %3,%4").arg(std::abs(place.lighter) * 100, 0, 'f', 0).arg(place.lighter > 0 ? "light" : "dark").arg(place.at.x()).arg(place.at.y())
                             + (place.parts.isEmpty() ? QString() : " (" + place.parts.join(", ") + ")");
            lines << QString("    its form explains %1 of its light and dark").arg(percent(object->shading.told)) + (where.isEmpty() ? QString() : "; it is " + where.join(", "));
        }
    }
    if (untold)
        lines << QString("  and %1 more (--all lists each)").arg(untold);
    const auto rest = [&](const QString &what, const QStringList &who) {
        if (!who.isEmpty())
            lines << "  " + what + ": " + (who.size() > 12 ? who.mid(0, 11).join(", ") + QString(" and %1 more").arg(who.size() - 11) : who.join(", "));
    };
    rest("too little to go by", little);
    rest("hidden", hidden);
    rest("outside the picture", outside);
    return lines;
}

} // namespace Match
