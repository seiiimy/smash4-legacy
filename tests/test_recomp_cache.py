"""Exercise guarded regeneration with temporary synthetic inputs and a fake compiler."""
import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import build_game as build
import recomp_cache as cache


class CacheTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name).resolve()
        self.source = root / "original.rpx"
        self.source.write_bytes(b"fixture")
        self.code = root / "checkout/recomp"
        self.code.mkdir(parents=True)
        for name in ("emit", "functions", "gekko", "recomp", "rpx"):
            (self.code / (name + ".py")).write_text("# v1\n", "ascii")
        self.work = root / "work"
        self.gen = self.work / "generated"
        self.marker = self.gen / cache.RECEIPT
        self.commands = []
        self.failure = None
        self.extra_facts = {}
        for change in (patch.object(build, "ROOT", self.code.parent), patch.object(build, "run", self.command)):
            change.start()
            self.addCleanup(change.stop)

    def sha1(self):
        return hashlib.sha1(self.source.read_bytes()).hexdigest()

    def command(self, args, log):
        task = "generate" if args[0] == sys.executable else "configure" if args[1] == "-S" else "link"
        self.commands.append(task)
        if task == "configure":
            self.configure_args = args
        log.parent.mkdir(parents=True, exist_ok=True)
        log.write_text(task, "ascii")
        if task == "link":
            self.targets = args[args.index("--target") + 1:args.index("--")]
            args[2].mkdir(parents=True, exist_ok=True)
            for target in self.targets:
                (args[2] / (target + build.EXE)).write_bytes(b"runner")
        if task == "generate":
            self.generation_args = args
            self.worker_count = args[args.index("--jobs") + 1]
            self.gen.mkdir(parents=True, exist_ok=True)
            files = ["code_0000.cpp", "table_000.cpp", "game.cpp"]
            for name in [*files, "game.h"]:
                (self.gen / name).write_text("bytes for " + name, "ascii")
            (self.gen / "image.bin").write_bytes(b"S4IMfixture")
            (self.gen / "sources.txt").write_text("\n".join(files) + "\n", "ascii")
            facts = dict(sha1=self.sha1(), files=3, functions=2, instructions=45, bad_symbols=[],
                         undecodable_instructions=[], branches_to_unknown_code=[], files_changed=1)
            facts.update(batch_reverse="--batch-reverse" in args, widened_single="--widened-single" in args)
            if "--inline-leaves" in args:
                facts.update(inline_leaves=True, inline_leaf_sites=3)
            if "--fold-countdowns" in args:
                facts.update(fold_countdowns=True, countdown_sites=2)
            if "--paired-math" in args:
                facts.update(paired_math=True, paired_math_sites=9)
            if "--inline-transfers" in args:
                facts.update(inline_transfers=True, inline_transfer_sites=5)
            if "--single-copy" in args:
                facts.update(single_copy=True, single_copy_sites=3)
            if "--indexed-singles" in args:
                facts.update(indexed_singles=True, indexed_single_pairs=2)
            if "--scalar-mac" in args:
                facts.update(scalar_mac=True, scalar_mac_sites=7, scalar_mac_wide_sites=2)
            if "--store-groups" in args:
                facts.update(store_groups=True, store_runs=2, grouped_stores=6)
            facts.update(self.extra_facts)
            (self.gen / "report.json").write_text(json.dumps(facts), "ascii")
        return int(task == self.failure)

    def step(self, jobs=1, force=False, publish=True):
        self.commands.clear()
        report = {"Program sha1": self.sha1()}
        facts, pending = build.generate(self.source, self.gen, self.work / "logs/recomp.txt", jobs, report, force)
        self.assertEqual(facts["sha1"], self.sha1())
        if pending and publish:
            pending.publish()
        return pending

    def invoke(self, *extra):
        self.commands.clear()
        argv = ["build_game.py", "--folder", str(self.work), "--rpx", str(self.source),
                "--build-only", "--jobs", "1", *extra]
        with patch.object(sys, "argv", argv), patch.object(build, "NEEDS_GB", 0), \
                patch.object(build, "git", side_effect=["a"*40, ""]), patch.object(build.shutil, "which", return_value="tool"), \
                patch.object(build.check_smash4_dump, "KNOWN", hashlib.sha1(b"fixture").hexdigest()), \
                contextlib.redirect_stdout(io.StringIO()):
            return build.main()

    def test_simulation_trial_identity_and_targets(self):
        switches = ["--batch-reverse", "--widened-single", "--inline-leaves", "--fold-countdowns",
                    "--paired-math", "--inline-transfers", "--store-groups", "--scalar-mac", "--single-copy", "--indexed-singles"]
        player = self.work / "build/.s4-player-v1"
        markers = {}
        for trial, fresh in [(False, True), (True, True), (True, False), (False, True), (False, False)]:
            with self.subTest(trial=trial, fresh=fresh):
                self.assertEqual(self.invoke(*(["--simulation-trial"] if trial else [])), 0)
                self.assertEqual(self.commands, (["generate"] if fresh else []) + ["configure", "link"])
                for flag in switches:
                    self.assertEqual(self.generation_args.count(flag), int(trial))
                for flag in ("S4_LOCAL_PACKED_TRANSFER", "S4_LOCAL_MUTEX_PAIR"):
                    prefix = "-D" + flag + "="
                    self.assertEqual([v for v in self.configure_args if str(v).startswith(prefix)],
                                     [prefix + ("ON" if trial else "OFF")])
                self.assertIn("-DS4_CHECK_RETURNS=ON", self.configure_args)
                self.assertIn("-DS4_LOCAL_HOT_UNITS=OFF", self.configure_args)
                self.assertIn("-DS4_LOCAL_STEP_MATH=OFF", self.configure_args)
                self.assertEqual(self.targets, ["headless", "play", "rollback_trial", "correction_cost"]
                                 if trial else ["headless"])
                receipt = self.marker.read_bytes().splitlines()[1]
                self.assertEqual(receipt, markers.setdefault(trial, receipt))
                if trial:
                    self.assertEqual(json.loads(player.read_text())["layout"], "game")
                    self.assertIs(json.loads(player.read_text())["simulation_trial"], True)
                    self.assertIn("-DS4_NEUTRAL_LANDING=OFF", self.configure_args)
                    self.assertIn("-DS4_LOCAL_FRAME_STEP=OFF", self.configure_args)
                    report = (self.work / "evidence/report.txt").read_text()
                    self.assertIn("Simulation trial: private diagnostic", report)
                    self.assertIn("Inline leaf sites: 3", report)
                    self.assertIn("Paired math sites: 9", report)
                    self.assertIn("Inline transfer sites: 5", report)
                    self.assertIn("Single copy sites: 3", report)
                    self.assertIn("Scalar fused sites: 7", report)
                    self.assertIn("Widened scalar fused sites: 2", report)
                    self.assertIn("Store runs: 2", report)
                    self.assertIn("Grouped stores: 6", report)
                elif player.exists():
                    self.assertEqual(json.loads(player.read_text()), {"pending": True})
        self.assertNotEqual(markers[True], markers[False])

    def test_older_trial_generation_rejected(self):
        previous = dict(batch_reverse=True, widened_single=True, inline_leaves=True, fold_countdowns=True,
                        inline_leaf_sites=3, countdown_sites=2)
        for trial in (True, False):
            self.assertFalse(build.generation_matches(previous, trial))
            self.assertFalse(build.generation_matches(dict(inline_transfer_sites=1), trial))

    def test_trial_options_must_match_actual_generation(self):
        for facts in ({"batch_reverse": False}, {"widened_single": 1}, {"inline_leaves": False},
                      {"inline_leaf_sites": -1}, {"inline_leaf_sites": True},
                      {"fold_countdowns": False}, {"countdown_sites": True},
                      {"paired_math": False}, {"paired_math_sites": None},
                      {"inline_transfers": 1}, {"inline_transfer_sites": -1},
                      {"store_groups": False}, {"store_runs": True},
                      {"grouped_stores": 3}, {"grouped_stores": 17}, {"scalar_mac": False},
                      {"scalar_mac_sites": True}, {"scalar_mac_wide_sites": 8},
                      {"single_copy": False}, {"single_copy_sites": -1},
                      {"indexed_singles": False}, {"indexed_single_pairs": -1},
                      {"indexed_single_pairs": True}):
            with self.subTest(facts=facts):
                self.extra_facts = facts
                with self.assertRaisesRegex(build.Failed, "simulation options"):
                    self.invoke("--simulation-trial")
                self.assertEqual(self.commands, ["generate"])
        self.extra_facts = {"inline_leaves": True, "inline_leaf_sites": 1}
        with self.assertRaisesRegex(build.Failed, "simulation options"):
            self.invoke()
        self.assertEqual(self.commands, ["generate"])

    def test_trial_rejects_mixed_builds_before_writing(self):
        for option in ("--local-single-transfer", "--local-step-math", "--local-hot-units",
                       "--source-slots", "--boot-build", "--clean", "--legacy-cpu", "--fast",
                       "--peer-deps=unused", "--script=unused"):
            with self.subTest(option=option), contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                self.invoke("--simulation-trial", option)
            self.assertEqual(self.commands, [])
        self.assertFalse(self.work.exists())

    def test_trial_rejects_default_and_existing_peer_directories(self):
        private = self.code.parent / "private"
        for path in (private, private / "full"):
            with self.subTest(path=path), contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                self.invoke("--simulation-trial", "--folder", str(path))
            self.assertFalse(path.exists())
            self.assertEqual(self.commands, [])
        (self.work / "build/peers").mkdir(parents=True)
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            self.invoke("--simulation-trial")
        self.assertEqual(self.commands, [])
        self.assertFalse(self.gen.exists())

    def test_trial_marker_until_successful_replacement(self):
        marker = self.work / "build/.s4-player-trial-v1"
        self.assertEqual(self.invoke("--simulation-trial"), 0)
        self.assertTrue(marker.exists())
        self.failure = "link"
        with self.assertRaises(build.Failed):
            self.invoke()
        self.assertTrue(marker.exists())
        self.failure = None
        self.assertEqual(self.invoke(), 0)
        self.assertFalse(marker.exists())

    def test_unrequested_generation_is_rejected(self):
        for flags in ({"paired_products": True}, {"multi_transfer": True},
                      {"adjacent_psq_loads": 0}, {"adjacent_psq_stores": "off"},
                      {"adjacent_psq_load_sites": 1}, {"adjacent_psq_store_sites": True},
                      {"paired_product_sites": -1}):
            for trial in (False, True):
                with self.subTest(flags=flags, trial=trial):
                    self.extra_facts = flags
                    with self.assertRaisesRegex(build.Failed, "simulation options"):
                        self.invoke(*(["--simulation-trial"] if trial else []))
                    self.assertEqual(self.commands, ["generate"])

    def test_digest_options_reset_on_reuse(self):
        for switches, expected in [(["--page-digests","verify"], "VERIFY"),
                                   (["--page-digests","cached"], "CACHED"), ([], "FULL")]:
            self.assertEqual(self.invoke(*switches), 0)
            self.assertIn("-DS4_PAGE_DIGEST_MODE=" + expected, self.configure_args)
            self.assertIn("-DS4_PROFILE_SLICES=OFF", self.configure_args)

    def test_hit_still_configures_links_and_verifies_target(self):
        self.assertEqual(self.invoke(), 0)
        self.assertEqual(self.commands, ["generate", "configure", "link"])
        receipt = self.marker.read_bytes()
        self.assertEqual(self.invoke("--boot-build"), 0)
        self.assertEqual(self.commands, ["configure", "link"])
        self.assertEqual(self.marker.read_bytes(), receipt)
        self.assertIn("verified existing outputs", (self.work / "evidence/report.txt").read_text())
        self.source.write_bytes(b"changed")
        with self.assertRaisesRegex(build.Failed, "v304"):
            self.invoke()
        self.assertEqual(self.commands, [])

    def test_all_outputs_covered_including_valid_report_edits(self):
        self.step()
        self.assertIsNone(self.step())
        for name in ("code_0000.cpp", "table_000.cpp", "game.cpp", "game.h", "sources.txt", "image.bin",
                     "report.json", cache.RECEIPT):
            with self.subTest(name=name):
                path = self.gen / name
                info = path.stat()
                data = path.read_bytes()
                changed = data.replace(b'"files_changed": 1', b'"files_changed": 2') if name == "report.json" else b"x" + data[1:]
                self.assertNotEqual(changed, data)
                path.write_bytes(changed)
                os.utime(path, ns=(info.st_atime_ns, info.st_mtime_ns))
                self.assertIsNotNone(self.step())
                self.assertEqual(self.commands, ["generate"])
                self.assertEqual(path.read_bytes(), data)

    def test_settings_force_and_source_bytes(self):
        self.step()
        self.assertEqual(self.worker_count, 1)
        for jobs in (2, 4, 32, 1):
            self.assertIsNone(self.step(jobs=jobs))
            self.assertEqual(self.commands, [])
        # A change to the actual unit boundaries still invalidates the receipt.
        other = cache.Generation(self.code, self.source, self.gen,
                                 ["--jobs", 4, "--words-per-file", 6999], self.sha1())
        self.assertIsNone(other.lookup())
        self.assertIsNotNone(self.step(jobs=2, force=True))
        self.assertEqual(self.worker_count, 2)
        self.source.write_bytes(b"different synthetic program")
        self.assertIsNotNone(self.step(jobs=2))
        self.assertIsNone(self.step(jobs=2))

    def test_generator_dependency_changes(self):
        self.step()
        for script in sorted(self.code.glob("*.py")):
            with self.subTest(script=script.name):
                script.write_text("# v2\n", "ascii")
                self.assertIsNotNone(self.step())
        (self.code / "new_helper.py").write_text("# dependency\n", "ascii")
        self.assertIsNotNone(self.step())

    def test_missing_files_and_malformed_source_list(self):
        self.step()
        (self.gen / "game.h").rename(self.work / "old.h")
        self.assertIsNotNone(self.step())
        (self.gen / "sources.txt").write_text("../../original.rpx\n", "ascii")
        self.assertIsNotNone(self.step())
        self.assertEqual(self.source.read_bytes(), b"fixture")
        (self.gen / "report.json").write_bytes(b"not json")
        self.assertIsNotNone(self.step())
        self.assertIsNone(self.step())

    def test_generation_and_build_failures_leave_no_hit(self):
        self.failure = "link"
        with self.assertRaises(build.Failed):
            self.invoke()
        self.assertFalse(self.marker.exists())
        self.failure = None
        self.assertIsNotNone(self.step())
        self.failure = "generate"
        with self.assertRaises(build.Failed):
            self.step(force=True)
        self.failure = None
        self.assertIsNotNone(self.step())
        self.assertIsNone(self.step())

    def test_pending_generation_cannot_endorse_later_modification(self):
        pending = self.step(publish=False)
        (self.gen / "game.cpp").write_bytes(b"edited during build")
        pending.publish()
        self.assertIsNotNone(self.step())

    def test_linked_output_stops_before_generator_can_write(self):
        self.gen.mkdir(parents=True)
        os.link(self.source, self.gen / "game.h")
        with self.assertRaises(cache.Unsafe):
            self.step()
        self.assertFalse(self.commands)
        self.assertEqual(self.source.read_bytes(), b"fixture")


if __name__ == "__main__":
    unittest.main()
