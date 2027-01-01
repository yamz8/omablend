"""The furry ball's judge, on fur grown here as asked and with something wrong. No Blender needed."""

import importlib.util
import math
import os
import random
import sys
import unittest

BENCH = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, BENCH)
spec = importlib.util.spec_from_file_location("fur_measure", os.path.join(BENCH, "tasks", "furry-ball", "measure.py"))
M = importlib.util.module_from_spec(spec)
spec.loader.exec_module(M)
CHECKS = ("enough", "rooted", "upper_half", "even", "lengths", "combed", "clear")


class Fur:
    def __init__(self, count=12000, low=0.0, way=(1, 0, 0), stands=0.4, length=0.15, gap=0.0, bare=False):
        chance, self.memory, some = random.Random(2), {}, []
        for i in range(3000):
            up, turn = low + (1 - low) * (i + 0.5) / 3000, i * 2.399963229728653
            out = math.sqrt(1 - up * up)
            n = [out * math.cos(turn), up, out * math.sin(turn)]
            if bare and n[2] > 0.2:
                continue
            at, line, step = [(0.5 + gap) * c for c in n], [], length * chance.uniform(0.7, 1.3) / 6
            for _ in range(7):
                line.append([at[0], at[1] + 1, at[2]])
                n = [c / M.size(at) for c in at]
                dot = sum(a * b for a, b in zip(way, n))
                along = [w - dot * c for w, c in zip(way, n)]
                go = [a / max(1e-9, M.size(along)) + stands * c for a, c in zip(along, n)]
                at = [a + step * g / M.size(go) for a, g in zip(at, go)]
            some.append(line)
        self.memory["hair"] = (count if some else 0, some)

    def once(self, key, make):
        return self.memory[key]


class FurryBall(unittest.TestCase):
    def only(self, wrong, **change):
        """The one check named loses at least half its credit, and the others nothing."""
        for name in CHECKS:
            credit = getattr(M, name)(Fur(**change))[0]
            (self.assertLess if name == wrong else self.assertGreater)(credit, 0.55 if name == wrong else 0.95, name)

    def test_as_asked(self):
        self.only(None)

    def test_too_few(self):
        self.only("enough", count=800)

    def test_floating(self):
        self.only("rooted", gap=0.04)

    def test_all_over(self):
        self.only("upper_half", low=-0.6)

    def test_half_bare(self):
        self.only("even", bare=True)

    def test_too_long(self):
        self.only("lengths", length=0.26)

    def test_combed_the_other_way(self):
        self.only("combed", way=(-1, 0, 0))

    def test_standing_on_end(self):
        self.assertLess(M.combed(Fur(stands=6))[0], 0.7)

    def test_into_the_ball(self):
        self.assertLess(M.clear(Fur(stands=-0.6))[0], 0.1)

    def test_no_hair(self):
        bald = Fur()
        bald.memory["hair"] = (0, [])
        for name in CHECKS:
            self.assertEqual(getattr(M, name)(bald)[0], 0, name)


if __name__ == "__main__":
    unittest.main()
