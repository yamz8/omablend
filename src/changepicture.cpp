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

bool canDrawTo(const QString &path, QString *error) {
    if (QFileInfo(path).suffix().toLower() != "png") {
        *error = "Name a picture ending in .png.";
        return false;
    }
    if (const QString folder = QFileInfo(path).absolutePath(); !QDir().mkpath(folder) || !QFileInfo(folder).isWritable()) {
        *error = "Can't write to " + folder + ".";
        return false;
    }
    return true;
}

// One view under another.
SheetLayout columnLayout(int views) {
    SheetLayout layout = sheetLayout(1, QSize(tileSize, tileSize), captionHeight);
    layout.rows = views;
    layout.sheet = QSize(tileSize, tileSize * layout.rows);
    for (int i = 1; i < layout.rows; ++i) {
        layout.tiles << layout.tiles[0].translated(0, i * tileSize);
        layout.pictures << layout.pictures[0].translated(0, i * tileSize);
    }
    return layout;
}

// A scene in these views, framed on box, with the eyes outside all. Null
// with *error set.
QImage drawColumn(Backend *scene, const QStringList &names, const SheetLayout &layout, const LookBox &box, const LookBox &all,
                  double scale, QVector<LookView> *views, QString *error) {
    const QVector<SceneObject> objects = scene->objects();
    const QSize picture = layout.pictures[0].size();
    for (const QString &name : names) {
        if (name == "camera") {
            const SceneObject &camera = objects[cameraRow(*scene)];
            *views << cameraView(camera.position, camera.rotation, camera.fieldOfView,
                                 double(scene->renderWidth()) / scene->renderHeight(), picture, all);
            views->last().cameraName = camera.name;
        } else {
            *views << (name == "persp" ? perspectiveView(box, all, picture) : orthographicView(name, box, all, scale, picture));
        }
    }
    const QVector<QImage> pictures = drawLookViews(scene, *views, error);
    if (pictures.isEmpty())
        return {};
    LookSheet sheet;
    sheet.layout = layout;
    sheet.views = *views;
    sheet.marks = lookMarks(objects);
    sheet.gridSpacing = gridSpacingFor(scale);
    sheet.labels = false;
    return composeLookSheet(sheet, pictures);
}
} // namespace

QVector<ChangeMark> changeMarks(const QJsonObject &diff, const QVector<SceneObject> &old, const QVector<SceneObject> &now) {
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

QVariantList changeItems(const QJsonObject &diff, const QVector<SceneObject> &before, const QVector<SceneObject> &after, int most) {
    const char *kinds[] = {"added", "removed", "changed"};
    QJsonObject first;
    int room = most;
    for (const char *kind : kinds) {
        const QJsonArray all = diff.value(QLatin1String(kind)).toArray();
        QJsonArray some;
        for (qsizetype i = 0; i < all.size() && room > 0; ++i, --room)
            some << all[i];
        first.insert(QLatin1String(kind), some);
    }
    const auto boxOf = [](const LookBox &box) {
        return box.empty ? QVariant() : QVariant(QVariantMap{{"center", box.center()}, {"size", box.size()}});
    };
    const QVector<ChangeMark> marks = changeMarks(first, before, after);
    QVariantList items;
    for (const char *kind : kinds)
        for (const QJsonValue &value : first.value(QLatin1String(kind)).toArray()) {
            const ChangeMark &mark = marks[items.size()];
            items << QVariantMap{{"key", value.toObject().value("id").toString()},
                                 {"name", mark.name},
                                 {"how", QLatin1String(kind)},
                                 {"deeds", value.toObject().value("how").toArray().toVariantList()},
                                 {"moved", !mark.before.empty && !mark.after.empty
                                               && (mark.before.min - mark.after.min).length() + (mark.before.max - mark.after.max).length() > 1e-4f},
                                 {"old", boxOf(mark.before)},
                                 {"now", boxOf(mark.after)}};
        }
    return items;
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

bool drawVersions(const QVector<SceneVersion> &versions, const QString &path, QString *error, const QStringList &names) {
    if (!canDrawTo(path, error))
        return false;
    LookBox all;
    QVector<QVector<ChangeMark>> marks;
    for (const SceneVersion &one : versions) {
        one.scene->setCurrentFrame(versions[0].scene->currentFrame());
        all.add(lookBounds(one.scene->objects()));
        // What one took away isn't in it to be outlined.
        marks << (one.diff.isEmpty() ? QVector<ChangeMark>() : changeMarks(one.diff, {}, one.scene->objects()));
    }
    constexpr int inRow = 4;
    const int columns = std::min(inRow, int(versions.size())), rows = (int(versions.size()) + inRow - 1) / inRow;
    const QSize tile(tileSize, tileSize);
    const SheetLayout layout = columnLayout(int(names.size()));
    const QSize block(tile.width(), changeHeader + layout.sheet.height());
    const double scale = commonPixelsPerUnit(all, names, layout.pictures[0].size());
    QImage image(block.width() * columns, block.height() * rows, QImage::Format_ARGB32_Premultiplied);
    image.fill(QColor("#14151a"));
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    for (int i = 0; i < versions.size(); ++i) {
        const QPoint corner(i % inRow * block.width(), i / inRow * block.height());
        QVector<LookView> views;
        const QImage column = drawColumn(versions[i].scene, names, layout, all, all, scale, &views, error);
        if (column.isNull())
            return false;
        painter.drawImage(corner + QPoint(0, changeHeader), column);
        for (int v = 0; v < views.size(); ++v) {
            const QPoint offset = layout.pictures[v].topLeft() + corner + QPoint(0, changeHeader);
            painter.setClipRect(views[v].area.translated(offset));
            for (const ChangeMark &mark : std::as_const(marks[i]))
                if (!mark.after.empty)
                    outline(painter, drawnRect(views[v], mark.after, offset), colorOf(mark.how), false);
        }
        painter.setClipping(false);
        const QRect strip(corner.x() + 8, corner.y(), block.width() - 16, changeHeader);
        painter.setFont(lookFont(13, true));
        painter.setPen(QColor("#e6e6e9"));
        painter.drawText(strip, Qt::AlignLeft | Qt::AlignVCenter, QFontMetricsF(painter.font()).elidedText(versions[i].caption, Qt::ElideRight, strip.width()));
        painter.setPen(QPen(QColor("#e6e6e9"), 1));
        if (i % inRow)
            painter.drawLine(QPointF(corner.x() + 0.5, corner.y()), QPointF(corner.x() + 0.5, corner.y() + block.height()));
    }
    painter.end();
    if (!versions[0].scene->saveRender(image, path)) {
        *error = versions[0].scene->error();
        return false;
    }
    return true;
}

bool drawChange(Backend *before, Backend *after, const QJsonObject &diff, const QString &path, QString *error, QStringList names) {
    if (!canDrawTo(path, error))
        return false;
    // At one frame, or an animation would look like a change.
    before->setCurrentFrame(after->currentFrame());
    if (names.isEmpty()) {
        names = QStringList{"persp", "front", "top"};
        if (cameraRow(*before) >= 0 && cameraRow(*after) >= 0)
            names << "camera";
    }
    const QVector<ChangeMark> marks = changeMarks(diff, before->objects(), after->objects());
    LookBox scenes = lookBounds(before->objects());
    scenes.add(lookBounds(after->objects()));
    const LookBox box = changeBounds(marks, scenes);
    LookBox all = scenes;
    all.add(box);

    const SheetLayout layout = columnLayout(int(names.size()));
    const double scale = commonPixelsPerUnit(box, names, layout.pictures[0].size());
    QImage columns[2];
    QVector<LookView> views[2];
    for (const int side : {0, 1}) {
        columns[side] = drawColumn(side ? after : before, names, layout, box, all, scale, &views[side], error);
        if (columns[side].isNull())
            return false;
    }
    const QImage image = composeChange(columns[0], columns[1], views[0], views[1], layout.pictures, marks, diff.value("summary").toString());
    if (!after->saveRender(image, path)) {
        *error = after->error();
        return false;
    }
    return true;
}
