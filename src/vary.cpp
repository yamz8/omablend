#include "vary.h"

#include <QColor>
#include <QCryptographicHash>
#include <QHash>
#include <QJsonObject>
#include <QQuaternion>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

#include "agentcommands.h"
#include "attributes.h"
#include "backend.h"
#include "materialparts.h"
#include "modifiers.h"
#include "smoothing.h"
#include "varynoise.h"

using vary::Changing;

namespace {
QString quoted(const QString &text) { return '"' + text + '"'; }

float linear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }

const QStringList layerKeys{"where", "along", "ramp", "color", "roughness", "metallic", "emission", "bump"};

// Reads one list of layers, and says what is wrong with the first that is.
class Reader {
public:
    bool read(const QJsonArray &layers, QJsonArray *tidy, MaterialVary::Made *made, QString *why) {
        m_made = made, m_why = why;
        if (layers.size() > MaterialVary::mostLayers)
            return fail({}, QString("it has %1 layers, and the most is %2").arg(layers.size()).arg(MaterialVary::mostLayers));
        for (qsizetype i = 0; i < layers.size(); ++i) {
            QJsonObject layer = layers[i].toObject();
            if (!layers[i].isObject() || !readLayer(QString("[%1]").arg(i), &layer))
                return m_why->isEmpty() ? fail(QString("[%1]").arg(i), "must be an object like {\"where\": \"smooth(0.6, 0.9, up)\", \"color\": \"#ffffff\"}") : false;
            *tidy << layer;
        }
        made->layers = int(layers.size());
        made->cost = vary::costOf(made->steps);
        if (made->steps.size() > MaterialVary::mostSteps || made->cost > MaterialVary::mostCost)
            return fail({}, QString("its formulas are %1 of the work that one material may be at each place: use fewer or shorter ones, and fewer noises first")
                                .arg(QString::number(std::ceil(100 * std::max(made->cost / MaterialVary::mostCost, float(made->steps.size()) / MaterialVary::mostSteps))) + '%'));
        return true;
    }

private:
    bool fail(const QString &place, const QString &why) {
        *m_why = "vary" + place + ": " + why;
        return false;
    }

    bool readLayer(const QString &place, QJsonObject *layer) {
        for (auto it = layer->begin(); it != layer->end(); ++it)
            if (!layerKeys.contains(it.key()))
                return fail(place, QString("there is no field %1; a layer has %2.%3").arg(quoted(it.key()), layerKeys.join(", "), didYouMean(it.key(), layerKeys)).trimmed());
        for (const QString &key : layer->keys())
            if (layer->value(key).isNull())
                layer->remove(key);
        const bool ramp = layer->contains("ramp");
        if (ramp != layer->contains("along"))
            return fail(place, ramp ? "a ramp needs \"along\", a formula for where on it the colour is, like \"height\"" : "\"along\" is for a ramp, and there is none");
        if (ramp && layer->contains("color"))
            return fail(place, "give it a color or a ramp, not both");
        if (std::none_of(layerKeys.cbegin() + 2, layerKeys.cend(), [&](const QString &key) { return layer->contains(key); }))
            return fail(place, "it changes nothing: give it a color, a ramp, a roughness, a metallic, an emission or a bump");
        QVector<vary::Step> &steps = m_made->steps;
        if (layer->contains("where")) {
            if (!number(place, "where", *layer))
                return false;
            steps << vary::Step{vary::Share, 0, 0, 0};
        } else {
            steps << vary::Step{vary::Whole, 0, 0, 0};
        }
        if (ramp && !readRamp(place, layer))
            return false;
        if (layer->contains("color") && !readColor(place, layer))
            return false;
        m_made->colors = m_made->colors || ramp || layer->contains("color");
        const struct {
            const char *key;
            vary::Op op;
            double low, high;
            bool *also;
        } numbers[] = {{"roughness", vary::Rough, 0, 1, &m_made->shines},
                       {"metallic", vary::Metal, 0, 1, &m_made->shines},
                       {"emission", vary::Glow, 0, SurfaceMaterial::maxEmission, &m_made->glows},
                       {"bump", vary::Bump, -1000, 1000, &m_made->bumps}};
        for (const auto &one : numbers) {
            if (!layer->contains(one.key))
                continue;
            const QJsonValue value = layer->value(one.key);
            if (value.isDouble() && (value.toDouble() < one.low || value.toDouble() > one.high))
                return fail(place + '.' + one.key, QString("must be from %1 to %2, or a formula").arg(one.low).arg(one.high));
            if (!number(place, one.key, *layer))
                return false;
            steps << vary::Step{float(one.op), 0, 0, 0};
            *one.also = true;
            if (one.op == vary::Glow)
                m_made->mostGlow = std::max(m_made->mostGlow, float(value.toDouble(one.high)));
        }
        return true;
    }

    static bool colorFrom(const QJsonValue &value, QColor *color) {
        const QString name = value.toString();
        if (name.size() != 7 || !name.startsWith('#') || !QColor::isValidColorName(name))
            return false;
        *color = QColor::fromString(name);
        return true;
    }

    bool readRamp(const QString &place, QJsonObject *layer) {
        const QJsonArray stops = layer->value("ramp").toArray();
        const auto wrong = [&] { return fail(place + ".ramp", "must be a list of places and colours like [[0, \"#7a5230\"], [1, \"#a87848\"]], the places in rising order"); };
        if (stops.isEmpty())
            return wrong();
        if (stops.size() > MaterialVary::mostStops)
            return fail(place + ".ramp", QString("it has %1 colours, and the most is %2").arg(stops.size()).arg(MaterialVary::mostStops));
        if (!number(place, "along", *layer))
            return false;
        m_made->steps << vary::Step{vary::Ramp, float(stops.size()), 0, 0};
        double last = -vary::most;
        for (const QJsonValue &value : stops) {
            const QJsonArray stop = value.toArray();
            QColor color;
            const double at = stop.at(0).toDouble();
            if (stop.size() != 2 || !stop[0].isDouble() || at < last || std::abs(at) > vary::farthest || !colorFrom(stop[1], &color))
                return wrong();
            last = at;
            m_made->steps << vary::Step{float(at), linear(color.redF()), linear(color.greenF()), linear(color.blueF())};
        }
        return true;
    }

    bool readColor(const QString &place, QJsonObject *layer) {
        const QJsonValue value = layer->value("color");
        QColor color;
        if (colorFrom(value, &color)) {
            m_made->steps << vary::Step{vary::Color, linear(color.redF()), linear(color.greenF()), linear(color.blueF())};
            return true;
        }
        const QString name = value.toObject().value("attribute").toString();
        if (!value.isObject() || value.toObject().size() != 1 || name.isEmpty())
            return fail(place + ".color", "must be a colour like \"#8a5a30\", or {\"attribute\": \"tint\"} for one painted on the mesh");
        // The three parts lie beside each other.
        QVector<MaterialVary::Painted> &painted = m_made->painted;
        qsizetype at = painted.indexOf(MaterialVary::Painted{name, 0, true});
        if (at < 0) {
            at = painted.size();
            for (int part = 0; part < 3; ++part)
                painted << MaterialVary::Painted{name, part, true};
            if (painted.size() > vary::mostPainted)
                return tooManyPainted(place);
        }
        m_made->steps << vary::Step{vary::Painted, float(vary::firstPainted + at), 0, 0};
        return true;
    }

    bool tooManyPainted(const QString &place) {
        return fail(place, QString("one material can have %1 painted numbers in all its layers, a colour being three, and edge() and hollow() one for each width").arg(vary::mostPainted));
    }

    // Adds the steps of a number or a formula.
    bool number(const QString &place, const QString &key, const QJsonObject &layer) {
        const QJsonValue value = layer.value(key);
        Formula formula(value.toDouble());
        if (!value.isDouble()) {
            QString why;
            if (!value.isString())
                return fail(place + '.' + key, "must be a number or a formula");
            if (!Formula::read(value.toString(), &formula, &why, varyMeasures()))
                return fail(place + '.' + key, why);
        }
        QVector<int> inputs;
        for (const QString &name : formula.names()) {
            const qsizetype known = varyNames().indexOf(name);
            if (known >= 0) {
                inputs << int(known);
                continue;
            }
            QVector<MaterialVary::Painted> &painted = m_made->painted;
            MaterialVary::Painted one{name, 0, false};
            // A bracket is only in a measure's: no attribute that a formula can read has one.
            if (const qsizetype bracket = name.indexOf('('); bracket > 0) {
                one.name = name.left(bracket);
                const double width = name.mid(bracket + 1, name.size() - bracket - 2).toDouble();
                if (width < EdgeField::leastWidth || width > EdgeField::mostWidth)
                    return fail(place + '.' + key, QString("%1 is given a width of %2 scene units, and it must be from %3 to %4")
                                                       .arg(one.name).arg(width).arg(double(EdgeField::leastWidth)).arg(double(EdgeField::mostWidth)));
                one.width = float(width);
                m_made->measures = true;
            }
            if (!painted.contains(one))
                painted << one;
            if (painted.size() > vary::mostPainted)
                return tooManyPainted(place + '.' + key);
            inputs << vary::firstPainted + int(painted.indexOf(one));
        }
        for (const Formula::Step &step : formula.steps())
            m_made->random = m_made->random || (step.op == Formula::Call && (step.function == Formula::Random || step.function == Formula::Noise));
        if (!vary::addSteps(formula, inputs, &m_made->steps))
            return fail(place + '.' + key, QString("it holds on to more than %1 numbers at once; write it shorter, or in two layers").arg(vary::kept));
        return true;
    }

    MaterialVary::Made *m_made = nullptr;
    QString *m_why = nullptr;
};
} // namespace

const QStringList &varyNames() {
    // In the order of vary::Input.
    static const QStringList names{"x", "y", "z", "height", "up", "object"};
    return names;
}

const QStringList &varyMeasures() {
    static const QStringList names{"edge", "hollow"};
    return names;
}

bool MaterialVary::read(const QJsonValue &value, MaterialVary *vary, QString *why) {
    why->clear();
    if (!value.isArray() && !value.isNull()) {
        *why = "vary must be a list of layers like [{\"where\": \"smooth(0.6, 0.9, up)\", \"color\": \"#ffffff\"}], or null for none";
        return false;
    }
    MaterialVary read;
    if (!value.toArray().isEmpty()) {
        auto made = std::make_shared<Made>();
        if (!Reader().read(value.toArray(), &read.m_json, made.get(), why))
            return false;
        read.m_made = made;
    }
    *vary = read;
    return true;
}

QString varyText(const MaterialVary &vary) {
    if (!vary.isSet())
        return {};
    QStringList brings;
    for (const QString &key : layerKeys)
        if (key != "where" && key != "along"
            && std::any_of(vary.json().cbegin(), vary.json().cend(), [&](const QJsonValue &layer) { return layer.toObject().contains(key); }))
            brings << key;
    const int layers = vary.made().layers;
    return QString("varies by %1: %2").arg(layers == 1 ? QStringLiteral("a layer") : QString("%1 layers").arg(layers), brings.join(", "));
}

QJsonArray varyReport(const MaterialVary &vary) { return vary.json(); }

float VaryStance::numberOf(const QString &key) {
    // Of 20 bits: a graphics card holds as much whole with some to spare, which it
    // needs, as it works the number out for each pixel from what the corners have.
    quint32 h = 2166136261u;
    for (const char c : key.toUtf8())
        h = (h ^ quint8(c)) * 16777619u;
    h ^= h >> 15;
    h *= 0x2c1b3c6du;
    h ^= h >> 13;
    return float(h & 0xfffffu);
}

QVector3D VaryStance::upOf(const QVector3D &rotation) {
    return QQuaternion::fromEulerAngles(rotation).conjugated().rotatedVector({0, 1, 0});
}

VaryStance VaryStance::of(const SceneObject &object) { return of(object, drawnMesh(object)); }

VaryStance VaryStance::of(const SceneObject &object, const PolyMesh &mesh) {
    VaryStance stance;
    stance.up = upOf(object.rested ? object.restRotation : object.rotation);
    stance.scale = object.rested ? object.restScale : object.scale;
    stance.number = numberOf(object.key.isEmpty() ? QString::number(object.id) : object.key);
    const QVector<QVector3D> &points = mesh.unbent.size() == mesh.vertices.size() ? mesh.unbent : mesh.vertices;
    if (!points.isEmpty()) {
        const auto [low, high] = std::minmax_element(points.cbegin(), points.cend(), [](const QVector3D &a, const QVector3D &b) { return a.y() < b.y(); });
        stance.low = low->y(), stance.high = high->y();
    }
    return stance;
}

bool VaryCorners::needed(const PolyMesh &mesh, const MaterialVary::Made &made) { return !mesh.unbent.isEmpty() || !made.painted.isEmpty(); }

VaryCorners VaryCorners::of(const PolyMesh &mesh, const Mesh &drawn, Shading shading, const MaterialVary::Made &made, const VaryStance &stance) {
    VaryCorners corners;
    const qsizetype triangles = drawn.indices.size() / 3;
    const int width = corners.width = 6 + int(made.painted.size());
    corners.values.fill(0, triangles * 3 * width);
    float *out = corners.values.data();
    const bool bent = !mesh.unbent.isEmpty() && mesh.unbent.size() == mesh.vertices.size();
    QVector<QVector<QVector3D>> still;
    if (bent) {
        PolyMesh rest = mesh;
        rest.vertices = std::exchange(rest.unbent, {});
        still = cornerNormals(rest, shading);
    }
    struct Source {
        const Attribute *attribute = nullptr;
        int part = 0;
    };
    QVector<Source> sources;
    for (const MaterialVary::Painted &one : made.painted) {
        const Attribute *attribute = one.measured() ? nullptr : attributeNamed(mesh, one.name);
        // One of another sort is told of (varyFaults) and counts as none.
        if (attribute && (attribute->on == AttributeOn::Edge || (attribute->type == AttributeType::Color) != one.color || (!one.color && attribute->width() != 1)))
            attribute = nullptr;
        sources << Source{attribute, one.part};
    }
    const std::vector<int> starts = sources.isEmpty() ? std::vector<int>() : cornerStarts(mesh);
    for (qsizetype t = 0; t < triangles; ++t) {
        const int f = drawn.faceOf[t];
        const Face face = mesh.faces[f];
        for (int k = 0; k < 3; ++k, out += width) {
            const quint32 index = drawn.indices[3 * t + k];
            const QVector3D &point = drawn.positions[index];
            QVector3D place = point, normal = drawn.normals[index];
            if (bent || !sources.isEmpty()) {
                int corner = 0;
                while (corner + 1 < face.size() && mesh.vertices[face[corner]] != point)
                    ++corner;
                if (bent)
                    place = mesh.unbent[face[corner]], normal = still[f][corner];
                for (qsizetype s = 0; s < sources.size(); ++s)
                    if (const Attribute *one = sources[s].attribute) {
                        const qsizetype at = one->on == AttributeOn::Point ? face[corner] : one->on == AttributeOn::Face ? f : starts[size_t(f)] + corner;
                        out[6 + s] = one->values.value(at * one->width() + sources[s].part);
                    }
            }
            out[0] = place.x(), out[1] = place.y(), out[2] = place.z();
            out[3] = normal.x(), out[4] = normal.y(), out[5] = normal.z();
        }
    }
    if (!made.measures)
        return corners;

    PolyMesh rest = mesh;
    if (bent)
        rest.vertices = std::exchange(rest.unbent, {});
    const Mesh whole = triangulate(rest, shading);
    auto all = std::make_shared<Rest>();
    all->corners = of(rest, whole, shading, {}, stance).values;
    all->faceOf = whole.faceOf;
    for (qsizetype i = 0; i < made.painted.size(); ++i)
        if (const MaterialVary::Painted &one = made.painted[i]; one.measured())
            corners.m_measured << Measured{vary::firstPainted + int(i),
                                           EdgeField::of(all->corners.constData(), whole.faceOf.size(), 6, stance.scale,
                                                         one.name == varyMeasures().first() ? EdgeField::Edge : EdgeField::Hollow, one.width)};
    std::vector<int> first(size_t(mesh.faces.size()) + 1, 0);
    for (const int face : whole.faceOf)
        ++first[size_t(face) + 1];
    for (size_t f = 1; f < first.size(); ++f)
        first[f] += first[f - 1];
    corners.m_restOf.resize(triangles);
    // A face's triangles come in the same order, unless a bend has it cut otherwise.
    const auto same = [&](qsizetype t, int there) {
        for (int k = 0; k < 3; ++k)
            if (std::memcmp(corners.at(t, k), all->corners.constData() + (3 * there + k) * 6, 3 * sizeof(float)) != 0)
                return false;
        return true;
    };
    int along = 0;
    for (qsizetype t = 0; t < triangles; ++t) {
        const int f = drawn.faceOf[t], begin = first[size_t(f)], end = first[size_t(f) + 1];
        along = t > 0 && drawn.faceOf[t - 1] == f ? along + 1 : 0;
        corners.m_restOf[t] = begin + along < end && same(t, begin + along) ? begin + along : -1 - begin;
    }
    corners.m_rest = all;
    return corners;
}

void VaryCorners::measure(qsizetype triangle, float u, float v, vary::Inputs *inputs) const {
    if (m_measured.isEmpty())
        return;
    int there = m_restOf[triangle];
    Changing second{u, 1, 0}, third{v, 0, 1};
    if (there < 0) {
        // Where this place is in the triangles the face has at rest: the one it is
        // farthest within.
        const int begin = -1 - there;
        const auto place = [](const float *p) { return QVector3D(p[0], p[1], p[2]); };
        const QVector3D a = place(at(triangle, 0)), b = place(at(triangle, 1)) - a, c = place(at(triangle, 2)) - a, p = a + b * u + c * v;
        float most = -std::numeric_limits<float>::infinity();
        there = begin;
        for (int t = begin; t < m_rest->faceOf.size() && m_rest->faceOf[t] == m_rest->faceOf[begin]; ++t) {
            const float *corner = m_rest->corners.constData() + 18 * qsizetype(t);
            const QVector3D from = place(corner), one = place(corner + 6) - from, two = place(corner + 12) - from;
            const float oo = QVector3D::dotProduct(one, one), ot = QVector3D::dotProduct(one, two), tt = QVector3D::dotProduct(two, two), all = oo * tt - ot * ot;
            if (!(all > 0))
                continue;
            const QVector3D toSecond = (one * tt - two * ot) / all, toThird = (two * oo - one * ot) / all;
            const float s = QVector3D::dotProduct(toSecond, p - from), r = QVector3D::dotProduct(toThird, p - from);
            if (const float within = std::min({s, r, 1 - s - r}); within > most) {
                most = within, there = t;
                second = {s, QVector3D::dotProduct(toSecond, b), QVector3D::dotProduct(toSecond, c)};
                third = {r, QVector3D::dotProduct(toThird, b), QVector3D::dotProduct(toThird, c)};
            }
        }
    }
    for (const Measured &one : m_measured)
        (*inputs)[size_t(one.input)] = one.field->at(there, second, third);
}

QVector<VaryCorners::Spot> VaryCorners::spots(int most) const {
    QVector<Spot> all;
    if (m_measured.isEmpty())
        return all;
    QHash<int, qsizetype> here;
    for (qsizetype t = 0; t < m_restOf.size(); ++t)
        here.insert(m_restOf[t], t);
    for (const Measured &one : m_measured)
        for (const EdgeField::Spot &spot : one.field->spots(size_t(most / m_measured.size())))
            if (const auto found = here.constFind(int(spot.triangle)); found != here.constEnd())
                all << Spot{*found, spot.second, spot.third};
    return all;
}

bool VaryCorners::isCoarse() const {
    return std::any_of(m_measured.cbegin(), m_measured.cend(), [](const Measured &one) { return one.field->isCoarse(); });
}

vary::Inputs varyInputs(const float *a, const float *b, const float *c, int painted, float u, float v, const VaryStance &stance) {
    vary::Inputs inputs{};
    const float w = 1 - u - v;
    const auto at = [&](int i, float by = 1) { return Changing{(a[i] * w + b[i] * u + c[i] * v) * by, (b[i] - a[i]) * by, (c[i] - a[i]) * by}; };
    for (int i = 0; i < 3; ++i)
        inputs[size_t(vary::X + i)] = at(i, stance.scale[i]);
    const float tall = stance.high - stance.low;
    const Changing y = at(1);
    inputs[vary::Height] = tall > 0 ? Changing{(y.v - stance.low) / tall, y.s / tall, y.t / tall} : Changing{};
    // A normal goes with the surface as it is stretched by the scale.
    const auto over = [](float x, float by) { return by == 0 ? x : x / by; };
    const QVector3D ways(over(stance.up.x(), stance.scale.x()), over(stance.up.y(), stance.scale.y()), over(stance.up.z(), stance.scale.z()));
    const auto facing = [&](float x, float y, float z) {
        const QVector3D n(over(x, stance.scale.x()), over(y, stance.scale.y()), over(z, stance.scale.z()));
        const float size = n.length();
        return size > 0 ? (x * ways.x() + y * ways.y() + z * ways.z()) / size : 0;
    };
    const float ua = facing(a[3], a[4], a[5]), ub = facing(b[3], b[4], b[5]), uc = facing(c[3], c[4], c[5]);
    inputs[vary::Up] = {facing(at(3).v, at(4).v, at(5).v), ub - ua, uc - ua};
    inputs[vary::Object] = {stance.number, 0, 0};
    for (int i = 0; i < painted; ++i)
        inputs[size_t(vary::firstPainted + i)] = at(6 + i);
    return inputs;
}

QVector3D bumped(const QVector3D &normal, const QVector3D &across, const QVector3D &along, const Changing &height) {
    const QVector3D first = QVector3D::crossProduct(along, normal), second = QVector3D::crossProduct(normal, across);
    const float area = QVector3D::dotProduct(across, first);
    const QVector3D slope = (first * height.s + second * height.t) * (area < 0 ? -1.0f : 1.0f);
    const QVector3D made = normal * std::abs(area) - slope;
    const float size = std::sqrt(QVector3D::dotProduct(made, made));
    return size > 0 ? made / size : normal;
}

namespace {
// What is known of so many places, spread evenly over the triangles that wear a
// material and by chance within each. False where nothing wears it. `also` is given
// what is at edges and in hollows besides, which so few places may all miss.
template <typename Each, typename Also>
bool overAll(const SceneObject &object, const PolyMesh &mesh, const Mesh &whole, const QVector<int> &ofFaces, const WornMaterial &one, int looks,
             const Each &each, const Also &also) {
    const VaryStance stance = VaryStance::of(object, mesh);
    const Mesh drawn = ofFaces.isEmpty() ? whole : trianglesOfPart(whole, ofFaces, one.part);
    const qsizetype triangles = drawn.indices.size() / 3;
    const VaryCorners corners = VaryCorners::of(mesh, drawn, drawnShading(object), one.material.vary.made(), stance);
    QVector<float> areas(triangles);
    float all = 0;
    for (qsizetype t = 0; t < triangles; ++t) {
        const QVector3D a = drawn.positions[drawn.indices[3 * t]] * stance.scale, b = drawn.positions[drawn.indices[3 * t + 1]] * stance.scale,
                        c = drawn.positions[drawn.indices[3 * t + 2]] * stance.scale;
        areas[t] = all += QVector3D::crossProduct(b - a, c - a).length();
    }
    if (!(all > 0))
        return false;
    for (int i = 0; i < looks; ++i) {
        const float first[3] = {float(i), 0.5f, 0}, second[3] = {float(i), 1.5f, 0};
        const float target = (float(i) + 0.5f) / float(looks) * all;
        const qsizetype t = std::min<qsizetype>(triangles - 1, std::lower_bound(areas.cbegin(), areas.cend(), target) - areas.cbegin());
        float u = vary::random(first), v = vary::random(second);
        if (u + v > 1)
            u = 1 - u, v = 1 - v;
        each(varyInputs(corners, t, u, v, stance));
    }
    also(corners, stance);
    return true;
}
} // namespace

double variedGlow(const SceneObject &object, const WornMaterials &worn, const WornMaterial &one) {
    const PolyMesh mesh = drawnMesh(object);
    constexpr int looks = 512;
    const float own[3] = {linear(one.color.redF()), linear(one.color.greenF()), linear(one.color.blueF())};
    double sum = 0;
    overAll(object, mesh, triangulate(mesh, drawnShading(object)), worn.ofFaces, one, looks, [&](const vary::Inputs &inputs) {
        vary::Look look;
        std::copy(own, own + 3, look.color);
        look.emission = one.material.emission;
        vary::run(one.material.vary.made().steps, inputs, &look);
        sum += (0.2126 * look.color[0] + 0.7152 * look.color[1] + 0.0722 * look.color[2]) * look.emission;
    }, [](const VaryCorners &, const VaryStance &) {});
    return sum / looks;
}

QStringList varyFaults(const SceneObject &object, int looks) {
    QStringList faults;
    if (!object.hasMesh())
        return faults;
    const WornMaterials worn = wornMaterials(object);
    if (std::none_of(worn.list.cbegin(), worn.list.cend(), [](const WornMaterial &one) { return one.material.vary.isSet(); }))
        return faults;
    const PolyMesh mesh = drawnMesh(object);
    const Shading shading = drawnShading(object);
    const Mesh whole = triangulate(mesh, shading);
    for (const WornMaterial &one : worn.list) {
        if (!one.material.vary.isSet())
            continue;
        const MaterialVary::Made &made = one.material.vary.made();
        const QString of = one.name.isEmpty() ? QString() : quoted(one.name) + ' ';
        QStringList told;
        for (const MaterialVary::Painted &painted : made.painted) {
            if (painted.measured() || told.contains(painted.name))
                continue;
            told << painted.name;
            const Attribute *attribute = attributeNamed(mesh, painted.name);
            if (!attribute) {
                QStringList known = varyNames();
                for (const Attribute &other : mesh.attributes)
                    if (other.on != AttributeOn::Edge && (other.type == AttributeType::Color) == painted.color && (painted.color || other.width() == 1))
                        known << other.name;
                if (painted.color)
                    faults << QString("%1vary has the colour painted as \"%2\", and no attribute of the mesh is called that, so it is black").arg(of, painted.name);
                else if (varyMeasures().contains(painted.name))
                    faults << QString("%1vary has \"%2\" in a formula without a width, which is a number painted on the mesh, and there is none, so it is 0. "
                                      "Write how far it reaches, in scene units: %2(0.05)")
                                  .arg(of, painted.name);
                else
                    faults << QString("%1vary has \"%2\" in a formula, which is neither a name it knows (%3) nor painted on the mesh, so it is 0.%4")
                                  .arg(of, painted.name, known.join(", "), didYouMean(painted.name, known))
                                  .trimmed();
            } else if (attribute->on == AttributeOn::Edge) {
                faults << QString("%1vary has \"%2\", which is painted on the edges, and only points, faces and corners count").arg(of, painted.name);
            } else if ((attribute->type == AttributeType::Color) != painted.color || (!painted.color && attribute->width() != 1)) {
                faults << QString("%1vary has \"%2\" as a %3, and it is painted as a %4").arg(of, painted.name, painted.color ? "colour" : "number", attributeTypeName(attribute->type));
            }
        }
        QVector<float> most(made.layers, 0.0f), shares(made.layers);
        int missing = 0;
        bool coarse = false;
        const auto count = [&] {
            for (int layer = 0; layer < made.layers; ++layer)
                most[layer] = std::max(most[layer], shares[layer]);
        };
        const bool any = overAll(object, mesh, whole, worn.ofFaces, one, looks, [&](const vary::Inputs &inputs) {
            vary::Look look;
            bool none = false;
            vary::run(made.steps, inputs, &look, shares.data(), &none);
            missing += none;
            count();
        }, [&](const VaryCorners &corners, const VaryStance &stance) {
            coarse = corners.isCoarse();
            for (const VaryCorners::Spot &spot : corners.spots(256)) {
                vary::Look look;
                vary::run(made.steps, varyInputs(corners, spot.triangle, spot.u, spot.v, stance), &look, shares.data());
                count();
            }
        });
        if (!any)
            continue;
        for (int layer = 0; layer < made.layers; ++layer)
            if (most[layer] < 0.05f)
                faults << QString("%1vary[%2] is hardly to be seen: its \"where\", %3, is %4 on this object")
                              .arg(of).arg(layer)
                              .arg(quoted(one.material.vary.json()[layer].toObject().value("where").toVariant().toString()),
                                   most[layer] <= 0 ? QStringLiteral("0 everywhere") : QString("never more than %1").arg(QString::number(most[layer], 'g', 2)));
        if (coarse)
            faults << QString("%1vary has a width in edge() or hollow() that is very small for so large an object, so some of its edges are left out: give it a greater one").arg(of);
        if (missing > 0)
            faults << QString("%1vary divides by zero, or takes the root or the logarithm of a negative number, on %2% of the surface: that counts as 0 there")
                          .arg(of)
                          .arg(std::max(1, int(std::lround(100.0 * missing / looks))));
    }
    return faults;
}
