"""Synthetic observer transcripts, no title or compiler required."""
# SPDX-License-Identifier: GPL-3.0-or-later
from hashlib import sha256
from pathlib import Path
import sys
import unittest
from types import SimpleNamespace
from unittest.mock import patch
import struct

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import special_routes as route

SCRIPT = "1111111111111111"
IDS = [0, route.crc("speciallwstart"), route.crc("speciallwloop"),
       route.crc("speciallwstart"), route.crc("speciallwloop")]
FAMILIES = {"speciallw": {"speciallwstart": "duplicate_motion", "speciallwloop": "duplicate_motion"}}


def transcript(count):
    mode = "squat" if count == 39 else "movement"
    lines = [f"route {SCRIPT} {mode} 1 2"]

    def emit(phase, j, k):
        body = [0, 1, 1] + [0]*27 + [1, 2, 2] + [0]*27
        if j == 25 and k >= 0:
            body[33:35] = [4, 3 if k < 3 else 4]
        return " ".join([f"obs {phase} {j} {k} 1", *(["A"*16]*4), *(f"{v:08X}" for v in body)])

    for j in range(count):
        lines.append(f"trial {j} {route.TRIALS[j]}")
        lines.extend(emit(0, j, k) for k in range(-1, 18))
    for j in reversed(range(count)):
        first = 7 if 26 <= j <= 33 or j in (39, 40) else 0
        lines.extend(emit(2, j, k) for k in range(first, first+7))
    return lines + [f"done {count} 18 {count*7} {count-1}"]


def parse(lines, script=SCRIPT, kinds=(1, 2), digest=None):
    data = "\n".join(lines).encode()
    return route.read_capture(data, digest or sha256(data).hexdigest(), script, kinds)


class TestMotionSelection(unittest.TestCase):
    def test_review_one_capture(self):
        args = SimpleNamespace(game="g", update="u", reference=Path("ref"), actors=("other", "pilot"),
                               seat=2, capture=Path("trial"), pads=Path("pads"))
        pads = ["s4 input script 1", "0 1 gamepad none 0 0 0 0 0 0", "0 2 pro none 0 0 0 0 0 0"]
        data = "\n".join(transcript(42)).replace(SCRIPT, route.script_id(pads)).encode()
        args.sha256 = sha256(data).hexdigest()
        reports = {args.pads: "\n".join(pads).encode(), args.capture: data,
                   args.reference / "reports/source-zss-attributes.json": b"{}"}
        body = "fighter/pilot/script/animcmd/body/"
        parts = {body + "motion.mtable": struct.pack(">5I", *IDS),
                 "param/fighter/fighter_param_vl_pilot.bin": b"\xff\xff"+bytes(6)+b"\x20"+struct.pack(">I", 5)+b"\x02\0"*30,
                 "param/fighter/fighter_param.bin": b"attributes",
                 "fighter/pilot/motion/body/main.pac": b"animations", body+"game.bin": b"script"}
        dump = SimpleNamespace(files={p: (0, len(b), len(b), 0) for p, b in parts.items()}, read=parts.__getitem__)
        names = {f"fitpilotbodymaind03{n}.omo".encode(): [True] for n in FAMILIES["speciallw"]}
        with (patch.object(route.roster, "Dump", return_value=dump),
              patch.object(route.roster.outfits, "NAMES", {"other": "P1", "pilot": "P2"}),
              patch.object(route.hero_moves.bindings, "read", side_effect=lambda path, limit: reports[path]),
              patch.object(route.hero_moves, "landing_rows", return_value={"P1": (1, []), "P2": (2, [])}),
              patch.object(route.special, "animation_names", return_value=names),
              patch.object(route.special, "scripts", return_value={IDS[1]: struct.pack(">II", 1, route.hero_moves.END)})):
            report = route.local(args)
            self.assertEqual(report["selected_rows"], {"repeated_script": 1, "repeated_motion_only": 1})
            self.assertEqual((report["matched_ticks"], report["corrected_rows"]), (7, 294))
            self.assertFalse(report["gameplay_accepted"])
            args.actors = tuple(reversed(args.actors))
            with self.assertRaises(ValueError):
                route.local(args)

    def test_second_row_not_the_first(self):
        for count in (39, 42):
            rows = parse(transcript(count))
            seen = route.selected(rows, 1, IDS, FAMILIES, {IDS[1]})
            self.assertEqual([row[1] for row in seen], list(range(7)))
            self.assertEqual([row[4:] for row in seen], [(3, (1, 3), True)]*3 + [(4, (2, 4), False)]*4)
            self.assertEqual(route.selected(rows, 0, IDS, FAMILIES, {IDS[1]}), [])

    def test_unmatched_direction_and_control(self):
        rows = parse(transcript(42))
        other = route.crc("specialhi")
        self.assertEqual(route.selected(rows, 1, [0, 1, 2, other, other],
                                        {"specialhi": {"specialhi": "duplicate_motion"}}, {other}), [])
        rows[0, 1][38] = "00000001"
        with self.assertRaises(ValueError):
            route.selected(rows, 1, IDS, FAMILIES, {IDS[1]})

    def test_reject_wrong_family_state_suffix_or_index(self):
        rows = parse(transcript(42))
        for bad in ({"speciallw": {"speciallwstart": "linked"}}, {"speciallw": {"speciallw_c2": "no_motion"}},
                    {"specialn": {"specialairn": "no_motion"}}):
            with self.assertRaises(ValueError):
                route.selected(rows, 1, IDS, bad, {IDS[1]})
        with self.assertRaises(ValueError):
            route.selected(rows, 1, IDS[:-1], {"speciallw": {"speciallwstart": "duplicate_motion"}}, {IDS[1]})

    def test_reject_unpinned_misrouted_or_partial(self):
        lines = transcript(42)
        for kwargs in (dict(digest="0"*64), dict(script="B"*16), dict(kinds=(2, 1))):
            with self.assertRaises(ValueError):
                parse(lines, **kwargs)
        for damaged in (lines[:-1], lines + ["extra"], lines[:5]+lines[6:]):
            with self.assertRaises(ValueError):
                parse(damaged)

    def test_reject_mutated_observations_with_fresh_digests(self):
        lines = transcript(39)
        for prefix, index, value in (("obs 0 25 -1 ", 5, "B"*16), ("obs 0 25 0 ", 40, "00000001"),
                                     ("obs 0 2 13 ", 44, "7FC00000"), ("obs 2 25 6 ", 43, "00000002"),
                                     ("obs 2 7 2 ", 8, "C"*16)):
            bad = lines.copy()
            at = next(i for i, line in enumerate(lines) if line.startswith(prefix))
            row = lines[at].split()
            row[index] = value
            bad[at] = " ".join(row)
            with self.assertRaises(ValueError):
                parse(bad)


if __name__ == "__main__":
    unittest.main()
