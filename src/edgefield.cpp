#include "edgefield.h"

#include <QCryptographicHash>
#include <QHash>
#include <QMutex>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <list>
#include <mutex>
#include <unordered_map>

#include "parallel.h"

#ifdef OMABLEND_EMBREE
#include <embree4/rtcore.h>
#endif

namespace {
std::atomic<qint64> fieldsMade{0}, looksMade{0};

float eased(float from, float to, float x) {
    const float t = std::clamp((x - from) / (to - from), 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

QVector3D unit(const QVector3D &v) {
    const float size = std::sqrt(QVector3D::dotProduct(v, v));
    return size > 0 ? v / size : QVector3D();
}
} // namespace

qint64 EdgeField::made() { return fieldsMade; }
qint64 EdgeField::looks() { return looksMade; }

vary::Changing EdgeField::at(qsizetype triangle, vary::Changing second, vary::Changing third) const {
    using vary::Changing;
    if (triangle < 0 || triangle >= m_triangles)
        return {};
    Changing share[3] = {{1 - second.v - third.v, -second.s - third.s, -second.t - third.t}, second, third};
    const Cell *cell = &m_cells[size_t(triangle)];
    while (cell->halves) {
        const int from = int(cell->halves & 3), to = (from + 1) % 3, other = (from + 2) % 3;
        const Changing a = share[from], b = share[to], c = share[other];
        cell = &m_cells[cell->halves >> 2];
        // The half at the nearer end: its corners are that end, the middle and the
        // corner across, or the middle, the other end and that.
        if (a.v >= b.v) {
            share[0] = {a.v - b.v, a.s - b.s, a.t - b.t};
            share[1] = {2 * b.v, 2 * b.s, 2 * b.t};
        } else {
            ++cell;
            share[0] = {2 * a.v, 2 * a.s, 2 * a.t};
            share[1] = {b.v - a.v, b.s - a.s, b.t - a.t};
        }
        share[2] = c;
    }
    Changing made;
    for (size_t k = 0; k < 3; ++k)
        made.v += cell->value[k] * share[k].v, made.s += cell->value[k] * share[k].s, made.t += cell->value[k] * share[k].t;
    made.v = std::clamp(made.v, 0.0f, 1.0f);
    return made;
}

std::vector<EdgeField::Spot> EdgeField::spots(size_t most) const {
    // Each corner of a cell, as its shares of the triangle's second and third.
    struct Part {
        const Cell *cell;
        std::array<std::array<float, 2>, 3> at;
    };
    std::vector<Spot> all;
    std::vector<Part> open;
    for (qsizetype t = 0; t < m_triangles; ++t) {
        open.push_back({&m_cells[size_t(t)], {{{0, 0}, {1, 0}, {0, 1}}}});
        while (!open.empty()) {
            const Part part = open.back();
            open.pop_back();
            if (part.cell->halves) {
                const size_t from = part.cell->halves & 3, to = (from + 1) % 3, other = (from + 2) % 3;
                const std::array<float, 2> middle{(part.at[from][0] + part.at[to][0]) / 2, (part.at[from][1] + part.at[to][1]) / 2};
                const Cell *first = &m_cells[part.cell->halves >> 2];
                open.push_back({first, {part.at[from], middle, part.at[other]}});
                open.push_back({first + 1, {middle, part.at[to], part.at[other]}});
                continue;
            }
            const auto &value = part.cell->value;
            const size_t high = size_t(std::max_element(value.begin(), value.end()) - value.begin());
            if (value[high] < 0.5f)
                continue;
            Spot spot{t, 0, 0};
            for (size_t k = 0; k < 3; ++k)
                spot.second += part.at[k][0] * (k == high ? 0.9f : 0.05f), spot.third += part.at[k][1] * (k == high ? 0.9f : 0.05f);
            all.push_back(spot);
        }
    }
    if (all.size() <= most)
        return all;
    std::vector<Spot> some;
    for (size_t i = 0; i < most; ++i)
        some.push_back(all[i * all.size() / most]);
    return some;
}

#ifdef OMABLEND_EMBREE

namespace {
// So many ways to look from each place. They are spread as evenly over the half
// ball as so many can be, and lie alike at every place of a flat face, so that
// what little they miss is no speckle.
constexpr int ways = 128;

const std::array<QVector3D, ways> &spread() {
    static const std::array<QVector3D, ways> all = [] {
        std::array<QVector3D, ways> made;
        for (int i = 0; i < ways; ++i) {
            const double up = (i + 0.5) / ways, out = std::sqrt(1 - up * up), turn = i * 2.399963229728653 + 0.31;
            made[size_t(i)] = QVector3D(float(out * std::cos(turn)), float(out * std::sin(turn)), float(up));
        }
        return made;
    }();
    return all;
}

// How much something met counts by how far it is, as a share of the width. Nearly
// all of it counts whole, which makes an edge fall off evenly; the last of it eases
// out, or each way would come and go at once. So one looks a little farther than the
// width, by as much as has it fall along the straight line from 1 to 0 within 0.04.
constexpr float farther = 1.12f;
float nearness(float share) {
    const float two = share * share, four = two * two;
    return std::max(0.0f, 1 - four * four);
}

// How much a surface counts by how it is turned from the place, given as the cosine.
// Less than 10 degrees is the same surface, and 40 another. What is near counts as
// turned by up to three times as much: a narrow bevel turns by little at each of its
// steps, and a ball turns as little but over a longer way.
constexpr float leastTurn = 10, wholeTurn = 40, nearer = 3;
constexpr float sameTurn = 0.99830776f; // The cosine of a third of 10 degrees.
float turned(float cosine, float share) {
    if (cosine >= sameTurn)
        return 0;
    const float degrees = std::acos(std::max(-1.0f, cosine)) * 57.29578f;
    return eased(leastTurn, wholeTurn, degrees * std::clamp(1 / std::max(share, 1e-6f), 1.0f, nearer));
}
// The far side of a plate is turned right round, and that of a wedge isn't quite.
constexpr float farSide = -0.75f;
float turnedWithin(float cosine, float share) { return turned(cosine, share) * eased(-1, farSide, cosine); }

RTCDevice device() {
    static const std::shared_ptr<RTCDeviceTy> one{rtcNewDevice(nullptr), [](RTCDevice made) {
                                                      if (made)
                                                          rtcReleaseDevice(made);
                                                  }};
    return one.get();
}

QVector3D nearestOn(const QVector3D &a, const QVector3D &b, const QVector3D &c, const QVector3D &p) {
    const auto dot = [](const QVector3D &x, const QVector3D &y) { return QVector3D::dotProduct(x, y); };
    const QVector3D ab = b - a, ac = c - a, ap = p - a, bp = p - b, cp = p - c;
    const float d1 = dot(ab, ap), d2 = dot(ac, ap), d3 = dot(ab, bp), d4 = dot(ac, bp), d5 = dot(ab, cp), d6 = dot(ac, cp);
    if (d1 <= 0 && d2 <= 0)
        return a;
    if (d3 >= 0 && d4 <= d3)
        return b;
    if (d6 >= 0 && d5 <= d6)
        return c;
    const float vc = d1 * d4 - d3 * d2, vb = d5 * d2 - d1 * d6, va = d3 * d6 - d5 * d4;
    if (vc <= 0 && d1 >= 0 && d3 <= 0)
        return a + ab * (d1 - d3 > 0 ? d1 / (d1 - d3) : 0);
    if (vb <= 0 && d2 >= 0 && d6 <= 0)
        return a + ac * (d2 - d6 > 0 ? d2 / (d2 - d6) : 0);
    if (va <= 0 && d4 - d3 >= 0 && d5 - d6 >= 0)
        return b + (c - b) * (d4 - d3 + d5 - d6 > 0 ? (d4 - d3) / (d4 - d3 + d5 - d6) : 0);
    const float all = va + vb + vc;
    return all > 0 ? a + ab * (vb / all) + ac * (vc / all) : a;
}
} // namespace

class EdgeFieldMaker {
public:
    EdgeFieldMaker(const float *corners, qsizetype triangles, int stride, const QVector3D &scale, EdgeField::Kind kind, float width, EdgeField *field)
        : m_kind(kind), m_reach(width * farther), m_field(*field) {
        m_flip = scale.x() * scale.y() * scale.z() < 0 ? -1.0f : 1.0f;
        weld(corners, triangles, stride, scale);
        m_field.m_triangles = triangles;
        m_field.m_cells.resize(size_t(triangles));
        m_scene = device() ? rtcNewScene(device()) : nullptr;
        if (!m_scene || triangles == 0)
            return;
        RTCGeometry geometry = rtcNewGeometry(device(), RTC_GEOMETRY_TYPE_TRIANGLE);
        rtcSetSharedGeometryBuffer(geometry, RTC_BUFFER_TYPE_VERTEX, 0, RTC_FORMAT_FLOAT3, m_shape.data(), 0, sizeof(Corner), m_shape.size());
        rtcSetSharedGeometryBuffer(geometry, RTC_BUFFER_TYPE_INDEX, 0, RTC_FORMAT_UINT3, m_indices.data(), 0, 3 * sizeof(quint32), size_t(triangles));
        rtcCommitGeometry(geometry);
        rtcAttachGeometryByID(m_scene, geometry, 0);
        rtcReleaseGeometry(geometry);
        rtcSetSceneFlags(m_scene, RTC_SCENE_FLAG_ROBUST | RTC_SCENE_FLAG_FILTER_FUNCTION_IN_ARGUMENTS);
        rtcCommitScene(m_scene);
        divide();
    }
    ~EdgeFieldMaker() {
        if (m_scene)
            rtcReleaseScene(m_scene);
    }
    EdgeFieldMaker(const EdgeFieldMaker &) = delete;
    EdgeFieldMaker &operator=(const EdgeFieldMaker &) = delete;

private:
    // At the object's scale.
    struct Corner {
        QVector3D place, normal;
    };
    // A place to look round from.
    struct Node {
        QVector3D place, normal;
        // Which way its face lies from it. On an edge one looks from a hair's breadth
        // within the face: on the edge itself it is chance what is met.
        QVector3D inward;
        float hair = 0;
        float value = -1; // Not looked from yet.
    };
    // A cell that may still be halved.
    struct Open {
        quint32 cell;
        std::array<int, 3> nodes;
        int triangle;
        quint8 rim; // Which of its edges, by bits, lie along the triangle's own.
        std::array<quint8, 3> rimOf;
    };

    void weld(const float *corners, qsizetype triangles, int stride, const QVector3D &scale) {
        const auto over = [](float x, float by) { return by == 0 ? x : x / by; };
        const auto hashOf = [](const std::array<qint32, 6> &key) {
            quint64 hash = 1469598103934665603ull;
            for (const qint32 part : key)
                hash = (hash ^ quint32(part)) * 1099511628211ull, hash ^= hash >> 29;
            return hash;
        };
        struct Hash {
            decltype(hashOf) of;
            size_t operator()(const std::array<qint32, 6> &key) const { return size_t(of(key)); }
        };
        std::unordered_map<std::array<qint32, 6>, quint32, Hash> known(size_t(triangles), Hash{hashOf});
        m_indices.reserve(size_t(triangles) * 3);
        for (qsizetype i = 0; i < triangles * 3; ++i) {
            const float *from = corners + i * stride;
            const QVector3D place(from[0] * scale.x(), from[1] * scale.y(), from[2] * scale.z());
            const QVector3D normal = unit({over(from[3], scale.x()), over(from[4], scale.y()), over(from[5], scale.z())});
            std::array<qint32, 6> key;
            for (int k = 0; k < 3; ++k) {
                const float part = place[k] + 0.0f; // No -0, which is other bits.
                std::memcpy(&key[size_t(k)], &part, sizeof part);
                key[size_t(k + 3)] = qint32(std::lround(normal[k] * 2048));
            }
            const auto [found, added] = known.try_emplace(key, quint32(m_shape.size()));
            if (added)
                m_shape.push_back({place, normal});
            m_indices.push_back(found->second);
        }
        m_nodes.reserve(m_shape.size());
        for (const Corner &corner : m_shape)
            m_nodes.push_back({corner.place, corner.normal, {}, m_reach, -1});
        for (size_t t = 0; t < m_indices.size(); t += 3)
            for (size_t k = 0; k < 3; ++k) {
                Node &node = m_nodes[m_indices[t + k]];
                const QVector3D first = m_nodes[m_indices[t + (k + 1) % 3]].place - node.place, second = m_nodes[m_indices[t + (k + 2) % 3]].place - node.place;
                const QVector3D a = unit(first), b = unit(second);
                // All the ways into this corner, summed: round a place that lies within a
                // surface they come to nothing, however it is cut into triangles.
                const float half = std::sqrt(std::max(0.0f, (1 - QVector3D::dotProduct(a, b)) / 2));
                node.inward += unit(a + b) * (2 * half);
                node.hair = std::min({node.hair, first.length(), second.length()});
            }
        for (Node &node : m_nodes)
            node.inward = node.inward.length() > 0.5f ? unit(node.inward) : QVector3D();
    }

    const QVector3D &placeOf(int node) const { return m_nodes[size_t(node)].place; }

    // Halves cells until the number is as good as straight across each, and has
    // it at their corners.
    void divide() {
        // Cells above the first length are halved wherever there is something near, as
        // an edge could be missed between their corners; down to the second where the
        // number turns out to change unevenly. Triangles of the surface's own that are no
        // longer than the third lie close enough as they are: a dense mesh has many.
        const float coarse = m_reach * 0.75f, fine = m_reach / 16, dense = m_reach / 3;
        constexpr float loose = 0.03f;
        constexpr size_t most = 4'000'000;
        std::vector<EdgeField::Cell> &cells = m_field.m_cells;
        std::vector<Open> open(cells.size());
        for (size_t t = 0; t < cells.size(); ++t)
            open[t] = {quint32(t), {int(m_indices[3 * t]), int(m_indices[3 * t + 1]), int(m_indices[3 * t + 2])}, int(t), 7, {0, 1, 2}};
        enum What : quint8 { Halve, Nothing, Look };
        struct Plan {
            What what;
            quint8 edge;
            float length;
            std::array<int, 3> middles;
        };
        std::vector<Plan> plans;
        std::vector<int> wanted;
        while (!open.empty()) {
            plans.assign(open.size(), {});
            const bool full = cells.size() + 2 * open.size() > most + size_t(m_field.m_triangles);
            std::atomic<bool> left{false};
            inRuns(qsizetype(open.size()), 512, [&](qsizetype begin, qsizetype end, int) {
                for (size_t i = size_t(begin); i < size_t(end); ++i) {
                    Plan &plan = plans[i];
                    plan.middles = {-1, -1, -1};
                    for (quint8 e = 0; e < 3; ++e)
                        if (const float length = (placeOf(open[i].nodes[e]) - placeOf(open[i].nodes[(e + 1) % 3])).length(); length > plan.length)
                            plan.length = length, plan.edge = e;
                    plan.what = plan.length <= coarse ? Look : !isNear(open[i].nodes) ? Nothing : full ? Nothing : Halve;
                    if (full && plan.what == Nothing && plan.length > coarse && isNear(open[i].nodes))
                        left = true;
                }
            });
            m_field.m_coarse = m_field.m_coarse || left;
            wanted.clear();
            const auto want = [&](int node) {
                if (float &value = m_nodes[size_t(node)].value; value == -1)
                    value = -2, wanted.push_back(node);
            };
            for (size_t i = 0; i < open.size(); ++i) {
                if (plans[i].what != Look)
                    continue;
                for (const int node : open[i].nodes)
                    want(node);
                const bool own = open[i].cell < quint32(m_field.m_triangles);
                if (plans[i].length > (own ? dense : fine) && !full)
                    for (size_t edge = 0; edge < 3; ++edge)
                        want(plans[i].middles[edge] = middleOf(open[i], edge));
            }
            lookFrom(wanted);
            std::vector<Open> next;
            for (size_t i = 0; i < open.size(); ++i) {
                const Open &one = open[i];
                const size_t from = plans[i].edge, to = (from + 1) % 3, other = (from + 2) % 3;
                if (plans[i].what == Nothing)
                    continue;
                if (plans[i].what == Look) {
                    std::array<float, 3> value;
                    for (size_t k = 0; k < 3; ++k)
                        value[k] = m_nodes[size_t(one.nodes[k])].value;
                    cells[one.cell].value = value;
                    bool even = true;
                    for (size_t k = 0; k < 3 && plans[i].middles[k] >= 0; ++k)
                        even = even && std::abs(m_nodes[size_t(plans[i].middles[k])].value - (value[k] + value[(k + 1) % 3]) / 2) <= loose;
                    if (even)
                        continue;
                }
                const int middle = middleOf(one, from);
                const quint32 half = quint32(cells.size());
                cells[one.cell].halves = half * 4 + quint32(from);
                cells.resize(cells.size() + 2);
                // The edge that is halved and the one that stays whole are where they were; the
                // cut between the halves is within the triangle.
                const auto bit = [&](size_t edge, int at) { return quint8((one.rim >> edge & 1) << at); };
                next.push_back({half, {one.nodes[from], middle, one.nodes[other]}, one.triangle, quint8(bit(from, 0) | bit(other, 2)), {one.rimOf[from], 0, one.rimOf[other]}});
                next.push_back({half + 1, {middle, one.nodes[to], one.nodes[other]}, one.triangle, quint8(bit(from, 0) | bit(to, 1)), {one.rimOf[from], one.rimOf[to], 0}});
            }
            open = std::move(next);
        }
    }

    void lookFrom(const std::vector<int> &wanted) {
        // Where many places lie together, as on a scan, one looks from some of them, a
        // fourteenth of the way apart, and the others have what those near them have that
        // face as they do. Those on an edge are always looked from.
        const float apart = m_reach / 14;
        const auto cellOf = [&](const QVector3D &place, int x = 0, int y = 0, int z = 0) {
            const auto along = [&](float at, int by) { return quint64(qint64(std::floor(at / apart)) + by) & 0x1fffff; };
            return along(place.x(), x) << 42 | along(place.y(), y) << 21 | along(place.z(), z);
        };
        std::unordered_map<quint64, std::vector<int>> chosen;
        std::vector<int> looked, others;
        for (const int number : wanted) {
            const Node &node = m_nodes[size_t(number)];
            std::vector<int> &here = chosen[cellOf(node.place)];
            const bool has = std::any_of(here.begin(), here.end(), [&](int other) { return QVector3D::dotProduct(m_nodes[size_t(other)].normal, node.normal) > 0.97f; });
            if (has && node.inward.isNull()) {
                others.push_back(number);
                continue;
            }
            here.push_back(number);
            looked.push_back(number);
        }
        if (looked.size() * 3 > wanted.size())
            looked = wanted, others.clear();
        inRuns(qsizetype(looked.size()), 32, [&](qsizetype begin, qsizetype end, int) {
            for (qsizetype i = begin; i < end; ++i)
                lookFrom(&m_nodes[size_t(looked[size_t(i)])]);
        });
        looksMade += qint64(looked.size());
        inRuns(qsizetype(others.size()), 256, [&](qsizetype begin, qsizetype end, int) {
            for (qsizetype i = begin; i < end; ++i) {
                Node &node = m_nodes[size_t(others[size_t(i)])];
                float sum = 0, all = 0;
                for (int x = -1; x <= 1; ++x)
                    for (int y = -1; y <= 1; ++y)
                        for (int z = -1; z <= 1; ++z)
                            if (const auto found = chosen.find(cellOf(node.place, x, y, z)); found != chosen.end())
                                for (const int number : found->second) {
                                    const Node &other = m_nodes[size_t(number)];
                                    // The farthest within one's own cell is 1.74 of its side away.
                                    const float near = 2 * apart - (other.place - node.place).length(), alike = QVector3D::dotProduct(other.normal, node.normal) - 0.94f;
                                    if (near > 0 && alike > 0)
                                        sum += near * alike * other.value, all += near * alike;
                                }
                node.value = all > 0 ? sum / all : 0;
            }
        });
    }

    // The place halfway along a cell's edge, which the cell beside it has too.
    int middleOf(const Open &open, size_t edge) {
        const int a = open.nodes[edge], b = open.nodes[(edge + 1) % 3];
        const quint64 key = quint64(quint32(std::min(a, b))) << 32 | quint32(std::max(a, b));
        const auto [found, added] = m_middles.try_emplace(key, int(m_nodes.size()));
        if (added) {
            const Node &one = m_nodes[size_t(a)], &two = m_nodes[size_t(b)];
            m_nodes.push_back({(one.place + two.place) / 2, unit(one.normal + two.normal), {}, (one.place - two.place).length(), -1});
        }
        if (open.rim >> edge & 1) {
            // Square to the triangle's own edge, into it: from both sides of a seam that
            // comes to nothing.
            const size_t t = size_t(open.triangle) * 3, k = open.rimOf[edge];
            const QVector3D from = m_shape[m_indices[t + k]].place, along = unit(m_shape[m_indices[t + (k + 1) % 3]].place - from);
            const QVector3D across = m_shape[m_indices[t + (k + 2) % 3]].place - from;
            QVector3D &inward = m_nodes[size_t(found->second)].inward;
            inward += unit(across - along * QVector3D::dotProduct(across, along));
            if (inward.length() < 0.5f)
                inward = {};
        }
        return found->second;
    }

    // Whether there is anything so near a cell that it may count.
    struct Query {
        const EdgeFieldMaker *maker;
        std::array<Corner, 3> cell;
        QVector3D middle;
        float reach, slack;
        bool found = false;
    };
    bool isNear(const std::array<int, 3> &nodes) const {
        Query query{this, {}, {}, 0, 0};
        for (size_t k = 0; k < 3; ++k) {
            const Node &node = m_nodes[size_t(nodes[k])];
            query.cell[k] = {node.place, node.normal};
            query.middle += node.place / 3;
        }
        float radius = 0;
        for (const Corner &corner : query.cell)
            radius = std::max(radius, (corner.place - query.middle).length());
        query.reach = radius + m_reach;
        query.slack = 1e-5f * (query.reach + query.middle.length());
        RTCPointQuery point;
        point.x = query.middle.x(), point.y = query.middle.y(), point.z = query.middle.z();
        point.time = 0, point.radius = query.reach;
        RTCPointQueryContext context;
        rtcInitPointQueryContext(&context);
        rtcPointQuery(m_scene, &point, &context, &EdgeFieldMaker::passes, &query);
        return query.found;
    }
    static bool passes(RTCPointQueryFunctionArguments *args) {
        Query &query = *static_cast<Query *>(args->userPtr);
        const EdgeFieldMaker &maker = *query.maker;
        const quint32 *index = &maker.m_indices[3 * size_t(args->primID)];
        const Corner *other[3] = {&maker.m_shape[index[0]], &maker.m_shape[index[1]], &maker.m_shape[index[2]]};
        // What lies to the other side of the surface can't be met, nor does what
        // is turned the same way or right round count.
        bool counts = false, beyond = false;
        for (const Corner &corner : query.cell)
            for (const Corner *there : other) {
                const float cosine = QVector3D::dotProduct(corner.normal, there->normal);
                counts = counts || (cosine < sameTurn && (maker.m_kind == EdgeField::Hollow || cosine > -0.9999f));
                const float above = QVector3D::dotProduct(corner.normal, there->place - corner.place);
                beyond = beyond || (maker.m_kind == EdgeField::Hollow ? above > query.slack : above < -query.slack);
            }
        if (!counts || !beyond || (nearestOn(other[0]->place, other[1]->place, other[2]->place, query.middle) - query.middle).length() > query.reach)
            return false;
        query.found = true;
        args->query->radius = 0;
        return true;
    }

    // What one look along a way finds.
    struct Look {
        RTCRayQueryContext context;
        const EdgeFieldMaker *maker;
        QVector3D normal;
        float sum;
    };
    static void meets(const RTCFilterFunctionNArguments *args) {
        Look &look = *reinterpret_cast<Look *>(args->context);
        const EdgeFieldMaker &maker = *look.maker;
        const auto *ray = reinterpret_cast<const RTCRay *>(args->ray);
        const auto *hit = reinterpret_cast<const RTCHit *>(args->hit);
        const quint32 *index = &maker.m_indices[3 * size_t(hit->primID)];
        const Corner &a = maker.m_shape[index[0]], &b = maker.m_shape[index[1]], &c = maker.m_shape[index[2]];
        const QVector3D normal = unit(a.normal * (1 - hit->u - hit->v) + b.normal * hit->u + c.normal * hit->v);
        const QVector3D facing = QVector3D::crossProduct(b.place - a.place, c.place - a.place) * maker.m_flip;
        const bool out = QVector3D::dotProduct(facing, {ray->dir_x, ray->dir_y, ray->dir_z}) > 0;
        const float cosine = QVector3D::dotProduct(look.normal, normal), share = ray->tfar / maker.m_reach, close = nearness(share);
        if (maker.m_kind == EdgeField::Edge) {
            // Every one is passed, in no order. Where one goes in again that is taken off,
            // so two blocks side by side in one mesh have no edge between them.
            look.sum += (out ? close : -close) * turnedWithin(cosine, share);
            args->valid[0] = 0;
            return;
        }
        // The nearest shuts out the rest, but for the surface one stands on. Where that is
        // drawn rounder than it is, a way out by how it faces may lead into the object
        // instead, and that is met from within: no hollow.
        const float counts = out ? 0 : turned(cosine, share);
        if (counts <= 0 && (!out || share < 1e-3f))
            args->valid[0] = 0;
        else
            look.sum = close * counts;
    }
    void lookFrom(Node *node) const {
        const QVector3D n = node->normal;
        // Two ways square to it and each other, which turn evenly as it does.
        const float sign = std::copysign(1.0f, n.z()), a = -1 / (sign + n.z()), b = n.x() * n.y() * a;
        const QVector3D first(1 + sign * n.x() * n.x() * a, sign * b, -sign * n.x()), second(b, sign + n.y() * n.y() * a, -n.y());
        const QVector3D from = node->place + node->inward * std::min(1e-3f * m_reach, 0.1f * node->hair);
        const float side = m_kind == EdgeField::Edge ? -1 : 1;
        float sum = 0;
        // A quarter of the ways first, every fourth, which are spread as evenly: most places
        // of most surfaces have nothing near, and then that is enough.
        constexpr int apart = 4;
        for (int i = 0; i < ways; ++i) {
            if (i == ways / apart && sum == 0)
                break;
            const QVector3D &way = spread()[size_t(i % (ways / apart) * apart + i / (ways / apart))];
            const QVector3D along = first * way.x() + second * way.y() + n * (side * way.z());
            RTCRayHit ray;
            ray.ray.org_x = from.x(), ray.ray.org_y = from.y(), ray.ray.org_z = from.z();
            ray.ray.dir_x = along.x(), ray.ray.dir_y = along.y(), ray.ray.dir_z = along.z();
            ray.ray.tnear = 0, ray.ray.tfar = m_reach;
            ray.ray.time = 0, ray.ray.mask = ~0u, ray.ray.id = 0, ray.ray.flags = 0;
            ray.hit.geomID = ray.hit.instID[0] = RTC_INVALID_GEOMETRY_ID;
            Look look;
            rtcInitRayQueryContext(&look.context);
            look.maker = this, look.normal = n, look.sum = 0;
            RTCIntersectArguments arguments;
            rtcInitIntersectArguments(&arguments);
            arguments.context = &look.context;
            arguments.filter = &EdgeFieldMaker::meets;
            arguments.flags = RTC_RAY_QUERY_FLAG_INVOKE_ARGUMENT_FILTER;
            rtcIntersect1(m_scene, &ray, &arguments);
            sum += std::clamp(look.sum, 0.0f, 1.0f);
        }
        node->value = std::min(1.0f, 2 * sum / ways);
    }

    const EdgeField::Kind m_kind;
    const float m_reach;
    EdgeField &m_field;
    float m_flip = 1;
    std::vector<Corner> m_shape;
    std::vector<quint32> m_indices;
    std::vector<Node> m_nodes;
    std::unordered_map<quint64, int> m_middles;
    RTCScene m_scene = nullptr;
};
#endif

std::shared_ptr<const EdgeField> EdgeField::of(const float *corners, qsizetype triangles, int stride, const QVector3D &exact, Kind kind, float width) {
    // Copies that are each a little larger or smaller needn't each be looked at: to
    // the nearest sixteenth of a doubling, which is 2 in a hundred.
    const auto stepped = [](float by) { return by == 0 || !std::isfinite(by) ? 0 : std::copysign(float(std::exp2(std::round(std::log2(std::abs(by)) * 16) / 16)), by); };
    const QVector3D scale(stepped(exact.x()), stepped(exact.y()), stepped(exact.z()));
    QCryptographicHash hash(QCryptographicHash::Sha1);
    std::vector<float> row;
    for (qsizetype i = 0; i < triangles * 3; ++i) {
        row.insert(row.end(), corners + i * stride, corners + i * stride + 6);
        if (row.size() >= 6144 || i + 1 == triangles * 3)
            hash.addData(QByteArrayView(reinterpret_cast<const char *>(row.data()), qsizetype(row.size() * sizeof(float)))), row.clear();
    }
    const float rest[5] = {scale.x(), scale.y(), scale.z(), float(kind), width};
    hash.addData(QByteArrayView(reinterpret_cast<const char *>(rest), sizeof rest));
    const QByteArray key = hash.result();

    // The latest are kept, as far as they have room. Who asks for one that is being
    // worked out waits for it.
    struct Kept {
        std::once_flag once;
        std::shared_ptr<const EdgeField> field;
    };
    constexpr qint64 room = 192ll << 20;
    static QMutex mutex;
    static QHash<QByteArray, std::shared_ptr<Kept>> kept;
    static std::list<QByteArray> latest;
    std::shared_ptr<Kept> mine;
    {
        const QMutexLocker locker(&mutex);
        std::shared_ptr<Kept> &there = kept[key];
        if (!there)
            there = std::make_shared<Kept>();
        else
            latest.remove(key);
        latest.push_back(key);
        mine = there;
    }
    std::call_once(mine->once, [&] {
        auto field = std::make_shared<EdgeField>();
#ifdef OMABLEND_EMBREE
        EdgeFieldMaker(corners, triangles, stride, scale, kind, width, field.get());
#else
        field->m_triangles = triangles;
        field->m_cells.resize(size_t(triangles));
#endif
        field->m_cells.shrink_to_fit();
        ++fieldsMade;
        const QMutexLocker locker(&mutex);
        mine->field = field;
        qint64 all = 0;
        for (auto it = latest.end(); it != latest.begin();) {
            --it;
            const std::shared_ptr<const EdgeField> &one = kept.value(*it)->field;
            if (one && (all += one->bytes()) > room && *it != key) {
                kept.remove(*it);
                it = latest.erase(it);
            }
        }
    });
    return mine->field;
}
