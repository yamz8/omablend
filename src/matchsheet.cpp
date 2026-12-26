#include "match.h"

#include <QPainter>
#include <QSet>
#include <algorithm>
#include <cmath>

// The picture `omablend match --out` writes, for an agent to look at.

namespace Match {
namespace {
const QColor on("#35e07a"), off("#ffb020"), missing("#ff4fd0"), theirs("#ff3b30");
constexpr int gap = 8, caption = 22;

// The edges over a part of the picture, drawn `zoom` times as large with the
// part's corner at the painter's origin. Each is a short stroke along itself,
// and one that is off has a thin line to where the picture has it.
void drawEdges(QPainter &painter, const ViewMatch &match, const QRectF &part, double zoom, int onlyRow, double stroke = 4) {
    painter.setRenderHint(QPainter::Antialiasing);
    QSet<int> lost;
    for (const ObjectMatch &object : match.objects)
        if (object.verdict == ObjectMatch::Missing)
            lost.insert(object.row);
    for (qsizetype i = 0; i < match.edges.size(); ++i) {
        const Edge &edge = match.edges[i];
        if (!part.contains(edge.x, edge.y) || (onlyRow >= 0 && edge.owner != onlyRow))
            continue;
        const Pull &pull = match.pulls[size_t(i)];
        const QPointF at((edge.x - part.x()) * zoom, (edge.y - part.y()) * zoom);
        const QPointF along(-edge.ny * stroke, edge.nx * stroke);
        // Where an object isn't found, what its edges met is something else.
        const bool met = pull.found && (std::abs(pull.at) <= onPixels || !lost.contains(edge.owner));
        if (met && std::abs(pull.at) > onPixels) {
            const QPointF to = at + QPointF(edge.nx, edge.ny) * pull.at * zoom;
            painter.setPen(QPen(theirs, 1));
            painter.drawLine(at, to);
            painter.drawLine(to - along / 2, to + along / 2);
        }
        const QColor color = !met ? missing : std::abs(pull.at) <= onPixels ? on : off;
        painter.setPen(QPen(color, edge.kind == Edge::Outline ? 2 : 1.2, edge.kind == Edge::Shadow ? Qt::DotLine : Qt::SolidLine));
        painter.drawLine(at - along, at + along);
    }
}

void label(QPainter &painter, const QRect &where, const QString &text) {
    painter.fillRect(where, QColor("#16181d"));
    painter.setPen(QColor("#e6e8ec"));
    painter.drawText(where.adjusted(6, 0, -6, 0), Qt::AlignVCenter | Qt::AlignLeft, painter.fontMetrics().elidedText(text, Qt::ElideRight, where.width() - 12));
}

// The picture on what stands for nothing.
QImage laidOut(const QImage &picture) {
    QImage all(picture.size(), QImage::Format_RGB32);
    all.fill(QColor("#5a5e66"));
    QPainter painter(&all);
    painter.drawImage(0, 0, picture.convertToFormat(QImage::Format_ARGB32));
    return all;
}

struct Worst {
    const Compared *view;
    const ObjectMatch *object;
};

QVector<Worst> worstOf(const QVector<Compared> &views, int most) {
    QVector<Worst> worst;
    for (const Compared &view : views)
        for (const ObjectMatch &object : view.match->objects)
            if (object.verdict == ObjectMatch::Off || object.verdict == ObjectMatch::Missing || object.verdict == ObjectMatch::Doubtful) {
                // Of several pictures, what fills one is as large there as it
                // would be here.
                const QSize size = view.picture->size();
                if (views.size() < 2 || std::max(double(object.box.width()) / size.width(), double(object.box.height()) / size.height()) < 0.5)
                    worst << Worst{&view, &object};
            }
    std::stable_sort(worst.begin(), worst.end(), [](const Worst &a, const Worst &b) {
        const auto rank = [](const Worst &one) { return one.object->verdict == ObjectMatch::Off ? 0 : one.object->verdict == ObjectMatch::Missing ? 1 : 2; };
        return rank(a) != rank(b) ? rank(a) < rank(b) : rank(a) == 0 && a.object->off > b.object->off;
    });
    return worst.mid(0, most);
}

// The object, where the picture has it too, and some room about it.
void drawWorst(QPainter &painter, const Worst &worst, const QRect &where, bool several) {
    const ObjectMatch &object = *worst.object;
    const QRect tile = where.adjusted(0, caption, 0, 0);
    label(painter, {where.topLeft(), QSize(where.width(), caption)},
          (object.verdict == ObjectMatch::Off        ? QString("%1 %2: %3 px off").arg(object.row).arg(object.name).arg(object.off, 0, 'f', 1)
           : object.verdict == ObjectMatch::Doubtful ? QString("%1 %2: %3% found").arg(object.row).arg(object.name).arg(object.found * 100, 0, 'f', 0)
                                                     : QString("%1 %2: not found").arg(object.row).arg(object.name))
              + (several ? " · " + worst.view->match->picture : QString()));
    QRectF part = object.box;
    if (object.verdict == ObjectMatch::Off) {
        double x, y;
        object.laid.at(part.center().x(), part.center().y(), &x, &y);
        part |= part.translated(x - part.center().x(), y - part.center().y());
    }
    const double room = std::max(12.0, 0.15 * std::max(part.width(), part.height())), shape = double(tile.width()) / tile.height();
    part.adjust(-room, -room, room, room);
    const double wide = std::max(part.width(), part.height() * shape);
    part = QRectF(part.center().x() - wide / 2, part.center().y() - wide / shape / 2, wide, wide / shape);
    painter.save();
    painter.setClipRect(tile);
    painter.drawImage(QRectF(tile), laidOut(worst.view->picture->image), part);
    painter.translate(tile.topLeft());
    drawEdges(painter, *worst.view->match, part, tile.width() / wide, object.row);
    painter.restore();
}

// The scene's edges over the picture, which is greyed so that they stand out.
void drawOver(QPainter &painter, const Compared &view, const QRect &where) {
    const double zoom = double(where.width()) / view.picture->size().width();
    painter.drawImage(where, laidOut(view.picture->image).convertToFormat(QImage::Format_Grayscale8).convertToFormat(QImage::Format_RGB32));
    painter.fillRect(where, QColor(0, 0, 0, 90));
    painter.save();
    painter.setClipRect(where);
    painter.translate(where.topLeft());
    drawEdges(painter, *view.match, QRectF(QPointF(0, 0), QSizeF(view.picture->size())), zoom, -1, zoom < 0.6 ? 2.5 : 4);
    painter.restore();
}

void drawForms(QPainter &painter, const Compared &view, const Forms &forms, QRect where, int step) {
    // On the ground the picture has, as a pale form looks darker on white.
    const QColor ground = view.picture->ground == Picture::Plain ? view.picture->image.pixelColor(0, 0) : QColor("#5a5e66");
    const auto next = [&](const QImage &image, const QString &text, const QColor &behind) {
        painter.fillRect(where, behind);
        painter.drawImage(where, image);
        label(painter, {where.left(), where.bottom() + 1, where.width(), caption}, text);
        where.translate(step, 0);
    };
    next(laidOut(view.picture->image), "the picture", ground);
    next(forms.scene, "the scene, in the picture's light", ground);
    if (!forms.difference.isNull())
        next(forms.difference, "orange: scene lighter, blue: darker, yellow: too much, purple: too little", QColor("#5a5e66"));
}

const char *const legend = "the scene's edges: green lie on the picture's, orange are off, with a red line to where the picture has them, pink aren't found; dotted: shadows";
} // namespace

QImage sheet(const Scene &scene, const QVector<Compared> &views) {
    if (views.isEmpty())
        return {};
    const bool several = views.size() > 1;
    const QVector<Worst> worst = worstOf(views, 6);
    const auto heightFor = [](const Compared &view, int wide) {
        const QSize size = view.picture->size();
        return std::max(1, int(std::lround(double(wide) * size.height() / size.width())));
    };
    // Whether light and dark tell forms isn't known before it is tried, and a
    // small try says it.
    int panels = 2;
    for (const Compared &view : views)
        if (!formsOf(scene, view.match->view, *view.picture, {160, heightFor(view, 160)}).difference.isNull())
            panels = 3;

    // Where each picture's edges go, its forms' first place and how far it is to
    // the next.
    struct Place {
        QRect edges, forms;
    };
    QVector<Place> places;
    int wide = 0, high = 0, step = 0;
    if (!several) {
        // As large as it is and at the corner, so that a place on the sheet is
        // that place in the picture, for whoever reads where to put a pin.
        const QSize size = views[0].picture->size();
        const double zoom = std::min({1.0, 1600.0 / size.width(), 1200.0 / size.height()});
        const QSize shown(std::max(1, int(size.width() * zoom)), std::max(1, int(size.height() * zoom)));
        wide = std::max(shown.width(), std::min(1600, panels * shown.width() + (panels - 1) * gap));
        const int each = (wide - (panels - 1) * gap) / panels;
        step = each + gap;
        const QRect forms(0, shown.height() + caption + gap, each, heightFor(views[0], each));
        places << Place{QRect(QPoint(0, 0), shown), forms};
        high = forms.bottom() + 1 + caption;
    } else {
        // A row for each, or two or three side by side: as large as they can be
        // for all to be seen in one look.
        const int columns = panels + 1, below = caption + (worst.isEmpty() ? 0 : gap + caption + widestSheet / 6 * 3 / 4);
        const auto rowsHigh = [&](int beside, int each) {
            int sum = 0;
            for (int i = 0; i < views.size(); i += beside) {
                int tallest = 0;
                for (int k = i; k < std::min(i + beside, int(views.size())); ++k)
                    tallest = std::max(tallest, heightFor(views[k], each));
                sum += tallest + caption + gap;
            }
            return sum;
        };
        int beside = 1, each = 0;
        for (int b = 1; b <= std::min(3, int(views.size())); ++b) {
            int most = (widestSheet + gap) / (b * columns) - gap;
            while (most > 120 && rowsHigh(b, most) + below > tallestSheet)
                --most;
            if (most > each)
                beside = b, each = most;
        }
        step = each + gap;
        wide = beside * columns * step - gap;
        for (int i = 0; i < views.size(); i += beside) {
            int tallest = 0;
            for (int k = i; k < std::min(i + beside, int(views.size())); ++k) {
                const QRect edges((k - i) * columns * step, high, each, heightFor(views[k], each));
                places << Place{edges, edges.translated(step, 0)};
                tallest = std::max(tallest, edges.height());
            }
            high += tallest + caption + gap;
        }
        high += caption;
        // Room for what is written, however few and narrow they are.
        wide = std::max(wide, 900);
    }
    const int across = wide < 1500 ? 3 : several ? 6 : 4, tile = (wide - gap * (across - 1)) / across, tall = tile * 3 / 4;
    const int rows = (int(worst.size()) + across - 1) / across;

    QImage sheet(wide, high + rows * (gap + caption + tall), QImage::Format_RGB32);
    sheet.fill(QColor("#16181d"));
    QPainter painter(&sheet);
    QFont font = painter.font();
    font.setPixelSize(several ? 12 : 13);
    painter.setFont(font);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    for (int i = 0; i < views.size(); ++i) {
        const Compared &view = views[i];
        const Place &place = places[i];
        drawOver(painter, view, place.edges);
        const QString from = QString("%1 from %2").arg(view.match->picture, view.match->camera);
        label(painter, {0 + place.edges.left(), place.edges.bottom() + 1, several ? place.edges.width() : wide, caption}, several ? from : from + " · " + legend);
        drawForms(painter, view, formsOf(scene, view.match->view, *view.picture, place.forms.size()), place.forms, step);
    }
    if (several)
        label(painter, {0, high - caption, wide, caption}, QString("Left: ") + legend);
    for (int i = 0; i < worst.size(); ++i)
        drawWorst(painter, worst[i], QRect((i % across) * (tile + gap), high + gap + (i / across) * (gap + caption + tall), tile, caption + tall), several);
    return sheet;
}

} // namespace Match
