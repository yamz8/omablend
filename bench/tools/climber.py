"""The animal of step-climber, right and wrong: a skin round thirteen bones, posed at every frame from where its feet
are to stand. make_graded.py writes it."""

import math

import solid
from model import Model, box

HIP, KNEE, ANKLE = 0.80, 0.42, 0.10
# How far a leg of 0.7 is let straighten, and over how many frames the hips' height is evened out.
REACH, EVEN = 0.692, 9
LEGS = [(0.0, 0.2), (0.0, -0.2), (0.9, 0.2), (0.9, -0.2)]
HIND, FRONT = [0, 0.3, 0.75, 1.17, 1.65, 2.15, 2.65], [0.9, 1.2, 1.65, 2.15, 2.65, 3.1, 3.55]
CYCLE, SWING, START = 28, 12, 9
RISERS = ((1.4, 0.12), (1.9, 0.24), (2.4, 0.36))


def leg(p, x, z):
    q = (p[0], p[1], p[2])
    d = solid.capsule(q, (x, 0.95, z), (x, 0.08, z), 0.085, 0.055)
    return solid.join(d, solid.cut(solid.capsule(q, (x - 0.035, 0.03, z), (x + 0.035, 0.03, z), 0.062), -q[1], 0.004), 0.02)


def body(p):
    d = solid.capsule(p, (-0.02, 1.0, 0), (0.92, 1.02, 0), 0.15, 0.16)
    d = solid.join(d, solid.capsule(p, (0.95, 1.08, 0), (1.2, 1.4, 0), 0.1, 0.07), 0.08)
    d = solid.join(d, solid.capsule(p, (1.2, 1.42, 0), (1.42, 1.38, 0), 0.085, 0.05), 0.05)
    return solid.join(d, solid.capsule(p, (-0.15, 1.06, 0), (-0.38, 1.0, 0), 0.05, 0.035), 0.05)


def skin(p, legs=LEGS, trunk=True):
    d = body(p) if trunk else 9.0
    for x, z in legs:
        if abs(p[0] - x) < 0.3 and p[2] * z > -0.02:
            d = solid.join(d, leg(p, x, z), 0.05)
    return d


def shape(cell=0.03):
    v, f = solid.mesh(skin, (-0.45, -0.045, -0.33), (1.5, 1.56, 0.33), cell)
    return [[x, 0.0 if y < 0.004 else y, z] for x, y, z in v], f


def ease(u):
    u = max(0.0, min(1.0, u))
    return u * u * (3 - 2 * u)


def ground(x):
    return max([0.0] + [top for at, top in RISERS if x >= at])


def foot_at(f, places, phase, lift, moves=6, late=0.0):
    """Where a foot is at a frame: (x, height of its sole)."""
    x, y = places[0], ground(places[0])
    for i in range(moves):
        u = (f - START - (i + phase) * CYCLE) / SWING
        if u <= 0:
            break
        x0, x1 = places[i], places[i + 1]
        y0, y1 = ground(x0), ground(x1)
        x = x0 + (x1 - x0) * ease((u - 0.12) / 0.8)
        top = max(y0, y1) + lift
        y = y0 + (top - y0) * ease((u - late) / (0.5 - late)) if u < 0.5 else top + (y1 - top) * ease((u - 0.5) / 0.5)
    return x, y


def turned(p, angle):
    """A point of the X-Y plane turned about Z."""
    a = math.radians(angle)
    return p[0] * math.cos(a) - p[1] * math.sin(a), p[0] * math.sin(a) + p[1] * math.cos(a)


def rounded(values, width):
    """A track smoothed by the mean over a window, done twice, that begins and ends where it did."""
    first, last = values[0], values[-1]
    for _ in range(2):
        n, half = len(values), width // 2
        values = [sum(values[max(0, min(n - 1, i + k))] for k in range(-half, half + 1)) / (2 * half + 1) for i in range(n)]
    out = []
    for i, v in enumerate(values):
        a, b = 1 - ease(i / 24), 1 - ease((n - 1 - i) / 24)
        out.append(v + a * (first - v) + b * (last - v))
    return out


def step_climber(gait=True, glide=False, telescopic=False, twist=0.0, late=0.0, lift=0.045, every=1, moves=6, whole=True, still=False, slip=0.0):
    last = 191
    m = Model(1, last)
    for (at, top), end in zip(RISERS, (1.9, 2.4, 4.4)):
        m.add("Step", box(end - at, top, 1.6), ((at + end) / 2, top / 2, 0), color="#9a938a")
    frames = list(range(1, last + 1))
    phases = [0.0, 0.5, 0.25, 0.75]
    feet = [[foot_at(f, FRONT if x else HIND, p, lift, moves, late) for f in frames] for (x, _), p in zip(LEGS, phases)]
    # The left feet drift while they stand.
    feet = [[(x + slip * math.sin(f * 0.5) * ease((f - 12) / 10), y) for f, (x, y) in zip(frames, track)] if LEGS[n][1] < 0 else track
            for n, track in enumerate(feet)]
    # The trunk keeps its length, so its middle goes with the mean of all four feet.
    middle = rounded([sum(foot[i][0] for foot in feet) / 4 for i in range(len(frames))], CYCLE)
    ends = []
    for one, other, side in ((0, 1, -0.448), (2, 3, 0.448)):
        # The hips are as high as both legs can reach, evened out over the frames around.
        high = [min(g[i][1] + ANKLE + math.sqrt(max(0.0, REACH ** 2 - (g[i][0] - middle[i] - side) ** 2))
                    for g in (feet[one], feet[other])) for i in range(len(frames))]
        n = len(high)
        ys = rounded([min(high[max(0, i - EVEN):i + EVEN + 1]) for i in range(n)], EVEN)
        ends.append([HIP + (y - HIP) * ease(i / 11) for i, y in enumerate(ys)])
    if glide or still:
        # Nothing bends: the animal goes along as one, over the steps or through them.
        go = [0.0 if still else 2.65 * ease((f - 1) / (last - 1)) for f in frames]
        up = [0.0 if still else 0.36 * ease((f - 1) / (last * 0.45)) + 0.05 * ease((f - 1) / 9) * (1 - ease((f - last + 9) / 9)) for f in frames]
    names, poses = [], []
    trunk, bones = [], {}
    for i, f in enumerate(frames):
        if glide or still:
            trunk.append(((go[i], HIP + up[i]), 0.0))
            continue
        hy, fy = ends[0][i], ends[1][i]
        pitch, mid = math.degrees(math.asin((fy - hy) / 0.9)), (middle[i], (hy + fy) / 2)
        back = turned((-0.45, 0), pitch)
        trunk.append(((mid[0] + back[0], mid[1] + back[1]), pitch))
    joints = []
    for n, (x, z) in enumerate(LEGS):
        track = []
        for i, f in enumerate(frames):
            (tx, ty), pitch = trunk[i]
            ox, oy = turned((x, 0), pitch)
            hip = (tx + ox, ty + oy)
            if glide or still:
                track.append((hip, 0.0, (hip[0], hip[1] - HIP + KNEE), 0.0, (hip[0], hip[1] - HIP + ANKLE)))
                continue
            ankle = (feet[n][i][0], feet[n][i][1] + ANKLE)
            dx, dy = ankle[0] - hip[0], ankle[1] - hip[1]
            d, a, b = math.hypot(dx, dy), HIP - KNEE, KNEE - ANKLE
            along = math.degrees(math.atan2(dx, -dy))
            if telescopic:
                knee = (hip[0] + dx * a / (a + b), hip[1] + dy * a / (a + b))
                track.append((hip, along, knee, along, ankle))
                continue
            if d > a + b + 1e-9:
                raise ValueError("leg %d can't reach at frame %d: %.4f" % (n, f, d))
            open_ = math.degrees(math.acos(max(-1.0, min(1.0, (a * a + d * d - b * b) / (2 * a * d)))))
            # The hind knees bend back and the front ones forward, away from the trunk's middle.
            thigh = along + open_ * (1 if x else -1)
            kx, ky = turned((0, -a), thigh)
            knee = (hip[0] + kx, hip[1] + ky)
            track.append((hip, thigh, knee, math.degrees(math.atan2(ankle[0] - knee[0], knee[1] - ankle[1])), ankle))
        joints.append(track)

    def keyed(name, at, places, angles, length, about=2):
        keep = [i for i in range(len(frames)) if i % every == 0 or i == len(frames) - 1]
        kind = "linear" if every == 1 else "constant"
        return m.bone(name, at, (0, 0, 0), length, {
            "position": [(frames[i], [round(places[i][0], 5), round(places[i][1], 5), at[2]], kind) for i in keep],
            "rotation": [(frames[i], [0, round(angles[i], 4), 0] if about == 1 else [0, 0, round(angles[i], 4)] if about == 2
                          else [0, round(angles[i][1], 4), round(angles[i][0], 4)], kind) for i in keep]})
    held_by = {}
    held_by["trunk"] = keyed("Trunk", (0, HIP, 0), [t[0] for t in trunk], [t[1] for t in trunk], 0.3)
    for n, ((x, z), track) in enumerate(zip(LEGS, joints)):
        held_by["thigh", n] = keyed("Thigh %d" % n, (x, HIP, z), [t[0] for t in track], [t[1] for t in track], 0.1)
        # A shin that twists as it bends, for the skin that is wrung at the knee.
        if twist:
            most = max(abs(t[3] - t[1]) for t in track)
            held_by["shin", n] = keyed("Shin %d" % n, (x, KNEE, z), [t[2] for t in track],
                                       [(t[3], twist * abs(t[3] - t[1]) / most) for t in track], 0.1, 0)
        else:
            held_by["shin", n] = keyed("Shin %d" % n, (x, KNEE, z), [t[2] for t in track], [t[3] for t in track], 0.1)
        held_by["foot", n] = keyed("Foot %d" % n, (x, ANKLE, z), [t[4] for t in track], [0.0] * len(track), 0.05)

    def weights(points):
        out = {b: [0.0] * len(points) for b in held_by.values()}
        for i, (px, py, pz) in enumerate(points):
            n = min(range(4), key=lambda k: math.hypot(px - LEGS[k][0], pz - LEGS[k][1]))
            near_leg = math.hypot(px - LEGS[n][0], pz - LEGS[n][1]) < 0.19
            body_ = ease((py - HIP + 0.06) / 0.12) if near_leg else 1.0
            thigh, shin = ease((py - KNEE + 0.07) / 0.14), ease((py - ANKLE + 0.03) / 0.06)
            out[held_by["trunk"]][i] = body_
            out[held_by["thigh", n]][i] = (1 - body_) * thigh
            out[held_by["shin", n]][i] = (1 - body_) * (1 - thigh) * shin
            out[held_by["foot", n]][i] = (1 - body_) * (1 - thigh) * (1 - shin)
        return {b: w for b, w in out.items() if any(w)}
    shapes = [shape()] if whole else [solid.mesh(body, (-0.45, 0.78, -0.33), (1.5, 1.56, 0.33), 0.03)] + [
        solid.mesh(lambda p, l=l: leg(p, *l), (l[0] - 0.12, -0.045, l[1] - 0.12), (l[0] + 0.13, 1.08, l[1] + 0.13), 0.03) for l in LEGS]
    for s in shapes:
        i = m.add("Animal", s, color="#b98a5a")
        m.skin(i, weights(s[0]))
    return m
