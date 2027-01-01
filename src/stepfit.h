#pragma once

#include <QQuaternion>
#include <QVector3D>
#include <functional>
#include <vector>

// Where the steps of a walk go when each may be a little shorter or longer: the
// ground operation asks for it, so that feet land on the treads of a stair.

// What is beside a way at one place of it, put beside it at another: it goes along, and
// round a bend it turns with the way.
struct StepMove {
    QVector3D from, to;
    QQuaternion turn;
    bool turns = false;
    // By how much that moves something that is there.
    QVector3D by(const QVector3D &place) const { return turns ? to + turn.rotatedVector(place - from) - place : to - from; }
};

// The way something goes, seen from above, with how far along it is at each frame.
class StepWay {
public:
    StepWay() = default;
    // places are where it is frame by frame, and cycle how many frames it takes until it
    // moves as before: what it sways within one is no part of the way.
    StepWay(const std::vector<QVector3D> &places, int cycle);
    double length() const { return m_along.empty() ? 0 : m_along.back(); }
    double at(size_t frame) const { return m_along[frame]; }
    // How far along a place beside the way is, looked for no further than reach from where
    // it is at that frame, as a way may cross itself.
    double nearest(const QVector3D &place, size_t frame, double reach) const;
    // From one place along the way to another. Before its
    // beginning and after its end it goes on as it bends there.
    StepMove between(double from, double to) const;

private:
    QVector3D placeAt(double along) const;
    QVector3D headingAt(double along) const;
    std::vector<QVector3D> m_places;
    std::vector<double> m_along;
    QVector3D m_begins, m_ends; // Which way it goes there.
    double m_bendsFirst = 0, m_bendsLast = 0; // How much it bends there, in radians a unit.
    bool m_straight = false;
};

struct StepAsk {
    double length = 0;    // Of the step to there, from the one before.
    bool fixed = false;   // It is where the walk begins, so it stays.
    bool together = false; // It is moved by as much as the one before.
};

// How far each step is moved along the way. Steps come in the order they are taken; most
// is the share of its length by which one may change, and cell how finely places are
// tried. wrong says how bad a place is: 0 for a good one, 1 or more where a foot can't
// stand, which is taken only where there is no other. Of what is left the most even
// steps are chosen, all of them together, and then those nearest to where they were.
std::vector<double> fitSteps(const std::vector<StepAsk> &steps, double most, double cell, const std::function<double(size_t step, double by)> &wrong);
