#include "look.h"

#include <QFontMetricsF>
#include <QHash>
#include <QPainter>
#include <QPainterPath>
#include <QSet>
#include <QVarLengthArray>
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <numeric>
#include <set>

#include "backend.h"
#include "modifiers.h"
#include "picking.h"

void LookBox::add(const QVector3D &point) {
    if (empty) {
        min = max = point;
        empty = false;
        return;
    }
    min = QVector3D(qMin(min.x(), point.x()), qMin(min.y(), point.y()), qMin(min.z(), point.z()));
    max = QVector3D(qMax(max.x(), point.x()), qMax(max.y(), point.y()), qMax(max.z(), point.z()));
}

void LookBox::add(const LookBox &box) {
    if (box.empty)
        return;
    add(box.min);
    add(box.max);
}

LookBox objectBox(const SceneObject &object) {
    LookBox box;
    if (!object.hasMesh())
        return box;
    const PolyMesh mesh = evaluatedMesh(object);
    const QMatrix4x4 transform = objectTransform(object);
    for (const QVector3D &vertex : mesh.vertices)
        box.add(transform.map(vertex));
    // What grows on it is seen too, or long hair would hang out of the picture.
    for (int i = 0; i < int(object.hairs.size()); ++i)
        if (const auto strands = hairStrands(object, i)) {
            const QMatrix4x4 place = hairPlace(object);
            for (int corner = 0; corner < 8; ++corner)
                box.add(place.map(QVector3D(corner & 1 ? strands->low.x() : strands->high.x(), corner & 2 ? strands->low.y() : strands->high.y(),
                                            corner & 4 ? strands->low.z() : strands->high.z())));
        }
    return box;
}

namespace {
LookBox around(const QVector3D &point, float half) {
    LookBox box;
    box.add(point - QVector3D(half, half, half));
    box.add(point + QVector3D(half, half, half));
    return box;
}
} // namespace

LookBox lookBounds(const QVector<SceneObject> &objects, const QVector<int> &rows) {
    LookBox box;
    if (!rows.isEmpty()) {
        for (int row : rows) {
            const SceneObject &object = objects[row];
            const LookBox own = objectBox(object);
            box.add(own.empty ? around(object.position, 0.5f) : own);
        }
        return box;
    }
    for (const SceneObject &object : objects)
        if (object.visible)
            box.add(objectBox(object));
    if (box.empty)
        for (const SceneObject &object : objects)
            if (object.isBone())
                box.add(object.position), box.add(boneTail(object.position, object.rotation, object.scale, object.length));
            else if (!object.hasMesh())
                box.add(around(object.position, 0.5f));
    if (box.empty)
        box = around({0, 0, 0}, 0.5f);
    return box;
}

QStringList lookViewNames() { return {"front", "back", "right", "left", "top", "bottom", "persp", "camera"}; }

QStringList defaultLookViews(bool hasCamera) {
    QStringList views{"front", "right", "top", "persp"};
    if (hasCamera)
        views << "camera";
    return views;
}

bool parseLookViews(const QString &list, bool hasCamera, QStringList *views, QString *error) {
    views->clear();
    const QString names = lookViewNames().join(", ");
    for (const QString &part : list.split(',')) {
        const QString name = part.trimmed().toLower();
        if (name.isEmpty())
            continue;
        if (!lookViewNames().contains(name)) {
            *error = QString("No view is called \"%1\": --views takes a list of %2.").arg(part.trimmed(), names);
            return false;
        }
        if (views->contains(name)) {
            *error = QString("--views names %1 twice.").arg(name);
            return false;
        }
        if (name == "camera" && !hasCamera) {
            *error = "The scene has no camera for the camera view: leave camera out of --views, or add an object of "
                     "kind \"camera\".";
            return false;
        }
        *views << name;
    }
    if (views->isEmpty()) {
        *error = QString("--views takes a comma-separated list of %1.").arg(names);
        return false;
    }
    return true;
}

bool isOrthographicView(const QString &name) { return name != "persp" && name != "camera"; }

QQuaternion lookRotation(const QString &name) {
    // Pitch, then yaw, as OrbitCamera::view() has them.
    float pitch = 0, yaw = 0;
    if (name == "back")
        yaw = 180;
    else if (name == "right")
        yaw = 90;
    else if (name == "left")
        yaw = -90;
    else if (name == "top")
        pitch = -90;
    else if (name == "bottom")
        pitch = 90;
    else if (name == "persp")
        pitch = -30, yaw = 35;
    return QQuaternion::fromEulerAngles(pitch, yaw, 0);
}

namespace {
// How far the box reaches along a direction, end to end.
double extent(const LookBox &box, const QVector3D &direction) {
    const QVector3D size = box.size();
    return std::abs(size.x() * direction.x()) + std::abs(size.y() * direction.y()) + std::abs(size.z() * direction.z());
}

// An eye at `distance` back from the target, far enough out of the whole
// scene that nothing is behind it, and a far plane past all of it.
void placeEye(LookView *view, const LookBox &scene, double distance) {
    const double reach = (view->target - scene.center()).length() + scene.radius() + 1;
    distance = qMax(distance, reach);
    view->position = view->target - view->forward() * float(distance);
    view->clipFar = distance + reach + 1;
}
} // namespace

double commonPixelsPerUnit(const LookBox &box, const QStringList &views, const QSize &picture, double margin) {
    const double width = picture.width() * (1 - 2 * margin), height = picture.height() * (1 - 2 * margin);
    // A box flat along an axis still gets a scale from the others; one flat
    // all round, a point, is shown a unit across.
    const double least = 1e-3;
    double scale = 0;
    for (const QString &name : views) {
        if (!isOrthographicView(name))
            continue;
        const QQuaternion rotation = lookRotation(name);
        const double across = extent(box, rotation.rotatedVector({1, 0, 0}));
        const double tall = extent(box, rotation.rotatedVector({0, 1, 0}));
        double fit = 1e9;
        if (across > least)
            fit = qMin(fit, width / across);
        if (tall > least)
            fit = qMin(fit, height / tall);
        if (fit == 1e9)
            fit = qMin(width, height);
        scale = scale == 0 ? fit : qMin(scale, fit);
    }
    if (scale == 0) {
        // No side view: the scale the box would be shown at from the front.
        QStringList front{"front"};
        return commonPixelsPerUnit(box, front, picture, margin);
    }
    return scale;
}

LookView orthographicView(const QString &name, const LookBox &box, const LookBox &scene, double pixelsPerUnit,
                          const QSize &picture) {
    LookView view;
    view.name = name;
    view.orthographic = true;
    view.rotation = lookRotation(name);
    view.pixelsPerUnit = pixelsPerUnit;
    view.target = box.center();
    view.area = QRect(QPoint(0, 0), picture);
    placeEye(&view, scene, box.radius() * 2 + 1);
    return view;
}

LookView perspectiveView(const LookBox &box, const LookBox &scene, const QSize &picture, double margin) {
    LookView view;
    view.name = "persp";
    view.orthographic = false;
    view.rotation = lookRotation("persp");
    // Narrow enough that the sides of what is framed hardly lean.
    view.fieldOfView = 30;
    view.target = box.center();
    view.area = QRect(QPoint(0, 0), picture);
    const QRectF inside(picture.width() * margin, picture.height() * margin, picture.width() * (1 - 2 * margin),
                        picture.height() * (1 - 2 * margin));
    QVector<QVector3D> corners;
    for (int i = 0; i < 8; ++i)
        corners << QVector3D(i & 1 ? box.max.x() : box.min.x(), i & 2 ? box.max.y() : box.min.y(),
                             i & 4 ? box.max.z() : box.min.z());
    const auto fits = [&](double distance) {
        view.position = view.target - view.forward() * float(distance);
        for (const QVector3D &corner : corners) {
            bool front = false;
            const QPointF at = projectToTile(view, corner, &front);
            if (!front || !inside.contains(at))
                return false;
        }
        return true;
    };
    // Nearer is larger; the nearest distance that fits, found by halving.
    double near = 0.01, far = qMax(1.0, double(box.radius())) * 4;
    while (!fits(far))
        far *= 2;
    for (int i = 0; i < 40; ++i) {
        const double middle = (near + far) / 2;
        (fits(middle) ? far : near) = middle;
    }
    view.position = view.target - view.forward() * float(far);
    view.clipFar = far + (view.target - scene.center()).length() + scene.radius() * 2 + 1;
    return view;
}

bool parseTile(const QString &text, QSize *tile, QString *error) {
    constexpr int least = 160, caption = 24, most = 2048;
    const QStringList parts = text.split('x');
    bool w = false, h = false;
    const QSize size(parts.value(0).toInt(&w), parts.value(1).toInt(&h));
    if (parts.size() != 2 || !w || !h || size.width() < least || size.height() < least + caption || size.width() > most || size.height() > most) {
        *error = QString("--size takes each tile's width and height, %1 to %2 (the height at least %3, for the caption), like 512x512.")
                     .arg(least).arg(most).arg(least + caption);
        return false;
    }
    *tile = size;
    return true;
}

LookView cameraView(const SceneObject &camera, double renderAspect, const QSize &picture, const LookBox &scene, const QRectF &region) {
    LookView view = cameraView(camera.position, camera.rotation, camera.fieldOfView, renderAspect, picture, scene, region, camera.parallelHeight);
    view.cameraName = camera.name;
    return view;
}

LookView cameraView(const QVector3D &position, const QVector3D &rotation, double fieldOfView, double renderAspect,
                    const QSize &picture, const LookBox &scene, const QRectF &region, double parallelHeight) {
    LookView view;
    view.name = "camera";
    view.region = region;
    view.orthographic = false;
    view.position = position;
    view.rotation = QQuaternion::fromEulerAngles(rotation);
    view.fieldOfView = fieldOfView;
    view.target = position + view.forward();
    view.clipFar = 500;
    Q_UNUSED(scene);
    // As large as fits at the render's aspect, centred.
    const double aspect = renderAspect * region.width() / region.height();
    int width = picture.width(), height = std::max(1, int(std::round(width / aspect)));
    if (height > picture.height()) {
        height = picture.height();
        width = std::max(1, int(std::round(height * aspect)));
    }
    view.area = QRect((picture.width() - width) / 2, (picture.height() - height) / 2, width, height);
    if (parallelHeight > 0) {
        view.orthographic = true;
        view.pixelsPerUnit = height / (parallelHeight * region.height());
        // A part is what an eye in front of its own middle sees.
        const QPointF aside = region.center() - QPointF(0.5, 0.5);
        view.position += view.right() * float(aside.x() * parallelHeight * renderAspect) - view.up() * float(aside.y() * parallelHeight);
    }
    return view;
}

QPointF projectToTile(const LookView &view, const QVector3D &point, bool *inFront) {
    const QVector3D local = view.rotation.inverted().rotatedVector(point - view.position);
    const QRectF area(view.area);
    if (view.orthographic) {
        if (inFront)
            *inFront = !view.hasBehind() || local.z() < -1e-6f;
        return {area.center().x() + local.x() * view.pixelsPerUnit,
                area.center().y() - local.y() * view.pixelsPerUnit};
    }
    // As OrbitCamera::project(): a vertical field of view over the area's
    // height, y up in the scene and down on screen.
    const bool front = local.z() < -1e-6f;
    if (inFront)
        *inFront = front;
    if (!front)
        return area.center();
    const double half = std::tan(qDegreesToRadians(view.fieldOfView) / 2);
    const QRectF &part = view.region;
    const double aspect = area.width() / area.height() * part.height() / part.width();
    const double x = local.x() / -local.z() / (half * aspect);
    const double y = local.y() / -local.z() / half;
    return {area.left() + ((x + 1) / 2 - part.x()) / part.width() * area.width(),
            area.top() + ((1 - y) / 2 - part.y()) / part.height() * area.height()};
}

double unitsPerPixel(const LookView &view) { return view.orthographic ? 1 / view.pixelsPerUnit : 0; }

QString axisName(const QVector3D &direction) {
    int axis = 0;
    for (int a = 1; a < 3; ++a)
        if (std::abs(direction[a]) > std::abs(direction[axis]))
            axis = a;
    return QString(direction[axis] < 0 ? "-" : "+") + "XYZ"[axis];
}

double gridSpacingFor(double pixelsPerUnit, double minPixels) {
    const double least = minPixels / pixelsPerUnit;
    double power = std::pow(10.0, std::floor(std::log10(least)));
    for (int i = 0; i < 4; ++i, power *= 10)
        for (double step : {1.0, 2.0, 5.0})
            if (step * power >= least * (1 - 1e-9))
                return QString::number(step * power, 'g', 6).toDouble();
    return least;
}

QString shortNumber(double value) {
    if (std::abs(value) < 1e-9)
        return "0";
    return QString::number(value, 'g', 6);
}

QString lookCaption(const LookView &view, double gridSpacing) {
    const QString grid = " · grid " + shortNumber(gridSpacing);
    if (view.name == "camera")
        return QString("camera \"%1\" · %2 · as rendered")
            .arg(view.cameraName, view.orthographic ? QString("no perspective, height %1").arg(shortNumber(view.area.height() / view.pixelsPerUnit / view.region.height()))
                                                    : shortNumber(view.fieldOfView) + "°");
    if (!view.orthographic)
        return "persp · from +X +Y +Z" + grid;
    return QString("%1 · %2 → · %3 ↑").arg(view.name, axisName(view.right()), axisName(view.up())) + grid;
}

SheetLayout sheetLayout(int count, const QSize &tile, int caption) {
    SheetLayout layout;
    count = qMax(count, 1);
    layout.columns = count <= 3 ? count : count == 4 ? 2 : count <= 6 ? 3 : 4;
    layout.rows = (count + layout.columns - 1) / layout.columns;
    layout.tile = tile;
    layout.caption = caption;
    layout.sheet = QSize(layout.columns * tile.width(), layout.rows * tile.height());
    for (int i = 0; i < count; ++i) {
        const QRect rect(QPoint((i % layout.columns) * tile.width(), (i / layout.columns) * tile.height()), tile);
        layout.tiles << rect;
        layout.pictures << rect.adjusted(0, caption, 0, 0);
    }
    return layout;
}

QVector<QRectF> placeLabels(const QVector<QPointF> &anchors, const QVector<QSizeF> &sizes, const QRectF &bounds,
                            double gap, const QVector<QRectF> &avoid) {
    QVector<QRectF> placed;
    const auto inside = [&](QRectF box) {
        // Pulled into the bounds where it fits; else its top left is.
        box.moveLeft(qMax(bounds.left(), qMin(box.left(), bounds.right() - box.width())));
        box.moveTop(qMax(bounds.top(), qMin(box.top(), bounds.bottom() - box.height())));
        return box;
    };
    const auto free = [&](const QRectF &box) {
        const QRectF padded = box.adjusted(-gap, -gap, gap, gap);
        const auto meets = [&](const QRectF &other) { return padded.intersects(other); };
        return std::none_of(placed.cbegin(), placed.cend(), meets) && std::none_of(avoid.cbegin(), avoid.cend(), meets);
    };
    for (int i = 0; i < anchors.size(); ++i) {
        const QSizeF size = sizes.value(i);
        const QPointF anchor = anchors[i];
        const QRectF centred = inside(QRectF(anchor - QPointF(size.width() / 2, size.height() / 2), size));
        QRectF best = centred;
        bool found = free(centred);
        // Rings around the anchor, a label's height further out each time:
        // above and below first, as labels are wide, then the sides.
        for (int ring = 1; !found && ring <= 6; ++ring) {
            const double dy = ring * (size.height() + gap), dx = ring * (size.width() / 2 + gap);
            const QPointF offsets[] = {{0, -dy}, {0, dy}, {dx * 1.5, 0}, {-dx * 1.5, 0},
                                       {dx, -dy}, {-dx, -dy}, {dx, dy}, {-dx, dy}};
            for (const QPointF &offset : offsets) {
                const QRectF box = inside(centred.translated(offset));
                if (free(box)) {
                    best = box;
                    found = true;
                    break;
                }
            }
        }
        // Then anywhere, the nearest free place on a fine grid.
        if (!found) {
            double nearest = 1e18;
            const double step = qMax(2.0, size.height() / 2);
            for (double y = bounds.top(); y + size.height() <= bounds.bottom() + 1e-9; y += step)
                for (double x = bounds.left(); x + size.width() <= bounds.right() + 1e-9; x += step) {
                    const QRectF box(QPointF(x, y), size);
                    const QPointF d = box.center() - anchor;
                    const double distance = d.x() * d.x() + d.y() * d.y();
                    if (distance < nearest && free(box)) {
                        nearest = distance;
                        best = box;
                    }
                }
        }
        placed << best;
    }
    return placed;
}

QColor lookShade(const QColor &color, int index) {
    const int step = index % 3;
    if (step == 1)
        return color;
    // Towards black, or towards white; a colour too dark to darken is
    // lightened twice as far, and one too light the other way.
    const double lightness = color.lightnessF();
    double toward = step == 0 ? -0.28 : 0.28;
    if (lightness < 0.25 && toward < 0)
        toward = 0.35;
    if (lightness > 0.85 && toward > 0)
        toward = -0.3;
    const double target = toward < 0 ? 0 : 1, amount = std::abs(toward);
    return QColor::fromRgbF(float(color.redF() + (target - color.redF()) * amount),
                            float(color.greenF() + (target - color.greenF()) * amount),
                            float(color.blueF() + (target - color.blueF()) * amount));
}

QVector<LookMark> lookMarks(const QVector<SceneObject> &objects) {
    QVector<LookMark> marks;
    const QVector<int> parents = parentRows(objects);
    for (int row = 0; row < objects.size(); ++row) {
        const SceneObject &object = objects[row];
        LookMark mark;
        mark.index = row;
        mark.parent = parents[row];
        mark.name = object.name;
        mark.kind = object.kind;
        mark.color = object.hasMesh() ? lookShade(object.color, row) : object.color;
        mark.visible = object.visible;
        mark.tool = object.outlined;
        mark.marker = !object.hasMesh();
        mark.box = objectBox(object);
        if (object.isBone())
            mark.tail = boneTail(object.position, object.rotation, object.scale, object.length);
        if (mark.marker)
            mark.at = object.position;
        else if (mark.box.empty)
            mark.visible = false, mark.at = object.position;
        else
            mark.at = mark.box.center();
        marks << mark;
    }
    return marks;
}

QVector<LookSolid> lookSolids(const QVector<SceneObject> &objects) {
    QVector<LookSolid> solids;
    // A large scene is mostly copies, so each shape is made into triangles
    // once: found again by its first corners, then compared whole.
    struct Shape {
        PolyMesh mesh;
        Mesh triangles;
    };
    QHash<size_t, QVector<Shape>> shapes;
    for (int row = 0; row < objects.size(); ++row) {
        const SceneObject &object = objects[row];
        if (!object.visible || !object.hasMesh())
            continue;
        const PolyMesh mesh = evaluatedMesh(object);
        size_t key = qHashMulti(0, mesh.vertices.size(), mesh.faces.size());
        for (int v = 0; v < qMin<qsizetype>(mesh.vertices.size(), 8); ++v)
            key = qHashMulti(key, mesh.vertices[v].x(), mesh.vertices[v].y(), mesh.vertices[v].z());
        QVector<Shape> &alike = shapes[key];
        auto known = std::find_if(alike.cbegin(), alike.cend(), [&](const Shape &shape) { return shape.mesh == mesh; });
        if (known == alike.cend()) {
            // Smooth has the fewest corners, and only their places matter.
            alike << Shape{mesh, triangulate(mesh, Shading::Smooth)};
            known = alike.cend() - 1;
        }
        solids << LookSolid{row, known->triangles, objectTransform(object), objectBox(object), object.material.transmission >= 0.5 || object.material.texture.isClear()};
    }
    return solids;
}

QVector<bool> behindOthers(const QVector<SceneObject> &objects, const QVector<LookMark> &marks, const LookView &view) {
    return behindOthers(lookSolids(objects), marks, view);
}

namespace {
// Boxes in a tree, each branch in the box of all below it, so a question
// about where something is goes to the few near it.
class BoxTree {
public:
    // Empty boxes are left out.
    explicit BoxTree(const QVector<LookBox> &boxes) : m_boxes(boxes) {
        for (int i = 0; i < boxes.size(); ++i)
            if (!boxes[i].empty)
                m_order << i;
        if (!m_order.isEmpty())
            build(0, int(m_order.size()));
    }
    // Whether `is` holds of any box, asked only of those that `meets` holds
    // of, as it must of any box around one.
    template <typename Meets, typename Is>
    bool any(const Meets &meets, const Is &is) const {
        if (m_nodes.isEmpty())
            return false;
        QVarLengthArray<int, 64> open{0};
        while (!open.isEmpty()) {
            const Node &node = m_nodes[open.last()];
            open.removeLast();
            if (!meets(node.box))
                continue;
            if (node.second < 0) {
                for (int i = node.from; i < node.to; ++i)
                    if (meets(m_boxes[m_order[i]]) && is(m_order[i]))
                        return true;
            } else {
                open << node.second << int(&node - m_nodes.constData()) + 1;
            }
        }
        return false;
    }

private:
    // Its first branch follows it; a leaf has no second.
    struct Node {
        LookBox box;
        int from = 0, to = 0, second = -1;
    };
    void build(int from, int to) {
        const int me = int(m_nodes.size());
        LookBox box, middles;
        for (int i = from; i < to; ++i) {
            box.add(m_boxes[m_order[i]]);
            middles.add(m_boxes[m_order[i]].center());
        }
        m_nodes << Node{box, from, to, -1};
        if (to - from <= 4)
            return;
        const QVector3D size = middles.size();
        const int axis = size.x() >= size.y() && size.x() >= size.z() ? 0 : size.y() >= size.z() ? 1 : 2;
        const int half = (from + to) / 2;
        std::nth_element(m_order.begin() + from, m_order.begin() + half, m_order.begin() + to,
                         [&](int a, int b) { return m_boxes[a].center()[axis] < m_boxes[b].center()[axis]; });
        build(from, half);
        m_nodes[me].second = int(m_nodes.size());
        build(half, to);
    }
    QVector<LookBox> m_boxes;
    QVector<int> m_order;
    QVector<Node> m_nodes;
};

// Whether the ray is in the box anywhere before `limit` along it: most
// objects are nowhere near a ray, and this turns them away far quicker than
// asking their meshes.
bool meetsBox(const Ray &ray, const LookBox &box, float limit) {
    float from = 0, to = limit;
    const float slack = 1e-4f * (1 + box.radius());
    for (int axis = 0; axis < 3; ++axis) {
        const float low = box.min[axis] - slack - ray.origin[axis], high = box.max[axis] + slack - ray.origin[axis];
        const float along = ray.direction[axis];
        if (std::abs(along) < 1e-9f) {
            if (low > 0 || high < 0)
                return false;
            continue;
        }
        const float a = low / along, b = high / along;
        from = qMax(from, qMin(a, b));
        to = qMin(to, qMax(a, b));
        if (from > to)
            return false;
    }
    return true;
}
} // namespace

QVector<bool> behindOthers(const QVector<LookSolid> &solids, const QVector<LookMark> &marks, const LookView &view) {
    QVector<LookBox> boxes;
    boxes.reserve(solids.size());
    for (const LookSolid &solid : solids)
        boxes << solid.box;
    const BoxTree tree(boxes);
    QHash<int, int> solidOf;
    for (int i = 0; i < solids.size(); ++i)
        solidOf.insert(solids[i].row, i);
    QVector<bool> behind;
    for (const LookMark &mark : marks) {
        // From the eye to the middle; in an orthographic view the eye is
        // anywhere back along the view's own direction.
        Ray ray;
        float reach = 0;
        if (view.orthographic) {
            const float back = view.hasBehind() ? QVector3D::dotProduct(mark.at - view.position, view.forward()) : float(view.clipFar);
            ray = {mark.at - view.forward() * back, view.forward()};
            reach = back;
        } else {
            const QVector3D to = mark.at - view.position;
            reach = to.length();
            ray = {view.position, reach > 0 ? to / reach : view.forward()};
        }
        const int self = solidOf.value(mark.index, -1);
        const float own = self < 0 ? -1 : rayHitsMesh(ray, solids[self].mesh, solids[self].transform);
        const float limit = own >= 0 ? own : reach;
        const float before = limit - 1e-4f * qMax(1.0f, limit);
        behind << tree.any([&](const LookBox &box) { return meetsBox(ray, box, before); }, [&](int i) {
            if (solids[i].row == mark.index || solids[i].clear)
                return false;
            const float t = rayHitsMesh(ray, solids[i].mesh, solids[i].transform);
            return t >= 0 && t < before;
        });
    }
    return behind;
}

QVector<int> rowsSeen(const QVector<LookSolid> &solids, const LookView &view) {
    const int width = view.area.width(), height = view.area.height();
    QVector<int> rows(width * height, -1);
    // How near each pixel's surface is: the distance along the view, less
    // than nothing, in an orthographic view, and one over it in perspective.
    // Both change evenly across a triangle on the screen.
    QVector<float> nearness(width * height, -std::numeric_limits<float>::infinity());
    int *const rowAt = rows.data();
    float *const nearAt = nearness.data();
    struct Corner {
        double x, y, near;
    };
    const double half = std::tan(qDegreesToRadians(view.fieldOfView) / 2);
    const double perUnit = view.orthographic ? view.pixelsPerUnit : height / 2.0 / half;
    const auto onScreen = [&](const QVector3D &local) {
        const double scale = view.orthographic ? perUnit : perUnit / -local.z();
        return Corner{width / 2.0 + local.x() * scale, height / 2.0 - local.y() * scale,
                      view.orthographic ? local.z() : 1.0 / -local.z()};
    };
    const auto fill = [&](const Corner &a, const Corner &b, const Corner &c, const LookSolid &solid) {
        const double area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
        if (area == 0 || !std::isfinite(area))
            return;
        // The pixels whose middles may be inside.
        const int left = int(qMax(0.0, std::ceil(std::min({a.x, b.x, c.x}) - 0.5)));
        const int right = int(qMin(width - 1.0, std::floor(std::max({a.x, b.x, c.x}) - 0.5)));
        const int top = int(qMax(0.0, std::ceil(std::min({a.y, b.y, c.y}) - 0.5)));
        const int bottom = int(qMin(height - 1.0, std::floor(std::max({a.y, b.y, c.y}) - 0.5)));
        // Each corner's weight at the first pixel and its steps: from either
        // side, as a plane is drawn from both.
        const double ax = (b.y - c.y) / area, ay = (c.x - b.x) / area;
        const double bx = (c.y - a.y) / area, by = (a.x - c.x) / area;
        for (int y = top; y <= bottom; ++y) {
            const double dy = y + 0.5 - c.y;
            double wa = ax * (left + 0.5 - c.x) + ay * dy, wb = bx * (left + 0.5 - c.x) + by * dy;
            for (int x = left; x <= right; ++x, wa += ax, wb += bx) {
                const double wc = 1 - wa - wb;
                if (wa < 0 || wb < 0 || wc < 0)
                    continue;
                const float near = float(wa * a.near + wb * b.near + wc * c.near);
                const int at = y * width + x;
                // Glass has every other pixel, and what is behind it the rest,
                // as both are seen.
                if (near > nearAt[at] && !(solid.clear && (x + y) % 2))
                    nearAt[at] = near, rowAt[at] = solid.row;
            }
        }
    };
    QMatrix4x4 eye;
    eye.rotate(view.rotation.inverted());
    eye.translate(-view.position);
    const float closest = view.hasBehind() ? -0.05f : std::numeric_limits<float>::infinity();
    QVector<QVector3D> local;
    for (const LookSolid &solid : solids) {
        const QMatrix4x4 place = eye * solid.transform;
        local.resize(solid.mesh.positions.size());
        std::transform(solid.mesh.positions.cbegin(), solid.mesh.positions.cend(), local.begin(),
                       [&](const QVector3D &p) { return place.map(p); });
        const QVector<quint32> &indices = solid.mesh.indices;
        for (qsizetype i = 0; i + 2 < indices.size(); i += 3) {
            const QVector3D *corners[] = {&local[indices[i]], &local[indices[i + 1]], &local[indices[i + 2]]};
            const int behindEye = int(std::count_if(std::begin(corners), std::end(corners),
                                                    [&](const QVector3D *p) { return p->z() > closest; }));
            if (behindEye == 3)
                continue;
            if (behindEye == 0) {
                fill(onScreen(*corners[0]), onScreen(*corners[1]), onScreen(*corners[2]), solid);
                continue;
            }
            // Cut where it passes behind the eye, as a room's floor does
            // under a camera standing in it.
            Corner cut[4];
            int count = 0;
            for (int k = 0; k < 3; ++k) {
                const QVector3D &from = *corners[k], &to = *corners[(k + 1) % 3];
                if (from.z() <= closest)
                    cut[count++] = onScreen(from);
                if ((from.z() <= closest) != (to.z() <= closest)) {
                    QVector3D edge = from + (to - from) * ((closest - from.z()) / (to.z() - from.z()));
                    edge.setZ(closest);
                    cut[count++] = onScreen(edge);
                }
            }
            for (int k = 2; k < count; ++k)
                fill(cut[0], cut[k - 1], cut[k], solid);
        }
    }
    return rows;
}

namespace {
// A name's words without the number that tells copies apart: "Chair leg 2"
// and "Chair_leg.002" are "Chair", "leg".
QStringList nameWords(const QString &name) {
    QStringList words;
    QString word;
    for (const QChar c : name + ' ') {
        if (!c.isSpace() && c != '_' && c != '-' && c != '.') {
            word += c;
        } else if (!word.isEmpty()) {
            words << word;
            word.clear();
        }
    }
    const auto number = [](const QChar c) { return c.isDigit(); };
    while (words.size() > 1 && std::all_of(words.last().cbegin(), words.last().cend(), number))
        words.removeLast();
    if (!words.isEmpty())
        while (words.last().size() > 1 && words.last().back().isDigit())
            words.last().chop(1);
    return words;
}

// Where a mark is, for telling whether it touches another: a light's is a
// point.
LookBox touchBox(const LookMark &mark) {
    LookBox box = mark.box;
    if (box.empty)
        box.add(mark.at);
    return box;
}

// Whether two objects touch or go into each other, give or take a hair.
bool touching(const LookMark &a, const LookMark &b) {
    const LookBox one = touchBox(a), other = touchBox(b);
    const float slack = 1e-3f + 0.02f * qMin(one.radius(), other.radius());
    for (int axis = 0; axis < 3; ++axis)
        if (one.min[axis] > other.max[axis] + slack || other.min[axis] > one.max[axis] + slack)
            return false;
    return true;
}

// Calls `found` with each two of these marks that touch, the earlier first.
void eachTouching(const QVector<LookMark> &marks, const QVector<int> &among, const std::function<void(int, int)> &found) {
    if (among.size() < 2)
        return;
    // Each box with its own slack around it, which is no less than any two
    // are given.
    QVector<LookBox> boxes;
    for (int i : among) {
        LookBox box = touchBox(marks[i]);
        const float slack = 2e-3f + 0.021f * box.radius();
        box.min -= QVector3D(slack, slack, slack);
        box.max += QVector3D(slack, slack, slack);
        boxes << box;
    }
    const BoxTree tree(boxes);
    for (int a = 0; a < among.size(); ++a) {
        const LookBox &mine = boxes[a];
        tree.any(
            [&](const LookBox &box) {
                for (int axis = 0; axis < 3; ++axis)
                    if (mine.min[axis] > box.max[axis] || box.min[axis] > mine.max[axis])
                        return false;
                return true;
            },
            [&](int b) {
                if (b > a && touching(marks[among[a]], marks[among[b]]))
                    found(among[a], among[b]);
                return false;
            });
    }
}
} // namespace

QVector<LookGroup> lookGroups(const QVector<LookMark> &marks, const QVector<int> &apart) {
    const int count = int(marks.size());
    QVector<LookGroup> groups;
    QVector<bool> taken(count, false);
    const QSet<int> set(apart.cbegin(), apart.cend());
    const auto alone = [&](int i) { return !marks[i].visible || set.contains(marks[i].index); };

    // Parents with all below them, from the top down: one that is too much
    // of the scene stands alone and those below it are tried in turn.
    QVector<QVector<int>> children(count);
    QVector<int> open;
    for (int i = 0; i < count; ++i) {
        if (marks[i].parent >= 0 && marks[i].parent < count)
            children[marks[i].parent] << i;
        else
            open << i;
    }
    const int most = qMax(8, count / 3);
    while (!open.isEmpty()) {
        const int top = open.takeLast();
        if (children[top].isEmpty())
            continue;
        QVector<int> below{top};
        for (int k = 0; k < below.size(); ++k)
            below << children[below[k]];
        if (below.size() > most || std::any_of(below.cbegin(), below.cend(), alone)) {
            open << children[top];
            continue;
        }
        std::sort(below.begin(), below.end());
        LookGroup group{marks[top].name, {}};
        for (int i : std::as_const(below))
            taken[i] = true, group.rows << marks[i].index;
        groups << group;
    }

    // The rest by name and touch. Each one's words, its whole name without
    // a number, and whether the name says anything.
    QVector<QStringList> words(count);
    QVector<QString> bases(count);
    QHash<QString, int> uses;
    for (int i = 0; i < count; ++i) {
        words[i] = nameWords(marks[i].name);
        bases[i] = words[i].join(' ').toLower();
        ++uses[bases[i]];
    }
    const auto free = [&](int i) { return !taken[i] && !alone(i); };
    const auto telling = [&](int i) {
        return !bases[i].isEmpty() && uses[bases[i]] * 4 <= count * 3 && !meshKinds().contains(bases[i])
            && bases[i] != importedKind;
    };
    QVector<int> leader(count);
    std::iota(leader.begin(), leader.end(), 0);
    const auto leaderOf = [&](int i) {
        while (leader[i] != i)
            i = leader[i] = leader[leader[i]];
        return i;
    };
    const auto join = [&](int a, int b) {
        a = leaderOf(a), b = leaderOf(b);
        leader[qMax(a, b)] = qMin(a, b);
    };
    // Alike and touching.
    QHash<QString, QVector<int>> alike;
    for (int i = 0; i < count; ++i)
        if (free(i) && telling(i))
            alike[bases[i]] << i;
    for (const QVector<int> &same : std::as_const(alike))
        eachTouching(marks, same, join);
    // One after another in the list with one first word.
    for (int i = 0; i < count;) {
        QVector<int> run;
        for (; i < count && free(i) && telling(i)
             && (run.isEmpty() || words[run.first()].first().compare(words[i].first(), Qt::CaseInsensitive) == 0);
             ++i)
            run << i;
        eachTouching(marks, run, join);
        if (run.isEmpty())
            ++i;
    }
    // Names that follow one another and touch, and do so again elsewhere in
    // the scene. A chair's back touches its seat but not the legs listed
    // between them, so a few places back count too.
    QHash<QString, QVector<QPair<int, int>>> repeats;
    for (int i = 1; i < count; ++i)
        for (int back = 1; back <= 3 && i - back >= 0 && free(i) && telling(i); ++back) {
            const int before = i - back;
            if (!free(before) || !telling(before) || bases[before] == bases[i])
                break;
            if (touching(marks[before], marks[i]))
                repeats[bases[before] + '\n' + bases[i]] << qMakePair(before, i);
        }
    for (const auto &places : std::as_const(repeats))
        if (places.size() > 1)
            for (const auto &[before, i] : places)
                join(before, i);

    QHash<int, int> groupOf;
    for (int i = 0; i < count; ++i) {
        if (taken[i])
            continue;
        const int first = leaderOf(i);
        if (!groupOf.contains(first)) {
            groupOf.insert(first, int(groups.size()));
            groups << LookGroup{marks[first].name, {}};
        }
        groups[groupOf[first]].rows << marks[i].index;
    }
    // Named by the words they share, or by all their names.
    for (LookGroup &group : groups) {
        if (group.rows.size() < 2 || taken[group.rows.first()])
            continue;
        QStringList shared = words[group.rows.first()], names;
        for (int i : std::as_const(group.rows)) {
            int same = 0;
            while (same < shared.size() && same < words[i].size()
                   && shared[same].compare(words[i][same], Qt::CaseInsensitive) == 0)
                ++same;
            shared.resize(same);
            const QString name = words[i].join(' ');
            if (!names.contains(name))
                names << name;
        }
        group.name = shared.isEmpty() ? names.join('+') : shared.join(' ');
    }
    std::sort(groups.begin(), groups.end(),
              [](const LookGroup &a, const LookGroup &b) { return a.rows.first() < b.rows.first(); });
    return groups;
}

QString rowRanges(const QVector<int> &rows, int most) {
    QStringList runs;
    for (int i = 0; i < rows.size();) {
        int last = i;
        while (last + 1 < rows.size() && rows[last + 1] == rows[last] + 1)
            ++last;
        if (most > 0 && runs.size() == most) {
            runs << "…";
            break;
        }
        runs << (last == i ? QString::number(rows[i]) : QString("%1-%2").arg(rows[i]).arg(rows[last]));
        i = last + 1;
    }
    return runs.join(", ");
}

QString LegendLine::text(int plainer) const {
    QString line = rowRanges(rows, 3) + ' ' + names.join(span ? QStringLiteral(" … ") : QStringLiteral(", "));
    if (groups > 1 && groups < rows.size())
        line += QString(" ×%1").arg(groups);
    if (plainer < 2 && span && !kind.isEmpty())
        line += QString(" (%1)").arg(kind);
    if (plainer < 1 && rows.size() > 1)
        line += QString(", %1 objects").arg(rows.size());
    return visible ? line : line + " (hidden)";
}

QVector<LegendLine> legendLines(const QVector<LookMark> &marks, int room) {
    QVector<LegendLine> lines;
    for (const LookGroup &group : lookGroups(marks)) {
        const LookMark &first = marks[group.rows.first()];
        const bool alone = group.rows.size() == 1;
        const LegendLine line{group.rows, {alone ? first.name : group.name},
                              nameWords(alone ? first.name : group.name).join(' '), alone ? first.kind : QString(),
                              1, first.visible, false};
        lines << line;
    }
    const auto joinAlike = [&](bool anyKind) {
        QVector<LegendLine> joined;
        for (const LegendLine &line : std::as_const(lines)) {
            LegendLine *last = joined.isEmpty() ? nullptr : &joined.last();
            const bool same = last && last->visible == line.visible && !line.base.isEmpty() && last->base == line.base;
            if (same && !last->span && !line.span && last->names == line.names) {
                last->rows << line.rows;
                ++last->groups;
            } else if (same && (last->span || last->groups == 1) && !line.kind.isEmpty()
                       && (last->kind == line.kind || anyKind)) {
                last->rows << line.rows;
                last->names = {last->names.first(), line.names.last()};
                last->span = true;
                if (last->kind != line.kind)
                    last->kind.clear();
            } else {
                joined << line;
            }
        }
        lines = joined;
    };
    joinAlike(false);
    if (lines.size() > room)
        joinAlike(true);
    // Neighbours together, the two shortest first and of those the earliest.
    // Each line knows the one before and after it that is left, and every two
    // neighbours wait in order of their length.
    const int all = int(lines.size());
    QVector<qsizetype> lengths;
    QVector<int> previous(all), next(all);
    for (int i = 0; i < all; ++i) {
        lengths << lines[i].text(2).size();
        previous[i] = i - 1, next[i] = i + 1 < all ? i + 1 : -1;
    }
    std::set<std::pair<qsizetype, int>> pairs;
    // What is hidden stays apart from what shows as long as it can.
    const auto pairOf = [&](int i) {
        return std::pair(lengths[i] + lengths[next[i]] + (lines[i].visible == lines[next[i]].visible ? 0 : 100000), i);
    };
    QVector<bool> gone(all, false);
    int left = all;
    if (left > qMax(room, 1))
        for (int i = 0; i + 1 < all; ++i)
            pairs.insert(pairOf(i));
    while (left > qMax(room, 1)) {
        const int shortest = pairs.begin()->second, other = next[shortest], before = previous[shortest], after = next[other];
        pairs.erase(pairs.begin());
        if (before >= 0)
            pairs.erase(pairOf(before));
        if (after >= 0)
            pairs.erase(pairOf(other));
        LegendLine &line = lines[shortest];
        line.rows << lines[other].rows;
        for (const QString &name : std::as_const(lines[other].names))
            if (!line.names.contains(name))
                line.names << name;
        line.base.clear();
        line.groups = 1;
        line.span = false;
        line.visible = line.visible || lines[other].visible;
        lengths[shortest] = line.text(2).size();
        gone[other] = true;
        --left;
        next[shortest] = after;
        if (after >= 0)
            previous[after] = shortest, pairs.insert(pairOf(shortest));
        if (before >= 0)
            pairs.insert(pairOf(before));
    }
    QVector<LegendLine> kept;
    for (int i = 0; i < all; ++i)
        if (!gone[i])
            kept << lines[i];
    lines = kept;
    for (LegendLine &line : lines)
        std::sort(line.rows.begin(), line.rows.end());
    return lines;
}

QFont lookFont(int pixels, bool bold) {
    QFont font;
    font.setStyleHint(QFont::SansSerif);
    font.setFamilies({"DejaVu Sans", "Noto Sans", "Liberation Sans"});
    font.setPixelSize(pixels);
    font.setBold(bold);
    return font;
}

namespace {
// The sheet's colours: a plain dark ground, faint grid lines, and the
// viewport's axis colours (its default theme's red, green and blue).
const QColor groundColor("#26282e");
const QColor letterboxColor("#1b1c20");
const QColor gridColor(255, 255, 255, 34);
const QColor tickColor(255, 255, 255, 120);
const QColor captionColor("#14151a");
const QColor textColor("#e6e6e9");
const QColor xColor("#f7768e"), yColor("#9ece6a"), zColor("#7aa2f7");

QColor axisColor(const QString &axis) {
    return axis.endsWith('X') ? xColor : axis.endsWith('Y') ? yColor : zColor;
}

// A crowded tile's labels, and its tags, which are the index alone.
QFont crowdedFont() { return lookFont(11, true); }
QFont tagFont() { return lookFont(10, true); }

// The world coordinate on the axis a view direction runs along, of a point
// `along` units that way from the origin.
double worldCoordinate(const QVector3D &direction, double along) {
    return axisName(direction).startsWith('-') ? -along : along;
}

// The side views' grid: lines a spacing apart in the view's own plane, the
// two through the origin in their axes' colours, their coordinates along
// the bottom and left edges.
void drawOrthographicGrid(QPainter &painter, const LookView &view, const QPointF &offset, double spacing) {
    const QRectF area = QRectF(view.area).translated(offset);
    const QVector3D right = view.right(), up = view.up();
    const double pixels = spacing * view.pixelsPerUnit;
    // Every line, or every other or fifth when the numbers would crowd.
    const int every = pixels >= 34 ? 1 : pixels >= 17 ? 2 : 5;
    painter.save();
    painter.setClipRect(area);
    painter.setFont(lookFont(10));
    const QPointF origin = projectToTile(view, {0, 0, 0}) + offset;
    const auto lines = [&](bool vertical) {
        const double from = vertical ? area.left() : area.top(), to = vertical ? area.right() : area.bottom();
        const double zero = vertical ? origin.x() : origin.y();
        const int first = int(std::ceil((from - zero) / pixels)), last = int(std::floor((to - zero) / pixels));
        for (int k = first; k <= last; ++k) {
            const double at = zero + k * pixels;
            const QVector3D direction = vertical ? right : up;
            // Down the screen is minus up.
            const double along = vertical ? k * spacing : -k * spacing;
            if (k == 0) {
                painter.setPen(QPen(axisColor(axisName(vertical ? up : right)), 2));
            } else {
                painter.setPen(QPen(gridColor, 1));
            }
            if (vertical)
                painter.drawLine(QPointF(at, area.top()), QPointF(at, area.bottom()));
            else
                painter.drawLine(QPointF(area.left(), at), QPointF(area.right(), at));
            if (k % every != 0)
                continue;
            painter.setPen(tickColor);
            const QString text = shortNumber(worldCoordinate(direction, along));
            if (vertical)
                painter.drawText(QRectF(at + 2, area.bottom() - 14, 60, 14), Qt::AlignLeft | Qt::AlignVCenter, text);
            else
                painter.drawText(QRectF(area.left() + 2, at - 14, 60, 14), Qt::AlignLeft | Qt::AlignVCenter, text);
        }
    };
    lines(true);
    lines(false);
    // Each axis named at its positive end, where the line through the
    // origin along it leaves the picture: "+X" at the left in a view from
    // the back.
    painter.setFont(lookFont(11, true));
    const QString across = axisName(right), tall = axisName(up);
    const QString acrossName = QString("+") + across.back(), tallName = QString("+") + tall.back();
    if (origin.y() > area.top() && origin.y() < area.bottom()) {
        painter.setPen(axisColor(across));
        const QRectF box = across.startsWith('+') ? QRectF(area.right() - 26, origin.y() - 17, 24, 14)
                                                  : QRectF(area.left() + 2, origin.y() - 17, 24, 14);
        painter.drawText(box, Qt::AlignCenter, acrossName);
    }
    if (origin.x() > area.left() && origin.x() < area.right()) {
        painter.setPen(axisColor(tall));
        const QRectF box = tall.startsWith('+') ? QRectF(origin.x() + 3, area.top() + 2, 24, 14)
                                                : QRectF(origin.x() + 3, area.bottom() - 30, 24, 14);
        painter.drawText(box, Qt::AlignCenter, tallName);
    }
    painter.restore();
}

// A segment of the ground in a perspective view, cut where it passes
// behind the eye.
bool clipToFront(const LookView &view, QVector3D *a, QVector3D *b) {
    const QQuaternion inverse = view.rotation.inverted();
    const float near = 0.05f;
    const float za = inverse.rotatedVector(*a - view.position).z(), zb = inverse.rotatedVector(*b - view.position).z();
    if (za > -near && zb > -near)
        return false;
    if (za > -near)
        *a = *a + (*b - *a) * ((-near - za) / (zb - za));
    else if (zb > -near)
        *b = *a + (*b - *a) * ((-near - za) / (zb - za));
    return true;
}

// The ground grid in perspective: lines a spacing apart on y = 0 around the
// box, X's axis red and Z's blue.
void drawGroundGrid(QPainter &painter, const LookView &view, const QPointF &offset, double spacing,
                    const LookBox &box) {
    const QRectF area = QRectF(view.area).translated(offset);
    painter.save();
    painter.setClipRect(area);
    const double reach = qMax(box.size().x(), box.size().z()) * 0.5 + 2 * spacing;
    double x0 = std::floor((box.min.x() - reach) / spacing), x1 = std::ceil((box.max.x() + reach) / spacing);
    double z0 = std::floor((box.min.z() - reach) / spacing), z1 = std::ceil((box.max.z() + reach) / spacing);
    // At most a hundred lines each way, about the box's middle.
    const auto narrow = [](double &low, double &high) {
        if (high - low > 100) {
            const double middle = std::round((low + high) / 2);
            low = middle - 50, high = middle + 50;
        }
    };
    narrow(x0, x1);
    narrow(z0, z1);
    painter.setRenderHint(QPainter::Antialiasing);
    const auto segment = [&](QVector3D a, QVector3D b, const QPen &pen) {
        if (!clipToFront(view, &a, &b))
            return;
        painter.setPen(pen);
        painter.drawLine(projectToTile(view, a) + offset, projectToTile(view, b) + offset);
    };
    for (double i = x0; i <= x1; ++i)
        segment(QVector3D(float(i * spacing), 0, float(z0 * spacing)), QVector3D(float(i * spacing), 0, float(z1 * spacing)),
                i == 0 ? QPen(zColor, 2) : QPen(gridColor, 1));
    for (double i = z0; i <= z1; ++i)
        segment(QVector3D(float(x0 * spacing), 0, float(i * spacing)), QVector3D(float(x1 * spacing), 0, float(i * spacing)),
                i == 0 ? QPen(xColor, 2) : QPen(gridColor, 1));
    painter.restore();
}

// Which way X, Y and Z run in a turned view, in its lower left corner.
void drawAxisTriad(QPainter &painter, const LookView &view, const QPointF &offset) {
    const QRectF area = QRectF(view.area).translated(offset);
    const QPointF centre(area.left() + 30, area.bottom() - 30);
    const QQuaternion inverse = view.rotation.inverted();
    struct Arm {
        QVector3D local;
        QString name;
        QColor color;
    };
    QVector<Arm> arms{{inverse.rotatedVector({1, 0, 0}), "X", xColor},
                      {inverse.rotatedVector({0, 1, 0}), "Y", yColor},
                      {inverse.rotatedVector({0, 0, 1}), "Z", zColor}};
    // The arm furthest from the eye first, so the nearest is drawn over it.
    std::sort(arms.begin(), arms.end(), [](const Arm &a, const Arm &b) { return a.local.z() < b.local.z(); });
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setFont(lookFont(11, true));
    for (const Arm &arm : arms) {
        const QPointF tip = centre + QPointF(arm.local.x(), -arm.local.y()) * 20;
        painter.setPen(QPen(arm.color, 2));
        painter.drawLine(centre, tip);
        const QPointF text = centre + QPointF(arm.local.x(), -arm.local.y()) * 27;
        painter.drawText(QRectF(text.x() - 7, text.y() - 7, 14, 14), Qt::AlignCenter, arm.name);
    }
    painter.restore();
}

// A bone as a slim kite from its head to its tail, over whatever it is inside.
void drawBone(QPainter &painter, const QPointF &head, const QPointF &tail) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    const QPointF along = tail - head;
    const double length = std::hypot(along.x(), along.y());
    const QPointF aside = length > 0 ? QPointF(-along.y(), along.x()) / length * std::clamp(length * 0.1, 2.0, 7.0) : QPointF(3, 0);
    QPainterPath kite(head);
    kite.lineTo(head + along * 0.15 + aside);
    kite.lineTo(tail);
    kite.lineTo(head + along * 0.15 - aside);
    kite.closeSubpath();
    painter.setPen(QPen(QColor(20, 20, 24, 220), 1.2));
    painter.setBrush(QColor(125, 207, 255, 170));
    painter.drawPath(kite);
    painter.drawEllipse(head, 2, 2);
    painter.restore();
}

void drawMarker(QPainter &painter, const QPointF &at, const LookMark &mark) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(QColor(20, 20, 24), 1.5));
    if (isCameraKind(mark.kind)) {
        painter.setBrush(QColor("#c0caf5"));
        painter.drawRect(QRectF(at.x() - 5, at.y() - 4, 10, 8));
    } else {
        painter.setBrush(QColor("#e0af68"));
        QPainterPath diamond;
        diamond.moveTo(at + QPointF(0, -6));
        diamond.lineTo(at + QPointF(6, 0));
        diamond.lineTo(at + QPointF(0, 6));
        diamond.lineTo(at + QPointF(-6, 0));
        diamond.closeSubpath();
        painter.drawPath(diamond);
    }
    painter.restore();
}
} // namespace

QRectF drawnRect(const LookView &view, const LookBox &box, const QPointF &offset) {
    if (box.empty)
        return {};
    double left = 1e18, top = 1e18, right = -1e18, bottom = -1e18;
    for (int i = 0; i < 8; ++i) {
        bool front = false;
        const QPointF at = projectToTile(view,
                                         QVector3D(i & 1 ? box.max.x() : box.min.x(), i & 2 ? box.max.y() : box.min.y(),
                                                   i & 4 ? box.max.z() : box.min.z()),
                                         &front)
                           + offset;
        if (!front)
            return {};
        left = qMin(left, at.x()), right = qMax(right, at.x());
        top = qMin(top, at.y()), bottom = qMax(bottom, at.y());
    }
    return QRectF(QPointF(left, top), QPointF(right, bottom));
}

namespace {
// The legend, in a slot the tiles leave free: every object by index, name
// and kind, in its colour, hidden ones said so; then the frame and scale.
// With more objects than lines, legendLines() instead.
void drawLegend(QPainter &painter, const QRect &slot, const LookSheet &sheet, bool leftOut) {
    painter.save();
    painter.setClipRect(slot);
    painter.fillRect(slot, groundColor);
    const QRect strip(slot.topLeft(), QSize(slot.width(), sheet.layout.caption));
    painter.fillRect(strip, captionColor);
    painter.setPen(textColor);
    QStringList notes{QString("frame %1 · grid %2").arg(sheet.frame).arg(shortNumber(sheet.gridSpacing))};
    for (const LookView &view : sheet.views)
        if (view.orthographic && view.name != "camera") {
            notes << QString("side views: 1 px = %1 units").arg(QString::number(1 / view.pixelsPerUnit, 'g', 3));
            break;
        }
    if (leftOut)
        notes.prepend("not all labelled: --object <index> looks closer");
    QFont font = lookFont(12);
    double line = QFontMetricsF(font).height() + 3;
    const QRectF body = QRectF(slot).adjusted(10, sheet.layout.caption + 6, -10, -6 - notes.size() * line);
    int perColumn = qMax(1, int(body.height() / line));
    int columns = sheet.marks.size() > perColumn ? 2 : 1;
    const bool grouped = sheet.marks.size() > perColumn * columns;
    painter.setFont(lookFont(13, true));
    painter.drawText(strip.adjusted(8, 0, -8, 0), Qt::AlignLeft | Qt::AlignVCenter,
                     grouped ? QString("%1 objects · index name").arg(sheet.marks.size())
                             : QString("objects · index name (kind)"));
    QVector<LegendLine> lines;
    if (grouped) {
        // Smaller, as there is more to say.
        font = lookFont(11);
        const double small = QFontMetricsF(font).height() + 1;
        perColumn = qMax(1, int(body.height() / small));
        lines = legendLines(sheet.marks, perColumn * 2);
        columns = lines.size() > perColumn ? 2 : 1;
        perColumn = columns == 2 ? int(lines.size() + 1) / 2 : perColumn;
        line = small;
    }
    const QFontMetricsF metrics(font);
    const double width = body.width() / columns;
    painter.setFont(font);
    painter.setRenderHint(QPainter::Antialiasing);
    for (int i = 0; i < (grouped ? lines.size() : sheet.marks.size()); ++i) {
        const LookMark &mark = sheet.marks[grouped ? lines[i].rows.first() : i];
        const QPointF at(body.left() + (i / perColumn) * width, body.top() + (i % perColumn) * line);
        const double wide = width - 17;
        QString text = QString("%1 %2 (%3)").arg(mark.index).arg(mark.name, mark.kind);
        const bool visible = grouped ? lines[i].visible : mark.visible;
        if (grouped) {
            text = lines[i].text();
            for (int plainer = 1; plainer <= 2 && metrics.horizontalAdvance(text) > wide; ++plainer)
                text = lines[i].text(plainer);
        } else if (!visible) {
            text += mark.tool ? " (not drawn itself)" : " (hidden)";
        }
        painter.setPen(Qt::NoPen);
        painter.setBrush(mark.color);
        painter.drawRoundedRect(QRectF(at.x(), at.y() + (line - 10) / 2, 10, 10), 2, 2);
        painter.setPen(visible ? textColor : tickColor);
        painter.drawText(QRectF(at.x() + 15, at.y(), wide, line), Qt::AlignLeft | Qt::AlignVCenter,
                         metrics.elidedText(text, Qt::ElideRight, wide));
    }
    const QFont noteFont = lookFont(12);
    const double noteLine = QFontMetricsF(noteFont).height() + 3;
    painter.setFont(noteFont);
    painter.setPen(textColor);
    for (int n = 0; n < notes.size(); ++n)
        painter.drawText(QRectF(slot.left() + 10, slot.bottom() - 4 - (notes.size() - n) * noteLine, slot.width() - 20, noteLine),
                         Qt::AlignLeft | Qt::AlignVCenter, notes[n]);
    painter.setPen(QPen(QColor("#0b0b0e"), 1));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(QRectF(slot).adjusted(0.5, 0.5, -0.5, -0.5));
    painter.restore();
}

// The marks a view shows: each visible object whose middle is in its
// picture, with where that is in the tile's drawing area.
QVector<QPair<int, QPointF>> marksInView(const LookSheet &sheet, const LookView &view) {
    QVector<QPair<int, QPointF>> shown;
    for (int m = 0; m < sheet.marks.size(); ++m) {
        bool front = false;
        const QPointF at = projectToTile(view, sheet.marks[m].at, &front);
        if (sheet.marks[m].visible && front && QRectF(view.area).contains(at))
            shown << qMakePair(m, at);
    }
    return shown;
}

// How much of each of `count` things shows in a picture that has the number
// of one at every pixel (or -1), and the pixel best placed for a label on
// it: the furthest from its edges, sideways counting a quarter, as labels
// are wide.
struct Spot {
    int seen = 0;
    QPoint at;
    float room = 0;
};
QVector<Spot> findSpots(const QVector<int> &picture, const QSize &size, int count) {
    const int width = size.width(), height = size.height();
    const float across = 0.25f;
    QVector<Spot> spots(count);
    QVector<float> room(picture.size(), 0);
    const auto from = [&](int at, int x, int y, int dx, int dy, float step) {
        const int nx = x + dx, ny = y + dy, other = ny * width + nx;
        if (nx < 0 || ny < 0 || nx >= width || ny >= height || picture[other] != picture[at])
            return step;
        return room[other] + step;
    };
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            if (const int at = y * width + x; picture[at] >= 0)
                room[at] = qMin(from(at, x, y, -1, 0, across), from(at, x, y, 0, -1, 1));
    for (int y = height - 1; y >= 0; --y)
        for (int x = width - 1; x >= 0; --x) {
            const int at = y * width + x;
            if (picture[at] < 0)
                continue;
            room[at] = qMin(room[at], qMin(from(at, x, y, 1, 0, across), from(at, x, y, 0, 1, 1)));
            Spot &spot = spots[picture[at]];
            ++spot.seen;
            if (room[at] > spot.room)
                spot.room = room[at], spot.at = QPoint(x, y);
        }
    return spots;
}

// What a crowded tile labels as one: a group, or an object alone.
struct Unit {
    QVector<int> rows;
    QString name;
    Spot spot;
    QPointF middle;
    bool marker = false, focus = false;
};

// The labels of a crowded tile, in the sheet's pixels, and what became of
// every object: see composeLookSheet() in look.h for the rules.
QVector<LookLabel> crowdedLabels(const LookSheet &sheet, int i, const QVector<LookGroup> &groups, LookMarking *marking) {
    const LookView &view = sheet.views[i];
    const QSize size = view.area.size();
    const int width = size.width(), height = size.height();
    const QPointF offset = sheet.layout.pictures[i].topLeft() + view.area.topLeft();
    const QVector<int> &seen = sheet.seen[i];
    const QVector<bool> behind = sheet.behind.value(i);
    const QFontMetricsF labelMetrics(crowdedFont()), tagMetrics(tagFont());
    const QRectF bounds = QRectF(QPointF(0, 0), QSizeF(size)).adjusted(1, 1, -1, -1);
    marking->crowded = true;

    QHash<int, QPointF> middles;
    for (const auto &[m, at] : marksInView(sheet, view))
        middles.insert(m, at - view.area.topLeft());
    const QVector<Spot> each = findSpots(seen, size, int(sheet.marks.size()));
    const auto textOf = [&](const QVector<int> &rows, const QString &name) {
        return labelMetrics.elidedText(rowRanges(rows, 2) + ' ' + name, Qt::ElideRight, qMax(60.0, width * 0.4));
    };
    const auto labelSize = [&](const QString &text) {
        return QSizeF(labelMetrics.horizontalAdvance(text) + 7, labelMetrics.height());
    };
    // Whether a box this size about the spot is on `thing` nearly all over.
    const auto fits = [&](const QVector<int> &picture, int thing, const QPoint &at, const QSizeF &box) {
        const int left = int(at.x() - box.width() / 2), top = int(at.y() - box.height() / 2);
        const int right = int(left + box.width()), bottom = int(top + box.height());
        if (left < 0 || top < 0 || right >= width || bottom >= height)
            return false;
        int on = 0;
        for (int y = top; y <= bottom; ++y)
            for (int x = left; x <= right; ++x)
                on += picture[y * width + x] == thing;
        return on >= 0.9 * (right - left + 1) * (bottom - top + 1);
    };

    // A marker, as a light's, is drawn over everything and small, so it
    // stands in line as something of a middling size would.
    const int markerSeen = width * height / 250;
    QVector<Unit> units;
    for (const LookGroup &group : groups) {
        QVector<Unit> parts;
        bool room = true;
        for (int row : group.rows) {
            const LookMark &mark = sheet.marks[row];
            // One of a crowd's bones is named only when it is asked for.
            if (mark.kind == boneKind && !sheet.focus.contains(row))
                continue;
            Unit part{{row}, mark.name, each[row], middles.value(row), mark.marker, sheet.focus.contains(row)};
            if (mark.marker && middles.contains(row) && !behind.value(row))
                part.spot = {markerSeen, part.middle.toPoint(), 0};
            if (part.spot.seen > 0)
                room = room && !mark.marker && fits(seen, row, part.spot.at, labelSize(textOf(part.rows, part.name)));
            parts << part;
        }
        // Parts with room for their own labels need no shared one.
        if (group.rows.size() == 1 || room) {
            units << parts;
            continue;
        }
        Unit whole{group.rows, group.name, {}, {}, false, false};
        int inView = 0;
        for (const Unit &part : std::as_const(parts))
            if (middles.contains(part.rows.first()))
                whole.middle += part.middle, ++inView;
        if (inView > 0)
            whole.middle /= inView;
        units << whole;
    }
    QVector<int> unitOf(sheet.marks.size(), -1);
    for (int u = 0; u < units.size(); ++u)
        for (int row : std::as_const(units[u].rows))
            unitOf[row] = u;
    QVector<int> picture(seen.size());
    std::transform(seen.cbegin(), seen.cend(), picture.begin(), [&](int row) { return row < 0 ? -1 : unitOf[row]; });
    const QVector<Spot> spots = findSpots(picture, size, int(units.size()));
    for (int u = 0; u < units.size(); ++u)
        if (!units[u].marker)
            units[u].spot = spots[u];

    // How much each pixel matters, summed from the top left so a box's share
    // is read at once: something small under a label is lost altogether, and
    // a floor still shows all round it.
    QVector<double> sums((width + 1) * (height + 1), 0);
    const double labelArea = labelMetrics.height() * 60;
    QVector<int> filled((width + 1) * (height + 1), 0);
    QVector<double> matters(units.size());
    for (int u = 0; u < units.size(); ++u)
        matters[u] = qBound(0.1, 3 * labelArea / qMax(1, spots[u].seen), 1.0);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            const int u = picture[y * width + x], corner = y * (width + 1) + x, under = corner + width + 1;
            sums[under + 1] = sums[corner + 1] + sums[under] - sums[corner] + (u < 0 ? 0 : matters[u]);
            filled[under + 1] = filled[corner + 1] + filled[under] - filled[corner] + (u >= 0);
        }
    const auto within = [&](const auto &sums, const QRectF &box) {
        const int left = qBound(0, int(box.left()), width), right = qBound(0, int(box.right()) + 1, width);
        const int top = qBound(0, int(box.top()), height), bottom = qBound(0, int(box.bottom()) + 1, height);
        return double(sums[bottom * (width + 1) + right] - sums[top * (width + 1) + right]
                      - sums[bottom * (width + 1) + left] + sums[top * (width + 1) + left]);
    };

    QVector<QRectF> taken;
    for (auto it = middles.cbegin(); it != middles.cend(); ++it)
        if (sheet.marks[it.key()].marker)
            taken << QRectF(it.value() - QPointF(7, 7), QSizeF(14, 14));
    // The best place for a box within `reach` of the unit: on it when it
    // fits there, or else just off its edge, near and over nothing that
    // matters. False when there is none.
    const auto place = [&](int u, const QSizeF &box, double reach, QRectF *best) {
        const Unit &unit = units[u];
        const QPointF spot = QPointF(unit.spot.at) + QPointF(0.5, 0.5);
        const auto free = [&](const QRectF &at) {
            const QRectF padded = at.adjusted(-2, -2, 2, 2);
            return bounds.contains(at)
                && std::none_of(taken.cbegin(), taken.cend(), [&](const QRectF &other) { return padded.intersects(other); });
        };
        const QRectF on(spot - QPointF(box.width() / 2, box.height() / 2), box);
        if (!unit.marker && fits(picture, u, unit.spot.at, box) && free(on)) {
            *best = on;
            return true;
        }
        double least = 1e18;
        for (int turn = 0; turn < 16; ++turn) {
            const double angle = turn * M_PI / 8, dx = std::cos(angle), dy = std::sin(angle);
            // Out to the unit's edge that way.
            double edge = unit.marker ? 8 : 0;
            if (!unit.marker)
                for (int x, y; edge < reach; ++edge) {
                    x = int(spot.x() + dx * edge), y = int(spot.y() + dy * edge);
                    if (x < 0 || y < 0 || x >= width || y >= height || picture[y * width + x] != u)
                        break;
                }
            for (double out : {2.0, 7.0, 13.0, 20.0, 28.0, 38.0, 50.0}) {
                const double distance = edge + out;
                if (distance > reach)
                    break;
                // The box's near edge there, or its corner on a slant.
                const QPointF centre = spot + QPointF(dx, dy) * distance
                    + QPointF(qBound(-1.0, dx * 1.5, 1.0) * box.width() / 2, qBound(-1.0, dy * 1.5, 1.0) * box.height() / 2);
                const QRectF at(centre - QPointF(box.width() / 2, box.height() / 2), box);
                if (!free(at))
                    continue;
                const double cost = distance + 90 * within(sums, at) / (box.width() * box.height());
                if (cost < least)
                    least = cost, *best = at;
            }
        }
        return least < 1e18;
    };

    // What is asked for first, hidden or not; then what shows the most.
    // Among those that show about as much, a step of the golden ratio from
    // one to the next, which spreads the labels over a field of copies
    // rather than spending them all on its first rows.
    QVector<int> order;
    for (int u = 0; u < units.size(); ++u) {
        const Unit &unit = units[u];
        if (unit.focus && unit.spot.seen == 0 && middles.contains(unit.rows.first()))
            units[u].spot.at = unit.middle.toPoint(), order << u;
        else if (unit.spot.seen > 0)
            order << u;
    }
    const auto sizeClass = [&](int u) { return int(2 * std::log2(units[u].spot.seen + 1)); };
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
        if (units[a].focus != units[b].focus)
            return units[a].focus;
        const int sizeA = sizeClass(a), sizeB = sizeClass(b);
        return sizeA != sizeB ? sizeA > sizeB : std::fmod(a * 0.6180339887, 1) < std::fmod(b * 0.6180339887, 1);
    });
    // The shares of what the picture shows that labels may cover, and labels
    // and tags together, and the share of the whole picture they may take.
    const double shows = filled.last(), whole = double(width) * height;
    const double labelShare = 0.12, tagShare = 0.18, pictureShare = 0.2;
    double covered = 0, used = 0;
    QVector<int> how(units.size(), 0);
    QVector<LookLabel> labels;
    for (int u : std::as_const(order)) {
        const Unit &unit = units[u];
        if (!unit.focus && (used >= pictureShare * whole || covered > tagShare * shows))
            break;
        const int first = unit.rows.first();
        LookLabel label{first, unit.name, view.name, unit.middle + offset, {}, behind.value(first), false, unit.rows, {}};
        if (unit.rows.size() > 1)
            label.behind = false;
        const QSizeF full = labelSize(textOf(unit.rows, unit.name));
        const QSizeF tag(tagMetrics.horizontalAdvance(rowRanges(unit.rows, 1)) + 5, tagMetrics.height() - 1);
        QRectF box;
        const auto affords = [&](double part) {
            return used + box.width() * box.height() <= pictureShare * whole && covered + within(filled, box) <= part * shows;
        };
        if (!place(u, full, unit.focus ? 160 : 60, &box) || !(unit.focus || affords(labelShare))) {
            // A speck needs no tag: nobody can tell what it points at.
            if (unit.spot.seen < 12 || !place(u, tag, 34, &box) || !affords(tagShare))
                continue;
            label.tag = true;
        }
        used += box.width() * box.height();
        covered += within(filled, box);
        taken << box;
        how[u] = label.tag ? 2 : 1;
        label.box = box.translated(offset);
        label.point = QPointF(unit.spot.at) + QPointF(0.5, 0.5) + offset;
        labels << label;
    }
    for (int row = 0; row < sheet.marks.size(); ++row) {
        const int u = unitOf[row];
        const bool inSight = each[row].seen > 0 || (sheet.marks[row].marker && middles.contains(row) && !behind.value(row));
        if (how[u] > 0)
            (units[u].rows.size() > 1 ? marking->grouped : how[u] == 1 ? marking->labelled : marking->tagged) << row;
        else if (inSight)
            marking->leftOut << row;
        else
            (middles.contains(row) ? marking->hidden : marking->outOfView) << row;
    }
    return labels;
}

// Crowded labels as drawn: the text on a dark plate with an edge in the
// object's colour, and where it isn't on its object a line to it.
void drawCrowdedLabels(QPainter &painter, const LookSheet &sheet, const QVector<LookLabel> &labels) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    for (const LookLabel &label : labels) {
        if (label.box.contains(label.point))
            continue;
        const QPointF nearest(qBound(label.box.left(), label.point.x(), label.box.right()),
                              qBound(label.box.top(), label.point.y(), label.box.bottom()));
        painter.setPen(QPen(QColor(16, 16, 20, 200), 3));
        painter.drawLine(label.point, nearest);
        painter.setPen(QPen(QColor(255, 255, 255, 220), 1));
        painter.drawLine(label.point, nearest);
        if (sheet.marks[label.index].marker)
            continue;
        painter.setBrush(Qt::white);
        painter.setPen(QPen(QColor(16, 16, 20), 1));
        painter.drawEllipse(label.point, 2, 2);
    }
    for (const LookLabel &label : labels) {
        const QFont font = label.tag ? tagFont() : crowdedFont();
        const QString text = label.tag ? rowRanges(label.rows, 1) : rowRanges(label.rows, 2) + ' ' + label.name;
        painter.setFont(font);
        painter.setPen(QPen(sheet.marks[label.index].color, 1.2));
        painter.setBrush(QColor(16, 16, 20, 205));
        painter.drawRoundedRect(label.box, 2.5, 2.5);
        painter.setPen(textColor);
        painter.drawText(label.box, Qt::AlignCenter,
                         QFontMetricsF(font).elidedText(text, Qt::ElideRight, label.box.width() - 2));
    }
    painter.restore();
}
} // namespace

bool crowdedTile(const LookSheet &sheet, int view) {
    const QFontMetricsF metrics(lookFont(12, true));
    const LookView &tile = sheet.views[view];
    double covered = 0;
    for (const auto &[m, at] : marksInView(sheet, tile)) {
        const QString text = QString::number(sheet.marks[m].index) + ' ' + sheet.marks[m].name;
        covered += (metrics.horizontalAdvance(text) + 8) * (metrics.height() + 2);
    }
    return covered * 3 > double(tile.area.width()) * tile.area.height();
}

QImage composeLookSheet(const LookSheet &sheet, const QVector<QImage> &pictures, QVector<LookLabel> *labels,
                        QVector<LookMarking> *markings) {
    const SheetLayout &layout = sheet.layout;
    QImage image(layout.sheet, QImage::Format_ARGB32_Premultiplied);
    image.fill(letterboxColor);
    QPainter painter(&image);
    const QFont labelFont = lookFont(12, true);
    const QFontMetricsF labelMetrics(labelFont);
    // What the ground grid of a perspective view is laid around.
    LookBox all;
    for (const LookMark &mark : sheet.marks)
        if (mark.visible && !mark.marker)
            all.add(mark.box);
    if (all.empty)
        all.add(QVector3D(0, 0, 0));
    if (labels)
        labels->clear();
    if (markings)
        markings->clear();
    const bool crowded = std::any_of(sheet.seen.cbegin(), sheet.seen.cend(), [](const auto &rows) { return !rows.isEmpty(); });
    const QVector<LookGroup> groups = crowded ? lookGroups(sheet.marks, sheet.focus) : QVector<LookGroup>();
    bool leftOut = false;
    constexpr int fewBones = 8;
    const auto bones = std::count_if(sheet.marks.cbegin(), sheet.marks.cend(), [](const LookMark &mark) { return mark.kind == boneKind; });

    for (int i = 0; i < sheet.views.size() && i < layout.tiles.size(); ++i) {
        const LookView &view = sheet.views[i];
        const QRect tile = layout.tiles[i], drawing = layout.pictures[i];
        const QPointF offset = drawing.topLeft();
        const QRect area = view.area.translated(drawing.topLeft());
        painter.setClipRect(drawing);
        painter.fillRect(area, groundColor);
        if (view.orthographic && view.name != "camera")
            drawOrthographicGrid(painter, view, offset, sheet.gridSpacing);
        else if (view.name != "camera")
            drawGroundGrid(painter, view, offset, sheet.gridSpacing, all);
        const QImage picture = pictures.value(i);
        if (!picture.isNull())
            painter.drawImage(QRectF(area), picture);
        if (view.hasBehind())
            drawAxisTriad(painter, view, offset);

        // What this view shows: each visible object whose middle is in it.
        QVector<int> shown;
        QVector<QPointF> anchors;
        for (const auto &[m, at] : marksInView(sheet, view)) {
            shown << m;
            anchors << at + offset;
        }
        for (int s = 0; s < shown.size(); ++s)
            if (const LookMark &mark = sheet.marks[shown[s]]; mark.kind == boneKind) {
                bool front = false;
                const QPointF tail = projectToTile(view, mark.tail, &front) + offset;
                if (front)
                    drawBone(painter, anchors[s], tail);
            } else if (mark.marker) {
                drawMarker(painter, anchors[s], mark);
            }
        LookMarking marking;
        // The names of a whole skeleton would cover what it is in; those
        // asked for by name keep theirs.
        const auto unnamed = [&](int m) { return sheet.marks[m].kind == boneKind && bones > fewBones && !sheet.focus.contains(m); };
        for (qsizetype s = shown.size() - 1; s >= 0; --s)
            if (unnamed(shown[s])) {
                marking.leftOut << sheet.marks[shown[s]].index;
                shown.remove(s), anchors.remove(s);
            }
        std::sort(marking.leftOut.begin(), marking.leftOut.end());
        marking.tile = view.name;
        if (sheet.labels && !sheet.seen.value(i).isEmpty()) {
            const QVector<LookLabel> drawn = crowdedLabels(sheet, i, groups, &marking);
            drawCrowdedLabels(painter, sheet, drawn);
            leftOut = leftOut || !marking.leftOut.isEmpty();
            if (labels)
                *labels << drawn;
        } else if (sheet.labels) {
            for (int m = 0, s = 0; m < sheet.marks.size(); ++m) {
                const bool here = s < shown.size() && shown[s] == m;
                if (!marking.leftOut.contains(sheet.marks[m].index))
                    (here ? marking.labelled : marking.outOfView) << sheet.marks[m].index;
                s += here;
            }
            QVector<QSizeF> sizes;
            QStringList texts;
            QVector<QPointF> wanted;
            for (int s = 0; s < shown.size(); ++s) {
                const LookMark &mark = sheet.marks[shown[s]];
                const QString text = QString::number(mark.index) + " " + mark.name;
                const QSizeF size(labelMetrics.horizontalAdvance(text) + 8, labelMetrics.height() + 2);
                texts << text;
                sizes << size;
                // On the middle when it fits inside the object as drawn;
                // else beside it, right or left, or above a marker.
                const QRectF drawn = drawnRect(view, mark.box, offset);
                QPointF want = anchors[s];
                if (mark.marker) {
                    want += QPointF(0, -(size.height() / 2 + 8));
                } else if (drawn.width() >= size.width() + 4 && drawn.height() < size.height() + 4) {
                    // Wide and thin, as a table top seen side on: above it.
                    want = QPointF(anchors[s].x(), qMin(drawn.top(), anchors[s].y() - 3) - size.height() / 2 - 4);
                } else if (drawn.width() < size.width() + 4 || drawn.height() < size.height() + 4) {
                    const double half = size.width() / 2 + 6;
                    const double side = qMax(drawn.right() - anchors[s].x(), 3.0);
                    want = anchors[s] + QPointF(side + half, 0);
                    if (want.x() + size.width() / 2 > area.right())
                        want = anchors[s] - QPointF(qMax(anchors[s].x() - drawn.left(), 3.0) + half, 0);
                }
                wanted << want;
            }
            QVector<QRectF> markers;
            for (int s = 0; s < shown.size(); ++s)
                if (sheet.marks[shown[s]].marker)
                    markers << QRectF(anchors[s] - QPointF(7, 7), QSizeF(14, 14));
            const QVector<QRectF> boxes = placeLabels(wanted, sizes, QRectF(area).adjusted(1, 1, -1, -1), 2, markers);
            const QVector<bool> behind = sheet.behind.value(i);
            painter.save();
            painter.setRenderHint(QPainter::Antialiasing);
            // In a side view, an object behind others is outlined where it
            // is, dashed, so a leg hidden behind another still shows how
            // far up or down it reaches.
            if (!view.hasBehind())
                for (int s = 0; s < shown.size(); ++s) {
                    const LookMark &mark = sheet.marks[shown[s]];
                    if (!behind.value(shown[s]) || mark.marker)
                        continue;
                    // Light on dark, then dark on light, so it shows over
                    // any colour, a hidden leg's end crossing the leg in
                    // front of it.
                    QPen under(QColor(16, 16, 20, 200), 3.5);
                    painter.setPen(under);
                    painter.setBrush(Qt::NoBrush);
                    painter.drawRect(drawnRect(view, mark.box, offset));
                    QPen dashed(QColor(255, 255, 255, 235), 1.5, Qt::DashLine);
                    dashed.setDashPattern({3, 2});
                    painter.setPen(dashed);
                    painter.setBrush(Qt::NoBrush);
                    painter.drawRect(drawnRect(view, mark.box, offset));
                }
            painter.setFont(labelFont);
            // The lines first, so no line crosses a label.
            for (int s = 0; s < shown.size(); ++s) {
                const QRectF &box = boxes[s];
                const QPointF anchor = anchors[s];
                if (box.adjusted(-1, -1, 1, 1).contains(anchor))
                    continue;
                const QPointF nearest(qBound(box.left(), anchor.x(), box.right()), qBound(box.top(), anchor.y(), box.bottom()));
                if (QLineF(anchor, nearest).length() < 9 && sheet.marks[shown[s]].marker)
                    continue;
                painter.setPen(QPen(QColor(16, 16, 20, 200), 3));
                painter.drawLine(anchor, nearest);
                painter.setPen(QPen(QColor(255, 255, 255, 220), 1));
                painter.drawLine(anchor, nearest);
                painter.setBrush(Qt::white);
                painter.setPen(QPen(QColor(16, 16, 20), 1));
                painter.drawEllipse(anchor, 2.5, 2.5);
            }
            for (int s = 0; s < shown.size(); ++s) {
                const LookMark &mark = sheet.marks[shown[s]];
                const bool hiddenHere = behind.value(shown[s]);
                QPen edge(mark.color, 1.5);
                if (hiddenHere)
                    edge.setStyle(Qt::DashLine);
                painter.setPen(edge);
                painter.setBrush(QColor(16, 16, 20, hiddenHere ? 150 : 215));
                painter.drawRoundedRect(boxes[s], 3, 3);
                painter.setPen(hiddenHere ? QColor(230, 230, 233, 150) : textColor);
                painter.drawText(boxes[s], Qt::AlignCenter, texts[s]);
                if (labels)
                    *labels << LookLabel{mark.index, mark.name, view.name, anchors[s], boxes[s], hiddenHere, false,
                                         {mark.index}, anchors[s]};
            }
            painter.restore();
        }
        if (markings && sheet.labels)
            *markings << marking;

        // The caption strip over the tile.
        painter.setClipRect(tile);
        const QRect strip(tile.topLeft(), QSize(tile.width(), layout.caption));
        painter.fillRect(strip, captionColor);
        painter.setPen(textColor);
        painter.setFont(lookFont(13, true));
        const QString caption = lookCaption(view, sheet.gridSpacing);
        painter.drawText(strip.adjusted(8, 0, -8, 0), Qt::AlignLeft | Qt::AlignVCenter,
                         QFontMetricsF(painter.font()).elidedText(caption, Qt::ElideRight, strip.width() - 16));
        // A line between tiles.
        painter.setPen(QPen(QColor("#0b0b0e"), 1));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(QRectF(tile).adjusted(0.5, 0.5, -0.5, -0.5));
    }
    painter.setClipping(false);
    // The legend in the first slot left free.
    const int places = layout.columns * layout.rows;
    if (sheet.views.size() < places) {
        const int free = int(sheet.views.size());
        const QRect slot(QPoint((free % layout.columns) * layout.tile.width(), (free / layout.columns) * layout.tile.height()),
                         layout.tile);
        drawLegend(painter, slot, sheet, leftOut);
    }
    painter.end();
    return image;
}
