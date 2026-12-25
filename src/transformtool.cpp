#include "transformtool.h"

#include "modelling.h"

#include <QLineF>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <optional>

#include "backend.h"
#include "curve.h"
#include "picking.h"

namespace {

const SceneObject *findObject(const Backend *backend, int id) {
    if (!backend)
        return nullptr;
    // Asked of each selected object at every step, so not by a walk.
    const int row = backend->rowOf(id);
    return row < 0 ? nullptr : &backend->objects()[row];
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
    if (const Curve *curve = m_backend->editCurve()) {
        index = pickCurveControl(*object, *curve, m_backend->elements().vertices, *m_camera, pixel);
        if (index >= 0 || !toggle)
            m_backend->selectElement(index, toggle);
        return index;
    }
    switch (m_backend->elementModeValue()) {
    case Backend::VertexMode: index = pickVertex(*object, *m_camera, pixel); break;
    case Backend::EdgeMode: index = pickEdge(*object, *m_camera, pixel); break;
    case Backend::FaceMode: index = pickFace(*object, *m_camera, pixel); break;
    }
    if (index >= 0 || !toggle)
        m_backend->selectElement(index, toggle);
    return index;
}

bool TransformTool::isChosen(const QPointF &pixel) const {
    const SceneObject *object = m_backend && m_camera ? m_backend->editObject() : nullptr;
    const Curve *curve = object ? m_backend->editCurve() : nullptr;
    if (!curve)
        return false;
    const QSet<int> &chosen = m_backend->elements().vertices;
    return chosen.contains(pickCurveControl(*object, *curve, chosen, *m_camera, pixel));
}

bool TransformTool::addCurvePoint(const QPointF &pixel) {
    const SceneObject *object = m_backend && m_camera && m_mode.isEmpty() ? m_backend->editObject() : nullptr;
    const Curve *curve = object ? m_backend->editCurve() : nullptr;
    if (!curve)
        return false;
    float along = 0;
    if (const int piece = pickCurvePiece(*object, *curve, *m_camera, pixel, &along); piece >= 0)
        return m_backend->splitCurve(piece, along);
    bool invertible = false;
    const QMatrix4x4 placement = objectTransform(*object), back = placement.inverted(&invertible);
    if (!invertible || curve->closed)
        return false;
    const bool before = m_backend->elements().vertices == QSet<int>{0};
    const QVector3D end = placement.map((before ? curve->points.first() : curve->points.last()).at);
    const auto at = hitPlane(m_camera->ray(pixel), end, m_camera->forward());
    return at && m_backend->extendCurve(back.map(*at));
}

// Fits these objects in the view, or the empty scene's middle.
void TransformTool::frameObjects(const QVector<SceneObject> &objects) {
    auto sphere = [](const SceneObject &object) {
        // An empty mesh still has a place, and is framed as a small one; a
        // light or a camera as a little more, so there is room around it
        // to see which way it points.
        const auto [center, radius] = boundingSphere(object);
        if (object.isBone()) {
            const QVector3D along = boneTail(object.position, object.rotation, object.scale, object.length) - object.position;
            return qMakePair(object.position + along / 2, qMax(along.length() / 2, 0.05f));
        }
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
        const Curve *curve = m_backend->editCurve();
        const QVector<QVector3D> places = curve ? curveControls(*curve) : object->mesh.vertices;
        QVector3D low = placement.map(places[*vertices.cbegin()]), high = low;
        for (int v : vertices) {
            const QVector3D p = placement.map(places[v]);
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
    const bool ofSection = mode == "size" || mode == "tilt";
    if (mode != "grab" && mode != "rotate" && mode != "scale" && !ofSection)
        return false;
    if (!m_backend || !m_camera)
        return false;
    // Only a curve's points have a section to turn or make thicker.
    if (ofSection && (!m_backend->editCurve() || m_backend->curve().value("chosen").toInt() == 0))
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
            return o && o->hasScale();
        }))
        return false;

    // A shape being drawn out isn't a transform that can change its kind.
    if (shaping())
        cancel();

    if (!m_mode.isEmpty() && edit == m_edit && (edit ? id == m_id : ids == transformedIds())) {
        // Switching mode starts over from where the objects were.
        showStart();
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
            const QVector<QVector3D> places = m_startMesh.curve ? curveControls(*m_startMesh.curve) : m_startMesh.vertices;
            QVector3D sum;
            for (int v : std::as_const(m_vertices))
                sum += m_placement.map(places[v]);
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
    setTyped({});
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
    if (m_mode.isEmpty() || shaping() || m_mode == "size" || m_mode == "tilt" || (axis != "x" && axis != "y" && axis != "z"))
        return;
    m_axis = m_axis == axis ? QString() : axis;
    if (m_axis.isEmpty() && m_mode == "grab" && !m_typed.isEmpty())
        setTyped({});
    emit modeChanged();
    if (m_pointerKnown || typedAmount())
        apply();
}

void TransformTool::setTyped(const QString &typed) {
    if (typed == m_typed)
        return;
    m_typed = typed;
    emit typedChanged();
}

std::optional<float> TransformTool::typedAmount() const {
    bool number = false;
    const float amount = m_typed.toFloat(&number);
    return number ? std::optional(amount) : std::nullopt;
}

void TransformTool::type(const QString &key) {
    if (m_mode.isEmpty())
        return;
    QString typed = m_typed;
    if (key == "back")
        typed.chop(1);
    else if (key == "-" && m_mode != "scale" && m_mode != "size" && !shaping())
        typed = typed.startsWith('-') ? typed.mid(1) : '-' + typed;
    else if ((key == "." || key == ",") && !typed.contains('.') && m_mode != "cut")
        typed += '.';
    else if (key.size() == 1 && key[0] >= '0' && key[0] <= '9' && typed.size() < 12)
        typed += key;
    if (typed == m_typed)
        return;
    if (m_mode == "grab" && m_axis.isEmpty()) {
        m_axis = "x";
        emit modeChanged();
    }
    setTyped(typed);
    if (typedAmount() || m_pointerKnown || shaping()) {
        apply();
    } else if (m_backend) {
        // Nothing says how far: back to where it began.
        showStart();
    }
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
    if (shaping()) {
        applyShape();
        return;
    }
    QVector<ObjectPlacement> placements = m_starts;
    const QVector3D axis = axisVector();
    const bool locked = !m_axis.isEmpty();
    const QVector3D forward = m_camera->forward();
    const std::optional<float> typed = typedAmount();

    if (m_mode == "grab") {
        // The pointer drags the object across a plane through it: facing
        // the camera when free, and holding the locked axis otherwise, as
        // square to the view as a plane holding that axis can be.
        QVector3D normal = forward;
        if (locked)
            normal = QVector3D::crossProduct(axis, QVector3D::crossProduct(forward, axis));
        QVector3D delta;
        if (typed) {
            delta = axis * *typed;
        } else if (normal.length() > 0.05f) {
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
        if (typed)
            ; // Exactly what was typed.
        else if (m_snap && locked)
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
    } else if (m_mode == "rotate" || m_mode == "tilt") {
        float degrees = typed.value_or(float(m_turned));
        if (m_snap && !typed)
            degrees = roundTo(degrees, angleStep);
        if (m_mode == "tilt") {
            applyToSection(1, degrees);
            return;
        }
        // Turning the pointer counterclockwise around the object turns the
        // object counterclockwise as seen from here, about whichever way the
        // axis points.
        const QVector3D toViewer = (m_camera->position() - m_startPosition).normalized();
        QVector3D around = locked ? axis : toViewer;
        // A typed angle is about the axis itself, whichever side it is seen
        // from, so 90 adds 90 to the number shown for it.
        if (locked && !typed && QVector3D::dotProduct(axis, toViewer) < 0)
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
    } else if (m_mode == "scale" || m_mode == "size") {
        // The pointer's distance from the object's center on screen,
        // against where it began. A pointer that began right on the center
        // would divide by nothing, so distances count from a few pixels out.
        const QPointF center = m_camera->project(m_startPosition);
        const double from = qMax(10.0, QLineF(center, m_startPointer).length());
        const double to = qMax(10.0, QLineF(center, m_pointer).length());
        float factor = float(to / from);
        if (typed)
            factor = *typed > 0 || m_edit ? *typed : 1;
        else if (m_snap)
            factor = qMax(scaleStep, roundTo(factor, scaleStep));
        if (m_mode == "size") {
            applyToSection(factor, 0);
            return;
        }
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

// Puts what is dragged back where it began, the drag still open.
void TransformTool::showStart() {
    if (!m_edit)
        m_backend->previewTransforms(m_starts);
    else if (m_startMesh.curve)
        m_backend->previewCurve(m_id, *m_startMesh.curve);
    else
        m_backend->previewMesh(m_id, m_startMesh, true);
}

// A curve's section at the chosen points, so many times as thick as it was
// and turned so much further.
void TransformTool::applyToSection(float factor, float degrees) {
    if (!m_startMesh.curve)
        return;
    Curve curve = *m_startMesh.curve;
    for (int control : std::as_const(m_vertices)) {
        if (control % 3 != PointPart)
            continue;
        CurvePoint &point = curve.points[control / 3];
        point.size = std::clamp(point.size * factor, 0.0f, CurvePoint::maxSize);
        point.tilt = std::clamp(point.tilt + degrees, -CurvePoint::maxTilt, CurvePoint::maxTilt);
    }
    m_backend->previewCurve(m_id, curve);
}

// Moves the selected vertices in the scene, about the centre they began at,
// and back into the object's own space. Scaling with an axis locked
// stretches along that axis only. Nothing moved leaves the mesh exactly as
// it was, so a transform confirmed without moving makes no step.
void TransformTool::applyToMesh(const QVector3D &delta, const QQuaternion &turn, float factor) {
    if (delta.isNull() && turn.isIdentity() && factor == 1) {
        showStart();
        return;
    }
    bool invertible = false;
    const QMatrix4x4 back = m_placement.inverted(&invertible);
    // An object scaled to nothing along an axis has nowhere to put them.
    if (!invertible)
        return;
    const QVector3D axis = axisVector();
    const auto moved = [&](const QVector3D &from) {
        QVector3D offset = m_placement.map(from) - m_startPosition;
        if (factor != 1)
            offset = axis.isNull() ? offset * factor : offset + axis * ((factor - 1) * QVector3D::dotProduct(offset, axis));
        offset = turn.rotatedVector(offset);
        return back.map(m_startPosition + offset + delta);
    };
    if (m_startMesh.curve) {
        const QSet<int> chosen(m_vertices.cbegin(), m_vertices.cend());
        m_backend->previewCurve(m_id, withControlsMoved(*m_startMesh.curve, chosen, moved, delta.isNull()));
        return;
    }
    PolyMesh mesh = m_startMesh;
    for (int v : std::as_const(m_vertices))
        mesh.vertices[v] = moved(m_startMesh.vertices[v]);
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
            m_normal = unitVector(world);
            m_axis = "normal";
            emit modeChanged();
            if (m_pointerKnown)
                apply();
        }
    }
    return true;
}

bool TransformTool::shape(const QString &mode, const QPointF &pointer, bool pointerKnown) {
    if (!m_backend || !m_camera || !m_mode.isEmpty() || !m_backend->editing())
        return false;
    const SceneObject *object = findObject(m_backend, m_backend->editId());
    if (!object || m_backend->editCurve())
        return false;
    m_shapeFaces = mode == "inset" ? m_backend->coveredFaces() : QSet<int>();
    m_shapeEdges = mode == "inset" ? QSet<MeshEdge>() : m_backend->coveredEdges();
    QSet<int> vertices;
    if (mode == "inset") {
        vertices = verticesOf(object->mesh, m_shapeFaces);
    } else if (mode == "bevel") {
        vertices = verticesOf(m_shapeEdges);
    } else if (mode == "cut") {
        if (m_shapeEdges.size() != 1) {
            const int under = pointerKnown ? pickEdge(*object, *m_camera, pointer) : -1;
            const QVector<MeshEdge> edges = meshEdges(object->mesh);
            if (under < 0 || under >= edges.size())
                return false;
            m_shapeEdges = {edges[under]};
        }
        m_cutEdge = *m_shapeEdges.cbegin();
        vertices = {m_cutEdge.a, m_cutEdge.b};
    }
    if (vertices.isEmpty())
        return false;
    m_id = object->id;
    m_edit = true;
    m_startMesh = object->mesh;
    m_vertices = QVector<int>(vertices.cbegin(), vertices.cend());
    m_placement = objectTransform(*object);
    QVector3D sum;
    for (int v : std::as_const(m_vertices))
        sum += m_placement.map(m_startMesh.vertices[v]);
    m_startPosition = sum / float(m_vertices.size());
    m_mode = mode;
    m_axis.clear();
    m_snap = false;
    m_pieces = 1;
    m_amount = 0;
    m_startPointer = m_pointer = pointer;
    m_pointerKnown = pointerKnown;
    setTyped({});
    // Tried at once, so what can't be shaped is refused before it begins: a
    // cut shows where it will go, the others a hair of what they'll do.
    if (!applyShape()) {
        cancel();
        return false;
    }
    emit modeChanged();
    return true;
}

void TransformTool::adjust(int steps) {
    if (m_mode != "bevel" && m_mode != "cut")
        return;
    m_pieces = std::clamp(m_pieces + steps, 1, m_mode == "bevel" ? maxBevelSegments : maxLoopCuts);
    if (m_mode == "cut")
        setTyped({});
    applyShape();
    emit typedChanged();
}

// As apply(), from where it began each time.
bool TransformTool::applyShape() {
    const SceneObject *object = m_backend ? findObject(m_backend, m_id) : nullptr;
    if (!object || !m_camera)
        return false;
    SceneObject start = *object;
    start.mesh = m_startMesh;
    const std::optional<float> typed = typedAmount();
    const QPointF center = m_camera->project(m_startPosition);
    // How far the pointer went, in scene units at the selection's depth.
    const float depth = QVector3D::dotProduct(m_startPosition - m_camera->position(), m_camera->forward());
    const double perPixel = 2 * depth * std::tan(qDegreesToRadians(m_camera->fieldOfView()) / 2) / m_camera->viewHeight();
    const double nearer = QLineF(center, m_startPointer).length() - QLineF(center, m_pointer).length();
    ShapeResult result;
    if (m_mode == "cut") {
        if (typed)
            m_pieces = std::clamp(qRound(*typed), 1, maxLoopCuts);
        // Along the edge as it is drawn, from its middle to an end.
        const QPointF a = m_camera->project(m_placement.map(m_startMesh.vertices[m_cutEdge.a]));
        const QPointF b = m_camera->project(m_placement.map(m_startMesh.vertices[m_cutEdge.b]));
        const QPointF along = b - a, moved = m_pointer - m_startPointer;
        const double length = QPointF::dotProduct(along, along);
        float slide = length > 1 ? float(std::clamp(2 * QPointF::dotProduct(moved, along) / length, -1.0, 1.0)) : 0;
        if (m_snap)
            slide = roundTo(slide, scaleStep);
        result = loopCut(m_startMesh, m_cutEdge, m_pieces, slide);
        m_amount = slide;
    } else {
        float wide = typed.value_or(float(qMax(0.0, (m_mode == "inset" ? nearer : -nearer) * perPixel)));
        if (m_snap && !typed)
            wide = roundTo(wide, shapeStep);
        // Nothing yet is a hair, so the tool has something to show and the
        // selection is already the new faces.
        const float least = 1e-4f * qMax(1.0f, m_placement.mapVector(QVector3D(1, 1, 1)).length());
        const float used = qMax(wide, least);
        result = shapedAtScale(start, [&](const PolyMesh &mesh) {
            return m_mode == "inset" ? insetFaces(mesh, m_shapeFaces, used) : bevelEdges(mesh, m_shapeEdges, used, m_pieces);
        });
        m_amount = wide <= least ? 0 : result.used;
    }
    if (!result.ok())
        return false;
    m_backend->previewShape(result.mesh, result.faces, result.edges);
    emit typedChanged();
    return true;
}

void TransformTool::confirm() {
    // Drawn out to nothing, it leaves nothing behind.
    if ((m_mode == "inset" || m_mode == "bevel") && m_amount <= 0) {
        cancel();
        return;
    }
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
        if (startMesh.curve)
            m_backend->previewCurve(id, *startMesh.curve);
        else
            m_backend->previewMesh(id, startMesh, true);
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
    setTyped({});
    m_id = -1;
    m_starts.clear();
    m_edit = false;
    m_startMesh = {};
    m_shapeFaces.clear();
    m_shapeEdges.clear();
    m_vertices.clear();
    m_pointerKnown = false;
    if (active)
        emit modeChanged();
}
