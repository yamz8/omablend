#include "stepfit.h"

#include <algorithm>
#include <cmath>
#include <limits>

using V = QVector3D;

namespace {
V level(const V &v) { return {v.x(), 0, v.z()}; }
// Turned about Y, by radians.
V bent(const V &v, double by) { return QQuaternion::fromAxisAndAngle(0, 1, 0, float(by * 180 / M_PI)).rotatedVector(v); }
} // namespace

StepWay::StepWay(const std::vector<V> &places, int cycle) {
    const int frames = int(places.size());
    if (frames == 0)
        return;
    // Fewer to each side near the ends, so that those stay where they are.
    for (int f = 0; f < frames; ++f) {
        const int reach = std::min({cycle / 2, f, frames - 1 - f});
        V sum;
        for (int g = f - reach; g <= f + reach; ++g)
            sum += level(places[size_t(g)]);
        m_places.push_back(sum / float(2 * reach + 1));
    }
    const V whole = m_places.back() - m_places.front(), ahead = whole.normalized();
    double off = 0;
    for (const V &place : m_places) {
        const V from = place - m_places.front();
        off = std::max(off, double((from - ahead * V::dotProduct(from, ahead)).length()));
    }
    // One that is as good as straight is taken to be, so that all that is moved along it
    // goes exactly the same way.
    m_straight = off < 0.02 * double(whole.length());
    m_along.push_back(0);
    for (int f = 1; f < frames; ++f) {
        const V step = m_places[size_t(f)] - m_places[size_t(f - 1)];
        m_along.push_back(m_along.back() + (m_straight ? std::max(0.0, double(V::dotProduct(step, ahead))) : double(step.length())));
    }
    m_begins = m_ends = ahead;
    if (m_straight || length() <= 0)
        return;
    // Before and after it, it goes on bending as it does there: who walks round a post and
    // takes longer steps goes farther round it, and not off at the end.
    const double some = 0.1 * length();
    const auto bend = [&](const V &from, const V &to) { return double(std::atan2(from.z() * to.x() - from.x() * to.z(), V::dotProduct(from, to))) / some; };
    const auto chord = [&](double from) { return placeAt(from + some) - placeAt(from); };
    m_bendsFirst = bend(chord(0), chord(some)), m_bendsLast = bend(chord(length() - 2 * some), chord(length() - some));
    m_begins = bent(chord(0).normalized(), -m_bendsFirst * some / 2), m_ends = bent(chord(length() - some).normalized(), m_bendsLast * some / 2);
}

V StepWay::placeAt(double along) const {
    if (m_places.empty())
        return {};
    if (m_straight)
        return m_places.front() + m_begins * float(along);
    // Along an arc, by its chord.
    const auto beyond = [](const V &from, const V &ahead, double bends, double by) {
        const double half = bends * by / 2;
        return from + bent(ahead, half) * float(by * (std::abs(half) < 1e-6 ? 1 : std::sin(half) / half));
    };
    if (along <= 0)
        return beyond(m_places.front(), m_begins, m_bendsFirst, along);
    if (along >= length())
        return beyond(m_places.back(), m_ends, m_bendsLast, along - length());
    const size_t after = size_t(std::lower_bound(m_along.cbegin(), m_along.cend(), along) - m_along.cbegin());
    const double from = m_along[after - 1], to = m_along[after];
    return m_places[after - 1] + (m_places[after] - m_places[after - 1]) * float((along - from) / std::max(1e-12, to - from));
}

V StepWay::headingAt(double along) const {
    const double some = 0.03 * length();
    return (placeAt(along + some) - placeAt(along - some)).normalized();
}

StepMove StepWay::between(double from, double to) const {
    StepMove move{placeAt(from), placeAt(to), {}, false};
    if (m_straight || length() <= 0 || from == to)
        return move;
    move.turn = QQuaternion::rotationTo(headingAt(from), headingAt(to));
    move.turns = true;
    return move;
}

double StepWay::nearest(const V &place, size_t frame, double reach) const {
    if (m_straight)
        return double(V::dotProduct(level(place) - m_places.front(), m_begins));
    double best = std::numeric_limits<double>::infinity(), found = m_along[frame];
    const auto look = [&](double from, double to) {
        const V a = placeAt(from), side = placeAt(to) - a;
        const float square = side.lengthSquared();
        const float t = square > 0 ? std::clamp(V::dotProduct(level(place) - a, side) / square, 0.0f, 1.0f) : 0;
        if (const double off = double((level(place) - a - side * t).length()); off < best)
            best = off, found = from + (to - from) * double(t);
    };
    const double low = m_along[frame] - reach, high = m_along[frame] + reach;
    // In pieces, as it may bend there.
    for (int i = 0; low < 0 && i < 8; ++i)
        look(low * (i + 1) / 8, low * i / 8);
    for (size_t f = 1; f < m_along.size(); ++f)
        if (m_along[f] > m_along[f - 1] && m_along[f] >= low && m_along[f - 1] <= high)
            look(m_along[f - 1], m_along[f]);
    for (int i = 0; high > length() && i < 8; ++i)
        look(length() + (high - length()) * i / 8, length() + (high - length()) * (i + 1) / 8);
    return found;
}

std::vector<double> fitSteps(const std::vector<StepAsk> &steps, double most, double cell, const std::function<double(size_t, double)> &wrong) {
    // One way to have come to a place: how bad all of it is, and from which of the ways to
    // the step before.
    struct Way {
        int cell = 0, before = -1;
        double cost = 0;
    };
    // The cheapest are enough, as those far off are hardly ever come back from.
    constexpr size_t kept = 400;
    std::vector<std::vector<Way>> ways;
    for (size_t i = 0; i < steps.size(); ++i) {
        const StepAsk &step = steps[i];
        std::vector<Way> next;
        if (step.fixed || i == 0) {
            next.push_back({0, -1, 0});
            for (size_t w = 0; i > 0 && w < ways.back().size(); ++w)
                if (next[0].before < 0 || ways.back()[w].cost < next[0].cost)
                    next[0] = {0, int(w), ways.back()[w].cost};
        } else {
            const int reach = step.together ? 0 : int(std::floor(most * step.length / cell + 1e-6));
            const auto [low, high] = std::minmax_element(ways.back().cbegin(), ways.back().cend(), [](const Way &a, const Way &b) { return a.cell < b.cell; });
            const int from = low->cell - reach, to = high->cell + reach;
            next.assign(size_t(to - from) + 1, {0, -1, std::numeric_limits<double>::infinity()});
            for (size_t w = 0; w < ways.back().size(); ++w)
                for (int change = -reach; change <= reach; ++change) {
                    const Way &before = ways.back()[w];
                    const double share = reach == 0 ? 0 : change * cell / step.length, cost = before.cost + share * share;
                    if (Way &one = next[size_t(before.cell + change - from)]; cost < one.cost)
                        one = {before.cell + change, int(w), cost};
                }
            next.erase(std::remove_if(next.begin(), next.end(), [](const Way &way) { return way.before < 0; }), next.end());
            // It would rather be where it was, but no more so the further it is off.
            const double length = std::max(step.length, cell);
            for (Way &way : next) {
                const double off = std::abs(way.cell * cell / length);
                way.cost += 0.02 * (off < 1 ? off * off : 2 * off - 1);
            }
        }
        std::sort(next.begin(), next.end(), [](const Way &a, const Way &b) { return a.cost != b.cost ? a.cost < b.cost : a.cell < b.cell; });
        std::vector<Way> &good = ways.emplace_back();
        size_t standing = 0;
        for (Way way : next) {
            if (standing >= kept || good.size() >= 3 * kept)
                break;
            const double here = wrong(i, way.cell * cell);
            standing += here < 1;
            way.cost += here < 1 ? here : 1000 * here;
            good.push_back(way);
        }
    }
    std::vector<double> by(steps.size(), 0);
    if (steps.empty())
        return by;
    int at = int(std::min_element(ways.back().cbegin(), ways.back().cend(), [](const Way &a, const Way &b) { return a.cost < b.cost; }) - ways.back().cbegin());
    for (size_t i = steps.size(); i-- > 0;) {
        const Way &way = ways[i][size_t(at)];
        by[i] = way.cell * cell;
        at = way.before;
    }
    return by;
}
