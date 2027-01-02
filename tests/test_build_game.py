"""Owner runner selection in a temporary tree. No compiler or game is invoked.
SPDX-License-Identifier: GPL-3.0-or-later
"""
import contextlib
import hashlib
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import build_game as build


class OwnerBuild(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name).resolve()
        self.title = root / "fixture title.wua"
        self.title.write_bytes(b"fixture")
        self.out = root / "fixture build"
        self.deps = root / "fixture dependencies"
        for name in ("enet/include/enet/enet.h", "monocypher/monocypher.c", "monocypher/monocypher-ed25519.c"):
            file = self.deps / name
            file.parent.mkdir(exist_ok=True, parents=True)
            file.write_bytes(b"fixture")
        self.commands = []
        self.omit = None
        self.pending = Mock()
        self.revision = "a" * 40
        self.status = ""

    def command(self, argv, log, **kwargs):
        if getattr(self, "expect_pending", False):
            self.assertEqual(self.receipt(), {"pending": True})
        self.commands.append(argv)
        log.parent.mkdir(parents=True, exist_ok=True)
        log.write_text("fixture", "ascii")
        if argv[0] != "cmake":
            self.assertEqual(Path(argv[0]).name, "wua_get" + build.EXE)
            (Path(kwargs["cwd"]) / argv[-1]).write_bytes(b"test update")
        elif argv[1] == "--build" and argv[2].name in ("game","peers"):
            argv[2].mkdir(parents=True, exist_ok=True)
            if "-DS4_NEUTRAL_LANDING=ON" in self.commands[-2]:
                overlay = argv[2] / "neutralpilot"
                overlay.mkdir(exist_ok=True)
                for name in build.prepare_landing.PINS:
                    (overlay / name).write_bytes(b"stale" if self.omit == "adapter" else b"checked")
            for name in argv[argv.index("--target") + 1:argv.index("--")]:
                if name != self.omit:
                    folder = argv[2]
                    if folder.name == "peers" and name != "s4_direct_title":
                        folder = folder / "driver"
                        folder.mkdir(exist_ok=True)
                    (folder / (name + build.EXE)).write_bytes(b"runner")
        return 0

    def generate(self, rpx, gen, log, jobs, report, force):
        gen.mkdir(exist_ok=True)
        if hasattr(self, "landing"):
            names = list(build.prepare_landing.PINS)
            if self.omit == "source":
                names.pop()
            (gen / "sources.txt").write_text("\n".join(names), "ascii")
            for name in names:
                (gen / name).write_bytes(b"synthetic")
        (gen / "image.bin").write_bytes(b"" if self.omit == "image" else b"image")
        report["Recompiler"] = "fixture"
        return {"files": 1}, self.pending

    def invoke(self, *args):
        folder = [] if self.out is None else ["--folder", str(self.out)]
        argv = ["build_game.py", *folder, "--game", str(self.title), "--jobs", "2", *args]
        with contextlib.ExitStack() as stack:
            for change in (patch.object(sys, "argv", argv), patch.object(build, "NEEDS_GB", 0),
                           patch.object(build, "run", self.command), patch.object(build, "generate", self.generate),
                           patch.object(build, "git", side_effect=[self.revision, self.status]),
                           patch.object(build.shutil, "which", return_value="tool"),
                           patch.object(build.check_smash4_dump, "KNOWN", hashlib.sha1(b"test update").hexdigest()),
                           contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO())):
                stack.enter_context(change)
            return build.main()

    def test_owner_links_once_and_stops_before_replay(self):
        self.assertEqual(self.invoke("--full-route-build"), 0)
        config, link = self.commands[-2:]
        self.assertEqual(config[3:5], ["-B", self.out / "build/game"])
        for flag in ("-DCMAKE_BUILD_TYPE=Release", "-DS4_BOOT_BUILD=OFF", "-DS4_PROFILE_SLICES=OFF",
                     "-DS4_REVISION=" + self.revision):
            self.assertIn(flag, config)
        self.assertEqual(link, ["cmake", "--build", self.out / "build/game", "-j", 2, "--target",
                                "headless", "rollback_trial", "correction_cost", "--", "-k", "0"])
        self.assertEqual(len(self.commands), 5)
        self.pending.publish.assert_called_once()
        report = (self.out / "evidence/report.txt").read_text("utf-8")
        self.assertIn("Requested targets: headless, rollback_trial, correction_cost", report)
        self.assertIn("Check: build only", report)

    def test_ordinary_build_still_links_only_headless(self):
        self.assertEqual(self.invoke("--build-only"), 0)
        self.assertEqual(self.commands[-1][-5:], ["--target", "headless", "--", "-k", "0"])

    def test_local_player(self):
        self.assertEqual(self.invoke("--player", "--build-only"), 0)
        self.assertEqual(self.commands[-1][-6:], ["--target", "headless", "play", "--", "-k", "0"])
        report = (self.out / "evidence/report.txt").read_text("utf-8")
        self.assertIn("Player executable: build/game/play" + build.EXE + "\n", report)
        self.assertIn("Result: DONE", report)
        self.pending.publish.assert_called_once()

    def landing_fixture(self):
        self.enterContext(patch.object(build, "ROOT", self.title.parent))
        self.enterContext(patch.object(build.subprocess, "run", return_value=Mock(returncode=0)))
        self.out = build.ROOT / "private/landing-player"
        self.landing = self.enterContext(patch.object(build.prepare_landing, "instrument", return_value=b"checked"))

    def receipt(self):
        return json.loads((build.ROOT / "private/landing-player/build/.s4-player-v1").read_bytes())

    def test_landing_player_is_an_explicit_standalone_build(self):
        self.landing_fixture()
        self.out = None
        self.expect_pending = True
        self.assertEqual(self.invoke("--landing-player"), 0)
        config, link = self.commands[-2:]
        self.assertEqual(config[4], build.ROOT / "private/landing-player/build/game")
        for flag in ("-DS4_NEUTRAL_LANDING=ON", "-DS4_CHECK_RETURNS=ON", "-DS4_SOURCE_SLOTS=OFF",
                     "-DS4_BOOT_BUILD=OFF", "-DS4_LOCAL_FRAME_STEP=OFF", "-DS4_LOCAL_JUMP_TIMINGS="):
            self.assertIn(flag, config)
        self.assertEqual(link[-6:], ["--target", "headless", "play", "--", "-k", "0"])
        self.assertEqual(self.receipt(), {"layout": "game", "landing_player": True,
                         "image": hashlib.sha256(b"image").hexdigest(),
                         "player": hashlib.sha256(b"runner").hexdigest()})
        self.assertEqual({c.args[0] for c in self.landing.call_args_list}, {"code_0002.cpp", "code_0524.cpp"})

    def test_landing_player_rejects_incompatible_requests(self):
        self.landing_fixture()
        for flags in (["--simulation-trial"], ["--peer-deps", str(self.deps)], ["--full-route-build"],
                      ["--rpx", str(self.title)], ["--clean"], ["--script", str(self.title)], ["--fast"],
                      ["--boot-build"], ["--other-file"], ["--source-slots"], ["--local-hot-units"],
                      ["--local-step-math"], ["--local-single-transfer"]):
            with self.subTest(flags=flags), self.assertRaises(SystemExit):
                self.invoke("--landing-player", *flags)
        for name in ("outside", "private", "private/full", "private/x/y", "private/launcher", "private/bad.name",
                     "private/simulation-trial"):
            self.out = build.ROOT / name
            with self.subTest(name=name), self.assertRaises(SystemExit):
                self.invoke("--landing-player")
        self.out = build.ROOT / "private/alternate"
        for path in ("build/peers", "build/.s4-player-trial-v1"):
            item = self.out / path
            item.parent.mkdir(parents=True, exist_ok=True)
            item.touch()
            with self.assertRaises(SystemExit):
                self.invoke("--landing-player")
            item.unlink()
        with self.assertRaisesRegex(build.Failed, "owned player"):
            self.invoke("--landing-player")
        self.assertEqual(self.commands, [])

    def test_landing_player_checks_revision_and_units(self):
        self.landing_fixture()
        for self.revision, self.status in (("", ""), ("a"*40, "M tracked.py")):
            with self.assertRaisesRegex(build.Failed, "clean, known revision"):
                self.invoke("--landing-player")
        self.assertEqual(self.commands, [])
        self.revision, self.status = "a"*40, ""
        self.landing.side_effect = ValueError("pin mismatch")
        with self.assertRaisesRegex(build.Failed, "pin mismatch"):
            self.invoke("--landing-player")
        self.landing.side_effect = None
        for self.omit in ("source", "adapter", "image"):
            with self.subTest(omit=self.omit), self.assertRaises(build.Failed):
                self.invoke("--landing-player")
            self.assertEqual(self.receipt(), {"pending": True})
        self.pending.publish.assert_not_called()

    def test_landing_receipt_retired_before_unrelated_and_failed_builds(self):
        self.landing_fixture()
        self.expect_pending = True
        for flags in (["--build-only"], ["--player", "--build-only"],
                      ["--full-route-build", "--peer-deps", str(self.deps)]):
            self.invoke("--landing-player")
            self.assertTrue(self.receipt()["landing_player"])
            self.invoke(*flags)
            self.assertIn("-DS4_NEUTRAL_LANDING=OFF", self.commands[-2])
            self.assertNotIn("landing_player", self.receipt())
            if "--player" not in flags:
                self.assertEqual(self.receipt(), {"pending": True})

    def test_landing_receipt_retired_before_failed_rebuild(self):
        self.landing_fixture()
        self.invoke("--landing-player")
        self.omit = "adapter"
        with self.assertRaisesRegex(build.Failed, "stale landing adapter"):
            self.invoke("--landing-player")
        self.assertEqual(self.receipt(), {"pending": True})

    def test_peer_player_uses_the_shared_driver(self):
        self.assertEqual(self.invoke("--player", "--full-route-build", "--peer-deps", str(self.deps)), 0)
        link = self.commands[-1]
        self.assertEqual(link[link.index("--target")+1:link.index("--")],
                         ["headless", "play", "rollback_trial", "correction_cost", "s4_direct_title"])
        report = (self.out / "evidence/report.txt").read_text("utf-8")
        self.assertIn("Player executable: build/peers/driver/play" + build.EXE + "\n", report)
        self.assertEqual(len(self.commands), 5)

    def test_player_identity_survives_unrelated_reports(self):
        with patch.object(sys, "path", [str(build.ROOT), *sys.path]):
            from launcher import client
        self.invoke("--player", "--build-only")
        standalone = self.out / "build/game" / ("play" + build.EXE)
        self.invoke("--player", "--full-route-build", "--peer-deps", str(self.deps))
        peer = self.out / "build/peers/driver" / standalone.name
        self.invoke("--build-only")
        profile = client.Profile("vanilla", self.out)
        with patch.object(client.subprocess, "run") as launch:
            launch.return_value.returncode = 0
            profile.play_local(self.title, self.out)
            self.assertEqual(launch.call_args.args[0][0], str(peer))
            launch.reset_mock()
            for path in (peer, self.out / "generated/image.bin", self.out / "build/.s4-player-v1"):
                data = path.read_bytes()
                for bad in (b"", b"!" * len(data), b"[" * 1024):
                    with self.subTest(file=path.name, size=len(bad)):
                        path.write_bytes(bad)
                        with self.assertRaisesRegex(client.Unavailable, "--player"):
                            profile.play_local(self.title, self.out)
                path.write_bytes(data)
            peer.unlink()
            with self.assertRaisesRegex(client.Unavailable, "--player"):
                profile.play_local(self.title, self.out)
            launch.assert_not_called()
        self.invoke("--player", "--build-only")
        self.assertEqual(client.managed_player(self.out / "build", self.out / "generated/image.bin"), standalone)

    def test_failed_rebuild_does_not_select_old_player(self):
        with patch.object(sys, "path", [str(build.ROOT), *sys.path]):
            from launcher import client
        self.invoke("--player", "--build-only")
        self.omit = "image"
        with self.assertRaises(build.Failed):
            self.invoke("--player", "--build-only")
        self.omit = None
        self.invoke("--build-only")
        with patch.object(client.subprocess, "run") as launch:
            with self.assertRaisesRegex(client.Unavailable, "--player"):
                client.Profile("vanilla", self.out).play_local(self.title, self.out)
            launch.assert_not_called()

    def test_windows_batch_interpreter_gates(self):
        batch = (build.ROOT / "tools/build_game.bat").read_text()
        setup = (build.ROOT / "tools/setup_windows.ps1").read_text()
        self.assertIn('"%~dp0python312.ps1"', batch)
        self.assertLess(batch.index("goto :tools_ready"), batch.index("call \"%vsroot%"))
        self.assertLess(batch.index("if not defined VSCMD_VER goto :find_tools"), batch.index("%VSCMD_VER:~0,3%"))
        self.assertIn('"%VSCMD_ARG_TGT_ARCH%"=="x64"', batch)
        self.assertIn('"%VSCMD_ARG_HOST_ARCH%"=="x64"', batch)
        self.assertLess(batch.index("call \"%vsroot%"), batch.index("\n:tools_ready"))
        self.assertIn("Join-Path $PSScriptRoot 'python312.ps1'", setup)
        self.assertLess(batch.index("if not defined build_python goto :missing_python"),
                        batch.index('"%build_python%" "%~dp0build_game.py" %*'))
        self.assertNotIn('python "%~dp0build_game.py"', batch)

    def test_missing_player_does_not_publish(self):
        self.omit = "play"
        with self.assertRaisesRegex(build.Failed, "missing or empty player output: play"):
            self.invoke("--player", "--build-only")
        self.pending.publish.assert_not_called()
        report = (self.out / "evidence/report.txt").read_text("utf-8")
        self.assertNotIn("Player executable:", report)
        self.assertIn("Result: NOT DONE", report)

    def test_no_clean_and_player(self):
        with self.assertRaises(SystemExit):
            self.invoke("--player", "--clean")
        self.assertFalse(self.out.exists())

    def test_peer_rejects_marked_trial_before_reconfiguring(self):
        marker = self.out / "build/.s4-player-trial-v1"
        marker.parent.mkdir(parents=True)
        marker.touch()
        with self.assertRaises(SystemExit):
            self.invoke("--full-route-build", "--peer-deps", str(self.deps))
        self.assertEqual(self.commands, [])
        self.assertTrue(marker.exists())

    def test_clear_cached_local_comparisons(self):
        for flags in (["--build-only"], ["--full-route-build"],
                      ["--full-route-build", "--peer-deps", str(self.deps)]):
            with self.subTest(flags=flags):
                self.assertEqual(self.invoke(*flags), 0)
                config = self.commands[-2]
                self.assertIn("-DS4_LOCAL_PROFILE=", config)
                self.assertEqual([v for v in config if str(v).startswith("-DS4_LOCAL_JUMP_TIMINGS=")],
                                 ["-DS4_LOCAL_JUMP_TIMINGS="])
                for option in ("-DS4_LOCAL_PGO=", "-DS4_LOCAL_PSQ_ZERO=", "-DS4_LOCAL_PAIRED_LOAD=",
                               "-DS4_LOCAL_HEAP_TAIL=", "-DS4_LOCAL_PACKED_TRANSFER=", "-DS4_LOCAL_MUTEX_PAIR=",
                               "-DS4_TRACE_WAITS=", "-DS4_PRIVATE_ATTACHMENT_TRACE="):
                    self.assertEqual([v for v in config if str(v).startswith(option)], [option + "OFF"])

    def test_shared_title_build(self):
        self.assertEqual(self.invoke("--full-route-build", "--peer-deps", str(self.deps)), 0)
        config, link = self.commands[-2:]
        self.assertEqual(config[2], build.ROOT / "tests/session")
        self.assertIn("-DS4_TITLE_RPX=" + (self.out/"dumps/cross_f.rpx").as_posix(), config)
        self.assertIn("-DS4_DEPENDENCIES=" + self.deps.as_posix(), config)
        self.assertEqual(link[2], self.out/"build/peers")
        self.assertEqual(link[link.index("--target")+1:link.index("--")],
                         ["headless","rollback_trial","correction_cost","s4_direct_title"])
        self.assertEqual(len(self.commands),5)
        self.pending.publish.assert_called_once()

    def test_missing_peer_does_not_publish(self):
        self.omit = "s4_direct_title"
        with self.assertRaisesRegex(build.Failed, "s4_direct_title"):
            self.invoke("--full-route-build", "--peer-deps", str(self.deps))
        self.pending.publish.assert_not_called()

    def test_invalid_peer_configuration_stops_early(self):
        for extra in ([], ["--full-route-build","--other-file"], ["--full-route-build","--local-hot-units"]):
            with self.assertRaises(SystemExit):
                self.invoke("--peer-deps", str(self.deps), *extra)
        with self.assertRaisesRegex(build.Failed, "missing local"):
            self.invoke("--full-route-build", "--peer-deps", str(self.deps/"absent"))
        self.assertFalse(self.out.exists())
        self.assertEqual(self.commands,[])

    def test_incompatible_flags_stop_before_managed_outputs(self):
        for flags in (["--boot-build"], ["--clean"], ["--script", str(self.title)]):
            with self.subTest(flags=flags), self.assertRaises(SystemExit) as error:
                self.invoke("--full-route-build", *flags)
            self.assertEqual(error.exception.code, 2)
        self.assertFalse(self.out.exists())
        self.assertEqual(self.commands, [])

    def test_unknown_revision_skips_compilation(self):
        self.revision = ""
        with self.assertRaisesRegex(build.Failed, "known revision"):
            self.invoke("--full-route-build")
        self.assertEqual(self.commands, [])

    def test_missing_artifacts_do_not_publish_a_success(self):
        for missing in ("correction_cost", "image"):
            self.omit = missing
            with self.subTest(missing=missing), self.assertRaisesRegex(build.Failed, "missing or empty"):
                self.invoke("--full-route-build")
            self.assertIn("Result: NOT DONE", (self.out / "evidence/report.txt").read_text("utf-8"))
            self.pending.publish.assert_not_called()


if __name__ == "__main__":
    unittest.main()
