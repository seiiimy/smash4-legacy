# SPDX-License-Identifier: GPL-3.0-or-later
"""Synthetic only. No title, native executable or source tree required."""
from pathlib import Path
import io
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from compare_attachments import Bad, report, trace, stats, difference


def data(changes=(), only=0):
    lines = [f"ATTACHMENTS 1 9095 {only}"]
    for i, (kind, draw, slot, display, surface) in enumerate((
        ("clear", 0, 0, 0, "a"),
        ("draw", 1, 0, 0, "a"),
        ("draw", 1, 2, 0, "b"),
        ("screen", 1, 0, 82, "a"),
        ("copy", 2, 0, 0, "b"),
        ("screen", 2, 0, 86, "b"),
    ), 1):
        digest = ("c" if i in changes else "d") * 64 if only in (0, i) else "-"
        lines.append(f"E {i} {kind} {draw} {slot} 26 37 1920 1088 640 360 4 {display} {surface*64} {digest}")
    return ("\n".join(lines) + "\nEND 6 2 82 86\n").encode("ascii")


def compare(a, b):
    return "\n".join(report(trace(a), trace(b), {"tv": True, "gamepad": False}))


class Synthetic(unittest.TestCase):
    def test_same_draw_group_and_private_report(self):
        msg = compare(data(), data([2, 3, 4, 5]))
        self.assertEqual(msg.count("tv earliest"), 2)
        self.assertIn("event 2 draw, draw count 1, slot 0, surface #1", msg)
        self.assertIn("event 3 draw, draw count 1, slot 2, surface #2", msg)
        self.assertIn("tv sampled BMP RGB different, raw source different", msg)
        self.assertIn("gamepad sampled BMP RGB same, raw source same", msg)
        for secret in ("a"*64, "b"*64, "c"*64, "d"*64, "82", "86"):
            self.assertNotIn(secret, msg)

    def test_first_observation_is_relative_to_screen(self):
        msg = compare(data(), data([5]))
        self.assertIn("tv no differing", msg)
        self.assertIn("gamepad earliest observed unequal target. event 5 copy", msg)
        self.assertNotIn("earliest", compare(data(), data([4])))

    def test_selected(self):
        msg = compare(data(only=2), data([2], 2))
        self.assertNotIn("earliest", msg)
        self.assertIn("Selected event only, raw different", msg)
        self.assertIn("raw source unobserved", msg)
        self.assertRaises(Bad, compare, data(only=2), data())

    def test_unrelated_handle_numbers(self):
        msg = compare(data(), data().replace(b" 82 ", b" 99 "))
        self.assertNotIn("earliest", msg)
        self.assertRaises(Bad, compare, data(), data().replace(b"82 86\n", b"86 82\n"))

    def test_fails_closed(self):
        for old, new in ((b"6 2 82 86", b"6 2 82 82"), (b"6 2 82 86", b"6 2 82 88"),
                         (b"6 2 82 86", b"7 2 82 86"), (b"E 2", b"E 3"),
                         (b"640", b"2000"), (b" 4 0 ", b" 3 0 "),
                         (b"draw 1 2", b"draw 1 0"), (b"draw 1 2", b"draw 0 2"),
                         (b"draw 1 2", b"draw 1 8"), (b"screen 1", b"draw 1"),
                         (b"9095 0", b"9095 2"), (b"d"*64, b"-"), (b"a"*64, b"z"*64),
                         (b"9095 0", b"9097 0"), (b"b"*64, b"a"*64), (b"clear", b"copy")):
            with self.subTest(old=old[:9], new=new[:9]):
                self.assertIn(old, data())
                self.assertRaises(Bad, compare, data(), data().replace(old, new))
        self.assertRaises(Bad, trace, data()[:-1])
        self.assertRaises(Bad, trace, data() + data())
        self.assertRaises(Bad, trace, data(only=7))

    def test_rgb_only(self):
        x = (1, 1, b"\x00\x01\x02\x03")
        self.assertFalse(difference(x, (1, 1, b"\x00\x01\x02\x00")))
        for channel in range(3):
            right = bytearray(x[2])
            right[channel] += 1
            self.assertTrue(difference(x, (1, 1, right)))
        self.assertRaises(Bad, difference, x, (2, 1, x[2] * 2))

    def test_summary(self):
        class Folder:
            def __truediv__(self, other):
                return self
            def open(self, **kwargs):
                return io.StringIO(self.text)
        folder = Folder()
        ok = ("Private attachment readbacks enabled. Exclude this run from timings.\n"
              "DRAWN 5688862 of 5688862 draws, 220575287 streamed vertices, 1.0 s spent drawing\n")
        folder.text = ok
        stats(folder)
        partial = "DRAWN 123 of 123 draws, 900 streamed vertices, 0.1 s spent drawing\n"
        folder.text = partial + ok
        stats(folder)
        folder.text = ok + partial
        self.assertRaises(Bad, stats, folder)
        for bad in ("", ok * 2, ok.replace("220575287", "220575288"),
                    ok + "Attachment diagnostic incomplete. Discard this trace.\n"):
            folder.text = bad
            self.assertRaises(Bad, stats, folder)


if __name__ == "__main__":
    unittest.main()
