#include "curve.h"

#include <QJsonArray>
#include <QJsonObject>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <memory>

#include "meshes.h"
#include "meshshape.h"

namespace {
// A smooth point's handles are this share of the way to its neighbours, which
// draws points set round a circle as nearly a circle as can be.
constexpr float smoothShare = 1 / 2.5614f;
// The largest number a scene file takes for a place.
constexpr float farthest = 1e6f;

qsizetype pieceCount(const Curve &curve) { return curve.closed ? curve.points.size() : curve.points.size() - 1; }

QVector3D between(const QVector3D &a, const QVector3D &b, const QVector3D &c, const QVector3D &d, float t) {
    const float s = 1 - t;
    return a * (s * s * s) + b * (3 * s * s * t) + c * (3 * s * t * t) + d * (t * t * t);
}

// Whether both handles lie along the line between the ends, so the piece is
// straight and needs nothing between them.
bool isStraight(const QVector3D &line, const QVector3D &out, const QVector3D &in) {
    const float slack = 1e-5f * line.lengthSquared();
    return QVector3D::crossProduct(line, out).length() <= slack && QVector3D::crossProduct(line, in).length() <= slack
        && QVector3D::dotProduct(line, out) >= 0 && QVector3D::dotProduct(line, in) <= 0
        && out.length() + in.length() <= line.length() * 1.0001f;
}

QVector<QPointF> sectionOf(const Curve &curve) {
    if (!curve.profile.isEmpty())
        return curve.profile;
    QVector<QPointF> circle;
    for (int i = 0; i < curve.sides; ++i) {
        const double angle = 2 * M_PI * i / curve.sides;
        circle << QPointF(curve.radius * std::cos(angle), curve.radius * std::sin(angle));
    }
    return circle;
}

ShapeResult swept(const Curve &curve, QString *folds) {
    const CurvePath path = curvePath(curve);
    SweepOptions options;
    options.closed = curve.closed;
    options.scales = path.sizes;
    options.tilts = path.tilts;
    // A curve is always drawn, however it folds, so that it can be mended.
    QString anywhere;
    options.folds = folds ? folds : &anywhere;
    return sweep(sectionOf(curve), path.places, options);
}

// The shortest decimal that reads back as the same float.
double shortest(float value) {
    char text[32];
    const auto end = std::to_chars(text, text + sizeof text, value).ptr;
    double read = 0;
    std::from_chars(text, end, read);
    return read;
}
QJsonArray numbers(const QVector3D &v) { return {shortest(v.x()), shortest(v.y()), shortest(v.z())}; }

bool readNumber(const QJsonValue &value, double low, double high, float *out) {
    const double number = value.toDouble();
    if (!value.isDouble() || !(number >= low && number <= high))
        return false;
    *out = float(number);
    return true;
}
bool readVector(const QJsonValue &value, QVector3D *out) {
    const QJsonArray list = value.toArray();
    float at[3];
    if (list.size() != 3)
        return false;
    for (int i = 0; i < 3; ++i)
        if (!readNumber(list[i], -farthest, farthest, &at[i]))
            return false;
    *out = {at[0], at[1], at[2]};
    return true;
}
} // namespace

QVector<CurveHandles> curveHandles(const Curve &curve) {
    const QVector<CurvePoint> &points = curve.points;
    const qsizetype count = points.size();
    QVector<CurveHandles> handles(count);
    for (qsizetype i = 0; i < count; ++i) {
        const CurvePoint &point = points[i];
        if (point.handles == CurvePoint::Free) {
            handles[i] = {point.in, point.out};
            continue;
        }
        const bool first = i == 0 && !curve.closed, last = i == count - 1 && !curve.closed;
        QVector3D back = points[(i + count - 1) % count].at - point.at, on = points[(i + 1) % count].at - point.at;
        // An end has one neighbour, and goes straight for it.
        if (first)
            back = -on;
        if (last)
            on = -back;
        if (point.handles == CurvePoint::Corner) {
            handles[i] = {back / 3, on / 3};
            continue;
        }
        const float before = back.length(), after = on.length();
        const QVector3D way = (on / std::max(after, 1e-12f) - back / std::max(before, 1e-12f)).normalized();
        // A path that turns right back has no way through; it stops there.
        handles[i] = {way * (-before * smoothShare), way * (after * smoothShare)};
    }
    return handles;
}

CurvePath curvePath(const Curve &curve) {
    CurvePath path;
    const QVector<CurveHandles> handles = curveHandles(curve);
    const qsizetype count = curve.points.size();
    const auto put = [&](const QVector3D &at, float size, float tilt, qsizetype from) {
        path.places << at;
        path.sizes << size;
        path.tilts << tilt;
        path.from << int(from);
    };
    for (qsizetype i = 0; i < pieceCount(curve); ++i) {
        const CurvePoint &a = curve.points[i], &b = curve.points[(i + 1) % count];
        const QVector3D line = b.at - a.at, out = handles[i].out, in = handles[(i + 1) % count].in;
        const bool plain = isStraight(line, out, in);
        // A turning section needs places to turn at even where the path
        // doesn't bend.
        const int steps = plain && a.tilt == b.tilt ? 1 : curve.steps;
        for (int s = 0; s < steps; ++s) {
            const float t = float(s) / steps;
            put(plain ? a.at + line * t : between(a.at, a.at + out, b.at + in, b.at, t), a.size + (b.size - a.size) * t,
                a.tilt + (b.tilt - a.tilt) * t, i);
        }
    }
    if (!curve.closed && count > 0)
        put(curve.points.last().at, curve.points.last().size, curve.points.last().tilt, count - 1);
    return path;
}

double curveLength(const Curve &curve) {
    const QVector<QVector3D> places = curvePath(curve).places;
    double length = 0;
    for (qsizetype i = 1; i < places.size(); ++i)
        length += (places[i] - places[i - 1]).length();
    return curve.closed && places.size() > 1 ? length + (places.first() - places.last()).length() : length;
}

QString curveProblem(const Curve &curve) { return swept(curve, nullptr).error; }

QString curveFolds(const Curve &curve) {
    QString folds;
    swept(curve, &folds);
    return folds;
}

PolyMesh curveMesh(const Curve &curve) {
    const ShapeResult made = swept(curve, nullptr);
    PolyMesh mesh = made.mesh;
    if (!mesh.isEmpty() || made.tooLarge)
        mesh.curve = std::make_shared<const Curve>(curve);
    return mesh;
}

Curve withPointAfter(const Curve &curve, int point, float along) {
    if (point < 0 || point >= pieceCount(curve))
        return curve;
    const QVector<CurveHandles> handles = curveHandles(curve);
    const int next = int((point + 1) % curve.points.size());
    Curve more = curve;
    CurvePoint &a = more.points[point], &b = more.points[next];
    const QVector3D p = a.at, q = p + handles[point].out, s = b.at, r = s + handles[next].in;
    // De Casteljau's way of parting it gives two pieces of the very same path. The
    // ends are held as they were drawn, as what a smooth one comes to would
    // change with its new neighbour.
    const float t = std::clamp(along, 0.0f, 1.0f);
    const auto part = [t](const auto &from, const auto &to) { return from + (to - from) * t; };
    const QVector3D pq = part(p, q), qr = part(q, r), rs = part(r, s), left = part(pq, qr), right = part(qr, rs);
    CurvePoint middle;
    middle.at = part(left, right);
    middle.size = part(a.size, b.size);
    middle.tilt = part(a.tilt, b.tilt);
    if (isStraight(s - p, q - p, r - s)) {
        middle.at = part(p, s);
        middle.handles = CurvePoint::Corner;
        const auto hold = [&](CurvePoint &end, int number) {
            if (end.handles == CurvePoint::Smooth) {
                end.handles = CurvePoint::Free;
                end.in = handles[number].in;
                end.out = handles[number].out;
            }
        };
        hold(a, point), hold(b, next);
        // Shortened with the piece, or they would reach past the new point.
        if (a.handles == CurvePoint::Free)
            a.out = a.out * t;
        if (b.handles == CurvePoint::Free)
            b.in = b.in * (1 - t);
    } else {
        middle.handles = CurvePoint::Free;
        middle.in = left - middle.at;
        middle.out = right - middle.at;
        a.in = handles[point].in, a.out = pq - p, a.handles = CurvePoint::Free;
        b.out = handles[next].out, b.in = rs - s, b.handles = CurvePoint::Free;
    }
    more.points.insert(point + 1, middle);
    return more;
}

QVector<QVector3D> curveControls(const Curve &curve) {
    const QVector<CurveHandles> handles = curveHandles(curve);
    QVector<QVector3D> places;
    places.reserve(curve.points.size() * 3);
    for (qsizetype i = 0; i < curve.points.size(); ++i) {
        const QVector3D at = curve.points[i].at;
        places << at << at + handles[i].in << at + handles[i].out;
    }
    return places;
}

bool hasCurveControl(const Curve &curve, int control) {
    const int count = int(curve.points.size());
    if (control < 0 || control >= 3 * count)
        return false;
    return curve.closed || !(control == InPart || control == 3 * (count - 1) + OutPart);
}

QVector<int> shownCurveControls(const Curve &curve, const QSet<int> &chosen) {
    QVector<int> shown;
    for (int point = 0; point < curve.points.size(); ++point) {
        const int first = 3 * point;
        shown << first;
        if (chosen.contains(first) || chosen.contains(first + InPart) || chosen.contains(first + OutPart))
            for (int control : {first + InPart, first + OutPart})
                if (hasCurveControl(curve, control))
                    shown << control;
    }
    return shown;
}

Curve withControlsMoved(const Curve &curve, const QSet<int> &chosen, const std::function<QVector3D(const QVector3D &)> &move,
                        bool bends) {
    const QVector<CurveHandles> handles = curveHandles(curve);
    // No farther than a scene file can say.
    const auto placed = [&](const QVector3D &from) {
        QVector3D to = move(from);
        for (int axis = 0; axis < 3; ++axis)
            to[axis] = std::clamp(to[axis], -farthest, farthest);
        return to;
    };
    Curve moved = curve;
    for (int i = 0; i < moved.points.size(); ++i) {
        CurvePoint &point = moved.points[i];
        const QVector3D from = point.at, in = handles[i].in, out = handles[i].out;
        if (chosen.contains(3 * i)) {
            point.at = placed(from);
            if (bends && chosen.size() == 1 && point.handles == CurvePoint::Smooth)
                point.handles = CurvePoint::Free;
            if (point.handles == CurvePoint::Free) {
                point.in = placed(from + in) - point.at;
                point.out = placed(from + out) - point.at;
            }
            continue;
        }
        const bool movesIn = chosen.contains(3 * i + InPart), movesOut = chosen.contains(3 * i + OutPart);
        if (!movesIn && !movesOut)
            continue;
        // A corner's are never in line, or it could not be bent at all where
        // it stands on a straight stretch.
        const float slack = 1e-3f * in.length() * out.length();
        const bool inLine = point.handles != CurvePoint::Corner && QVector3D::crossProduct(in, out).length() <= slack
            && QVector3D::dotProduct(in, out) < 0;
        point.handles = CurvePoint::Free;
        point.in = movesIn ? placed(from + in) - from : in;
        point.out = movesOut ? placed(from + out) - from : out;
        if (inLine && movesIn != movesOut) {
            const QVector3D way = movesIn ? point.in : point.out;
            QVector3D &other = movesIn ? point.out : point.in;
            if (const float length = way.length(); length > 1e-9f)
                other = way * (-other.length() / length);
        }
    }
    return moved;
}

QJsonObject curveToJson(const Curve &curve) {
    const Curve plain;
    QJsonArray points;
    for (const CurvePoint &point : curve.points) {
        if (point.handles == CurvePoint::Smooth && point.size == 1 && point.tilt == 0) {
            points << numbers(point.at);
            continue;
        }
        QJsonObject entry{{"at", numbers(point.at)}};
        if (point.handles == CurvePoint::Corner)
            entry.insert("corner", true);
        if (point.handles == CurvePoint::Free) {
            entry.insert("in", numbers(point.in));
            entry.insert("out", numbers(point.out));
        }
        if (point.size != 1)
            entry.insert("size", shortest(point.size));
        if (point.tilt != 0)
            entry.insert("tilt", shortest(point.tilt));
        points << entry;
    }
    QJsonObject json{{"points", points}};
    if (curve.closed)
        json.insert("closed", true);
    if (curve.steps != plain.steps)
        json.insert("steps", curve.steps);
    if (!curve.profile.isEmpty()) {
        QJsonArray profile;
        for (const QPointF &point : curve.profile)
            profile << QJsonArray{point.x(), point.y()};
        json.insert("profile", profile);
        return json;
    }
    json.insert("radius", shortest(curve.radius));
    if (curve.sides != plain.sides)
        json.insert("sides", curve.sides);
    return json;
}

bool curveFieldsFromJson(const QJsonValue &value, Curve *curve, QString *why) {
    const auto fail = [&](const QString &what) {
        *why = what;
        return false;
    };
    const QJsonObject json = value.toObject();
    if (!value.isObject() || !json.value("points").isArray())
        return fail("a curve needs points: a list of [x, y, z]");
    for (const QString &field : json.keys())
        if (!QStringList{"points", "closed", "radius", "sides", "steps", "profile"}.contains(field))
            return fail(QString("a curve has no \"%1\": it has points, closed, radius, sides, steps and profile").arg(field));
    Curve read;
    const QJsonArray points = json.value("points").toArray();
    if (points.size() > Curve::maxPoints)
        return fail(QString("a curve can have at most %1 points").arg(Curve::maxPoints));
    for (qsizetype i = 0; i < points.size(); ++i) {
        const QString place = QString("points[%1]").arg(i);
        CurvePoint point;
        if (!points[i].isObject()) {
            if (!readVector(points[i], &point.at))
                return fail(place + " must be [x, y, z], or an object with at");
            read.points << point;
            continue;
        }
        const QJsonObject entry = points[i].toObject();
        for (const QString &field : entry.keys())
            if (!QStringList{"at", "corner", "in", "out", "size", "tilt"}.contains(field))
                return fail(QString("%1 has no \"%2\": a point has at, corner, in, out, size and tilt").arg(place, field));
        if (!readVector(entry.value("at"), &point.at))
            return fail(place + ".at must be [x, y, z]");
        if (entry.contains("corner") && !entry.value("corner").isBool())
            return fail(place + ".corner must be true or false");
        const bool in = entry.contains("in"), out = entry.contains("out");
        if (entry.value("corner").toBool()) {
            if (in || out)
                return fail(place + " is a corner, which has no handles of its own: leave out corner, or in and out");
            point.handles = CurvePoint::Corner;
        }
        if (in && !readVector(entry.value("in"), &point.in))
            return fail(place + ".in must be [x, y, z], from the point");
        if (out && !readVector(entry.value("out"), &point.out))
            return fail(place + ".out must be [x, y, z], from the point");
        if (in || out) {
            point.handles = CurvePoint::Free;
            if (!in)
                point.in = -point.out;
            if (!out)
                point.out = -point.in;
        }
        if (entry.contains("size") && !readNumber(entry.value("size"), 0, CurvePoint::maxSize, &point.size))
            return fail(QString("%1.size must be from 0 to %2").arg(place).arg(CurvePoint::maxSize));
        if (entry.contains("tilt") && !readNumber(entry.value("tilt"), -36000, 36000, &point.tilt))
            return fail(place + ".tilt must be degrees from -36000 to 36000");
        read.points << point;
    }
    if (json.contains("closed") && !json.value("closed").isBool())
        return fail("closed must be true or false");
    read.closed = json.value("closed").toBool();
    const auto whole = [&](const char *field, int low, int high, int *out) {
        if (!json.contains(field))
            return true;
        const double number = json.value(field).toDouble(-1);
        if (!json.value(field).isDouble() || number != std::floor(number) || number < low || number > high)
            return fail(QString("%1 must be a whole number from %2 to %3").arg(field).arg(low).arg(high));
        *out = int(number);
        return true;
    };
    if (!whole("sides", Curve::minSides, Curve::maxSides, &read.sides) || !whole("steps", 1, Curve::maxSteps, &read.steps))
        return false;
    if (json.contains("profile")) {
        if (json.contains("radius") || json.contains("sides"))
            return fail("a curve has a radius, with sides, or a profile, not both");
        for (const QJsonValue &corner : json.value("profile").toArray()) {
            const QJsonArray at = corner.toArray();
            float x, y;
            if (at.size() != 2 || !readNumber(at[0], -1e6, 1e6, &x) || !readNumber(at[1], -1e6, 1e6, &y))
                return fail("profile must be a list of [x, y]");
            read.profile << QPointF(at[0].toDouble(), at[1].toDouble());
        }
        if (read.profile.size() < 3)
            return fail("profile must be three or more [x, y]");
    }
    if (json.contains("radius") && !readNumber(json.value("radius"), Curve::minRadius, Curve::maxRadius, &read.radius))
        return fail(QString("radius must be from %1 to %2").arg(double(Curve::minRadius)).arg(double(Curve::maxRadius)));
    *curve = read;
    return true;
}

bool curveFromJson(const QJsonValue &value, Curve *curve, QString *why, bool *tooLarge) {
    Curve read;
    if (!curveFieldsFromJson(value, &read, why))
        return false;
    const ShapeResult made = swept(read, nullptr);
    if (tooLarge)
        *tooLarge = made.tooLarge;
    if (!made.ok() && !(tooLarge && made.tooLarge)) {
        *why = made.error;
        return false;
    }
    *curve = read;
    return true;
}
