#include "framelist.h"

#include <QRegularExpression>
#include <QSet>
#include <algorithm>

#include "animation.h"

// QCommandLineParser has no option whose value may be left out, so
// "--frames" alone, or followed by something that names no frames, is
// spelled "--frames=" (the scene's own range) before it parses.
QStringList withFramesValue(const QStringList &arguments) {
    static const QRegularExpression range("^\\d[\\d,/-]*$");
    QStringList result;
    for (qsizetype i = 0; i < arguments.size(); ++i) {
        if (arguments[i] != "--frames") {
            result << arguments[i];
        } else if (i + 1 < arguments.size() && range.match(arguments[i + 1]).hasMatch()) {
            result << "--frames=" + arguments[++i];
        } else {
            result << "--frames=";
        }
    }
    return result;
}

// Frames as they are asked for, "12", "10-20", "1-216/24" (every 24th of them,
// from the first) or several of those with commas between, in order and each
// once. Empty when it is none of these, a range runs backwards or a frame is
// more than a scene can have.
QList<int> parseFrames(const QString &text) {
    static const QRegularExpression part("^(\\d{1,9})(?:-(\\d{1,9})(?:/(\\d{1,9}))?)?$");
    QSet<int> frames;
    for (const QString &each : text.split(',')) {
        const QRegularExpressionMatch match = part.match(each);
        if (!match.hasMatch())
            return {};
        const int first = match.captured(1).toInt();
        const int last = match.hasCaptured(2) ? match.captured(2).toInt() : first;
        const int step = match.hasCaptured(3) ? match.captured(3).toInt() : 1;
        if (first < Timing::minFrame || last > Timing::maxFrame || first > last || step < 1)
            return {};
        for (qint64 frame = first; frame <= last; frame += step)
            frames << int(frame);
    }
    QList<int> list(frames.cbegin(), frames.cend());
    std::sort(list.begin(), list.end());
    return list;
}

// The same said short: "1-48", or "1, 40, 90" with what is left counted.
QString framesText(const QList<int> &frames) {
    if (frames.size() > 1 && frames.last() - frames.first() + 1 == frames.size())
        return QString("%1-%2").arg(frames.first()).arg(frames.last());
    constexpr int most = 8;
    QStringList said;
    for (int frame : frames.mid(0, most))
        said << QString::number(frame);
    return said.join(", ") + (frames.size() > most ? QString(" and %1 more").arg(frames.size() - most) : QString());
}
