#include "varytexture.h"

#include <algorithm>

VarySteps::VarySteps(QQuick3DObject *parent) : QQuick3DTextureData(parent) { setSteps(QByteArray(sizeof(vary::Step), 0)); }

void VarySteps::setSteps(const QByteArray &steps) {
    // As wide for all, so that another formula is only other numbers.
    QByteArray held = steps.left(qsizetype(MaterialVary::mostSteps * sizeof(vary::Step)));
    held.append(qsizetype(MaterialVary::mostSteps * sizeof(vary::Step)) - held.size(), 0);
    if (held == m_steps)
        return;
    m_steps = held;
    setSize({MaterialVary::mostSteps, 1});
    setFormat(RGBA32F);
    setHasTransparency(false);
    setTextureData(m_steps);
    emit stepsChanged();
}

void VaryPoints::put(const VaryCorners &corners) {
    constexpr qsizetype each = 16;
    const qsizetype count = corners.values.size() / corners.width, rows = std::max<qsizetype>(1, (count * 4 + across - 1) / across);
    QByteArray numbers(rows * across * 4 * qsizetype(sizeof(float)), 0);
    auto *out = reinterpret_cast<float *>(numbers.data());
    const float *in = corners.values.constData();
    for (qsizetype i = 0; i < count; ++i, out += each, in += corners.width) {
        std::copy(in, in + 3, out);
        std::copy(in + 3, in + 6, out + 4);
        std::copy(in + 6, in + corners.width, out + 8);
    }
    // A bent thing has the same ones from frame to frame.
    if (numbers == m_numbers)
        return;
    m_numbers = numbers;
    setSize({across, int(rows)});
    setFormat(RGBA32F);
    setHasTransparency(false);
    setTextureData(m_numbers);
}
