#include "transformtool.h"

#include <QLineF>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <optional>

#include "backend.h"
#include "picking.h"

namespace {

const SceneObject *findObject(const Backend *backend, int id) {
    if (!backend)
        return nullptr;
    for (const SceneObject &object : backend->objects())
        if (object.id == id)
            return &object;
    return nullptr;
}

std::optional<QVector3D> hitPlane(const Ray &ray, const QVector3D &point, const QVector3D &normal) {
    const float facing = QVector3D::dotProduct(ray.direction, normal);
    if (std::abs(facing) < 1e-6f)
        return std::nullopt;
    const float t = QVector3D::dotProduct(point - ray.origin, normal) / facing;
    if (t < 0)
        return std::nullopt;
    return ray.origin + ray.direction * t;
}

// A camera's gizmo is as wide as the render.
float renderAspect(const Backend *backend) { return float(backend->renderWidth()) / float(backend->renderHeight()); }

float roundTo(float value, float step) { return std::round(value / step) * step; }

// Euler angles drift into float noise when they go through a quaternion;
// a thousandth of a degree is finer than anyone can see or type.
QVector3D tidyAngles(QVector3D angles) {
    for (int i = 0; i < 3; ++i) {
        float a = std::round(float(std::remainder(angles[i], 360.0f)) * 1000) / 1000;
        angles[i] = a == -180 ? 180 : (a == 0 ? 0 : a);
    }
    return angles;
}

} // namespace

TransformTool::TransformTool(QObject *parent) : QObject(parent) {}

void TransformTool::setCamera(OrbitCamera *camera) {
    if (camera == m_camera)
        return;
    m_camera = camera;
    emit cameraChanged();
}

QObject *TransformTool::scene() const { return m_backend; }
Backend *TransformTool::backend() const { return m_backend; }

void TransformTool::setScene(QObject *scene) {
    auto *backend = qobject_cast<Backend *>(scene);
    if (backend == m_backend)
        return;
    if (m_backend)
        disconnect(m_backend, nullptr, this, nullptr);
    finish();
    m_backend = backend;
    if (backend) {
        // A transform belongs to the objects it began on. Selecting others
        // puts them back; removing one (or opening another scene) just ends
        // the transform, as there is nothing left to put back.
        connect(backend, &Backend::selectionChanged, this, [this] {
            if (m_mode.isEmpty())
                return;
            if (m_edit ? m_backend->selectedId() != m_id : m_backend->selectedIds() != transformedIds())
                cancel();
        });
        // A transform of elements ends with edit mode, and one of the
        // object doesn't carry into it.
        connect(backend, &Backend::editingChanged, this, [this] {
            if (!m_mode.isEmpty() && m_backend->editing() != m_edit)
                cancel();
        });
        connect(backend, &QAbstractItemModel::rowsRemoved, this, &TransformTool::sceneChangedUnderneath);
        // A whole new scene may reuse the id for another object, which must
        // not be given this one's old transform.
        connect(backend, &QAbstractItemModel::modelReset, this, &TransformTool::finish);
        // Another edit mid-transform (a swatch) makes the drag so far a step
        // of its own, so the transform ends there: carrying on would make a
        // second step that Escape could only take back to the first.
        connect(backend, &Backend::undoChanged, this, [this] {
            if (!m_mode.isEmpty())
                finish();
        });
    }
    emit sceneChanged();
}

QList<int> TransformTool::transformedIds() const {
    QList<int> ids;
    for (const ObjectPlacement &start : m_starts)
        ids << start.id;
    return ids;
}

void TransformTool::sceneChangedUnderneath() {
    if (m_mode.isEmpty())
        return;
    const QList<int> ids = m_edit ? QList<int>{m_id} : transformedIds();
    if (std::any_of(ids.cbegin(), ids.cend(), [this](int id) { return !findObject(m_backend, id); }))
        finish();
}

int TransformTool::objectAt(const QPointF &pixel) const {
    if (!m_backend || !m_camera)
        return -1;
    return pickObject(m_backend->objects(), *m_camera, pixel, renderAspect(m_backend));
}

int TransformTool::pick(const QPointF &pixel, bool toggle) {
    if (!m_backend || !m_camera)
        return -1;
    const int id = objectAt(pixel);
    if (!toggle)
        m_backend->select(id);
    else if (id >= 0)
        m_backend->toggleSelected(id);
    return id;
}

int TransformTool::boxSelect(const QPointF &from, const QPointF &to, bool extend) {
    if (!m_backend || !m_camera)
        return 0;
    const QList<int> ids = objectsInRect(m_backend->objects(), *m_camera, QRectF(from, to), renderAspect(m_backend));
    m_backend->selectObjects(ids, extend);
    return int(ids.size());
}

QVector3D TransformTool::dropPoint(const QPointF &pixel) const {
    if (!m_camera)
        return {0, 0.5f, 0};
    const QVector3D ground = m_camera->groundPoint(pixel);
    return {ground.x(), 0.5f, ground.z()};
}

int TransformTool::pickElement(const QPointF &pixel, bool toggle) {
    if (!m_backend || !m_camera)
        return -1;
    const SceneObject *object = m_backend->editObject();
    if (!object)
        return -1;
    int index = -1;
    switch (m_backend->elementModeValue()) {
    case Backend::VertexMode: index = pickVertex(*object, *m_camera, pixel); break;
    case Backend::EdgeMode: index = pickEdge(*object, *m_camera, pixel); break;
    case Backend::FaceMode: index = pickFace(*object, *m_camera, pixel); break;
    }
    if (index >= 0 || !toggle)
        m_backend->selectElement(index, toggle);
    return index;
}

// Fits these objects in the view, or the empty scene's middle.
void TransformTool::frameObjects(const QVector<SceneObject> &objects) {
    auto sphere = [](const SceneObject &object) {
        // An empty mesh still has a place, and is framed as a small one; a
        // light or a camera as a little more, so there is room around it
        // to see which way it points.
        const auto [center, radius] = boundingSphere(object);
        return qMakePair(center, qMax(radius, object.hasMesh() ? 0.25f : 1.0f));
    };
    if (objects.isEmpty()) {
        m_camera->frame({0, 0.5f, 0}, 2.5);
        return;
    }
    if (objects.size() == 1) {
        const auto [center, radius] = sphere(objects.first());
        m_camera->frame(center, radius);
        return;
    }
    // Every object's sphere, inside one around the middle of their box.
    QVector3D low = sphere(objects.first()).first, high = low;
    for (const SceneObject &object : std::as_const(objects)) {
        const auto [center, radius] = sphere(object);
        const QVector3D r(radius, radius, radius);
        low = QVector3D(qMin(low.x(), center.x() - r.x()), qMin(low.y(), center.y() - r.y()), qMin(low.z(), center.z() - r.z()));
        high = QVector3D(qMax(high.x(), center.x() + r.x()), qMax(high.y(), center.y() + r.y()), qMax(high.z(), center.z() + r.z()));
    }
    const QVector3D middle = (low + high) / 2;
    float radius = 0;
    for (const SceneObject &object : std::as_const(objects)) {
        const auto [center, r] = sphere(object);
        radius = qMax(radius, (center - middle).length() + r);
    }
    m_camera->frame(middle, radius);
}

// Home: the first view's angle again, backed off until every object on
// show fits.
void TransformTool::frameAll() {
    if (!m_backend || !m_camera)
        return;
    m_camera->reset();
    QVector<SceneObject> objects;
    for (const SceneObject &object : m_backend->objects())
        if (object.visible)
            objects << object;
    if (!objects.isEmpty())
        frameObjects(objects);
}

void TransformTool::frameSelected() {
    if (!m_backend || !m_camera)
        return;
    if (const SceneObject *object = m_backend->editObject(); object && m_backend->hasElements()) {
        const QMatrix4x4 placement = objectTransform(*object);
        const QSet<int> vertices = m_backend->coveredVertices();
        QVector3D low = placement.map(object->mesh.vertices[*vertices.cbegin()]), high = low;
        for (int v : vertices) {
            const QVector3D p = placement.map(object->mesh.vertices[v]);
            low = QVector3D(qMin(low.x(), p.x()), qMin(low.y(), p.y()), qMin(low.z(), p.z()));
            high = QVector3D(qMax(high.x(), p.x()), qMax(high.y(), p.y()), qMax(high.z(), p.z()));
        }
        m_camera->frame((low + high) / 2, qMax(0.25f, (high - low).length() / 2));
        return;
    }
    // The selected objects, or failing those every one on show.
    QVector<SceneObject> objects;
    for (const SceneObject &object : m_backend->objects())
        if (m_backend->isSelected(object.id))
            objects << object;
    if (objects.isEmpty()) {
        for (const SceneObject &object : m_backend->objects())
            if (object.visible)
                objects << object;
    }
    frameObjects(objects);
}

bool TransformTool::begin(const QString &mode, const QPointF &pointer, bool pointerKnown) {
    if (mode != "grab" && mode != "rotate" && mode != "scale")
        return false;
    if (!m_backend || !m_camera)
        return false;
    const int id = m_backend->selectedId();
    const SceneObject *object = findObject(m_backend, id);
    if (!object)
        return false;
    const bool edit = m_backend->editing();
    const QSet<int> vertices = edit ? m_backend->coveredVertices() : QSet<int>();
    if (edit && vertices.isEmpty())
        return false;
    const QList<int> ids = m_backend->selectedIds();
    // Scaling means nothing to lights and cameras: S on those alone is
    // inert, and among meshes they only keep their distance.
    if (mode == "scale" && !edit && std::none_of(ids.cbegin(), ids.cend(), [this](int selected) {
            const SceneObject *o = findObject(m_backend, selected);
            return o && o->hasMesh();
        }))
        return false;

    if (!m_mode.isEmpty() && edit == m_edit && (edit ? id == m_id : ids == transformedIds())) {
        // Switching mode starts over from where the objects were.
        if (m_edit)
            m_backend->previewMesh(m_id, m_startMesh);
        else
            m_backend->previewTransforms(m_starts);
    } else {
        if (!m_mode.isEmpty())
            cancel();
        m_id = edit ? id : -1;
        m_edit = edit;
        if (edit) {
            // The elements turn and scale about their centre in the scene.
            m_startMesh = object->mesh;
            m_vertices = QVector<int>(vertices.cbegin(), vertices.cend());
            std::sort(m_vertices.begin(), m_vertices.end());
            m_placement = objectTransform(*object);
            QVector3D sum;
            for (int v : std::as_const(m_vertices))
                sum += m_placement.map(m_startMesh.vertices[v]);
            m_startPosition = sum / float(m_vertices.size());
        } else {
            // The objects turn and scale about the middle of their
            // positions, which for one object is its own.
            m_starts.clear();
            QVector3D sum;
            for (int selected : ids) {
                const SceneObject *o = findObject(m_backend, selected);
                m_starts << ObjectPlacement{o->id, o->position, o->rotation, o->scale};
                sum += o->position;
            }
            m_startPosition = m_starts.size() == 1 ? m_starts.first().position : sum / float(m_starts.size());
        }
    }
    m_mode = mode;
    m_axis.clear();
    m_pointerKnown = false;
    m_turned = 0;
    m_snap = false;
    if (pointerKnown)
        move(pointer);
    emit modeChanged();
    return true;
}

void TransformTool::move(const QPointF &pointer, bool snap) {
    if (m_mode.isEmpty() || !m_camera)
        return;
    const QPointF center = m_camera->project(m_startPosition);
    auto angleAt = [center](const QPointF &p) { return qRadiansToDegrees(std::atan2(center.y() - p.y(), p.x() - center.x())); };
    if (!m_pointerKnown) {
        m_pointerKnown = true;
        m_startPointer = m_pointer = pointer;
        m_lastAngle = angleAt(pointer);
        return;
    }
    m_pointer = pointer;
    m_snap = snap;
    // Counted through whole turns, so circling the object twice turns it
    // twice rather than jumping back at the half turn.
    const double angle = angleAt(pointer);
    m_turned += std::remainder(angle - m_lastAngle, 360.0);
    m_lastAngle = angle;
    apply();
}

void TransformTool::toggleAxis(const QString &axis) {
    if (m_mode.isEmpty() || (axis != "x" && axis != "y" && axis != "z"))
        return;
    m_axis = m_axis == axis ? QString() : axis;
    emit modeChanged();
    if (m_pointerKnown)
        apply();
}

QVector3D TransformTool::axisVector() const {
    if (m_axis == "x")
        return {1, 0, 0};
    if (m_axis == "y")
        return {0, 1, 0};
    if (m_axis == "z")
        return {0, 0, 1};
    if (m_axis == "normal")
        return m_normal;
    return {};
}

// Everything is worked out from where the transform began and where the
// pointer is now, never step by step, so locking an axis or snapping again
// gives the same answer as having done it from the start.
void TransformTool::apply() {
    if (!m_backend || !m_camera || m_mode.isEmpty())
        return;
    QVector<ObjectPlacement> placements = m_starts;
    const QVector3D axis = axisVector();
    const bool locked = !m_axis.isEmpty();
    const QVector3D forward = m_camera->forward();

    if (m_mode == "grab") {
        // The pointer drags the object across a plane through it: facing
        // the camera when free, and holding the locked axis otherwise, as
        // square to the view as a plane holding that axis can be.
        QVector3D normal = forward;
        if (locked)
            normal = QVector3D::crossProduct(axis, QVector3D::crossProduct(forward, axis));
        QVector3D delta;
        if (normal.length() > 0.05f) {
            normal.normalize();
            const auto from = hitPlane(m_camera->ray(m_startPointer), m_startPosition, normal);
            const auto to = hitPlane(m_camera->ray(m_pointer), m_startPosition, normal);
            if (!from || !to)
                return;
            delta = *to - *from;
            if (locked)
                delta = axis * QVector3D::dotProduct(delta, axis);
        } else {
            // The axis points straight at the viewer, so no plane holds it
            // usefully: moving the pointer up brings the object nearer.
            const float depth = (m_startPosition - m_camera->position()).length();
            const double perPixel = 2 * depth * std::tan(qDegreesToRadians(m_camera->fieldOfView()) / 2) / m_camera->viewHeight();
            const float toward = QVector3D::dotProduct(axis, forward) > 0 ? -1 : 1;
            delta = axis * float((m_startPointer.y() - m_pointer.y()) * perPixel) * toward;
        }
        if (m_snap && locked)
            delta = axis * roundTo(QVector3D::dotProduct(delta, axis), gridStep);
        else if (m_snap)
            delta = QVector3D(roundTo(delta.x(), gridStep), roundTo(delta.y(), gridStep), roundTo(delta.z(), gridStep));
        if (m_edit) {
            applyToMesh(delta, {}, 1);
            return;
        }
        if (!delta.isNull())
            for (ObjectPlacement &placement : placements)
                placement.position += delta;
    } else if (m_mode == "rotate") {
        float degrees = float(m_turned);
        if (m_snap)
            degrees = roundTo(degrees, angleStep);
        // Turning the pointer counterclockwise around the object turns the
        // object counterclockwise as seen from here, about whichever way the
        // axis points.
        const QVector3D toViewer = (m_camera->position() - m_startPosition).normalized();
        QVector3D around = locked ? axis : toViewer;
        if (locked && QVector3D::dotProduct(axis, toViewer) < 0)
            degrees = -degrees;
        if (m_edit) {
            applyToMesh({}, QQuaternion::fromAxisAndAngle(around, degrees), 1);
            return;
        }
        // Nothing turned leaves every object exactly where it began, so a
        // transform confirmed without moving makes no step.
        if (degrees != 0) {
            const QQuaternion turn = QQuaternion::fromAxisAndAngle(around, degrees);
            for (ObjectPlacement &placement : placements) {
                // Each object swings about the centre as well as turning.
                if (placement.position != m_startPosition)
                    placement.position = m_startPosition + turn.rotatedVector(placement.position - m_startPosition);
                // Node.eulerRotation turns about Z, then X, then Y, all in
                // the scene's axes. So a turn about Y is always just a change
                // in the Y angle, a turn about X is one when the object isn't
                // turned about Y, and a turn about Z when it is turned about
                // Z alone. Keeping to one angle then keeps the numbers the
                // user sees as they'd expect, rather than an equivalent but
                // strange three.
                QVector3D &rotation = placement.rotation;
                const QVector3D r = rotation;
                const int index = m_axis == "x" ? 0 : (m_axis == "y" ? 1 : 2);
                const bool simple = locked
                    && (index == 1 || (index == 0 && r.y() == 0) || (index == 2 && r.x() == 0 && r.y() == 0));
                if (simple) {
                    rotation[index] += degrees;
                    rotation = tidyAngles(rotation);
                } else {
                    rotation = tidyAngles((turn * QQuaternion::fromEulerAngles(r)).toEulerAngles());
                }
            }
        }
    } else if (m_mode == "scale") {
        // The pointer's distance from the object's center on screen,
        // against where it began. A pointer that began right on the center
        // would divide by nothing, so distances count from a few pixels out.
        const QPointF center = m_camera->project(m_startPosition);
        const double from = qMax(10.0, QLineF(center, m_startPointer).length());
        const double to = qMax(10.0, QLineF(center, m_pointer).length());
        float factor = float(to / from);
        if (m_snap)
            factor = qMax(scaleStep, roundTo(factor, scaleStep));
        if (m_edit) {
            applyToMesh({}, {}, factor);
            return;
        }
        if (factor != 1) {
            const int index = m_axis == "x" ? 0 : (m_axis == "y" ? 1 : 2);
            for (ObjectPlacement &placement : placements) {
                // Each object's distance from the centre scales with it, along
                // the locked axis only when one is.
                if (placement.position != m_startPosition) {
                    const QVector3D offset = placement.position - m_startPosition;
                    placement.position = m_startPosition
                        + (locked ? offset + axis * ((factor - 1) * QVector3D::dotProduct(offset, axis)) : offset * factor);
                }
                if (locked)
                    placement.scale[index] *= factor;
                else
                    placement.scale *= factor;
            }
        }
    }
    m_backend->previewTransforms(placements);
}

// Moves the selected vertices in the scene, about the centre they began at,
// and back into the object's own space. Scaling with an axis locked
// stretches along that axis only. Nothing moved leaves the mesh exactly as
// it was, so a transform confirmed without moving makes no step.
void TransformTool::applyToMesh(const QVector3D &delta, const QQuaternion &turn, float factor) {
    if (delta.isNull() && turn.isIdentity() && factor == 1) {
        m_backend->previewMesh(m_id, m_startMesh);
        return;
    }
    bool invertible = false;
    const QMatrix4x4 back = m_placement.inverted(&invertible);
    // An object scaled to nothing along an axis has nowhere to put them.
    if (!invertible)
        return;
    const QVector3D axis = axisVector();
    PolyMesh mesh = m_startMesh;
    for (int v : std::as_const(m_vertices)) {
        QVector3D offset = m_placement.map(m_startMesh.vertices[v]) - m_startPosition;
        if (factor != 1)
            offset = axis.isNull() ? offset * factor : offset + axis * ((factor - 1) * QVector3D::dotProduct(offset, axis));
        offset = turn.rotatedVector(offset);
        mesh.vertices[v] = back.map(m_startPosition + offset + delta);
    }
    m_backend->previewMesh(m_id, mesh);
}

bool TransformTool::extrude(const QPointF &pointer, bool pointerKnown) {
    if (!m_backend || !m_camera || !m_mode.isEmpty() || !m_backend->editing())
        return false;
    QVector3D normal;
    const int id = m_backend->editId();
    if (!m_backend->extrude(&normal))
        return false;
    if (!begin("grab", pointer, pointerKnown)) {
        m_backend->cancelTransform(id);
        return false;
    }
    if (!normal.isNull()) {
        // Normals go into the scene by the inverse transpose, so faces on a
        // squashed object still move straight out of them.
        bool invertible = false;
        const QMatrix4x4 inverse = m_placement.inverted(&invertible);
        const QVector3D world = invertible ? inverse.transposed().mapVector(normal) : m_placement.mapVector(normal);
        if (world.lengthSquared() > 1e-12f) {
            m_normal = world.normalized();
            m_axis = "normal";
            emit modeChanged();
            if (m_pointerKnown)
                apply();
        }
    }
    return true;
}

void TransformTool::confirm() {
    if (m_mode.isEmpty())
        return;
    const int id = m_id;
    const bool edit = m_edit;
    finish();
    if (!m_backend)
        return;
    if (edit)
        m_backend->commitTransform(id);
    else
        m_backend->commitTransforms();
}

void TransformTool::cancel() {
    if (m_mode.isEmpty())
        return;
    const int id = m_id;
    const bool edit = m_edit;
    const PolyMesh startMesh = m_startMesh;
    const QVector<ObjectPlacement> starts = m_starts;
    finish();
    // Put back by hand first: cancelTransform() does the same, and showing
    // the start again keeps the scene right whatever state its undo is in.
    // An extrusion goes back further than the start, to before it.
    if (!m_backend)
        return;
    if (edit && findObject(m_backend, id)) {
        m_backend->previewMesh(id, startMesh);
        m_backend->cancelTransform(id);
    } else if (!edit) {
        m_backend->previewTransforms(starts);
        m_backend->cancelTransforms();
    }
}

void TransformTool::finish() {
    const bool active = !m_mode.isEmpty();
    m_mode.clear();
    m_axis.clear();
    m_id = -1;
    m_starts.clear();
    m_edit = false;
    m_startMesh = {};
    m_vertices.clear();
    m_pointerKnown = false;
    if (active)
        emit modeChanged();
}
