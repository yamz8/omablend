#include "bones.h"

#include <QMatrix3x3>
#include <QQuaternion>
#include <QRegularExpression>
#include <cmath>

#include "picking.h"

bool isBoneKind(const QString &kind) { return kind == boneKind; }

QVector3D boneRotation(const QVector3D &way, float roll) {
    const QVector3D y = way.normalized();
    if (y.isNull())
        return {};
    const QVector3D front(0, 0, 1);
    // Along Z there is no front left to face.
    const QVector3D towards = std::abs(QVector3D::dotProduct(y, front)) > 0.9999f ? QVector3D(0, 1, 0) : front;
    const QVector3D z = (towards - y * QVector3D::dotProduct(y, towards)).normalized();
    const QVector3D x = QVector3D::crossProduct(y, z).normalized();
    QQuaternion turn = QQuaternion::fromAxes(x, y, z);
    if (roll != 0)
        turn = turn * QQuaternion::fromAxisAndAngle(0, 1, 0, roll);
    return tidyAngles(turn.normalized().toEulerAngles());
}

QVector3D boneTail(const QVector3D &position, const QVector3D &rotation, const QVector3D &scale, float length) {
    return position + QQuaternion::fromEulerAngles(rotation).rotatedVector({0, length * scale.y(), 0});
}

QString otherSide(const QString &name) {
    // A letter for the side stands apart at the end, before any number.
    static const QRegularExpression letter(QStringLiteral("^(.*[._\\- ])([LRlr])((?:[._\\- ]?\\d+)?)$"));
    if (const QRegularExpressionMatch match = letter.match(name); match.hasMatch()) {
        const QChar side = match.captured(2).at(0);
        const QChar other = side == u'L' ? u'R' : side == u'R' ? u'L' : side == u'l' ? u'r' : u'l';
        return match.captured(1) + other + match.captured(3);
    }
    static const QVector<QPair<QString, QString>> words{{"Left", "Right"}, {"Right", "Left"}, {"left", "right"}, {"right", "left"}};
    for (const auto &[from, to] : words) {
        const qsizetype at = name.indexOf(from);
        // "Bright" has no side, and neither has "Leftover".
        const auto apart = [&](qsizetype place) { return place < 0 || place >= name.size() || !name.at(place).isLetter() || name.at(place).isUpper(); };
        const bool starts = at == 0 || (at > 0 && (from.at(0).isUpper() ? !name.at(at - 1).isUpper() : !name.at(at - 1).isLetter()));
        if (at >= 0 && starts && apart(at + from.size()))
            return name.left(at) + to + name.mid(at + from.size());
    }
    return {};
}
