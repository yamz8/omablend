#pragma once

#include <QString>

// How long a traced render takes, told while it is made: how much is left once
// a first few samples are taken, and then now and again. Every sample takes
// about as long as the last, so what is left of a picture follows from those
// that are done, and what is left of an animation from its pictures so far.
// Times are in seconds since any moment, and given, so that this can be tested.

// "42 s", "3 min 5 s", "2 h 10 min".
QString durationText(double seconds);

// The two parts of what a picture takes: each sample, and all that is besides,
// which is the scene made ready, the denoising and the developing.
struct TraceCost {
    double sample = 0, besides = 0;
    // Of a picture of so many samples, which a limit in seconds may stop first.
    double picture(int samples, double limit) const;
};

class TraceTelling {
public:
    // limit is the seconds a picture may take, or 0. Without denoising there is
    // nothing the first estimate leaves out.
    TraceTelling(int pictures, int samples, double limit, bool denoised)
        : m_pictures(pictures), m_samples(samples), m_limit(limit), m_denoised(denoised) {}
    void begins(double now);
    // So many samples of this picture are done. Gives a line to be told, or
    // nothing when it is too early for one or too soon after the last.
    QString sampled(int done, double now);
    void ends(double now);
    // What is left of all of it, or below 0 while that isn't known.
    double left(double now) const;

private:
    double sampling() const;

    int m_pictures, m_samples;
    double m_limit;
    bool m_denoised;
    int m_ended = 0, m_done = 0;
    double m_first = -1, m_begun = 0, m_from = -1, m_told = 0;
    double m_each = 0, m_spent = 0, m_besides = 0;
    bool m_open = false, m_saidSo = false;
};
