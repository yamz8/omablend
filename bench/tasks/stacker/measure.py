"""The brief leaves the motion free, so each frame is judged by its rules, on the scene's own cubes and jaws. A
scene where nothing happens breaks none of them: what the rules earn is scaled by how many cubes arrive."""

import math

from grading import mean, near

SIDES = [0.6, 0.45, 0.3]
STARTS = [-2.4, -1.4, -0.6]
PILE = [0.3, 0.825, 1.2]
JAW = (0.06, 0.5, 0.3)
TOUCH = 0.006


def track(work):
    """At each frame the three cubes and the two jaws (left first), or None where one is missing."""
    def find():
        out = {}
        last = min(work.scene.last, 240)
        for f in range(work.scene.first, last + 1):
            free = work.standing(f)
            def like(size):
                return [p for p in free if max(abs(a - b) for a, b in zip(p.size, size)) < 0.01]
            cubes = [like((s, s, s)) for s in SIDES]
            jaws = sorted(like(JAW), key=lambda p: p.center[0])
            out[f] = None if any(len(c) != 1 for c in cubes) or len(jaws) != 2 else ([c[0] for c in cubes], jaws)
        return out
    return work.once("track", find)


def frames(work):
    return sorted(track(work))


def held(cube, jaws):
    """Both jaws against the cube's sides, and level enough with it to grip."""
    left, right = jaws
    gaps = (abs(cube.min[0] - left.max[0]), abs(right.min[0] - cube.max[0]))
    high = min(min(j.max[1], cube.max[1]) - max(j.min[1], cube.min[1]) for j in jaws)
    return max(gaps) <= TOUCH and high > 0.05 and all(abs(j.center[2] - cube.center[2]) < 0.1 for j in jaws)


def arrived(work):
    """The share of the cubes in their place in the pile at the end."""
    def find():
        end = track(work)[frames(work)[-1]]
        if end is None:
            return [0.0] * 3
        return [near(math.dist(c.center, (1.5, y, 0)), 0.005, 0.3) for c, y in zip(end[0], PILE)]
    return work.once("arrived", find)


def pile(work):
    return mean(arrived(work)), "the cubes stand in their places in the pile by %s" % ", ".join("%d%%" % round(100 * c) for c in arrived(work))


def beginning(work):
    f = track(work)[work.scene.first]
    if f is None:
        return 0.0, "the three cubes and two jaws are not all there at the first frame"
    cubes, jaws = f
    errors = [math.dist(c.center, (x, s / 2, 0)) for c, x, s in zip(cubes, STARTS, SIDES)]
    errors += [math.hypot(j.center[1] - 2.5, j.center[2]) for j in jaws]
    return mean(near(e, 0.005, 0.2) for e in errors), "off by at most %.3f at the first frame" % max(errors)


def ending(work):
    f = track(work)[frames(work)[-1]]
    if f is None or not any(arrived(work)):
        return 0.0, "nothing was piled"
    cubes, jaws = f
    errors = [math.hypot(j.center[1] - 2.5, j.center[2]) for j in jaws]
    open_ = not any(held(c, jaws) for c in cubes)
    s = work.scene
    timed = s.first == 1 and s.last <= 240 and abs(s.fps - 24) < 0.01
    return mean([near(max(errors), 0.005, 0.2), float(open_), float(timed)]) * mean(arrived(work)), \
        "jaws %.3f from their height, %s, frames %d to %d at %g" % (max(errors), "open" if open_ else "closed", s.first, s.last, s.fps)


def over(work, judge, word):
    """The share of the steps between frames that keep a rule, scaled by what was delivered."""
    fs, good, first = frames(work), 0, None
    for a, b in zip(fs, fs[1:]):
        now, then = track(work)[b], track(work)[a]
        ok = now is not None and then is not None and judge(then, now)
        good += ok
        if not ok and first is None:
            first = b
    share = good / max(1, len(fs) - 1)
    # A rule broken now and then is a visible fault: a tenth of the frames wrong loses half of it.
    credit = max(0.0, 1 - 5 * (1 - share)) * mean(arrived(work))
    return credit, "%s at %d of %d steps%s" % (word, good, len(fs) - 1, "" if first is None else "; first broken at frame %d" % first)


def step(a, b):
    return math.dist(a.center, b.center)


def carried(work):
    def judge(then, now):
        for c0, c1 in zip(then[0], now[0]):
            if step(c0, c1) <= 0.0005:
                continue
            if not (held(c0, then[1]) and held(c1, now[1])):
                return False
            move = [b - a for a, b in zip(c0.center, c1.center)]
            if any(abs((j1.center[k] - j0.center[k]) - move[k]) > TOUCH for j0, j1 in zip(then[1], now[1]) for k in range(3)):
                return False
        return True
    return over(work, judge, "cubes move only in the jaws, along with them,")


def supported(work):
    def judge(then, now):
        cubes, jaws = now
        for c in cubes:
            if held(c, jaws) or abs(c.min[1]) <= TOUCH:
                continue
            if not any(d is not c and abs(c.min[1] - d.max[1]) <= TOUCH and abs(c.center[0] - d.center[0]) < (d.size[0]) / 2
                       for d in cubes):
                return False
        return True
    return over(work, judge, "every cube is held or stands on something")


def clear(work):
    def judge(then, now):
        everything = now[0] + now[1]
        if any(p.min[1] < -TOUCH for p in everything):
            return False
        for i, a in enumerate(everything):
            for b in everything[i + 1:]:
                if min(min(a.max[k], b.max[k]) - max(a.min[k], b.min[k]) for k in range(3)) > TOUCH:
                    return False
        return True
    return over(work, judge, "nothing goes into anything")


def gentle(work):
    def judge(then, now):
        return all(step(a, b) <= 0.2505 for a, b in zip(then[0] + then[1], now[0] + now[1])) \
            and abs(now[1][0].center[1] - now[1][1].center[1]) <= TOUCH
    return over(work, judge, "nothing moves faster than 0.25 a frame and the jaws stay level")


def tidy(work):
    if track(work)[work.scene.first] is None:
        return 0.0, "the three cubes and two jaws are not all there"
    extra = len(work.standing()) - 5
    return max(0.0, 1 - extra / 4) * mean(arrived(work)), "%d other pieces" % extra
