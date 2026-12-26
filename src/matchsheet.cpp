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
void drawEdges(QPainter &painter, const ViewMatch &match, const QRectF &part, double zoom, int onlyRow) {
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
        const QPointF along(-edge.ny * 4, edge.nx * 4);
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
} // namespace

QImage sheet(const ViewMatch &match, const Picture &picture) {
    const QSize size = picture.size();
    const double zoom = std::min({1.0, 1600.0 / size.width(), 1200.0 / size.height()});
    const QSize shown(std::max(1, int(size.width() * zoom)), std::max(1, int(size.height() * zoom)));

    QVector<const ObjectMatch *> worst;
    for (const ObjectMatch &object : match.objects)
        if (object.verdict == ObjectMatch::Off || object.verdict == ObjectMatch::Missing || object.verdict == ObjectMatch::Doubtful)
            worst << &object;
    std::stable_sort(worst.begin(), worst.end(), [](const ObjectMatch *a, const ObjectMatch *b) {
        const auto rank = [](const ObjectMatch *one) { return one->verdict == ObjectMatch::Off ? 0 : one->verdict == ObjectMatch::Missing ? 1 : 2; };
        return rank(a) != rank(b) ? rank(a) < rank(b) : rank(a) == 0 && a->off > b->off;
    });
    constexpr int across = 3, most = 6;
    worst = worst.mid(0, most);
    const int tile = (shown.width() - gap * (across - 1)) / across, tall = tile * 3 / 4;
    const int rows = (int(worst.size()) + across - 1) / across;

    QImage sheet(shown.width(), caption + shown.height() + rows * (gap + caption + tall), QImage::Format_RGB32);
    sheet.fill(QColor("#16181d"));
    QPainter painter(&sheet);
    QFont font = painter.font();
    font.setPixelSize(13);
    painter.setFont(font);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    // Below the picture, so that a place on the sheet is that place in the
    // picture, for whoever reads where to put a pin.
    label(painter, {0, shown.height(), shown.width(), caption},
          QString("%1 from %2 · the scene's edges: green lie on the picture's, orange are off, with a red line to where the picture has them, pink aren't found; dotted: shadows")
              .arg(match.picture, match.camera));

    // Greyed, so that the strokes stand out from it.
    QImage quiet(size, QImage::Format_RGB32);
    {
        QPainter dimmed(&quiet);
        quiet.fill(QColor("#5a5e66"));
        dimmed.drawImage(0, 0, picture.image.convertToFormat(QImage::Format_ARGB32));
    }
    QImage grey = quiet.convertToFormat(QImage::Format_Grayscale8).convertToFormat(QImage::Format_RGB32);
    painter.drawImage(QRect(QPoint(0, 0), shown), grey);
    painter.fillRect(QRect(QPoint(0, 0), shown), QColor(0, 0, 0, 90));
    painter.save();
    drawEdges(painter, match, QRectF(QPointF(0, 0), QSizeF(size)), zoom, -1);
    painter.restore();

    for (int i = 0; i < worst.size(); ++i) {
        const ObjectMatch &object = *worst[i];
        const QPoint corner((i % across) * (tile + gap), caption + shown.height() + gap + (i / across) * (gap + caption + tall));
        label(painter, {corner, QSize(tile, caption)},
              object.verdict == ObjectMatch::Off ? QString("%1 %2: %3 px off").arg(object.row).arg(object.name).arg(object.off, 0, 'f', 1)
              : object.verdict == ObjectMatch::Doubtful ? QString("%1 %2: %3% found").arg(object.row).arg(object.name).arg(object.found * 100, 0, 'f', 0)
                                                 : QString("%1 %2: not found").arg(object.row).arg(object.name));
        // The object, where the picture has it too, and some room about it.
        QRectF part = object.box;
        if (object.verdict == ObjectMatch::Off) {
            double x, y;
            object.laid.at(part.center().x(), part.center().y(), &x, &y);
            part |= part.translated(x - part.center().x(), y - part.center().y());
        }
        const double room = std::max(12.0, 0.15 * std::max(part.width(), part.height()));
        part.adjust(-room, -room, room, room);
        const double wide = std::max(part.width(), part.height() * tile / tall);
        part = QRectF(part.center().x() - wide / 2, part.center().y() - wide * tall / tile / 2, wide, wide * tall / tile);
        painter.save();
        painter.setClipRect(QRect(corner + QPoint(0, caption), QSize(tile, tall)));
        painter.drawImage(QRectF(corner + QPoint(0, caption), QSizeF(tile, tall)), quiet, part);
        painter.translate(corner + QPoint(0, caption));
        drawEdges(painter, match, part, tile / wide, object.row);
        painter.restore();
    }
    return sheet;
}

} // namespace Match
