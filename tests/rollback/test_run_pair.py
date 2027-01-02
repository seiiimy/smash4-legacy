# SPDX-License-Identifier: GPL-3.0-or-later
"""Use the real planner and comparator. Substitute synthetic receipts for native runs."""
from contextlib import redirect_stderr, redirect_stdout
import io
import json
from pathlib import Path
import shutil
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import run_pair as pair
import test_full_route as shared
from test_compare_route_analysis import fixture, store


class PairedRun(unittest.TestCase):
    def setUp(self):
        base = shared.RouteTests()
        base.setUp()
        self.addCleanup(base.doCleanups)
        self.root = base.root
        self.private = base.root / "private"
        store(self.private/"review.json", dict(base.review, last=74))
        self.args = ["--game", str(base.game), "--script", "private/input", "--review", "private/review.json",
                     "--out", "private/runs", "--control", "private/control", "--trial", "private/trial",
                     "--diagnostic"]
        for name in ("control", "trial"):
            d = self.private / name
            shutil.copytree(self.private/"bin", d/"build/game")
            (d/"generated").mkdir()
            shutil.copyfile(self.private/"image", d/"generated/image.bin")
            data = {}
            if name == "trial":
                data = {x[2:].replace("-", "_"): True for x in pair.build_game.TRIAL_FLAGS}
                data.update(inline_leaf_sites=2, countdown_sites=3, paired_math_sites=17,
                            inline_transfer_sites=14, store_runs=2, grouped_stores=7,
                            scalar_mac_sites=8, scalar_mac_wide_sites=3, single_copy_sites=6, indexed_single_pairs=2)
            store(d/"generated/report.json", data)
        self.calls = []

    def invoke(self, run=False, *, fault=None, status=0):
        def fake(job):
            i = len(self.calls)
            self.calls.append((job.bin_dir.parts[1], job.out.name))
            out = self.root / job.out
            out.mkdir()
            fixture(out, i, altered="heard" if fault=="heard" and i==1 else None)
            if fault=="runner":
                (self.root/job.bin_dir/("headless"+pair.build_game.EXE)).write_bytes(b"changed")
        out, err = io.StringIO(), io.StringIO()
        with patch.object(pair.route,"execute",side_effect=fake), redirect_stdout(out), redirect_stderr(err):
            self.assertEqual(pair.main([*self.args, *(["--run"] if run else [])]),status,err.getvalue())
        self.assertNotIn(str(self.root),out.getvalue()+err.getvalue())
        if status:
            self.assertEqual(out.getvalue(),"")
            self.assertNotIn("p50",err.getvalue())
            return err.getvalue()
        return json.loads(out.getvalue())

    def test_plan_and_order(self):
        self.assertFalse(self.invoke()["launched"])
        self.assertFalse(self.calls)
        self.assertFalse((self.private/"runs").exists())
        result = self.invoke(True)
        self.assertEqual(self.calls,[("control","A1"),("trial","B1"),("trial","B2"),("control","A2")])
        self.assertFalse(result["task7_accepted"])
        self.assertEqual(result["confirmed_each"],49)
        self.assertTrue(result["stable_runner_files"])
        self.invoke(True,status=2)
        self.assertEqual(len(self.calls),4)

    def test_prerequisites_before_first_launch(self):
        path = self.private/"trial/generated/report.json"
        original = path.read_bytes()
        store(path,{})
        self.invoke(True,status=2)
        path.write_bytes(original)
        (path.parent/"image.bin").write_bytes(b"changed")
        self.invoke(True,status=2)
        self.assertFalse(self.calls)

    def test_first_difference_stops_pair(self):
        self.assertIn("B1 cross-run mismatch at frame 23 in heard",self.invoke(True,fault="heard",status=2))
        self.assertEqual(len(self.calls),2)

    def test_changed_binary_withholds_times(self):
        self.assertIn("runner",self.invoke(True,fault="runner",status=2))
        self.assertEqual(len(self.calls),1)

    def test_no_short_or_escaped_run(self):
        self.args.pop()
        self.invoke(True,status=2)
        self.args += ["--diagnostic","--out","../unsafe"]
        self.invoke(True,status=2)
        self.assertFalse(self.calls)


if __name__ == "__main__":
    unittest.main()
