"""Relink graphics tests with current graphics and memory sources using Windows fixture objects.
SPDX-License-Identifier: GPL-3.0-or-later
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile


def main():
    root = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--draws", action="store_true", help="exercise the draw bridge and synthetic bindings")
    mode.add_argument("--shader", action="store_true", help="exercise the straight-line Latte interpreter")
    mode.add_argument("--card", action="store_true", help="the same as --output, drawn with Vulkan")
    mode.add_argument("--shaders", action="store_true", help="random shaders on the CPU and with Vulkan, compared bit for bit")
    mode.add_argument("--output", action="store_true", help="exercise depth, stencil, blending, copies and reused targets")
    parser.add_argument("--fixture", type=Path, default=root / "build/driver-fixture/out",
                        help="Ninja Release fixture compiled with S4_CHECK_RETURNS")
    args = parser.parse_args()
    out = args.fixture.resolve()
    if sys.platform != "win32":
        parser.error("this relink helper expects Windows x64, Clang and a Visual Studio developer shell")
    objects = []
    for component in ("engine", "game_code"):
        # card_check --fixture also builds scheduler.cpp.card.obj here.
        # Link only the ordinary CMake objects, once per source.
        paths = sorted((out / "CMakeFiles" / f"{component}.dir").rglob("*.cpp.obj"))
        if not paths:
            parser.error(f"missing {component} fixture objects")
        objects.extend(p for p in paths if args.shader or p.name != "gx2.cpp.obj")
    native = [out / name for name in ("fiber_switch.obj", "content.lib", "zstd_reader.lib")]
    if not all(p.is_file() for p in native):
        parser.error("missing fixture libraries")
    with tempfile.TemporaryDirectory() as folder:
        exe = Path(folder) / "aperture.exe"
        source = ["tests/gfx/latte.cpp"] if args.shader else [
            "tests/gfx/output.cpp" if args.output or args.card else "tests/gfx/shaders.cpp" if args.shaders else "tests/gfx/draw_bridge.cpp" if args.draws else "tests/gfx/aperture.cpp", "runtime/os/gx2.cpp"]
        # Older engine objects lack MEM1 write tracking or driver digest
        # sinks. Mixing them with current inline observers can give a false
        # cross-page invalidation failure.
        if args.output or args.card or args.draws or args.shaders:
            current = ["runtime/ppc/dispatch.cpp", "runtime/state/save.cpp",
                       "runtime/driver/driver.cpp"]
            replaced = {Path(name).name + ".obj" for name in current}
            objects = [obj for obj in objects if obj.name not in replaced]
            source.extend(current)
        # Relink the renderer under test too. A prebuilt fixture can predate
        # changes in vulkan_draw.cpp or any of its shader headers.
        # CPU output tests also link Pictures and its coverage device factory.
        if args.output or args.card or args.shaders:
            objects = [obj for obj in objects if obj.name != "vulkan_draw.cpp.obj"]
            source.append("runtime/gfx/vulkan_draw.cpp")
        # The instrumented scheduler records the caller via source_location.
        # Recompiled GX2 callers must use the same signature as scheduler.cpp.
        # Match only known switches, never copy arbitrary flags from a build.
        cache = out / "CMakeCache.txt"
        lines = cache.read_text(encoding="utf8", errors="replace").splitlines() if cache.is_file() else []
        switches = []
        for flag in ("S4_TRACE_WAITS", "S4_PRIVATE_ATTACHMENT_TRACE"):
            if any(line.startswith(flag + ":BOOL=") and line.split("=", 1)[1].upper()
                   in {"ON", "YES", "TRUE", "1", "Y"} for line in lines):
                switches.append("-D" + flag + "=1")
        subprocess.run(["clang++", "-std=c++20", "-O2", "-fms-runtime-lib=dll", "-DS4_CHECK_RETURNS", *switches,
                        "-ffp-contract=off", "-fno-strict-aliasing", "-I", "runtime/ppc", "-fuse-ld=lld-link",
                        *source, *objects, *native,
                        "-lshell32", "-o", exe], cwd=root, check=True)
        subprocess.run([exe, *(["--card"] if args.card else [])], check=True, timeout=600)


if __name__ == "__main__":
    main()
