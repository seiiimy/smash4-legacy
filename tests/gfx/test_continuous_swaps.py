"""Synthetic regression cases for the two-match diagnostic."""
# SPDX-License-Identifier: GPL-3.0-or-later
import contextlib
import io
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace

sys.path.insert(0, str(Path(__file__).resolve().parent))
import continuous_swaps as route


class Swaps(unittest.TestCase):
    summary = ["DRAWN 2 of 3 draws,", "APPROXIMATE 1 draws with a fallback",
               "25421 frames in 400.0 s, 25138 pictures asked for"]

    def test_color_difference(self):
        base = (2, 2, bytes(16))
        data = bytearray(16)
        data[3] = 255
        self.assertIsNone(route.color_difference(base, (2, 2, bytes(data))))
        data[9], data[10], data[12] = 1, 5, 2
        self.assertEqual(route.color_difference(base, (2, 2, bytes(data))), ((0, 1), 2, 5))
        with self.assertRaises(ValueError):
            route.color_difference(base, (1, 4, bytes(data)))

    def test_request_shortfall(self):
        screens = {2628: {"swaps": 0}, 23240: {"swaps": 1}, 23241: {"swaps": 0}}
        self.assertIsNone(route.first_unserved({2628: 0, 23240: 1}, screens))
        self.assertEqual(route.first_unserved({23241: 1, 23240: 2}, screens), 23240)
        self.assertEqual(route.first_unserved({2628: 1}, screens), 2628)

    def test_sparse_counter(self):
        guest, draws = route.counters(["DRAWN 0 of 0 draws,", "GUEST_SWAP 2628 9 9",
                                        "GUEST_SWAP 23240 17 18", *self.summary])
        self.assertEqual(draws, (2, 3, 1))
        self.assertEqual(guest.get(2628), 0)
        self.assertEqual(guest.get(23240), 1)
        self.assertIsNone(guest.get(23241))
        self.assertEqual(route.counters(self.summary)[0], {})

    def test_incomplete_or_invalid(self):
        for lines in (self.summary[:-1], ["GUEST_SWAP 2628 1", *self.summary],
                      ["GUEST_SWAP 2628 1 0", *self.summary],
                      ["GUEST_SWAP 2628 1 1"] * 2 + self.summary):
            with self.assertRaises(ValueError):
                route.counters(lines)

    def test_one_complete_run(self):
        broken = ("25421 frames in ", "25421 frames in 3.0 s, 13 pictures asked",
                  "25421 frames in 3.0 s, 4294967296 pictures asked for",
                  "25420 frames in 3.0 s, 13 pictures asked for", self.summary[-1] + " extra")
        for line in broken:
            with self.subTest(line=line), self.assertRaises(ValueError):
                route.counters([*self.summary[:-1], line])
        for extra in (*self.summary, "GUEST_SWAP 2628 1 1"):
            with self.subTest(extra=extra), self.assertRaises(ValueError):
                route.counters([*self.summary, extra])

    def test_real_report_order_and_final_only_frame_log(self):
        lines = ["DRAWN 0 of 0 draws, 0 streamed vertices, 0.0 s spent drawing",
                 "GUEST_SWAP 2628 9 9",
                 "DRAWN 99 of 100 draws, 200 streamed vertices, 3.2 s spent drawing",
                 "APPROXIMATE 1 draws including 1 NV12 movie conversions",
                 "GUEST_SWAP 23240 17 18", "GUEST_SWAP 23241 18 18",
                 "DRAWN 199 of 200 draws, 400 streamed vertices, 5.1 s spent drawing",
                 "APPROXIMATE 2 draws including 1 NV12 movie conversions",
                 "PRESENT not measured: drawn without a graphics card",
                 "", self.summary[-1], "Legacy playback matched"]
        guest, draws = route.counters((line + "\r\n" for line in lines), {route.LAST: ["25138"]})
        self.assertEqual((guest, draws), ({2628: 0, 23240: 1, 23241: 0}, (199, 200, 2)))
        with self.assertRaises(ValueError):
            route.counters(lines, {route.LAST: ["25137"]})

    def test_adjacent_guest_counts(self):
        for before in (3, 102):
            with self.subTest(before=before), self.assertRaises(ValueError):
                route.counters(["GUEST_SWAP 23240 100 101",
                                f"GUEST_SWAP 23241 {before} {before}", *self.summary])
        with self.assertRaises(ValueError):
            route.counters(["GUEST_SWAP 25420 25136 25137", *self.summary])

    def test_guest_overlap(self):
        lines = ["GUEST_SWAP 23240 100 101", *self.summary]
        rows = {23239: ["100"], 23240: ["101"], route.LAST: ["25138"]}
        self.assertEqual(route.counters(lines, rows)[0], {23240: 1})
        for frame in (23239, 23240):
            with self.subTest(frame=frame), self.assertRaises(ValueError):
                route.counters(lines, {**rows, frame: ["102"]})
        self.assertEqual(route.counters(self.summary, rows)[0], {})

    def capture(self, folder):
        folder.mkdir()
        pictures = folder / "pictures"
        pictures.mkdir()
        for name in route.DISPLAYS:
            bmp = bytearray(58)
            struct.pack_into("<2sI4xI4xiiHH", bmp, 0, b"BM", 58, 54, 1, -1, 1, 32)
            (pictures / f"2628-{name}.bmp").write_bytes(bmp)
        log = SimpleNamespace(header=dict.fromkeys(route.SAME_ROUTE, "test"), rows={25420: []})
        return SimpleNamespace(folder=folder, log=log, draws=(2, 2, 0),
                               screens={2628: dict(tv=("old", -1, 0), gamepad=("old", -1, 0), swaps=0)})

    def test_compare_both_displays(self):
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()) as out:
            a, b = (self.capture(Path(tmp) / name) for name in ("a", "b"))
            self.assertTrue(route.compare(a, b))
            b.screens[2628]["tv"] = ("new", 50, 1)
            self.assertFalse(route.compare(a, b))
            self.assertIn("tv first screen row difference: 2628", out.getvalue())
            b.screens = a.screens
            path = b.folder / "pictures/2628-gamepad.bmp"
            path.write_bytes(path.read_bytes()[:-1] + b"\x01")
            self.assertFalse(route.compare(a, b))
            self.assertIn("gamepad differing captures 1/1, first 2628", out.getvalue())
            b.log.header["script"] = "different"
            with self.assertRaises(ValueError):
                route.compare(a, b)


if __name__ == "__main__":
    unittest.main()
