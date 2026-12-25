"""Both arms through one scorer: python3 -m unittest discover -s bench/tests

The same scene written for either program should score the same, right or wrong, and the graded tasks'
deliberate mistakes should lose what they are about and nothing else. What needs Blender is skipped
without one. Scoring every variant on both arms takes minutes, so that runs only with BENCH_FULL=1.
"""

import json
import math
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

TESTS = os.path.dirname(os.path.abspath(__file__))
BENCH = os.path.dirname(TESTS)
sys.path[:0] = [BENCH, os.path.join(BENCH, "tools")]
import make_graded  # noqa: E402
import model  # noqa: E402
import neutral  # noqa: E402
import prompt  # noqa: E402
import score  # noqa: E402
import transcript  # noqa: E402
import omablend_export  # noqa: E402

BLENDER = shutil.which(os.environ.get("BLENDER", "blender"))
NATIVE = os.path.join(TESTS, "native")
GRADED = sorted(make_graded.WEIGHTS)
STARTS = sorted(t for t in os.listdir(os.path.join(BENCH, "tasks")) if os.path.exists(os.path.join(BENCH, "tasks", t, "start.omablend")))
full = unittest.skipUnless(os.environ.get("BENCH_FULL"), "slow: set BENCH_FULL=1 to score every scene on both arms")
blender = unittest.skipUnless(BLENDER, "needs Blender")


def scored(task_id, path):
    task = score.load_task(task_id)
    return score.score(task, score.reader(task, path))


def credits(result):
    return {c["id"]: c.get("factor", c.get("credit", float(c["passed"]))) for c in result["checks"]}


def ran_in_blender(script, out):
    result = subprocess.run([BLENDER, "--background", "--factory-startup", "--python-exit-code", "3", "--python",
                             os.path.join(NATIVE, script), "--", out], capture_output=True, text=True)
    if result.returncode:
        raise AssertionError(result.stderr[-2000:] + result.stdout[-2000:])


def edited(script, out):
    ops = subprocess.run([sys.executable, os.path.join(NATIVE, script)], capture_output=True, text=True, check=True).stdout
    result = subprocess.run([score.DEFAULT_OMABLEND, "edit", out, "--new", "--ops", "-"], input=ops, capture_output=True, text=True)
    if result.returncode:
        raise AssertionError(result.stderr)


class Folder(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)

    def path(self, name):
        return os.path.join(self._tmp.name, name)


class TaskTexts(unittest.TestCase):
    def test_each_arm_reads_its_own_axes(self):
        text = "[[Y|Z]] up, at <<1, 2, -3>> and <<0, 1, 0>>, save `a.omablend`"
        self.assertEqual(prompt.task_text(text, "omablend"), "Y up, at (1, 2, -3) and (0, 1, 0), save `a.omablend`")
        self.assertEqual(prompt.task_text(text, "blender"), "Z up, at (1, 3, 2) and (0, 0, 1), save `a.blend`")

    def test_no_task_tells_blender_of_the_other_arm(self):
        for t in os.listdir(os.path.join(BENCH, "tasks")):
            with open(os.path.join(BENCH, "tasks", t, "task.md")) as f:
                text = f.read()
            with self.subTest(task=t):
                for arm in ("omablend", "blender"):
                    self.assertNotRegex(prompt.task_text(text, arm), r"\[\[|\]\]|<<|>>")
                there = prompt.task_text(text, "blender")
                self.assertNotRegex(there, r"(?i)omablend|\bY[\s-]up")
                self.assertRegex(there, r"\bZ\s+up")


class Transcripts(Folder):
    def test_a_message_on_several_lines_counts_once(self):
        def reply(at, out, *blocks):
            return {"type": "assistant", "timestamp": "2026-01-01T00:00:%02dZ" % at, "message": {
                "id": "m%d" % (at // 10), "model": "claude-x", "content": list(blocks),
                "usage": {"input_tokens": 5, "cache_creation_input_tokens": 100, "cache_read_input_tokens": 1000, "output_tokens": out}}}
        rows = [{"type": "attachment", "timestamp": "2025-12-31T23:00:00Z"}, reply(0, 1, {"type": "text", "text": "hi"}), reply(1, 40, {"type": "tool_use", "id": "a", "name": "Bash"}, {"type": "tool_use", "id": "b", "name": "Read"}),
                {"type": "user", "timestamp": "2026-01-01T00:00:05Z", "message": {"content": [
                    {"type": "tool_result", "tool_use_id": "a", "is_error": True}, {"type": "tool_result", "tool_use_id": "b"}]}},
                reply(10, 7, {"type": "tool_use", "id": "c", "name": "SubagentHandback"})]
        with open(self.path("t.jsonl"), "w") as f:
            f.write("\n".join(map(json.dumps, rows)))
        self.assertEqual(transcript.count(self.path("t.jsonl")), {
            "seconds": 10.0, "inputTokens": 10, "cacheWrite": 200, "cacheRead": 2000, "outputTokens": 47,
            "toolCalls": 2, "toolFailures": 1, "models": ["claude-x"]})


class Pieces(unittest.TestCase):
    def test_touching_solids_stay_two_and_a_torn_seam_is_one(self):
        v, f = model.box()
        beside = [[x + 1, y, z] for x, y, z in v]
        self.assertEqual(len(neutral.split(v + beside, f + [[i + 8 for i in face] for face in f])), 2)
        torn = v + [list(v[i]) for i in f[3]]
        self.assertEqual(len(neutral.split(torn, f[:3] + [[8, 9, 10, 11]] + f[4:])), 1)


class OmablendArm(unittest.TestCase):
    def test_references_score_full(self):
        slow = {"stacker", "theatre", "library", "crank", "step-climber"}
        for t in GRADED:
            if t in slow and not os.environ.get("BENCH_FULL"):
                continue
            with self.subTest(task=t):
                r = scored(t, os.path.join(BENCH, "tasks", t, "reference.omablend"))
                self.assertNotIn("error", r)
                # The notes are the one thing no scene file holds.
                lost = {k: v for k, v in credits(r).items() if v < 0.999 and k != "notes"}
                self.assertEqual(lost, {}, r)


class Prompts(Folder):
    def test_pictures_come_along(self):
        for t in GRADED:
            shown = make_graded.PICTURES.get(t, [])
            with self.subTest(task=t):
                with open(os.path.join(BENCH, "tasks", t, "task.md")) as f:
                    text = f.read()
                self.assertEqual(sorted(set(re.findall(r"`([\w-]+\.png)`", text))), sorted(shown))
                if shown:
                    made = subprocess.run([sys.executable, os.path.join(BENCH, "prompt.py"), t, "tools", self.path(t)],
                                          capture_output=True, text=True, env=dict(os.environ, OMABLEND=score.DEFAULT_OMABLEND))
                    self.assertEqual(made.returncode, 0, made.stderr)
                    self.assertLessEqual(set(shown), set(os.listdir(self.path(t))))
                    self.assertFalse({"truth.json", "form.py", "measure.py"} & set(os.listdir(self.path(t))))


class Bending(Folder):
    """Meshes that change their form with the frame."""

    def test_omablend_skins_and_shapes(self):
        edited("bends.py", self.path("a.omablend"))
        # The reader holds every frame against the bounds that describe works out by itself; here it must be close.
        was, omablend_export.AGREE = omablend_export.AGREE, 3e-5
        try:
            s = neutral.Scene(neutral.read(self.path("a.omablend"), range(1, 12)))
        finally:
            omablend_export.AGREE = was
        for name in ("Plain", "Full", "Between", "Shaped"):
            p, q = ([p for p in s.pieces(f) if p.name == name][0] for f in (1, 11))
            self.assertEqual(p.shape.faces, q.shape.faces)
            self.assertTrue(p.shape.closed and q.shape.closed)
            self.assertGreater(max(math.dist(a, b) for a, b in zip(p.points, q.points)), 0.5, name)
        lean = [[p for p in s.pieces(f) if p.name == "Shaped"][0].max[0] for f in (1, 6, 11)]
        for got, want in zip(lean, (6.1, 6.6, 7.1)):
            self.assertAlmostEqual(got, want, 4)

    def test_too_many_points_are_refused(self):
        edited("bends.py", self.path("a.omablend"))
        was, omablend_export.MOST_BENDING = omablend_export.MOST_BENDING, 100
        try:
            with self.assertRaisesRegex(neutral.Unreadable, "too many points"):
                neutral.read(self.path("a.omablend"), range(1, 12))
        finally:
            omablend_export.MOST_BENDING = was

    @blender
    def test_blender_shape_keys_and_bones(self):
        ran_in_blender("bends_blender.py", self.path("a.blend"))
        s = neutral.Scene(neutral.read(self.path("a.blend"), [1, 11]))
        by = {(p.name, f): p for f in (1, 11) for p in s.pieces(f)}
        self.assertAlmostEqual(by["Shaped", 1].max[0], 6.1, 5)
        self.assertAlmostEqual(by["Shaped", 11].max[0], 7.1, 5)
        self.assertAlmostEqual(by["Plain", 1].max[1], 2, 5)
        # The upper half lies level, so the top is at the joint's height and half the post's width.
        self.assertAlmostEqual(by["Plain", 11].size[2], 1.1, 4)
        self.assertEqual(by["Plain", 1].shape.faces, by["Plain", 11].shape.faces)

    @blender
    def test_the_same_bones_in_both(self):
        m = model.Model(1, 5)
        a = m.bone("Low", (0, 0, 0), length=1)
        b = m.bone("High", (0, 1, 0), length=1, keys={
            "position": [(1, [0, 1, 0], "linear"), (5, [0.2, 1.1, 0.3], "linear")],
            "rotation": [(1, [0, 0, 0], "linear"), (5, [40, 25, -60], "linear")]})
        v, f = model.cylinder(0.2, 2, 12)
        i = m.add("Post", ([[x, y + 1, z] for x, y, z in v], f), (0.5, 0, 0), (0, 30, 0))
        m.skin(i, {a: [0.75 if y < 0 else 0.25 for _, y, _ in v], b: [0.25 if y < 0 else 0.75 for _, y, _ in v]})
        found = []
        for ext in (".omablend", ".blend"):
            m.write(self.path("a" + ext))
            found.append(neutral.Scene(neutral.read(self.path("a" + ext), [1, 5])).pieces(5)[0].points)
        self.assertLess(max(math.dist(p, q) for p, q in zip(*found)), 1e-4)

    @blender
    def test_held_bones_are_held_in_both(self):
        m = model.Model(1, 5)
        a = m.bone("Low", (0, 0, 0), length=1, keys={"position": [(1, [0, 0, 0], "constant"), (5, [1, 0, 0], "constant")]})
        v, f = model.box(0.2, 1, 0.2)
        i = m.add("Post", (v, f), (0, 0.5, 0))
        m.skin(i, {a: [1.0] * len(v)})
        for ext in (".omablend", ".blend"):
            m.write(self.path("a" + ext))
            s = neutral.Scene(neutral.read(self.path("a" + ext), [1, 4, 5]))
            self.assertEqual([round(s.pieces(n)[0].center[0], 4) for n in (1, 4, 5)], [0, 0, 1], ext)


@blender
class BlenderReader(Folder):
    def test_reads_what_a_render_shows(self):
        ran_in_blender("zoo_blender.py", self.path("zoo.blend"))
        s = neutral.Scene(neutral.read(self.path("zoo.blend"), [1, 6, 11]))
        by = {}
        for p in s.pieces(1):
            by.setdefault(p.name, []).append(p)
        self.assertEqual(sorted(by), sorted(["plain", "hidden in the viewport only", "eye closed", "in the kit", "parent", "child",
                                             "mirrored", "smoothed", "array off in renders", "tube", "text", "brass", "glass",
                                             "glow", "mover", "shy"]))
        self.assertTrue(all(len(v) == 1 for v in by.values()), {k: len(v) for k, v in by.items()})

        def at(name, center, size):
            for got, want in ((by[name][0].center, center), (by[name][0].size, size)):
                for a, b in zip(got, want):
                    self.assertAlmostEqual(a, b, 4, "%s: %s, wanted %s" % (name, got, want))
        at("plain", (0, 0.5, 0), (1, 1, 1))
        at("in the kit", (0, 1, -3), (0.5, 0.5, 0.5))
        at("child", (3, 1, -4), (0.4, 0.8, 0.4))
        at("mirrored", (6, 0.5, -3), (2, 1, 1))
        at("array off in renders", (3, 0.5, -6), (1, 1, 1))
        at("tube", (6, 1, -6), (0.2, 2, 0.2))
        self.assertAlmostEqual(by["mirrored"][0].volume, 2, 4)
        self.assertLess(by["smoothed"][0].volume, 0.8)
        look = {n: by[n][0].material() for n in ("brass", "glass", "glow")}
        for got, want in zip(look["brass"]["color"], (0xb0 / 255, 0x8d / 255, 0x57 / 255)):
            self.assertAlmostEqual(got, want, 2)
        self.assertEqual((look["brass"]["metallic"], look["glass"]["transmission"]), (1, 1))
        self.assertAlmostEqual(look["glow"]["emission"], 3, 4)
        self.assertEqual([round([p for p in s.pieces(f) if p.name == "mover"][0].center[0], 3) for f in (1, 6, 11)], [0, 2.5, 5])
        self.assertEqual(sum(p.name == "shy" for p in s.pieces(6)), 0)
        c = s.camera(1)
        self.assertEqual([round(v, 4) for v in c["position"] + c["back"]], [0, 2, 10, 0, 0, 1])
        # A portrait picture fits the lens's angle to its height: 2 atan(18 / 18).
        self.assertAlmostEqual(c["fovY"], 90, 3)


@blender
class SameByHand(Folder):
    """Answers made for each program in its own way (tests/native) score the same: full marks."""

    def test_bracket(self):
        edited("bracket.py", self.path("a.omablend"))
        ran_in_blender("bracket_blender.py", self.path("a.blend"))
        for name in ("a.omablend", "a.blend"):
            r = scored("bracket", self.path(name))
            self.assertEqual(r["score"], 100, (name, r))

    @full
    def test_crank(self):
        edited("crank.py", self.path("a.omablend"))
        ran_in_blender("crank_blender.py", self.path("a.blend"))
        for name in ("a.omablend", "a.blend"):
            r = scored("crank", self.path(name))
            self.assertEqual(r["score"], 100, (name, r))


@blender
@full
class BothArms(Folder):
    def assertSame(self, task, a, b):
        ra, rb = scored(task, a), scored(task, b)
        self.assertNotIn("error", ra)
        self.assertNotIn("error", rb)
        ca, cb = credits(ra), credits(rb)
        for k in ca:
            self.assertAlmostEqual(ca[k], cb[k], 2, "%s: %s against %s" % (k, ra, rb))
        return ra

    def test_graded_answers_right_and_wrong(self):
        only = os.environ.get("BENCH_TASKS")  # such as crank,library, while working on them
        for task, (_, wrong) in make_graded.VARIANTS.items():
            if only and task not in only.split(","):
                continue
            for name in ["reference"] + list(wrong):
                with self.subTest(task=task, variant=name):
                    m, paths = make_graded.variant(task, name), []
                    for ext in ("omablend", "blend"):
                        folder = self.path("%s-%s-%s" % (task, name, ext))
                        os.makedirs(folder)
                        paths.append(os.path.join(folder, "answer." + ext))
                        m.write(paths[-1])
                        if task == "alcove":
                            with open(os.path.join(folder, "notes.txt"), "w") as f:
                                f.write(make_graded.NOTES)
                    r = self.assertSame(task, *paths)
                    lost = sorted(k for k, v in credits(r).items() if v < 0.999)
                    self.assertEqual(lost, sorted(wrong[name][1]) if name in wrong else [], r)
                    if name in wrong:
                        self.assertLess(r["score"], 99.5)

    def test_start_files_hold_the_same_scene(self):
        for t in STARTS:
            with self.subTest(task=t):
                base, frames = os.path.join(BENCH, "tasks", t, "start"), [1, 30, 77]
                a, b = (neutral.Scene(neutral.read(base + ext, frames)) for ext in (".omablend", ".blend"))
                for f in frames:
                    pa, pb = (sorted(s.pieces(f), key=lambda p: [round(c, 2) for c in p.center + p.size]) for s in (a, b))
                    self.assertEqual(len(pa), len(pb))
                    left = list(pb)
                    for p in pa:
                        q = min(left, key=lambda q: math.dist(p.center, q.center) + math.dist(p.size, q.size))
                        self.assertLess(math.dist(p.center, q.center) + math.dist(p.size, q.size), 1e-3, p.label())
                        left.remove(q)
                    la, lb = a.lights(f), b.lights(f)
                    self.assertEqual(len(la), len(lb))
                    for x, y in zip(la, lb):
                        self.assertLess(math.dist(x["position"], y["position"]), 1e-3)
                        self.assertAlmostEqual(neutral.watts(x["kind"], x["strength"]), y["strength"], 2)
                        if x["direction"]:
                            self.assertLess(math.dist(x["direction"], y["direction"]), 1e-3)
                    ca, cb = a.camera(f), b.camera(f)
                    self.assertLess(math.dist(ca["position"], cb["position"]) + math.dist(ca["back"], cb["back"]), 1e-3)
                    self.assertAlmostEqual(ca["fovY"], cb["fovY"], 2)

    def test_untouched_starts_score_nothing_much(self):
        for t in ("library", "alcove", "from-a-photo"):
            for ext in (".omablend", ".blend"):
                with self.subTest(task=t, arm=ext):
                    self.assertLess(scored(t, os.path.join(BENCH, "tasks", t, "start" + ext))["score"], 25)

    def test_first_seventeen_references(self):
        for t in sorted(set(os.listdir(os.path.join(BENCH, "tasks"))) - set(GRADED)):
            path = os.path.join(BENCH, "tasks", t, "reference.omablend")
            with self.subTest(task=t):
                try:
                    m = model.from_omablend(path)
                except ValueError as e:
                    self.skipTest(str(e))
                m.write(self.path(t + ".blend"))
                self.assertEqual(scored(t, self.path(t + ".blend"))["score"], 100)


if __name__ == "__main__":
    unittest.main()
