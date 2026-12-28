"""Play the scripted match on this PC with the new renderer and save pictures. One command, no window, no input devices.

    python tools/card_check.py private/complete "<your .wua>"

Needs a build made by tools/build_game.py and, on Windows, the x64 Visual Studio developer shell. Brings it up to date,
plays GamePad-Pro.txt once and lists what was drawn, what was left out and why. Pictures and logs stay in private/card-check-*. The game itself must play exactly as before: give an
earlier frames.txt with --before to check that.

It accounts for every frame drawn. SCREENS says which got a new picture on the TV and the GamePad, and which were black.
PAUSED and PLAYING judge the parts of the match that the inputs make: frames 3230 and 3520 are paused ones. SINCE names what
was left out and the first frame with it. TIME, PACE and PRESENT say where the time went. RESULT sums it up in one line.

--before takes the frames.txt of another run of the same route. The whole log must agree, field by field. --same-as takes the
folder of one, and its pictures must agree too. --shares-start-with only compares the frames that both logs have, for scripts
that part later or shorter runs, and says how many. --with both draws on the CPU too and
names the first draw that comes out differently in each frame asked for. Missing comparisons and differences fail the
check. Use --sample-only to diagnose individual frames. Sparse results do not establish continuous rendering.

--timed-match --rematch plays on into a second match. REMATCH says which screen each picture after the first match shows, by
comparing it with pictures of the same run whose screens are known. It is a hint: it can fail a run, never excuse one. To see
only whether the second match starts, in the least time:

    python tools/card_check.py private/complete "<your .wua>" --rematch-look

This is the same script to the same frame, drawing only the pictures that answer it, so DIAGNOSTIC ONLY is the best it says.

--rematch-result plays the second match to its end, leaves its results and comes back to the selection: 25,501 frames that begin
like the 14,601 of the others. Alone it draws only some pictures, like --rematch-look. After --timed-match --rematch it draws
every frame. REMATCH END says what came after the second match, by the pictures of the first results. It is a hint as well.

    python tools/card_check.py private/complete "<your .wua>" --rematch-result
    python tools/card_check.py private/complete "<your .wua>" --timed-match --rematch --rematch-result --gamepad --fast

SPEED says how long the frames of each part of the route took and how many took more than 1/60 of a second, only when every frame
was drawn. A run that draws some pictures has no speed.

--draw-from-to 2673-3190,13163-13763 plays the whole run and draws EVERY frame of these windows and nothing outside, which costs
no more there than --sample-only does. The 60 frames before each window (--warm-up) are drawn too, and neither judged nor timed:
light that is handed on from frame to frame needs them to settle. What the game draws once and long before a window is missing in
it. SPEED then has a line for each window, with the parts of the game, of our side and of waiting for the card. With --sample-only
the pictures outside the windows are drawn as well, with the two frames before each. DIAGNOSTIC ONLY is the best it says.

--light-check picks three windows and their pictures on the known route: the start of the first match, its middle, and the start of
the second one. It answers whether the provisional scene clears (see tests/gfx/draw_bridge.md) are still needed, and how fast frames
in a row are. Alone it ends after the last window: 13,764 frames, 1,945 of them drawn. With --rematch-result it is one run that does
both, with 25,501 and 2,059. Up to where the short one ends both draw the same frames, so that nothing but the clears tells them
apart. Light collects over frames in a row, so it takes two runs, with and without the clears:

    python tools/card_check.py private/complete "<your .wua>" --light-check --rematch-result
    python tools/card_check.py private/complete "<your .wua>" --light-check --no-scene-clears --same-light-as private/card-check-<the first>

LIGHT compares the pictures of the windows that both have and says whether the light stays right without the clears, goes white from
some frame, grows, or that it is unclear. It is a hint: it can fail a run, never excuse one. Look at the pictures.

--rematch-short-untried is an experiment of less than half the length: it quits the first match from its pause. Nobody has
seen the game take that yet.

Exit code: 0 all good, 1 not yet, 3 no usable graphics card.

--fast compiles the game's code again with optimization, in private/fast, and plays that. The first time takes long: the
plan reckons with a bit over two hours of one core, shared between the ones it may use (--jobs). It runs at low priority,
can be stopped and goes on where it was. The build given is only read. The game must play exactly as in the other one.

The boot build has no optimization and its functions need a lot of stack, so this program gets 4 MiB for each game thread
instead of 512 KiB, in a private copy of scheduler.cpp. The normal program keeps its size.
SPDX-License-Identifier: GPL-3.0-or-later
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

# The Windows embeddable distribution omits the script directory from sys.path.
if sys.flags.isolated:
    sys.path.insert(0, str(Path(__file__).resolve().parent))
import run_evidence as evidence

ROOT = Path(__file__).resolve().parents[1]
FRAMES = 3530
SHOWN = "1500,1900,2300,2500,2760,2940,3050,3160,3230,3435,3520"
MATCH_SAMPLES = "2760,2940,3000,3050,3100,3160,3230,3435,3520,3700,3900,4500,5500,6500,7500,8500,9500,10000,10300,10440,10520,10650,10850,11100,11400,11800,12100"
STAGE_SAMPLES = "2490,2520"                     # the stage screen of the first match, to know the one of the second by
REMATCH_SAMPLES = "12160,12300,12600,12880,12900,12980,13010,13080,13250,13430,13540,13650,13775,13955,14065,14175,14400,14600"
LOOK_SAMPLES = f"{STAGE_SAMPLES},2940,3050,3160,3700,5500,8500," + REMATCH_SAMPLES[REMATCH_SAMPLES.index("12600"):]
# The second match to its end and the way back to the selection. The time is up in UP, which nobody has seen yet but four readings of
# the clock agree on. Inputs up to frame 14600 are those of the earlier runs. In the first match the time was up in 10503 and the A
# of 10940 was the first in the results. Here they come LATER, so that a sudden death has room before them.
UP = evidence.REMATCH["up"]
LATER = UP + 1200 - 10940
AT_THE_END = ("15500,16500,17500,18500,19500,20300,20560,20607,20650,20737,20860,20980,21100,21220,21340,21460,21600,21740,"
              + ",".join(str(f + LATER) for f in (11100, 11400, 11800, 12100, 12160, 12300, 12600, 12880)) + ",24060,24420,24780,25140,25380,25500")
RESULT_SAMPLES = "10650,10850,11100,11400,11800"        # of the first match, to know the second ones by
PLAYED_OUT = 25501
# For --light-check. The match is on screen from 2673, its clock runs from 2903, and 3190 pauses it. The second one starts as many frames
# after its Plus. Each warm-up begins on the black screen of the loading, so that what is drawn once at the start of a match is there.
# The middle one comes after both pauses, and what the first window left is still on the card.
WARM_UP = 60
SECOND_SHOWN = evidence.REMATCH["again"] + 2673 - 2410
LIGHT_WINDOWS = ((2673, 3190), (5400, 6000), (SECOND_SHOWN, SECOND_SHOWN + 600))
# About one a second. All that --rematch-result takes in these windows is here too, so that both runs have the same ones.
LIGHT_SAMPLES = ("2700,2760,2820,2880,2940,3000,3050,3100,3160,3190,5400,5460,5500,5560,5620,5680,5740,5800,5860,5930,6000,"
                 "13190,13250,13310,13370,13430,13490,13540,13600,13650,13700,13763")
# For SPEED: loading and first use apart from the match itself. Both pauses of the first match are over in 3650.
PARTS = (("start, menus and loading", 0, 2902), ("first match with its pauses, most of it drawn for the first time", 2903, 3649),
         ("first match", 3650, 10502), ("results, selection and loading", 10503, evidence.REMATCH["clock"] - 1),
         ("second match, its first 10 seconds", evidence.REMATCH["clock"], evidence.REMATCH["clock"] + 599),
         ("second match", evidence.REMATCH["clock"] + 600, UP - 1), ("after it", UP, PLAYED_OUT))
# What earlier runs of the first match showed: the Plus of frame 2410 takes both from the selection to the stage screen (2468,
# after 39 black frames), the A of 2525 or the Plus of 2570 picks the stage, 2620 is black again, 2673 has the match in it and
# its clock starts at 2903. Before 2410 are wrong turns: frame 1900 is half dark, and at 1963 the selection is loaded again.
SELECTION, REMATCH = 2410, evidence.REMATCH["again"]     # that Plus, and where it comes again
SHORT = 4820                                             # the same in the experiment that quits the first match
SHORT_SAMPLES = ("1880,2490,2520,2940,3000,3050,3100,3160,3230,3300,3400,3600,3800,4000,4200,4400,4600,4790,"
                 "4820,4900,4930,5000,5170,5350,5460,5570,5695,5875,5985,6095,6320,6520")
SHORT_ROUTE = dict(selection=(1880,), stages=(2490, 2520), match=((2940, 3189),), over=3262, again=SHORT)


def start_again(at):
    """Both players stand on the selection, ready to fight: the way of the first match from there into the next one.

    Not the whole replay. Its wrong turns could leave the selection again, and each Plus after the clock starts would pause
    the match, the last one for good. Two are left. The second does what it did in the first match, and is another try if the
    first did nothing. It cannot pause: a match is on screen for 230 frames before its clock starts (likely at + 493).
    """
    lines = []
    for line in (ROOT / "tools/native-preview/GamePad-Pro.txt").read_text().splitlines()[1:]:
        frame, rest = line.split(" ", 1)
        # Up to the first pause. The A of 2450 fell on a black screen then. On another one it could take back a choice.
        if SELECTION <= int(frame) < 3190 and int(frame) not in (2450, 2456):
            lines.append(f"{int(frame) - SELECTION + at} {rest}")
    # If no stage was under the hand: up in small steps, with an A on each. In a match the fighters jump and attack.
    for frame in range(at + 680, at + 1040, 60):
        for later, button, y in ((0, "none", 100), (5, "none", 0), (15, "a", 0), (21, "none", 0)):
            lines += [f"{frame + later} {player} {kind} {button} 0 {y} 0 0 0 0" for player, kind in ((1, "gamepad"), (2, "pro"))]
    return lines


def short_inputs():
    """The first match up to its first pause, then L + R + A held and Plus last, which quits it, A to leave what comes, and again.

    Untried: how long the game shows that nobody won, and how many A it takes from there to the selection, are guesses.
    """
    replay = (ROOT / "tools/native-preview/GamePad-Pro.txt").read_text().splitlines()
    lines = replay[:1] + [line for line in replay[1:] if int(line.split()[0]) < 3250]
    lines += [f"{frame} 1 gamepad {held} 0 0 0 0 0 0" for frame, held in ((3250, "l+r+a"), (3262, "l+r+a+plus"), (3272, "none"))]
    for frame in range(3500, 4701, 120):
        for at, held in ((frame, "a"), (frame + 10, "none")):
            lines += [f"{at} 1 gamepad {held} 0 0 0 0 0 0", f"{at} 2 pro {held} 0 0 0 0 0 0"]
    return "\n".join(lines + start_again(SHORT)) + "\n"


def fight(pad, frame, side=1):
    """240 frames of running at each other, hitting and jumping. side -1: the other way round."""
    pad(frame, "none", 100 * side)
    pad(frame, "none", -90 * side, player=2)
    pad(frame + 40, "a", 100 * side)
    pad(frame + 42, "b", -80 * side, player=2)
    pad(frame + 56, "none")
    pad(frame + 60, "none", player=2)
    pad(frame + 88, "b", 0, 100)
    pad(frame + 99, "none")
    pad(frame + 140, "a", -80 * side)
    pad(frame + 149, "none")
    pad(frame + 164, "a", -100 * side, player=2)
    pad(frame + 176, "none", player=2)


def leave_the_results(pad, later=0, both=True):
    """The A presses that left the results of the first match and, with both, made both players ready on the selection."""
    for frame in (10940, 11200, 11500, 11840):
        pad(frame + later, "a")
        pad(frame + later + 10, "none")
    if both:
        press_a(pad, range(12180 + later, 12800 + later, 120))


def press_a(pad, frames):
    for frame in frames:
        for button, at in (("a", frame), ("none", frame + 10)):
            pad(at, button)
            pad(at, button, player=2)


def play_to_the_end(pad):
    """The rest of the second match from frame 14640, and back to the selection, whatever happens in between. Nobody has seen it yet.

    No Plus, so nothing pauses it and no third match starts. No B after the time is up: on the selection it goes back.
    A tie would go to sudden death. To make one unlikely, player 2 runs off the stage again and again in the last 40 seconds:
    each fall costs a point, while player 1 stays and hits the air. (Player 1 won the first match too, so the results may be alike.)
    """
    for n, frame in enumerate(range(14640, 18000, 240)):
        fight(pad, frame, -1 if n % 2 else 1)                  # there and back, so that nobody drifts off to one side

    def run_off(frame):
        pad(frame, "none", 100, player=2)                      # let go in between: only a new push makes a run, and a run goes over the edge

    for frame in range(18000, 20400, 120):
        run_off(frame)
        pad(frame + 60, "a")
        pad(frame + 70, "none")
        pad(frame + 110, "none", player=2)
    # If it was a tie: with 300% each, whoever falls loses, so player 2 does it again. If not, these are the results, and a stick
    # without a button does nothing to them. All of it is over before the first A, because from then on it could be the selection.
    for frame in range(UP + 180, UP + 1140, 120):
        run_off(frame)
        pad(frame + 110, "none", player=2)
    leave_the_results(pad, LATER)
    # Should nobody have fallen, bombs do after 20 seconds, and the results come late. Then these leave them. On the selection an
    # A chooses the same fighter again or takes it back, and starts nothing.
    press_a(pad, range(12800 + LATER + 200, PLAYED_OUT - 80, 120))


def timed_inputs(rematch=False, result=False):
    """Extend the original replay only after its 3,650-frame reference ends.

    rematch: both players leave the results and start again. Seen up to frame 14600, in the middle of the second match.
    result: and play that one to its end too, from frame 14640 on. Nobody has seen that yet, so look at the pictures first.
    """
    replay = (ROOT / "tools/native-preview/GamePad-Pro.txt").read_text().rstrip()
    lines = [replay]

    def pad(frame, button, x=0, y=0, player=1):
        controller = "gamepad" if player == 1 else "pro"
        lines.append(f"{frame} {player} {controller} {button} {x} {y} 0 0 0 0")

    pad(3650, "plus")
    pad(3658, "none")
    for frame in range(3720, 10330, 240):
        fight(pad, frame)
    leave_the_results(pad, both=rematch)
    if rematch:
        lines += start_again(REMATCH)
    if rematch and result:
        play_to_the_end(pad)
    return "\n".join(lines) + "\n"


def text(path):
    data = path.read_bytes()
    return data.decode("utf-16" if data[:2] == b"\xff\xfe" else "utf8", errors="replace")


QUIET = getattr(subprocess, "CREATE_NO_WINDOW", 0) | getattr(subprocess, "BELOW_NORMAL_PRIORITY_CLASS", 0)


def configuration(folder):
    """Read the toolchain and settings that determine the Release build."""
    keys = {"CMAKE_C_COMPILER", "CMAKE_CXX_COMPILER", "CMAKE_MAKE_PROGRAM", "S4_GENERATED",
            "S4_REVISION", "S4_SOURCE_SLOTS", "S4_BOOT_BUILD", "S4_CHECK_RETURNS",
            "CMAKE_HOME_DIRECTORY", "CMAKE_GENERATOR", "CMAKE_BUILD_TYPE", "CMAKE_CACHEFILE_DIR"}
    keys.update(f"CMAKE_{kind}_FLAGS{suffix}" for kind in ("C", "CXX", "EXE_LINKER") for suffix in ("", "_RELEASE"))
    values = {}
    try:
        lines = (folder / "CMakeCache.txt").read_text(encoding="utf8").splitlines()
    except (OSError, UnicodeError):
        sys.exit("Missing or unreadable CMake cache. Use a fresh build directory.")
    for line in lines:
        found = re.fullmatch(r"([A-Za-z0-9_]+):[A-Z]+=(.*)", line)
        if found and found[1] in keys:
            if found[1] in values:
                sys.exit(f"Duplicate CMake setting {found[1]}")
            values[found[1]] = found[2]
    if values.keys() != keys or any(not v for k, v in values.items() if "_FLAGS" not in k):
        sys.exit("Incomplete CMake build identity")
    if (values["CMAKE_BUILD_TYPE"] != "Release" or values["CMAKE_GENERATOR"] != "Ninja"
            or Path(values.pop("CMAKE_HOME_DIRECTORY")).resolve() != ROOT
            or Path(values.pop("CMAKE_CACHEFILE_DIR")).resolve() != folder.resolve()
            or any(values[k] not in ("ON", "OFF") for k in ("S4_SOURCE_SLOTS", "S4_BOOT_BUILD", "S4_CHECK_RETURNS"))):
        sys.exit("Unexpected CMake build location, configuration or generator")
    return values


def optimized(folder, fast):
    """Never mix one source build's image with another build's optimized objects."""
    new = fast / "build/game"
    expected = configuration(folder)
    generated = folder.parent / "gen" if folder.name == "out" else folder.parents[1] / "generated"
    if (Path(expected["S4_GENERATED"]).resolve() != generated.resolve() or not (generated / "image.bin").is_file()
            or new.resolve() == folder.resolve() or not new.resolve().is_relative_to(fast.parent.resolve())):
        sys.exit("Unexpected generated directory or overlapping fast build")
    expected.update(S4_BOOT_BUILD="OFF", S4_CHECK_RETURNS="OFF")

    def verify():
        if configuration(new) != expected or not (new / "build.ninja").is_file():
            sys.exit("Incompatible fast build. Preserve it and choose a fresh fast directory.")

    if new.exists() and any(new.iterdir()):
        verify()
    else:
        new.mkdir(parents=True, exist_ok=True)
        options = [f"-D{k}={v}" for k, v in expected.items() if k != "CMAKE_GENERATOR"]
        subprocess.run(["cmake", "-S", str(ROOT), "-B", str(new), "-G", "Ninja", *options],
                       check=True, stdout=subprocess.DEVNULL, creationflags=QUIET)
        verify()
    return new


def build(folder, out, jobs=2, target="headless"):
    """Links headless-card next to headless (or play-card next to play), with its own scheduler. Returns the program."""
    expected = configuration(folder)
    subprocess.run(["cmake", str(folder)], check=True, stdout=subprocess.DEVNULL, creationflags=QUIET)
    if configuration(folder) != expected:
        sys.exit("CMake settings changed during configuration")
    source = (ROOT / "runtime/sched/scheduler.cpp").read_text(encoding="utf8")
    for near in ('"scheduler.h"', '"../platform/pages.h"'):
        if source.count(near) != 1:
            sys.exit("scheduler.cpp changed: this tool needs a look")
    source = source.replace('"scheduler.h"', f'"{(ROOT / "runtime/sched/scheduler.h").as_posix()}"')
    source = source.replace('"../platform/pages.h"', f'"{(ROOT / "runtime/platform/pages.h").as_posix()}"')
    source, found = re.subn(r"\bHOST_STACK\b", "(4u * 1024 * 1024)", source)
    if found < 4:
        sys.exit("scheduler.cpp changed: this tool needs a look")
    out.mkdir(parents=True, exist_ok=True)
    copy = out / "scheduler.cpp"
    if not copy.is_file() or copy.read_text(encoding="utf8") != source:
        copy.write_text(source, encoding="utf8", newline="\n")
    ninja = (folder / "build.ninja").read_text(encoding="utf8")
    path = copy.as_posix().replace(":", "$:").replace(" ", "$ ")
    rule = re.compile(r"(?m)^(build [^\n]*?sched/scheduler\.cpp)(\.o(?:bj)?: CXX_COMPILER\S* )[^\n|]*?( \|\|[^\n]*)$")
    ninja, found = rule.subn(lambda m: m[1] + ".card" + m[2] + path + m[3], ninja)
    if found != 1:
        sys.exit("the build file is not what this tool expects")
    ninja = re.sub(r"(sched/scheduler\.cpp)(\.o(?:bj)?)(?=[ \n])", r"\1.card\2", ninja)
    end = ".exe" if (sys.platform == "win32") else ""
    for name in (f"{target}.exe", f"{target}.pdb", f"{target}.lib") if end else (target,):
        ninja = re.sub(r"(?<![\w./-])" + re.escape(name) + r"(?![\w./-])", name.replace(target, target + "-card"), ninja)
    (folder / "card.ninja").write_text(ninja, encoding="utf8")
    with (out / "build-log.txt").open("wb") as log:
        code = subprocess.run([expected["CMAKE_MAKE_PROGRAM"], "-f", "card.ninja", f"-j{jobs}", target + "-card" + end], cwd=folder, stdin=subprocess.DEVNULL, stdout=log, stderr=log, creationflags=QUIET).returncode
    if code:
        sys.exit("the build failed. The end of its log:\n" + "\n".join(text(out / "build-log.txt").splitlines()[-15:]))
    return folder / (target + "-card" + end)


def span(value):
    found = re.fullmatch(r"(\d{1,9})(?:-(\d{1,9}))?", value)
    if not found or int(found[2] or found[1]) < int(found[1]):
        raise argparse.ArgumentTypeError("use frame numbers, like 3230 or 3210-3399")
    return int(found[1]), int(found[2] or found[1])


def look_at_samples(out, samples, screens, black):
    """The files of the pictures asked for: there, whole and not blank. Returns [(frame, what is wrong)]."""
    bad = []
    for frame in samples:
        for screen in screens:
            path = out / "pictures" / f"{frame}-{screen}.bmp"
            try:
                pixels = evidence.read_picture(path)[2]
                blank = evidence.is_blank(pixels)
            except FileNotFoundError:
                bad.append((frame, f"no {screen} picture"))
                continue
            except (OSError, ValueError) as error:
                bad.append((frame, f"{screen}: {error}"))
                continue
            if blank and not any(a <= frame <= b for a, b in black):
                bad.append((frame, f"{screen} picture is blank"))
            # A moving HUD can hide a washed-out stage from the blank and
            # freeze checks. A flash can also be intentional, so flag these
            # samples for inspection separately from the transport verdict.
            if not blank:
                white = sum(b >= 245 and g >= 245 and r >= 245
                            for b, g, r in zip(pixels[0::4], pixels[1::4], pixels[2::4]))
                if white * 2 >= len(pixels) // 4:
                    print(f"REVIEW frame {frame} {screen}: {white / (len(pixels) // 4):.2%} near-white pixels")
    return bad


def totals(console):
    """The last report of a run. A kind of line that is not known here is left out, and the ones after it still count."""
    last = max((i for i, line in enumerate(console) if line.startswith("DRAWN")), default=len(console))
    return [line for line in console[last:] if line.startswith(("DRAWN", "APPROXIMATE", "CARD", "COMPILED", "LINES", "BACK", "BY HAND", "TAKEN AS", "LEFT OUT",
                                                                "SCREENS", "SINCE", "PACE", "TIME", "PRESENT", "COMPARED"))]


def verdict(out, args, code, script, samples, console):
    """Everything the run left behind. Prints it, ends with RESULT and returns the exit code."""
    def last(prefix):
        return next((line for line in reversed(console) if line.startswith(prefix)), "")

    log = evidence.Log(out / "frames.txt")
    bad = [(-1, p) for p in log.problems]                       # -1: of the whole run
    if log.header.get("frames") not in (None, str(args.frames)):
        bad.append((-1, f"asked for {args.frames} frames, the log is for {log.header['frames']}"))
    if log.header.get("from") != "0":
        bad.append((-1, "expected a log starting at frame zero"))
    if log.header.get("system_functions_missing", "0") != "0":
        bad.append((-1, f"{log.header['system_functions_missing']} system functions are missing in this build"))
    if code:
        bad.append((-1, f"the program ended with {code}"))
    rows = evidence.read_screens(out)
    if not rows:
        bad.append((-1, "no usable screens.txt"))
    elif not args.fixture:
        windows = getattr(args, "windows", ())
        if args.sample_only or windows:
            expected = {f - n for f in samples for n in range(3) if f >= n} if args.sample_only else set()
            expected.update(f for a, b in windows for f in range(max(0, a - args.warm_up), b + 1))
            if rows.keys() != expected:
                bad.append((-1, "screens do not match the requested windows, samples and their lead-in" if windows else "sparse screens do not match the requested samples and their lead-in"))
        elif len(rows) != args.frames or next(reversed(rows)) != args.frames - 1:
            bad.append((-1, "expected one screen record per requested frame"))
        if not args.script_is_known and not samples:
            for name in ("tv", "gamepad") if args.gamepad else ("tv",):
                if not any(row[name][0] == "new" and row[name][1] >= evidence.BLACK for row in rows.values()):
                    bad.append((-1, f"no visible new {name} picture in custom run"))
        enough = 10500 if args.timed_match else 3521
        if args.script_is_known and not args.sample_only and not windows and args.frames < enough:
            bad.append((-1, f"the run ends before both pauses and the play after them were seen: it needs {enough} frames"))
        parts = evidence.stretches(script, 2940, min(args.frames - 1, getattr(args, "match_end", 10499))) if args.frames > 2940 and args.script_is_known else []
        if getattr(args, "rematch_result", False) or getattr(args, "light_check", False):
            start, end = args.route["clock"] + 40, min(args.frames - 1, args.route["up"] - 30)
            parts += [("PLAYING", start, end)] if start <= end else []
        if windows:                                            # in them nothing is missing, so they are judged like a whole run
            inside = [(kind, max(a, x), min(b, y)) for kind, a, b in parts for x, y in windows if max(a, x) <= min(b, y)]
            _, lines, first = evidence.judge({f: row for f, row in rows.items() if any(x <= f <= y for x, y in windows)}, inside, (), args.gamepad, False, args.static)
            print("\n".join("WINDOW " + line for line in lines))
            bad += [first] if first else []
        if not windows or args.sample_only:
            _, lines, first = evidence.judge(rows, parts, samples, args.gamepad, args.sample_only, args.static)
            print("\n".join(lines))
            bad += [first] if first else []
        else:
            bad += [first for first in (evidence.judge(rows, (), samples, args.gamepad)[2],) if first]
        bad += look_at_samples(out, samples, ("tv", "gamepad") if args.gamepad else ("tv",), args.black)
    if getattr(args, "windows", ()):
        done = evidence.read_windows(out)
        asked = {(a, b): (max(0, a - args.warm_up), b - a + 1) for a, b in args.windows}
        if not done or {w: v[:2] for w, v in done["windows"].items()} != asked:
            bad.append((-1, "windows.txt does not say that every frame of the windows was drawn"))
        else:
            print(f"SCENE CLEARS in the windows: {', '.join(f'{v[2]} in {a}-{b}' for (a, b), v in done['windows'].items())}. {done['clears']} in all, switched {'on' if done['clears_on'] else 'off'}")
            print("\n".join("SPEED " + line for line in evidence.window_speed(out, args.windows, args.fast)))
    elif not args.sample_only:
        took = evidence.read_times(out)
        # A well-formed timing file can still belong to a longer run.
        if took and (not rows or any(f >= args.frames or f not in rows for f in took)):
            took = None
        parts = PARTS if args.script_is_known and not args.fixture else (("the whole run", 0, args.frames - 1),)
        print("\n".join("SPEED " + line for line in evidence.speed(took, parts)) if took else "SPEED not measured")
    if getattr(args, "rematch", False):
        _, lines, first = evidence.judge_rematch(out, rows, samples, args.route, args.gamepad)
        print("\n".join("REMATCH " + line for line in lines))
        bad += [first] if first else []
        if getattr(args, "rematch_result", False):
            _, lines, first = evidence.judge_result(out, rows, samples, args.route, args.gamepad)
            print("\n".join("REMATCH END " + line for line in lines))
            bad += [first] if first else []
    for reference, whole in ((args.before, True), (args.shares_start_with, False)):
        if reference:
            same, lines, first = evidence.compare_logs(log, evidence.Log(reference), whole)
            print("\n".join(("BEFORE " if whole else "SHARED START ") + line for line in lines))
            bad += [] if same else [(-1 if first is None else first, "not as in the earlier run")]
    if args.same_as:
        same, lines, first = evidence.compare_logs(log, evidence.Log(args.same_as / "frames.txt"))
        print("\n".join("SAME AS, log: " + line for line in lines))
        bad += [] if same else [(-1 if first is None else first, "the log is not the one of the reference")]
        same, lines, first = evidence.compare_folders(out, args.same_as)
        print("\n".join("SAME AS, picture " + line for line in lines))
        bad += [] if same else [(first[0] if first else -1, "a picture is not the one of the reference")]
    if getattr(args, "same_light_as", None):
        mine = evidence.read_windows(out)                      # whichever has none is the one without
        _, lines, first = evidence.judge_light(*((out, args.same_light_as) if mine and mine["clears_on"] else (args.same_light_as, out)))
        print("\n".join("LIGHT " + line for line in lines))
        bad += [first] if first else []
    if getattr(args, "clear_signed_scene", False) and not re.fullmatch(r"SCENE CLEARS [0-9]+, diagnostic only", last("SCENE CLEARS ")):
        bad.append((-1, "missing scene clear count"))
    if args.where == "both":
        comparison = re.fullmatch(r"COMPARED ([0-9]+) draws on the card and the CPU, ([0-9]+) differences", last("COMPARED "))
        if not comparison or not int(comparison[1]):
            bad.append((-1, "no verified CPU/card draw comparison"))
        elif int(comparison[2]) or last("DIFFER "):
            bad.append((-1, "CPU/card draws differ"))
    device = last("drawing on ").removeprefix("drawing on ") or "none"
    numbers = re.match(r"DRAWN (\d+) of (\d+) draws", last("DRAWN "))
    drawn, asked = (int(numbers[1]), int(numbers[2])) if numbers else (0, 0)
    near = re.match(r"APPROXIMATE (\d+)", last("APPROXIMATE "))
    since = min((int(m[1]) for m in (re.match(r"SINCE frame (\d+)", line) for line in console) if m), default=None)
    bad.sort(key=lambda b: b[0])
    print(f"RESULT {args.where}, device: {device}. {drawn} draws made, {near[1] if near else 0} of them approximate, {asked - drawn} left out"
          + (f" since frame {since}" if since is not None else "") + ". "
          + (f"First failure: {'the run' if bad[0][0] < 0 else 'frame ' + str(bad[0][0])}: {bad[0][1]}" + (f", and {len(bad) - 1} more" if len(bad) > 1 else "") if bad else "No failure found"))
    if last("NO GRAPHICS CARD"):
        print("UNAVAILABLE -", last("NO GRAPHICS CARD"))
        return 3
    label = "DIAGNOSTIC ONLY" if args.sample_only or args.fixture or getattr(args, "windows", ()) or last("SCENE CLEARS ") else "PASS"
    print("NOT YET" if bad else label, "- inspect the images separately for visual correctness")
    return 1 if bad else 0


def windows_of(value):
    windows = [span(part) for part in value.split(",")]
    if any(b[0] <= a[1] for a, b in zip(windows, windows[1:])):
        raise argparse.ArgumentTypeError("windows go in order and do not overlap, like 2673-3190,13163-13763")
    return tuple(windows)


def in_order(*lists):
    return ",".join(map(str, sorted({int(f) for frames in lists for f in frames.split(",")})))


def arguments(argv=None):
    """The options, with everything that follows from them. Returns (parser, options, frames to take pictures of)."""
    parser = argparse.ArgumentParser(description="Draw the scripted match with the new renderer and save pictures.")
    parser.add_argument("build", type=Path)
    parser.add_argument("game", type=Path, nargs="?")
    parser.add_argument("--with", dest="where", choices=("card", "cpu", "both"), default="card")
    inputs = parser.add_mutually_exclusive_group()
    inputs.add_argument("--script", type=Path)
    inputs.add_argument("--timed-match", action="store_true", help="resume after both pauses and play through the timer")
    inputs.add_argument("--rematch-look", action="store_true", help="diagnostic only: --timed-match --rematch --gamepad --sample-only with the pictures that show whether the second match starts")
    inputs.add_argument("--rematch-short-untried", action="store_true", help="diagnostic only, an experiment: quit the first match from its first pause and start another, in less than half the frames")
    parser.add_argument("--rematch", action="store_true", help="after --timed-match: leave the results and start another match")
    parser.add_argument("--rematch-result", action="store_true", help="play the second match to its end, its results and the selection after them (nobody has seen the game take that yet). Alone it is diagnostic only and draws some pictures, like --rematch-look. After --timed-match --rematch it draws every frame")
    parser.add_argument("--frames", type=int)
    parser.add_argument("--pictures")
    parser.add_argument("--sample-only", action="store_true", help="draw each requested frame and two preceding frames, skipping intermediate graphics history")
    parser.add_argument("--draw-from-to", dest="windows", type=windows_of, default=(), metavar="A-B,C-D", help="diagnostic only: play everything and draw every frame of these windows and nothing outside, or with --sample-only the pictures outside too")
    parser.add_argument("--warm-up", type=int, default=WARM_UP, help="frames before each window that are drawn and neither judged nor timed")
    parser.add_argument("--light-check", action="store_true", help="diagnostic only: --draw-from-to with three windows of the known route and their pictures. Alone it ends after the last one, and with --rematch-result the same run answers that too")
    parser.add_argument("--no-scene-clears", action="store_true", help="switch the provisional scene clears off, like S4_SCENE_CLEARS=0")
    parser.add_argument("--same-light-as", type=Path, metavar="FOLDER", help="folder of a run with the same windows. One of the two had the scene clears and the other not: whether the light stays right without them")
    parser.add_argument("--clear-signed-scene", action="store_true", help="diagnostic only: clear the first signed RGB10A2 scene target on reuse after a swap")
    parser.add_argument("--before", type=Path, help="frames.txt of an earlier run of the same script. All of it must agree")
    parser.add_argument("--same-as", type=Path, help="folder of another run of the same script. Its log and its pictures must agree")
    parser.add_argument("--shares-start-with", type=Path, metavar="LOG", help="frames.txt of a run whose first inputs are the same. Only the frames in both are compared")
    parser.add_argument("--gamepad", action="store_true", help="the GamePad must have good pictures too")
    parser.add_argument("--static", type=span, action="append", default=[], metavar="A-B", help="frames in which the screen is known to stand still")
    parser.add_argument("--black", type=span, action="append", default=[], metavar="A-B", help="frames in which the screen is known to be black")
    parser.add_argument("--fast", action="store_true", help="compile the game's code with optimization first, in private/fast. The first time takes long")
    parser.add_argument("--jobs", type=int, default=2, help="files to compile at once")
    parser.add_argument("--fixture", action="store_true", help="the made-up game of tests/driver/fixture.py: build is its folder")
    args = parser.parse_args(argv)
    if args.clear_signed_scene and args.where != "card":
        parser.error("--clear-signed-scene is only for --with card")
    if args.clear_signed_scene and args.no_scene_clears:
        parser.error("--clear-signed-scene and --no-scene-clears are opposites")
    if args.light_check and (args.windows or args.script or args.fixture or args.rematch_look or args.rematch_short_untried or args.timed_match or args.rematch):
        parser.error("--light-check goes alone or with --rematch-result")
    if args.light_check:
        args.windows = LIGHT_WINDOWS
    if not 0 <= args.warm_up <= 100000 or args.warm_up != WARM_UP and not args.windows:
        parser.error("--warm-up is for --draw-from-to")
    if args.same_light_as and not args.windows:
        parser.error("--same-light-as needs --light-check or --draw-from-to")
    if args.timed_match and args.fixture:
        parser.error("--timed-match requires the real game")
    if (args.rematch_look or args.rematch_short_untried) and args.fixture:
        parser.error("a rematch requires the real game")
    alone = args.rematch_result and not args.timed_match
    if alone and (args.script or args.rematch_look or args.rematch_short_untried or args.fixture or args.rematch):
        parser.error("--rematch-result goes alone, or after --timed-match --rematch to draw every frame")
    if args.rematch and not (args.timed_match or args.rematch_look):
        parser.error("--rematch comes after --timed-match")
    args.route, args.match_end = SHORT_ROUTE if args.rematch_short_untried else evidence.REMATCH, 10499
    if args.rematch_look or args.rematch_short_untried:
        args.rematch = args.gamepad = args.sample_only = True
        args.timed_match = args.rematch_look
        # What is loading may be black here, because these runs never end in PASS
        args.black = args.black + [(args.route["over"] if args.rematch_short_untried else REMATCH + 1, args.route["again"] + 400)]
    if args.light_check and not alone:                     # that run, cut after the last window
        args.rematch = alone = True
        args.frames = LIGHT_WINDOWS[-1][1] + 1 if args.frames is None else args.frames
    if alone:
        args.timed_match = args.gamepad = args.sample_only = True
        args.black = args.black + [(args.route["over"] + 1, 12179), (REMATCH + 1, REMATCH + 400)]
    if args.rematch_result:                                # nobody knows when the screens after the time is up fade. REMATCH END lists the black ones
        args.rematch = True
        args.black = args.black + [(UP + 1, PLAYED_OUT)]
    if args.rematch_short_untried:
        args.match_end = 3199
    if args.windows and args.rematch:                      # the screens are known by pictures outside the windows
        args.sample_only = True
    if args.frames is None:
        args.frames = SHORT + 1701 if args.rematch_short_untried else PLAYED_OUT if args.rematch_result else 14601 if args.rematch else 12101 if args.timed_match else FRAMES
    if args.pictures is None:
        args.pictures = (SHORT_SAMPLES if args.rematch_short_untried else LOOK_SAMPLES if args.rematch_look
                         else in_order(LOOK_SAMPLES, RESULT_SAMPLES, AT_THE_END, LIGHT_SAMPLES) if args.light_check
                         else in_order(LOOK_SAMPLES, RESULT_SAMPLES, AT_THE_END) if alone
                         else f"{STAGE_SAMPLES},{MATCH_SAMPLES},{REMATCH_SAMPLES},{AT_THE_END}" if args.rematch_result
                         else f"{STAGE_SAMPLES},{MATCH_SAMPLES},{REMATCH_SAMPLES}" if args.rematch else MATCH_SAMPLES if args.timed_match else SHOWN)
    known = [ROOT / "tools/native-preview" / name for name in ("GamePad-Pro.txt", "control-no-first-plus.txt")]
    args.script_is_known = not args.script or any(args.script.is_file() and args.script.read_bytes() == k.read_bytes() for k in known)
    if args.frames < 1 or not re.fullmatch(r"\d{1,9}(,\d{1,9})*", args.pictures):
        parser.error("use a positive frame count and comma-separated picture numbers")
    samples = [int(f) for f in args.pictures.split(",") if int(f) < args.frames]
    if args.windows and not args.sample_only:              # the usual pictures of a route are not all in the windows. The others are not drawn
        samples = [f for f in samples if any(a <= f <= b for a, b in args.windows)]
    if (args.sample_only or args.windows) and not samples:
        parser.error("no picture falls within the requested run" + (" and its windows" if args.windows else ""))
    if args.windows and args.windows[-1][1] >= args.frames:
        parser.error(f"the last window ends in {args.windows[-1][1]}, and the run has {args.frames} frames")
    if args.rematch:                                      # without known screens to compare with, hours of playing prove nothing
        lacks = [f for f in args.route["selection"] if f < args.frames and f not in samples]
        if not any(a <= f <= b for f in samples for a, b in args.route["match"]):
            lacks += [f for f in (2940, 3050, 3160) if f < args.frames]
        if args.rematch_result and not any(args.route["results"][0] <= f <= args.route["results"][1] for f in samples):
            lacks += [f for f in map(int, RESULT_SAMPLES.split(",")) if f < args.frames]
        if lacks:
            print("Pictures added to know the screens of the rematch by:", ", ".join(map(str, lacks)))
            samples = sorted({*samples, *lacks})
    return parser, args, samples


def main():
    parser, args, samples = arguments()
    work = args.build.resolve()
    private = work if args.fixture else (Path.cwd() / "private").resolve()
    folder, image = (work / "out", work / "gen/image.bin") if args.fixture else (work / "build/game", work / "generated/image.bin")
    if not args.fixture:
        if not work.is_relative_to(private):
            parser.error("the build folder must be inside private/")
        game = args.game.resolve() if args.game else None
        if game and game.suffix.lower() == ".txt" and game.is_file():
            game = Path(text(game).splitlines()[0].strip().lstrip("\ufeff"))
        if not game or game.suffix.lower() != ".wua" or not game.is_file():
            parser.error("the .wua was not found")
    if args.same_light_as and not evidence.read_windows(args.same_light_as):
        parser.error("--same-light-as needs the folder of a run with windows: it has no usable windows.txt")
    if not (folder / "build.ninja").is_file() or not image.is_file():
        parser.error("this folder has no build")
    if args.fast:
        fast = private / "fast"
        folder = optimized(folder, fast)
        print(f"Compiling with optimization, {args.jobs} files at once. Progress: {(fast / 'card-src/build-log.txt').relative_to(private.parent)}", flush=True)
        program = build(folder, fast / "card-src", args.jobs)
    else:
        program = build(folder, work / "card-src", args.jobs)
    out = Path(tempfile.mkdtemp(prefix="card-check-", dir=private))
    script = args.script or ROOT / "tools/native-preview/GamePad-Pro.txt"
    if args.timed_match:                                   # --light-check has those of --rematch-result, however early it ends
        script = out / "extended.txt"
        script.write_text(timed_inputs(args.rematch, args.rematch_result or args.light_check), encoding="utf8")
    if args.rematch_short_untried:
        script = out / "extended.txt"
        script.write_text(short_inputs(), encoding="utf8")
        print("Experiment: nobody has seen the game take these inputs yet.")
    command = [str(program), "--image", str(image), "--script", str(script.resolve()), "--frames", str(args.frames), "--log", "frames.txt",
               "--draw", args.where, "--pictures", ",".join(map(str, samples))]
    if args.sample_only:
        command.append("--sample-only")
        print("Sparse diagnostic. Intermediate pictures and timings do not represent continuous rendering.")
    if args.windows:
        command += ["--draw-from-to", ",".join(f"{a}-{b}" for a, b in args.windows), "--warm-up", str(args.warm_up)]
        drawn = {f for a, b in args.windows for f in range(max(0, a - args.warm_up), b + 1)}
        if args.sample_only:
            drawn.update(f - n for f in samples for n in range(3) if f >= n)
        print(f"Drawing every frame of {', '.join(f'{a}-{b}' for a, b in args.windows)}, after a warm-up of {args.warm_up} frames each that is neither judged nor timed: {len(drawn)} frames in all.")
    environment = dict(os.environ)
    if args.no_scene_clears:
        environment["S4_SCENE_CLEARS"] = "0"
        print("The provisional scene clears are switched off.")
    if args.clear_signed_scene:
        command.append("--clear-signed-scene")
        print("Diagnostic only. Signed scene history is being cleared.")
    if not args.fixture:
        command += ["--game", str(game)]
    print(f"Playing {args.frames} frames in the background. Results: {out.name}", flush=True)
    started = time.monotonic()
    with (out / "console.txt").open("wb") as log:
        code = subprocess.run(command, cwd=out, stdin=subprocess.DEVNULL, stdout=log, stderr=log, creationflags=QUIET, env=environment).returncode
    seconds = time.monotonic() - started
    console = text(out / "console.txt").splitlines()
    for line in console:
        if line.startswith(("drawing on", "PICTURE", "DIFFER", "  texture ", "SCENE CLEARS ")):
            print(line)
    print("".join(line + "\n" for line in totals(console)), end="")
    print(f"exit {code}, requested {args.frames} frames in {seconds:.0f} s, loading included")
    if code:
        print("\n".join(console[-6:]))
    return verdict(out, args, code, script.read_text(encoding="utf8"), samples, console)


if __name__ == "__main__":
    sys.exit(main())
