"""The scorer's own tests: python3 -m unittest discover -s bench/tests

Most read describe-shaped JSON from bench/tests/fixtures and need nothing
built. ReferenceTests scores every task's reference.omablend through the
stand-in for describe, so it needs the omablend binary (OMABLEND, or
build/omablend); it fails rather than skips without one.
"""

import io
import json
import os
import subprocess
import sys
import tempfile
import unittest

TESTS = os.path.dirname(os.path.abspath(__file__))
BENCH = os.path.dirname(TESTS)
sys.path.insert(0, BENCH)
import score  # noqa: E402

FIXTURES = os.path.join(TESTS, "fixtures")
TASKS = sorted(d for d in os.listdir(os.path.join(BENCH, "tasks"))
               if os.path.exists(os.path.join(BENCH, "tasks", d, "checks.json"))
               and score.load_task(d).get("tier") != "graded")  # those are test_arms.py's


def run(task_id, fixture):
    path = fixture if os.path.isabs(fixture) else os.path.join(FIXTURES, fixture)
    return score.score(score.load_task(task_id), score.Describer("scene.omablend", saved=path))


def failed(result):
    return {c["id"]: c["measured"] for c in result["checks"] if not c["passed"]}


def describe_of(objects, **extra):
    """A hand-made describe output holding these objects (each: kind, parts, and optional fields)."""
    out = []
    for i, o in enumerate(objects):
        parts = []
        for lo, hi in o.get("parts", []):
            parts.append({"min": lo, "max": hi, "size": [b - a for a, b in zip(lo, hi)],
                          "center": [(a + b) / 2 for a, b in zip(lo, hi)]})
        out.append(dict({"index": i, "name": o.get("name", "Object"), "kind": o.get("kind", "cube"), "visible": True,
                         "position": [0, 0, 0], "rotation": [0, 0, 0], "scale": [1, 1, 1], "parts": parts},
                        **{k: v for k, v in o.items() if k not in ("parts",)}))
    data = {"ok": True, "file": "/hand/made.omablend", "frame": 1, "objects": out, "camera": None, "lights": [],
            "animation": {"first": 1, "last": 120, "fps": 24, "animatedObjects": 0}}
    data.update(extra)
    return data


def run_desc(task_id, data):
    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, "describe.json")
        with open(path, "w") as f:
            json.dump(data, f)
        return run(task_id, path)


class BothFormsScoreFull(unittest.TestCase):
    """A correct scene scores 100 however it was built."""

    def test_table_separate_objects(self):
        self.assertEqual(run("table", "table-separate.json")["score"], 100)

    def test_table_one_leg_two_arrays(self):
        data = json.load(open(os.path.join(FIXTURES, "table-arrayed.json")))
        legs = [o for o in data["objects"] if len(o["parts"]) == 4]
        self.assertEqual(len(legs), 1, "the fixture should hold one object with four parts")
        self.assertEqual(run("table", "table-arrayed.json")["score"], 100)

    def test_dining_separate_and_arrayed(self):
        self.assertEqual(run("dining-set", "dining-separate.json")["score"], 100)
        self.assertEqual(run("dining-set", "dining-arrayed.json")["score"], 100)

    def test_staircase_stacked_slabs(self):
        # Each step built as a column of slabs by an array modifier, not one block.
        self.assertEqual(run("staircase", "staircase-stacked.json")["score"], 100)

    def test_snowman_subdivided_cubes(self):
        # Balls made from cubes rounded by subdivision instead of spheres.
        self.assertEqual(run("snowman", "snowman-subdivided.json")["score"], 100)

    def test_contract_shape_typed_by_hand(self):
        # Exactly the shape src/agentcommands.h promises, typed out with every per-object relation and a
        # hidden object, which must not count: what the scorer doesn't read does no harm.
        self.assertEqual(run("table", "table-contract-shape.json")["score"], 100)

    def test_hand_made_table(self):
        legs = [([x - 0.05, 0, z - 0.05], [x + 0.05, 0.92, z + 0.05]) for x in (1.1, -1.1) for z in (0.6, -0.6)]
        data = describe_of([{"name": "Top", "parts": [([-1.2, 0.92, -0.7], [1.2, 1.0, 0.7])]},
                            {"name": "Legs", "parts": legs},
                            {"name": "Floor", "kind": "plane", "parts": [([-4, 0, -4], [4, 0, 4])]}])
        self.assertEqual(run_desc("table", data)["score"], 100)


class MistakesAreCaught(unittest.TestCase):
    """Each wrong scene loses points on the check that names its mistake, with the numbers."""

    def assertFails(self, task_id, fixture, check_id, *phrases):
        result = run(task_id, fixture)
        self.assertLess(result["score"], 100)
        bad = failed(result)
        self.assertIn(check_id, bad, "expected %s to fail; failures: %s" % (check_id, bad))
        for phrase in phrases:
            self.assertIn(phrase, bad[check_id])
        return result

    def test_leg_floating(self):
        self.assertFails("table", "table-leg-floating.json", "legs-count", "found 3 parts")
        self.assertFails("table", "table-leg-floating.json", "legs-place", "nothing at (1.1, 0.46, 0.6)")

    def test_wrong_top(self):
        self.assertFails("table", "table-wrong-top.json", "top-count", "found 0 parts")

    def test_legs_in_wrong_place(self):
        self.assertFails("table", "table-legs-outside.json", "legs-place", "4 of 4 expected centres")

    def test_top_floating(self):
        self.assertFails("table", "table-top-floating.json", "top-on-legs", "its bottom is at y=1.02")
        self.assertFails("table", "table-top-floating.json", "grounded", "1 part floats")

    def test_top_sunk_into_legs(self):
        self.assertFails("table", "table-top-sunk.json", "no-overlap", "go 0.06 into each other")

    def test_table_hidden_in_a_crate(self):
        self.assertFails("table", "table-in-a-box.json", "clutter", "'Crate'")

    def test_missing_chair(self):
        result = self.assertFails("dining-set", "dining-missing-chair.json", "seats-count", "found 3 parts")
        self.assertIn("seats", failed(result))
        self.assertLess(result["score"], 60)

    def test_chair_facing_away(self):
        self.assertFails("dining-set", "dining-chair-backwards.json", "backs", "nothing at (0, 0.8, 1.325)")

    def test_chair_pushed_into_table(self):
        self.assertFails("dining-set", "dining-chair-in-table.json", "seats", "nothing at (1.6, 0.475, 0)")

    def test_camera_missing_subject(self):
        self.assertFails("product-shot", "product-missed.json", "framed", "reaches out of the camera's view")

    def test_camera_too_far(self):
        self.assertFails("product-shot", "product-too-far.json", "framed", "wanted at least 33%")

    def test_two_lights(self):
        self.assertFails("product-shot", "product-two-lights.json", "lights", "2 visible lights")

    def test_snowman_of_boxes(self):
        self.assertFails("snowman", "snowman-cubes.json", "round", "found 0 parts")

    def test_flat_roof(self):
        self.assertFails("house", "house-flat-roof.json", "pitched", "not a plain box")

    def test_door_same_colour(self):
        self.assertFails("house", "house-door-same-colour.json", "door-colour", "#e8dcc4")

    def test_cube_for_a_ball(self):
        cube = describe_of([{"name": "Floor", "kind": "plane", "parts": [([-5, 0, -2.5], [5, 0, 2.5])]},
                            {"name": "Ball", "kind": "cube", "parts": [([-3.25, 2.0, -0.25], [-2.75, 2.5, 0.25])]}],
                           animation={"first": 1, "last": 48, "fps": 24, "animatedObjects": 1})
        result = run_desc("bouncing-ball", cube)
        self.assertIn("found 0 parts", failed(result)["ball-round"])
        sphere = json.loads(json.dumps(cube))
        sphere["objects"][1]["kind"] = "sphere"
        self.assertNotIn("ball-round", failed(run_desc("bouncing-ball", sphere)))

    def test_camera_aspect_from_the_task(self):
        # Describe promises no render size; the task's own (1920 x 1080) is used.
        data = json.load(open(os.path.join(FIXTURES, "product-too-far.json")))
        self.assertNotIn("render", data)
        self.assertIn("wanted at least 33%", failed(run("product-shot", "product-too-far.json"))["framed"])

    def test_floating_treads(self):
        self.assertFails("staircase", "staircase-floating-treads.json", "solid", "is not filled")
        self.assertFails("staircase", "staircase-floating-treads.json", "grounded", "10 parts float")

    def test_ball_never_touches(self):
        result = self.assertFails("bouncing-ball", "bounce-never-touches", "touch-12", "frame 12", "min.y is 0.1")
        self.assertIn("touch-36", failed(result))

    def test_half_orbit(self):
        self.assertFails("turntable", "turntable-half", "orbit", "went 180° round")

    def test_camera_not_aimed(self):
        self.assertFails("turntable", "turntable-no-aim", "in-view", "reaches out of the camera's view")


class NothingScoresForFree(unittest.TestCase):
    """An empty or near-empty scene scores close to nothing on every task: no check passes vacuously."""

    def test_empty_scene(self):
        for task_id in TASKS:
            with self.subTest(task=task_id):
                self.assertLessEqual(run_desc(task_id, describe_of([]))["score"], 25)

    def test_floor_only(self):
        data = describe_of([{"name": "Floor", "kind": "plane", "parts": [([-5, 0, -5], [5, 0, 5])]}])
        for task_id in TASKS:
            with self.subTest(task=task_id):
                self.assertLessEqual(run_desc(task_id, data)["score"], 35)

    def test_other_tasks_answers(self):
        # A correct table is a poor answer to every other task.
        for task_id in TASKS:
            if task_id in ("table",):
                continue
            with self.subTest(task=task_id):
                self.assertLess(run(task_id, "table-separate.json")["score"], 60)


class Geometry(unittest.TestCase):
    def test_camera_looking_down_minus_z_sees_the_origin_centred(self):
        x, y = score.project({"position": [0, 0, 5], "rotation": [0, 0, 0], "fieldOfView": 50}, 16 / 9, [0, 0, 0])
        self.assertAlmostEqual(x, 0)
        self.assertAlmostEqual(y, 0)

    def test_camera_turned_about_y_looks_sideways(self):
        # Yaw 90 turns local -Z to world -X: a camera at +X with yaw 90 looks back at the origin.
        cam = {"position": [5, 0, 0], "rotation": [0, 90, 0], "fieldOfView": 50}
        self.assertAlmostEqual(score.project(cam, 1, [0, 0, 0])[0], 0)
        self.assertIsNone(score.project(cam, 1, [10, 0, 0]))

    def test_pitch_down_puts_ground_in_middle(self):
        cam = {"position": [0, 5, 5], "rotation": [-45, 0, 0], "fieldOfView": 50}
        x, y = score.project(cam, 1, [0, 0, 0])
        self.assertAlmostEqual(y, 0, places=6)

    def test_quarter_turn_layout(self):
        # The bookshelf reference faces +X; the checks are written for one facing +Z.
        data = describe_of([{"parts": [([-0.15, 0, 0.46], [0.15, 1.8, 0.5]), ([-0.15, 0, -0.5], [0.15, 1.8, -0.46])]}])
        ctx = score.Context({"selectors": {"s": {"size": [0.04, 1.8, 0.3], "swapXZ": True}}}, None)
        ctx.desc = lambda frame: data
        ok, said = score.check_points({"select": "s", "points": [[-0.48, 0.9, 0], [0.48, 0.9, 0]], "rotateY": "quarter"}, ctx, None)
        self.assertTrue(ok, said)
        self.assertIn("turned 90", said)
        ok, _ = score.check_points({"select": "s", "points": [[-0.48, 0.9, 0], [0.48, 0.9, 0]]}, ctx, None)
        self.assertFalse(ok)


class CommandLine(unittest.TestCase):
    def cli(self, *args):
        return subprocess.run([sys.executable, os.path.join(BENCH, "score.py"), *args], capture_output=True, text=True)

    def test_prints_checks_and_score(self):
        r = self.cli("table", "x.omablend", "--describe-json", os.path.join(FIXTURES, "table-leg-floating.json"))
        self.assertEqual(r.returncode, 0)
        self.assertIn("FAIL [2] Exactly four legs", r.stdout)
        self.assertIn("score 58.8 / 100", r.stdout)

    def test_unreadable_scene_scores_zero_and_says_why(self):
        with tempfile.TemporaryDirectory() as tmp:
            bad = os.path.join(tmp, "bad.json")
            with open(bad, "w") as f:
                f.write('{"ok": false, "error": "line 3: not JSON"}')
            r = self.cli("table", "x.omablend", "--describe-json", bad, "--json")
        self.assertEqual(r.returncode, 1)
        out = json.loads(r.stdout)
        self.assertEqual(out["score"], 0)
        self.assertIn("can't be read", out["error"])

    def test_missing_scene_through_the_binary(self):
        r = self.cli("table", "/no/such/scene.omablend", "--omablend", "/no/such/omablend", "--json")
        self.assertEqual(r.returncode, 1)
        self.assertEqual(json.loads(r.stdout)["score"], 0)

    def test_frame_directory_needs_its_frames(self):
        with tempfile.TemporaryDirectory() as tmp:
            r = self.cli("bouncing-ball", "x.omablend", "--describe-json", tmp, "--json")
        self.assertEqual(json.loads(r.stdout)["score"], 0)

    def test_unknown_task(self):
        r = self.cli("teapot", "x.omablend")
        self.assertEqual(r.returncode, 1)
        self.assertIn("the tasks are", r.stderr)


class Summary(unittest.TestCase):
    def test_table_per_surface(self):
        rows = [{"surface": "baseline", "task": "table", "score": 50, "seconds": 300, "toolCalls": 20, "loads": True},
                {"surface": "baseline", "task": "table", "score": 70, "seconds": 100, "toolCalls": 10, "loads": True},
                {"surface": "tools", "task": "table", "score": 100, "seconds": 60, "toolCalls": 5, "loads": True,
                 "outputTokens": 900}]
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "r.jsonl")
            with open(path, "w") as f:
                f.write("\n".join(json.dumps(r) for r in rows) + "\n")
            r = subprocess.run([sys.executable, os.path.join(BENCH, "summarise.py"), path, "--json"],
                               capture_output=True, text=True)
        out = json.loads(r.stdout)
        self.assertEqual(out["surfaces"]["baseline"]["meanScore"], 60)
        self.assertEqual(out["surfaces"]["baseline"]["medianSeconds"], 200)
        self.assertEqual(out["surfaces"]["tools"]["medianOutputTokens"], 900)
        self.assertEqual(out["tasks"]["table / tools"]["runs"], 1)
        # A line without a tier takes it from the task.
        self.assertEqual(out["tasks"]["table / tools"]["tier"], "easy")
        self.assertEqual(out["tiers"]["easy / baseline"]["runs"], 2)

    def test_tiers_apart(self):
        rows = [{"surface": "baseline", "task": "table", "score": 100, "seconds": 30, "toolCalls": 4, "loads": True},
                {"surface": "baseline", "task": "mug", "tier": "hard", "score": 40, "seconds": 600, "toolCalls": 50,
                 "loads": True}]
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "r.jsonl")
            with open(path, "w") as f:
                f.write("\n".join(json.dumps(r) for r in rows) + "\n")
            text = subprocess.run([sys.executable, os.path.join(BENCH, "summarise.py"), path],
                                  capture_output=True, text=True).stdout
        self.assertIn("hard / baseline", text)
        self.assertIn("mug / baseline [hard]", text)
        self.assertIn("table / baseline [easy]", text)


class ReferenceTests(unittest.TestCase):
    """Every easy task's reference scene loads with `omablend check` and scores 100 through the stand-in.
    (The hard tasks' references are scored through describe itself, in test_hard.py: the stand-in does
    not carry children with an animated parent.)"""

    def test_references(self):
        omablend = os.environ.get("OMABLEND", score.DEFAULT_OMABLEND)
        self.assertTrue(os.path.exists(omablend), "needs the omablend binary at %s (set OMABLEND)" % omablend)
        for task_id in [t for t in TASKS if score.load_task(t).get("tier") == "easy" and "start" not in score.load_task(t)]:
            with self.subTest(task=task_id):
                path = os.path.join(BENCH, "tasks", task_id, "reference.omablend")
                result = score.score(score.load_task(task_id), score.Describer(path, omablend, standin=True))
                self.assertEqual(result["score"], 100, failed(result) or result.get("error"))


if __name__ == "__main__":
    unittest.main()
