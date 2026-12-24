#include <algorithm>
#include <cmath>

#include "backend.h"
#include "curve.h"
#include "meshes.h"

// Backend's curves: the ones a pipe or a rail is made from (see curve.h), and
// what edit mode does to their points.

const Curve *Backend::editCurve() const {
    const SceneObject *object = editedStored();
    return object ? object->mesh.curve.get() : nullptr;
}

bool Backend::setCurve(int id, const Curve &curve) { return setMadeMesh(id, curveMesh(curve)); }

bool Backend::setMadeMesh(int id, const PolyMesh &mesh) {
    const int row = rowOf(id);
    if (row < 0 || !m_objects[row].hasMesh() || mesh.isEmpty())
        return false;
    finishDrag();
    if (std::as_const(m_objects)[row].mesh == mesh)
        return true;
    const Snapshot before = snapshot();
    m_objects[row].mesh = mesh;
    changed(row);
    record(before);
    return true;
}

void Backend::previewCurve(int id, const Curve &curve) {
    const int row = rowOf(id);
    const PolyMesh mesh = curveMesh(curve);
    if (row < 0 || mesh.isEmpty())
        return;
    beginDrag({id});
    if (std::as_const(m_objects)[row].mesh == mesh)
        return;
    m_objects[row].mesh = mesh;
    changed(row);
    updateDirty();
}

QSet<int> Backend::chosenPoints() const {
    QSet<int> points;
    if (editCurve())
        for (int control : m_elements.vertices)
            if (control % 3 == PointPart)
                points << control / 3;
    return points;
}

QVariantMap Backend::curve() const {
    const int row = rowOf(m_selectedId);
    if (row < 0 || !m_objects[row].mesh.curve)
        return {};
    const Curve &curve = *m_objects[row].mesh.curve;
    QVariantMap map{{"radius", curve.radius},
                    {"sides", curve.sides},
                    {"steps", curve.steps},
                    {"closed", curve.closed},
                    {"own", !curve.profile.isEmpty()},
                    {"points", int(curve.points.size())},
                    {"length", curveLength(curve)},
                    {"folds", !curveFolds(curve).isEmpty()}};
    if (!m_editing)
        return map;
    const QSet<int> chosen = chosenPoints();
    map.insert("chosen", int(chosen.size()));
    if (chosen.isEmpty())
        return map;
    // The first one's, where they differ.
    const CurvePoint &first = curve.points[*std::min_element(chosen.cbegin(), chosen.cend())];
    map.insert("size", first.size);
    map.insert("tilt", first.tilt);
    map.insert("corner", std::all_of(chosen.cbegin(), chosen.cend(), [&](int point) { return curve.points[point].handles == CurvePoint::Corner; }));
    return map;
}

// A finished change to the edited curve, as one step, with the controls it
// leaves chosen: a copy, as they may be the ones chosen now, which this
// replaces. False, with nothing done, for one that makes no shape.
bool Backend::setEditedCurve(const Curve &curve, QSet<int> controls) {
    const int row = rowOf(editId());
    const PolyMesh mesh = curveMesh(curve);
    if (row < 0 || mesh.isEmpty() || curve.points.size() > Curve::maxPoints)
        return false;
    finishDrag();
    if (std::as_const(m_objects)[row].mesh == mesh)
        return false;
    const Snapshot before = snapshot();
    m_objects[row].mesh = mesh;
    m_elements = {};
    m_elements.vertices = controls;
    changed(row);
    record(before);
    return true;
}

bool Backend::setCurveValue(int id, const QString &field, double value) {
    const int row = rowOf(id);
    if (row < 0 || !m_objects[row].mesh.curve || !std::isfinite(value))
        return false;
    Curve curve = *m_objects[row].mesh.curve;
    if (field == "radius") {
        curve.radius = std::clamp(float(value), Curve::minRadius, Curve::maxRadius);
    } else if (field == "sides") {
        curve.sides = int(std::clamp(std::round(value), double(Curve::minSides), double(Curve::maxSides)));
    } else if (field == "steps") {
        curve.steps = int(std::clamp(std::round(value), 1.0, double(Curve::maxSteps)));
    } else if ((field == "size" || field == "tilt") && id == editId()) {
        for (int point : chosenPoints()) {
            if (field == "size")
                curve.points[point].size = std::clamp(float(value), 0.0f, CurvePoint::maxSize);
            else
                curve.points[point].tilt = std::clamp(float(value), -CurvePoint::maxTilt, CurvePoint::maxTilt);
        }
    } else {
        return false;
    }
    return setCurve(id, curve);
}

bool Backend::toggleCurveClosed() {
    const int row = rowOf(m_selectedId);
    if (row < 0 || !m_objects[row].mesh.curve)
        return false;
    Curve curve = *m_objects[row].mesh.curve;
    curve.closed = !curve.closed;
    return setCurve(m_selectedId, curve);
}

bool Backend::toggleCurveCorners() {
    const QSet<int> chosen = chosenPoints();
    if (chosen.isEmpty())
        return false;
    Curve curve = *editCurve();
    const bool corners = std::all_of(chosen.cbegin(), chosen.cend(), [&](int point) { return curve.points[point].handles == CurvePoint::Corner; });
    for (int point : chosen) {
        curve.points[point].handles = corners ? CurvePoint::Smooth : CurvePoint::Corner;
        curve.points[point].in = curve.points[point].out = {};
    }
    return setEditedCurve(curve, m_elements.vertices);
}

// The chosen points go; where only handles are chosen, those points are
// smooth again.
bool Backend::deleteCurvePoints() {
    Curve curve = *editCurve();
    const QSet<int> chosen = chosenPoints();
    if (chosen.isEmpty()) {
        for (int control : std::as_const(m_elements.vertices)) {
            CurvePoint &point = curve.points[control / 3];
            point.handles = CurvePoint::Smooth;
            point.in = point.out = {};
        }
        return setEditedCurve(curve, {});
    }
    for (int point = int(curve.points.size()) - 1; point >= 0; --point)
        if (chosen.contains(point))
            curve.points.removeAt(point);
    return setEditedCurve(curve, {});
}

// A point more in the middle of each piece between two chosen points, or by
// the one chosen: after it, or before it when it is the last.
bool Backend::splitChosenPieces() {
    const QSet<int> chosen = chosenPoints();
    if (chosen.isEmpty())
        return false;
    const Curve &start = *editCurve();
    const int count = int(start.points.size()), pieces = start.closed ? count : count - 1;
    QVector<int> split;
    if (chosen.size() == 1)
        split << std::min(*chosen.cbegin(), pieces - 1);
    else
        for (int piece = 0; piece < pieces; ++piece)
            if (chosen.contains(piece) && chosen.contains((piece + 1) % count))
                split << piece;
    if (split.isEmpty())
        return false;
    Curve curve = start;
    // From the end, so those still to come keep their numbers.
    for (qsizetype i = split.size() - 1; i >= 0; --i)
        curve = withPointAfter(curve, split[i]);
    QSet<int> made;
    for (int i = 0; i < split.size(); ++i)
        made << 3 * (split[i] + 1 + i);
    return setEditedCurve(curve, made);
}

bool Backend::splitCurve(int point, float along) {
    const Curve *start = editCurve();
    if (!start)
        return false;
    const Curve curve = withPointAfter(*start, point, along);
    return curve.points.size() > start->points.size() && setEditedCurve(curve, {3 * (point + 1)});
}

bool Backend::extendCurve(const QVector3D &at) {
    const Curve *start = editCurve();
    if (!start || start->closed)
        return false;
    Curve curve = *start;
    const bool before = chosenPoints() == QSet<int>{0};
    CurvePoint point = before ? curve.points.first() : curve.points.last();
    point.at = at;
    point.handles = point.handles == CurvePoint::Corner ? CurvePoint::Corner : CurvePoint::Smooth;
    point.in = point.out = {};
    curve.points.insert(before ? 0 : curve.points.size(), point);
    return setEditedCurve(curve, {before ? 0 : 3 * int(curve.points.size() - 1)});
}

// A point more at the end that is chosen, on the old one until the drag this
// leaves open takes it away.
bool Backend::extrudeCurve() {
    const QSet<int> chosen = chosenPoints();
    Curve curve = *editCurve();
    const int last = int(curve.points.size()) - 1, id = editId();
    const bool after = chosen.contains(last);
    if (curve.closed || last + 1 >= Curve::maxPoints || (!after && !chosen.contains(0)))
        return false;
    CurvePoint point = curve.points[after ? last : 0];
    if (point.handles == CurvePoint::Free)
        point.handles = CurvePoint::Smooth;
    point.in = point.out = {};
    curve.points.insert(after ? last + 1 : 0, point);
    const PolyMesh mesh = curveMesh(curve);
    if (mesh.isEmpty())
        return false;
    beginDrag({id});
    m_objects[rowOf(id)].mesh = mesh;
    m_elements = {};
    m_elements.vertices = {after ? 3 * (last + 1) : 0};
    changed(rowOf(id));
    updateDirty();
    return true;
}

bool Backend::curveToMesh(int id) {
    const int row = rowOf(id);
    return row >= 0 && std::as_const(m_objects)[row].mesh.curve && forgetSource(row);
}

bool Backend::forgetSource(int row) {
    finishDrag();
    const Snapshot before = snapshot();
    if (m_objects[row].id == editId())
        m_elements = {};
    m_objects[row].mesh.makePlain();
    changed(row);
    record(before);
    return true;
}
