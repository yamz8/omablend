#include "matchview.h"

#include <QHash>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>

#include "agentcommands.h"
#include "backend.h"
#include "picking.h"

namespace Match {
namespace {
// The sides as `look` names them, each the way from the scene to the eye.
const QHash<QString, QVector3D> &sides() {
    static const QHash<QString, QVector3D> map{{"front", {0, 0, 1}}, {"back", {0, 0, -1}}, {"right", {1, 0, 0}},
                                               {"left", {-1, 0, 0}}, {"top", {0, 1, 0}},   {"bottom", {0, -1, 0}}};
    return map;
}

bool point(const QString &text, QVector3D *value) {
    const QStringList parts = text.split(',');
    if (parts.size() != 3)
        return false;
    for (int i = 0; i < 3; ++i) {
        bool number = false;
        (*value)[i] = parts[i].trimmed().toFloat(&number);
        if (!number || !std::isfinite((*value)[i]))
            return false;
    }
    return true;
}
} // namespace

QString viewHelp() {
    return "Match this picture too, from that camera, by index or name; repeatable. For a drawing with no perspective name a side instead (front, back, "
           "right, left, top, bottom, or from=1,0.5,1, the way to the eye), with height= the scene units it is high and at=x,y,z what is in its middle: "
           "\"side.png=right height=2 at=0,0.75,0\". Left out, they are taken from the outline";
}

bool Sight::take(const QString &path, const QString &where, QString *error) {
    file = path;
    if (!picture.read(path, error))
        return false;
    // A camera's name may have spaces in it, so only what looks like a field is one.
    static const QRegularExpression field("(?:^|\\s+)(height|at|from)=(\\S+)");
    from = where;
    for (auto it = field.globalMatch(where); it.hasNext();) {
        const QRegularExpressionMatch match = it.next();
        const QString name = match.captured(1), value = match.captured(2);
        QVector3D read;
        bool good = true;
        if (name == "height") {
            height = value.toDouble(&good);
            good = good && height > 0 && height < 1e6;
        } else {
            good = point(value, &read);
            if (name == "from" && read.isNull())
                good = false;
            if (good)
                (name == "from" ? side : middle) = read;
        }
        if (!good) {
            *error = QString("%1= takes %2, not %3.").arg(name, name == "height" ? "a number above 0" : "three numbers like 0,0.75,0", value);
            return false;
        }
    }
    from.remove(field);
    from = from.trimmed();
    if (side && !from.isEmpty()) {
        *error = QString("give a side or from=, not both: \"%1\".").arg(where);
        return false;
    }
    if (side)
        from = QString("%1,%2,%3").arg(side->x()).arg(side->y()).arg(side->z());
    else if (sides().contains(from))
        side = sides().value(from);
    else if (height > 0 || middle) {
        *error = QString("height= and at= are for a side, and \"%1\" isn't one: %2, or from=x,y,z.").arg(from, "front, back, right, left, top, bottom");
        return false;
    }
    return true;
}

bool Sight::camera(const QVector<SceneObject> &objects, int *row, QString *error) const {
    *row = -1;
    if (from.isEmpty()) {
        for (int i = 0; i < int(objects.size()); ++i)
            if (objects[i].isCamera() && (*row < 0 || objects[i].activeCamera))
                *row = i;
        if (*row < 0)
            *error = "The scene has no camera: add one about where the picture was taken from, or name a side with --view.";
        return *row >= 0;
    }
    *row = resolveObject(objects, from, error);
    if (*row >= 0 && !objects[*row].isCamera()) {
        *error = QString("\"%1\" is no camera.").arg(objects[*row].name);
        *row = -1;
    }
    return *row >= 0;
}

bool Sight::resolve(const QVector<SceneObject> &objects, const Scene &scene, View *view, QString *error) const {
    if (!side) {
        int row = -1;
        if (!camera(objects, &row, error))
            return false;
        *view = View::through(PathTrace::Eye::of(objects[row], objects), picture.size());
        view->name = objects[row].name;
        return true;
    }

    V3 low, high;
    if (!scene.bounds(&low, &high)) {
        *error = "There is nothing in the scene to match the picture with.";
        return false;
    }
    const QVector3D corner(low.x, low.y, low.z), size(high.x - low.x, high.y - low.y, high.z - low.z);
    const QVector3D ahead = -side->normalized();
    // From above, the front is at the picture's bottom, as look has it.
    const QVector3D up = std::abs(ahead.y()) > 0.999f ? QVector3D(0, 0, ahead.y() < 0 ? -1 : 1) : QVector3D(0, 1, 0);
    QVector3D centre = middle.value_or(corner + size / 2);
    double tall = height;
    if (tall <= 0 || !middle) {
        if (picture.cover.empty()) {
            *error = QString("%1 shows no outline to take its scale from: give height=, the scene units from its top to its bottom, and at=, what is in its middle.").arg(file);
            return false;
        }
        // Seen large first, to know how much of the scene there is from there.
        const double all = 1.05 * size.length() + 1e-6;
        View first = View::along(ahead, up, corner + size / 2, all, size.length() * 2 + 1, {512, 512});
        const Scene::Seen seen = scene.look(first, 0, 1, 0, false);
        QRect mine, theirs;
        for (int y = 0; y < 512; ++y)
            for (int x = 0; x < 512; ++x)
                if (seen.rows[y * 512 + x] >= 0)
                    mine |= QRect(x, y, 1, 1);
        const int wide = picture.size().width(), tallPixels = picture.size().height();
        for (int y = 0; y < tallPixels; ++y)
            for (int x = 0; x < wide; ++x)
                if (picture.cover[size_t(y) * size_t(wide) + size_t(x)] >= 0.5f && !theirs.contains(x, y))
                    theirs |= QRect(x, y, 1, 1);
        const double unit = all / 512;
        if (tall <= 0)
            tall = tallPixels * std::sqrt(double(mine.width()) * mine.height() / (double(theirs.width()) * theirs.height())) * unit;
        if (!middle) {
            const double pixel = tall / tallPixels;
            const double right = (mine.center().x() + 0.5 - 256) * unit - (theirs.center().x() + 0.5 - wide / 2.0) * pixel;
            const double down = (mine.center().y() + 0.5 - 256) * unit - (theirs.center().y() + 0.5 - tallPixels / 2.0) * pixel;
            centre += QVector3D(first.right.x, first.right.y, first.right.z) * float(right) - QVector3D(first.up.x, first.up.y, first.up.z) * float(down);
        }
    }
    *view = View::along(ahead, up, centre, tall, size.length() * 2 + (centre - corner - size / 2).length() + 1, picture.size());
    view->name = from;
    return true;
}

void Sight::fillWhenCovered(const Scene &scene, const View &view) {
    if (picture.ground != Picture::Plain)
        return;
    const int wide = picture.size().width(), high = picture.size().height();
    int rim = 0, covered = 0;
    const auto ask = [&](double x, double y) { ++rim, covered += !scene.hit(view, x, y).nothing(); };
    for (int i = 0; i < 60; ++i) {
        ask((i + 0.5) * wide / 60, 1), ask((i + 0.5) * wide / 60, high - 1);
        ask(1, (i + 0.5) * high / 60), ask(wide - 1, (i + 0.5) * high / 60);
    }
    if (covered > rim * 0.8)
        picture.fill();
}

QVector<Named> named(const QVector<SceneObject> &objects) {
    QVector<Named> list;
    for (const SceneObject &object : objects)
        list << (object.hasMesh() && object.visible ? Named{object.name.isNull() ? QString("") : object.name, object.key, object.mesh.blend, objectTransform(object).inverted()} : Named{});
    return list;
}

QStringList leftOut(const QVector<SceneObject> &objects) {
    QStringList list;
    for (const SceneObject &object : objects) {
        if (particlesSeen(object))
            list << "the particles of " + object.name;
        if (object.visible && object.hasMesh() && !object.hairs.isEmpty())
            list << "the hair of " + object.name;
    }
    return list;
}

} // namespace Match
