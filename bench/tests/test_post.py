"""The weathered post's judge, on sides painted as asked and on ones with something wrong. No Blender needed:
the sides are painted here."""

import importlib.util
import math
import os
import random
import sys
import unittest

BENCH = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, BENCH)
TASK = os.path.join(BENCH, "tasks", "weathered-post")


def judge():
    spec = importlib.util.spec_from_file_location("post_measure", os.path.join(TASK, "measure.py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


M = judge()


class Painted:
    """Four sides painted as asked, each part of which can be left out or spoilt."""

    def __init__(self, moss=True, stains="spots", band=(2.3, 2.5), wear=0.05, rough=0.02):
        self.memory, chance = {}, random.Random(4)
        made = []
        for side in range(4):
            lot = random.Random(7 if stains == "alike" else side)
            dots = [(lot.uniform(-0.4, 0.4), lot.uniform(1.62, 2.08), lot.choice((0.03, 0.045, 0.06, 0.1))) for _ in range(10)]
            rows = []
            for j in range(300):
                h, cut = (j + 0.5) * M.STEP, [wear + rough * math.sin(j / 5 + k + side) + chance.uniform(-rough, rough) / 2 for k in (0, 2)]
                row = []
                for i in range(100):
                    u = (i + 0.5) * M.STEP - 0.5
                    c = tuple(a + (b - a) * min(1, h) for a, b in zip(M.MOSS, M.PLAIN)) if moss else M.PLAIN
                    if 1.6 < h < 2.1 and (stains == "all" or any(math.hypot(u - x, h - y) < r for x, y, r in dots)):
                        c = M.STAIN
                    if band[0] < h < band[1]:
                        c = M.BAND
                    if u + 0.5 < cut[0] or 0.5 - u < cut[1]:
                        c = M.WORN
                    row.append(c)
                rows.append(row)
            made.append(rows)
        self.memory["sides"] = made

    def once(self, key, make):
        if key not in self.memory:
            self.memory[key] = make()
        return self.memory[key]


CHECKS = ("plain", "moss", "stains", "irregular", "band", "worn", "ragged")


def judged(**change):
    work = Painted(**change)
    return {n: getattr(M, n)(work)[0] for n in CHECKS}


class Post(unittest.TestCase):
    def only(self, got, *wrong):
        """Those named lose most of their credit and the others nothing."""
        for name, credit in got.items():
            (self.assertLess if name in wrong else self.assertGreater)(credit, 0.6 if name in wrong else 0.95, name)

    def test_as_asked(self):
        self.only(judged())

    def test_no_moss(self):
        self.only(judged(moss=False), "moss")

    def test_a_belt_for_stains(self):
        self.only(judged(stains="all"), "stains", "irregular")

    def test_the_same_stains_all_round(self):
        got = judged(stains="alike")
        self.assertLess(got["irregular"], 0.7)

    def test_band_too_high(self):
        self.assertLess(judged(band=(2.4, 2.6))["band"], 0.3)

    def test_edges_not_worn(self):
        self.only(judged(wear=-1, rough=0), "worn", "ragged")

    def test_edges_as_ruled(self):
        self.only(judged(rough=0), "ragged")

    def test_worn_too_wide(self):
        self.assertLess(judged(wear=0.3)["worn"], 0.1)


if __name__ == "__main__":
    unittest.main()
