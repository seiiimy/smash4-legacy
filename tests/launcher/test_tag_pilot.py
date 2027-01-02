"""Offline menu-to-launcher checks with temporary profiles and scripted pads."""
# SPDX-License-Identifier: GPL-3.0-or-later
from contextlib import contextmanager
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import MagicMock, Mock, patch

from launcher import client, window
from launcher.client import Profile, Unavailable
from launcher.window import LANDING, offline_controls, run_action


class TagPilot(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.profile = Profile("legacy", self.root)
        self.stock = Profile("vanilla", self.root)
        self.game = self.root / "test.wua"
        self.game.touch()
        self.player = self.root / "build/game" / ("play" + client.EXT)
        image = self.root / "generated/image.bin"
        for path in (self.player, image):
            path.parent.mkdir(parents=True, exist_ok=True)
        image.touch()

    def write(self, name, n):
        path = self.profile.directory / "options" / (name.encode().hex() + ".txt")
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(b"s4-options-1\na 0\nb 1\nx 2\ny 3\nl 4\nr 5\nzl 6\nzr 7\nmanual_landing 1\n"
                         + f"buffer {n}\nrumble 0\n".encode())
        return path

    def launch_pair(self, profile=None, **kwargs):
        self.player.touch()
        with patch.object(client.subprocess, "run") as play:
            play.return_value.returncode = 0
            (profile or self.profile).play_local(self.game, self.root, **kwargs)
            args = play.call_args.args[0]
            if "--legacy-jump-window" not in args:
                return None
            self.assertEqual(args.count("--legacy-jump-window"), 1)
            self.assertNotIn("--legacy-jump-tags", args)
            return args[args.index("--legacy-jump-window")+1]

    def test_save_and_restart_only_keeps_source(self):
        p1, p2 = "team/蓝", "Con"
        self.write(p1, 5)
        self.write(p2, 10)
        run_action(self.profile, "save", self.game, ("51421",), False, jump_tags=(p1, p2))
        fresh = Profile("legacy", self.root)
        self.assertEqual(fresh.settings(), dict(game=str(self.game), port=51421, jump_tags=[p1, p2]))
        self.assertIsNone(self.launch_pair(fresh))
        self.assertEqual(self.launch_pair(fresh, jump_tags=fresh.settings()["jump_tags"]), "5,10")
        self.write(p1, 2)
        self.assertEqual(self.launch_pair(fresh, jump_tags=(p2, p1)), "10,2")
        self.assertEqual(self.launch_pair(fresh, jump_tags=(p1, p2), jump_windows="0,4"), "0,4")
        self.assertEqual(fresh.settings()["jump_tags"], [p1, p2])
        run_action(fresh, "save", self.game, ("51422",), False, "1,10")
        self.assertEqual(self.profile.settings(), dict(game=str(self.game), port=51422, jump_windows="1,10"))
        self.assertEqual(self.stock.settings(), {})

    def test_fresh_guest_and_damaged_records(self):
        self.assertEqual(self.launch_pair(jump_tags=("New", "")), "0,0")
        self.assertFalse((self.profile.directory / "options").exists())
        self.write("Second", 6)
        path = self.write("First", 9)
        valid = path.read_bytes()
        for damaged in (valid + b"x", valid[:-1], valid.replace(b"9", b"09"), valid.replace(b"9", b"11"),
                        valid.replace(b"1\n", b"1\r\n"), valid.replace(b"rumble 0", b"rumble 8"), b"x" * 1024):
            path.write_bytes(damaged)
            self.assertEqual(self.launch_pair(jump_tags=("First", "Second")), "0,6")
            self.assertEqual(path.read_bytes(), damaged)
        for button in (b"x 2", b"l 4"):
            path.write_bytes(valid.replace(button, button[:2] + b"0"))
            with self.assertRaisesRegex(Unavailable, "default controls"):
                self.launch_pair(jump_tags=("First", "Second"))
            self.assertEqual(self.launch_pair(jump_tags=("First", "Second"), jump_windows="1,3"), "1,3")

    def test_isolation_and_invalid_seats(self):
        with patch.object(client, "tag_buffer", side_effect=AssertionError):
            self.assertIsNone(self.launch_pair(self.stock))
            with self.assertRaises(Unavailable):
                self.launch_pair(self.stock, jump_tags=("P1", "P2"))
            with self.assertRaises(Unavailable):
                self.stock.configure("test", 51420, jump_tags=("P1", "P2"))
            for names in (("A", "A"), ("", "rules"), "AB", [0, 1], ("A",), ["a"*126, ""], ["", "x\0"]):
                with self.assertRaises(Unavailable):
                    self.launch_pair(jump_tags=names)

    def test_offline_defaults_reach_native_command_and_leave_vanilla_clean(self):
        self.player.touch()
        cli = ["launcher", "--play-local", str(self.game)]
        original = Profile.play_local

        def local(profile, game, **choices):
            return original(Profile(profile.mode, self.root), game, self.root, **choices)

        with patch.object(Profile, "play_local", local), patch("builtins.print"), \
                patch.object(client.subprocess, "run") as start:
            start.return_value.returncode = 0
            for mode in ("legacy", "vanilla", "legacy"):
                with patch.object(sys, "argv", [*cli, "--profile", mode]):
                    client.main()
                native = start.call_args.args[0]
                choice, enabled, windows = offline_controls(mode)
                run_action(self.profile if mode == "legacy" else self.stock, "local",
                           self.game, (), False, windows if enabled else None, auto_landing=LANDING[choice] == "all")
                for command in (native, start.call_args.args[0]):
                    for flag, value in (("--legacy-auto-landing", "yes"), ("--legacy-jump-window", "0,0")):
                        self.assertEqual(command.count(flag), int(mode == "legacy"))
                        if mode == "legacy":
                            self.assertEqual(command[command.index(flag)+1], value)
                    self.assertNotIn("--legacy-neutral-landing", command)
            self.assertEqual(start.call_count, 6)

    def test_save_preserves_stock_buffer_and_restores_pair_when_reenabled(self):
        for disabled in (True, False):
            run_action(self.profile, "save", self.game, ("51421",), False, "1,9", stock_buffer=disabled)
            saved = Profile("legacy", self.root).settings()
            self.assertEqual(saved["jump_windows"], "1,9")
            choice, enabled, windows = offline_controls("legacy", saved)
            self.assertEqual(enabled, not disabled)
            self.assertEqual(windows, "1,9")
            self.assertEqual(LANDING[choice], "all")
            with patch.object(Profile, "play_local") as play:
                run_action(self.profile, "local", self.game, (), False,
                           windows if enabled else None, auto_landing=LANDING[choice] == "all")
                self.assertEqual(play.call_args.kwargs, {"auto_landing": True} if disabled else
                                 {"auto_landing": True, "jump_windows": "1,9"})
        for bad in (1, "true", None):
            with self.assertRaises(Unavailable):
                self.profile.configure(self.game, 51421, stock_buffer=bad)
        with self.assertRaises(Unavailable):
            self.stock.configure(self.game, 51421, stock_buffer=True)

    def test_legacy_stock_controls_are_independent_and_offline_only(self):
        cli = ["launcher", "--play-local", "game.wua"]
        lag, buffer = "--legacy-stock-landing", "--legacy-stock-buffer"
        with patch.object(Profile, "play_local") as play, patch("builtins.print"):
            for flags, wanted in (([], dict(auto_landing=True, jump_windows="0,0")),
                                  ([lag], dict(jump_windows="0,0")), ([buffer], dict(auto_landing=True)),
                                  ([lag, buffer], {}), ([lag, "--legacy-jump-window", "1,9"], dict(jump_windows="1,9")),
                                  ([buffer, "--legacy-neutral-landing", "auto,manual"],
                                   dict(neutral_landing="auto,manual"))):
                with patch.object(sys, "argv", cli + flags):
                    client.main()
                play.assert_called_once_with(Path("game.wua"), outfits=None, gc_pads=None, **wanted)
                play.reset_mock()
            invalid = [[*cli, lag, "--legacy-auto-landing", "yes"],
                       [*cli, lag, "--legacy-neutral-landing", "manual,auto"],
                       [*cli, buffer, "--legacy-jump-window", "0,1"],
                       [*cli, buffer, "--legacy-jump-tags", "A", "B"],
                       [*cli, buffer, "--legacy-jump-buttons", "x,y"]]
            for flag in (lag, buffer):
                invalid.extend(([*cli, flag, flag], [*cli, flag, "--profile", "vanilla"],
                                ["launcher", "--boot-check", "game.wua", flag],
                                ["launcher", "--session", "localhost:1234", flag]))
            for args in invalid:
                with patch.object(sys, "argv", args), patch.object(sys, "stderr"), self.assertRaises(SystemExit) as err:
                    client.main()
                self.assertEqual(err.exception.code, 2)
            play.assert_not_called()

    def test_cli_and_window_resolve_the_same_source(self):
        tags = ["Tag One", ""]
        args = ["--play-local", "game.wua", "--legacy-jump-tags", *tags]
        with patch.object(Profile, "play_local") as play, patch("builtins.print"):
            with patch.object(sys, "argv", ["launcher", *args]):
                client.main()
            self.assertEqual(play.call_args.kwargs["jump_tags"], tags)
            run_action(self.profile, "local", "game.wua", (), False, jump_tags=tags)
            play.assert_called_with(Path("game.wua"), jump_tags=tags)
            with patch.object(sys, "argv", ["launcher", *args, "--legacy-jump-window", "9,5"]):
                client.main()
            self.assertNotIn("jump_tags", play.call_args.kwargs)
            self.assertEqual(play.call_args.kwargs["jump_windows"], "9,5")
            play.reset_mock()
            for command in ([*args, "--profile", "vanilla"], [*args, "--legacy-jump-tags", "A", "B"],
                            ["--rollback-check", *args[2:]], ["--boot-check", "game.wua", *args[2:]]):
                with patch.object(sys, "argv", ["launcher", *command]), patch.object(sys, "stderr"), \
                        self.assertRaises(SystemExit) as err:
                    client.main()
                self.assertEqual(err.exception.code, 2)
            play.assert_not_called()

    def test_jump_buttons_cli_requires_offline_legacy_window_or_tags(self):
        cli = ["launcher", "--play-local", "game.wua"]
        window = ["--legacy-jump-window", "0,10"]
        tags = ["--legacy-jump-tags", "First", "Second"]
        flag = "--legacy-jump-buttons"
        with patch.object(Profile, "play_local") as play, patch("builtins.print"):
            for pair in ("x,x", "x,y", "y,x", "y,y"):
                for source, expected in ((window, dict(jump_windows="0,10")),
                                         (tags, dict(jump_tags=tags[1:])),
                                         (tags + window, dict(jump_windows="0,10"))):
                    with patch.object(sys, "argv", [*cli, flag, pair, *source]):
                        client.main()
                    play.assert_called_once_with(Path("game.wua"), outfits=None, gc_pads=None,
                                                 jump_buttons=pair, auto_landing=True, **expected)
                    play.reset_mock()
        buttons = [flag, "x,y"]
        invalid = [[*cli, *window, flag, value] for value in
                   ("", "x", "x,y,y", "a,y", "X,Y", "x, y", "x,y\n", "y,x ")]
        invalid.extend(([*cli, *buttons], [*cli, *window, flag], [*cli, *window, *buttons, *buttons],
                        [*cli, *tags, *buttons, flag, "y,x"], [*cli, *window, *buttons, "--profile", "vanilla"],
                        [*cli, *buttons, "--legacy-jump-window", "0,11"],
                        [*cli, *buttons, "--legacy-jump-tags", "Same", "Same"],
                        ["launcher", "--boot-check", "game.wua", *buttons],
                        ["launcher", "--rollback-check", *buttons],
                        ["launcher", "--session", "127.0.0.1:51420", *buttons]))
        with patch.object(client, "Profile") as profile, patch.object(sys, "stderr"), \
                patch("getpass.getpass", side_effect=AssertionError):
            for command in invalid:
                with self.subTest(command=command), patch.object(sys, "argv", command):
                    with self.assertRaises(SystemExit) as err:
                        client.main()
                    self.assertEqual(err.exception.code, 2)
            profile.assert_not_called()

    def test_play_alone_does_not_remap_or_persist_jump_buttons(self):
        self.player.touch()
        tags = ["First", "Second"]
        files = [self.write(tags[0], 2), self.write(tags[1], 7)]
        self.profile.configure(self.game, 51420, jump_tags=tags)
        files.append(self.profile.directory / "settings.json")
        before = [path.read_bytes() for path in files]
        flag = "--legacy-jump-buttons"
        with patch.object(client.subprocess, "run") as play:
            play.return_value.returncode = 0
            for pair in ("x,x", "x,y", "y,x", "y,y"):
                for options, windows in ((dict(jump_tags=tags), "2,7"), (dict(jump_windows="0,0"), "0,0")):
                    self.profile.play_local(self.game, self.root, jump_buttons=pair, **options)
                    command = play.call_args.args[0]
                    for option, expected in ((flag, pair), ("--legacy-jump-window", windows)):
                        self.assertEqual(command.count(option), 1)
                        self.assertEqual(command[command.index(option)+1], expected)
                    self.assertNotIn("--legacy-jump-tags", command)
            self.assertEqual(before, [path.read_bytes() for path in files])
            for profile, options in ((Profile("legacy", self.root), dict(jump_tags=tags)), (self.stock, {})):
                profile.play_local(self.game, self.root, **options)
                self.assertNotIn(flag, play.call_args.args[0])

    def test_save_restores_buttons_for_windows_and_tags(self):
        for pair in ("x,x", "x,y", "y,x", "y,y"):
            for source in (dict(jump_windows="1,7"), dict(jump_tags=["Player", ""])):
                with self.subTest(pair=pair, source=source):
                    run_action(self.profile, "save", self.game, (51420,), False,
                               jump_buttons=pair, **source)
                    fresh = Profile("legacy", self.root)
                    self.assertEqual(fresh.settings(), dict(game=str(self.game), port=51420,
                                                            jump_buttons=pair, **source))
                    with patch.object(Profile, "play_local") as play:
                        run_action(fresh, "local", self.game, (), False, jump_buttons=pair, **source)
                        play.assert_called_once_with(self.game, jump_buttons=pair, **source)
        self.assertEqual(self.stock.settings(), {})

    def test_button_choice_requires_a_legacy_source_and_local_scope(self):
        for profile, source in ((self.profile, {}), (self.stock, dict(jump_windows="0,0"))):
            with self.assertRaises(Unavailable):
                profile.configure(self.game, 51420, jump_buttons="y,x", **source)
            self.assertFalse(profile.directory.exists())
        for task in ("boot", "connect", "session", "rollback"):
            with self.subTest(task=task), self.assertRaises(Unavailable):
                run_action(self.profile, task, self.game, (), False, "0,0", jump_buttons="y,y")
        self.profile.configure(self.game, 51420, jump_windows="1,3")
        settings = self.profile.directory / "settings.json"
        old = settings.read_bytes()
        for value in ("a,y", "x,", ["x", "y"], True, "Y,Y"):
            with self.assertRaises(Unavailable):
                self.profile.configure(self.game, 51420, jump_windows="1,3", jump_buttons=value)
            self.assertEqual(settings.read_bytes(), old)
        for value in (None, "Y,Y", False, 1, ["x,y"]):
            settings.write_text(json.dumps(dict(json.loads(old), jump_buttons=value)), encoding="utf-8")
            with self.assertRaises(Unavailable):
                self.profile.settings()

    def test_invalid_jump_buttons_cannot_create_reports_or_start_play(self):
        self.player.touch()
        path = self.write("Other", 3)
        remapped = path.read_bytes().replace(b"y 3", b"y 0")
        path.write_bytes(remapped)
        with patch.object(Profile, "report") as report, patch.object(client.subprocess, "run") as play:
            for value in (0, True, ("x", "y"), ["y,x"], "y", "y,Y", "x,z", "x, y", "x,y\n"):
                with self.subTest(value=value), self.assertRaises(Unavailable):
                    self.profile.play_local(self.game, self.root, jump_windows="0,10", jump_buttons=value)
            for profile, options in ((self.profile, {}), (self.profile, dict(jump_windows="01,2")),
                                     (self.stock, dict(jump_windows="0,10")), (self.stock, {}),
                                     (self.profile, dict(jump_tags=["Other", ""]))):
                with self.assertRaises(Unavailable):
                    profile.play_local(self.game, self.root, jump_buttons="x,y", **options)
            report.assert_not_called()
            play.assert_not_called()
        self.assertEqual(path.read_bytes(), remapped)
        self.assertFalse((self.profile.directory / "reports").exists())
        self.assertFalse(self.stock.directory.exists())

    def test_auto_landing_is_a_separate_explicit_offline_option(self):
        cli = ["launcher", "--play-local", "game.wua"]
        flag = ["--legacy-auto-landing", "yes"]
        with patch.object(Profile, "play_local") as play, patch("builtins.print"):
            with patch.object(sys, "argv", [*cli, *flag]):
                client.main()
            play.assert_called_once_with(Path("game.wua"), outfits=None, gc_pads=None,
                                         auto_landing=True, jump_windows="0,0")
            with patch.object(sys, "argv", [*cli, *flag, "--legacy-jump-window", "0,8"]):
                client.main()
            play.assert_called_with(Path("game.wua"), outfits=None, gc_pads=None,
                                    jump_windows="0,8", auto_landing=True)
            run_action(self.profile, "local", "game.wua", (), False, jump_tags=("One", "Two"), auto_landing=True)
            play.assert_called_with(Path("game.wua"), jump_tags=["One", "Two"], auto_landing=True)
            play.reset_mock()
            for command in ([*cli, *flag, "--profile", "vanilla"], [*cli, *flag, *flag],
                            [*cli, flag[0]], [*cli, flag[0], "true"], [*cli, flag[0], "no"],
                            ["launcher", "--boot-check", "game.wua", *flag],
                            ["launcher", "--rollback-check", *flag],
                            ["launcher", "--session", "127.0.0.1:51420", *flag]):
                with patch.object(sys, "argv", command), patch.object(sys, "stderr"), \
                        self.assertRaises(SystemExit) as err:
                    client.main()
                self.assertEqual(err.exception.code, 2)
            play.assert_not_called()
        for task in ("save", "boot", "rollback", "connect", "session"):
            with self.assertRaises(Unavailable):
                run_action(self.profile, task, "game.wua", (), False, auto_landing=True)
        for invalid in (None, 0, 1, "yes", "false"):
            with self.assertRaises(Unavailable):
                self.launch_pair(auto_landing=invalid)
        with self.assertRaises(Unavailable):
            self.launch_pair(self.stock, auto_landing=True)

    def test_auto_landing_does_not_change_tag_files_or_follow_a_restart(self):
        tags = ["Alpha", "Beta"]
        files = [self.write(tags[0], 4), self.write(tags[1], 2)]
        self.profile.configure(self.game, 51420, jump_tags=tags)
        files.append(self.profile.directory / "settings.json")
        before = [p.read_bytes() for p in files]
        self.player.touch()
        incomplete = self.root / "update_only"
        incomplete.mkdir()
        with patch.object(client.subprocess, "run") as start:
            start.return_value.returncode = 0
            with self.assertRaises(Unavailable):
                self.profile.play_local(incomplete, self.root, auto_landing=True)
            start.assert_not_called()
            self.profile.play_local(self.game, self.root, jump_tags=tags, auto_landing=True)
            command = start.call_args.args[0]
            self.assertEqual(command.count("--legacy-auto-landing"), 1)
            self.assertEqual(command[command.index("--legacy-auto-landing") + 1], "yes")
            self.assertEqual(command[command.index("--legacy-jump-window") + 1], "4,2")
            self.assertEqual(before, [p.read_bytes() for p in files])
            for profile in (Profile("legacy", self.root), self.stock):
                profile.play_local(self.game, self.root)
                self.assertNotIn("--legacy-auto-landing", start.call_args.args[0])
                self.assertNotIn("--legacy-jump-window", start.call_args.args[0])

    def test_dash_file_requires_explicit_offline_legacy_selection(self):
        path = self.root / "prepared parameters.txt"
        path.write_text("test table awaiting native validation", encoding="ascii")
        flag = ["--legacy-dash", str(path)]
        cli = ["launcher", "--play-local", "game.wua"]
        with patch.object(Profile, "play_local") as play, patch("builtins.print"):
            with patch.object(sys, "argv", [*cli, *flag]):
                client.main()
            play.assert_called_once_with(Path("game.wua"), outfits=None, gc_pads=None, dash=path,
                                         auto_landing=True, jump_windows="0,0")
            run_action(self.profile, "local", "game.wua", (), False, dash=str(path))
            play.assert_called_with(Path("game.wua"), dash=path)
            play.reset_mock()
            for command in ([*cli, *flag, "--profile", "vanilla"], [*cli, *flag, *flag],
                            ["launcher", "--boot-check", "game.wua", *flag], ["launcher", "--rollback-check", *flag],
                            ["launcher", "--session", "127.0.0.1:51420", *flag]):
                with patch.object(sys, "argv", command), patch.object(sys, "stderr"), \
                        self.assertRaises(SystemExit) as err:
                    client.main()
                self.assertEqual(err.exception.code, 2)
            play.assert_not_called()
        for task in ("save", "boot", "rollback", "connect", "session"):
            with self.assertRaises(Unavailable):
                run_action(self.profile, task, "game.wua", (), False, dash=path)
        self.player.touch()
        self.profile.configure(self.game, 51420)
        with patch.object(client.subprocess, "run") as run:
            run.return_value.returncode = 0
            self.profile.play_local(self.game, self.root, dash=path, auto_landing=True, jump_windows="3,9")
            command = run.call_args.args[0]
            for name, value in (("--legacy-dash", str(path.resolve())), ("--legacy-auto-landing", "yes"),
                                ("--legacy-jump-window", "3,9")):
                self.assertEqual(command.count(name), 1)
                self.assertEqual(command[command.index(name)+1], value)
            self.assertNotIn(path.name, (self.profile.directory / "settings.json").read_text("utf-8"))
            for profile in (Profile("legacy", self.root), self.stock):
                profile.play_local(self.game, self.root)
                self.assertNotIn("--legacy-dash", run.call_args.args[0])
            run.reset_mock()
            with self.assertRaises(Unavailable):
                self.stock.play_local(self.game, self.root, dash=path)
            for invalid in (self.root, self.root / "missing", self.profile.directory / "settings.json"):
                with self.assertRaises(Unavailable):
                    self.profile.play_local(self.game, self.root, dash=invalid)
            for size in (0, 65536):
                path.write_bytes(b"x" * size)
                with self.assertRaises(Unavailable):
                    self.profile.play_local(self.game, self.root, dash=path)
            run.assert_not_called()

    def test_aerial_window_cli_resolves_one_native_option_per_launch(self):
        self.player.touch()
        path = self.root / "params.txt"
        path.write_bytes(b"prepared")
        cli = ["launcher", "--play-local", str(self.game)]
        flag = "--legacy-aerial-window"
        original = Profile.play_local

        def local(profile, game, **choices):
            return original(Profile(profile.mode, self.root), game, self.root, **choices)

        with patch.object(Profile, "play_local", local), patch("builtins.print"), \
                patch.object(client.subprocess, "run") as play:
            play.return_value.returncode = 0
            for buttons in client.JUMP_BUTTONS:
                for stock in (False, True):
                    args = [*cli, flag, "0,10", "--legacy-jump-buttons", buttons,
                            "--legacy-jump-tags", "First", "Second", "--legacy-movement", str(path),
                            "--legacy-gravity", "yes", "--legacy-jump-momentum", "yes"]
                    if stock:
                        args.append("--legacy-stock-landing")
                    with patch.object(sys, "argv", args):
                        client.main()
                    command = play.call_args.args[0]
                    self.assertEqual(command.count("--legacy-auto-landing"), int(not stock))
                    self.assertNotIn("--legacy-jump-window", command)
                    self.assertNotIn("--legacy-jump-tags", command)
                    for key, value in ((flag, "0,10"), ("--legacy-jump-buttons", buttons),
                                       ("--legacy-movement", str(path.resolve())), ("--legacy-gravity", "yes"),
                                       ("--legacy-jump-momentum", "yes")):
                        self.assertEqual(command.count(key), 1)
                        self.assertEqual(command[command.index(key) + 1], value)
            for mode in ("vanilla", "legacy"):
                with patch.object(sys, "argv", [*cli, "--profile", mode]):
                    client.main()
                command = play.call_args.args[0]
                self.assertNotIn(flag, command)
                self.assertNotIn("--legacy-jump-momentum", command)
                self.assertEqual(command.count("--legacy-jump-window"), int(mode == "legacy"))
            self.assertEqual(play.call_count, 10)

    def test_aerial_window_is_local_only_and_mutually_exclusive(self):
        flag = "--legacy-aerial-window"
        valid = [flag, "10,1"]
        local = ["--play-local", "game.wua"]
        bad = [[*local, flag, value] for value in ("", "0", "1,11", "-1,0", "0, 1", "2,2,3", "00,4")]
        bad += [[*local, *valid, *args] for args in (
            valid, ["--profile", "vanilla"], ["--legacy-jump-window", "1,1"],
            ["--legacy-neutral-landing", "manual,auto"], ["--legacy-stock-buffer"],
            ["--legacy-jump-buttons", "x,z"], ["--legacy-jump-tags", "same", "same"])]
        bad += [[*args, *valid] for args in ([], ["--rollback-check"], ["--full-check"],
                                           ["--boot-check", "game.wua"], ["--session", "127.0.0.1:1"],
                                           ["--connect", "127.0.0.1:1"])]
        with patch.object(Profile, "play_local") as play, patch.object(client, "Profile", wraps=Profile) as profile:
            for args in bad:
                with patch.object(sys, "argv", ["launcher", *args]), patch.object(sys, "stderr"), \
                        self.assertRaises(SystemExit) as error:
                    client.main()
                self.assertEqual(error.exception.code, 2)
            profile.assert_not_called()
            play.assert_not_called()
        with patch.object(Profile, "report") as report, patch.object(client.subprocess, "run") as start:
            for profile, args in ((self.stock, dict(jump_windows="3,1")), (self.profile, {}),
                                  (self.profile, dict(jump_windows="0,10", neutral_landing="auto,auto"))):
                with self.assertRaises(Unavailable):
                    profile.play_local(self.game, self.root, aerial_window=True, **args)
            for value in (1, None, "yes"):
                with self.assertRaises(Unavailable):
                    self.profile.play_local(self.game, self.root, aerial_window=value, jump_windows="0,0")
            for task in ("connect", "session", "boot", "rollback", "save"):
                with self.assertRaises(Unavailable):
                    run_action(self.profile, task, self.game, (), False, "0,0", aerial_window=True)
            with self.assertRaises(Unavailable):
                run_action(self.profile, "local", self.game, (), False, "0,0", aerial_window=True, stock_buffer=True)
            report.assert_not_called()
            start.assert_not_called()

    def test_tag_values_feed_aerial_windows_without_persisting_scope(self):
        self.player.touch()
        self.profile.configure(self.game, 51420, jump_tags=["One", "Two"])
        files = [self.profile.directory / "settings.json", self.write("One", 2), self.write("Two", 7)]
        before = [f.read_bytes() for f in files]
        original = Profile.play_local

        def local(profile, game, **choices):
            return original(profile, game, self.root, **choices)

        with patch.object(Profile, "play_local", local), patch.object(client.subprocess, "run") as start:
            start.return_value.returncode = 0
            for pair, value in ((["One", "Two"], "2,7"), (["Two", "One"], "7,2"), (["", "One"], "0,2")):
                run_action(self.profile, "local", self.game, (), False, jump_tags=pair, aerial_window=True)
                command = start.call_args.args[0]
                self.assertEqual(command[command.index("--legacy-aerial-window")+1], value)
                self.assertNotIn("--legacy-jump-window", command)
            self.assertEqual([f.read_bytes() for f in files], before)
            reopened = Profile("legacy", self.root)
            run_action(reopened, "local", self.game, (), False, jump_tags=reopened.settings()["jump_tags"])
            command = start.call_args.args[0]
            self.assertEqual(command[command.index("--legacy-jump-window")+1], "2,7")
            self.assertNotIn("--legacy-aerial-window", command)

    @contextmanager
    def mocked_window(self, *, saved_tags=None):
        # Exercise open_launcher's actual callbacks without creating a Tcl
        # interpreter, opening a window, spawning a worker or starting a game.
        buttons, options = {}, {}

        class Field:
            def __init__(self, value=""):
                self.value = value

            def set(self, value):
                self.value = value

            def get(self):
                return self.value

        def widget(*args, **kwargs):
            control = Mock()
            control.winfo_manager.return_value = ""
            control.pack.side_effect = lambda **kw: setattr(control.winfo_manager, "return_value", "pack")
            control.pack_forget.side_effect = lambda: setattr(control.winfo_manager, "return_value", "")
            control.add_checkbutton.side_effect = lambda label, variable: options.update({label: variable})
            if "text" in kwargs:
                buttons[kwargs["text"]] = control
                control.variable = kwargs.get("variable")
                control.invoke.side_effect = kwargs.get("command")
            return control

        root = Mock()
        root.after.side_effect = lambda delay, fn: fn()
        reference = self.root / "params.txt"
        reference.write_bytes(b"fixture")
        choices = widget()
        tk = SimpleNamespace(Tk=lambda: root, StringVar=Field, BooleanVar=Field, IntVar=Field,
                             OptionMenu=MagicMock(), filedialog=Mock(), messagebox=Mock(),
                             Menu=Mock(return_value=choices),
                             **{k: widget for k in ("Frame", "Label", "Button", "Entry", "Menubutton",
                                                    "Checkbutton", "Radiobutton", "Spinbox")})
        tk.filedialog.askopenfilename.return_value = str(reference)
        self.profile.configure(self.game, 51420, jump_tags=saved_tags)
        self.stock.configure(self.game, 51421)
        with patch.dict(sys.modules, {"tkinter": tk}), \
                patch.object(window, "Thread", side_effect=lambda target, daemon: SimpleNamespace(start=target)), \
                patch.object(Profile, "play_local") as play:
            window.open_launcher(self.profile)
            yield tk, buttons, play, options, choices, reference, root

    def test_player_build_follows_profile_switch(self):
        self.profile = Profile("legacy", self.profile.storage, "player229")
        with self.mocked_window() as (_, buttons, play, *rest), patch.object(Profile, "check_player", autospec=True) as check:
            for mode in ("vanilla", "legacy", "vanilla"):
                buttons[window.NAME[mode]].invoke()
                buttons["Check player"].invoke()
                current, path = check.call_args.args
                self.assertEqual((current.mode, current.player_build, path), (mode, "player229", self.game))
                buttons["Play offline"].invoke()
                if mode == "vanilla":
                    play.assert_called_with(self.game)
            self.assertEqual(check.call_count, 3)
            self.assertEqual(play.call_count, 3)

    def test_same_tags_for_maps_and_buffers(self):
        names = ("one", "two")
        for name, ticks in zip(names, (1, 10)):
            self.write(name, ticks)
        with self.mocked_window(saved_tags=names) as (tk, buttons, play, _, choices, *_):
            edit = next(c.kwargs["command"] for c in choices.add_command.call_args_list
                        if c.kwargs["label"] == "Saved button maps…")
            tk.Toplevel = Mock()
            tk.Entry = Mock(wraps=tk.Entry)
            edit()
            fields = [c.kwargs["textvariable"] for c in tk.Entry.call_args_list]
            self.assertEqual(tuple(v.get() for v in fields), names)
            for v, tag in zip(fields, reversed(names)):
                v.set(tag)
            buttons["Apply maps"].invoke()
            tk.Toplevel.return_value.destroy.assert_not_called()
            for v, tag in zip(fields, names):
                v.set(tag)
            buttons["Apply maps"].invoke()
            buttons["Play offline"].invoke()
            play.assert_called_once_with(self.game, control_tags=names, auto_landing=True, jump_tags=list(names))
            edit()
            buttons["Clear maps"].invoke()
            buttons["Play offline"].invoke()
            play.assert_called_with(self.game, auto_landing=True, jump_tags=list(names))

    def test_temporary_button_maps(self):
        names = ("Local/One", "Local Two")
        for name in names:
            self.write(name, 7)
        with self.mocked_window() as (tk, buttons, play, _, choices, *_):
            actions = {c.kwargs["label"]: c.kwargs["command"] for c in choices.add_command.call_args_list}
            edit = actions["Saved button maps…"]
            tk.Toplevel = Mock()
            tk.Entry = Mock(wraps=tk.Entry)
            tk.Label = Mock(wraps=tk.Label)

            def dialog(want):
                tk.Toplevel.return_value = Mock()
                tk.Entry.reset_mock()
                edit()
                popup = tk.Toplevel.return_value
                popup.grab_set.assert_called_once_with()
                fields = [c.kwargs["textvariable"] for c in tk.Entry.call_args_list]
                self.assertEqual(tuple(v.get() for v in fields), want)
                self.assertTrue(all(c.kwargs["exportselection"] is False for c in tk.Entry.call_args_list))
                return popup, fields

            popup, fields = dialog(("", ""))
            warning = tk.Label.call_args.kwargs["textvariable"]
            for invalid in (("", ""), ("same", "same"), ("rules", "valid"), ("Private missing tag", names[1])):
                for var, name in zip(fields, invalid):
                    var.set(name)
                buttons["Apply maps"].invoke()
                popup.destroy.assert_not_called()
                self.assertTrue(warning.get())
                self.assertNotIn("Private missing tag", warning.get())
            for var, name in zip(fields, names):
                var.set(name)
            buttons["Apply maps"].invoke()
            popup.destroy.assert_called_once_with()
            self.assertEqual(tuple(v.get() for v in fields), ("", ""))
            popup, fields = dialog(names)
            fields[1].set("discard")
            buttons["Cancel"].invoke()
            popup.destroy.assert_called_once_with()
            buttons["Save"].invoke()
            self.assertEqual(self.profile.settings(), dict(game=str(self.game), port=51420, jump_windows="0,0"))
            buttons["Play offline"].invoke()
            play.assert_called_once_with(self.game, control_tags=names, auto_landing=True, jump_windows="0,0")
            play.reset_mock()
            buttons[window.NAME["vanilla"]].invoke()
            choices.delete.assert_called_once_with("Saved button maps…")
            edit()
            self.assertEqual(tk.Toplevel.call_count, 2)
            buttons["Play offline"].invoke()
            play.assert_called_once_with(self.game)
            buttons[window.NAME["legacy"]].invoke()
            dialog(("", ""))
            buttons["Cancel"].invoke()
            buttons["Play offline"].invoke()
            self.assertNotIn("control_tags", play.call_args.kwargs)

    def test_button_map_conflicts_and_reset(self):
        with self.mocked_window() as (tk, buttons, play, _, choices, *_):
            actions = {c.kwargs["label"]: c.kwargs["command"] for c in choices.add_command.call_args_list}
            edit = actions["Saved button maps…"]
            check = actions["GameCube · choose ports and check…"]
            tags = buttons["Use tag buffers"]
            tk.Toplevel = Mock()
            tk.Entry = Mock(wraps=tk.Entry)
            tags.variable.set(True)
            tags.invoke()
            edit()
            tk.Toplevel.assert_not_called()
            tags.variable.set(False)
            tags.invoke()
            row = b" 128 128 128 128 0 2 80 90 70 60 90 80 60 75 150 155\n"
            calibration = self.root / "ports.txt"
            calibration.write_bytes(b"4" + row + b"1" + row)
            tk.filedialog.askopenfilename.return_value = str(calibration)
            check()
            edit()
            tk.Toplevel.assert_not_called()
            actions["GameCube · choose ports…"]()
            edit()
            for call, name in zip(tk.Entry.call_args_list, ("one", "two")):
                self.write(name, 5)
                call.kwargs["textvariable"].set(name)
            buttons["Apply maps"].invoke()
            tags.variable.set(True)
            tags.invoke()
            self.assertFalse(tags.variable.get())
            tk.filedialog.askopenfilename.reset_mock()
            check()
            tk.filedialog.askopenfilename.assert_not_called()
            buttons["Play offline"].invoke()
            self.assertEqual(play.call_args.kwargs["control_tags"], ("one", "two"))
            self.assertFalse(play.call_args.kwargs["gc_check"])
            edit()
            buttons["Clear maps"].invoke()
            buttons["Play offline"].invoke()
            self.assertNotIn("control_tags", play.call_args.kwargs)
            self.assertIn("gc_pads", play.call_args.kwargs)

    def test_control_tag_action_is_offline_only(self):
        for obj, task, extra in [(self.profile, "save", {}), (self.profile, "session", {}),
                                 (self.profile, "boot", {}), (self.stock, "local", {}),
                                 (self.profile, "local", {"jump_tags": ("two", "one")}),
                                 (self.profile, "local", {"gc_check": True})]:
            with self.subTest(task=task, extra=extra), self.assertRaises(Unavailable):
                run_action(obj, task, self.game, (), False, control_tags=("one", "two"), **extra)

    def test_jump_menu_save_disable_restore_and_reset(self):
        with self.mocked_window() as (tk, buttons, play, *_):
            picker, = (call for call in tk.OptionMenu.call_args_list
                       if call.args[2:] == ("P1 X · P2 X", "P1 X · P2 Y", "P1 Y · P2 X", "P1 Y · P2 Y"))
            selection = picker.args[1]
            scope, = (c.args[1] for c in tk.OptionMenu.call_args_list if c.args[2:] == window.JUMP_SCOPES)
            save, launch = buttons["Save"].invoke, buttons["Play offline"].invoke
            self.assertEqual(selection.get(), "P1 X · P2 X")
            selection.set("P1 Y · P2 X")
            picker.kwargs["command"](selection.get())
            launch()
            play.assert_called_once_with(self.game, auto_landing=True, jump_windows="0,0", jump_buttons="y,x")
            self.assertNotIn("jump_buttons", self.profile.settings())
            with patch.object(Profile, "boot") as boot, patch.object(Profile, "session") as session:
                buttons["Check native boot"].invoke()
                boot.assert_called_once_with(self.game)
                buttons["Run peer simulation"].invoke()
                session.assert_called_once_with("51420", "", 0, "", synthetic_pads=False)
            scope.set("Stock")
            save()
            self.assertEqual(self.profile.settings()["jump_buttons"], "y,x")
            buttons[window.NAME["vanilla"]].invoke()
            self.assertEqual(selection.get(), "P1 X · P2 X")
            launch()
            play.assert_called_with(self.game)
            buttons[window.NAME["legacy"]].invoke()
            self.assertEqual(scope.get(), "Stock")
            self.assertEqual(selection.get(), "P1 Y · P2 X")
            launch()
            play.assert_called_with(self.game, auto_landing=True)
            scope.set("After nair")
            buttons["Use tag buffers"].variable.set(True)
            launch()
            play.assert_called_with(self.game, auto_landing=True, jump_tags=["", ""], jump_buttons="y,x")
            selection.set("P1 X · P2 X")
            save()
            self.assertNotIn("jump_buttons", self.profile.settings())
            launch()
            play.assert_called_with(self.game, auto_landing=True, jump_tags=["", ""])

    def test_controller_snapshot_with_each_jump_scope_and_button_pair(self):
        with self.mocked_window() as (tk, buttons, play, _, choices, *_):
            menus = {c.args[2:]: c.args[1] for c in tk.OptionMenu.call_args_list}
            scope, pair = menus[window.JUMP_SCOPES], menus[tuple(window.JUMP_CHOICES)]
            controller = {c.kwargs["label"]: c.kwargs["command"] for c in choices.add_command.call_args_list}
            ports = self.root / "calibration.txt"
            row = b" 128 128 128 128 0 2 80 90 70 60 90 80 60 75 150 155\n"
            original = b"4" + row + b"1" + row
            tk.filedialog.askopenfilename.return_value = str(ports)
            seen = []

            def observe(title, *, gc_pads, **kwargs):
                seen.append((title, gc_pads, gc_pads.read_bytes(), kwargs))
                return "Controller totals"

            play.side_effect = observe
            for check, item in ((False, "GameCube · choose ports…"), (True, "GameCube · choose ports and check…")):
                ports.write_bytes(original)
                controller[item]()
                ports.unlink()
                for mode in ("Stock", "After nair", "All aerials"):
                    scope.set(mode)
                    for label, keys in window.JUMP_CHOICES.items():
                        pair.set(label)
                        with self.subTest(check=check, mode=mode, keys=keys):
                            buttons["Play offline"].invoke()
                            (game, staged, contents, actual), = seen
                            seen.clear()
                            self.assertEqual((game, contents), (self.game, original))
                            self.assertFalse(staged.exists())
                            expected = dict(gc_check=check, auto_landing=True)
                            if mode != "Stock":
                                expected["jump_windows"] = "0,0"
                                if keys != "x,x":
                                    expected["jump_buttons"] = keys
                            if mode == "All aerials":
                                expected["aerial_window"] = True
                            self.assertEqual(actual, expected)
            buttons["Save"].invoke()
            buttons[window.NAME["legacy"]].invoke()
            self.assertEqual(scope.get(), "After nair")
            self.assertEqual(pair.get(), "P1 Y · P2 Y")
            play.reset_mock(side_effect=True)
            buttons["Play offline"].invoke()
            play.assert_called_once_with(self.game, auto_landing=True, jump_windows="0,0", jump_buttons="y,y")

    def test_movement_menu_binding_clear_save_and_profile_switch(self):
        with self.mocked_window() as (tk, buttons, play, options, choices, reference, root):
            menu = buttons["Movement options ▾"]
            menu.configure.assert_called_once_with(menu=choices)
            select = buttons["Movement file…"].invoke
            launch = buttons["Play offline"].invoke
            self.assertEqual(list(options), ["Jump timing", "Run speed", "Walk speed", "Traction",
                                             "Air drift", "Fall speeds", "Gravity and jump heights", "Jump momentum"])
            self.assertFalse(menu.winfo_manager())
            select()
            self.assertTrue(menu.winfo_manager())
            defaults = dict(auto_landing=True, jump_windows="0,0")
            menus = {c.args[2:]: c.args[1] for c in tk.OptionMenu.call_args_list}
            scope = menus[window.JUMP_SCOPES]
            landing = menus[tuple(LANDING)]
            self.assertEqual(scope.get(), "After nair")
            scope.set("All aerials")
            launch()
            play.assert_called_once_with(self.game, **defaults, dash=reference, aerial_window=True)
            play.reset_mock()
            landing.set("Nair \u00b7 manual / auto")
            launch()
            play.assert_not_called()
            landing.set("Stock")
            launch()
            play.assert_called_once_with(self.game, jump_windows="0,0", dash=reference, aerial_window=True)
            play.reset_mock()
            landing.set("Auto \u00b7 all aerials")
            scope.set("Stock")
            launch()
            play.assert_called_once_with(self.game, auto_landing=True, dash=reference)
            play.reset_mock()
            buttons["Save"].invoke()
            self.assertTrue(self.profile.settings()["stock_buffer"])
            buttons[window.NAME["legacy"]].invoke()
            self.assertEqual(scope.get(), "Stock")
            select()
            scope.set("After nair")
            for name, key in zip(options, ("movement", "run_speed", "walk_speed", "traction",
                                           "air_drift", "fall_speed", "gravity", "jump_momentum")):
                options[name].set(True)
                launch()
                expected = {"movement": reference} if key == "movement" else {"dash": reference, key: True}
                play.assert_called_once_with(self.game, **defaults, **expected)
                play.reset_mock()
                options[name].set(False)
            for field in options.values():
                field.set(True)
            scope.set("All aerials")
            launch()
            play.assert_called_once_with(self.game, **defaults, movement=reference, aerial_window=True,
                                         run_speed=True, walk_speed=True, traction=True, air_drift=True,
                                         fall_speed=True, gravity=True, jump_momentum=True)
            play.reset_mock()
            buttons["Save"].invoke()
            self.assertEqual(self.profile.settings(), dict(game=str(self.game), port=51420, jump_windows="0,0"))
            self.assertNotIn("params.txt", (self.profile.directory / "settings.json").read_text("utf-8"))
            select()  # Clear
            self.assertFalse(menu.winfo_manager())
            self.assertFalse(any(v.get() for v in options.values()))
            launch()
            play.assert_called_once_with(self.game, **defaults, aerial_window=True)
            play.reset_mock()
            # The controller menu belongs to the local preview. A later error
            # or a profile switch must hide the previous result.
            controller = {entry.kwargs["label"]: entry.kwargs["command"]
                          for entry in choices.add_command.call_args_list}
            row = b" 128 128 128 128 0 2 80 90 70 60 90 80 60 75 150 155\n"
            calibration = self.root / "ports.txt"
            calibration.write_bytes(b"4" + row + b"1" + row)
            tk.filedialog.askopenfilename.return_value = str(calibration)
            controller["GameCube · choose ports and check…"]()
            tk.filedialog.askopenfilename.return_value = ""
            controller["GameCube · choose ports…"]()
            play.return_value = "Local controller totals"
            launch()
            self.assertIs(play.call_args.kwargs["gc_check"], True)
            self.assertFalse(play.call_args.kwargs["gc_pads"].exists())
            choices.entryconfigure.assert_called_with("View last check…", state="normal")
            controller["View last check…"]()
            tk.messagebox.showinfo.assert_called_once_with("GameCube controller check",
                                                          "Local controller totals", parent=root)
            play.side_effect = Unavailable("Test error")
            launch()
            choices.entryconfigure.assert_called_with("View last check…", state="disabled")
            play.reset_mock(side_effect=True)
            tk.filedialog.askopenfilename.return_value = str(reference)
            select()
            for field in options.values():
                field.set(True)
            with patch.object(Profile, "connect") as peer, patch.object(Profile, "session") as session, \
                    patch.object(Profile, "boot") as boot, patch.object(Profile, "rollback") as rollback:
                buttons["Check peer"].invoke()
                buttons["Run peer simulation"].invoke()
                buttons["Check native boot"].invoke()
                buttons["Test local rollback"].invoke()
                peer.assert_called_once_with("51420", "", 0, "")
                session.assert_called_once_with("51420", "", 0, "", synthetic_pads=False)
                boot.assert_called_once_with(self.game)
                rollback.assert_called_once_with()
            buttons[window.NAME["vanilla"]].invoke()
            self.assertEqual(scope.get(), "Stock")
            self.assertFalse(menu.winfo_manager())
            self.assertFalse(any(v.get() for v in options.values()))
            launch()
            play.assert_called_once_with(self.game)
            play.reset_mock()
            buttons[window.NAME["legacy"]].invoke()
            self.assertEqual(scope.get(), "After nair")
            launch()
            play.assert_called_once_with(self.game, **defaults)

    def test_movement_options_are_independent_and_cleared_each_launch(self):
        path = self.root / "reference.txt"
        path.write_bytes(b"fixture")
        self.player.touch()
        cli = ["launcher", "--play-local", str(self.game)]
        features = {"run": "run_speed", "walk": "walk_speed", "traction": "traction",
                    "air-drift": "air_drift", "fall-speed": "fall_speed", "gravity": "gravity",
                    "jump-momentum": "jump_momentum"}
        for mask in range(256):
            mode = "movement" if mask & 1 else "dash"
            flags, selected = [], {mode: path}
            for i, (flag, key) in enumerate(features.items(), 1):
                if mask & (1 << i):
                    flags += ["--legacy-" + flag, "yes"]
                    selected[key] = True
            with patch.object(Profile, "play_local") as play, patch("builtins.print"):
                with patch.object(sys, "argv", [*cli, "--legacy-" + mode, str(path), *flags]):
                    client.main()
                play.assert_called_once_with(self.game, outfits=None, gc_pads=None,
                                             auto_landing=True, jump_windows="0,0", **selected)
                play.reset_mock()
                run_action(self.profile, "local", self.game, (), False, **selected)
                play.assert_called_once_with(self.game, **selected)
            with patch.object(client.subprocess, "run") as start:
                start.return_value.returncode = 0
                self.profile.play_local(self.game, self.root, **selected)
                command = start.call_args.args[0]
                for flag, key in features.items():
                    option = "--legacy-" + flag
                    self.assertEqual(command.count(option), int(key in selected))
                    if key in selected:
                        self.assertEqual(command[command.index(option) + 1], "yes")
        for flag, key in features.items():
            option = ["--legacy-" + flag, "yes"]
            for extras in (option, ["--legacy-dash", str(path), *option, *option],
                           ["--legacy-dash", str(path), *option, "--profile", "vanilla"]):
                with patch.object(sys, "argv", cli + extras), patch.object(sys, "stderr"), \
                        patch.object(Profile, "play_local") as play, self.assertRaises(SystemExit) as err:
                    client.main()
                self.assertEqual(err.exception.code, 2)
                play.assert_not_called()
            with self.assertRaises(Unavailable):
                self.profile.play_local(self.game, self.root, **{key: 1}, dash=path)
            with self.assertRaises(Unavailable):
                self.stock.play_local(self.game, self.root, **{key: True}, dash=path)

    def test_run_settings_require_exactly_one_private_movement_source(self):
        path = self.root / "private table.txt"
        path.write_bytes(b"local reference")
        self.player.touch()
        cli = ["launcher", "--play-local", str(self.game)]
        run = ["--legacy-run", "yes"]
        with patch.object(Profile, "play_local") as play, patch("builtins.print"):
            for mode in ("dash", "movement"):
                option = {mode: path}
                with patch.object(sys, "argv", [*cli, "--legacy-" + mode, str(path), *run]):
                    client.main()
                play.assert_called_once_with(self.game, outfits=None, gc_pads=None, **option,
                                             run_speed=True, jump_windows="0,0", auto_landing=True)
                play.reset_mock()
                run_action(self.profile, "local", self.game, (), False, **option, run_speed=True)
                play.assert_called_once_with(self.game, **option, run_speed=True)
                play.reset_mock()
            dash = ["--legacy-dash", str(path)]
            for args in ([*cli, *run], [*cli, *dash, *run, *run], [*cli, *dash, "--legacy-run", "no"],
                         [*cli, *dash, *run, "--legacy-movement", str(path)],
                         [*cli, *dash, *run, "--profile", "vanilla"],
                         ["launcher", "--boot-check", str(self.game), *dash, *run]):
                with patch.object(sys, "argv", args), patch.object(sys, "stderr"), self.assertRaises(SystemExit) as err:
                    client.main()
                self.assertEqual(err.exception.code, 2)
            play.assert_not_called()
        with patch.object(client.subprocess, "run") as start:
            start.return_value.returncode = 0
            for mode in ("dash", "movement"):
                self.profile.play_local(self.game, self.root, **{mode: path}, run_speed=True)
                command = start.call_args.args[0]
                self.assertEqual(command.count("--legacy-run"), 1)
                self.assertEqual(command[command.index("--legacy-run")+1], "yes")
                self.assertEqual(command[command.index("--legacy-"+mode)+1], str(path.resolve()))
                self.profile.play_local(self.game, self.root, **{mode: path})
                self.assertNotIn("--legacy-run", start.call_args.args[0])
            start.reset_mock()
            for invalid in (dict(run_speed=True), dict(run_speed=1, dash=path)):
                with self.assertRaises(Unavailable):
                    self.profile.play_local(self.game, self.root, **invalid)
            for task in ("save", "boot", "connect", "session"):
                with self.assertRaises(Unavailable):
                    run_action(self.profile, task, self.game, (), False, dash=path, run_speed=True)
            start.assert_not_called()

    def test_combined_movement_and_neutral_air_are_local_only(self):
        from launcher.window import LANDING
        self.assertEqual(set(LANDING.values()), {None, "all", "tags", *client.NEUTRAL_LANDING})
        self.assertEqual(len(LANDING), 3 + len(client.NEUTRAL_LANDING))
        for task in ("save", "boot", "connect", "session"):
            with self.assertRaises(Unavailable):
                run_action(self.profile, task, self.game, (), False, tag_landing=True)
        with self.assertRaises(Unavailable):
            run_action(self.profile, "local", self.game, (), False, tag_landing=True, aerial_window=True)
        path = self.root / "private table.txt"
        path.write_bytes(b"local reference")
        self.player.touch()
        cli = ["launcher", "--play-local", "game.wua"]
        move = ["--legacy-movement", str(path)]
        seat = ["--legacy-neutral-landing", "manual,auto"]
        with patch.object(Profile, "play_local") as play, patch("builtins.print"):
            with patch.object(sys, "argv", [*cli, *move, *seat]):
                client.main()
            play.assert_called_once_with(Path("game.wua"), outfits=None, gc_pads=None,
                                         movement=path, neutral_landing="manual,auto", jump_windows="0,0")
            run_action(self.profile, "local", "game.wua", (), False,
                       movement=str(path), neutral_landing="auto,manual")
            play.assert_called_with(Path("game.wua"), movement=path, neutral_landing="auto,manual")
            play.reset_mock()
            for args in ([*cli, *move, *move], [*cli, *seat, *seat], [*cli, *move, "--legacy-dash", str(path)],
                         [*cli, *seat, "--legacy-auto-landing", "yes"], [*cli, "--legacy-neutral-landing", "auto"],
                         [*cli, *move, "--profile", "vanilla"], [*cli, *seat, "--profile", "vanilla"],
                         ["launcher", "--session", "127.0.0.1:51420", *move], ["launcher", "--rollback-check", *seat]):
                with patch.object(sys, "argv", args), patch.object(sys, "stderr"), self.assertRaises(SystemExit) as exc:
                    client.main()
                self.assertEqual(exc.exception.code, 2)
            for task in ("boot", "session", "rollback", "save", "connect"):
                for opts in (dict(movement=path), dict(neutral_landing="auto,auto")):
                    with self.assertRaises(Unavailable):
                        run_action(self.profile, task, "game.wua", (), False, **opts)
            play.assert_not_called()
        with patch.object(client.subprocess, "run") as play:
            play.return_value.returncode = 0
            for pair in client.NEUTRAL_LANDING:
                self.profile.play_local(self.game, self.root, neutral_landing=pair, movement=path)
                command = play.call_args.args[0]
                self.assertEqual(command[command.index("--legacy-neutral-landing")+1], pair)
                self.assertEqual(command[command.index("--legacy-movement")+1], str(path.resolve()))
                self.assertNotIn("--legacy-dash", command)
                self.assertNotIn("--legacy-auto-landing", command)
            for profile in (self.profile, self.stock):
                profile.play_local(self.game, self.root)
                self.assertNotIn("--legacy-movement", play.call_args.args[0])
                self.assertNotIn("--legacy-neutral-landing", play.call_args.args[0])
            play.reset_mock()
            for profile, options in ((self.profile, dict(movement=path, dash=path)),
                                     (self.profile, dict(neutral_landing="auto,manual", auto_landing=True)),
                                     (self.profile, dict(neutral_landing="auto")),
                                     (self.profile, dict(movement=self.root)),
                                     (self.stock, dict(movement=path)), (self.stock, dict(neutral_landing="auto,auto"))):
                with self.assertRaises(Unavailable):
                    profile.play_local(self.game, self.root, **options)
            play.assert_not_called()

    def test_cpp_menu_save_to_native_jump_filter(self):
        compiler = shutil.which("clang++") or shutil.which("g++")
        if not compiler:
            self.skipTest("C++20 compiler required for menu and jump filter test")
        source = Path(__file__).with_name("tag_pilot.cpp").resolve()
        extra = dict(creationflags=client.FLAGS, stdin=subprocess.DEVNULL, check=True, timeout=60)
        subprocess.run([compiler, "-std=c++20", "-ffp-contract=off", "-I", str(client.ROOT / "runtime/ppc"),
                        str(source), "-o", str(self.player)], cwd=self.root, **extra)
        self.profile.prepare()
        subprocess.run([str(self.player), "save-menu", "."], cwd=self.profile.directory, **extra)
        for pair, masks in (("x,y", "4,8"), ("y,x", "8,4"), ("y,y", "8,8"), ("x,x", "4,4")):
            report = self.profile.play_local(self.game, self.root, jump_tags=("Left/Tag", "Right Tag"),
                                             jump_buttons=pair)
            name = report.split("Report in ")[-1].removesuffix(".")
            actual = (self.profile.directory / "reports" / name / "play.txt").read_text().strip()
            self.assertEqual(actual, masks + " 3,9 -> 0,1")
        for tags, override, expected in (
            (("Left/Tag", "Right Tag"), None, "3,9 -> 0,1"),
            (("Right Tag", "Left/Tag"), None, "9,3 -> 1,0"),
            (("", "Right Tag"), None, "0,9 -> 0,1"),
            (("Left/Tag", "Right Tag"), "5,5", "5,5 -> 1,1"),
        ):
            report = self.profile.play_local(self.game, self.root, jump_tags=tags, jump_windows=override)
            name = report.split("Report in ")[-1].removesuffix(".")
            self.assertEqual((self.profile.directory / "reports" / name / "play.txt").read_text().strip(), expected)
