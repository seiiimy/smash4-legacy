"""Builds the small made-up game and the headless program around it, on Windows or Linux. No game file is needed.

    python tests/driver/fixture.py            # into build/driver-fixture
    build/driver-fixture/out/headless --image build/driver-fixture/gen/image.bin --script ... --frames 600 --log a.txt

Your own test can link the same objects: see docs/HANDOFF-HERO.md. Needs Clang, CMake, Ninja, LLD and Zig
(or gcc-powerpc-linux-gnu instead of the last two). SPDX-License-Identifier: GPL-3.0-or-later
"""
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parents[1]
OUT = ROOT / "build/driver-fixture"
SCRIPT = """s4 input script 1
0 1 gamecube none 0 0 0 0 0 0
0 2 pro none 0 0 0 0 0 0
60 1 gamecube a 80 0 0 0 0 0
90 2 pro b+zl -60 0 0 0 50 0
120 1 gamecube none -100 0 0 0 0 0
"""


def run(*args):
    subprocess.run([str(a) for a in args], check=True, cwd=ROOT)


def check_restore_intervals(program):
    """Compare every emitted row, including frames after the last restore."""
    program = pathlib.Path(program).resolve()
    with tempfile.TemporaryDirectory(dir=OUT) as directory:
        path = pathlib.Path(directory)
        (path / "pads.txt").write_text(SCRIPT, "ascii")
        frames, start = 133, 61
        def trace(name, *options, code=0, audio=False):
            result = subprocess.run([program, "--image", OUT / "gen/image.bin", "--script", "pads.txt",
                                     "--frames", str(frames), "--from", str(start), "--log", name, *options],
                                    cwd=directory, stderr=subprocess.PIPE, text=True,
                                    env=dict(os.environ, S4_AUDIO_TRACE="1" if audio else "0"))
            if result.returncode != code:
                sys.exit(f"BAD: {options} ended with {result.returncode}: {result.stderr[-500:]}")
            rows = [line.split() for line in result.stderr.splitlines() if line.startswith("AUDIO ")]
            if len(rows) != (frames if audio else 0):
                sys.exit("BAD: audio trace must count only forward ticks, including those before --from")
            for tick, row in enumerate(rows):
                if len(row) != 8 or row[1:3] != [str(tick), "tv"] or row[5] != "pad":
                    sys.exit("BAD: missing or repeated audio tick")
                for i in (3, 6):
                    if not 0 <= int(row[i+1]) <= int(row[i]):
                        sys.exit("BAD: inconsistent audio block counts")
            if audio and not any(int(row[4]) for row in rows):
                sys.exit("BAD: missing synthetic TV signal")
            if not code:
                return (path / name).read_bytes().splitlines()

        plain = trace("plain.txt")
        if plain[-1:] != [b"complete"] or len(plain) != 11 + frames - start + 1:
            sys.exit("BAD: missing straight trace rows")
        # 7 reuses the previous endpoint immediately. 8 and 13 cross the
        # log boundary and leave a tail. Also check a single and zero restores.
        for interval in (7, 8, 13, frames, 1000000):
            draw = ("--draw", "cpu", "--draw-from-to", "57-68", "--warm-up", "3") if interval == 8 else ()
            actual = trace(f"every-{interval}.txt", "--check-restore", str(interval), *draw, audio=interval == 8)
            footer = f"restores {frames // interval} different 0".encode("ascii")
            if actual != [*plain[:-1], footer, b"complete"]:
                sys.exit(f"BAD: restore interval {interval} changed the trace or count")
        trace("invalid.txt", "--check-restore", "6", code=2)
    print("PASS: adjacent, spaced, partial-tail and disabled-by-range restore checks")


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    guest, imports, elf, rpx = HERE / "guest.c", OUT / "imports.S", OUT / "guest.elf", OUT / "guest.rpx"
    imports.write_bytes(subprocess.check_output([sys.executable, str(ROOT / "tests/os/imports.py"), str(guest)]))
    plain = ["-O2", "-ffreestanding", "-fno-pic", "-fno-stack-protector", "-fno-jump-tables", "-ffp-contract=off", "-w"]
    gcc, lld = shutil.which("powerpc-linux-gnu-gcc"), shutil.which("ld.lld")
    link = ROOT / "tests/program/link.ld"
    if shutil.which("zig") and lld:
        for src in (guest, imports):
            run("zig", "cc", "-target", "powerpc-freestanding-none", "-mcpu=750", *plain, "-c", src, "-o", OUT / (src.stem + ".o"))
        run(lld, "-m", "elf32ppc", "--emit-relocs", "-T", link, "-e", "entry", OUT / "guest.o", OUT / "imports.o", "-o", elf)
    elif gcc:
        run(gcc, "-mcpu=750", "-mhard-float", "-fno-pie", "-fno-asynchronous-unwind-tables", *plain, "-nostdlib", "-msdata=none", "-static", "-no-pie",
            "-Wl,--emit-relocs,--build-id=none", "-T", link, "-Wl,-e,entry", guest, imports, "-o", elf)
    else:
        sys.exit("needs zig and ld.lld, or powerpc-linux-gnu-gcc")
    run(sys.executable, ROOT / "tests/program/to_rpx.py", elf, rpx)
    run(sys.executable, ROOT / "recomp/recomp.py", rpx, OUT / "gen", "--jobs", "1")
    run("cmake", "-S", ROOT, "-B", OUT / "out", "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_C_COMPILER=clang", "-DCMAKE_CXX_COMPILER=clang++",
        "-DS4_GENERATED=" + (OUT / "gen").as_posix(), "-DS4_CHECK_RETURNS=ON")
    run("cmake", "--build", OUT / "out")
    (OUT / "input.txt").write_text(SCRIPT, "ascii")
    program = OUT / "out" / ("headless.exe" if sys.platform == "win32" else "headless")
    run(program.with_name("input_path" + program.suffix), OUT / "gen/image.bin")
    run(program.with_name("refresh_response" + program.suffix), OUT / "gen/image.bin")
    check_restore_intervals(program)
    logs = [OUT / "run1.txt", OUT / "run2.txt"]
    for log in logs:
        run(program, "--image", OUT / "gen/image.bin", "--script", OUT / "input.txt", "--frames", "600", "--log", log, "--check-restore", "7")
    if logs[0].read_bytes() != logs[1].read_bytes() or not logs[0].read_bytes().endswith(b"different 0\ncomplete\n"):
        sys.exit("BAD: the two runs differ")
    # Two pictures between regular progress reports. Exclude lead-in frames and continuous runs.
    with tempfile.TemporaryDirectory(dir=OUT) as directory:
        for sparse in (True, False):
            args = ["--sample-only"] if sparse else []
            result = subprocess.run([program, "--image", OUT / "gen/image.bin", "--script", OUT / "input.txt",
                                     "--frames", "12", "--log", "short.txt", "--draw", "cpu", "--pictures", "3,9", *args],
                                    cwd=directory, check=True, stderr=subprocess.PIPE, text=True)
            samples = [line for line in result.stderr.splitlines() if line.startswith("SAMPLE ")]
            expected = [f"SAMPLE through frame {f}: 0 drawn, 0 approximate, 0 left out, 0 scene clears" for f in (3, 9)]
            if samples != (expected if sparse else []) or "DRAWN 0 of 0 draws" not in result.stderr:
                sys.exit("BAD: missing or unexpected sample counters")
        # Windows: every frame of them and of their warm-up, nothing else but the pictures asked for with the two frames before, and
        # times of the windows alone. The game itself does not notice.
        def drawn(*more, code=0, frames=700):
            result = subprocess.run([program, "--image", OUT / "gen/image.bin", "--script", OUT / "input.txt", "--frames", str(frames), "--log", "short.txt", *more],
                                    cwd=directory, stderr=subprocess.PIPE, text=True)
            if result.returncode != code:
                sys.exit(f"BAD: {more} ended with {result.returncode}")
            return result.stderr
        column = lambda name: [int(line.split()[0]) for line in (pathlib.Path(directory) / name).read_text().splitlines()[1:]]
        drawn()
        plain = (pathlib.Path(directory) / "short.txt").read_bytes()
        draw, windows = ("--draw", "cpu", "--draw-from-to", "20-50,612-640"), [*range(20, 51), *range(612, 641)]
        for more, warm_up, outside in (((), 60, []), (("--warm-up", "5", "--sample-only"), 5, [7, 8, 9, 698, 699])):
            said = drawn(*draw, "--pictures", "20,50,640" + (",9,700" if outside else ""), *more, frames=700)
            expected = sorted({f for a, b in ((20, 50), (612, 640)) for f in range(max(0, a - warm_up), b + 1)} | set(outside))
            if column("screens.txt") != expected or column("times.txt") != windows or (pathlib.Path(directory) / "short.txt").read_bytes() != plain:
                sys.exit("BAD: other frames than the windows were drawn or timed, or drawing changed the game")
            rows = [f"{a} {b} {max(0, a - warm_up)} {b - a + 1} 0" for a, b in ((20, 50), (612, 640))]
            if (pathlib.Path(directory) / "windows.txt").read_text().splitlines()[1:] != [f"warm_up {warm_up}", "scene_clears_on 0", "scene_clears 0", "first last drawn_from frames scene_clears", *rows]:
                sys.exit("BAD: windows.txt does not say what was drawn")
            if [int(line.split()[3][:-1]) for line in said.splitlines() if line.startswith("SAMPLE ")] != ([9] if outside else []) + [20, 50, 640]:
                sys.exit("BAD: pictures of other frames than asked for")
        for wrong in (("--draw-from-to", "20-50"), ("--draw", "cpu", "--warm-up", "5"), (*draw, "--pictures", "51"), *(("--draw", "cpu", "--draw-from-to", w) for w in ("50-20", "20-50,50-60", "20", "20-", "20-50,", "20-700", "a-b", ""))):
            drawn(*wrong, code=2)
    print("PASS: built, and two runs of 600 frames are the same. Everything is in", OUT)


if __name__ == "__main__":
    main()
