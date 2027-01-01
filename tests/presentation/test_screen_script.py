# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the screen helper with synthetic files and no window."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]


def run(*args):
    return subprocess.run(args, cwd=ROOT, capture_output=True, text=True, encoding="utf-8",
                          stdin=subprocess.DEVNULL, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))


class Preview(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.program = Path(folder.name) / "screen.exe"
        build = run("clang++", "-std=c++20", "-O1", "-I", "runtime/ppc", "tools/presentation/screen.cpp",
                    "-o", cls.program)
        if build.returncode:
            raise RuntimeError(build.stderr)

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        root = Path(folder.name)
        self.profile = root / "profile"
        self.listing = root / "outfits.txt"
        rows = ["s4-outfits-1"]
        for key in ("One", "Two", "Three"):
            for slot in range(10):
                rows.append(f"{key}\t{key}\tc0{slot}")
                path = root / "review" / "fighters" / key / f"c0{slot}"
                path.mkdir(parents=True)
                for name in ("costume.zip", "portrait.zip", "stock.nut"):
                    (path / name).write_bytes(b"test")
        self.listing.write_text("\n".join(rows) + "\n", encoding="utf-8", newline="\n")

    def labels(self, script, tags=("P1", "P2"), stages=""):
        result = run(self.program, self.listing, self.profile, stages, *tags, *script.split())
        self.assertEqual(result.returncode, 0, result.stderr)
        return [line.split("\t", 6)[-1] for line in result.stdout.splitlines()]

    def test_pictures_are_files(self):
        # The menus have IDs. Only this private tool turns them into the files it draws from.
        review = self.listing.resolve().parent / "review" / "fighters" / "One"
        screen = self.labels("a a .,right a,a")
        self.assertIn((review / "c00" / "portrait.zip").as_posix(), screen)
        self.assertNotIn("One/c00/portrait", screen)

    def test_practice(self):
        screen = self.labels("practice .,r down right down down down right")
        for label, value in (("P1 damage", "10%"), ("P2 damage", "1%"), ("> CPU tech", "In place")):
            self.assertEqual(screen[screen.index(label) + 1], value)
        self.assertEqual(screen.count("options/row-lit"), 1)
        self.assertIn("> Frame rate", self.labels("practice up"))
        back = self.labels("practice .,b")
        self.assertIn("Select mode", back)
        self.assertNotIn("Running", back)
        self.assertFalse(self.profile.exists())

    def stage_folder(self):
        stages = self.listing.parent / "stages"
        legal = stages / "arena" / "legal"
        legal.mkdir(parents=True)
        (legal.parent / "picture.nut").write_bytes(b"test")
        for name, parts in (("collision", ["collision", "ledges"] + ["spawns"] * 4),
                            ("camera", ["camera"] * 4), ("blast", ["blast"] * 4)):
            rows = [f"00000000 {part} {i}" for i, part in enumerate(parts)]
            (legal / (name + ".txt")).write_bytes(("s4-geometry-1\n" + "\n".join(rows) + "\n").encode())
        return stages

    def test_rotation_and_score(self):
        stages = self.stage_folder()
        shutil.copytree(stages / "arena", stages / "plaza")
        first = "a a a,a plus a win1"
        rematch = first + " .,a win2"
        series = rematch + " a tie"
        self.assertEqual(self.labels(first + " a", stages=stages), self.labels("a a a,a", stages=stages))
        rotation = "--rotation round-robin "
        second = self.labels(rotation + rematch, stages=stages)
        self.assertIn("plaza", second)
        self.assertIn("P2 wins", second)
        self.assertEqual(self.labels(rotation + rematch + " .,b", stages=stages),
                         self.labels("a a a,a", stages=stages))
        third = self.labels(rotation + series, stages=stages)
        self.assertIn("arena", third)
        self.assertEqual(third.count("Wins: 1"), 2)
        self.assertIn("Ties: 1", third)
        same = self.labels("--rotation same " + rematch, stages=stages)
        self.assertIn("arena", same)
        random = "--rotation random " + series
        self.assertEqual(self.labels(random, stages=stages), self.labels(random, stages=stages))

    def test_practice_from_title(self):
        stages = self.stage_folder()
        launch = "a down a a,a plus a"
        self.assertIn("> P1 damage", self.labels(launch, stages=stages))
        self.assertEqual(self.labels(launch + " b", stages=stages), self.labels("a down a a,a", stages=stages))

    def test_practice_cannot_record_a_result(self):
        result = run(self.program, self.listing, self.profile, "", "P1", "P2", "practice", "win1")
        self.assertEqual(result.returncode, 2)
        self.assertIn("No game", result.stderr)

    def test_discard_each_seats_assist_page(self):
        assist = "a down down a r,r"
        # Save non-default values so reset and discard have different results.
        self.assertIn("Select mode", self.labels(assist + " right,down .,right b"))
        change = assist + " left,down .,right"
        edited = self.labels(change + " a,a")
        self.assertNotIn("Manual *", edited)
        self.assertIn("2 frames *", edited)
        self.assertEqual(self.labels(change + " zr+a,zr+a"), self.labels(assist + " .,down"))

        # Discard on just the GameCube seat and save the Pro seat's change.
        self.assertIn("Select mode", self.labels(change + " zr+a,. b"))
        saved = self.labels(assist)
        split = saved.index("options/panel-p2")
        self.assertIn("Manual *", saved[:split])
        self.assertIn("2 frames *", saved[split:])

        # Reverse the seats' actions. Only P1's change should reach disk.
        self.assertIn("Select mode", self.labels(change + " .,zr+a .,b"))
        saved = self.labels(assist)
        split = saved.index("options/panel-p2")
        self.assertIn("Automatic", saved[:split])
        self.assertIn("2 frames *", saved[split:])

    def test_settings_across_processes(self):
        assist = "a down down a r,r"
        edit = assist + " right,down .,right"
        original = self.labels(assist)
        self.assertIn("Manual *", self.labels(edit))
        self.assertEqual(self.labels(assist), original)
        self.assertIn("Select mode", self.labels(edit + " b"))
        saved = self.labels(assist)
        split = saved.index("options/panel-p2")
        self.assertIn("Manual *", saved[:split])
        self.assertIn("1 frame *", saved[split:])
        swapped = self.labels(assist, ("P2", ""))
        split = swapped.index("options/panel-p2")
        self.assertIn("1 frame *", swapped[:split])
        self.assertIn("None", swapped[split:])
        self.assertNotIn("Manual *", swapped)


if __name__ == "__main__":
    unittest.main()
