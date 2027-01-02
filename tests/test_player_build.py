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
