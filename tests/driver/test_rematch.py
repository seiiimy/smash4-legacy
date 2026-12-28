"""What card_check --rematch, --rematch-result and the short forms ask of the game, and what they say about made-up pictures of it.
Run: python tests/driver/test_rematch.py
SPDX-License-Identifier: GPL-3.0-or-later"""
import contextlib
import functools
import hashlib
import io
from pathlib import Path
import struct
import sys
from unittest import mock
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.dont_write_bytecode = True
from test_card_check import Folder, card_check, evidence, log, screens, windows_file

LOOK = [int(f) for f in card_check.LOOK_SAMPLES.split(",")]
AFTER = [f for f in LOOK if f > card_check.REMATCH]
END = [int(f) for f in card_check.arguments(["x", "--rematch-result"])[1].pictures.split(",")]
UP = card_check.UP
BUTTONS = {"none", *"a b x y l r zl zr plus minus home up down left right sl sr".split()}


def paint(path, back, boxes, size=(320, 180)):
    w, h = size
    pixels = bytearray(bytes((*back, 255)) * (w * h))
    for x, y, wide, high, color in boxes:
        x, y, wide, high = x * w // 320, y * h // 180, wide * w // 320, high * h // 180
        for row in range(max(0, y), min(h, y + high)):
            pixels[(row * w + x) * 4:(row * w + x + wide) * 4] = bytes((*color, 255)) * wide
    path.parent.mkdir(exist_ok=True, parents=True)
    path.write_bytes(b"BM" + struct.pack("<I4xI", 54 + len(pixels), 54) + struct.pack("<IiiHH", 40, w, -h, 1, 32) + bytes(24) + bytes(pixels))


def tiles(seed, top, bottom):
    return [(x, y, 28, 16, tuple(60 + (seed * k + x * 7 + y * 13) * 37 % 190 for k in (1, 2, 3))) for y in range(top, bottom, 20) for x in range(4, 300, 32)]


def selection(frame):
    return (150, 190, 230), tiles(5, 24, 100) + [(10, 104, 70, 70, (40, 40, 200)), (90, 104, 70, 70, (200, 90, 40)), (100 + frame % 40, 60, 16, 20, (255, 255, 255))]


def stage_screen(frame):
    return (90, 60, 30), tiles(11, 10, 130) + [(200, 135, 100, 40, (20, 220, 220))]


def results(frame):
    return (30, 120, 60), tiles(17, 40, 170)


def first_results(frame):
    """Three views: the winner, the points and the way out. What they share is not enough to know them all by one."""
    return (30, 120, 60), tiles(17 if frame < 11000 else 23 if frame < 11450 else 31, 40, 170) + [(150 + frame % 40, 10, 16, 20, (255, 255, 255))]


def second_results(frame):
    """The same, as the A presses bring them. Before the first of those the winner stays."""
    return first_results(frame - card_check.LATER if frame > card_check.LATER + 10940 else 10850)


def black(frame):
    return (0, 0, 0), []


def match(frame, stage=0, still=False):
    t = 0 if still else frame
    floor = [(0, 30, 320, 65, (120, 50, 70)), (0, 150, 320, 8, (60, 60, 200)), (120, 90, 80, 6, (60, 200, 60))] if stage == 0 else [(20, 140, 280, 40, (90, 160, 90)), (0, 0, 320, 60, (230, 200, 150))]
    movers = [((t * 3) % 280, 120, 14, 24, (40, 160, 40)), (280 - (t * 5) % 270, 100, 14, 20, (180, 60, 60)), (270 + t % 20, 8, 20, 12, (255, 255, 255))]
    hud = [(72, 145, 24, 24, (90, 200, 250)), (98, 152, 14, 16, (240, 240, 240)), (112, 146, 20, 20, (20, 20, 120)),
           (192, 145, 24, 24, (200, 150, 90)), (218, 152, 14, 16, (240, 240, 240)), (232, 146, 20, 20, (160, 60, 30))]
    return (10, 10, 10) if stage == 0 else (200, 170, 120), floor + movers + hud


def known(frame):
    """The part of the route that somebody has seen."""
    return stage_screen(frame) if frame < 2600 else match(frame) if frame <= 10580 else results(frame) if frame < 12500 else selection(frame)


class Inputs(unittest.TestCase):
    def test_what_the_real_run_proved_stays_as_it_was(self):
        both = card_check.timed_inputs(True)
        start = both[:both.index("\n12900 ") + 1]
        self.assertEqual(hashlib.sha256(start.encode()).hexdigest(), "20419b8cbc8080be27049ca8f9272645f98117c652e8d9e7a5256ed0ad781f40")
        self.assertTrue(start.startswith(card_check.timed_inputs()))

    def test_no_press_that_could_undo_the_second_match(self):
        """at + 230 is the earliest a clock can start. A Plus after it pauses, and B leaves the stage screen."""
        for text, at in ((card_check.timed_inputs(True), card_check.REMATCH), (card_check.short_inputs(), card_check.SHORT)):
            added = [line.split() for line in text.splitlines()[1:] if int(line.split()[0]) >= at]
            presses = [int(line[0]) for line in added if "plus" in line[3]]
            self.assertEqual(presses, [at, at + 160])
            self.assertLess(presses[-1] + 8, at + 230)
            self.assertEqual({line[3] for line in added}, {"plus", "a", "none"})
            first = min(int(line[0]) for line in added if line[3] == "a")
            self.assertGreater(first, at + 57, "the stage screen comes at + 58")

    def test_the_way_from_the_selection_is_the_one_of_the_first_match(self):
        replay = (card_check.ROOT / "tools/native-preview/GamePad-Pro.txt").read_text().splitlines()[1:]
        first = [(int(line.split()[0]) - 2410, line.split()[1:]) for line in replay if 2410 <= int(line.split()[0]) < 3190]
        again = [(int(line.split()[0]) - 7000, line.split()[1:]) for line in card_check.start_again(7000)]
        self.assertEqual(again[:len(first) - 4], [x for x in first if x[0] not in (40, 46)])
        self.assertEqual({x[0] for x in first} - {x[0] for x in again}, {40, 46})

    def test_the_game_can_read_them(self):
        for text in (card_check.timed_inputs(True), card_check.timed_inputs(True, True), card_check.short_inputs()):
            lines = text.splitlines()
            self.assertEqual(lines[0], "s4 input script 1")
            frames, held = [], {}
            for line in lines[1:]:
                frame, player, kind, buttons, *sticks = line.split()
                frames.append(int(frame))
                held[player] = buttons, *sticks
                self.assertEqual((kind, len(sticks)), ({"1": "gamepad", "2": "pro"}[player], 6))
                self.assertTrue(set(buttons.split("+")) <= BUTTONS and all(-100 <= int(v) <= 100 for v in sticks), line)
            self.assertEqual(frames, sorted(frames))
            self.assertEqual(set(held.values()), {("none",) + ("0",) * 6})

    def test_the_end_changes_nothing_that_earlier_runs_did(self):
        """Up to frame 14600 every byte is the one of the runs that are already there, so they can be compared frame by frame."""
        both, end = card_check.timed_inputs(True), card_check.timed_inputs(True, True)
        self.assertEqual(hashlib.sha256(both.encode()).hexdigest(), "ae06e4558f944002f155adf687a3161061e5231514cdba8f00d2be582aa26fa0")
        self.assertTrue(end.startswith(both))
        self.assertGreater(min(int(line.split()[0]) for line in end[len(both):].splitlines()), 14600)
        self.assertEqual(card_check.timed_inputs(False, True), card_check.timed_inputs())

    def test_when_the_time_is_up(self):
        """Four readings of the second clock agree on its start to a frame, and the first match on what follows from one."""
        for frame, seconds in ((13430, 119.33), (13540, 117.50), (13650, 115.66), (14600, 99.83)):
            self.assertAlmostEqual(frame - (120 - seconds) * 60, evidence.REMATCH["clock"], delta=0.7)
        self.assertEqual(UP, evidence.REMATCH["clock"] + 7200)
        pauses = [int(line.split()[0]) for line in card_check.timed_inputs().splitlines()[1:] if "plus" in line and int(line.split()[0]) > 2903]
        self.assertEqual(pauses, [3190, 3400, 3460, 3650])
        first = 2903 + 7200 + (3400 - 3190) + (3650 - 3460)
        self.assertTrue(10440 < first < evidence.REMATCH["over"], first)
        self.assertEqual(dict((name, last) for name, _, last in card_check.PARTS)["first match"], first - 1)

    def test_what_is_pressed_at_the_end(self):
        text = card_check.timed_inputs(True, True)
        end = [line.split() for line in text[len(card_check.timed_inputs(True)):].splitlines()]
        presses = lambda button, player: [int(l[0]) for l in end if button in l[3].split("+") and l[1] == player]
        self.assertEqual({b for l in end for b in l[3].split("+")}, {"a", "b", "none"}, "a Plus pauses, or starts a third match")
        self.assertLess(max(presses("b", "1") + presses("b", "2")), UP, "on the selection B goes back")
        first = min(f for f in presses("a", "1") if f > UP)
        self.assertGreater(first - UP, 900, "a sudden death needs room")
        leaving = [f - first for f in presses("a", "1") if f >= first]
        self.assertEqual(leaving[:10], [f - 10940 for f in (10940, 11200, 11500, 11840, *range(12180, 12800, 120))], "as in the first match")
        self.assertEqual(presses("a", "2")[-20:], presses("a", "1")[-20:], "then both at once")
        for line in end:                                                    # from the first A on it can be the selection
            self.assertTrue(int(line[0]) < first or line[4:] == ["0"] * 6, line)
        # In no stretch of 300 frames nobody moves, until the time is up
        busy = [int(l[0]) for l in end if (l[3] != "none" or l[4] != "0") and int(l[0]) < UP]
        self.assertLess(max(b - a for a, b in zip([14600] + busy, busy + [UP])), 300)

    def test_the_two_do_not_tie_on_purpose(self):
        """In the last 40 seconds only the second player runs, always to the same side."""
        end = [line.split() for line in card_check.timed_inputs(True, True).splitlines()[1:] if 18000 <= int(line.split()[0]) < UP]
        self.assertEqual({l[4] for l in end if l[1] == "1"}, {"0"})
        self.assertEqual({l[4] for l in end if l[1] == "2"}, {"0", "100"})
        self.assertGreater(sum(l[4] == "100" for l in end), 15)

    def test_the_short_one_quits_from_the_pause(self):
        lines = card_check.short_inputs().splitlines()
        replay = (card_check.ROOT / "tools/native-preview/GamePad-Pro.txt").read_text().splitlines()
        pause = replay.index("3198 1 gamepad none 0 0 0 0 0 0") + 1
        self.assertEqual(lines[:pause], replay[:pause])
        self.assertEqual([line.split()[3] for line in lines[pause:pause + 3]], ["l+r+a", "l+r+a+plus", "none"], "Plus must come last")
        self.assertEqual(evidence.stretches("\n".join(lines), 2940, 3199), [("PLAYING", 2940, 3189)])


class Options(unittest.TestCase):
    def ask(self, *given):
        with contextlib.redirect_stdout(io.StringIO()) as said:
            _, args, samples = card_check.arguments(["private/complete", "x.wua", *given])
        return args, samples, said.getvalue()

    def test_one_option_is_enough_to_look(self):
        args, samples, _ = self.ask("--rematch-look")
        self.assertTrue(args.timed_match and args.rematch and args.gamepad and args.sample_only)
        self.assertEqual((args.frames, samples), (14601, LOOK))
        self.assertEqual(samples, sorted(samples))
        for f in (12600, 12880, 12900, 2940, 3050, 3160, 14600):
            self.assertIn(f, samples)

    def test_the_experiment_changes_nothing_else(self):
        args, samples, _ = self.ask("--rematch-short-untried")
        self.assertTrue(args.rematch and args.gamepad and args.sample_only and not args.timed_match)
        self.assertEqual((args.frames, samples[-1], samples), (6521, 6520, sorted(samples)))
        self.assertLess(args.frames, 14601 / 2)
        args, samples, _ = self.ask("--timed-match")
        self.assertEqual((args.frames, args.rematch, args.black, args.match_end), (12101, False, [], 10499))
        self.assertEqual(",".join(map(str, samples)), card_check.MATCH_SAMPLES)
        args, samples, _ = self.ask()
        self.assertEqual((args.frames, ",".join(map(str, samples))), (3530, card_check.SHOWN))

    def test_the_end_alone_draws_some_pictures(self):
        args, samples, _ = self.ask("--rematch-result")
        self.assertTrue(args.timed_match and args.rematch and args.gamepad and args.sample_only)
        self.assertEqual((args.frames, samples), (25501, END))
        self.assertEqual(samples, sorted(set(samples)))
        self.assertTrue({*LOOK, 10650, 10850, 11100, 11400, 11800} <= set(samples), "everything the earlier look has")
        self.assertLess(max(b - a for a, b in zip(samples, samples[1:]) if a >= 20300), 401)
        # The way back is seen at the same moments as in the first match, and after an odd and an even number of late presses
        self.assertTrue({f + card_check.LATER for f in (11100, 11400, 11800, 12100, 12600, 12880)} <= set(samples))
        late = [int(l.split()[0]) for l in card_check.timed_inputs(True, True).splitlines()[1:] if " 1 gamepad a " in l and int(l.split()[0]) > 23800]
        self.assertEqual({sum(p < f for p in late) % 2 for f in samples if f > late[0]}, {0, 1})
        self.assertLess(late[-1] + 10, samples[-1])

    def test_the_end_with_every_frame(self):
        args, samples, _ = self.ask("--timed-match", "--rematch", "--rematch-result")
        self.assertEqual((args.frames, args.sample_only, args.gamepad, args.black), (25501, False, False, [(UP + 1, 25501)]), "black only after the time is up")
        self.assertEqual(samples, sorted(set(samples)))
        whole = self.ask("--timed-match", "--rematch")[1]
        self.assertEqual(samples[:len(whole)], whole)
        self.assertEqual(vars(self.ask("--timed-match", "--rematch-result")[0]), vars(args))

    def test_a_full_rematch_excuses_no_black_picture(self):
        args, samples, _ = self.ask("--timed-match", "--rematch")
        self.assertEqual((args.frames, args.black, args.sample_only), (14601, [], False))
        self.assertTrue(set(LOOK[LOOK.index(12600):]) <= set(samples))

    def test_pictures_to_compare_with_are_never_forgotten(self):
        _, samples, said = self.ask("--timed-match", "--rematch", "--sample-only", "--pictures", "14400,14600,12880")
        self.assertEqual(samples, [2940, 3050, 3160, 12600, 12880, 14400, 14600])
        self.assertIn("Pictures added to know the screens of the rematch by: 12600, 2940, 3050, 3160", said)
        _, samples, said = self.ask("--rematch-result", "--pictures", "21000,24000")
        self.assertEqual(samples, [2940, 3050, 3160, 10650, 10850, 11100, 11400, 11800, 12600, 12880, 21000, 24000])

    def test_the_light_alone_and_with_the_end(self):
        short, samples, _ = self.ask("--light-check")
        both, all_samples, _ = self.ask("--light-check", "--rematch-result")
        self.assertEqual((short.frames, both.frames), (13764, 25501), "alone it ends after the last window")
        self.assertEqual(short.windows, ((2673, 3190), (5400, 6000), (13163, 13763)))
        self.assertEqual(both.windows, short.windows)
        for args in (short, both):
            self.assertTrue(args.timed_match and args.rematch and args.gamepad and args.sample_only)
        self.assertEqual((short.rematch_result, both.rematch_result), (False, True))
        self.assertTrue(set(END) <= set(all_samples), "nothing of --rematch-result gets lost")
        def drawn(samples, end):
            return {f for a, b in short.windows for f in range(a - short.warm_up, b + 1)} | {f - n for f in samples for n in range(3) if f - n < end}
        self.assertEqual(drawn(samples, 13764), {f for f in drawn(all_samples, 25501) if f < 13764}, "both draw the same frames, so only the clears can tell them apart")
        self.assertEqual((len(drawn(samples, 13764)), len(drawn(all_samples, 25501))), (1945, 2059))
        for a, b in short.windows:
            inside = [f for f in samples if a <= f <= b]
            self.assertGreaterEqual(len(inside), 10)
            self.assertLessEqual(max(y - x for x, y in zip(inside, inside[1:])), 70)
        self.assertEqual(card_check.SECOND_SHOWN - short.warm_up, 12900 + 2613 - 2410, "the warm-up begins on the black screen, like 2613 in the first match")
        plain, before, _ = self.ask("--rematch-result")
        self.assertEqual((plain.windows, before), ((), END), "without it nothing changes")

    def test_windows_on_any_route(self):
        args, samples, _ = self.ask("--draw-from-to", "2673-3190,3440-3500")
        self.assertEqual((args.windows, args.frames, args.sample_only, samples), (((2673, 3190), (3440, 3500)), 3530, False, [2760, 2940, 3050, 3160]), "pictures outside are not taken")
        args, samples, _ = self.ask("--draw-from-to", "2673-3190", "--sample-only")
        self.assertEqual(",".join(map(str, samples)), card_check.SHOWN)
        args, samples, _ = self.ask("--timed-match", "--rematch", "--draw-from-to", "2673-3190", "--warm-up", "90")
        self.assertTrue(args.sample_only and args.warm_up == 90 and 12600 in samples, "the screens are known by pictures outside")
        args, samples, _ = self.ask("--rematch-result", "--draw-from-to", "2673-3190")
        self.assertEqual((args.frames, samples), (25501, END))

    def test_what_does_not_go_together(self):
        for given in (["--light-check", "--timed-match"], ["--light-check", "--draw-from-to", "5-9"], ["--light-check", "--script", "x"], ["--light-check", "--rematch-look"], ["--light-check", "--fixture"],
                      ["--light-check", "--frames", "13763"], ["--draw-from-to", "9-5"], ["--draw-from-to", "5-9,9-12"], ["--draw-from-to", "20-30,5-9"], ["--draw-from-to", "3000-3530"], ["--draw-from-to", "5-9"],
                      ["--warm-up", "50"], ["--same-light-as", "x"], ["--clear-signed-scene", "--no-scene-clears"], ["--rematch"], ["--rematch-look", "--timed-match"], ["--rematch-look", "--script", "x"], ["--rematch-look", "--fixture"],
                      ["--rematch-look", "--rematch-short-untried"], ["--rematch-result", "--rematch-look"], ["--rematch-result", "--script", "x"],
                      ["--rematch-result", "--rematch-short-untried"], ["--rematch-result", "--fixture"], ["--rematch-result", "--rematch"]):
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                self.ask(*given)


class RepeatedPictures(Folder):
    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        # Repeated BMPs are common across frames, screens and scenarios.
        # Read every file. Reuse only byte-identical decodes and pure color
        # comparisons, never paths, classifications, verdicts or row data.
        seen, small = {}, evidence.Small

        def once(path):
            data = path.read_bytes()
            if data not in seen:
                if len(seen) >= 96:
                    seen.clear()
                seen[data] = small(path)
            return seen[data]

        alike = functools.lru_cache(maxsize=384)(small.alike)
        cls.addClassCleanup(alike.cache_clear)
        for target, name, value in ((small, "alike", alike), (evidence, "Small", once)):
            patch = mock.patch.object(target, name, value)
            patch.start()
            cls.addClassCleanup(patch.stop)


class Judge(RepeatedPictures):
    def judge(self, shown, samples=LOOK, pad=None, rows=None, route=evidence.REMATCH, before=known):
        for f in samples:
            for screen, what in (("tv", shown), ("gamepad", pad or shown)):
                scene = (what if f > route["again"] else before)(f)
                if scene:
                    paint(self.at / f"pictures/{f}-{screen}.bmp", *scene)
        kind, lines, first = evidence.judge_rematch(self.at, rows, samples, route)
        return kind, "\n".join(lines), first

    def test_a_second_match(self):
        kind, said, first = self.judge(lambda f: stage_screen(f) if f < 13100 else match(f))
        self.assertEqual((kind, first), ("a match", None), said)
        self.assertIn("12980: tv the stage screen (100%), gamepad the stage screen (100%)", said)
        self.assertIn("hint: a match like the first one, moving in 10 pictures in a row from 13250 on. Look at 13250, 13430, 13540 and 14600", said)

    def test_on_another_stage(self):
        kind, said, first = self.judge(lambda f: match(f, stage=1))
        self.assertEqual((kind, first), ("a match", None), said)

    def test_never_left_the_selection(self):
        kind, said, first = self.judge(selection)
        self.assertEqual((kind, first), ("the selection", (12980, "still on the selection in every picture of the rematch")), said)

    def test_match_evidence_must_be_consecutive(self):
        kind, said, first = self.judge(lambda f: match(f) if f in (13430, 13650, 13955) else stage_screen(f))
        self.assertIsNotNone(first, said)
        self.assertNotEqual(kind, "a match", said)

    def test_missing_pictures_break_the_run(self):
        kind, said, first = self.judge(lambda f: match(f) if f in (13430, 13650, 13955) else None)
        self.assertIsNotNone(first, said)
        self.assertNotEqual(kind, "a match", said)

    def test_old_pictures_break_the_run(self):
        rows = {f: {s: ("old" if f in AFTER and f not in (13430, 13650, 13955) else "new", 1, 1)
                    for s in ("tv", "gamepad")} for f in LOOK}
        kind, said, first = self.judge(match, rows=rows)
        self.assertIsNotNone(first, said)
        self.assertNotEqual(kind, "a match", said)

    def test_other_ways_to_get_stuck(self):
        for scene, want, words in ((lambda f: black(f) if f > 13000 else selection(f), ("black", 13010), "black to the end"),
                                   (lambda f: stage_screen(f) if f > 13000 else selection(f), ("the stage screen", 13010), "ends in the stage screen"),
                                   (lambda f: selection(f) if f > 13300 or f < 13000 else black(f), ("the selection", 13430), "ends in the selection"),
                                   (lambda f: results(f) if f > 13000 else selection(f), ("unclear", 13010), "nothing after the selection looks like the first match"),
                                   (lambda f: (results(f)[0], results(f)[1] + match(f)[1][-6:-4]) if f > 13000 else selection(f), ("unclear", 13010), "nothing after the selection"),
                                   (lambda f: match(f, still=True), ("standing still", 12980), "not moving"),
                                   (lambda f: match(f) if f > 14300 else black(f), ("standing still", 14400), "like a match in 2 pictures")):
            kind, said, first = self.judge(scene)
            self.assertEqual((kind, first[0]), want, said)
            self.assertIn(words, first[1])

    def test_the_first_match_going_on_is_not_a_second_one(self):
        route = card_check.SHORT_ROUTE
        samples = [int(f) for f in card_check.SHORT_SAMPLES.split(",")]
        seen = lambda f: selection(f) if f < 2400 else stage_screen(f) if f < 2600 else match(f)
        kind, said, first = self.judge(match, samples, route=route, before=seen)
        self.assertNotEqual(kind, "a match", said)
        self.assertIsNotNone(first)
        kind, said, first = self.judge(lambda f: selection(f) if f >= 6000 else match(f), samples, route=route, before=seen)
        self.assertIsNotNone(first, "a later selection cannot turn an earlier match into a rematch: " + said)
        kind, said, first = self.judge(match, samples, route=route, before=lambda f: selection(f) if f > 4300 else seen(f))
        self.assertEqual((kind, first), ("a match", None), said)

    def test_the_two_screens_must_not_disagree(self):
        kind, said, first = self.judge(match, pad=selection)
        self.assertEqual((kind, first[0]), ("unclear", 12980), said)

    def test_an_old_picture_is_no_evidence(self):
        old = {f: {s: ("old" if f > 13300 else "new", 1, 1) for s in ("tv", "gamepad")} for f in LOOK}
        kind, said, _ = self.judge(match, rows=old)
        self.assertEqual(kind, "a match", said)                 # 12980, 13010, 13080 and 13250 are new
        for f in AFTER[2:]:
            old[f] = dict(old[14600])
        self.assertEqual(self.judge(match, rows=old)[0], "standing still")
        for f in AFTER:
            old[f] = dict(old[14600])
        self.assertEqual(self.judge(match, rows=old)[2], (12900, "no picture of the rematch"))

    def test_without_known_screens_nothing_is_said(self):
        for samples in ([f for f in LOOK if f > 12000], [f for f in LOOK if f < 12000 or f > 12900]):
            self.setUp()
            kind, said, first = self.judge(match, samples)
            self.assertEqual((kind, first), ("nothing", (12900, "the rematch cannot be judged from these pictures")), said)
            self.assertIn("It needs good pictures of the selection (12600, 12880) and a match (", said)
        self.setUp()
        self.assertEqual(self.judge(match, before=match)[0], "nothing", "all screens alike")

    def test_alone_on_a_run_that_was_stopped(self):
        self.judge(match, [f for f in LOOK if f <= 12880] + [11400])
        with contextlib.redirect_stdout(io.StringIO()) as said:
            self.assertEqual(evidence.main([str(self.at), "--rematch"]), 1)
        self.assertIn("REMATCH 2940: tv a match (100%), gamepad a match (100%)", said.getvalue())
        self.assertIn("REMATCH 11400: tv something else, gamepad something else", said.getvalue())
        self.assertIn("REMATCH hint: no picture after frame 12900", said.getvalue())
        self.judge(match)
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(evidence.main([str(self.at), "--rematch"]), 0)
        for wrong in ([str(self.at)], [str(self.at), str(self.at), "--rematch"]):
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                evidence.main(wrong)


def ending(after, up=UP, stage=1):
    """known() with other results, then the second match up to a frame and what comes after it."""
    def shown(frame):
        if frame <= 12900:
            return first_results(frame) if 10580 < frame < 11900 else known(frame)
        return stage_screen(frame) if frame < 13100 else match(frame, stage) if frame <= up else after(frame)
    return shown


def back(frame):
    """Results, some black, and the selection."""
    return second_results(frame) if frame < 22700 else black(frame) if frame < 23000 else selection(frame)


class TheEnd(RepeatedPictures):
    def judge(self, shown, samples=END, pad=None, rows=None):
        for f in samples:
            for screen, what in (("tv", shown), ("gamepad", pad or shown)):
                paint(self.at / f"pictures/{f}-{screen}.bmp", *what(f))
        kind, lines, first = evidence.judge_result(self.at, rows, samples)
        return kind, "\n".join(lines), first

    def test_results_and_the_selection(self):
        kind, said, first = self.judge(ending(back, UP + 20))
        self.assertEqual((kind, first), ("the results", None), said)
        self.assertIn("20737: tv the results (100%), gamepad the results (100%)", said)
        self.assertIn("22950: tv black, gamepad black", said)
        self.assertIn("hint: the second match ended, 13 pictures from 20650 on look like the first results, and the selection came back by 23010. Look at 20607, 20650, 22650, 23010", said)
        self.assertNotIn("sudden death", said)

    def test_a_tie_and_sudden_death(self):
        def after(until, then):
            return lambda f: black(f) if f < UP + 250 else match(f, stage=1) if f < until else then(f)
        for until, then in ((21500, back), (23600, lambda f: first_results(10850) if f < 24100 else first_results(11800) if f < 24500 else selection(f))):
            kind, said, first = self.judge(ending(after(until, then)))
            self.assertEqual((kind, first), ("the results", None), said)
            self.assertIn("although the time was up at 20590: sudden death, it seems", said)
            self.assertIn("and the selection came back by", said)
        kind, said, first = self.judge(ending(after(10 ** 9, back)))
        self.assertEqual((kind, first[0]), ("a match", 20860), said)

    def test_it_stays_in_the_match(self):
        kind, said, first = self.judge(ending(back, 10 ** 9))
        self.assertEqual((kind, first), ("a match", (20860, "still in a match at the end, although the time was up at 20590")), said)
        kind, said, first = self.judge(ending(back), [f for f in END if f <= 20300])
        self.assertEqual((kind, first), ("a match", (20300, "the last picture is 20300, and the time of the second match is up at 20590")), said)

    def test_paused(self):
        kind, said, first = self.judge(ending(lambda f: match(17000, 1), 17000))
        self.assertEqual((kind, first), ("standing still", (17500, "the second match stands still to the end: paused, or something else")), said)

    def test_black(self):
        kind, said, first = self.judge(ending(black))
        self.assertEqual((kind, first), ("black", (20607, "black to the end after the second match")), said)
        self.assertIn("Look at 20607, 20650, 20737, 20860", said)

    def test_results_without_the_selection(self):
        for end, words in ((second_results, "the results"), (lambda f: black(f) if f > 22700 else second_results(f), "black"), (lambda f: stage_screen(f) if f > 22700 else second_results(f), "the stage screen")):
            kind, said, first = self.judge(ending(end))
            self.assertEqual((kind, first), ("the results", (25500, "the results came, and the selection after them did not: the run ends in " + words)), said)

    def test_results_before_time_expires_do_not_confirm_a_full_match(self):
        kind, said, first = self.judge(ending(lambda f: second_results(f) if f < 19500 else selection(f), 17500))
        self.assertIsNotNone(first, said)
        self.assertNotIn("hint: the second match ended,", said)

    def test_other_ends(self):
        other = lambda f: ((200, 40, 40), tiles(41, 40, 170))
        kind, said, first = self.judge(ending(lambda f: other(f) if f < 23000 else selection(f)))
        self.assertEqual((kind, first[0]), ("the selection", 20607), said)
        self.assertIn("another winner, or a picture that is wrong", first[1])
        kind, said, first = self.judge(ending(other))
        self.assertEqual((kind, first), ("unclear", (20607, "the second match ended, and nothing after it looks like the first results or the selection")), said)
        def some(f):                                                      # a few boxes are at the same place, that is all
            back, boxes = first_results(10850)
            return other(f)[0], boxes[:30] + other(f)[1][30:]
        kind, said, first = self.judge(ending(some))
        self.assertEqual((kind, first[0]), ("unclear", 20607), said)
        kind, said, first = self.judge(ending(lambda f: selection(f) if f < 21700 else second_results(f)))
        self.assertEqual((kind, first[0]), ("the results", 25500), "a selection before the results is not the one after them: " + said)
        kind, said, first = self.judge(lambda f: ending(back)(f) if f <= 12900 else selection(f))
        self.assertEqual((kind, first), ("unclear", (12980, "no second match to see the end of")), said)

    def test_the_first_results_must_be_known(self):
        for scene in (selection, black, match):                              # what those frames show if that match went another way
            kind, said, first = self.judge(lambda f: scene(f) if 10580 < f < 11900 else ending(back)(f))
            self.assertEqual((kind, first), ("nothing", (UP, "the end of the second match cannot be judged from these pictures")), said)
        self.setUp()
        self.assertEqual(self.judge(ending(back), [f for f in END if not 10580 < f < 11900])[0], "nothing")

    def test_an_old_picture_is_no_evidence(self):
        rows = {f: {s: ("old" if f > UP else "new", 1, 1) for s in ("tv", "gamepad")} for f in END}
        kind, said, first = self.judge(ending(back), rows=rows)
        self.assertEqual((kind, first[0]), ("a match", 20560), said)

    def test_the_gamepad_may_show_something_else(self):
        kind, said, first = self.judge(ending(back), pad=lambda f: ending(back)(f) if not UP < f < 23000 else ((9, 9, 90), tiles(3, 60, 100)))
        self.assertEqual((kind, first), ("the results", None), said)

    def test_alone_on_an_earlier_run(self):
        self.judge(ending(back))
        with contextlib.redirect_stdout(io.StringIO()) as said:
            self.assertEqual(evidence.main([str(self.at), "--rematch-result"]), 0)
        self.assertIn("REMATCH END hint: the second match ended", said.getvalue())
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(evidence.main([str(self.at), "--rematch"]), 0, "it goes on moving long after three pictures")
        self.judge(ending(black))
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(evidence.main([str(self.at), "--rematch-result"]), 1)
        for wrong in ([str(self.at), str(self.at), "--rematch-result"], [str(self.at), "--rematch", "--rematch-result"]):
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                evidence.main(wrong)


class Verdict(RepeatedPictures):
    def run_it(self, shown, *given, change=lambda run: None, whole=False):
        """main() with a made-up program in place of the game."""
        private = self.at / "private"
        for name in ("complete/build/game/build.ninja", "complete/generated/image.bin", "x.wua"):
            self.file("private/" + name, "")

        def play(command, cwd, stdout, **given_to_it):
            value = lambda name: command[command.index(name) + 1]
            frames, samples = int(value("--frames")), [int(f) for f in value("--pictures").split(",")]
            near = {f - n for f in samples for n in range(3)}
            (cwd / "frames.txt").write_text(log(frames))
            (cwd / "screens.txt").write_text(screens(frames, keep=near.__contains__ if "--sample-only" in command else lambda f: True))
            self.command, self.environment = command, given_to_it.get("env")
            if "--draw-from-to" in command:                                      # like the real one: windows, their warm-up, and what it says of both
                windows, on = [tuple(map(int, w.split("-"))) for w in value("--draw-from-to").split(",")], self.environment.get("S4_SCENE_CLEARS") != "0"
                (cwd / "screens.txt").write_text(screens(frames, keep=(near | {f for a, b in windows for f in range(a - 60, b + 1)}).__contains__))
                (cwd / "windows.txt").write_text(windows_file(windows, [b - a for a, b in windows] if on else [0] * len(windows), on=int(on)))
                (cwd / "times.txt").write_text(evidence.TIMES + "\n" + "".join(f"{f} {9 if a < 13000 else 21}.000 5.000 3.000 1.000\n" for a, b in windows for f in range(a, b + 1)))
            for f in samples:
                for screen in ("tv", "gamepad"):
                    paint(cwd / f"pictures/{f}-{screen}.bmp", *(shown if f > 12900 or whole else known)(f))
            stdout.write(b"drawing on A Card\nDRAWN 9 of 9 draws, x\n")
            change(cwd)
            return mock.Mock(returncode=0)
        argv = ["card_check", str(private / "complete"), str(private / "x.wua"), *given]
        with contextlib.redirect_stdout(io.StringIO()) as said, mock.patch.object(sys, "argv", argv), mock.patch.object(card_check.Path, "cwd", return_value=self.at), \
                mock.patch.object(card_check, "build", return_value=self.at / "headless"), mock.patch.object(card_check.subprocess, "run", side_effect=play):
            return card_check.main(), said.getvalue()

    def runs(self):
        return {p.name for p in (self.at / "private").glob("card-check-*")}

    def test_one_run_with_the_clears_and_a_short_one_without(self):
        code, said = self.run_it(ending(back), "--light-check", "--rematch-result", whole=True)
        self.assertEqual(code, 0, said)
        for words in ("REMATCH hint: a match like the first one", "REMATCH END hint: the second match ended", "DIAGNOSTIC ONLY", "2059 frames in all",
                      "SPEED NOT OPTIMIZED game, so its own part is far too slow, window, frames 2673-3190: p50 9.00", "window, frames 13163-13763: p50 21.00", "601 of 601 above 16.67 ms (100.0%), at most 601 in a row",
                      "WINDOW PLAYING 2940-3189, tv: 250 frames", "WINDOW PLAYING 5400-6000, tv: 601 frames", "WINDOW PLAYING 13430-13763, tv: 334 frames", "switched on"):
            self.assertIn(words, said)
        self.assertEqual(self.command[self.command.index("--frames") + 1], "25501")
        self.assertNotIn("LIGHT ", said)
        first, = self.runs()
        whole = (self.at / "private" / first / "extended.txt").read_text()
        without = "--light-check", "--no-scene-clears", "--same-light-as", str(self.at / "private" / first)
        code, said = self.run_it(known, *without, change=lambda run: self.assertEqual((run / "extended.txt").read_text(), whole, "the same inputs"))
        self.assertEqual(code, 1, "the second match never starts in that one: " + said)
        self.assertIn("REMATCH hint: still on the selection", said)
        self.assertIn("LIGHT hint: ", said)
        code, said = self.run_it(ending(back), *without, whole=True)
        self.assertEqual(code, 0, said)
        for words in ("LIGHT scene clears: 1717 in the run with them, 0 in the one without", "LIGHT hint: the light stays right without the clears, in every sample of 2673-3190, 5400-6000, 13163-13763",
                      "frames 0 to 13763, 13764 of 25501 here and 13764 in the reference", "1945 frames in all", "switched off", "DIAGNOSTIC ONLY"):
            self.assertIn(words, said)
        self.assertEqual((self.command[self.command.index("--frames") + 1], self.environment["S4_SCENE_CLEARS"]), ("13764", "0"))
        self.assertNotIn("REMATCH END", said)
        washed = lambda f: ((255, 255, 255), []) if 5700 < f <= 6000 else ending(back)(f)
        code, said = self.run_it(washed, *without, whole=True)
        self.assertEqual(code, 1, said)
        self.assertIn("First failure: frame 5740: the light goes white from frame 5740 without the clears", said)
        code, said = self.run_it(ending(back), "--light-check", "--same-light-as", str(self.at / "private" / first), whole=True)
        self.assertIn("LIGHT not judged: the run that should have no clears had them on", said)
        self.assertEqual(code, 1, said)

    def test_a_good_look_is_only_a_diagnostic(self):
        code, said = self.run_it(lambda f: black(f) if f < 13200 else match(f), "--rematch-look")
        self.assertEqual(code, 0, said)
        self.assertIn("REMATCH hint: a match like the first one, moving in 10 pictures in a row from 13250 on", said)
        self.assertIn("DIAGNOSTIC ONLY", said)
        self.assertNotIn("PASS", said)

    def test_a_selection_that_stays_fails_the_run(self):
        for given in (["--rematch-look"], ["--timed-match", "--rematch"]):
            code, said = self.run_it(selection, *given)
            self.assertEqual(code, 1, said)
            self.assertIn("First failure: frame 12980: still on the selection in every picture of the rematch", said)
            self.assertIn("NOT YET", said)

    def test_a_good_rematch_excuses_no_other_failure(self):
        cut = lambda run: (run / "frames.txt").write_text(log(14601, end="", keep=lambda f: f < 14000))
        code, said = self.run_it(match, "--timed-match", "--rematch", change=cut)
        self.assertIn("REMATCH hint: a match like the first one", said)
        self.assertEqual(code, 1, said)
        self.assertIn("First failure: the run: it does not say complete", said)
        self.assertNotIn("PASS", said)
        code, said = self.run_it(match, "--timed-match", "--rematch")
        self.assertEqual(code, 0, said)
        code, said = self.run_it(lambda f: black(f) if f == 13250 else match(f), "--timed-match", "--rematch")
        self.assertEqual(code, 1, said)
        self.assertIn("frame 13250: tv picture is blank", said)

    def test_the_end_of_the_second_match(self):
        code, said = self.run_it(ending(back), "--rematch-result", whole=True)
        self.assertEqual(code, 0, said)
        self.assertIn("REMATCH hint: a match like the first one", said)
        self.assertIn("REMATCH END hint: the second match ended", said)
        self.assertIn("DIAGNOSTIC ONLY", said)
        self.assertNotIn("PASS", said)
        self.assertNotIn("SPEED", said, "some pictures have no speed")
        code, said = self.run_it(ending(black), "--rematch-result", whole=True)
        self.assertEqual(code, 1, said)
        self.assertIn("First failure: frame 20607: black to the end after the second match", said)

    def test_the_end_with_every_frame(self):
        given = "--timed-match", "--rematch", "--rematch-result", "--gamepad"
        def times(run):
            (run / "times.txt").write_text(evidence.TIMES + "\n" + "".join(f"{f} {40 if f == 15000 else 10}.000 1.000 1.000 1.000\n" for f in range(1, 25501)))
        code, said = self.run_it(ending(back), *given, whole=True, change=times)
        self.assertEqual(code, 0, said)
        self.assertIn("PASS", said)
        self.assertIn("PLAYING 13430-20560, tv: 7131 frames, 7131 new pictures", said)
        self.assertIn("SPEED second match, frames 13990-20589: p50 10.00, p95 10.00, p99 10.00 ms, longest 40.00 ms in frame 15000, 1 of 6600 above 16.67 ms (0.0%), at most 1 in a row from frame 15000", said)
        self.assertIn("SPEED first match, frames 3650-10502: p50 10.00, p95 10.00, p99 10.00 ms, longest 10.00 ms in frame 3650, 0 of 6853 above 16.67 ms (0.0%)\n", said)
        cut = lambda run: (run / "frames.txt").write_text(log(25501, end="", keep=lambda f: f < 25000))
        code, said = self.run_it(ending(back), *given, whole=True, change=cut)
        self.assertIn("REMATCH END hint: the second match ended", said)
        self.assertEqual(code, 1, "a good end excuses nothing")
        self.assertNotIn("PASS", said)
        self.assertIn("SPEED not measured", said)
        dark = lambda run: (run / "screens.txt").write_text(screens(25501, tv=lambda f: ("new", 0 if f == 18000 else 700, 1)))
        code, said = self.run_it(ending(back), *given, whole=True, change=dark)
        self.assertIn("First failure: frame 18000: tv is black", said)
        code, said = self.run_it(lambda f: black(f) if f == 15500 else ending(back)(f), *given, whole=True)
        self.assertIn("frame 15500: tv picture is blank", said)
        self.assertEqual(code, 1)


if __name__ == "__main__":
    unittest.main()
