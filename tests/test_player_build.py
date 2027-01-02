"""Offline selection of a built player. No title, devices, processes or UI."""
import contextlib
import hashlib
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from launcher import client, window


class SeparateBuild(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.game = self.root / "local title.wua"
        self.game.write_bytes(b"test")
        self.storage = self.root / "private/launcher"
        self.use = "player 229"
        self.profile = client.Profile("vanilla", self.storage, self.use)
        self.base = self.root / "private" / self.use
        self.build = self.base / "build"
        self.image = self.base / "generated/image.bin"
        self.image.parent.mkdir(parents=True)
        self.image.write_bytes(b"fixture image")
        self.stamp = self.build / ".s4-player-v1"
        self.player = self.install("game")
        self.peer = self.install("peer")
        self.enterContext(patch.object(client, "ROOT", self.root))

    def install(self, kind):
        folder = "game" if kind == "game" else "peers/driver"
        exe = self.build / folder / ("play" + client.EXT)
        exe.parent.mkdir(parents=True)
        exe.write_bytes(kind.encode())
        stamp = {"layout": kind, "player": hashlib.sha256(exe.read_bytes()).hexdigest(),
                 "image": hashlib.sha256(self.image.read_bytes()).hexdigest()}
        self.stamp.write_bytes(json.dumps(stamp, sort_keys=True).encode())
        return exe

    def test_vanilla_uses_requested_build_and_its_own_saves(self):
        with patch.object(client.subprocess, "run") as launch:
            launch.return_value.returncode = 0
            self.profile.play_local(self.game)
            cmd = launch.call_args.args[0]
            self.assertEqual(cmd, [str(self.peer), "--profile", "vanilla", "--image", str(self.image),
                                   "--game", str(self.game), "--saves", str(self.storage / "vanilla/saves")])
            self.assertFalse((self.storage / "legacy").exists())
        self.profile.configure(self.game, 51420)
        self.assertNotIn(self.use, (self.profile.directory / "settings.json").read_text())

    def test_trial_requires_explicit_standalone_selection(self):
        marker = self.build / ".s4-player-trial-v1"
        marker.touch()
        # A peer receipt must fail even under an explicit trial selection.
        with self.assertRaises(client.Unavailable):
            self.profile.player_files()
        record = {"layout": "game", "player": hashlib.sha256(self.player.read_bytes()).hexdigest(),
                  "image": hashlib.sha256(self.image.read_bytes()).hexdigest()}
        default = client.Profile("vanilla", self.storage)
        for new_receipt in (False, True):
            if new_receipt:
                record["simulation_trial"] = True
            self.stamp.write_bytes(json.dumps(record, sort_keys=True).encode())
            self.assertEqual(self.profile.player_files(), (self.player, self.image))
            with patch.object(client.subprocess, "run") as launch:
                with self.assertRaises(client.Unavailable):
                    default.play_local(self.game, native=self.base)
                with self.assertRaises(client.Unavailable):
                    default.boot(self.game, native=self.base)
                launch.assert_not_called()
        marker.unlink()
        with self.assertRaises(client.Unavailable):
            self.profile.player_files()
        with self.assertRaises(client.Unavailable):
            client.managed_player(self.build, self.image)

    def test_missing_receipt_cannot_fall_back_to_trial(self):
        self.stamp.unlink()
        (self.build / ".s4-player-trial-v1").touch()
        with self.assertRaises(client.Unavailable):
            client.managed_player(self.build, self.image)

    def test_recheck_on_every_action(self):
        self.assertEqual(self.profile.player_files(), (self.peer, self.image))
        for path in (self.peer, self.image, self.stamp):
            old = path.read_bytes()
            for bad in (None, b'{"pending":true}', b'x' * len(old)):
                if bad is None:
                    path.unlink()
                else:
                    path.write_bytes(bad)
                with patch.object(client.subprocess, "run") as launch:
                    for check in (self.profile.check_player, self.profile.play_local):
                        with self.assertRaises(client.Unavailable):
                            check(self.game)
                    launch.assert_not_called()
                path.write_bytes(old)
        self.assertTrue(self.player.exists())

    def test_read_only_player_check(self):
        marker = "PASS player startup, 60 ticks and seven restored ticks (no presentation)"
        with patch.object(client, "run", return_value=marker + "\n") as invoke:
            self.assertEqual(window.run_action(self.profile, "boot", str(self.game), ("", "", 0, ""), False), marker)
            self.assertEqual(invoke.call_args.args[0], [self.peer, "--check-startup", self.image, "--game", self.game])
            self.assertFalse(invoke.call_args.kwargs["cwd"].exists())
            for invalid in ("", marker[:19], marker + "\nsecond run"):
                invoke.return_value = invalid
                with self.assertRaises(client.Unavailable):
                    self.profile.check_player(self.game)
        self.assertFalse(self.storage.exists())

    def test_folder_names(self):
        for value in ("", ".", "..", "launcher", "LaUnChEr", "../player", "player/other",
                      "build\\other", "foo.", "name ", "C:foo", "nul", "con", "COM4", "LPT1", 7, "a"*65):
            with self.subTest(value=value), self.assertRaises(ValueError):
                client.Profile("vanilla", self.storage, value)

    def test_tag_landing_uses_one_pair_and_resets(self):
        profile = client.Profile("legacy", self.storage, self.use)
        names = ("SampleOne", "SampleTwo")
        folders = profile.directory / "options"
        folders.mkdir(parents=True)
        def save(name, manual, frames, ab):
            record = (f"s4-options-1\na {ab[0]}\nb {ab[1]}\nx 2\ny 3\nl 4\nr 5\nzl 6\nzr 7\n"
                      f"manual_landing {manual}\nbuffer {frames}\nrumble 1\n")
            (folders / (name.encode().hex()+".txt")).write_bytes(record.encode())

        save(names[0], 1, 0, "10")
        save(names[1], 0, 10, "01")
        with patch.object(client.subprocess, "run") as run, patch.object(client, "tag_record", wraps=client.tag_record) as read:
            run.return_value.returncode = 0
            # A normal player, even with valid hashes, lacks this capability.
            with self.assertRaises(client.Unavailable):
                profile.play_local(self.game, control_tags=names, tag_landing=True)
            record = {"image": hashlib.sha256(self.image.read_bytes()).hexdigest(),
                      "layout": "game", "landing_player": True,
                      "player": hashlib.sha256(self.player.read_bytes()).hexdigest()}
            self.stamp.write_bytes(json.dumps(record, sort_keys=True).encode())
            with self.assertRaises(client.Unavailable):
                self.profile.play_local(self.game)
            for extra in ({"auto_landing": True}, {"jump_windows": "0,0"}, {"jump_tags": names[::-1]},
                          {"aerial_window": True}, {"neutral_landing": "auto,auto"}):
                with self.assertRaises(client.Unavailable):
                    profile.play_local(self.game, control_tags=names, tag_landing=True, **extra)
            run.assert_not_called()
            for order, timing, windows, maps in [
                    (names, "manual,auto", "0,10", "10234567,01234567"),
                    (names[::-1], "auto,manual", "10,0", "01234567,10234567"),
                    (names, "auto,auto", "0,0", "01234567,01234567")]:
                if windows == "0,0":
                    for name in names:
                        save(name, 0, 0, "01")
                read.reset_mock()
                window.run_action(profile, "local", str(self.game), (), False, jump_tags=order,
                                  control_tags=order, tag_landing=True, aerial_window=True)
                self.assertEqual([x.args[1] for x in read.call_args_list], list(order))
                args = run.call_args.args[0]
                for flag, value in (("aerial-landing", timing), ("jump-window", windows), ("control-maps", maps)):
                    self.assertEqual(args[args.index("--legacy-"+flag)+1], value)
                self.assertNotIn("--legacy-auto-landing", args)
                self.assertNotIn("--legacy-aerial-window", args)
                for name in names:
                    self.assertNotIn(name, str(args))
                    self.assertNotIn(name.encode().hex(), str(args))
            save(names[0], 2, 0, "10")
            run.reset_mock()
            with self.assertRaises(client.Unavailable):
                profile.play_local(self.game, control_tags=names, tag_landing=True)
            run.assert_not_called()

    def test_cli_tag_landing(self):
        base = ["launcher", "--play-local", str(self.game), "--profile", "legacy",
                "--legacy-tag-landing", "--player-build", self.use]
        tags = ["--legacy-control-tags", "Pilot1", "Pilot2"]
        with patch.object(client.Profile, "play_local", autospec=True) as play, contextlib.redirect_stdout(io.StringIO()):
            with patch.object(sys, "argv", base + tags):
                client.main()
            self.assertEqual(play.call_args.kwargs["jump_tags"], tags[1:])
            self.assertEqual(play.call_args.kwargs["control_tags"], tags[1:])
            self.assertTrue(play.call_args.kwargs["tag_landing"])
            self.assertNotIn("auto_landing", play.call_args.kwargs)
            for opts in (base, base[:-2] + tags, base + tags + ["--legacy-tag-landing"],
                         base + tags + ["--legacy-jump-window", "0,10"], base + tags + ["--legacy-stock-buffer"],
                         base + tags + ["--legacy-auto-landing", "yes"]):
                with patch.object(sys, "argv", opts), contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                    client.main()
            self.assertEqual(play.call_count, 1)

    def test_cli_routes_and_rejects_ambiguous_actions(self):
        argv = ["launcher", "--profile", "vanilla", "--player-build", self.use]
        with patch.object(window, "open_launcher") as gui, patch.object(sys, "argv", argv):
            client.main()
            obj = gui.call_args.args[0]
            self.assertEqual((obj.mode, obj.player_build), ("vanilla", self.use))
        with patch.object(client.Profile, "check_player", autospec=True) as check, \
                patch.object(sys, "argv", argv + ["--check-player", str(self.game)]), contextlib.redirect_stdout(io.StringIO()):
            client.main()
            self.assertEqual(check.call_args.args[0].player_build, self.use)
            self.assertEqual(check.call_args.args[1], self.game)
        for flags in (["--player-build", "second"], ["--rollback-check"], ["--boot-check", str(self.game)]):
            with patch.object(sys, "argv", argv + flags), contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                client.main()


if __name__ == "__main__":
    unittest.main()
