"""Two complete made-up outfits, seen by the roster check and by the real menus while their files are swapped and put back.

    python tests/presentation/test_installed.py

Needs Clang. No game file is needed. SPDX-License-Identifier: GPL-3.0-or-later
"""
import hashlib
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/presentation"))
import roster  # noqa: E402

SLOTS = ("c00", "c01")                          # player one wears the first, player two the second
FILES = {"costume": "costume.zip", "portrait": "portrait.zip", "stock": "stock.nut"}


def body(slot, part):
    if part != "portrait":
        return f"made up {slot} {part}".encode()
    out = io.BytesIO()
    with zipfile.ZipFile(out, "w") as archive:
        for view in roster.VIEWS:
            archive.writestr(zipfile.ZipInfo(f"{view}.nut"), f"made up {slot} {view}")
    return out.getvalue()


def digest(data):
    return hashlib.sha256(data).hexdigest()


class Installed(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.program = Path(folder.name) / ("installed.exe" if os.name == "nt" else "installed")
        subprocess.run(["clang++", "-std=c++20", "-O1", "-ffp-contract=off", "-I", ROOT / "runtime/ppc",
                        ROOT / "tests/presentation/installed.cpp", "-o", cls.program], check=True)

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name).resolve()
        self.profile = self.root / "legacy"
        for slot in SLOTS:
            self.file(slot, "stock").parent.mkdir(parents=True)
            for part in FILES:
                self.file(slot, part).write_bytes(body(slot, part))
        self.fighters = {"Fx": {"name": "Fox", "outfits": {slot: {
            part: {"sha256": digest(body(slot, part)), "for": f"Fx/{slot}", "source": "ours", **({"art": "recolored"} if part == "portrait" else {})}
            for part in FILES} for slot in SLOTS}}}
        self.write_lists()
        self.teams(c00="red", c01="blue")
        for tag, slot in (("AAA", "c00"), ("BBB", "c01")):
            self.tag(tag, slot)
        self.assertEqual(self.roster(), [])

    def file(self, slot, part):
        return self.root / "review/fighters/Fx" / slot / FILES[part]

    def write_lists(self, fighters=None):
        for name, rows in zip(("outfits", "parts"), roster.lists(fighters or self.fighters)):       # as recolor.py --all does
            (self.root / f"{name}.txt").write_bytes(roster.text(f"s4-{name}-1", rows))

    def teams(self, **colors):
        (self.root / "teams.txt").write_bytes(roster.text("s4-teams-1", [("Fx", slot, color) for slot, color in colors.items()]))

    def tag(self, name, slot):
        path = self.profile / "tags" / (name.encode().hex() + ".txt")
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(f"s4-tag-1\nFx\t{slot}\n".encode())

    def swap(self, part):
        one, two = (self.file(slot, part) for slot in SLOTS)
        kept = self.root / "aside"
        one.rename(kept), two.rename(one), kept.rename(two)

    def roster(self):
        """What the roster check finds about these two outfits. The other fighters and slots are missing on purpose."""
        doc = roster.manifest(json.dumps({"schema": "s4-roster-1", "sources": {"ours": {"kind": "original", "by": "Tester", "record": "note"}},
                                          "fighters": self.fighters}).encode())
        catalog = {"fighters": {"Fx": {"costumes": list(SLOTS)}}}
        found = roster.check(doc, catalog, self.root / "review")[0]
        return sorted([(kind, where) for kind, where, _ in found if where.startswith("Fx/")] +
                      [(kind, where) for kind, where, _ in roster.check_lists(doc, self.root)])

    def menus(self):
        run = subprocess.Popen([self.program, self.root, self.profile], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        self.addCleanup(run.wait, 30)
        self.addCleanup(run.stdout.close)
        self.addCleanup(run.stdin.close)

        def say(command):
            run.stdin.write(command + "\n")
            run.stdin.flush()
            return run.stdout.readline().rstrip("\n")
        return say

    def loaded(self):
        """The answer to `load` when each file is the one that was made for its slot."""
        return "files " + " ".join(f"Fx/{slot}/{part}={digest(body(slot, part))}" for slot in SLOTS for part in FILES)

    def start(self):
        say = self.menus()
        self.assertEqual(say("open AAA BBB"), "open c00 c01")       # each tag brings its own
        self.assertEqual((say("team 1 red"), say("team 2 blue")), ("yes", "yes"))
        self.assertEqual(say("start"), "pair c00 c01")
        self.assertEqual(say("load"), self.loaded())
        return say

    def test_regular_files_swapped_between_slots(self):
        for part in FILES:
            with self.subTest(part):
                say = self.start()
                self.swap(part)
                self.assertEqual(self.roster(), [("changed", f"Fx/{slot}/{part}") for slot in SLOTS])
                # Both seats have a wrong file. Each is named until its own is back, and nothing of the other is handed out.
                self.assertEqual(say("load"), "stop 1")
                self.assertEqual(say("bind"), "pair c00 c01")
                self.file("c00", part).write_bytes(body("c00", part))
                self.assertEqual(say("load"), "stop 2")
                found = self.roster()                               # the second one's is now also the same as the first one's
                self.assertIn(("changed", f"Fx/c01/{part}"), found)
                self.assertTrue(all(where.startswith("Fx/c01/") for _, where in found))
                self.file("c01", part).write_bytes(body("c01", part))
                self.assertEqual(self.roster(), [])
                self.assertEqual(say("load"), self.loaded())        # in the same match, without reading the lists again

    def test_swapped_before_the_menus_open(self):
        # Two whole outfits in each other's folder look complete, and still do not start.
        for part in FILES:
            self.swap(part)
        self.assertEqual(self.roster(), sorted(("changed", f"Fx/{slot}/{part}") for slot in SLOTS for part in FILES))
        say = self.menus()
        self.assertEqual(say("open AAA BBB"), "open c00 c01")
        self.assertEqual((say("start"), say("load"), say("off")), ("pair c00 c01", "stop 1", "locked 12"))
        for part in FILES:
            self.swap(part)
        self.assertEqual((say("start"), say("load")), ("pair c00 c01", self.loaded()))

    def test_changed_stock_icon(self):
        for seat, slot in enumerate(SLOTS, 1):
            other = SLOTS[2 - seat]
            for new in (b"another icon", body(slot, "stock").swapcase(), body(other, "stock"), body(slot, "costume")):
                with self.subTest(slot=slot, new=new):
                    say = self.start()
                    path = self.file(slot, "stock")
                    was = path.stat()
                    path.write_bytes(new)
                    os.utime(path, ns=(was.st_atime_ns, was.st_mtime_ns))       # its time does not give it away
                    self.assertIn(("changed", f"Fx/{slot}/stock"), self.roster())
                    self.assertEqual((say("load"), say("off")), (f"stop {seat}", "locked 12"))
                    path.write_bytes(body(slot, "stock"))
                    self.assertEqual(self.roster(), [])
                    self.assertEqual((say("start"), say("load")), ("pair c00 c01", self.loaded()))

    def test_team_colors(self):
        say = self.start()
        self.assertEqual(say("swapped teams"), "team 1")
        # The colors change places in the list. The locked picks are of the old one, and are refused once it is read.
        self.teams(c00="blue", c01="red")
        self.assertEqual((say("read"), say("bind"), say("load")), ("found", "mixed 1", "no pair"))
        self.teams(c00="red", c01="blue")
        self.assertEqual((say("read"), say("bind"), say("load")), ("found", "pair c00 c01", self.loaded()))
        # With the wrong color from the start, neither seat gets the other team's outfit.
        self.teams(c00="blue", c01="red")
        say = self.menus()
        self.assertEqual(say("open AAA BBB"), "open c00 c01")
        self.assertEqual((say("team 1 blue"), say("team 2 red"), say("pick 1 c01"), say("pick 2 c00")), ("yes", "yes", "no", "no"))
        self.assertEqual(say("start"), "pair c00 c01")
        for colors, where in (({"c00": "red", "c02": "blue"}, "Fx/c02"), ({"c00": "purple"}, "Fx/c00")):
            self.teams(**colors)
            self.assertEqual(self.roster(), [("list", where)])
        (self.root / "teams.txt").write_bytes(b"s4-teams-1\nFx\tc00\tred\nFx\tc00\tblue\n")
        self.assertEqual(self.roster(), [("list", "Fx/c00")])
        say = self.menus()
        self.assertEqual(say("open AAA BBB"), "open c00 c01")
        self.assertEqual((say("read"), say("team 1 red"), say("team 1 blue")), ("found [Fx/c00 has more than one team color]", "no", "no"))

    def test_tags(self):
        say = self.start()
        self.assertEqual((say("swapped tags"), say("swapped stocks")), ("tags 1", "mixed 1"))
        self.assertEqual((say("bind"), say("load")), ("pair c00 c01", self.loaded()))
        # The tags' saved outfits change places on disk. This match keeps its own, and the next start follows the tags.
        self.tag("AAA", "c01"), self.tag("BBB", "c00")
        self.assertEqual(say("bind"), "pair c00 c01")
        say = self.menus()
        self.assertEqual((say("open AAA BBB"), say("start")), ("open c01 c00", "pair c01 c00"))
        self.assertEqual(sorted(say("load").split()), sorted(self.loaded().split()))
        # The same tags on the other seats, and a tag whose outfit is not there: that one takes what is free.
        self.assertEqual(self.menus()("open BBB AAA"), "open c00 c01")
        self.tag("BBB", "c01"), self.tag("AAA", "c07")
        self.assertEqual(self.menus()("open AAA BBB"), "open c00 c01")
        self.tag("AAA", "c00")
        say = self.menus()
        self.assertEqual((say("open AAA BBB"), say("start"), say("load")), ("open c00 c01", "pair c00 c01", self.loaded()))

    def test_lists_that_do_not_match_the_roster(self):
        # parts.txt of other files: the roster check says so, and the menus do not offer the slot until it is right.
        wrong = json.loads(json.dumps(self.fighters))
        wrong["Fx"]["outfits"]["c01"]["stock"]["for"] = "Fx/c00"
        say = self.start()
        self.write_lists(wrong)
        self.assertEqual(self.roster(), [("list", "Fx/c01")])
        self.assertEqual((say("read"), say("bind")), ("found [Fx/c01 has files of another outfit]", "mixed 2"))
        self.write_lists()
        self.assertEqual((say("read"), say("bind"), say("load")), ("found", "pair c00 c01", self.loaded()))
        # An old digest. The files are fine, and the list is not.
        wrong = json.loads(json.dumps(self.fighters))
        wrong["Fx"]["outfits"]["c01"]["costume"]["sha256"] = digest(b"an earlier costume")
        self.write_lists(wrong)
        self.assertEqual(self.roster(), [("list", "Fx/c01")])
        self.assertEqual((say("read"), say("bind"), say("load")), ("found", "pair c00 c01", "stop 2"))
        self.write_lists()
        self.assertEqual((say("read"), say("bind"), say("load")), ("found", "pair c00 c01", self.loaded()))
        for name in ("outfits.txt", "parts.txt"):
            path = self.root / name
            good = path.read_bytes()
            for bad, found in ((good[:-3], None), (good.replace(b"-1\n", b"-2\n", 1), ("list", name)), (b"", ("list", name)),
                               (good + good.splitlines()[1] + b"\n", ("list", "Fx/c00")),
                               (b"".join(good.splitlines(True)[:-1]), ("list", "Fx/c01"))):
                with self.subTest(name=name, bad=bad[-20:]):
                    path.write_bytes(bad)
                    self.assertTrue(self.roster() if found is None else found in self.roster())
            path.write_bytes(good)
            self.assertEqual(self.roster(), [])
            path.unlink()                                   # an older folder has neither, which is no finding
            self.assertEqual(self.roster(), [])
            path.write_bytes(good)

    def test_command_line(self):
        manifest, catalog = self.root / "roster.json", self.root / "catalog.json"
        manifest.write_text(json.dumps({"schema": "s4-roster-1", "sources": {"ours": {"kind": "original", "by": "Tester", "record": "note"}},
                                        "fighters": self.fighters}), "utf-8")
        catalog.write_text(json.dumps({"schema": "s4-catalog-1", "targets": ["linux-x64"], "regressions": ["test"], "stages": {"arena": ["alt1"]},
                                       "fighters": {code: {"moves": ["first"], "costumes": [f"c{i:02}" for i in range(10)]}
                                                    for code in (*roster.audit.VETERANS, "newcomer")}}), "utf-8")

        def run():
            done = subprocess.run([sys.executable, ROOT / "tools/presentation/roster.py", "--manifest", manifest, "--catalog", catalog,
                                   "--content", self.root / "review", "--details"], capture_output=True, text=True)
            return [line for line in json.loads(done.stdout)["details"] if line.startswith("list")]
        self.assertEqual(run(), [])
        self.teams(c00="red", c05="blue")
        self.assertEqual(run(), ["list: Fx/c05: unknown slot or color in teams.txt"])


if __name__ == "__main__":
    unittest.main()
