"""The tablecloth's judge: a cloth at rest scores full, and each way of only looking like one loses what it should."""

import copy
import importlib.util
import math
import os
import sys
import unittest

BENCH = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, BENCH)
import grading  # noqa: E402
import neutral  # noqa: E402

TASK = os.path.join(BENCH, "tasks", "tablecloth")


class Given:
    """A scene already in the neutral form."""

    def __init__(self, data):
        self.scene, self.neutral = os.path.join(TASK, "reference.omablend"), neutral.Scene(data)


class Tablecloth(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.data = neutral.read(os.path.join(TASK, "reference.omablend"))

    def judged(self, change=None):
        """Each check's credit once `change` was made to every point of the cloth, in the world."""
        data = copy.deepcopy(self.data)
        thing = next(o for o in data["frames"][str(data["first"])]["objects"] if o["name"] == "Cloth")
        mesh, m = data["meshes"][thing["mesh"]], thing["matrix"]
        points = [[m[r][0] * p[0] + m[r][1] * p[1] + m[r][2] * p[2] + m[r][3] for r in range(3)] for p in mesh["vertices"]]
        mesh["vertices"] = change(points) if change else points
        thing["matrix"] = [[1, 0, 0, 0], [0, 1, 0, 0], [0, 0, 1, 0]]
        work, checks = grading.Work({"_dir": TASK}, Given(data)), self.checks()
        return {name: fn(work)[0] for name, fn in checks.items()}

    @staticmethod
    def checks():
        spec = importlib.util.spec_from_file_location("tablecloth_measure", os.path.join(TASK, "measure.py"))
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        return {n: getattr(module, n) for n in
                ("table", "kept_size", "lies_on_top", "hangs", "folds", "clear", "through_itself", "colours", "tidy")}

    def test_reference(self):
        for name, credit in self.judged().items():
            self.assertGreater(credit, 0.99, name)

    def test_lifted_off_the_table(self):
        got = self.judged(lambda ps: [[x, y + 0.1, z] for x, y, z in ps])
        self.assertLess(got["lies_on_top"], 0.05)

    def test_sunk_into_the_table(self):
        got = self.judged(lambda ps: [[x, y - 0.02, z] for x, y, z in ps])
        self.assertLess(got["clear"], 0.05)

    def test_made_smaller(self):
        got = self.judged(lambda ps: [[x * 0.8, y, z * 0.8] for x, y, z in ps])
        self.assertLess(got["kept_size"], 0.7)
        self.assertLess(got["clear"], 0.5)

    def test_smooth_as_a_bell(self):
        """Pressed to one distance from the middle all round: no folds are left."""
        def bell(ps):
            out = []
            for x, y, z in ps:
                r = math.hypot(x, z)
                k = 0.63 / r if y < 0.74 else 1
                out.append([x * k, y, z * k])
            return out
        self.assertLess(self.judged(bell)["folds"], 0.1)

    def test_stiff_as_a_board(self):
        got = self.judged(lambda ps: [[x * (1 + 0.5 * max(0, 0.75 - y)), 0.752, z * (1 + 0.5 * max(0, 0.75 - y))] for x, y, z in ps])
        self.assertLess(got["hangs"], 0.5)
        self.assertEqual(got["folds"], 0)

    def test_pushed_through_itself(self):
        got = self.judged(lambda ps: [[abs(x) - 0.1 if x < 0 and y < 0.6 else x, y, z] for x, y, z in ps])
        self.assertLess(got["through_itself"], 0.5)


if __name__ == "__main__":
    unittest.main()
