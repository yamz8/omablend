#include "attributes.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>

namespace {
const QStringList onNames{"point", "edge", "face", "corner"};
const QStringList typeNames{"number", "whole", "flag", "vector2", "vector3", "color"};

// Where each face's corners begin when all are numbered one after another.
std::vector<int> cornerStarts(const PolyMesh &mesh) {
    std::vector<int> starts{0};
    starts.reserve(size_t(mesh.faces.size()) + 1);
    for (const Face face : mesh.faces)
        starts.push_back(starts.back() + int(face.size()));
    return starts;
}

// One value being put together from several.
class Mixture {
public:
    explicit Mixture(const Attribute &from) : m_from(from) {}
    void add(qsizetype index, float weight) {
        const float *value = m_from.values.constData() + index * m_from.width();
        if (!m_from.blends()) {
            // The one that counts for most, the first of equals.
            if (weight > m_most) {
                m_most = weight;
                m_sum[0] = value[0];
            }
            return;
        }
        for (int i = 0; i < m_from.width(); ++i)
            m_sum[size_t(i)] += value[i] * weight;
    }
    void put(float *to) const { std::copy_n(m_sum.begin(), m_from.width(), to); }

private:
    const Attribute &m_from;
    std::array<float, 4> m_sum{};
    float m_most = -std::numeric_limits<float>::infinity();
};
} // namespace

QString attributeOnName(AttributeOn on) { return onNames.at(int(on)); }
bool attributeOnFromName(const QString &name, AttributeOn *on) {
    const qsizetype at = onNames.indexOf(name);
    if (at >= 0)
        *on = AttributeOn(at);
    return at >= 0;
}
QString attributeTypeName(AttributeType type) { return typeNames.at(int(type)); }
bool attributeTypeFromName(const QString &name, AttributeType *type) {
    const qsizetype at = typeNames.indexOf(name);
    if (at >= 0)
        *type = AttributeType(at);
    return at >= 0;
}

qsizetype countOn(const PolyMesh &mesh, AttributeOn on) {
    switch (on) {
    case AttributeOn::Point: return mesh.vertices.size();
    case AttributeOn::Edge: return meshEdges(mesh).size();
    case AttributeOn::Face: return mesh.faces.size();
    case AttributeOn::Corner: return mesh.faces.cornerCount();
    }
    return 0;
}

bool attributesFit(const PolyMesh &mesh) {
    for (qsizetype i = 0; i < mesh.attributes.size(); ++i) {
        const Attribute &attribute = mesh.attributes[i];
        if (attribute.name.isEmpty() || attribute.values.size() != countOn(mesh, attribute.on) * attribute.width()
            || !std::all_of(attribute.values.cbegin(), attribute.values.cend(), [](float value) { return std::isfinite(value); }))
            return false;
        for (qsizetype j = 0; j < i; ++j)
            if (mesh.attributes[j].name == attribute.name)
                return false;
    }
    return true;
}

const Attribute *attributeNamed(const PolyMesh &mesh, const QString &name) {
    for (const Attribute &attribute : mesh.attributes)
        if (attribute.name == name)
            return &attribute;
    return nullptr;
}

qsizetype edgeNumber(const QVector<MeshEdge> &edges, const MeshEdge &edge) {
    const auto at = std::lower_bound(edges.cbegin(), edges.cend(), edge, [](const MeshEdge &x, const MeshEdge &y) {
        return x.a != y.a ? x.a < y.a : x.b < y.b;
    });
    return at != edges.cend() && *at == edge ? at - edges.cbegin() : -1;
}

PolyMesh withoutAttributes(const PolyMesh &mesh) {
    PolyMesh bare = mesh;
    bare.attributes.clear();
    return bare;
}

PolyMesh turnedOver(const PolyMesh &mesh) {
    PolyMesh out = mesh;
    out.faces.turnOver();
    carry(mesh, &out, Origins::same(mesh));
    return out;
}

Origins Origins::same(const PolyMesh &mesh) {
    Origins origins;
    if (mesh.attributes.isEmpty() && mesh.shapes.isEmpty())
        return origins;
    for (int v = 0; v < mesh.vertices.size(); ++v)
        origins.addVertex(v);
    origins.m_faces.resize(size_t(mesh.faces.size()));
    std::iota(origins.m_faces.begin(), origins.m_faces.end(), 0);
    return origins;
}

void Origins::addVertex(int vertex) {
    m_shares.push_back({vertex, 1});
    m_firstAt.push_back(int(m_shares.size()));
}

void Origins::addAmong(const int *begin, const int *end) {
    for (const int *vertex = begin; vertex != end; ++vertex)
        m_shares.push_back({*vertex, 1.0f / float(end - begin)});
    m_firstAt.push_back(int(m_shares.size()));
}

void Origins::addVertexShared(std::initializer_list<Share> shares) {
    m_shares.insert(m_shares.end(), shares.begin(), shares.end());
    m_firstAt.push_back(int(m_shares.size()));
}

void carry(const PolyMesh &before, PolyMesh *after, const Origins &origins) {
    if (!before.shapes.isEmpty()) {
        carry(withShapesLent(before), after, origins);
        takeShapesBack(after);
        return;
    }
    after->attributes.clear();
    after->shapes.clear();
    if (before.attributes.isEmpty())
        return;
    Q_ASSERT(origins.vertexCount() == after->vertices.size() && origins.faceCount() == after->faces.size());
    const std::vector<int> startsBefore = cornerStarts(before), startsAfter = cornerStarts(*after);
    for (const Attribute &old : before.attributes) {
        Attribute now{old.name, old.on, old.type, {}};
        const int width = old.width();
        now.values.fill(0, countOn(*after, old.on) * width);
        float *values = now.values.data();
        switch (old.on) {
        case AttributeOn::Point:
            for (int v = 0; v < after->vertices.size(); ++v) {
                Mixture blend(old);
                for (auto share = origins.sharesBegin(v); share != origins.sharesEnd(v); ++share)
                    blend.add(share->vertex, share->weight);
                blend.put(values + qsizetype(v) * width);
            }
            break;
        case AttributeOn::Face:
            for (int f = 0; f < after->faces.size(); ++f)
                if (origins.faceFrom(f) >= 0)
                    std::copy_n(old.values.constData() + qsizetype(origins.faceFrom(f)) * width, width, values + qsizetype(f) * width);
            break;
        case AttributeOn::Corner:
            for (int f = 0; f < after->faces.size(); ++f) {
                if (origins.faceFrom(f) < 0)
                    continue;
                const Face face = std::as_const(after->faces)[f], from = before.faces[origins.faceFrom(f)];
                const int first = startsBefore[size_t(origins.faceFrom(f))];
                for (qsizetype c = 0; c < face.size(); ++c) {
                    Mixture blend(old);
                    for (auto share = origins.sharesBegin(face[c]); share != origins.sharesEnd(face[c]); ++share) {
                        const qsizetype corner = from.indexOf(share->vertex);
                        if (corner >= 0)
                            blend.add(first + corner, share->weight);
                    }
                    blend.put(values + (startsAfter[size_t(f)] + c) * width);
                }
            }
            break;
        case AttributeOn::Edge: {
            const QVector<MeshEdge> edgesBefore = meshEdges(before), edgesAfter = meshEdges(*after);
            for (qsizetype e = 0; e < edgesAfter.size(); ++e) {
                // An edge, or a piece of one, has both its ends made from
                // the same two vertices and nothing else.
                std::array<int, 2> ends{-1, -1};
                bool along = true;
                for (int end : {edgesAfter[e].a, edgesAfter[e].b}) {
                    for (auto share = origins.sharesBegin(end); share != origins.sharesEnd(end); ++share) {
                        if (ends[0] < 0 || ends[0] == share->vertex)
                            ends[0] = share->vertex;
                        else if (ends[1] < 0 || ends[1] == share->vertex)
                            ends[1] = share->vertex;
                        else
                            along = false;
                    }
                }
                const qsizetype was = along && ends[1] >= 0 ? edgeNumber(edgesBefore, makeEdge(ends[0], ends[1])) : -1;
                if (was >= 0)
                    std::copy_n(old.values.constData() + was * width, width, values + e * width);
            }
            break;
        }
        }
        after->attributes << now;
    }
}

namespace {
// The triangles of several meshes, to find the one nearest a point.
class Surface {
public:
    struct Triangle {
        int mesh, face;
        std::array<int, 3> corners; // Which of the face's.
        std::array<QVector3D, 3> at;
        QVector3D normal;
    };

    explicit Surface(const QVector<const PolyMesh *> &meshes) {
        for (int m = 0; m < meshes.size(); ++m) {
            const PolyMesh &mesh = *meshes[m];
            m_firstOf.push_back({});
            for (int f = 0; f < mesh.faces.size(); ++f) {
                m_firstOf.back().push_back(int(m_triangles.size()));
                const Face face = mesh.faces[f];
                for (const auto &cut : faceTriangles(mesh, f)) {
                    Triangle triangle{m, f, {}, {}, faceNormal(mesh, f)};
                    for (size_t k = 0; k < 3; ++k) {
                        triangle.corners[k] = int(face.indexOf(cut[k]));
                        triangle.at[k] = mesh.vertices[cut[k]];
                    }
                    m_triangles.push_back(triangle);
                }
            }
            m_firstOf.back().push_back(int(m_triangles.size()));
            for (const QVector3D &v : mesh.vertices)
                m_extent = std::max({m_extent, std::abs(v.x()), std::abs(v.y()), std::abs(v.z())});
        }
        m_order.resize(m_triangles.size());
        std::iota(m_order.begin(), m_order.end(), 0);
        if (!m_order.empty())
            build(0, int(m_order.size()));
    }

    float extent() const { return m_extent; }
    const Triangle &triangle(int index) const { return m_triangles[size_t(index)]; }

    // The nearest triangle to a point; of several as near, the one that lies
    // most like a surface with this normal. Either way up will do, since what
    // is cut away with a solid leaves that solid's surface turned over.
    int nearest(const QVector3D &point, const QVector3D &normal, float *distance) const {
        int best = -1;
        float least = std::numeric_limits<float>::infinity();
        if (!m_nodes.empty())
            search(0, point, normal, &best, &least);
        if (distance)
            *distance = best < 0 ? least : (nearestOn(m_triangles[size_t(best)], point, nullptr) - point).length();
        return best;
    }

    // How much each of three of a face's corners counts at a point, by the
    // triangle of the face it is nearest to.
    struct Shares {
        std::array<int, 3> corners{-1, -1, -1};
        std::array<float, 3> weights{};
    };
    Shares sharesIn(int mesh, int face, const QVector3D &point) const {
        Shares shares;
        float least = std::numeric_limits<float>::infinity();
        const std::vector<int> &firstOf = m_firstOf[size_t(mesh)];
        for (int t = firstOf[size_t(face)]; t < firstOf[size_t(face) + 1]; ++t) {
            std::array<float, 3> weights{};
            const float away = (nearestOn(m_triangles[size_t(t)], point, &weights) - point).lengthSquared();
            if (away < least) {
                least = away;
                shares = {m_triangles[size_t(t)].corners, weights};
            }
        }
        // As good as at a corner is at it, so what an edit left alone comes
        // through to the last digit.
        for (size_t k = 0; k < 3; ++k)
            if (shares.weights[k] > 0.99999f)
                shares.weights = {k == 0 ? 1.0f : 0.0f, k == 1 ? 1.0f : 0.0f, k == 2 ? 1.0f : 0.0f};
        return shares;
    }

private:
    struct Node {
        QVector3D low, high;
        int begin, end; // Of m_order, for a leaf.
        int right = -1; // The left one comes next; -1 for a leaf.
    };

    // The nearest point of a triangle, and how much each corner counts there
    // (Ericson, Real-Time Collision Detection, 5.1.5).
    static QVector3D nearestOn(const Triangle &triangle, const QVector3D &p, std::array<float, 3> *weights) {
        const auto dot = [](const QVector3D &x, const QVector3D &y) {
            return double(x.x()) * y.x() + double(x.y()) * y.y() + double(x.z()) * y.z();
        };
        const auto &[a, b, c] = triangle.at;
        const auto result = [&](double u, double v, double w) {
            if (weights)
                *weights = {float(u), float(v), float(w)};
            return a * float(u) + b * float(v) + c * float(w);
        };
        const QVector3D ab = b - a, ac = c - a, ap = p - a, bp = p - b, cp = p - c;
        const double d1 = dot(ab, ap), d2 = dot(ac, ap);
        if (d1 <= 0 && d2 <= 0)
            return result(1, 0, 0);
        const double d3 = dot(ab, bp), d4 = dot(ac, bp);
        if (d3 >= 0 && d4 <= d3)
            return result(0, 1, 0);
        const double vc = d1 * d4 - d3 * d2;
        if (vc <= 0 && d1 >= 0 && d3 <= 0)
            return result(1 - d1 / (d1 - d3), d1 / (d1 - d3), 0);
        const double d5 = dot(ab, cp), d6 = dot(ac, cp);
        if (d6 >= 0 && d5 <= d6)
            return result(0, 0, 1);
        const double vb = d5 * d2 - d1 * d6;
        if (vb <= 0 && d2 >= 0 && d6 <= 0)
            return result(1 - d2 / (d2 - d6), 0, d2 / (d2 - d6));
        const double va = d3 * d6 - d5 * d4;
        if (va <= 0 && d4 - d3 >= 0 && d5 - d6 >= 0) {
            const double w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
            return result(0, 1 - w, w);
        }
        const double all = va + vb + vc;
        return result(va / all, vb / all, vc / all);
    }

    int build(int begin, int end) {
        const int index = int(m_nodes.size());
        Node node;
        node.begin = begin, node.end = end;
        node.low = node.high = m_triangles[size_t(m_order[size_t(begin)])].at[0];
        for (int i = begin; i < end; ++i)
            for (const QVector3D &p : m_triangles[size_t(m_order[size_t(i)])].at)
                for (int axis = 0; axis < 3; ++axis) {
                    node.low[axis] = std::min(node.low[axis], p[axis]);
                    node.high[axis] = std::max(node.high[axis], p[axis]);
                }
        m_nodes.push_back(node);
        if (end - begin <= 4)
            return index;
        const QVector3D size = node.high - node.low;
        const int axis = size.x() >= size.y() && size.x() >= size.z() ? 0 : size.y() >= size.z() ? 1 : 2;
        const int middle = (begin + end) / 2;
        const auto place = [&](int t) {
            const auto &at = m_triangles[size_t(t)].at;
            return at[0][axis] + at[1][axis] + at[2][axis];
        };
        std::nth_element(m_order.begin() + begin, m_order.begin() + middle, m_order.begin() + end, [&](int x, int y) {
            return place(x) != place(y) ? place(x) < place(y) : x < y;
        });
        build(begin, middle);
        const int right = build(middle, end);
        m_nodes[size_t(index)].right = right;
        return index;
    }

    static float awayFrom(const Node &node, const QVector3D &p) {
        float sum = 0;
        for (int axis = 0; axis < 3; ++axis) {
            const float out = std::max({node.low[axis] - p[axis], p[axis] - node.high[axis], 0.0f});
            sum += out * out;
        }
        return sum;
    }

    void search(int index, const QVector3D &point, const QVector3D &normal, int *best, float *least) const {
        const Node &node = m_nodes[size_t(index)];
        if (awayFrom(node, point) > *least)
            return;
        if (node.right < 0) {
            const float tie = m_extent * 1e-4f;
            for (int i = node.begin; i < node.end; ++i) {
                const int t = m_order[size_t(i)];
                const Triangle &triangle = m_triangles[size_t(t)];
                const float turned = 1 - std::abs(QVector3D::dotProduct(triangle.normal, normal));
                const float away = (nearestOn(triangle, point, nullptr) - point).lengthSquared() + turned * tie * tie;
                if (away < *least || (away == *least && t < *best)) {
                    *least = away;
                    *best = t;
                }
            }
            return;
        }
        const int left = index + 1;
        const bool leftFirst = awayFrom(m_nodes[size_t(left)], point) <= awayFrom(m_nodes[size_t(node.right)], point);
        search(leftFirst ? left : node.right, point, normal, best, least);
        search(leftFirst ? node.right : left, point, normal, best, least);
    }

    std::vector<Triangle> m_triangles;
    std::vector<std::vector<int>> m_firstOf; // Each mesh's faces' first triangles.
    std::vector<int> m_order;
    std::vector<Node> m_nodes;
    float m_extent = 0;
};
} // namespace

void carryByPlace(const QVector<const PolyMesh *> &before, PolyMesh *after) {
    if (std::any_of(before.cbegin(), before.cend(), [](const PolyMesh *mesh) { return !mesh->shapes.isEmpty(); })) {
        QVector<PolyMesh> lent;
        for (const PolyMesh *mesh : before)
            lent << withShapesLent(*mesh);
        QVector<const PolyMesh *> all;
        for (const PolyMesh &mesh : std::as_const(lent))
            all << &mesh;
        carryByPlace(all, after);
        takeShapesBack(after);
        return;
    }
    after->attributes.clear();
    after->shapes.clear();
    // Every attribute any of them has, and which of each mesh's it is.
    QVector<QVector<const Attribute *>> of;
    for (qsizetype m = 0; m < before.size(); ++m) {
        for (const Attribute &old : before[m]->attributes) {
            qsizetype at = 0;
            while (at < after->attributes.size() && after->attributes[at].name != old.name)
                ++at;
            if (at == after->attributes.size()) {
                after->attributes << Attribute{old.name, old.on, old.type, {}};
                of << QVector<const Attribute *>(before.size(), nullptr);
            }
            // Of two that share a name and nothing else, the first is kept.
            if (after->attributes[at].isLike(old))
                of[at][m] = &old;
        }
    }
    if (after->attributes.isEmpty())
        return;
    for (Attribute &attribute : after->attributes)
        attribute.values.fill(0, countOn(*after, attribute.on) * attribute.width());

    // A face an edit left as it was, with the same number and in the same
    // place, needs no looking for, and most of a large mesh is that.
    const auto isAsItWas = [&](int f) {
        const PolyMesh &mesh = *before.first();
        if (before.size() != 1 || f >= mesh.faces.size())
            return false;
        const Face now = std::as_const(after->faces)[f], old = mesh.faces[f];
        if (now.size() != old.size())
            return false;
        for (qsizetype c = 0; c < now.size(); ++c)
            if (after->vertices[now[c]] != mesh.vertices[old[c]])
                return false;
        return true;
    };

    const Surface surface(before);
    const std::vector<int> startsAfter = cornerStarts(*after);
    std::vector<std::vector<int>> starts;
    QVector<QVector<MeshEdge>> edgesBefore;
    for (const PolyMesh *mesh : before) {
        starts.push_back(cornerStarts(*mesh));
        edgesBefore << meshEdges(*mesh);
    }
    const QVector<MeshEdge> edgesAfter = meshEdges(*after);
    std::vector<bool> pointDone(size_t(after->vertices.size())), edgeDone(size_t(edgesAfter.size()));
    const float touching = surface.extent() * 1e-5f;

    for (int f = 0; f < after->faces.size(); ++f) {
        const Face face = std::as_const(after->faces)[f];
        if (isAsItWas(f)) {
            const Face old = before.first()->faces[f];
            for (qsizetype a = 0; a < after->attributes.size(); ++a) {
                Attribute &now = after->attributes[a];
                const auto copy = [&](qsizetype from, qsizetype to) {
                    std::copy_n(of[a][0]->values.constData() + from * now.width(), now.width(), now.values.data() + to * now.width());
                };
                if (now.on == AttributeOn::Face)
                    copy(f, f);
                for (qsizetype c = 0; c < face.size(); ++c) {
                    if (now.on == AttributeOn::Corner)
                        copy(starts[0][size_t(f)] + c, startsAfter[size_t(f)] + c);
                    else if (now.on == AttributeOn::Point)
                        copy(old[c], face[c]);
                    else if (now.on == AttributeOn::Edge)
                        copy(edgeNumber(edgesBefore[0], makeEdge(old[c], old[(c + 1) % old.size()])),
                             edgeNumber(edgesAfter, makeEdge(face[c], face[(c + 1) % face.size()])));
                }
            }
            for (qsizetype c = 0; c < face.size(); ++c) {
                pointDone[size_t(face[c])] = true;
                edgeDone[size_t(edgeNumber(edgesAfter, makeEdge(face[c], face[(c + 1) % face.size()])))] = true;
            }
            continue;
        }
        const QVector3D normal = faceNormal(*after, f);
        // Points well inside the face, beside each corner and in its middle.
        const QVector<std::array<int, 3>> cuts = faceTriangles(*after, f);
        const auto middleOf = [&](const std::array<int, 3> &cut) {
            return (after->vertices[cut[0]] + after->vertices[cut[1]] + after->vertices[cut[2]]) / 3;
        };
        QVector3D middle = faceCenter(*after, f);
        float largest = -1;
        for (const auto &cut : cuts) {
            const QVector3D a = after->vertices[cut[0]];
            const float area = QVector3D::crossProduct(after->vertices[cut[1]] - a, after->vertices[cut[2]] - a).length();
            if (area > largest) {
                largest = area;
                middle = middleOf(cut);
            }
        }
        const int home = surface.nearest(middle, normal, nullptr);
        if (home < 0)
            continue;
        const int homeMesh = surface.triangle(home).mesh, homeFace = surface.triangle(home).face;

        for (qsizetype a = 0; a < after->attributes.size(); ++a) {
            Attribute &now = after->attributes[a];
            if (now.on == AttributeOn::Face && of[a][homeMesh])
                std::copy_n(of[a][homeMesh]->values.constData() + qsizetype(homeFace) * now.width(), now.width(),
                            now.values.data() + qsizetype(f) * now.width());
        }
        for (qsizetype c = 0; c < face.size(); ++c) {
            const QVector3D at = after->vertices[face[c]];
            // A face that lies over several, joined where they were flat,
            // takes after whichever is at each corner. Any other, such as a
            // bevel's, keeps to one, so that it isn't stretched between
            // parts of a texture that are far apart.
            int mesh = homeMesh, from = homeFace;
            const auto cut = std::find_if(cuts.cbegin(), cuts.cend(), [&](const auto &each) {
                return std::find(each.begin(), each.end(), face[c]) != each.end();
            });
            if (cut != cuts.cend()) {
                float away = 0;
                const int near = surface.nearest(at + (middleOf(*cut) - at) * 0.01f, normal, &away);
                const Surface::Triangle &triangle = surface.triangle(near);
                if (away <= touching && std::abs(QVector3D::dotProduct(triangle.normal, normal)) > 0.9999f)
                    mesh = triangle.mesh, from = triangle.face;
            }
            const Surface::Shares shares = surface.sharesIn(mesh, from, at);
            if (shares.corners[0] < 0)
                continue;
            const Face corners = before[mesh]->faces[from];
            for (qsizetype a = 0; a < after->attributes.size(); ++a) {
                Attribute &now = after->attributes[a];
                const Attribute *old = of[a][mesh];
                const bool onCorner = now.on == AttributeOn::Corner;
                if (!old || !(onCorner || (now.on == AttributeOn::Point && !pointDone[size_t(face[c])])))
                    continue;
                Mixture blend(*old);
                for (size_t k = 0; k < 3; ++k)
                    blend.add(onCorner ? starts[size_t(mesh)][size_t(from)] + shares.corners[k] : corners[shares.corners[k]],
                              shares.weights[k]);
                blend.put(now.values.data() + (onCorner ? startsAfter[size_t(f)] + c : face[c]) * now.width());
            }
            pointDone[size_t(face[c])] = true;

            // The edge from here to the next corner, when it lies along one
            // of the edges of the face it is from.
            const QVector3D next = after->vertices[face[(c + 1) % face.size()]];
            const qsizetype edge = edgeNumber(edgesAfter, makeEdge(face[c], face[(c + 1) % face.size()]));
            if (edge < 0 || edgeDone[size_t(edge)])
                continue;
            const auto isOn = [&](const QVector3D &p, const QVector3D &u, const QVector3D &v) {
                const QVector3D along = v - u;
                const float t = std::clamp(QVector3D::dotProduct(p - u, along) / std::max(along.lengthSquared(), 1e-30f), 0.0f, 1.0f);
                return (u + along * t - p).length() <= touching;
            };
            for (qsizetype i = 0; i < corners.size(); ++i) {
                const int u = corners[i], v = corners[(i + 1) % corners.size()];
                if (!isOn(at, before[mesh]->vertices[u], before[mesh]->vertices[v])
                    || !isOn(next, before[mesh]->vertices[u], before[mesh]->vertices[v]))
                    continue;
                const qsizetype was = edgeNumber(edgesBefore[mesh], makeEdge(u, v));
                for (qsizetype a = 0; a < after->attributes.size(); ++a) {
                    Attribute &now = after->attributes[a];
                    if (now.on == AttributeOn::Edge && of[a][mesh])
                        std::copy_n(of[a][mesh]->values.constData() + was * now.width(), now.width(),
                                    now.values.data() + edge * now.width());
                }
                edgeDone[size_t(edge)] = true;
                break;
            }
        }
    }
}
