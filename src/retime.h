#pragma once

#include <QVector>

#include "animation.h"

// Changing when things happen without changing what happens: keys moved in
// time, a stretch of frames played slower or faster, and what follows carried
// along. It works on tracks alone, so the window and the command line both
// stand on it.
//
// A retiming is a rule that says where each frame goes. Every track of every
// object asked for goes by the same rule, so what happened together still does.
//
//   Later or earlier: with no `to`, everything from the frame `from` on moves by
//   `shift`; with one, only the keys from `from` to `to` do.
//   Slower or faster: the frames `from` to `to` are given `length` frames, and
//   what is after `to` follows by the difference (`ripple`) or stays.
//
// What was under way at an edge can't stay as it was, and this is what becomes
// of it. A track with a key exactly at `from` has come to the end of something
// there: when time is put in after it, it stays as it is for that time, for
// which the key is there twice. A move that is half way at the edge takes longer
// (or shorter), as only the key on one side of it moves; with `hold` it stops
// half way for the time put in instead, exactly as it was before and after, and
// for that it gets a key for every frame unless it is a straight one.
//
// A run of keys with one on every frame is a recording rather than keys someone
// placed. Rounding each to a frame of its own would make it stutter, so when it
// is stretched it is recorded anew: a key on every frame again, worked out from
// the motion as it was.
//
// Keys never swap places and never go without a word. When a moved key would
// land on, or pass, one that stays, or two are squeezed onto one frame, nothing
// is changed; with `replace` the ones that move win and the others go, each
// told of.

struct Retime {
    int from = Timing::minFrame;
    int to = -1;         // The last frame it is about; -1 for all there are.
    bool stretch = false; // The frames get `length` in place of a shift.
    int shift = 0;
    int length = 0;      // What `to` - `from` becomes.
    bool ripple = true;  // A stretch carries what is after it along.
    bool hold = false;   // What is under way stops for the time put in.
    bool replace = false;

    // Where a frame goes, before it is rounded to a whole one, and back.
    double moved(double frame) const;
    double was(double frame) const;
    // How much later what is after it all comes.
    int follows() const { return stretch ? (ripple ? length - (to - from) : 0) : to < 0 ? shift : 0; }
};

// What it did to one track, beside moving its keys.
struct RetimeNote {
    int object = 0; // Its place in the list given.
    Keyed channel;
    // A move under way at an edge, by its keys' frames before and after.
    int first = 0, last = 0, newFirst = 0, newLast = 0;
};
struct RetimeHeld {
    int object = 0;
    Keyed channel;
    int frame = 0, until = 0;
    bool under = false; // It was half way through a move, rather than at a key.
};
struct RetimeRecorded {
    int object = 0;
    Keyed channel;
    int before = 0, after = 0; // How many keys the runs had and have.
};
struct RetimeLost {
    int object = 0;
    Keyed channel;
    QVector<int> frames; // Where they were.
};

struct RetimeReport {
    QVector<int> objects; // Those whose keys are others now.
    int keys = 0;         // How many keys have another frame.
    QVector<RetimeNote> longer;
    QVector<RetimeHeld> held;
    QVector<RetimeRecorded> recorded;
    QVector<RetimeLost> replaced;
    // Those of which it is no longer known what they were before they were put on
    // the ground, as only the keys they have now could be retimed.
    QVector<int> ungrounded;
};

struct RetimeProblem {
    enum Kind {
        None,
        BadRange,   // `to` isn't after `from`, or the length is under a frame.
        NoKeys,     // Nothing has keys that it is about.
        Collision,  // On the object's channel, the frames of the keys in the way.
        OutOfRange, // A key would go to that frame.
        TooMany,    // More keys than a track holds.
    };
    Kind kind = None;
    int object = 0;
    Keyed channel;
    QVector<int> frames;
};

// Retimes the tracks of these objects, all or nothing.
bool retime(QVector<QVector<Track>> *objects, const Retime &how, RetimeReport *report, RetimeProblem *problem);

// What the scene's last frame becomes. It goes along when the whole scene is
// retimed and what is at the end of it moves; otherwise the scene is only made
// longer, for keys that were in it and would now play after it.
int retimedLast(const Timing &timing, const Retime &how, bool wholeScene, const QVector<QVector<Track>> &before,
                const QVector<QVector<Track>> &after);
