"""Synthetic parser and accounting tests against the public runtime's record formats."""
# SPDX-License-Identifier: GPL-3.0-or-later
import io
import re
import sys
import unittest
from contextlib import redirect_stdout
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import attachment_cost as ph

REPO = HERE.parents[1]


def source(path):
    return (REPO / "runtime" / path).read_text(encoding="utf8")


def template(file, prefix):
    fmt, = re.findall(r'"(' + re.escape(prefix) + r'[^"]*)"', source(file))
    return fmt.replace("\\n", "").replace("%llu", "%d")


DRAW = template("driver/pictures.h", "DRAWN ")
TIME = template("driver/run_watch.h", "TIME from frame ")
PREFIX = template("gfx/vulkan_draw.cpp", r"\nTIME inside our side")
TAIL = template("gfx/vulkan_draw.cpp", ". %.0f commands")
NAMES = re.findall(r'"([^"]+)"', source("gfx/phases.h").split("names[Count] = {", 1)[1].split("};", 1)[0][2:])


def line(swaps, cost, order=NAMES):
    cells = [f"{k} {cost if k == 'surfaces' else .03:.2f}" for k in order]
    return PREFIX % swaps + ", ".join(cells) + " ms" + TAIL.replace("%zu", "%d") % (12, 3, 18, .5)


class Check(unittest.TestCase):
    def setUp(self):
        self.swaps = {f: 1 for f in range(1200)}
        self.swaps[599] = 0
        self.records = [DRAW % (111, 111, 200, 1.), line(599, 1.),
                        DRAW % (230, 230, 350, 2.), line(1199, 2., reversed(NAMES)),
                        TIME % (600, 10., 2., .2, 110, 9)]

    def test_reports(self):
        blocks, machine, totals = ph.parse(self.records, self.swaps, 1199)
        self.assertEqual(machine, {600: (110, 9)})
        self.assertEqual(totals[-1], (230, 350))
        ms, err = ph.diff(blocks, 600, 1199)
        self.assertAlmostEqual(ms["surfaces"], (1199 * 2 - 599) / 600)
        self.assertAlmostEqual(err, 1798 * .005 / 600)

    def test_holds_change_denominator(self):
        self.swaps[599] = 1
        with self.assertRaisesRegex(ValueError, "denominator"):
            ph.parse(self.records, self.swaps, 1199)

    def test_full_schedule(self):
        # Prior to warm-up the card prints a placeholder denominator of 1.
        records = []
        swaps = {i: int(i != 2628) for i in range(2430, 25421)}
        for f in [*range(599, 25420, 600), 25420]:
            n = max(0, f - 2429) - int(f >= 2628)
            records.extend([DRAW % (n, n, n * 3, 0.), line(max(1, n), .17)])
        blocks, _, _ = ph.parse(records, swaps)
        self.assertEqual(len(blocks), 43)
        for a, b in ph.RANGES.values():
            self.assertAlmostEqual(ph.diff(blocks, a, b)[0]["surfaces"], .17)

    def test_bad_reports(self):
        for bad in [self.records[1:], self.records[:3], self.records + [self.records[-1]],
                    [self.records[0], line(599, 2., NAMES[:-1]), *self.records[2:]],
                    [self.records[0], line(599, 2., NAMES + ["surfaces"]), *self.records[2:]],
                    [*self.records[:2], self.records[2].replace("230 of", "229 of"), *self.records[3:]]]:
            with self.assertRaises(ValueError):
                ph.parse(bad, self.swaps, 1199)

    def test_p95_needs_only_19_of_20(self):
        costs = [12.] * 18 + [ph.TICK + 3.0005, ph.TICK + 20.0005]
        self.assertAlmostEqual(ph.need(costs, .95), .15)
        self.assertAlmostEqual(ph.need(costs, 1), 1.15)

    def test_abba(self):
        runs = []
        for t in (2., 1., 1.5, 2.75):
            runs.append(("same", {window: ([15., 10., t + 1, 0.], {"surfaces": t}, .05, .1, .2, 110, 12)
                                   for window in ph.RANGES}))
        with redirect_stdout(io.StringIO()) as out:
            ph.compare(runs)
        self.assertIn("B2-A2 game+driver/draw/surfaces +0.000 -1.250 -1.250", out.getvalue())
        with self.assertRaises(ValueError):
            ph.compare([*runs[:-1], ("bad", {})])


if __name__ == "__main__":
    unittest.main()
