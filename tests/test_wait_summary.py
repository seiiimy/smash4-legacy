# SPDX-License-Identifier: GPL-3.0-or-later
"""Synthetic wait traces. No installed title, game process or device needed."""
import io
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import wait_summary as w


def event(what, frame, now, *, slot=5, first=2, ident=31, start=None, deadline=w.NEVER,
          site="sync.cpp:1", actor=0):
    if start is None:
        start = w.tick(first) + 12
    return (f"WAIT {what} frame={frame} slot={slot} thread={0xAABB0000 + slot*4:08X} key=ADADC0DE "
            f"owner=FFEE0000 actor={actor:08X} lr=ABCDABCD id={ident} first={first} "
            f"start={start} now={now} ticks={now-start} deadline={deadline} site={site}")


def display(f, asked=0, shown=0, queued=0):
    return f"WAIT display frame={f} asked={asked} shown={shown} syncs=1 queued={queued}"


def boundary(f, count):
    return f"WAIT boundary frame={f} now={w.tick(f+1)} hz={w.HZ} waiting={count}"


def trace(rows, frames=6, count=None):
    return "\n".join(["private /secrets/abc123", *rows, "",
                      f"{frames} frames in 0.4 s, 2 pictures asked for",
                      f"WAIT complete frames={frames} rows={len(rows) if count is None else count}", ""])


def read(data, windows="3-4", slot=None, root=None):
    return w.summarize(io.StringIO(data), windows, slot, root)


def fixture():
    opts = dict(slot=7, first=3, ident=40, site="gx2.cpp:2")
    return [
        event("start", 3, w.tick(3)+12, **opts),
        display(3, shown=1), boundary(3, 2),
        event("pending", 3, w.tick(4)),
        event("pending", 3, w.tick(4), **opts),
        event("wake", 4, w.tick(4)+42, actor=0xFFEE0000),
        display(4, asked=1, queued=1), boundary(4, 1),
        event("pending", 4, w.tick(5), **opts),
        event("cancel", 5, w.tick(5)+2, **opts),
    ]


class WaitSummary(unittest.TestCase):
    def test_all_and_scoped(self):
        log = trace(fixture())
        result = read(log)
        self.assertIn("1 of 2 selected frames", result)
        self.assertIn("Frame 3  shown 1", result)
        self.assertIn("began frame 2", result)
        self.assertIn("wake frame 4", result)
        self.assertIn("cancel frame 5", result)
        scoped = read(log, slot=5)
        self.assertNotIn("Slot 7", scoped)
        self.assertIn("by lock owner", scoped)
        self.assertIn("No matching wait", read(log, slot=6))
        for secret in ("AABB", "ADADC0DE", "FFEE", "ABCD", "sync.cpp", "gx2.cpp", "abc123", "id="):
            self.assertNotIn(secret, result)

    def test_caller_requires_wait_at_observed_line(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for d in ("os", "sched"):
                (root / d).mkdir()
            (root / "sched/sync.cpp").write_text("  sched::wait(q + 0x1C);\n")
            (root / "os/gx2.cpp").write_text("// private\nwhile (x > n - 2) sched::wait(FLIP_KEY);\n")
            out = read(trace(fixture()), root=root)
            self.assertIn("message receive (empty)", out)
            self.assertIn("GX2WaitForFreeScanBuffer", out)
            self.assertIn("unresolved", read(trace(fixture()).replace("sync.cpp:1", "sync.cpp:8"),
                                             slot=5, root=root))

    def test_in_frame_timeout_and_open_wait(self):
        args = dict(first=3, deadline=w.tick(4))
        rows = [event("start", 3, w.tick(3)+12, **args),
                event("timeout", 3, w.tick(4), **args), display(3), boundary(3, 0)]
        report = read(trace(rows), "3-3", 5)
        self.assertIn("timeout frame 3", report)
        self.assertIn(f"after {w.tick(4)-w.tick(3)-12} ticks", report)
        self.assertNotIn("timeout", read(trace(rows), "3-3"))
        self.assertIn("end unobserved", read(trace(fixture()[:-1])))

    def test_sparse_complete_windows(self):
        rows = fixture()[:6] + [event("cancel", 5, w.tick(5)+2, slot=7, first=3,
                                       ident=40, site="gx2.cpp:2"), display(5), boundary(5, 0)]
        self.assertIn("2 of 2", read(trace(rows), "3-3,5-5"))
        for ranges in ("3-5", "3-3", "5-3", "5-5,3-3", "3-3,3-5", "3"):
            with self.subTest(ranges=ranges), self.assertRaises(ValueError):
                read(trace(rows), ranges)

    def test_missing_or_duplicated_records(self):
        rows = fixture()
        for i in range(len(rows)):
            with self.subTest(i=i), self.assertRaises(ValueError):
                read(trace(rows[:i] + rows[i+1:], count=len(rows)))
            with self.subTest(duplicate=i), self.assertRaises(ValueError):
                read(trace(rows[:i] + [rows[i]] + rows[i:]))
        # Even if the row count was rewritten, declarations and state must agree.
        for i in (0, 1, 2, 3, 4, 5, 6, 7, 8):
            with self.subTest(omit=i), self.assertRaises(ValueError):
                read(trace(rows[:i] + rows[i+1:]))
        for bad in [trace(rows).split("WAIT complete")[0], trace(rows)[:-1],
                    trace(rows).replace("complete frames=6", "complete frames=5"),
                    trace(rows).replace("6 frames in", "5 frames in"),
                    trace(rows) + "WAIT unmatched frame=4 slot=5\n"]:
            with self.assertRaises(ValueError):
                read(bad)

    def test_reject_bad_times_and_contradictions(self):
        for i, old, new in (
            (0, "ticks=0 ", "ticks=1 "), (2, "hz=62156250", "hz=1"),
            (2, "waiting=2", "waiting=1"), (2, f"now={w.tick(4)}", "now=0"),
            (3, "slot=5", "slot=128"), (3, "thread=AABB0014", "thread=AABB001C"),
            (4, "id=40", "id=31"), (4, "gx2.cpp", "sync.cpp"),
            (4, "ADADC0DE", "00000000"), (5, "wake", "timeout"),
            (5, "first=2", "first=4"), (5, "lr=ABCDABCD", "lr=11111111"),
            (5, "id=31", "id=32"), (6, "queued=1", "queued=2"),
            (5, "actor=FFEE0000", "actor=AABB001C"),
            (8, "pending", "unmatched"), (9, "frame=5", "frame=6"),
        ):
            rows = fixture()
            self.assertIn(old, rows[i])
            rows[i] = rows[i].replace(old, new)
            with self.subTest(i=i, new=new), self.assertRaises(ValueError):
                read(trace(rows), slot=5)
        for due in (w.tick(2)+11, w.tick(4), w.tick(5)):
            with self.assertRaises(ValueError):
                read(trace(fixture()[:5]).replace(str(w.NEVER), str(due)), "3-3")

    def test_recycled_slot_and_impossible_carry_in(self):
        rows = [display(3, shown=1), boundary(3, 1), event("pending", 3, w.tick(4)),
                event("wake", 4, w.tick(4)+99),
                display(5), boundary(5, 1), event("pending", 5, w.tick(6), ident=80, first=4)]
        with self.assertRaises(ValueError):
            read(trace(rows), "3-3,5-5")
        rows[-1] = event("pending", 5, w.tick(6), ident=80, first=4, start=w.tick(4)+100)
        rows[-1] = rows[-1].replace("AABB0014", "AABB1014")
        self.assertIn("2 of 2", read(trace(rows), "3-3,5-5"))
        with self.assertRaises(ValueError):
            read(trace(rows), "3-3,5-5", slot=5)

    def test_cli_never_echoes_untrusted_text(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "secret.err"
            path.write_text(trace(fixture()).replace("sync.cpp", "/secret/file.cpp"))
            for args in ([str(path)], [str(path) + "secret"], [str(path), "--slot", "secret"]):
                out, err = io.StringIO(), io.StringIO()
                with redirect_stdout(out), redirect_stderr(err):
                    self.assertEqual(w.main([*args, "--windows", "3-4"]), 2)
                self.assertFalse(out.getvalue())
                self.assertNotIn("secret", err.getvalue())
            path.write_text(trace(fixture()))
            with redirect_stdout(io.StringIO()) as out:
                self.assertEqual(w.main([str(path), "--windows", "3-4", "--slot", "5"]), 0)
            self.assertIn("Slot 5", out.getvalue())


if __name__ == "__main__":
    unittest.main()
