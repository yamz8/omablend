#include "sculpttool.h"

#include <QJsonArray>
#include <QTabletEvent>
#include <algorithm>
#include <cmath>

#include "modelling.h"
#include "remesh.h"
#include "sculptshown.h"
#include "texcoords.h"

namespace {
QJsonArray numbers(const QVector3D &v) { return {double(v.x()), double(v.y()), double(v.z())}; }
double apart(const QPointF &a, const QPointF &b) { return std::hypot(a.x() - b.x(), a.y() - b.y()); }
// A pen just touching still does a little, or its stroke would begin with a gap.
float pressed(double pressure) { return float(std::clamp(pressure, 0.02, 1.0)); }
} // namespace

SculptTool::SculptTool(QQuickItem *parent)
    : QQuickItem(parent),
      m_strengths{{Brush::Draw, 0.5}, {Brush::Inflate, 0.5}, {Brush::Crease, 0.5}, {Brush::Grab, 1}, {Brush::Smooth, 0.5},
                  {Brush::Flatten, 1}, {Brush::Pinch, 0.5}, {Brush::Rough, 0.5}, {Brush::Mask, 1}} {}
SculptTool::~SculptTool() = default;

void SculptTool::setCamera(OrbitCamera *camera) {
    if (camera == m_camera)
        return;
    if (m_camera)
        m_camera->disconnect(this);
    m_camera = camera;
    if (camera) {
        connect(camera, &OrbitCamera::changed, this, &SculptTool::later);
        connect(camera, &OrbitCamera::viewSizeChanged, this, &SculptTool::later);
    }
    emit cameraChanged();
}

void SculptTool::setScene(QObject *scene) {
    auto *backend = qobject_cast<Backend *>(scene);
    if (backend == m_backend)
        return;
    if (m_backend)
        m_backend->disconnect(this);
    m_backend = backend;
    if (backend) {
        const auto stale = [this] {
            if (!m_backend->sculpting() || m_ending)
                return;
            m_stale = true;
            later();
        };
        connect(backend, &QAbstractItemModel::dataChanged, this, stale);
        connect(backend, &QAbstractItemModel::modelReset, this, stale);
        connect(backend, &Backend::editingChanged, this, [this] {
            if (m_backend->sculpting() && m_backend->sculptId() == m_id)
                return;
            drop();
            m_adjusting.clear();
            m_sculptor.reset();
            m_from = {};
            m_notes.clear();
            m_id = -1;
            m_stale = true;
            emit stateChanged();
            emit meshChanged();
            // Sorting a large mesh takes a moment, which belongs here and not to
            // the first stroke.
            bringUpToDate();
        });
        // Anything else that changes the scene ends a drag, and a stroke with it.
        connect(backend, &Backend::dragEnded, this, [this] {
            if (m_stroking && !m_ending)
                drop();
        });
    }
    emit sceneChanged();
}

void SculptTool::itemChange(ItemChange change, const ItemChangeData &data) {
    if (change == ItemSceneChange) {
        if (m_window)
            m_window->removeEventFilter(this);
        m_window = data.window;
        if (m_window)
            m_window->installEventFilter(this);
    }
    QQuickItem::itemChange(change, data);
}

bool SculptTool::eventFilter(QObject *watched, QEvent *event) {
    // Each comes just before the mouse event that is made of it. A pen that only
    // hovers says 0, which is no way to press a mouse that comes after it.
    if (event->type() == QEvent::TabletPress || event->type() == QEvent::TabletMove || event->type() == QEvent::TabletRelease) {
        const double pressure = static_cast<QTabletEvent *>(event)->pressure();
        m_pressure = pressure > 0 ? pressure : 1;
    }
    return QQuickItem::eventFilter(watched, event);
}

void SculptTool::later() {
    if (m_backend && m_backend->sculpting())
        polish();
}

void SculptTool::setBrush(const QString &name) {
    Brush brush;
    if (!brushFromName(name, &brush) || brush == m_brush || m_stroking)
        return;
    m_brush = brush;
    emit brushChanged();
}

void SculptTool::setSize(double size) {
    size = std::clamp(size, leastSize, mostSize);
    if (size == m_size || !std::isfinite(size) || m_stroking)
        return;
    m_size = size;
    emit brushChanged();
    later();
}

double SculptTool::strengthOf(Brush brush) const { return m_strengths.value(brush, 1); }

void SculptTool::setStrength(double strength) {
    strength = std::clamp(strength, 0.0, 1.0);
    if (strength == this->strength() || !std::isfinite(strength) || m_stroking)
        return;
    m_strengths[m_shift ? Brush::Smooth : m_brush] = strength;
    emit brushChanged();
}

QString SculptTool::mirror() const {
    QString axes;
    for (int i = 0; i < 3; ++i)
        if (m_mirror >> i & 1)
            axes += QChar('x' + i);
    return axes;
}

void SculptTool::setMirror(const QString &axes) {
    int mirror = 0;
    for (const QChar axis : axes)
        if (axis >= 'x' && axis <= 'z')
            mirror |= 1 << (axis.unicode() - 'x');
    if (mirror == m_mirror || m_stroking)
        return;
    m_mirror = mirror;
    emit brushChanged();
}

bool SculptTool::masked() const {
    const QVector<float> mask = m_sculptor ? m_sculptor->mask() : QVector<float>();
    return std::any_of(mask.cbegin(), mask.cend(), [](float held) { return held > 0; });
}

QVector3D SculptTool::placeOf(int vertex) const {
    const QVector3D &shown = m_sculptor->shown().at(vertex);
    // One that is where it was is so exactly, whatever the scale.
    return shown == m_sculptor->mesh().vertices.at(vertex) ? m_from.vertices.at(vertex) : shown / m_scale;
}

float SculptTool::heldAt(int vertex) const {
    return m_sculptor && vertex < m_sculptor->shownMask().size() ? m_sculptor->shownMask().at(vertex) : 0;
}

void SculptTool::tell(const std::vector<int> &vertices) {
    if (!vertices.empty())
        emit shifted(vertices);
}

// Brings the sculptor to the object as it is stored now, which an undo, a
// field in the panel or an agent may have changed.
void SculptTool::sync() {
    if (!m_stale || !m_backend || m_stroking)
        return;
    const SceneObject *stored = m_backend->sculptedStored(), *shown = m_backend->sculptedObject();
    if (!stored)
        return;
    m_stale = false;
    QStringList notes;
    const bool skin = stored->hasSkin();
    if (std::any_of(stored->modifiers.cbegin(), stored->modifiers.cend(), [](const Modifier &one) { return one.enabled && one.type != Modifier::Skin; }))
        notes << "modifiers";
    if (skin)
        notes << "skin";
    if (stored->mesh.curve)
        notes << "curve";
    if (stored->mesh.text)
        notes << "text";
    if (stored->mesh.blend)
        notes << "blend";
    if (!stored->parts.isEmpty())
        notes << "parts";
    if (stored->material.texture.isSet() && !laidByItsOwn(stored->mesh, stored->material.texture.fit))
        notes << "texture";
    if (stored->hasShapes())
        notes << "shapes";
    if (Shown(*shown).flat())
        notes << "flat";
    const PolyMesh &mesh = m_backend->sculptMesh();
    const bool same = m_sculptor && m_id == stored->id && m_scale == shown->scale && m_from.vertices.constData() == mesh.vertices.constData()
        && m_from.faces.isSameAs(mesh.faces) && m_from.attributes == mesh.attributes;
    if (same && notes == m_notes)
        return;
    m_notes = notes;
    if (!same) {
        const Shown as(*shown);
        const bool onlyMoved = m_sculptor && m_id == stored->id && m_scale == shown->scale && m_from.vertices.size() == mesh.vertices.size()
            && m_from.faces == mesh.faces;
        const QVector<float> mask = maskOf(mesh);
        m_from = mesh;
        m_scale = shown->scale;
        m_id = stored->id;
        if (as.flat()) {
            m_sculptor.reset();
        } else if (onlyMoved) {
            m_sculptor->moveTo(as.sized(m_from).vertices);
            std::vector<int> held;
            for (int i = 0; i < m_from.vertices.size(); ++i)
                if (m_sculptor->mask().value(i) != mask.value(i))
                    held.push_back(i);
            m_sculptor->setMask(mask);
            m_masking = true;
            tell(held);
        } else {
            const PolyMesh sized = as.sized(m_from);
            m_sculptor = std::make_unique<Sculptor>(sized, as.inward());
            m_sculptor->setMask(mask);
            m_sculptor->ready();
            // To two figures, as it is there to be read and changed.
            const double usual = double(usualRemeshSize(sized)), figure = std::pow(10, std::floor(std::log10(std::max(usual, 1e-9))) - 1);
            m_usualSize = std::round(usual / figure) * figure;
        }
    }
    emit meshChanged();
}

Sculptor::Hit SculptTool::under(const QPointF &pixel) const {
    const SceneObject *object = m_backend ? m_backend->sculptedObject() : nullptr;
    if (!m_sculptor || !m_camera || !object)
        return {};
    const Shown as(*object);
    const Ray ray = m_camera->ray(pixel);
    return m_sculptor->first(as.pointIn(ray.origin), as.wayIn(ray.direction));
}

void SculptTool::hover(const QPointF &pixel, bool shift) {
    m_pointer = pixel;
    m_pointerKnown = true;
    if (shift != m_shift && !m_stroking && m_adjusting.isEmpty()) {
        m_shift = shift;
        emit brushChanged();
    }
    later();
}

void SculptTool::leave() {
    m_pointerKnown = false;
    later();
}

bool SculptTool::press(const QPointF &pixel, bool invert, bool shift, double pressure) {
    if (m_stroking || !m_backend || !m_backend->sculpting())
        return false;
    hover(pixel, shift);
    sync();
    const Sculptor::Hit hit = under(pixel);
    const SceneObject *object = m_backend->sculptedObject();
    if (!hit.hits() || !object) {
        if (m_notes.contains("flat"))
            emit refused("flat");
        return false;
    }
    const Shown as(*object);
    const Brush brush = shift ? Brush::Smooth : m_brush;
    m_grabbed = as.pointOut(hit.at);
    m_perPixel = float(m_camera->unitsPerPixel(m_grabbed));
    m_stroke = {};
    m_stroke.brush = brush;
    m_stroke.radius = float(m_size) * m_perPixel;
    // Half the strength is what the brush does when no amount is said.
    const float strength = float(strengthOf(brush));
    m_stroke.amount = movesByLength(brush) ? 2 * strength * usualAmount(brush, m_stroke.radius) : strength;
    if (invert && (movesByLength(brush) || brush == Brush::Pinch || brush == Brush::Mask))
        m_stroke.amount = -m_stroke.amount;
    m_stroke.falloff = usualFalloff(brush);
    m_stroke.mirror = m_mirror;
    if (m_sculptor->spacingAt(hit.face) > m_stroke.radius * 0.8f) {
        emit refused("coarse");
        return false;
    }
    m_backend->beginStroke();
    m_stroking = true;
    m_masking = brush == Brush::Mask;
    m_sculptor->begin(m_stroke);
    m_places = {hit.at};
    m_pressures = {pressed(pressure)};
    m_pen = pressure < 1;
    m_settled = {pixel, pressed(pressure)};
    m_tail = false;
    m_waiting.clear();
    emit stateChanged();
    if (brush != Brush::Grab)
        tell(m_sculptor->extend(m_places, m_pen ? m_pressures : QVector<float>()));
    return true;
}

void SculptTool::move(const QPointF &pixel, double pressure) {
    m_pointer = pixel;
    if (!m_stroking)
        return;
    m_waiting.push_back({pixel, pressed(pressure)});
    later();
}

// One place of the pointer: settled places are put on the way to it, a third of
// the brush apart, however far it has jumped.
void SculptTool::place(const QPointF &pixel, float pressure) {
    m_pen |= pressure < 1;
    if (m_tail) {
        m_places.removeLast();
        m_pressures.removeLast();
        m_tail = false;
    }
    const double step = std::max(1.5, m_size / 3);
    for (double left = apart(m_settled.pixel, pixel); left >= step; left = apart(m_settled.pixel, pixel)) {
        const double share = step / left;
        m_settled.pixel += (pixel - m_settled.pixel) * share;
        m_settled.pressure += (pressure - m_settled.pressure) * float(share);
        if (const Sculptor::Hit hit = under(m_settled.pixel); hit.hits()) {
            m_places << hit.at;
            m_pressures << m_settled.pressure;
        }
    }
    if (const Sculptor::Hit hit = under(pixel); hit.hits() && hit.at != m_places.last()) {
        m_places << hit.at;
        m_pressures << pressure;
        m_tail = true;
    }
}

void SculptTool::drawWaiting() {
    if (!m_stroking || m_waiting.empty())
        return;
    if (m_stroke.brush == Brush::Grab) {
        const QPointF by = m_waiting.back().pixel - m_settled.pixel;
        const Shown as(*m_backend->sculptedObject());
        const float perPixel = m_perPixel;
        const QVector3D move = m_camera->right() * (float(by.x()) * perPixel) - m_camera->up() * (float(by.y()) * perPixel);
        m_stroke.move = as.wayIn(move);
        tell(m_sculptor->extend(m_places, {}, m_stroke.move));
    } else {
        for (const Place &one : m_waiting)
            place(one.pixel, one.pressure);
        tell(m_sculptor->extend(m_places, m_pen ? m_pressures : QVector<float>()));
    }
    m_waiting.clear();
}

void SculptTool::release() {
    if (!m_stroking)
        return;
    drawWaiting();
    Sculptor::Result result;
    tell(m_sculptor->finish(&result));
    m_stroking = false;

    const Shown as(*m_backend->sculptedObject());
    QJsonArray at, pressure;
    for (const QVector3D &one : std::as_const(m_places))
        at << QJsonValue(numbers(as.pointOut(one)));
    m_lastStroke = {{"brush", brushName(m_stroke.brush)}, {"at", at}, {"radius", double(m_stroke.radius)}};
    if (m_stroke.brush == Brush::Grab)
        m_lastStroke.insert("move", numbers(as.wayOut(m_stroke.move)));
    else
        m_lastStroke.insert("amount", double(m_stroke.amount));
    if (m_pen && m_stroke.brush != Brush::Grab) {
        for (float one : std::as_const(m_pressures))
            pressure << double(one);
        m_lastStroke.insert("pressure", pressure);
    }

    PolyMesh mesh = m_from;
    if (m_stroke.brush == Brush::Mask) {
        putMask(&mesh, m_sculptor->mask());
    } else if (m_scale == QVector3D(1, 1, 1)) {
        mesh.vertices = m_sculptor->mesh().vertices;
    } else {
        PolyMesh before = as.sized(m_from);
        as.putBack(&mesh, before, m_sculptor->mesh());
        // As the next stroke would find it, were it made from the stored mesh.
        m_sculptor->moveTo(as.sized(mesh).vertices);
    }
    m_ending = true;
    m_backend->endStroke(mesh);
    m_from = m_backend->sculptMesh();
    // A shape holds its moves rounded: go on from where they put the points.
    if (!m_backend->sculptShape().isEmpty() && m_from.vertices.size() == mesh.vertices.size())
        m_sculptor->moveTo(as.sized(m_from).vertices);
    m_ending = false;
    // What it says of the object may be another: a curve is a mesh now.
    m_stale = true;
    emit stateChanged();
    emit meshChanged();
    later();
}

// Gives up a stroke, the drag of it having ended.
void SculptTool::drop() {
    if (!m_stroking)
        return;
    tell(m_sculptor->abandon());
    m_stroking = false;
    m_waiting.clear();
    m_stale = true;
    emit stateChanged();
    later();
}

void SculptTool::cancel() {
    if (!m_adjusting.isEmpty()) {
        const QString what = std::exchange(m_adjusting, QString());
        if (what == "size")
            setSize(m_adjustedFrom);
        else
            setStrength(m_adjustedFrom);
        emit stateChanged();
        later();
    }
    if (m_stroking)
        m_backend->cancelTransform(m_id); // Which ends the drag, and drops it.
}

void SculptTool::adjust(const QString &what, const QPointF &pixel) {
    if (m_stroking || !m_adjusting.isEmpty() || (what != "size" && what != "strength") || !m_backend || !m_backend->sculpting())
        return;
    m_adjusting = what;
    m_adjustedFrom = what == "size" ? m_size : strength();
    // The brush stays where its edge is under the pointer.
    m_adjustStart = pixel;
    m_adjustMiddle = what == "size" ? pixel - QPointF(m_size, 0) : pixel;
    emit stateChanged();
    later();
}

void SculptTool::adjustTo(const QPointF &pixel) {
    m_pointer = pixel;
    if (m_adjusting == "size")
        setSize(std::round(apart(pixel, m_adjustMiddle)));
    else if (m_adjusting == "strength")
        setStrength(std::round((m_adjustedFrom + (pixel.x() - m_adjustStart.x()) / 200) * 100) / 100);
}

void SculptTool::confirm() {
    if (m_adjusting.isEmpty())
        return;
    m_adjusting.clear();
    emit stateChanged();
    later();
}

void SculptTool::bringUpToDate() {
    if (!m_backend || !m_backend->sculpting()) {
        if (!m_ring.isEmpty()) {
            m_ring.clear();
            m_onSurface = false;
            emit ringChanged();
        }
        return;
    }
    sync();
    drawWaiting();
    drawRing();
}

void SculptTool::drawRing() {
    constexpr int steps = 48;
    QVariantList ring;
    const QPointF middle = m_adjusting.isEmpty() ? m_pointer : m_adjustMiddle;
    const Sculptor::Hit hit = m_pointerKnown || !m_adjusting.isEmpty() ? under(middle) : Sculptor::Hit();
    const bool on = hit.hits();
    if (on) {
        const Shown as(*m_backend->sculptedObject());
        const float radius = m_stroking ? m_stroke.radius : float(m_size * m_camera->unitsPerPixel(as.pointOut(hit.at)));
        const QVector3D side = unitVector(QVector3D::crossProduct(hit.normal, std::abs(hit.normal.y()) < 0.9f ? QVector3D(0, 1, 0) : QVector3D(1, 0, 0)));
        const QVector3D up = QVector3D::crossProduct(hit.normal, side);
        Sculptor::Hit edge;
        for (int i = 0; i <= steps; ++i) {
            const double turn = 2 * M_PI * (i % steps) / steps;
            edge = m_sculptor->nearest(hit.at + (side * float(std::cos(turn)) + up * float(std::sin(turn))) * radius, edge);
            bool ahead = false;
            const QPointF at = m_camera->project(as.pointOut(m_sculptor->shownAt(edge)), &ahead);
            if (ahead)
                ring << at;
        }
    } else if (m_pointerKnown || !m_adjusting.isEmpty()) {
        for (int i = 0; i <= steps; ++i) {
            const double turn = 2 * M_PI * (i % steps) / steps;
            ring << middle + QPointF(std::cos(turn), std::sin(turn)) * m_size;
        }
    }
    if (ring == m_ring && on == m_onSurface && middle == m_ringMiddle)
        return;
    m_ring = ring;
    m_ringMiddle = middle;
    m_onSurface = on;
    emit ringChanged();
}

QString SculptTool::remade(const Remeshed &made, const PolyMesh &mesh) {
    if (!made.ok())
        return made.why;
    return m_backend->setMesh(m_id, mesh) ? QString() : QString("open");
}

QString SculptTool::remesh(double size) {
    sync();
    const SceneObject *stored = m_backend ? m_backend->sculptedStored() : nullptr;
    if (!stored || m_stroking || m_id < 0)
        return "open";
    if (m_notes.contains("flat"))
        return "flat";
    Remeshed made;
    const ShapeResult result = shapedAtScale(*stored, [&](const PolyMesh &mesh) {
        made = remeshed(mesh, float(size));
        ShapeResult shape;
        shape.mesh = made.mesh;
        shape.error = made.error;
        return shape;
    });
    if (!result.ok() && made.ok())
        return "open";
    return remade(made, result.mesh);
}

QString SculptTool::simplify(int faces) {
    sync();
    const SceneObject *stored = m_backend ? m_backend->sculptedStored() : nullptr;
    if (!stored || m_stroking || m_id < 0)
        return "open";
    if (m_notes.contains("flat"))
        return "flat";
    Remeshed made;
    const ShapeResult result = shapedAtScale(*stored, [&](const PolyMesh &mesh) {
        made = simplified(mesh, faces);
        ShapeResult shape;
        shape.mesh = made.mesh;
        shape.error = made.error;
        return shape;
    });
    if (!result.ok() && made.ok())
        return "open";
    return remade(made, result.mesh);
}

void SculptTool::clearMask() {
    sync();
    if (!masked() || m_stroking)
        return;
    PolyMesh mesh = m_backend->sculptedStored()->mesh;
    putMask(&mesh, {});
    m_backend->setMesh(m_id, mesh);
}
