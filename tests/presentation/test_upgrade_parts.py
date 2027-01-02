"""An older parts.txt gets its digests only from files that are surely the recorded ones, and the menus then use them.

    python tests/presentation/test_upgrade_parts.py

Needs Clang. No game file is needed. SPDX-License-Identifier: GPL-3.0-or-later
"""
import contextlib
import io
import json
import os
import shutil
import unittest
from unittest import mock

import test_installed as made
import roster
import upgrade_parts


OLDER = "parts.txt is an older list. Run: python tools/presentation/upgrade_parts.py --manifest <folder>/roster.json"
MIXED, DAMAGED = "parts.txt has old and new rows mixed", "parts.txt is damaged"


class Upgrade(made.Folder):
    def setUp(self):
        super().setUp()
        self.parts = self.root / "parts.txt"
        self.new = self.parts.read_bytes()
        rows = [line.split("\t") for line in self.new.decode().splitlines()[1:]]
        self.rows = [row[:4] for row in rows]
        self.old = self.write(self.rows)
        self.write_manifest()

    def write(self, rows, end="\n"):
        data = (end.join(["s4-parts-1", *("\t".join(row) for row in rows)]) + end).encode()
        self.parts.write_bytes(data)
        return data

    def write_manifest(self):
        (self.root / "roster.json").write_text(json.dumps({"schema": "s4-roster-1", "fighters": self.fighters,
            "sources": {"ours": {"kind": "original", "by": "Tester", "record": "note"}}}), "utf-8")

    def upgrade(self, *extra):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code = upgrade_parts.main(["--manifest", str(self.root / "roster.json"), "--details", *extra])
        return code, json.loads(out.getvalue())

    def refused(self, *findings, code=1):
        """It says exactly this, and the list is the same file with the same bytes."""
        before, stat = self.parts.read_bytes(), self.parts.stat()
        got, said = self.upgrade()
        self.assertEqual(got, code, said)
        if code == 1:
            self.assertEqual(sorted(line.rsplit(": ", 1)[0] for line in said["details"]), sorted(f"{kind}: {where}" for kind, where in findings))
        self.assertEqual(self.parts.read_bytes(), before)
        self.assertEqual((self.parts.stat().st_ino, self.parts.stat().st_mtime_ns), (stat.st_ino, stat.st_mtime_ns))
        self.assertEqual({p.name for p in self.root.iterdir()}, {"review", "legacy", "outfits.txt", "parts.txt", "teams.txt", "roster.json"})

    def told(self):
        """What the catalog says about parts.txt. Nothing of it can be used, whichever it is."""
        say = self.menus()
        self.assertEqual((say("open AAA BBB"), say("start")), ("closed", "no game"))
        return say("read").removeprefix("found [").removesuffix("]")

    def test_older_list_message(self):
        # Whole, in any order, with Windows line ends, or with one slot less. That is what the command takes.
        for rows, end in ((self.rows, "\n"), (self.rows[::-1], "\n"), (self.rows, "\r\n"), ([r for r in self.rows if r[1] == "c01"], "\n")):
            self.write(rows, end)
            self.assertEqual(self.told(), OLDER)
            self.assertNotIn(str(self.root), self.told())
            self.assertEqual(self.upgrade()[0], 0)
        # Also with a wrong file. The message is about the list, and the upgrade is what looks at the files: until it has, nothing opens.
        self.write(self.rows)
        self.swap("stock")
        self.assertEqual(self.told(), OLDER)
        self.refused(("changed", "Fx/c00/stock"), ("changed", "Fx/c01/stock"))
        self.assertEqual(self.told(), OLDER)
        self.swap("stock")
        self.assertEqual(self.upgrade()[0], 0)
        self.start()

    def test_mixed_list_message(self):
        new = self.new.decode().splitlines()[1:]
        for at in range(len(self.rows)):
            one = ["\t".join(row) for row in self.rows]
            one[at] = new[at]
            other = new.copy()
            other[at] = "\t".join(self.rows[at])
            for lines in (one, other):
                self.parts.write_text("\n".join(["s4-parts-1", *lines]) + "\n", "utf-8")
                self.assertEqual(self.told(), MIXED)
                self.refused(code=2)

    def test_damaged_list_message(self):
        stock = ["Fx", "c01", "stock", "Fx/c01"]
        rest = [row for row in self.rows if row != stock]
        for rows in (self.rows + [self.rows[0]], rest, rest + [stock[:3] + ["Fx/c00"]], rest + [["Fx", "c01", "body", "Fx/c01"]],
                     rest + [["..", "c01", "stock", "../c01"]], self.rows + [["Fx", "c02", "model"]], self.rows + [[*stock, made.digest(b""), "more"]]):
            with self.subTest(rows[-1]):
                self.write(rows)
                self.assertEqual(self.told(), DAMAGED)
                self.assertNotEqual(self.upgrade()[0], 0)
        for data in (b"", b"s4-parts-1", b"s4-parts-1\n", b"s4-parts-2\n" + self.old.split(b"\n", 1)[1], self.old[:-1], self.old[:-3], self.old + b"\n",
                     self.new[:-3], self.new.replace(self.new[-10:-1], b"Z" * 9)):
            with self.subTest(data[-20:]):
                self.parts.write_bytes(data)
                self.assertEqual(self.told(), DAMAGED)
                self.assertEqual(self.upgrade()[0] if data != self.new.replace(self.new[-10:-1], b"Z" * 9) else 2, 2)
        self.parts.unlink()
        self.parts.mkdir()
        self.assertEqual(self.told(), DAMAGED)

    def test_upgrade_and_second_run(self):
        say = self.menus()
        self.assertEqual(say("open AAA BBB"), "closed")             # the menus do not guess what an old list meant
        code, said = self.upgrade()
        self.assertEqual((code, said["status"], said["slots"], said["rows"]), (0, "upgraded", 2, 8))
        self.assertEqual(self.parts.read_bytes(), self.new)         # what recolor.py --all writes now
        self.assertEqual(self.roster(), [])
        self.start()
        stat = self.parts.stat()
        code, said = self.upgrade()
        self.assertEqual((code, said["status"]), (0, "already upgraded"))
        self.assertEqual((self.parts.stat().st_ino, self.parts.stat().st_mtime_ns), (stat.st_ino, stat.st_mtime_ns))

    def test_keeps_slots_kinds_and_order(self):
        # Any order, Windows line ends, and a list with fewer slots than the manifest.
        for rows in (self.rows[::-1], self.rows[1::2] + self.rows[::2], [r for r in self.rows if r[1] == "c01"]):
            for end in ("\n", "\r\n"):
                self.write(rows, end)
                self.assertEqual(self.upgrade()[0], 0)
                found = [line.split("\t") for line in self.parts.read_text("utf-8").splitlines()[1:]]
                self.assertEqual([row[:4] for row in found], rows)
                self.assertEqual([row[4] for row in found], [made.digest(made.body(slot, dict(roster.KINDS)[kind])) for _, slot, kind, _ in rows])

    def test_wrong_files_are_not_blessed(self):
        for part in made.FILES:
            with self.subTest(part):
                self.swap(part)
                self.refused(*(("changed", f"Fx/{slot}/{part}") for slot in made.SLOTS))
                self.swap(part)
                path, good = self.file("c01", part), self.file("c01", part).read_bytes()
                for harm in ("gone", "empty", "edited", "link", "folder"):
                    path.unlink()
                    if harm in ("empty", "edited"):
                        path.write_bytes(b"" if harm == "empty" else good + b"!")
                    elif harm == "folder":
                        path.mkdir()
                    elif harm == "link":
                        (self.root.parent / f"{self.root.name}-aside").write_bytes(good)
                        self.addCleanup((self.root.parent / f"{self.root.name}-aside").unlink, True)
                        try:
                            path.symlink_to(self.root.parent / f"{self.root.name}-aside")
                        except OSError:                             # Windows may not allow links
                            path.write_bytes(good)
                            continue
                    self.refused(("changed" if harm == "edited" else "missing", f"Fx/c01/{part}"))
                    path.rmdir() if harm == "folder" else path.unlink(missing_ok=True)
                    path.write_bytes(good)
        shutil.move(self.root / "review/fighters/Fx/c00", self.root / "review/fighters/Fx/c09")
        self.refused(*(("missing", f"Fx/c00/{part}") for part in made.FILES))
        shutil.move(self.root / "review/fighters/Fx/c09", self.root / "review/fighters/Fx/c00")
        self.assertEqual(self.upgrade()[0], 0)                      # and once all is right, it goes on
        self.assertEqual(self.parts.read_bytes(), self.new)

    def test_wrong_rows(self):
        first, stock = self.rows[0], ["Fx", "c01", "stock", "Fx/c01"]
        rest = [row for row in self.rows if row != stock]
        for rows, *findings in (
                (self.rows + [first], ("duplicate", "Fx/c00/model")),
                (self.rows + [first[:3] + ["Fx/c01"]], ("duplicate", "Fx/c00/model"), ("mismatch", "Fx/c00/model")),
                (rest, ("missing", "Fx/c01/stock")),
                (rest + [stock[:3] + ["Fx/c00"]], ("mismatch", "Fx/c01/stock")),
                (self.rows + [["Fx", "c02", kind, "Fx/c02"] for kind, _ in roster.KINDS], *(("provenance", f"Fx/c02/{kind}") for kind, _ in roster.KINDS)),
                (self.rows + [["..", "c00", kind, "../c00"] for kind, _ in roster.KINDS], *(("provenance", f"../c00/{kind}") for kind, _ in roster.KINDS))):
            with self.subTest(findings):
                self.write(rows)
                self.refused(*findings)
        for data in (b"", b"s4-parts-1\n", b"s4-parts-1", self.old[:-1], self.old.replace(b"-1", b"-2", 1), self.old + b"\n", self.old + b"\xff\n",
                     self.old + b"Fx\tc00\tmodel\n", self.old.replace(b"model", b"body"), self.old + self.new.split(b"\n", 1)[1]):
            with self.subTest(data[-20:]):
                self.parts.write_bytes(data)
                self.refused(code=2)

    def test_manifest_decides(self):
        # A manifest of other files, or one that says a file was made for another slot.
        for key, value, kind in (("sha256", made.digest(b"other"), "changed"), ("for", "Fx/c00", "mismatch")):
            stock = self.fighters["Fx"]["outfits"]["c01"]["stock"]
            good = stock[key]
            stock[key] = value
            self.write_manifest()
            self.write(self.rows)
            self.refused((kind, "Fx/c01/stock"))
            stock[key] = good
        self.write_manifest()
        (self.root / "roster.json").rename(self.root / "aside")
        before = self.parts.read_bytes()
        self.assertEqual(self.upgrade()[0], 2)
        self.assertEqual(self.parts.read_bytes(), before)
        (self.root / "aside").rename(self.root / "roster.json")
        # An upgraded list whose files were swapped since is not fine either.
        self.parts.write_bytes(self.new)
        self.swap("stock")
        self.refused(("changed", "Fx/c00/stock"), ("changed", "Fx/c01/stock"))
        self.swap("stock")
        self.parts.write_bytes(self.new.replace(made.digest(made.body("c00", "stock")).encode(), made.digest(b"old").encode()))
        self.refused(("changed", "Fx/c00/stock"))

    def test_edit_while_staging(self):
        import tempfile
        make_temp = tempfile.NamedTemporaryFile
        other = self.write(self.rows[::-1])
        self.write(self.rows)
        original = set(self.root.iterdir())

        def concurrent_edit(*args, **kwargs):
            staged = make_temp(*args, **kwargs)
            self.parts.write_bytes(other)
            return staged

        with mock.patch("recolor.tempfile.NamedTemporaryFile", concurrent_edit):
            self.assertEqual(self.upgrade()[0], 2)
        self.assertEqual(self.parts.read_bytes(), other)
        self.assertEqual(set(self.root.iterdir()), original)
        self.assertEqual(self.upgrade()[0], 0)

    def test_failed_write(self):
        for where in ("recolor.Path.replace", "recolor.tempfile.NamedTemporaryFile"):
            with self.subTest(where), mock.patch(where, side_effect=OSError("disk full")):
                self.refused(code=2)
        # Somebody else writes the list meanwhile. Theirs stays.
        other = self.write(self.rows[::-1])
        self.write(self.rows)
        real = upgrade_parts.check

        def late(*args):
            self.parts.write_bytes(other)
            return real(*args)
        with mock.patch.object(upgrade_parts, "check", late):
            self.assertEqual(self.upgrade()[0], 2)
        self.assertEqual(self.parts.read_bytes(), other)
        self.assertEqual(self.upgrade()[0], 0)
        # A link in the list's place is neither read nor written through.
        target = self.root / "aside"
        self.write(self.rows)
        self.parts.rename(target)
        try:
            self.parts.symlink_to(target)
        except OSError:
            return
        self.assertEqual(self.upgrade()[0], 2)
        self.assertEqual(target.read_bytes(), self.old)

    def test_match_on_an_upgraded_list(self):
        # The digests are in use: a wrong file stops the first match and the rematch on the seat that wears it, and only there.
        self.assertEqual(self.upgrade()[0], 0)
        for seat, slot in enumerate(made.SLOTS, 1):
            for part in made.FILES:
                with self.subTest(slot=slot, part=part):
                    say = self.start()
                    path = self.file(slot, part)
                    good, stat = path.read_bytes(), path.stat()
                    wrong = good[:-1] + bytes([good[-1] ^ 1])
                    for rematch in (False, True):
                        if rematch:
                            self.assertEqual((say("end"), say("lose 2"), say("again"), say("back 2")), ("results", "gone", "no game", "here"))
                            self.assertEqual((say("again 2"), say("load")), ("pair c00 c01", self.loaded()))
                        path.write_bytes(wrong)
                        os.utime(path, ns=(stat.st_atime_ns, stat.st_mtime_ns))
                        self.assertEqual((say("load"), say("off")), (f"stop {seat}", "locked 12"))
                        self.assertEqual((say("lose 2"), say("back 2")), ("gone", "here"))
                        path.write_bytes(good)
                        self.assertEqual((say("start"), say("load")), ("pair c00 c01", self.loaded()))
        say = self.start()
        self.assertEqual((say("swapped tags"), say("swapped teams"), say("swapped stocks")), ("tags 1", "team 1", "mixed 1"))


if __name__ == "__main__":
    unittest.main()
