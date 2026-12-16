"""Tests of the hard tasks' checks: python3 -m unittest discover -s bench/tests

GeometryTests need nothing built. The rest score the scenes in bench/tests/scenes/hard
(written by bench/tools/make_hard.py) through the real `omablend describe` and
`export`, so they need the binary (OMABLEND, or build/omablend) and fail without it.

Scoring some thirty-five scenes takes over a minute, and only a change to the scorer or
to what describe and export say can break it, so HardReferences and HardMistakes
run only when asked: BENCH_FULL=1 bin/test -R bench_tests
"""

import json
import os
import subprocess
import sys
import tempfile
import unittest

TESTS = os.path.dirname(os.path.abspath(__file__))
BENCH = os.path.dirname(TESTS)
sys.path.insert(0, BENCH)
import geometry  # noqa: E402
import score  # noqa: E402

HARD = os.path.join(TESTS, "scenes", "hard")
OMABLEND = os.environ.get("OMABLEND", score.DEFAULT_OMABLEND)
HARD_TASKS = sorted(t for t in os.listdir(os.path.join(BENCH, "tasks"))
                    if os.path.exists(os.path.join(BENCH, "tasks", t, "checks.json"))
                    and (score.load_task(t).get("tier") == "hard" or "start" in score.load_task(t)))
_cache = {}
full = unittest.skipUnless(os.environ.get("BENCH_FULL"), "slow: set BENCH_FULL=1 to score the hard scenes")


def result(task_id, path):
    key = (task_id, path)
    if key not in _cache:
        if not os.path.isabs(path):
            path = os.path.join(HARD, path)
        _cache[key] = score.score(score.load_task(task_id), score.Describer(path, OMABLEND))
    return _cache[key]


def failed(r):
    return {c["id"]: c["measured"] for c in r["checks"] if not c["passed"]}


# --- Geometry on hand-made meshes --------------------------------------------

def box_group(name, lo, hi, split_seam=False):
    x0, y0, z0 = lo
    x1, y1, z1 = hi
    v = [[x0, y0, z0], [x1, y0, z0], [x1, y1, z0], [x0, y1, z0], [x0, y0, z1], [x1, y0, z1], [x1, y1, z1], [x0, y1, z1]]
    f = [[0, 3, 2, 1], [4, 5, 6, 7], [0, 1, 5, 4], [2, 3, 7, 6], [1, 2, 6, 5], [0, 4, 7, 3]]
    if split_seam:
        # The top face written with vertices of its own, on the same spots, as a generator often does.
        v += [list(p) for p in (v[2], v[3], v[7], v[6])]
        f[3] = [8, 9, 10, 11]
    return (name, v, f)


def prism_group(name, outline, z0, z1):
    n = len(outline)
    v = [[x, y, z1] for x, y in outline] + [[x, y, z0] for x, y in outline]
    f = [list(range(n)), [n + i for i in reversed(range(n))]]
    f += [[i, n + i, n + (i + 1) % n, (i + 1) % n] for i in range(n)]
    return (name, v, f)


class GeometryTests(unittest.TestCase):
    def test_box_inside_and_out(self):
        s = geometry.Solid([box_group("b", [0, 0, 0], [1, 1, 1])])
        self.assertTrue(s.inside((0.5, 0.5, 0.5)))
        self.assertTrue(s.inside((0.0, 0.5, 0.5)))  # on a face counts either way; nudged inside here
        self.assertFalse(s.inside((1.2, 0.5, 0.5)))
        self.assertFalse(s.inside((0.5, -0.1, 0.5)))

    def test_overlapping_pieces_are_their_union(self):
        # Two boxes through each other: the shared middle is inside, not cancelled out.
        s = geometry.Solid([box_group("a", [0, 0, 0], [2, 1, 1]), box_group("b", [1, 0, 0], [3, 1, 1])])
        for x in (0.5, 1.5, 2.5):
            self.assertTrue(s.inside((x, 0.5, 0.5)), x)

    def test_open_piece_has_no_inside(self):
        plane = ("floor", [[-5, 0, -5], [5, 0, -5], [5, 0, 5], [-5, 0, 5]], [[0, 1, 2, 3]])
        s = geometry.Solid([plane])
        self.assertEqual(s.open_pieces, 1)
        self.assertFalse(s.inside((0, -1, 0)))
        self.assertFalse(s.inside((0, 1, 0)))

    def test_box_missing_a_face_is_open(self):
        name, v, f = box_group("b", [0, 0, 0], [1, 1, 1])
        s = geometry.Solid([(name, v, f[1:])])
        self.assertEqual((len(s.pieces), s.open_pieces), (0, 1))

    def test_seam_written_twice_still_closes(self):
        s = geometry.Solid([box_group("b", [0, 0, 0], [1, 1, 1], split_seam=True)])
        self.assertEqual((len(s.pieces), s.open_pieces), (1, 0))
        self.assertTrue(s.inside((0.5, 0.5, 0.5)))

    def test_concave_face_is_clipped_as_drawn(self):
        # An L-shaped prism: its caps are concave; a fan would fill the L's notch.
        s = geometry.Solid([prism_group("L", [(0, 0), (2, 0), (2, 1), (1, 1), (1, 2), (0, 2)], 0, 1)])
        self.assertTrue(s.inside((0.5, 1.5, 0.5)))
        self.assertTrue(s.inside((1.5, 0.5, 0.5)))
        self.assertFalse(s.inside((1.5, 1.5, 0.5)))

    def test_ring_has_a_hole(self):
        outline = []
        import math
        # A square ring as one closed piece: the outer square and the inner, joined by a slit of zero width.
        for x, y in [(0, 0), (3, 0), (3, 3), (0, 3), (0, 1), (1, 1), (1, 2), (2, 2), (2, 1), (0, 1)]:
            outline.append((x, y))
        s = geometry.Solid([prism_group("ring", outline[:-1], 0, 1)])
        self.assertFalse(s.inside((1.5, 1.5, 0.5)))
        self.assertTrue(s.inside((0.5, 2.5, 0.5)))
        self.assertTrue(s.inside((2.5, 1.5, 0.5)))
        self.assertTrue(math.isfinite(len(s.pieces)))

    def test_runs_round_count_teeth(self):
        groups = []
        for k in range(8):
            import math
            a = math.radians(45 * k)
            x, z = math.cos(a), math.sin(a)
            groups.append(box_group("t%d" % k, [x - 0.1, 0, z - 0.1], [x + 0.1, 0.3, z + 0.1]))
        s = geometry.Solid(groups)
        runs = geometry.runs_round(s, (0, 0), 1.0, 0.15, 360)
        self.assertEqual(len(runs), 8)
        self.assertEqual(geometry.runs_round(s, (0, 0), 0.5, 0.15, 360), [])

    def test_ear_clip_counts(self):
        self.assertEqual(len(geometry.ear_clip([[0, 0, 0], [1, 0, 0], [1, 1, 0], [0, 1, 0]])), 2)
        self.assertEqual(len(geometry.ear_clip([[0, 0, 0], [2, 0, 0], [2, 1, 0], [1, 1, 0], [1, 2, 0], [0, 2, 0]])), 4)


# --- The hard tasks, through the binary -----------------------------------------

@unittest.skipUnless(os.path.exists(OMABLEND), "needs the omablend binary")
@full
class HardReferences(unittest.TestCase):
    def test_references_score_full(self):
        for t in HARD_TASKS:
            with self.subTest(task=t):
                r = result(t, os.path.join(BENCH, "tasks", t, "reference.omablend"))
                self.assertEqual(r["score"], 100, failed(r) or r.get("error"))

    def test_built_another_way_scores_full(self):
        for task_id, scene in [("room-repair", "room-repair-another-way.omablend"),  # reordered, renamed, other copy kept
                               ("cart-delay", "cart-delay-another-way.omablend"),    # wheels keyed, not parented
                               ("move-table", "move-table-other-way.omablend"),      # turned the other way
                               ("mug", "mug-blocks.omablend"), ("mug", "mug-handle-turned.omablend"),
                               ("archway", "archway-steps.omablend"), ("gear", "gear-blocks.omablend")]:
            with self.subTest(scene=scene):
                r = result(task_id, scene)
                self.assertEqual(r["score"], 100, failed(r))

    def test_untouched_start_scores_nothing(self):
        for t in HARD_TASKS:
            task = score.load_task(t)
            if "start" not in task:
                continue
            with self.subTest(task=t):
                r = result(t, os.path.join(BENCH, "tasks", t, "start.omablend"))
                self.assertLessEqual(r["score"], 10, failed(r))

    def test_everything_deleted_scores_nothing(self):
        for t in HARD_TASKS:
            with self.subTest(task=t):
                self.assertEqual(result(t, "room-repair-empty.omablend")["score"], 0)


@unittest.skipUnless(os.path.exists(OMABLEND), "needs the omablend binary")
@full
class HardMistakes(unittest.TestCase):
    def assertFails(self, task_id, scene, check_id, *phrases, below=100):
        r = result(task_id, scene)
        self.assertLess(r["score"], below)
        bad = failed(r)
        self.assertIn(check_id, bad, "expected %s to fail; failures: %s" % (check_id, bad))
        for phrase in phrases:
            self.assertIn(phrase, bad[check_id])
        return r

    # room-repair
    def test_three_of_five_repaired(self):
        r = self.assertFails("room-repair", "room-repair-three.omablend", "footstool", "goes 0.1 into", "'Sofa arm'")
        self.assertIn("duplicate", failed(r))
        self.assertIn("2 copies", failed(r)["duplicate"])
        self.assertEqual(r["score"], 60)

    def test_repaired_but_sofa_pushed_about(self):
        r = self.assertFails("room-repair", "room-repair-sofa-moved.omablend", "unchanged", "7 are moved", "'Sofa'")
        self.assertGreater(r["score"], 70)

    def test_floating_chair_deleted_is_no_repair(self):
        r = self.assertFails("room-repair", "room-repair-deleted.omablend", "chair", "nowhere to be found")
        self.assertIn("duplicate", failed(r))
        self.assertEqual(r["score"], 0)

    # move-table
    def test_table_moved_alone(self):
        r = self.assertFails("move-table", "move-table-only-table.omablend", "tray", "still exactly where it started")
        self.assertIn("cups", failed(r))
        self.assertNotIn("table", failed(r))

    def test_basket_moved_too(self):
        r = self.assertFails("move-table", "move-table-and-basket.omablend", "unchanged", "'Object 121'")
        self.assertGreater(r["score"], 90)

    def test_moved_but_not_turned(self):
        r = self.assertFails("move-table", "move-table-not-turned.omablend", "tray", "nowhere to be found")
        self.assertNotIn("table", failed(r))

    def test_vase_left_behind(self):
        self.assertFails("move-table", "move-table-no-vase.omablend", "vase", "still exactly where it started")

    # chairs-taller
    def test_some_chairs(self):
        r = self.assertFails("chairs-taller", "chairs-taller-three.omablend", "chair-4")
        self.assertEqual(r["score"], 60)

    def test_every_chair_in_the_cafe(self):
        r = self.assertFails("chairs-taller", "chairs-taller-every-chair.omablend", "unchanged", "45 are moved")
        self.assertEqual(r["score"], 0)

    def test_scaled_about_each_middle(self):
        self.assertFails("chairs-taller", "chairs-taller-own-middle.omablend", "chair-1", "nowhere to be found",
                         "heights x 1.1")

    def test_bigger_every_way(self):
        self.assertFails("chairs-taller", "chairs-taller-every-way.omablend", "chair-1", "nowhere to be found")

    # cart-delay
    def test_crate_left_behind(self):
        r = self.assertFails("cart-delay", "cart-delay-no-crate.omablend", "crate", "at frame", "it is where the start has it")
        self.assertNotIn("cart", failed(r))

    def test_flag_left_waving_early(self):
        self.assertFails("cart-delay", "cart-delay-no-flag.omablend", "flag", "is not where the start shows it")

    def test_everything_delayed(self):
        r = self.assertFails("cart-delay", "cart-delay-everything.omablend", "unchanged", "'Sails'", "'Ball'")
        self.assertLess(r["score"], 50)

    def test_wrong_delay(self):
        self.assertEqual(self.assertFails("cart-delay", "cart-delay-six.omablend", "cart")["score"], 0)

    # mug
    def test_solid_cylinder(self):
        r = self.assertFails("mug", "mug-solid.omablend", "inside", "solid, not empty")
        self.assertIn("needs inside to pass first", failed(r)["wall"])
        self.assertLess(r["score"], 35)

    def test_no_handle(self):
        self.assertFails("mug", "mug-no-handle.omablend", "handle", "nothing stands out")

    def test_handle_without_a_hole(self):
        self.assertFails("mug", "mug-handle-lump.omablend", "handle", "no hole through it")

    def test_no_bottom(self):
        self.assertFails("mug", "mug-no-bottom.omablend", "bottom", "empty, not solid")

    def test_ring_through_the_wall(self):
        self.assertFails("mug", "mug-ring-handle.omablend", "inside", "solid, not empty")

    # archway
    def test_square_doorway(self):
        r = self.assertFails("archway", "archway-square.omablend", "arch", "empty, not solid")
        self.assertEqual(set(failed(r)), {"arch"})

    def test_no_doorway(self):
        r = self.assertFails("archway", "archway-no-door.omablend", "opening", "solid, not empty")
        self.assertLess(r["score"], 30)

    def test_step_in_the_doorway(self):
        self.assertFails("archway", "archway-step.omablend", "doorway", "solid, not empty")

    def test_thin_wall(self):
        self.assertFails("archway", "archway-thin.omablend", "wall", "empty, not solid")

    def test_narrow_arch(self):
        self.assertFails("archway", "archway-narrow.omablend", "arch")

    # gear
    def test_ten_teeth(self):
        self.assertFails("gear", "gear-ten-teeth.omablend", "teeth", "10 runs", "wanted 12 teeth")

    def test_no_hole(self):
        self.assertFails("gear", "gear-no-hole.omablend", "hole", "solid, not empty")

    def test_plain_disc(self):
        r = self.assertFails("gear", "gear-disc.omablend", "toothed")
        self.assertEqual(r["score"], 0)

    def test_short_teeth(self):
        self.assertFails("gear", "gear-short-teeth.omablend", "tips")

    def test_thin_gear(self):
        self.assertFails("gear", "gear-thin.omablend", "body")


class UnchangedByHand(unittest.TestCase):
    """The comparison with the start scene on hand-made describe output: order and names don't matter."""

    def ctx(self, start, now, checks):
        task = {"checks": checks, "start": {"file": "-", "as": "-"}, "_dir": "-"}
        ctx = score.Context(task, None)
        ctx.desc = lambda frame: now
        ctx.start = lambda frame: start
        return ctx

    def desc(self, boxes, lights=()):
        objs = []
        for i, (name, lo, hi) in enumerate(boxes):
            objs.append({"index": i, "name": name, "kind": "cube", "visible": True,
                         "parts": [{"min": lo, "max": hi, "size": [b - a for a, b in zip(lo, hi)],
                                    "center": [(a + b) / 2 for a, b in zip(lo, hi)]}]})
        return {"ok": True, "objects": objs, "lights": list(lights), "camera": None}

    def test_reordered_and_renamed_is_unchanged(self):
        boxes = [("A", [0, 0, 0], [1, 1, 1]), ("B", [2, 0, 0], [3, 1, 1]), ("C", [4, 0, 0], [5, 2, 1])]
        start = self.desc(boxes)
        now = self.desc([("x", *boxes[2][1:]), ("y", *boxes[0][1:]), ("z", *boxes[1][1:])])
        factor, said = score.check_unchanged({"penalty": 3}, self.ctx(start, now, []), None)
        self.assertEqual(factor, 1.0, said)

    def test_moved_and_added_count_once_each(self):
        boxes = [("A%d" % i, [i * 2, 0, 0], [i * 2 + 1, 1, 1]) for i in range(10)]
        start = self.desc(boxes)
        moved = list(boxes)
        moved[3] = ("A3", [6, 0, 5], [7, 1, 6])
        factor, said = score.check_unchanged({"penalty": 3}, self.ctx(start, self.desc(moved), []), None)
        self.assertAlmostEqual(factor, 0.7, places=6, msg=said)
        self.assertIn("1 is moved", said)
        added = boxes + [("New", [0, 3, 0], [1, 4, 1])]
        factor, said = score.check_unchanged({"penalty": 3}, self.ctx(start, self.desc(added), []), None)
        self.assertAlmostEqual(factor, 0.7, places=6, msg=said)
        self.assertIn("1 was added", said)

    def test_subject_is_not_judged_as_unchanged(self):
        boxes = [("A", [0, 0, 0], [1, 1, 1]), ("B", [2, 0.5, 0], [3, 1.5, 1])]
        start = self.desc(boxes)
        now = self.desc([boxes[0], ("B", [2, 0, 0], [3, 1, 1])])
        checks = [{"id": "b", "type": "moved", "subject": [1], "offset": {"y": [-1, 0]}, "onFloor": True}]
        ctx = self.ctx(start, now, checks)
        ok, said = score.check_moved(checks[0], ctx, None)
        self.assertTrue(ok, said)
        factor, said = score.check_unchanged({}, ctx, None)
        self.assertEqual(factor, 1.0, said)

    def test_lights_are_things(self):
        start = self.desc([], [{"index": 0, "kind": "spot", "position": [0, 3, 0], "direction": [0, -1, 0], "strength": 10}])
        now = self.desc([], [{"index": 0, "kind": "spot", "position": [0, 3, 0], "direction": [0, 1, 0], "strength": 10}])
        factor, said = score.check_unchanged({"penalty": 1}, self.ctx(start, now, []), None)
        self.assertEqual(factor, 0.0, said)


@unittest.skipUnless(os.path.exists(OMABLEND), "needs the omablend binary")
class PromptCopiesTheStart(unittest.TestCase):
    def test_start_scene_copied_under_its_name(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = os.path.join(tmp, "run")
            r = subprocess.run([sys.executable, os.path.join(BENCH, "prompt.py"), "room-repair", "baseline", work,
                                "--omablend", OMABLEND], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertIn("`room.omablend`", r.stdout)
            with open(os.path.join(work, "room.omablend")) as a, \
                    open(os.path.join(BENCH, "tasks", "room-repair", "start.omablend")) as b:
                self.assertEqual(a.read(), b.read())

    def test_task_from_nothing_gets_no_scene(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = os.path.join(tmp, "run")
            r = subprocess.run([sys.executable, os.path.join(BENCH, "prompt.py"), "table", "baseline", work,
                                "--omablend", OMABLEND], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(sorted(os.listdir(work)), ["omablend-guide.md"])


@unittest.skipUnless(os.path.exists(OMABLEND), "needs the omablend binary")
class StartScenesAreClean(unittest.TestCase):
    """The start scenes hold exactly the mistakes the tasks plant: the clean rooms have no overlaps."""

    def test_only_planted_overlaps(self):
        expect = {"room-repair": 4, "move-table": 0, "chairs-taller": 0, "cart-delay": 0}
        for t, n in expect.items():
            with self.subTest(task=t):
                out = subprocess.run([OMABLEND, "describe", os.path.join(BENCH, "tasks", t, "start.omablend"), "--json"],
                                     capture_output=True, text=True)
                data = json.loads(out.stdout)
                self.assertEqual(len(data["relations"]["overlaps"]), n, data["relations"]["overlaps"])


if __name__ == "__main__":
    unittest.main()
