#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QVector>

#include "animation.h"
#include "rig.h"

// Keyframe animation for the glTF export, kept apart from the exporter so it
// needs nothing of the scene but each node's rest pose, tracks and parent.
//
// A parent carries its children here otherwise than a parent node does in
// glTF, which hands on its scale too, so a node's motion isn't left to its
// parent's. Instead every frame is
// baked in world space, which nestNodes() (see gltfnest.h) then measures from
// the parent's node: each node that moves at all over the range, by its
// own tracks or carried by a moving ancestor, gets a translation, a rotation
// and a scale sampler with one key per frame from timing.first to
// timing.last, times in seconds from 0, LINEAR in between. Baking every frame
// keeps every ease as it looks (to a frame) and keeps a
// 720° turn two turns, which keys only at the scene's own keys would lose
// to the quaternion's shorter way round.
//
// glTF's core has no way to animate visibility, but it can make a thing no
// size at all, which every player shows as nothing. So a mesh with keys on
// Visible that is hidden in the range has a scale of 0 while it is, and its
// scale steps from frame to frame rather than running evenly, as nothing is
// between seen and unseen. nestNodes() lets nothing hang from such a node, so
// that shrinks nothing else. It is of no use to a light, whose size is nothing to it.
//
// Nor can it animate a material or a light's or camera's settings: those
// channels are not exported, and the file shows them as the objects have them
// at rest (gltfLeftOut() in gltfstage.h says so).

// One entry per exported node, in node order.
struct AnimatedNode {
    Pose rest;
    QVector<Track> tracks;
    // Index into the same list, or -1. A parent may come after its child.
    int parent = -1;
    // As SceneObject::hasScale(): a light or a camera carried by a parent
    // that scales keeps its own scale, as the viewport keeps it.
    bool hasMesh = true;
    // Its formulas and the path it follows (see rig.h), with the nodes of the
    // path and of the one it keeps behind.
    Rig rig{};
    int path = -1, behind = -1;
    std::shared_ptr<const RigPath> measured = nullptr;
    bool bone = false;
    // What a bone reaches for, its pole and its limb, and the ends of the limbs
    // this one waits for, as RigNode has them.
    int target = -1, pole = -1;
    QVector<int> limb{}, after{};
    int aimed = -1; // What it aims at.
    std::shared_ptr<const RigReads> reads = nullptr; // What formulas read of others, the same for every node.
};

// The world-space pose of every node at a frame, which may be between whole
// frames: each node's own pose from its tracks (posed()), then carried by
// how far its parent's shown pose is from the parent's rest pose, with
// picking.cpp's carried(), parents first. So a chain carries all the way
// down, and what is shown here is just what the viewport shows. A parent
// link that loops back is treated as no parent. Only position, rotation and
// scale are carried; the rest of each pose is posed() as it is. seen, when
// given, gets what a formula can read of them, such as how far each has come
// along the path it follows.
QVector<Pose> posesAt(const QVector<AnimatedNode> &nodes, double frame, RigSeen *seen = nullptr);

// Appends the animation of these nodes to a glTF document and its binary
// buffer: pads `bin` to four bytes, appends the samplers' data to it, adds
// the buffer views and accessors for it to `gltf` after any already there,
// adds one animation named "Animation" to its "animations", and sets
// buffers[0].byteLength to the buffer's new size (making the buffer if
// there was none). nodeIndex[i] is the glTF node of nodes[i], or -1 for one
// the file has no node for (it still carries its children, but gets no
// channels); empty means node i is nodes[i]; any other size adds nothing.
// A node whose pose never differs from its rest pose
// over the range, and that is never hidden in it, gets no channels, and when none moves nothing at all is
// added. Where the file's nodes stand elsewhere than at rest, `written` says
// where, for every one of nodes. Returns how many nodes were animated.
int appendAnimation(QJsonObject *gltf, QByteArray *bin, const QVector<AnimatedNode> &nodes,
                    const QVector<int> &nodeIndex, const Timing &timing, const QVector<Pose> &written = {});
