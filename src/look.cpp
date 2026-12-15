#include "look.h"

#include <QFontMetricsF>
#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <cmath>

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
            if (!object.hasMesh())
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

LookView cameraView(const QVector3D &position, const QVector3D &rotation, double fieldOfView, double renderAspect,
                    const QSize &picture, const LookBox &scene) {
    LookView view;
    view.name = "camera";
    view.orthographic = false;
    view.position = position;
    view.rotation = QQuaternion::fromEulerAngles(rotation);
    view.fieldOfView = fieldOfView;
    view.target = position + view.forward();
    view.clipFar = 500;
    Q_UNUSED(scene);
    // As large as fits at the render's aspect, centred.
    int width = picture.width(), height = int(std::round(width / renderAspect));
    if (height > picture.height()) {
        height = picture.height();
        width = int(std::round(height * renderAspect));
    }
    view.area = QRect((picture.width() - width) / 2, (picture.height() - height) / 2, width, height);
    return view;
}

QPointF projectToTile(const LookView &view, const QVector3D &point, bool *inFront) {
    const QVector3D local = view.rotation.inverted().rotatedVector(point - view.position);
    const QRectF area(view.area);
    if (view.orthographic) {
        if (inFront)
            *inFront = true;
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
    const double aspect = area.width() / area.height();
    const double x = local.x() / -local.z() / (half * aspect);
    const double y = local.y() / -local.z() / half;
    return {area.left() + (x + 1) / 2 * area.width(), area.top() + (1 - y) / 2 * area.height()};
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
        return QString("camera \"%1\" · %2° · as rendered").arg(view.cameraName, shortNumber(view.fieldOfView));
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
    for (int row = 0; row < objects.size(); ++row) {
        const SceneObject &object = objects[row];
        LookMark mark;
        mark.index = row;
        mark.name = object.name;
        mark.kind = object.kind;
        mark.color = object.hasMesh() ? lookShade(object.color, row) : object.color;
        mark.visible = object.visible;
        mark.marker = !object.hasMesh();
        mark.box = objectBox(object);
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

QVector<bool> behindOthers(const QVector<SceneObject> &objects, const QVector<LookMark> &marks, const LookView &view) {
    // Each visible mesh as triangles, placed, once.
    struct Solid {
        int row;
        Mesh mesh;
        QMatrix4x4 transform;
    };
    QVector<Solid> solids;
    for (int row = 0; row < objects.size(); ++row) {
        const SceneObject &object = objects[row];
        if (object.visible && object.hasMesh())
            solids << Solid{row, triangulate(evaluatedMesh(object)), objectTransform(object)};
    }
    QVector<bool> behind;
    for (const LookMark &mark : marks) {
        // From the eye to the middle; in an orthographic view the eye is
        // anywhere back along the view's own direction.
        Ray ray;
        float reach = 0;
        if (view.orthographic) {
            const float back = float(view.clipFar);
            ray = {mark.at - view.forward() * back, view.forward()};
            reach = back;
        } else {
            const QVector3D to = mark.at - view.position;
            reach = to.length();
            ray = {view.position, reach > 0 ? to / reach : view.forward()};
        }
        float own = -1, nearest = -1;
        for (const Solid &solid : std::as_const(solids)) {
            const float t = rayHitsMesh(ray, solid.mesh, solid.transform);
            if (t < 0)
                continue;
            if (solid.row == mark.index)
                own = t;
            else if (nearest < 0 || t < nearest)
                nearest = t;
        }
        const float limit = own >= 0 ? own : reach;
        behind << (nearest >= 0 && nearest < limit - 1e-4f * qMax(1.0f, limit));
    }
    return behind;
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

QFont sheetFont(int pixels, bool bold = false) {
    QFont font;
    font.setStyleHint(QFont::SansSerif);
    font.setFamilies({"DejaVu Sans", "Noto Sans", "Liberation Sans"});
    font.setPixelSize(pixels);
    font.setBold(bold);
    return font;
}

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
    painter.setFont(sheetFont(10));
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
    painter.setFont(sheetFont(11, true));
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
    painter.setFont(sheetFont(11, true));
    for (const Arm &arm : arms) {
        const QPointF tip = centre + QPointF(arm.local.x(), -arm.local.y()) * 20;
        painter.setPen(QPen(arm.color, 2));
        painter.drawLine(centre, tip);
        const QPointF text = centre + QPointF(arm.local.x(), -arm.local.y()) * 27;
        painter.drawText(QRectF(text.x() - 7, text.y() - 7, 14, 14), Qt::AlignCenter, arm.name);
    }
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

namespace {
// Where an object is drawn in a view: the rectangle its box's corners land
// in, or an empty one when part of it is behind a perspective eye.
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

// The legend, in a slot the tiles leave free: every object by index, name
// and kind, in its colour, hidden ones said so; then the frame and scale.
void drawLegend(QPainter &painter, const QRect &slot, const LookSheet &sheet) {
    painter.save();
    painter.setClipRect(slot);
    painter.fillRect(slot, groundColor);
    const QRect strip(slot.topLeft(), QSize(slot.width(), sheet.layout.caption));
    painter.fillRect(strip, captionColor);
    painter.setPen(textColor);
    painter.setFont(sheetFont(13, true));
    painter.drawText(strip.adjusted(8, 0, -8, 0), Qt::AlignLeft | Qt::AlignVCenter, "objects · index name (kind)");
    QStringList notes{QString("frame %1 · grid %2").arg(sheet.frame).arg(shortNumber(sheet.gridSpacing))};
    for (const LookView &view : sheet.views)
        if (view.orthographic) {
            notes << QString("side views: 1 px = %1 units").arg(QString::number(1 / view.pixelsPerUnit, 'g', 3));
            break;
        }
    const QFont font = sheetFont(12);
    const QFontMetricsF metrics(font);
    const double line = metrics.height() + 3;
    const QRectF body = QRectF(slot).adjusted(10, sheet.layout.caption + 6, -10, -6 - notes.size() * line);
    const int perColumn = qMax(1, int(body.height() / line));
    const int columns = sheet.marks.size() > perColumn ? 2 : 1;
    const double width = body.width() / columns;
    const int room = perColumn * columns;
    painter.setFont(font);
    painter.setRenderHint(QPainter::Antialiasing);
    for (int i = 0; i < sheet.marks.size() && i < room; ++i) {
        const LookMark &mark = sheet.marks[i];
        const QPointF at(body.left() + (i / perColumn) * width, body.top() + (i % perColumn) * line);
        QString text = QString("%1 %2 (%3)").arg(mark.index).arg(mark.name, mark.kind);
        if (i == room - 1 && sheet.marks.size() > room)
            text = QString("… and %1 more").arg(sheet.marks.size() - room + 1);
        else {
            painter.setPen(Qt::NoPen);
            painter.setBrush(mark.color);
            painter.drawRoundedRect(QRectF(at.x(), at.y() + (line - 10) / 2, 10, 10), 2, 2);
            if (!mark.visible)
                text += " (hidden)";
        }
        painter.setPen(mark.visible ? textColor : tickColor);
        painter.drawText(QRectF(at.x() + 15, at.y(), width - 17, line), Qt::AlignLeft | Qt::AlignVCenter,
                         metrics.elidedText(text, Qt::ElideRight, width - 17));
    }
    painter.setPen(textColor);
    for (int n = 0; n < notes.size(); ++n)
        painter.drawText(QRectF(slot.left() + 10, slot.bottom() - 4 - (notes.size() - n) * line, slot.width() - 20, line),
                         Qt::AlignLeft | Qt::AlignVCenter, notes[n]);
    painter.setPen(QPen(QColor("#0b0b0e"), 1));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(QRectF(slot).adjusted(0.5, 0.5, -0.5, -0.5));
    painter.restore();
}
} // namespace

QImage composeLookSheet(const LookSheet &sheet, const QVector<QImage> &pictures, QVector<LookLabel> *labels) {
    const SheetLayout &layout = sheet.layout;
    QImage image(layout.sheet, QImage::Format_ARGB32_Premultiplied);
    image.fill(letterboxColor);
    QPainter painter(&image);
    const QFont labelFont = sheetFont(12, true);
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

    for (int i = 0; i < sheet.views.size() && i < layout.tiles.size(); ++i) {
        const LookView &view = sheet.views[i];
        const QRect tile = layout.tiles[i], drawing = layout.pictures[i];
        const QPointF offset = drawing.topLeft();
        const QRect area = view.area.translated(drawing.topLeft());
        painter.setClipRect(drawing);
        painter.fillRect(area, groundColor);
        if (view.orthographic)
            drawOrthographicGrid(painter, view, offset, sheet.gridSpacing);
        else if (view.name != "camera")
            drawGroundGrid(painter, view, offset, sheet.gridSpacing, all);
        const QImage picture = pictures.value(i);
        if (!picture.isNull())
            painter.drawImage(QRectF(area), picture);
        if (!view.orthographic)
            drawAxisTriad(painter, view, offset);

        // What this view shows: each visible object whose middle is in it.
        QVector<int> shown;
        QVector<QPointF> anchors;
        for (int m = 0; m < sheet.marks.size(); ++m) {
            const LookMark &mark = sheet.marks[m];
            bool front = false;
            const QPointF at = projectToTile(view, mark.at, &front) + offset;
            if (!mark.visible || !front || !QRectF(area).contains(at))
                continue;
            shown << m;
            anchors << at;
        }
        for (int s = 0; s < shown.size(); ++s)
            if (sheet.marks[shown[s]].marker)
                drawMarker(painter, anchors[s], sheet.marks[shown[s]]);
        if (sheet.labels) {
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
            if (view.orthographic)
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
                    *labels << LookLabel{mark.index, mark.name, view.name, anchors[s], boxes[s], hiddenHere};
            }
            painter.restore();
        }

        // The caption strip over the tile.
        painter.setClipRect(tile);
        const QRect strip(tile.topLeft(), QSize(tile.width(), layout.caption));
        painter.fillRect(strip, captionColor);
        painter.setPen(textColor);
        painter.setFont(sheetFont(13, true));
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
        drawLegend(painter, slot, sheet);
    }
    painter.end();
    return image;
}
