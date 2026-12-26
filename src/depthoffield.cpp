#include "depthoffield.h"

#include <QQuaternion>
#include <QtMath>
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>

#include "meshes.h"
#include "modifiers.h"
#include "picking.h"

namespace {
// The near clip plane RenderScene draws with.
constexpr double clipNear = 0.05;

double tanHalf(double fieldOfView) { return std::tan(qDegreesToRadians(fieldOfView) / 2); }

// A point in the camera's own space: x right, y up, looking down -Z.
QVector3D toCamera(const SceneObject &camera, const QVector3D &point) {
    return QQuaternion::fromEulerAngles(camera.rotation).inverted().rotatedVector(point - camera.position);
}

QVector3D forwardOf(const SceneObject &camera) {
    return QQuaternion::fromEulerAngles(camera.rotation).rotatedVector({0, 0, -1});
}

// The visible meshes' boxes in the scene, each as its eight corners, the
// lowest first and the highest last.
QVector<std::array<QVector3D, 8>> visibleBoxes(const QVector<SceneObject> &objects, bool visibleOnly = true) {
    QVector<std::array<QVector3D, 8>> boxes;
    for (const SceneObject &object : objects) {
        if (!object.hasMesh() || (visibleOnly && !object.visible))
            continue;
        const PolyMesh mesh = evaluatedMesh(object);
        if (mesh.vertices.isEmpty())
            continue;
        const QMatrix4x4 transform = objectTransform(object);
        QVector3D low(std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max());
        QVector3D high = -low;
        for (const QVector3D &vertex : mesh.vertices) {
            const QVector3D p = transform.map(vertex);
            for (int i = 0; i < 3; ++i) {
                low[i] = std::min(low[i], p[i]);
                high[i] = std::max(high[i], p[i]);
            }
        }
        std::array<QVector3D, 8> corners;
        for (int i = 0; i < 8; ++i)
            corners[i] = {i & 1 ? high.x() : low.x(), i & 2 ? high.y() : low.y(), i & 4 ? high.z() : low.z()};
        boxes << corners;
    }
    return boxes;
}

// The nearest and farthest depth of the part of a box inside the camera's
// view, or false when none of it is: each face of the box cut by the near
// plane and the four sides of the view. Without perspective those are as far
// apart at every depth, which level says.
bool depthsInView(const std::array<QVector3D, 8> &corners, const SceneObject &camera, double tanV, double tanH, bool level,
                  double *nearest, double *farthest) {
    static const int faces[6][4] = {{0, 1, 3, 2}, {4, 5, 7, 6}, {0, 1, 5, 4}, {2, 3, 7, 6}, {0, 2, 6, 4}, {1, 3, 7, 5}};
    std::array<QVector3D, 8> local;
    for (int i = 0; i < 8; ++i)
        local[i] = toCamera(camera, corners[i]);
    // Each plane keeps where its function is at least 0; depth is -z.
    const std::array<std::function<float(const QVector3D &)>, 5> planes{
        [](const QVector3D &p) { return float(-p.z() - clipNear); },
        [=](const QVector3D &p) { return float((level ? 1 : -p.z()) * tanH - p.x()); },
        [=](const QVector3D &p) { return float((level ? 1 : -p.z()) * tanH + p.x()); },
        [=](const QVector3D &p) { return float((level ? 1 : -p.z()) * tanV - p.y()); },
        [=](const QVector3D &p) { return float((level ? 1 : -p.z()) * tanV + p.y()); },
    };
    bool any = false;
    for (const auto &face : faces) {
        QVector<QVector3D> polygon{local[face[0]], local[face[1]], local[face[2]], local[face[3]]};
        for (const auto &plane : planes) {
            QVector<QVector3D> kept;
            for (int i = 0; i < polygon.size(); ++i) {
                const QVector3D &a = polygon[i], &b = polygon[(i + 1) % polygon.size()];
                const float fa = plane(a), fb = plane(b);
                if (fa >= 0)
                    kept << a;
                if ((fa >= 0) != (fb >= 0))
                    kept << a + (b - a) * (fa / (fa - fb));
            }
            polygon = kept;
            if (polygon.isEmpty())
                break;
        }
        for (const QVector3D &p : std::as_const(polygon)) {
            const double depth = -p.z();
            *nearest = any ? std::min(*nearest, depth) : depth;
            *farthest = any ? std::max(*farthest, depth) : depth;
            any = true;
        }
    }
    return any;
}

float srgbToLinear(int value) {
    const double c = value / 255.0;
    return float(c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4));
}

int linearToSrgb(double linear) {
    linear = std::clamp(linear, 0.0, 1.0);
    const double c = linear <= 0.0031308 ? linear * 12.92 : 1.055 * std::pow(linear, 1 / 2.4) - 0.055;
    return std::clamp(int(std::lround(c * 255)), 0, 255);
}

const std::array<float, 256> &linearTable() {
    static const std::array<float, 256> table = [] {
        std::array<float, 256> values{};
        for (int i = 0; i < 256; ++i)
            values[i] = srgbToLinear(i);
        return values;
    }();
    return table;
}
} // namespace

double circleOfConfusion(double blur, double focus, double fieldOfView, double depth) {
    if (blur <= 0 || focus <= 0 || depth <= 0)
        return 0;
    return blur * std::abs(depth - focus) / (2 * depth * focus * tanHalf(fieldOfView));
}

double circleOfConfusion(const SceneObject &camera, double focus, double depth) {
    if (camera.parallelHeight <= 0)
        return circleOfConfusion(camera.blur, focus, camera.fieldOfView, depth);
    if (camera.blur <= 0 || focus <= 0 || depth <= 0)
        return 0;
    return camera.blur * std::abs(depth - focus) / (focus * camera.parallelHeight);
}

SharpRange sharpRange(const SceneObject &camera, double focus, double circle) {
    if (camera.parallelHeight <= 0)
        return sharpRange(camera.blur, focus, camera.fieldOfView, circle);
    // As much before the focus as behind it.
    const double each = camera.blur > 0 ? circle * focus * camera.parallelHeight / camera.blur : std::numeric_limits<double>::infinity();
    return {std::max(0.0, focus - each), focus + each};
}

SharpRange sharpRange(double blur, double focus, double fieldOfView, double circle) {
    // c(d) = k |d - F| / d with k = blur / (2 F tan): solved for c(d) = circle
    // on either side of the focus.
    const double k = blur / (2 * focus * tanHalf(fieldOfView));
    SharpRange range;
    if (k <= 0) {
        range.near = 0;
        range.far = std::numeric_limits<double>::infinity();
        return range;
    }
    range.near = k * focus / (k + circle);
    range.far = circle >= k ? std::numeric_limits<double>::infinity() : k * focus / (k - circle);
    return range;
}

double depthAlong(const SceneObject &camera, const QVector3D &point) {
    return QVector3D::dotProduct(point - camera.position, forwardOf(camera));
}

QVector3D centreOfBounds(const SceneObject &object) {
    if (!object.hasMesh())
        return object.position;
    const QVector<std::array<QVector3D, 8>> boxes = visibleBoxes({object}, false);
    return boxes.isEmpty() ? object.position : (boxes.first()[0] + boxes.first()[7]) / 2;
}

double autoFocus(const QVector<SceneObject> &objects, const SceneObject &camera) {
    const Ray ray{camera.position, forwardOf(camera)};
    float nearest = -1;
    for (const SceneObject &object : objects) {
        if (!object.hasMesh() || !object.visible || object.mesh.isEmpty())
            continue;
        const float t = rayHitsMesh(ray, triangulate(evaluatedMesh(object)), objectTransform(object));
        if (t > clipNear && (nearest < 0 || t < nearest))
            nearest = t;
    }
    if (nearest > 0)
        return std::clamp(double(nearest), double(minFocus), double(maxFocus));
    // Nothing in the middle: the middle of what is in front.
    QVector3D low, high;
    bool any = false;
    for (const auto &corners : visibleBoxes(objects)) {
        const QVector3D centre = (corners[0] + corners[7]) / 2;
        if (depthAlong(camera, centre) <= clipNear)
            continue;
        for (const QVector3D &corner : corners) {
            for (int i = 0; i < 3; ++i) {
                low[i] = any ? std::min(low[i], corner[i]) : corner[i];
                high[i] = any ? std::max(high[i], corner[i]) : corner[i];
            }
            any = true;
        }
    }
    const double depth = any ? depthAlong(camera, (low + high) / 2) : 0;
    return depth > clipNear ? std::clamp(depth, double(minFocus), double(maxFocus)) : 5.0;
}

double focusOf(const QVector<SceneObject> &objects, const SceneObject &camera) {
    return camera.focus > 0 ? double(camera.focus) : autoFocus(objects, camera);
}

QVector<QPointF> lensSamples(int count) {
    // Vogel's spiral: the i-th point at the radius that holds i + ½ of the
    // disc's area, turned by the golden angle from the one before.
    QVector<QPointF> points;
    points.reserve(count);
    const double golden = M_PI * (3 - std::sqrt(5.0));
    for (int i = 0; i < count; ++i) {
        const double radius = std::sqrt((i + 0.5) / count);
        const double angle = i * golden;
        points << QPointF(radius * std::cos(angle), radius * std::sin(angle));
    }
    // The spiral's middle is off the centre by a few hundredths of the
    // radius for a few points; moved back, what is blurred stays centred
    // on where it is sharp.
    QPointF mean;
    for (const QPointF &point : std::as_const(points))
        mean += point;
    mean /= std::max(1, count);
    for (QPointF &point : points)
        point -= mean;
    return points;
}

int samplesFor(double pixels) {
    // N points spread evenly over a disc D pixels wide lie about
    // D · sqrt(π / 4N) apart, and so do the copies of a sharp edge the
    // blur spreads. Three pixels apart they read as one smooth blur (64
    // frames for a 40-pixel blur showed faint rings, 128 none), which
    // needs N = π D² / 36.
    const double wanted = M_PI * pixels * pixels / 36;
    return int(std::clamp(std::ceil(wanted), double(minSamples), double(maxSamples)));
}

double widestBlur(const QVector<SceneObject> &objects, const SceneObject &camera, double focus, int height) {
    const bool level = camera.parallelHeight > 0;
    const double tanV = level ? camera.parallelHeight / 2.0 : tanHalf(camera.fieldOfView);
    // The render's aspect isn't the camera's; the widest it may be is used,
    // as a box just out of view costs a few samples at most.
    const double tanH = tanV * 4;
    double widest = 0;
    for (const auto &corners : visibleBoxes(objects)) {
        double nearest = 0, farthest = 0;
        if (!depthsInView(corners, camera, tanV, tanH, level, &nearest, &farthest))
            continue;
        nearest = std::max(nearest, focus / 10);
        farthest = std::max(farthest, nearest);
        widest = std::max({widest, circleOfConfusion(camera, focus, nearest), circleOfConfusion(camera, focus, farthest)});
    }
    return widest * height;
}

LensPlan lensPlan(const QVector<SceneObject> &objects, const SceneObject &camera, int height) {
    LensPlan plan;
    if (!camera.isCamera() || camera.blur <= 0)
        return plan;
    plan.focus = focusOf(objects, camera);
    plan.radius = camera.blur / 2.0;
    plan.samples = lensSamples(samplesFor(widestBlur(objects, camera, plan.focus, height)));
    return plan;
}

namespace {
// The filmic curve undone, for a pixel's brightest channel: what the paler
// part of the colour is taken off by, and what the rest is multiplied by.
struct Undone {
    float less, times;
};
const std::array<Undone, 256> &undoneTable() {
    static const auto table = [] {
        std::array<Undone, 256> made;
        for (int i = 0; i < 256; ++i) {
            const float peak = linearTable()[size_t(i)];
            // The curve pales every channel alike, so a grey and a pure red
            // of the same brightest channel say how it does.
            const QVector3D red = PictureView::filmicOf({PictureView::unease(peak), 0, 0});
            made[size_t(i)] = {red.y(), peak > red.y() ? PictureView::unease(peak) / (peak - red.y()) : 0};
        }
        return made;
    }();
    return table;
}
} // namespace

void LensAccumulator::add(const QImage &frame) {
    if (frame.isNull())
        return;
    // Grabs come as RGBA8888 premultiplied; anything else is made so.
    QImage image = frame.format() == QImage::Format_RGBA8888_Premultiplied
                       ? frame
                       : frame.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    if (m_count == 0) {
        m_size = image.size();
        m_first = image;
        m_sum.assign(size_t(m_size.width()) * m_size.height() * 4, 0.0f);
        m_differs.assign(size_t(m_size.width()) * m_size.height(), 0);
    } else if (image.size() != m_size) {
        image = image.scaled(m_size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }
    const auto &table = linearTable();
    const int width = m_size.width();
    {
        for (int y = 0; y < m_size.height(); ++y) {
            const quint32 *line = reinterpret_cast<const quint32 *>(image.constScanLine(y));
            const quint32 *firstLine = reinterpret_cast<const quint32 *>(m_first.constScanLine(y));
            const uchar *bytes = image.constScanLine(y);
            float *sum = m_sum.data() + size_t(y) * width * 4;
            unsigned char *differs = m_differs.data() + size_t(y) * width;
            for (int x = 0; x < width; ++x, sum += 4, bytes += 4) {
                if (line[x] != firstLine[x])
                    differs[x] = 1;
                const int alpha = bytes[3];
                if (alpha == 0)
                    continue;
                // Back to straight colour, then to linear light, weighted by
                // how much of the pixel is covered.
                const float a = alpha / 255.0f;
                if (m_filmic) {
                    if (!m_clear && qRgb(bytes[0], bytes[1], bytes[2]) == m_background)
                        continue;
                    int straight[3];
                    for (int c = 0; c < 3; ++c)
                        straight[c] = std::min(255, (bytes[c] * 255 + alpha / 2) / alpha);
                    const Undone &undone = undoneTable()[size_t(std::max({straight[0], straight[1], straight[2]}))];
                    for (int c = 0; c < 3; ++c)
                        sum[c] += std::max(0.0f, table[size_t(straight[c])] - undone.less) * undone.times * a;
                    sum[3] += a;
                    continue;
                }
                if (alpha == 255) {
                    sum[0] += table[bytes[0]];
                    sum[1] += table[bytes[1]];
                    sum[2] += table[bytes[2]];
                } else {
                    for (int c = 0; c < 3; ++c)
                        sum[c] += table[std::min(255, (bytes[c] * 255 + alpha / 2) / alpha)] * a;
                }
                sum[3] += a;
            }
        }
    }
    ++m_count;
}

QImage LensAccumulator::result() const {
    if (m_count == 0)
        return {};
    // Straight alpha, not premultiplied: the wide, faint edge a blur gives
    // an object over a clear background would otherwise lose its colour to
    // rounding where it is nearly clear.
    QImage out = m_first.convertToFormat(QImage::Format_RGBA8888);
    const int width = m_size.width();
    for (int y = 0; y < m_size.height(); ++y) {
        uchar *bytes = out.scanLine(y);
        const float *sum = m_sum.data() + size_t(y) * width * 4;
        const unsigned char *differs = m_differs.data() + size_t(y) * width;
        for (int x = 0; x < width; ++x, sum += 4, bytes += 4) {
            if (!differs[x])
                continue;
            const double coverage = double(sum[3]);
            const int alpha = std::clamp(int(std::lround(coverage / m_count * 255)), 0, 255);
            if (m_filmic) {
                const float most = float(std::max(coverage, 1e-6)), covered = float(coverage / m_count);
                QVector3D seen = PictureView::filmicOf(QVector3D(sum[0], sum[1], sum[2]) / most);
                if (!m_clear) {
                    const auto &table = linearTable();
                    const QVector3D under(table[size_t(qRed(m_background))], table[size_t(qGreen(m_background))], table[size_t(qBlue(m_background))]);
                    seen = seen * covered + under * (1 - covered);
                }
                for (int c = 0; c < 3; ++c)
                    bytes[c] = uchar(m_clear && alpha == 0 ? 0 : linearToSrgb(double(seen[c])));
                bytes[3] = uchar(m_clear ? alpha : 255);
                continue;
            }
            for (int c = 0; c < 3; ++c)
                bytes[c] = uchar(alpha == 0 ? 0 : linearToSrgb(sum[c] / coverage));
            bytes[3] = uchar(alpha);
        }
    }
    return out;
}
