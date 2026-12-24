#include "changepicture.h"

#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QPainter>
#include <algorithm>

#include "backend.h"
#include "lookrender.h"

namespace {
constexpr int tileSize = 384;
constexpr int captionHeight = 24;
// More names than this hide what they name.
constexpr int maxNames = 16;

QColor colorOf(ChangeMark::How how) {
    return how == ChangeMark::Added ? QColor("#9ece6a") : how == ChangeMark::Removed ? QColor("#f7768e") : QColor("#e0af68");
}

bool sameBox(const LookBox &a, const LookBox &b) {
    return (a.min - b.min).length() + (a.max - b.max).length() < 1e-4f * (1 + a.size().length());
}

// Light over dark, so it shows on any colour.
void outline(QPainter &painter, const QRectF &rect, const QColor &color, bool dashed) {
    if (rect.isNull())
        return;
    // A thin one keeps a width to be seen by.
    const QRectF box = rect.adjusted(-3, -3, 3, 3);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(16, 16, 20, 200), 4));
    painter.drawRect(box);
    QPen pen(color, 2);
    if (dashed)
        pen.setDashPattern({3, 2});
    painter.setPen(pen);
    painter.drawRect(box);
}

int cameraRow(const Backend &backend) {
    const QVector<SceneObject> objects = backend.objects();
    for (int row = 0; row < objects.size(); ++row)
        if (objects[row].id == backend.activeCameraId())
            return row;
    return -1;
}
} // namespace

QVector<ChangeMark> changeMarks(const QJsonObject &diff, const Backend &before, const Backend &after) {
    const QVector<SceneObject> old = before.objects(), now = after.objects();
    QHash<QString, int> oldRow, newRow;
    for (int row = 0; row < old.size(); ++row)
        oldRow.insert(old[row].key, row);
    for (int row = 0; row < now.size(); ++row)
        newRow.insert(now[row].key, row);
    QVector<ChangeMark> marks;
    for (const auto &[field, how] : {std::pair("added", ChangeMark::Added), std::pair("removed", ChangeMark::Removed),
                                     std::pair("changed", ChangeMark::Changed)})
        for (const QJsonValue &one : diff.value(field).toArray()) {
            const QString key = one.toObject().value("id").toString();
            ChangeMark mark;
            mark.how = how;
            // A light or a camera has no shape, and gets a box about it.
            if (const int row = oldRow.value(key, -1); row >= 0) {
                mark.name = old[row].name;
                mark.before = lookBounds(old, {row});
            }
            if (const int row = newRow.value(key, -1); row >= 0) {
                mark.name = now[row].name;
                mark.after = lookBounds(now, {row});
            }
            marks << mark;
        }
    return marks;
}

LookBox changeBounds(const QVector<ChangeMark> &marks, const LookBox &scenes) {
    LookBox box;
    for (const ChangeMark &mark : marks) {
        if (!mark.before.empty)
            box.add(mark.before);
        if (!mark.after.empty)
            box.add(mark.after);
    }
    if (box.empty)
        return scenes;
    // A quarter more on each side: what it stands on and beside.
    const QVector3D room = QVector3D(1, 1, 1) * std::max(box.size().length() / 8, 0.01f) + box.size() / 8;
    box.add(box.min - room);
    box.add(box.max + room);
    return box;
}

QImage composeChange(const QImage &before, const QImage &after, const QVector<LookView> &viewsBefore,
                     const QVector<LookView> &viewsAfter, const QVector<QRect> &rows, const QVector<ChangeMark> &marks, const QString &summary) {
    QImage image(before.width() + after.width(), std::max(before.height(), after.height()) + changeHeader,
                 QImage::Format_ARGB32_Premultiplied);
    image.fill(QColor("#14151a"));
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.drawImage(0, changeHeader, before);
    painter.drawImage(before.width(), changeHeader, after);
    const QFont font = lookFont(13, true);
    const QFontMetricsF metrics(font);
    for (const bool right : {false, true}) {
        const QVector<LookView> &views = right ? viewsAfter : viewsBefore;
        const QPoint column(right ? before.width() : 0, changeHeader);
        for (int i = 0; i < views.size() && i < rows.size(); ++i) {
            const QRect picture = views[i].area.translated(rows[i].topLeft() + column);
            painter.setClipRect(picture);
            QVector<QPointF> anchors;
            QVector<QSizeF> sizes;
            QStringList names;
            QVector<QColor> colors;
            for (const ChangeMark &mark : marks) {
                const LookBox &here = right ? mark.after : mark.before;
                const QPointF offset = rows[i].topLeft() + column;
                if (right && !mark.before.empty && !mark.after.empty && !sameBox(mark.before, mark.after))
                    outline(painter, drawnRect(views[i], mark.before, offset), QColor(230, 230, 233, 170), true);
                if (here.empty)
                    continue;
                const QRectF rect = drawnRect(views[i], here, offset);
                outline(painter, rect, colorOf(mark.how), false);
                if (rect.isNull() || !rect.intersects(QRectF(picture)))
                    continue;
                const QSizeF size(metrics.horizontalAdvance(mark.name) + 8, metrics.height() + 2);
                names << mark.name;
                colors << colorOf(mark.how);
                sizes << size;
                anchors << QPointF(rect.center().x(), rect.top() - size.height() / 2 - 6);
            }
            if (names.size() > maxNames)
                continue;
            const QVector<QRectF> places = placeLabels(anchors, sizes, QRectF(picture).adjusted(2, 2, -2, -2));
            painter.setFont(font);
            for (int n = 0; n < names.size(); ++n) {
                painter.setPen(QPen(colors[n], 1.5));
                painter.setBrush(QColor(16, 16, 20, 215));
                painter.drawRoundedRect(places[n], 3, 3);
                painter.setPen(QColor("#e6e6e9"));
                painter.drawText(places[n], Qt::AlignCenter, names[n]);
            }
        }
        painter.setClipping(false);
        const QRect strip(column.x() + 8, 0, (right ? after : before).width() - 16, changeHeader);
        const QString says = !right ? QString("Before") : summary.isEmpty() ? QString("After") : "After: " + summary;
        // As large as lets all of it be read.
        int pixels = 15;
        while (pixels > 10 && QFontMetricsF(lookFont(pixels, true)).horizontalAdvance(says) > strip.width())
            --pixels;
        painter.setFont(lookFont(pixels, true));
        painter.setPen(QColor("#e6e6e9"));
        painter.drawText(strip, Qt::AlignLeft | Qt::AlignVCenter, QFontMetricsF(painter.font()).elidedText(says, Qt::ElideRight, strip.width()));
    }
    // Between the two.
    painter.setPen(QPen(QColor("#e6e6e9"), 1));
    painter.drawLine(QPointF(before.width() + 0.5, 0), QPointF(before.width() + 0.5, image.height()));
    return image;
}

bool drawChange(Backend *before, Backend *after, const QJsonObject &diff, const QString &path, QString *error, QStringList names) {
    if (QFileInfo(path).suffix().toLower() != "png") {
        *error = "Name a picture ending in .png.";
        return false;
    }
    if (const QString folder = QFileInfo(path).absolutePath(); !QDir().mkpath(folder) || !QFileInfo(folder).isWritable()) {
        *error = "Can't write to " + folder + ".";
        return false;
    }
    // At one frame, or an animation would look like a change.
    before->setCurrentFrame(after->currentFrame());
    const int cameraBefore = cameraRow(*before), cameraAfter = cameraRow(*after);
    if (names.isEmpty()) {
        names = QStringList{"persp", "front", "top"};
        if (cameraBefore >= 0 && cameraAfter >= 0)
            names << "camera";
    }
    const QVector<ChangeMark> marks = changeMarks(diff, *before, *after);
    LookBox scenes = lookBounds(before->objects());
    scenes.add(lookBounds(after->objects()));
    const LookBox box = changeBounds(marks, scenes);
    LookBox all = scenes;
    all.add(box);

    SheetLayout layout = sheetLayout(1, QSize(tileSize, tileSize), captionHeight);
    layout.rows = int(names.size());
    layout.sheet = QSize(tileSize, tileSize * layout.rows);
    for (int i = 1; i < layout.rows; ++i) {
        layout.tiles << layout.tiles[0].translated(0, i * tileSize);
        layout.pictures << layout.pictures[0].translated(0, i * tileSize);
    }
    const QSize picture = layout.pictures[0].size();
    const double scale = commonPixelsPerUnit(box, names, picture);
    QImage columns[2];
    QVector<LookView> views[2];
    for (const int side : {0, 1}) {
        Backend *scene = side ? after : before;
        const QVector<SceneObject> objects = scene->objects();
        for (const QString &name : std::as_const(names)) {
            if (name == "camera") {
                const SceneObject &camera = objects[side ? cameraAfter : cameraBefore];
                views[side] << cameraView(camera.position, camera.rotation, camera.fieldOfView,
                                          double(scene->renderWidth()) / scene->renderHeight(), picture, all);
                views[side].last().cameraName = camera.name;
            } else {
                views[side] << (name == "persp" ? perspectiveView(box, all, picture) : orthographicView(name, box, all, scale, picture));
            }
        }
        const QVector<QImage> pictures = drawLookViews(scene, views[side], error);
        if (pictures.isEmpty())
            return false;
        LookSheet sheet;
        sheet.layout = layout;
        sheet.views = views[side];
        sheet.marks = lookMarks(objects);
        sheet.gridSpacing = gridSpacingFor(scale);
        sheet.labels = false;
        columns[side] = composeLookSheet(sheet, pictures);
    }
    const QImage image = composeChange(columns[0], columns[1], views[0], views[1], layout.pictures, marks, diff.value("summary").toString());
    if (!after->saveRender(image, path)) {
        *error = after->error();
        return false;
    }
    return true;
}
