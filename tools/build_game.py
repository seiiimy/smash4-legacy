"""Build a local program or replay from a .wua or extracted titles. Everything stays on this PC.

    python tools/build_game.py --game "D:/games/Smash 4.wua"                 # all steps; carries on where it left off
    python tools/build_game.py --game "D:/games/extracted" --boot-build     # matching base and update folders
    python tools/build_game.py --game "D:/games/Smash 4.wua" --folder private/complete --full-route-build
    python tools/build_game.py --rpx "D:/update/code/cross_f.rpx" --build-only
    python tools/build_game.py --game ... --folder private/full --player --build-only
    python tools/build_game.py --game ... --landing-player                  # offline Legacy per-seat landing controls
    python tools/build_game.py --game ... --simulation-trial                # private player and timing runners only
    python tools/build_game.py --game ... --regenerate                       # force C++ generation
    python tools/build_game.py --game ... --script input.txt --frames 3600   # with another input script
    python tools/build_game.py --clean                                       # deletes what this made, nothing else

The tool checks the program version, generates C++ and compiles it. A replay needs the complete game
and compares two runs frame by frame. The private report goes to private/evidence/report.txt.
It uses no network and no window, and runs at low priority. Needs Clang, CMake and Ninja on PATH.
SPDX-License-Identifier: GPL-3.0-or-later
"""
import argparse
import datetime
import hashlib
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(1, str(ROOT))
import check_smash4_dump  # noqa: E402
import recomp_cache  # noqa: E402
from sourceport import prepare_landing  # noqa: E402

WINDOWS = os.name == "nt"
EXE = ".exe" if WINDOWS else ""
IDLE = """s4 input script 1
# Nobody touches anything. Only for the first start.
0 1 gamecube none 0 0 0 0 0 0
0 2 gamecube none 0 0 0 0 0 0
"""
NEEDS_GB = 10          # a guess with room to spare: about 1.3 GB of C++, then objects and the program


class Failed(Exception):
    pass


def memory_gb():
    try:
        if WINDOWS:
            import ctypes

            class Status(ctypes.Structure):
                _fields_ = [("size", ctypes.c_ulong), ("load", ctypes.c_ulong)] + [(n, ctypes.c_ulonglong) for n in "abcdefg"]
            s = Status()
            s.size = ctypes.sizeof(s)
            ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(s))
            return s.b / 2**30                                   # free right now
        return os.sysconf("SC_AVPHYS_PAGES") * os.sysconf("SC_PAGE_SIZE") / 2**30
    except (OSError, ValueError, AttributeError):
        return 4.0


def run(args, log, **more):
    """Runs a program quietly, at low priority. Its output goes to a file."""
    more.update({"creationflags": 0x00004000 | 0x08000000} if WINDOWS else {"preexec_fn": lambda: os.nice(10)})   # no window
    log.parent.mkdir(parents=True, exist_ok=True)
    with open(log, "wb") as out:
        return subprocess.run([str(a) for a in args], stdout=out, stderr=subprocess.STDOUT, **more).returncode


def tail(path, lines=25):
    return "\n".join(path.read_text("utf-8", "replace").splitlines()[-lines:])


def git(*args):
    try:
        return subprocess.run(["git", "-C", str(ROOT), *args], capture_output=True, text=True).stdout.strip()
    except OSError:
        return ""


def compare(a, b, expected=None, revision=None, *, legacy_cpu=False):
    """None if both logs are complete and the same, otherwise what is wrong."""
    x, y = (p.read_text("ascii").splitlines() for p in (a, b))
    for n, (p, q) in enumerate(zip(x, y)):
        if p != q:
            names = ["frame", "pictures", "memory", "threads", "drawn", "heard"]
            if p[:1].isdigit() and q[:1].isdigit():
                which = [k for k, s, t in zip(names, p.split(), q.split()) if s != t]
                return "frame %s differs first: %s" % (p.split()[0], ", ".join(which))
            return "line %d differs: %r and %r" % (n + 1, p, q)
    if len(x) != len(y):
        return "one run is shorter"
    if not x or x[-1] != "complete":
        return "both runs stopped at the same place: " + (x[-1] if x else "nothing written")
    if len(x) < 13 or x[0] != "s4 frame log 1" or x[10] != "frame pictures memory threads drawn heard":
        return "missing or incorrect frame log header"
    if revision is not None and x[1] != "revision " + revision:
        return "frame log comes from a different revision"
    flags = x[2].split()
    if not legacy_cpu and "legacy-cpu" in flags:
        return "unexpected legacy-cpu frame log"
    if legacy_cpu:
        if (flags[:1] != ["build"] or "legacy-cpu" not in flags or "-ffp-contract=off" not in flags
                or [f for f in flags if f.startswith("-march=")] != ["-march=x86-64"]
                or {"local-hot-units", "local-step-math", "local-single-transfer"} & set(flags)):
            return "frame log does not identify the requested baseline x86-64 build"
    if not re.fullmatch(r"from [0-9]{1,9}", x[7]) or not re.fullmatch(r"frames [0-9]{1,9}", x[8]):
        return "missing frame range"
    start, end = int(x[7].split()[1]), int(x[8].split()[1])
    if expected is not None and expected != (start, end):
        return "frame range differs from request"
    rows = x[11:-1]
    if rows and re.fullmatch(r"restores \d+ different 0", rows[-1]):
        rows.pop()
    if end <= start or len(rows) != end - start:
        return "incorrect frame count"
    for n, row in enumerate(rows, start):
        if not row.startswith(str(n) + " ") or not re.fullmatch(r"\d+ \d+(?: [0-9A-F]{16}){4}", row):
            return "wrong or invalid frame %s" % n
    return None


def ownership(folder, paths, clean):
    """Only a fresh output set can be claimed. Never adopt another project's build."""
    marker = folder / ".s4-build-owner"
    for item in [marker, *paths, folder / "evidence", folder / "dumps", folder / "logs"]:
        if item.is_symlink() or item.resolve() != item:
            raise Failed("an output path redirects outside its expected location")
    token = "s4-build-v1\n" + str(folder) + "\n"
    if marker.exists():
        if not marker.is_file() or not re.fullmatch(re.escape(token) + r"(?:extracted [0-9a-f]{40}\n)?",
                                                    marker.read_text("utf-8")):
            raise Failed("this folder does not match its build marker")
    elif clean:
        raise Failed("no build ownership marker here, refusing cleanup")
    elif not any(item.exists() for item in paths):
        with marker.open("x", encoding="utf-8") as out:
            out.write(token)
    return marker


def protect_inputs(folder, paths, args):
    """Reject overlap before creating the marker or opening a log, even on cleanup."""
    managed = [*paths, folder / "logs", folder / ".s4-build-owner"]
    reports = folder / "evidence"
    targets = [reports / name for name in ("input.txt", "idle.txt", "report.txt")]
    targets.extend(folder / "build" / name for name in (".s4-player-trial-v1", ".s4-player-v1"))
    targets.extend(folder / "logs" / (name + ".txt")
                   for name in ("tools", "wua", "recomp", "configure", "compile", "run1", "run2"))
    for path in [*managed, *targets]:
        if path.is_symlink() or path.resolve() != path or (path.is_file() and path.stat().st_nlink > 1):
            raise Failed("a managed output is linked or redirected")
        directory = path in (folder / "generated", folder / "build", folder / "logs")
        if path.exists() and not (path.is_dir() if directory else path.is_file()):
            raise Failed("a managed output has the wrong file type")
    for source in (args.game, args.rpx, args.script, getattr(args, "peer_deps", None)):
        if source is None:
            continue
        path = source.resolve()
        for output in [*managed, *targets]:
            if source is args.script and path == output == reports / "input.txt":
                continue                                 # already in place and never overwritten
            if path == output or output in path.parents or path in output.parents:
                raise Failed("input overlaps a managed output, use a separate --folder")


def previous_player(build):
    """Inspect capability flags only. Never take an output path from the receipt."""
    stamp = build / ".s4-player-v1"
    if stamp.exists():
        try:
            with stamp.open("rb") as stream:
                data = stream.read(513)
            record = json.loads(data) if len(data) <= 512 else None
            if isinstance(record, dict):
                return record
        except (ValueError, RecursionError):
            pass  # An invalid stamp cannot activate a player.
    return {}


def player_receipt(build, peer, image=None, player=None, *, simulation_trial=False, landing_player=False):
    """Reserve this player build before generation, publish only an exact completed pair."""
    build.mkdir(exist_ok=True)
    record = {"pending": True}
    if player is not None:
        for artifact in (image, player):
            if artifact.resolve() != artifact or artifact.is_symlink() or artifact.stat().st_nlink != 1:
                raise Failed("player output is linked or redirected")
        record = {"layout": "peer" if peer else "game",
                  "image": recomp_cache.digest(image), "player": recomp_cache.digest(player)}
        if simulation_trial:
            record["simulation_trial"] = True
        if landing_player:
            record["landing_player"] = True
    with tempfile.TemporaryDirectory(dir=build) as temporary:
        stamp = pathlib.Path(temporary) / "pair"
        stamp.write_text(json.dumps(record, sort_keys=True), encoding="ascii")
        stamp.replace(build / ".s4-player-v1")


def landing_units(gen, game, *, linked=False):
    """Check the same two originals as CMake, including on incremental builds."""
    overlay = game / "neutralpilot"
    try:
        for folder in (game, overlay):
            if folder.is_symlink() or folder.resolve() != folder or (folder.exists() and not folder.is_dir()):
                raise Failed("invalid landing build directory")
        sources = (gen / "sources.txt").read_text("ascii").splitlines()
        for name in prepare_landing.PINS:
            output = overlay / name
            if sources.count(name) != 1:
                raise Failed("missing or repeated landing unit " + name)
            for path in (gen / name, output):
                if path.is_symlink() or path.resolve() != path or (
                        path.exists() and (not path.is_file() or path.stat().st_nlink != 1)):
                    raise Failed("invalid landing unit " + name)
            expected = prepare_landing.instrument(name, (gen / name).read_bytes())
            if linked and output.read_bytes() != expected:
                raise Failed("stale landing adapter " + name)
    except (OSError, ValueError) as error:
        raise Failed("cannot verify landing units: " + str(error)) from error


def program(args, folder, common, report):
    """An RPX is read in place. For complete inputs use the same overlay as the runtime."""
    def check(path):
        digest = hashlib.sha1(path.read_bytes()).hexdigest()
        report["Program sha1"] = digest
        if digest != check_smash4_dump.KNOWN and not args.other_file:
            raise Failed("program is not update v304 (USA), sha1 " + digest)
        return digest

    if args.rpx:
        check(args.rpx)
        return args.rpx.resolve()
    tools = folder / "build/tools"
    logs = folder / "logs"
    if run(["cmake", "-S", ROOT, "-B", tools, *common], logs / "tools.txt") or run(
            ["cmake", "--build", tools, "--target", "wua_get"], logs / "tools.txt"):
        raise Failed("the small tools do not compile:\n" + tail(logs / "tools.txt"))
    rpx = folder / "dumps/cross_f.rpx"
    rpx.parent.mkdir(exist_ok=True)
    # wua_get opens its destination for truncation. Always give it an empty
    # private work directory and a short ASCII output name on Windows.
    with tempfile.TemporaryDirectory(dir=folder) as temporary:
        if run([tools / ("wua_get" + EXE), args.game.resolve(), "code/cross_f.rpx", rpx.name],
               logs / "wua.txt", cwd=temporary):
            raise Failed(tail(logs / "wua.txt"))
        staged = pathlib.Path(temporary) / rpx.name
        digest = check(staged)
        if rpx.exists():
            if not rpx.is_file() or hashlib.sha1(rpx.read_bytes()).hexdigest() != digest:
                raise Failed("existing program differs, use a separate --folder")
        else:
            with staged.open("rb") as source, rpx.open("xb") as destination:
                shutil.copyfileobj(source, destination)
            # A standalone --rpx build never owns a cached dump. Record what
            # we actually extracted so cleanup cannot delete a later original.
            marker = folder / ".s4-build-owner"
            if marker.exists() and len(marker.read_text("utf-8").splitlines()) == 2:
                with marker.open("a", encoding="utf-8") as out:
                    out.write("extracted " + digest + "\n")
    return rpx


TRIAL_FLAGS = ("--batch-reverse", "--widened-single", "--inline-leaves", "--fold-countdowns",
               "--paired-math", "--inline-transfers", "--store-groups", "--scalar-mac", "--single-copy",
               "--indexed-singles")


def generation_matches(facts, trial):
    # Older stock reports lack optional keys. The trial needs positive
    # identification of every pass, even on a verified receipt hit.
    if any(facts.get(key, False) is not trial for key in (x[2:].replace("-", "_") for x in TRIAL_FLAGS)):
        return False
    # Other optional passes are outside both supported sets. Require a
    # boolean false or an absent key, including on verified generation hits.
    for key in ("multi_transfer", "adjacent_psq_loads", "adjacent_psq_stores", "paired_products"):
        if facts.get(key, False) is not False:
            return False
    for key in ("adjacent_psq_load_sites", "adjacent_psq_store_sites", "paired_product_sites"):
        value = facts.get(key, 0)
        if type(value) is not int or value:
            return False
    for key in ("inline_leaf_sites", "countdown_sites", "paired_math_sites", "inline_transfer_sites",
                "store_runs", "grouped_stores", "scalar_mac_sites", "scalar_mac_wide_sites", "single_copy_sites",
                "indexed_single_pairs"):
        sites = facts.get(key, None if trial else 0)
        if type(sites) is not int or sites < 0 or (not trial and sites):
            return False
    if facts.get("scalar_mac_wide_sites", 0) > facts.get("scalar_mac_sites", 0):
        return False
    runs = facts.get("store_runs", 0)
    return 2 * runs <= facts.get("grouped_stores", 0) <= 8 * runs


def generate(rpx, gen, log, jobs, report, force=False, *, simulation_trial=False):
    """Reuse only byte-verified generated files. CMake and the requested replay always run."""
    # Job count schedules existing chunks. recomp.py partitions before
    # pool.map and consumes results in order. Keep the common four-worker
    # receipt key for compatibility even when reducing CPU use mid-build.
    layout = ["--words-per-file", 7000]
    if simulation_trial:
        layout.extend(TRIAL_FLAGS)
    expected = report["Program sha1"]
    cache = recomp_cache.Generation(ROOT / "recomp", rpx, gen, ["--jobs", 4, *layout], expected)
    facts = None if force else cache.lookup()
    if facts is not None and generation_matches(facts, simulation_trial):
        report["Recompiler"] = "verified existing outputs"
        return facts, None
    cache.invalidate()
    report["Recompiler"] = "fresh generation"
    code = run([sys.executable, ROOT / "recomp/recomp.py", rpx, gen, "--jobs", min(jobs, 4), *layout], log)
    if code:
        raise Failed("the recompiler did not finish cleanly:\n" + tail(log))
    try:
        facts = json.loads((gen / "report.json").read_text())
    except (OSError, ValueError) as exc:
        raise Failed("missing or malformed recompiler report") from exc
    if not isinstance(facts, dict) or facts.get("sha1") != expected:
        raise Failed("recompiler report does not match the checked program")
    if not generation_matches(facts, simulation_trial):
        raise Failed("recompiler report does not match requested simulation options")
    cache.capture()
    return facts, cache


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--game", type=pathlib.Path, help="your .wua or extracted base and update directory")
    ap.add_argument("--rpx", type=pathlib.Path, help="program only, requires --build-only and excludes --game")
    ap.add_argument("--boot-build", action="store_true", help="compile generated units without optimization for first boot")
    ap.add_argument("--legacy-cpu", action="store_true", help="target baseline x86-64 without v3 or native CPU tuning")
    ap.add_argument("--local-hot-units", action="store_true", help="tune five units for local x86-64 timing only")
    ap.add_argument("--local-step-math", action="store_true",
                    help="use local hot units plus experimental paired RAM and exact rounding paths")
    ap.add_argument("--local-single-transfer", action="store_true",
                    help="also compare the single-precision transfer paths, implies --local-step-math")
    ap.add_argument("--simulation-trial", action="store_true",
                    help="build the experimental native x64 player and full-route runners without starting them. "
                         "Default folder is private/simulation-trial. No peer or release build.")
    ap.add_argument("--source-slots", action="store_true", help="check and enable the native numeric slot pilot")
    ap.add_argument("--page-digests", choices=("full","verify","cached","watch","watch_verify"), default="full",
                    help="full scans used memory. cached tracks marked pages, watch also tracks Windows writes. "
                         "verify and watch_verify compare the respective caches with a full scan")
    ap.add_argument("--regenerate", action="store_true", help="ignore the private generation receipt and regenerate C++")
    ap.add_argument("--script", type=pathlib.Path, help="what the players press; without it, nothing")
    ap.add_argument("--frames", type=int, default=3600)
    ap.add_argument("--from-frame", type=int, default=0, help="write hashes only from this frame on")
    ap.add_argument("--jobs", type=int, default=0)
    ap.add_argument("--folder", type=pathlib.Path)
    ap.add_argument("--build-only", action="store_true", help="stop after compiling (Task 5)")
    ap.add_argument("--player", action="store_true",
                    help="also link the local windowed player from the same generated objects, without starting it")
    ap.add_argument("--landing-player", action="store_true",
                    help="build the checked US v304 player for offline Legacy per-seat aerial landing. "
                         "Implies --player --build-only. Default folder is private/landing-player.")
    ap.add_argument("--full-route-build", action="store_true",
                    help="build headless, rollback_trial and correction_cost together for full_route.py "
                         "in Release mode, implies --build-only")
    ap.add_argument("--peer-deps", type=pathlib.Path,
                    help="with --full-route-build, also link s4_direct_title against local ENet and Monocypher")
    ap.add_argument("--fast", action="store_true", help="without the check for wrong returns")
    ap.add_argument("--other-file", action="store_true", help="for tests: accept a program that is not the target")
    ap.add_argument("--clean", action="store_true")
    args = ap.parse_args()
    if args.landing_player:
        if (not args.game or args.rpx or args.script or args.clean or args.other_file or args.boot_build
                or args.fast or args.source_slots or args.full_route_build or args.peer_deps or args.simulation_trial
                or args.local_hot_units or args.local_step_math or args.local_single_transfer):
            ap.error("--landing-player requires --game and an optimized standalone build with return checks, "
                     "without replays, source slots, route targets, peers or experimental CPU options")
        args.player = args.build_only = True
        if args.folder is None:
            args.folder = ROOT / "private/landing-player"
    if args.simulation_trial:
        if (args.peer_deps or args.legacy_cpu or args.local_hot_units or args.local_step_math or
                args.local_single_transfer or args.source_slots or args.fast):
            ap.error("--simulation-trial requires native optimized CPU defaults and return checks, "
                     "without peers, source slots or separate CPU experiments")
        args.full_route_build = args.player = True
    if args.folder is None:
        args.folder = ROOT / "private" / "simulation-trial" if args.simulation_trial else ROOT / "private"
    if args.player and args.clean:
        ap.error("--player cannot be combined with --clean")
    if args.full_route_build:
        if args.boot_build or args.clean or args.script:
            ap.error("--full-route-build cannot be combined with --boot-build, --clean or --script")
        args.build_only = True
    step_math = args.local_step_math or args.local_single_transfer
    local_cpu = args.local_hot_units or step_math
    if args.peer_deps:
        if not args.full_route_build or local_cpu or args.other_file:
            ap.error("--peer-deps requires --full-route-build with the standard title and CPU path")
        deps = args.peer_deps.resolve()
        if not all((deps / name).is_file() for name in
                   ("enet/include/enet/enet.h", "monocypher/monocypher.c", "monocypher/monocypher-ed25519.c")):
            raise Failed("missing local ENet or Monocypher sources")
    if args.legacy_cpu and local_cpu:
        ap.error("--legacy-cpu cannot be combined with local CPU experiments")
    if local_cpu and args.boot_build:
        ap.error("local timing requires an optimized build")
    p = args.folder.resolve()
    if args.landing_player:
        # The launcher requires an explicit --player-build NAME in private/.
        if (p.parent != ROOT / "private" or args.folder.absolute() != p or
                not re.fullmatch(r"[A-Za-z0-9_-][A-Za-z0-9 _-]{0,63}", p.name) or p.name.endswith(" ") or
                p.name.lower() in ("full", "launcher", "simulation-trial") or
                re.fullmatch(r"(?i:CON|PRN|AUX|NUL|COM[0-9]|LPT[0-9])", p.name) or
                (p / "build/peers").exists() or (p / "build/.s4-player-trial-v1").exists()):
            ap.error("--landing-player needs a separate standalone folder in private/NAME")
    if args.simulation_trial and (p in ((ROOT / "private").resolve(), (ROOT / "private/full").resolve())
                                  or (p / "build/peers").exists()):
        ap.error("--simulation-trial needs a separate folder outside the default and peer builds")
    if args.peer_deps and (p / "build/.s4-player-trial-v1").exists():
        ap.error("--peer-deps needs a separate folder from the simulation trial")
    made = [p / "generated", p / "build", p / "dumps/cross_f.rpx", p / "evidence/run1.txt", p / "evidence/run2.txt"]
    if args.rpx and (not args.build_only or args.game):
        raise Failed("--rpx requires --build-only and cannot be combined with --game")
    protect_inputs(p, made, args)
    previous = previous_player(p / "build")
    if args.landing_player and ("simulation_trial" in previous or previous.get("layout") == "peer"):
        ap.error("--landing-player cannot reuse a trial or peer player folder")
    if args.clean:
        marker = ownership(p, made, True)
        extracted = p / "dumps/cross_f.rpx"
        if extracted.is_file():
            digest = hashlib.sha1(extracted.read_bytes()).hexdigest()
            if marker.read_text("utf-8").splitlines()[-1] != "extracted " + digest:
                made.remove(extracted)
                print("Kept the existing RPX because its origin could not be verified.")
        for f in made:
            if f.is_dir():
                shutil.rmtree(f)
            elif f.exists():
                f.unlink()
        marker.unlink()
        print("Removed managed build outputs. Inputs and report kept.")
        return 0
    if args.rpx:
        if not args.rpx.is_file():
            raise Failed("no such RPX file")
    elif not args.game or not (args.game.is_file() or args.game.is_dir()):
        raise Failed("supply --game with a .wua or extracted game folder")
    if args.script and not args.script.is_file():
        raise Failed("no such input script")
    p.mkdir(parents=True, exist_ok=True)
    if p == ROOT or (ROOT in p.parents and subprocess.run(["git", "-C", str(ROOT), "check-ignore", "-q", str(p / "x")]).returncode):
        raise Failed("git does not ignore %s. Nothing from the game may be written there" % p)
    if shutil.disk_usage(p).free < NEEDS_GB * 2**30 and not args.other_file:
        raise Failed("needs %d GB free on this disk" % NEEDS_GB)
    for tool in ("clang", "clang++", "cmake", "ninja"):
        if not shutil.which(tool):
            raise Failed("%s is not on PATH. See docs/TASK-4.md" % tool)
    owner = ownership(p, made, False)
    if args.landing_player and not owner.is_file():
        raise Failed("use a fresh folder or an owned player build for --landing-player")
    jobs = args.jobs or max(1, min((os.cpu_count() or 2) - 1, int(memory_gb() / 1.5)))
    revision = (git("rev-parse", "HEAD") or "unknown") + ("-changed" if git("status", "--porcelain", "--untracked-files=no") else "")
    if args.landing_player and not re.fullmatch(r"[0-9a-f]{40}", revision):
        raise Failed("--landing-player requires a clean, known revision")
    if args.full_route_build and revision.startswith("unknown"):
        raise Failed("full_route.py requires a known revision. Build from a Git checkout.")
    report = {"Date": datetime.date.today().isoformat(), "Revision": revision, "Platform": sys.platform, "Jobs": jobs}
    report["Scope"] = "other file" if args.other_file else "target update"
    report["Input"] = "RPX only" if args.rpx else "extracted titles" if args.game.is_dir() else "archive"
    report["Generated code"] = "boot build (-O0)" if args.boot_build else "optimized"
    if args.landing_player:
        report["Landing player"] = "offline Legacy per-seat aerial landing"
    if args.simulation_trial:
        report["Simulation trial"] = "private diagnostic, " + " ".join(TRIAL_FLAGS) + " packed-transfer mutex-pair"
    report["Source slots"] = "requested" if args.source_slots else "off"
    report["Return checks"] = "off" if args.fast else "on"
    if args.legacy_cpu:
        report["CPU target"] = "legacy-cpu (baseline x86-64, not hardware validated)"
    if local_cpu:
        report["Local CPU experiment"] = "hot units and step math" if step_math else "hot units"
        if args.local_single_transfer:
            report["Local CPU experiment"] += " with single transfers"
    report["Check"] = "build only" if args.build_only else ("scripted replay" if args.script else "idle replay")
    complete = False
    pending_cache = None
    logs = p / "logs"

    def step(name, start):
        print("%-34s %s" % (name, datetime.timedelta(seconds=int(time.time() - start))), flush=True)

    try:
        t = time.time()
        build = p / "build"
        # A trial image can be byte-identical to stock. If the next
        # invocation only builds headless, retire the trial player receipt
        # before touching generated files. Unrelated stock builds retain it.
        trial_player = build / ".s4-player-trial-v1"
        # The special player can share an image with stock. Retire the
        # capability even for a headless-only rebuild or layout switch.
        if args.player or trial_player.exists() or "landing_player" in previous:
            player_receipt(build, args.peer_deps)
            if args.simulation_trial:
                trial_player.touch()
        common = ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_C_COMPILER=clang", "-DCMAKE_CXX_COMPILER=clang++"]
        common.append("-DS4_LEGACY_CPU=" + ("ON" if args.legacy_cpu else "OFF"))
        rpx = program(args, p, common, report)
        step("1. program found and checked", t)

        t = time.time()
        gen = p / "generated"
        generation = {"simulation_trial": True} if args.simulation_trial else {}
        facts, pending_cache = generate(rpx, gen, logs / "recomp.txt", jobs, report, args.regenerate, **generation)
        if args.simulation_trial:
            report["Inline leaf sites"] = facts["inline_leaf_sites"]
            report["Countdown sites"] = facts["countdown_sites"]
            report["Paired math sites"] = facts["paired_math_sites"]
            report["Inline transfer sites"] = facts["inline_transfer_sites"]
            report["Single copy sites"] = facts["single_copy_sites"]
            report["Indexed load pairs"] = facts["indexed_single_pairs"]
            report["Scalar fused sites"] = facts["scalar_mac_sites"]
            report["Widened scalar fused sites"] = facts["scalar_mac_wide_sites"]
            report["Store runs"] = facts["store_runs"]
            report["Grouped stores"] = facts["grouped_stores"]
        for k in ("functions", "instructions", "files"):
            report["Generated " + k] = facts.get(k)
        step("2. " + report["Recompiler"], t)

        t = time.time()
        game = build / "game"
        project = ROOT
        if args.landing_player:
            landing_units(gen, game)
        if args.peer_deps:
            # The session project includes the existing engine and game_code
            # object targets under driver/. Do not compile a second guest.
            project = ROOT / "tests/session"
            game = build / "peers"
            common.extend(["-DS4_DEPENDENCIES=" + deps.as_posix(), "-DS4_TITLE_RPX=" + rpx.as_posix()])
        if run(["cmake", "-S", project, "-B", game, *common, "-DS4_GENERATED=" + gen.as_posix(), "-DS4_REVISION=" + revision,
                "-DS4_BOOT_BUILD=" + ("ON" if args.boot_build else "OFF"),
                "-DS4_PAGE_DIGEST_MODE=" + args.page_digests.upper(), "-DS4_PROFILE_SLICES=OFF",
                "-DS4_TRACE_WAITS=OFF", "-DS4_PRIVATE_ATTACHMENT_TRACE=OFF",
                "-DS4_LOCAL_PGO=OFF", "-DS4_LOCAL_PROFILE=",
                "-DS4_LOCAL_PSQ_ZERO=OFF", "-DS4_LOCAL_PAIRED_LOAD=OFF", "-DS4_LOCAL_HEAP_TAIL=OFF",
                "-DS4_LOCAL_PACKED_TRANSFER=" + ("ON" if args.simulation_trial else "OFF"),
                "-DS4_LOCAL_MUTEX_PAIR=" + ("ON" if args.simulation_trial else "OFF"),
                "-DS4_LOCAL_JUMP_TIMINGS=", "-DS4_LOCAL_FRAME_STEP=OFF",
                "-DS4_NEUTRAL_LANDING=" + ("ON" if args.landing_player else "OFF"),
                "-DS4_LOCAL_HOT_UNITS=" + ("ON" if local_cpu else "OFF"),
                "-DS4_LOCAL_STEP_MATH=" + ("ON" if step_math else "OFF"),
                "-DS4_LOCAL_SINGLE_TRANSFER=" + ("ON" if args.local_single_transfer else "OFF"),
                "-DS4_SOURCE_SLOTS=" + ("ON" if args.source_slots else "OFF"),
                "-DS4_CHECK_RETURNS=" + ("OFF" if args.fast else "ON")], logs / "configure.txt"):
            raise Failed("CMake failed:\n" + tail(logs / "configure.txt"))
        # Share one configured object graph. Each additional runner links a
        # full copy of the game, so only request these for the owner check.
        targets = ["headless", "play"] if args.player else ["headless"]
        if args.full_route_build:
            targets.extend(["rollback_trial", "correction_cost"])
            if args.peer_deps:
                targets.append("s4_direct_title")
                report["Replay runner folder"] = "build/peers/driver"
                report["Title peer folder"] = "build/peers"
        if args.full_route_build or args.player:
            report["Requested targets"] = ", ".join(targets)
        if run(["cmake", "--build", game, "-j", jobs, "--target", *targets, "--", "-k", "0"], logs / "compile.txt"):
            text = (logs / "compile.txt").read_text("utf-8", "replace")
            report["Files that do not compile"] = len(re.findall(r"^FAILED: ", text, re.M))
            errors = [line for line in text.splitlines() if "error:" in line][:10]
            raise Failed("it does not all compile:\n" + "\n".join(errors or [tail(logs / "compile.txt")]))
        if args.landing_player:
            landing_units(gen, game, linked=True)
        if args.full_route_build or args.player:
            runner_dir = game / "driver" if args.peer_deps else game
            artifacts = [gen / "image.bin"]
            for name in targets:
                directory = game if name == "s4_direct_title" else runner_dir
                artifacts.append(directory / (name + EXE))
            for artifact in artifacts:
                if not artifact.is_file() or not artifact.stat().st_size:
                    purpose = "full-route" if args.full_route_build else "player"
                    raise Failed(f"missing or empty {purpose} output: {artifact.name}")
            if args.player:
                report["Player executable"] = (runner_dir / ("play" + EXE)).relative_to(p).as_posix()
        # A failed ordinary rebuild must never expose the previous trial's
        # headless binary. The player receipt remains pending until republished.
        if not args.simulation_trial and trial_player.exists():
            headless = game / ("headless" + EXE)
            if not headless.is_file() or not headless.stat().st_size:
                raise Failed("missing stock headless replacement")
            trial_player.unlink()
        report["Compiled"] = "all %s files, linked" % facts.get("files")
        if args.source_slots:
            report["Source slots"] = "checked and linked"
        step("3. compiled", t)
        if args.build_only:
            if args.player:
                player_receipt(build, args.peer_deps, gen / "image.bin", runner_dir / ("play" + EXE),
                               simulation_trial=args.simulation_trial, landing_player=args.landing_player)
            complete = True
            return 0

        t = time.time()
        proof = p / "evidence"
        proof.mkdir(exist_ok=True)
        script = args.script.resolve() if args.script else proof / "idle.txt"
        if not args.script:
            script.write_text(IDLE, "ascii")
        shutil.copyfile(script, proof / "input.txt") if script != proof / "input.txt" else None
        report["Frames asked for"] = args.frames
        codes = []
        for n in (1, 2):
            out = proof / ("run%d.txt" % n)
            out.unlink(missing_ok=True)
            # Short names relative to the folder: Windows gives them to the program in an old code page
            codes.append(run([game / ("headless" + EXE), "--image", "generated/image.bin", "--game", args.game.resolve(), "--script", "evidence/input.txt",
                              "--frames", args.frames, "--from", args.from_frame, "--log", "evidence/run%d.txt" % n], logs / ("run%d.txt" % n), cwd=p))
            if not out.exists():
                raise Failed("the game did not start:\n" + tail(logs / ("run%d.txt" % n)))
        a, b = proof / "run1.txt", proof / "run2.txt"
        for line in a.read_text("ascii").splitlines():
            k, _, v = line.partition(" ")
            if k in ("build", "script", "start_time", "system_functions_missing"):
                report["Run " + k] = v
        done = [line.split() for line in a.read_text("ascii").splitlines() if line[:1].isdigit()]
        report["Frames completed"] = int(done[-1][0]) + 1 if done else 0
        report["Pictures shown by the game"] = int(done[-1][1]) if done else 0
        wrong = compare(a, b, (args.from_frame, args.frames), revision, legacy_cpu=args.legacy_cpu)
        step("4. played twice", t)
        if any(codes) or wrong:
            last = tail(logs / "run1.txt", 40)
            said = [line for line in last.splitlines() if line.startswith(("Not written yet", "STOPPED"))]
            report["Two runs"] = wrong or "the same"
            raise Failed((wrong or "the game stopped") + "\n" + ("\n".join(said) or last))
        report["Two runs"] = "the same on every frame"
        if args.player:
            player_receipt(build, args.peer_deps, gen / "image.bin", runner_dir / ("play" + EXE))
        complete = True
        return 0
    except recomp_cache.Unsafe as e:
        report["Stopped"] = str(e)
        raise Failed(str(e)) from e
    except Failed as e:
        report["Stopped"] = str(e)
        raise
    finally:
        report["Result"] = "DONE" if complete else "NOT DONE"
        (p / "evidence").mkdir(exist_ok=True)
        (p / "evidence/report.txt").write_text("".join("%s: %s\n" % kv for kv in report.items()), "utf-8")
        if complete and pending_cache:
            try:
                pending_cache.publish()
            except (OSError, recomp_cache.Unsafe):
                print("Generation receipt unavailable. The next build will regenerate C++.")
        print("report: %s" % (p / "evidence/report.txt"))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Failed as e:
        print("STOPPED: %s" % e, file=sys.stderr)
        sys.exit(1)
