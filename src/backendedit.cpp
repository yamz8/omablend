#include "backendparts.h"

#include <QSet>
#include <algorithm>

#include "attributes.h"
#include "backend.h"
#include "cuts.h"
#include "meshes.h"
#include "modelling.h"
#include "smoothing.h"

// Backend's edit mode: the points, edges and faces chosen, and what changes
// the mesh they are on.

using namespace backendparts;

// Edit mode.

QString Backend::elementMode() const {
    switch (elementModeValue()) {
    case VertexMode: return "vertex";
    case EdgeMode: return "edge";
    case FaceMode: return "face";
    }
    return {};
}

// As shown, so it is placed where it is drawn; its mesh is the stored one.
const SceneObject *Backend::editObject() const {
    const int row = rowOf(editId());
    return row < 0 ? nullptr : &objects()[row];
}

// The edited object as stored, for its mesh: read the moment it changes,
// before anyone has heard of the change.
const SceneObject *Backend::editedStored() const {
    const int row = rowOf(editId());
    return row < 0 ? nullptr : &m_objects[row];
}

QSet<int> Backend::coveredVertices() const {
    const SceneObject *object = editedStored();
    if (!object)
        return {};
    if (object->mesh.curve)
        return m_elements.vertices;
    switch (m_elementMode) {
    case VertexMode: return m_elements.vertices;
    case EdgeMode: return verticesOf(m_elements.edges);
    case FaceMode: return verticesOf(object->mesh, m_elements.faces);
    }
    return {};
}

QSet<MeshEdge> Backend::coveredEdges() const {
    const SceneObject *object = editedStored();
    if (!object || object->mesh.curve)
        return {};
    switch (m_elementMode) {
    case VertexMode: return edgesWithin(object->mesh, m_elements.vertices);
    case EdgeMode: return m_elements.edges;
    case FaceMode: return edgesOf(object->mesh, m_elements.faces);
    }
    return {};
}

QSet<int> Backend::coveredFaces() const {
    const SceneObject *object = editedStored();
    if (!object || object->mesh.curve)
        return {};
    switch (m_elementMode) {
    case VertexMode: return facesWithin(object->mesh, m_elements.vertices);
    case EdgeMode: return facesWithin(object->mesh, m_elements.edges);
    case FaceMode: return m_elements.faces;
    }
    return {};
}

QVariantMap Backend::editCounts() const {
    const SceneObject *object = editedStored();
    if (!object || object->mesh.curve)
        return {};
    return {{"vertices", int(object->mesh.vertices.size())},
            {"edges", int(meshEdges(object->mesh).size())},
            {"faces", int(object->mesh.faces.size())},
            {"selectedVertices", int(coveredVertices().size())},
            {"selectedEdges", int(coveredEdges().size())},
            {"selectedFaces", int(coveredFaces().size())}};
}

// Keeps only elements the edited mesh still has, after anything that may
// have changed it, and tells the window the counts may have moved.
void Backend::checkElements() {
    trimElements();
    emit elementsChanged();
}

void Backend::trimElements() {
    const SceneObject *object = editedStored();
    if (!object) {
        m_elements = {};
    } else if (object->mesh.curve) {
        const Curve &curve = *object->mesh.curve;
        m_elements.edges.clear();
        m_elements.faces.clear();
        m_elements.vertices.removeIf([&](int control) { return !hasCurveControl(curve, control); });
    } else {
        // What was chosen of a curve that is a mesh now goes with it.
        if (m_elementMode != VertexMode)
            m_elements.vertices.clear();
        const int vertices = int(object->mesh.vertices.size()), faces = int(object->mesh.faces.size());
        m_elements.vertices.removeIf([&](int v) { return v >= vertices; });
        m_elements.faces.removeIf([&](int f) { return f >= faces; });
        if (!m_elements.edges.isEmpty()) {
            const QVector<MeshEdge> all = meshEdges(object->mesh);
            m_elements.edges.removeIf([&](const MeshEdge &edge) {
                return !std::binary_search(all.cbegin(), all.cend(), edge, [](const MeshEdge &x, const MeshEdge &y) {
                    return x.a != y.a ? x.a < y.a : x.b < y.b;
                });
            });
        }
    }
}

// Edit mode ends with its object, or when an undo hides it.
void Backend::leaveEditIfGone() {
    const int row = rowOf(m_selectedId);
    if (m_editing && (row < 0 || !objects()[row].inWindow()))
        setEditing(false);
}

void Backend::setEditing(bool editing) {
    // A hidden mesh can't be seen to be edited, and a light or a camera has
    // none.
    if (editing && (rowOf(m_selectedId) < 0 || !objects()[rowOf(m_selectedId)].inWindow()
                    || !m_objects[rowOf(m_selectedId)].hasMesh()))
        editing = false;
    if (editing == m_editing && !m_sculpting)
        return;
    const int sculpted = rowOf(sculptId());
    // Playback would move the mesh being edited along under the pointer.
    if (editing)
        setPlaying(false);
    // A drag belongs to the mode it began in, and one cut short by leaving
    // that mode is taken back rather than kept half done.
    cancelDrag();
    m_editing = editing;
    m_sculpting = false;
    m_sculptShape.clear();
    m_sculptFrom = m_sculptMesh = {};
    m_elements = {};
    if (sculpted >= 0)
        emit dataChanged(index(sculpted), index(sculpted), {MeshRole, TextureRole, PartsRole});
    emit editingChanged();
    emit elementsChanged();
}

QVariantMap Backend::fallChoices() const {
    QVariantList ids, others, points;
    QStringList names;
    for (const SceneObject &object : objects()) {
        if (m_selected.contains(object.id)) {
            ids << object.id;
            names << object.name;
        } else if (object.hasMesh() && object.visible && !object.tool) {
            others << QVariantMap{{"id", object.id}, {"name", object.name}};
        }
    }
    const SceneObject *edited = editedStored();
    if (edited && !edited->mesh.curve && ids.size() == 1) {
        const QSet<int> covered = coveredVertices();
        QList<int> sorted(covered.cbegin(), covered.cend());
        std::sort(sorted.begin(), sorted.end());
        for (int point : std::as_const(sorted))
            points << point;
    }
    return {{"ids", ids}, {"names", names}, {"others", others}, {"points", points}};
}

void Backend::setSculpting(bool sculpting) {
    if (sculpting == m_sculpting)
        return;
    setEditing(sculpting);
    if (!sculpting || !m_editing)
        return;
    m_sculpting = true;
    m_elements = {};
    const int row = rowOf(sculptId());
    emit dataChanged(index(row), index(row), {MeshRole, TextureRole, PartsRole});
    emit editingChanged();
    emit elementsChanged();
}

const SceneObject *Backend::sculptedObject() const {
    const int row = rowOf(sculptId());
    return row < 0 ? nullptr : &objects()[row];
}

const SceneObject *Backend::sculptedStored() const {
    const int row = rowOf(sculptId());
    return row < 0 ? nullptr : &m_objects[row];
}

void Backend::beginStroke() {
    if (m_sculpting)
        beginDrag({m_selectedId});
}

void Backend::endStroke(const PolyMesh &mesh) {
    const int row = rowOf(sculptId());
    if (row < 0 || !m_dragIds.contains(m_selectedId))
        return;
    PolyMesh &stored = m_objects[row].mesh;
    const QString into = sculptShape();
    if (into.isEmpty()) {
        // Its shapes say how far a point goes from here, and go along.
        stored.vertices = mesh.vertices;
    } else {
        QVector<QVector3D> moves(mesh.vertices.size());
        for (qsizetype i = 0; i < moves.size(); ++i)
            moves[i] = mesh.vertices.at(i) - stored.vertices.at(i);
        putShape(&stored, shapeKeyOf(into, moves));
    }
    stored.attributes = mesh.attributes;
    stored.makePlain();
    changed(row);
    finishDrag();
}

QString Backend::sculptShape() const {
    // One that is taken away meanwhile leaves the mesh itself.
    const SceneObject *object = sculptedStored();
    return object && shapeNamed(object->mesh, m_sculptShape) ? m_sculptShape : QString();
}

void Backend::setSculptShape(const QString &name) {
    if (!m_sculpting || name == sculptShape())
        return;
    cancelDrag();
    m_sculptShape = name;
    const int row = rowOf(sculptId());
    emit dataChanged(index(row), index(row), {MeshRole});
    emit selectedChanged();
}

const PolyMesh &Backend::sculptMesh() const {
    static const PolyMesh none;
    const SceneObject *object = sculptedStored();
    if (!object)
        return none;
    const PolyMesh &mesh = object->mesh;
    const QString into = sculptShape();
    // Asked for whenever it is drawn, and mostly the same.
    if (m_sculptMade != into || m_sculptFrom.vertices.constData() != mesh.vertices.constData() || m_sculptFrom != mesh) {
        QVector<float> only;
        if (!into.isEmpty())
            for (const ShapeKey &shape : mesh.shapes)
                only << (shape.name == into ? 1 : 0);
        m_sculptFrom = mesh;
        m_sculptMade = into;
        m_sculptMesh = shapedBy(mesh, only);
    }
    return m_sculptMesh;
}

void Backend::setElementMode(const QString &mode) {
    const ElementMode to = mode == "edge" ? EdgeMode : mode == "face" ? FaceMode : mode == "vertex" ? VertexMode : m_elementMode;
    if (to == m_elementMode || editCurve())
        return;
    // What was selected carries over as what it covers: faces become their
    // edges and vertices, and vertices the edges and faces they close.
    ElementSelection converted;
    if (to == VertexMode)
        converted.vertices = coveredVertices();
    else if (to == EdgeMode)
        converted.edges = coveredEdges();
    else
        converted.faces = coveredFaces();
    m_elementMode = to;
    m_elements = converted;
    emit elementModeChanged();
    emit elementsChanged();
}

void Backend::setElements(const ElementSelection &elements) {
    m_elements = {};
    if (elementModeValue() == VertexMode)
        m_elements.vertices = elements.vertices;
    else if (m_elementMode == EdgeMode)
        m_elements.edges = elements.edges;
    else
        m_elements.faces = elements.faces;
    checkElements();
}

void Backend::selectElement(int index, bool toggle) {
    const SceneObject *object = editedStored();
    if (!object)
        return;
    auto flip = [toggle](auto &set, const auto &element) {
        if (!toggle)
            set = {element};
        else if (set.contains(element))
            set.remove(element);
        else
            set.insert(element);
    };
    if (index < 0) {
        if (!toggle && !m_elements.isEmpty()) {
            m_elements = {};
            emit elementsChanged();
        }
        return;
    }
    if (object->mesh.curve) {
        if (!hasCurveControl(*object->mesh.curve, index))
            return;
        flip(m_elements.vertices, index);
    } else if (m_elementMode == VertexMode && index < object->mesh.vertices.size()) {
        flip(m_elements.vertices, index);
    } else if (m_elementMode == FaceMode && index < object->mesh.faces.size()) {
        flip(m_elements.faces, index);
    } else if (m_elementMode == EdgeMode) {
        const QVector<MeshEdge> edges = meshEdges(object->mesh);
        if (index >= edges.size())
            return;
        flip(m_elements.edges, edges[index]);
    } else {
        return;
    }
    emit elementsChanged();
}

void Backend::selectAllElements() {
    const SceneObject *object = editedStored();
    if (!object)
        return;
    ElementSelection all;
    if (object->mesh.curve) {
        for (int point = 0; point < object->mesh.curve->points.size(); ++point)
            all.vertices.insert(3 * point);
    } else if (m_elementMode == VertexMode) {
        for (int v = 0; v < object->mesh.vertices.size(); ++v)
            all.vertices.insert(v);
    } else if (m_elementMode == EdgeMode) {
        const QVector<MeshEdge> edges = meshEdges(object->mesh);
        all.edges = QSet<MeshEdge>(edges.cbegin(), edges.cend());
    } else {
        for (int f = 0; f < object->mesh.faces.size(); ++f)
            all.faces.insert(f);
    }
    m_elements = all;
    emit elementsChanged();
}

void Backend::clearElements() {
    if (m_elements.isEmpty())
        return;
    m_elements = {};
    emit elementsChanged();
}

// A finished change to the edited mesh, as one step, with the selection it
// leaves.
void Backend::setEditedMesh(const PolyMesh &mesh, const ElementSelection &elements) {
    const int row = rowOf(editId());
    finishDrag();
    const Snapshot before = snapshot();
    m_objects[row].mesh = mesh;
    m_objects[row].mesh.makePlain();
    m_elements = elements;
    changed(row);
    record(before);
}

bool Backend::deleteElements() {
    const SceneObject *object = editedStored();
    if (!object || m_elements.isEmpty())
        return false;
    if (object->mesh.curve)
        return deleteCurvePoints();
    PolyMesh mesh;
    if (m_elementMode == VertexMode)
        mesh = deleteVertices(object->mesh, m_elements.vertices);
    else if (m_elementMode == EdgeMode)
        mesh = deleteEdges(object->mesh, m_elements.edges);
    else
        mesh = deleteFaces(object->mesh, m_elements.faces);
    if (mesh == object->mesh) {
        clearElements();
        return false;
    }
    setEditedMesh(mesh, {});
    return true;
}

bool Backend::subdivideElements() {
    const SceneObject *object = editedStored();
    if (object && object->mesh.curve)
        return splitChosenPieces();
    const QSet<int> faces = coveredFaces();
    if (!object || faces.isEmpty())
        return false;
    QSet<int> made;
    const PolyMesh mesh = subdivideFaces(object->mesh, faces, &made);
    ElementSelection elements;
    if (m_elementMode == VertexMode)
        elements.vertices = verticesOf(mesh, made);
    else if (m_elementMode == EdgeMode)
        elements.edges = edgesOf(mesh, made);
    else
        elements.faces = made;
    setEditedMesh(mesh, elements);
    return true;
}

bool Backend::toggleSeams() { return toggleMarks(seamName); }

bool Backend::toggleSharp() { return toggleMarks(sharpName); }

bool Backend::toggleMarks(const QString &name) {
    const SceneObject *object = editedStored();
    const QSet<MeshEdge> chosen = coveredEdges();
    if (!object || object->mesh.curve || chosen.isEmpty())
        return false;
    const Attribute *old = attributeNamed(object->mesh, name);
    const bool marks = old && old->on == AttributeOn::Edge && old->type == AttributeType::Flag;
    const QVector<MeshEdge> edges = meshEdges(object->mesh);
    const bool mark = !marks || std::any_of(chosen.cbegin(), chosen.cend(), [&](const MeshEdge &edge) { return old->values[edgeNumber(edges, edge)] == 0; });
    setEditedMesh(withEdgesMarked(object->mesh, name, chosen, mark), m_elements);
    return true;
}

bool Backend::unwrap() {
    const SceneObject *object = editedStored();
    if (!object || object->mesh.curve)
        return false;
    const Unwrapped result = unwrappedAtScale(*object);
    if (!result.ok() || result.mesh == object->mesh)
        return false;
    setEditedMesh(result.mesh, m_elements);
    return true;
}

bool Backend::extrude(QVector3D *normal) {
    const SceneObject *object = editedStored();
    if (!object)
        return false;
    if (object->mesh.curve) {
        if (normal)
            *normal = {}; // It goes wherever the pointer does.
        return extrudeCurve();
    }
    Extrusion extrusion;
    const QSet<int> faces = coveredFaces();
    if (!faces.isEmpty()) {
        extrusion = extrudeFaces(object->mesh, faces);
    } else if (const QSet<MeshEdge> edges = coveredEdges(); !edges.isEmpty()) {
        extrusion = extrudeEdges(object->mesh, edges);
        if (extrusion.edges.isEmpty())
            return false;
    } else {
        return false;
    }
    const int id = object->id;
    beginDrag({id});
    ElementSelection elements;
    if (m_elementMode == VertexMode)
        elements.vertices = extrusion.vertices;
    else if (m_elementMode == EdgeMode)
        elements.edges = extrusion.faces.isEmpty() ? extrusion.edges : edgesOf(extrusion.mesh, extrusion.faces);
    else
        elements.faces = extrusion.faces;
    const int row = rowOf(id);
    m_objects[row].mesh = extrusion.mesh;
    m_objects[row].mesh.makePlain();
    m_elements = elements;
    changed(row);
    updateDirty();
    if (normal)
        *normal = extrusion.normal;
    return true;
}

void Backend::previewMesh(int id, const PolyMesh &mesh, bool asItWas) {
    const int row = rowOf(id);
    if (row < 0)
        return;
    beginDrag({id});
    if (m_objects[row].mesh == mesh)
        return;
    m_objects[row].mesh = mesh;
    if (!asItWas)
        m_objects[row].mesh.makePlain();
    changed(row);
    updateDirty();
}

bool Backend::setMesh(int id, const PolyMesh &mesh, const QVector<MaterialPart> *parts) {
    const int row = rowOf(id);
    if (row < 0 || !m_objects[row].hasMesh() || !isValidMesh(mesh) || mesh.faces.isEmpty())
        return false;
    finishDrag();
    const Snapshot before = snapshot();
    putJoined(row, mesh, parts ? *parts : std::as_const(m_objects)[row].parts);
    record(before);
    return true;
}

void Backend::putJoined(int row, const PolyMesh &mesh, const QVector<MaterialPart> &parts) {
    SceneObject object = std::as_const(m_objects)[row];
    object.mesh = withoutUnusedVertices(mesh);
    object.mesh.makePlain();
    dropLostShapes(&object);
    QVector<int> rows{row};
    if (parts != object.parts) {
        object.parts = parts;
        // As when its faces are painted: those that share the mesh and not the
        // material would have the new numbers mean something else, or nothing.
        const QSet<int> users = known().usersOfMaterial(object.materialId) + QSet<int>{object.id}, sharers = known().usersOfMesh(object.meshId);
        if (!(sharers - users).isEmpty()) {
            object.meshId = freshId();
            for (int user : sharers & users)
                if (user != object.id) {
                    SceneObject &other = m_objects[rowOf(user)];
                    other.mesh = object.mesh;
                    other.meshId = object.meshId;
                    rows << rowOf(user);
                }
        }
    }
    m_objects[row] = object;
    for (int each : std::as_const(rows))
        changed(each);
}

void Backend::previewShape(const PolyMesh &mesh, const QSet<int> &faces, const QSet<MeshEdge> &edges) {
    const int id = editId(), row = rowOf(id);
    if (row < 0)
        return;
    beginDrag({id});
    m_objects[row].mesh = mesh;
    m_objects[row].mesh.makePlain();
    m_elements = {};
    if (m_elementMode == FaceMode)
        m_elements.faces = faces;
    else if (m_elementMode == EdgeMode)
        m_elements.edges = edges.isEmpty() ? edgesOf(mesh, faces) : edges;
    else
        m_elements.vertices = edges.isEmpty() ? verticesOf(mesh, faces) : verticesOf(edges);
    changed(row);
    updateDirty();
}

int Backend::addMesh(const PolyMesh &mesh) {
    if (!isValidMesh(mesh) || mesh.faces.isEmpty())
        return -1;
    finishDrag();
    const Snapshot before = snapshot();
    SceneObject object;
    object.id = m_nextId++;
    object.kind = importedKind;
    object.name = freshName(importedKind);
    object.mesh = withoutUnusedVertices(mesh);
    insert(count(), object);
    emit countChanged();
    record(before);
    select(object.id);
    return object.id;
}
