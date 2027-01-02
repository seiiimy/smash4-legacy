# SPDX-License-Identifier: GPL-3.0-or-later
"""Synthetic full_route receipts. No title, executable or external inputs."""
from contextlib import redirect_stderr, redirect_stdout
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import compare_routes as routes
import correction_cost as cost
import verify

SHA = "abcdef01" * 5
FLAGS = "clang 18.1.4 config=Release -O3 -ffp-contract=off -fno-strict-aliasing -march=x86-64-v3"
HOST = "private-secret"


def save(path, rows):
    path.write_bytes(("\r\n".join(rows) + "\r\n").encode("ascii"))


def store(path, value):
    path.write_text(json.dumps(value), encoding="utf8")


def fixture(folder, index, *, revision=SHA, script="0000000000000002",
            memory="0000000000000001", mode="FULL", flags=None, altered=None):
    trial = index in (1, 2)
    version = revision + ("-mutex-pair-packed-transfer" if trial else "")
    if flags is None:
        flags = " local-mutex-pair local-packed-transfer" if trial else ""
    build = FLAGS + flags + ("" if mode == "FULL" else " page-digests-watch-verify") + " -DS4_CHECK_RETURNS"
    rows = [f"{i} {i+1}" + "".join(f" {i+j:016X}" for j in range(4)) for i in range(20, 75)]
    if altered == "heard":
        rows[3] = rows[3][:-1] + "F"
    trace = ["s4 frame log 1", "revision "+version, "build "+build, "platform windows",
             "start_memory "+memory, "script "+script, "start_time 0", "from 20", "frames 75",
             "system_functions_missing 0", "frame pictures memory threads drawn heard", *rows, "complete"]
    for i in range(2):
        save(folder/f"straight-{i}.txt", trace)
    report = dict(scope="external-unverified", archive_supplied=True, task7_accepted=False,
                  heap_index=False, platform=HOST, straight_processes=2, straight_rows_each=55,
                  first_confirmed=20, last_confirmed=68,
                  headless=verify.read_trace(folder/"straight-0.txt", 20, 75, 0)[0],
                  **verify.parse_trial(
                      "confirmed=49 depth=7 endpoints=49 predicted=343 divergent_draws=2 differences=0\n"
                      f"load_plus_seven_ms n=49 p50=9.0 p95=11.0 p99={13+index}.0 max={13+index}.0 "
                      "at_or_over_12=2", 49))
    store(folder/"result.json", report)
    sweep = [f"match sweep 2 {memory} {script} build {build}"]
    for i in (21, 28, 31, 36, 44, 67):
        sweep.append(f"correction diagnostic revision={version} mode={mode} slices=0 ns" +
                     (" prediction=held" if i == 31 else ""))
        sweep.extend("reference "+r for r in rows[i-20:i-12])
        for rep in range(1, 6):
            for side in (1, 2):
                restore = 1_000_000 + index
                steps = 11_000_000 if side == 1 else 9_000_000
                seven = restore + steps + 250
                changed = int(side == 1 or altered == "changed")
                saved = 21 if altered == "saved" else 20
                sweep.append(f"cost {i} {side} {rep} {changed} {restore} 100 {steps} 100 "
                             f"{seven} {seven+1} 26 {saved} 7")
        sweep.append("complete diagnostic only")
    sweep.append("complete match sweep diagnostic only")
    save(folder/"sweep.txt", sweep)
    store(folder/"sweep.json", cost.analyze_sweep(sweep, trace, 21, 3, 23, 5, straight_reference=True))


class RouteAnalysis(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix=HOST)
        self.addCleanup(tmp.cleanup)
        self.dirs = [Path(tmp.name)/a for a in routes.ARMS]
        for i, d in enumerate(self.dirs):
            d.mkdir()
            fixture(d, i)

    def invoke(self, expected="", dirs=None):
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            status = routes.main(list(map(str, self.dirs if dirs is None else dirs)))
        for secret in (HOST, SHA, FLAGS, "0000000000000001", "0000000000000002"):
            self.assertNotIn(secret, out.getvalue()+err.getvalue())
        if expected:
            self.assertEqual(status, 2)
            self.assertEqual(out.getvalue(), "")
            self.assertIn(expected, err.getvalue())
            self.assertNotIn("p50", err.getvalue())
            return
        self.assertEqual(status, 0, err.getvalue())
        self.assertEqual(err.getvalue(), "")
        return json.loads(out.getvalue())

    def test_pool_raw_keep_worst_count_exact_ties_and_inert(self):
        result = self.invoke()
        self.assertIs(result["task7_accepted"], False)
        self.assertIs(result["provenance_verified"], False)
        self.assertTrue(result["short_diagnostic"])
        self.assertEqual(result["responsive_by_port_each"], [30, 0])
        self.assertEqual(result["straight_rows_each"], 55)
        self.assertEqual(result["replayed_endpoints_each"], 49)
        self.assertEqual(result["sweep_compared_points_each"], 480)
        for i, arm in enumerate(("A1", "B1", "B2", "A2")):
            self.assertEqual(result["trial_ms"][arm]["max"], 13+i)
            self.assertEqual(result["trial_ms"][arm]["at_or_over_12"], 2)
        narrow = result["sweep_ms"]["load_plus_seven"]
        self.assertEqual(narrow["A"]["samples"], 120)
        self.assertEqual(narrow["A"]["at_or_over_12"], 60)
        self.assertEqual(narrow["A"]["max"], 12.000003)
        self.assertEqual(narrow["B"]["max"], 12.000002)
        self.assertEqual((narrow["A_faster"], narrow["B_faster"], narrow["ties"]), (60, 60, 0))
        self.assertEqual(result["sweep_ms"]["steps"]["ties"], 120)
        active = result["sweep_ms"]["responsive_load_plus_seven_by_port"]
        self.assertEqual(active["1"]["B"]["samples"], 60)
        self.assertIsNone(active["2"])

    def test_arm_and_control(self):
        a, b, c, d = self.dirs
        self.invoke("A1 unexpected revision", [b, a, c, d])
        self.invoke("B2 missing or reused", [a, b, b, d])
        fixture(c, 1)
        self.invoke("B2 repeated sweep timings")
        for options, error in ((dict(flags=""), "unexpected build flags"),
                               (dict(revision="b"*40), "different revision"),
                               (dict(mode="WATCH_VERIFY"), "different mode"),
                               (dict(script="0"*16), "different script"),
                               (dict(memory="0"*16), "different start_memory")):
            with self.subTest(error=error):
                fixture(c, 2, **options)
                self.invoke("B2 "+error)
        for i, folder in enumerate(self.dirs):
            fixture(folder, i, mode="WATCH_VERIFY")
        self.invoke()
        fixture(d, 3, flags=" local-packed-transfer")
        self.invoke("A2 unexpected build flags")

    def test_first_difference(self):
        d = self.dirs[3]
        fixture(d, 3, altered="heard")
        self.invoke("A2 cross-run mismatch at frame 23 in heard")
        fixture(d, 3)
        path = d/"straight-1.txt"
        lines = path.read_text().splitlines()
        lines[-2] = lines[-2][:-1]+"F"
        save(path, lines)
        self.invoke("A2 repeat mismatch at frame 74 in heard")
        save(path, lines[:-1])
        self.invoke("A2 invalid straight")

    def test_sweep_disagreement_even_after_recomputing_summary(self):
        d = self.dirs[1]
        for key, port in (("changed", 2), ("saved", 1)):
            fixture(d, 1, altered=key)
            self.invoke(f"B1 sweep mismatch at frame 21 port {port} trial 1 in {key}")
        fixture(d, 1)
        path = d/"sweep.txt"
        lines = path.read_text().splitlines()
        lines[2] = lines[2][:-1]+"F"
        save(path, lines)
        self.invoke("B1 sweep reference mismatch at frame 21")
        save(path, lines[:-1])
        self.invoke("B1 invalid sweep")

    def test_receipts(self):
        folder = self.dirs[2]
        p = folder/"result.json"
        report = json.loads(p.read_text())
        for key, value in (("confirmed", True), ("heap_index", 0), ("task7_accepted", True),
                           ("replayed_endpoints", 48), ("differences", 1), ("changed_draws", 3),
                           ("predicted_steps", 344), ("platform", "other"), ("diagnostic", HOST),
                           ("all_windows_under_12_ms", True)):
            with self.subTest(key=key):
                store(p, dict(report, **{key: value}))
                self.invoke("B2 ")
        store(p, dict(report, load_plus_seven_ms=dict(report["load_plus_seven_ms"], p50=float("nan"))))
        self.invoke("B2 ")
        store(p, report)
        path = folder/"sweep.json"
        summary = json.loads(path.read_text())
        summary["phase_ms"]["steps"]["max"] += 1
        store(path, summary)
        self.invoke("B2 sweep summary mismatch")

    def test_private_failures(self):
        self.invoke("expected four", [HOST])
        p = self.dirs[0]/"result.json"
        p.write_text('{"k":1, "k":2}')
        self.invoke("A1 duplicate JSON key")
        p.write_text(HOST)
        self.invoke("A1 missing or malformed")
        p.unlink()
        self.invoke("A1 missing or malformed")


if __name__ == "__main__":
    unittest.main()
