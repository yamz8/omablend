#include "tracetime.h"

#include <algorithm>
#include <cmath>

QString durationText(double seconds) {
    const int whole = int(std::ceil(std::clamp(seconds, 0.0, 1e9)));
    if (whole < 60)
        return QString("%1 s").arg(whole);
    if (whole < 3600)
        return QString("%1 min %2 s").arg(whole / 60).arg(whole % 60);
    return QString("%1 h %2 min").arg(whole / 3600).arg(whole % 3600 / 60);
}

double TraceCost::picture(int samples, double limit) const {
    const double all = sample * samples;
    return besides + (limit > 0 ? std::min(limit, all) : all);
}

void TraceTelling::begins(double now) {
    m_first = m_first < 0 ? now : m_first;
    m_begun = now, m_from = -1, m_done = 0, m_open = true;
}

double TraceTelling::sampling() const { return TraceCost{m_each, 0}.picture(m_samples, m_limit); }

QString TraceTelling::sampled(int done, double now) {
    if (m_from < 0)
        m_from = now;
    if (done > 0)
        m_done = done, m_each = (now - m_from) / done;
    // The first samples of a quick picture say little, and one that is soon
    // done needs no telling.
    if (done <= 0 || now - m_from < 1)
        return {};
    const double rest = left(now), whole = now - m_first + rest;
    // An hour's render is told of twenty times or so and not every few seconds.
    if (m_saidSo ? now - m_told < std::max(5.0, whole / 20) : whole < 10)
        return {};
    QString line = m_limit > 0 ? QString("Traced %1 samples").arg(done) : QString("Traced %1 of %2 samples").arg(done).arg(m_samples);
    if (m_pictures > 1)
        line += QString(" of picture %1 of %2").arg(m_ended + 1).arg(m_pictures);
    line += QString(", about %1 left").arg(durationText(rest));
    if (m_pictures > 1)
        line += " for them all";
    if (!m_saidSo)
        line += m_denoised && m_ended == 0 ? ": an estimate, without the denoising" : ": an estimate";
    m_saidSo = true, m_told = now;
    return line;
}

void TraceTelling::ends(double now) {
    if (!m_open)
        return;
    m_open = false;
    ++m_ended;
    m_spent += now - m_begun;
    // Where the last samples end isn't told, so what is besides is all that
    // the samples as they went don't account for.
    m_besides += std::max(0.0, now - m_begun - sampling());
    m_told = now;
}

double TraceTelling::left(double now) const {
    const double besides = m_ended > 0 ? m_besides / m_ended : 0;
    if (!m_open)
        return m_ended > 0 ? (m_pictures - m_ended) * m_spent / m_ended : -1;
    if (m_done <= 0)
        return -1;
    // Of what is besides, making this one ready is done.
    const double here = std::max(0.0, sampling() - (now - m_from)) + std::max(0.0, besides - (m_from - m_begun));
    const double another = m_ended > 0 ? m_spent / m_ended : m_from - m_begun + sampling();
    return here + (m_pictures - m_ended - 1) * another;
}
