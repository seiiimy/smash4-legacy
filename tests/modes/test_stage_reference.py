"""Check static stage reference coverage with synthetic LVDs and no native worker."""
# SPDX-License-Identifier: GPL-3.0-or-later
from collections import Counter
from copy import deepcopy
from pathlib import Path
import sys
import unittest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import stage_contract as contract
sys.path.insert(0, str(HERE.parent / "presentation"))
import test_dump as fixture
from dump import Invalid


def layouts():
    def zone(width):
        return b"\2" + fixture.base("Z") + b"\1" + fixture.f(-width, width, 190, -110)
    data = fixture.lvd().replace(fixture.many([zone(160)]), fixture.many([zone(160), zone(132)]))
    files = {fixture.MAIN: data}
    source = contract.level.read(data, "fixture")
    parts = contract.stages.geometry(files, files.__getitem__, "fixture")
    return source, parts


class StageReference(unittest.TestCase):
    def test_multi_camera(self):
        one, parts = layouts()
        counts = Counter()
        contract.expected(one, counts)
        contract.reference([one], parts)
        self.assertEqual((counts["camera_sides"], counts["blast_sides"], counts["sides"]), (8, 4, 4))

    def test_supplemental(self):
        one, _ = layouts()
        supplemental = {"collisions": [], "camera": [], "blast": one["blast"]}
        counts = Counter()
        contract.expected(supplemental, counts)
        self.assertEqual(counts, Counter(supplemental=1, blast_sides=4))

    def test_boundary_rejections(self):
        for family in ("camera", "blast"):
            for box in ([], [(1,)], [(0, 0, 0, 0)], [(0, 0x7f800000, 1, 0)]):
                with self.subTest(family=family, box=box), self.assertRaises(Invalid):
                    source, _ = layouts()
                    source[family] = box
                    contract.expected(source, Counter())

    def test_raw_identity(self):
        one, parts = layouts()
        for part, name in (("camera", "0 1 right"), ("blast", "0 0 top"),
                           ("collision", "0 camera 1 placed 0"), ("collision", "0 blast 0 placed 1"),
                           ("collision", "0 piece 0 placed 1"), ("collision", "0 piece 0 vertices 0 1")):
            changed = deepcopy(parts)
            i = next(i for i, (key, _) in enumerate(changed[part]) if key == name)
            changed[part][i] = name, changed[part][i][1] ^ 0x80000000
            with self.subTest(part=part, field=name), self.assertRaises(Invalid):
                contract.reference([one], changed)

    def test_signed_zero(self):
        one = contract.level.read(fixture.lvd(), "signed zero")
        one["collisions"] = [one["collisions"][0]]
        one["collisions"][0]["vertices"] = [(0, 0), (0x80000000, 0), (0, 0x3f800000),
                                              (0x80000000, 0x80000000), (0x3f800000, 0)]
        counts = Counter()
        contract.expected(one, counts)
        self.assertEqual((counts["edges"], counts["degenerate"], counts["vertical"], counts["slopes"]),
                         (3, 1, 2, 0))

    def test_nonfinite_vertex(self):
        one = contract.level.read(fixture.lvd(), "nonfinite")
        one["collisions"][0]["vertices"][0] = 0, 0x7fc00000
        with self.assertRaises(Invalid):
            contract.expected(one, Counter())


if __name__ == "__main__":
    unittest.main()
