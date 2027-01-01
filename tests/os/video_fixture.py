"""Build two synthetic H.264 access units and compare the guest decoder to local FFmpeg.

Run python tests/os/video_fixture.py build/windows-os/video_check.exe after
the Windows OS test build. Requires local FFmpeg with libx264. No game data.
SPDX-License-Identifier: GPL-3.0-or-later
"""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile


def ffmpeg(data, *args):
    cmd = ["ffmpeg", "-nostdin", "-loglevel", "error", "-threads", "1", "-filter_threads", "1",
           *args, "-an", "-threads", "1", "pipe:1"]
    return subprocess.run(cmd, input=data, check=True, stdout=subprocess.PIPE, timeout=30).stdout


def run(program, profile, unavailable):
    # Original YUV test blocks. Change a small region so the second frame
    # depends on a reference and includes at least one non-skipped block.
    source = bytearray()
    for i in range(2):
        source.extend(64 + (x // 8 + y // 8) * 8 + 32 * (i and x < 16 and y < 16)
                      for y in range(48) for x in range(64))
        source.extend(bytes([80]) * (32 * 24) + bytes([182]) * (32 * 24))
    encoded = ffmpeg(source, "-f", "rawvideo", "-pix_fmt", "yuv420p", "-s", "64x48",
                     "-r", "30", "-i", "pipe:0", "-c:v", "libx264", "-profile:v", profile,
                     "-x264-params", "aud=1:keyint=30:scenecut=0:bframes=0:threads=1", "-f", "h264")
    offsets = [m.start() for m in re.finditer(rb"\x00\x00\x00?\x01\x09", encoded)]
    if len(offsets) != 2 or offsets[0] != 0:
        raise RuntimeError("expected exactly two access units")
    a, b = encoded[:offsets[1]], encoded[offsets[1]:]
    def types(frame):
        return {m[1][0] & 31 for m in re.finditer(rb"\x00\x00\x01(.)", frame, re.S)}
    if not {5, 7, 8} <= types(a) or 1 not in types(b) or 5 in types(b):
        raise RuntimeError("expected an IDR and a dependent P frame")
    raw = ffmpeg(encoded, "-f", "h264", "-i", "pipe:0", "-pix_fmt", "nv12", "-f", "rawvideo")
    if len(raw) != 2 * 64 * 72:
        raise RuntimeError("unexpected reference output size")
    with tempfile.TemporaryDirectory(dir=program.parent) as directory:
        files = [Path(directory) / name for name in ("first.h264", "next.h264", "first.nv12", "next.nv12")]
        for file, data in zip(files, (a, b, raw[:4608], raw[4608:])):
            file.write_bytes(data)
        print("Checking", profile, flush=True)
        # The playback and rollback passes now decode over 500 pictures per profile.
        subprocess.run([program, *files, *(["--unavailable"] if unavailable else [])], check=True, timeout=120)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("program", type=Path)
    parser.add_argument("--unavailable", action="store_true", help="check a build with S4_NO_MF_VIDEO")
    args = parser.parse_args()
    for profile in ("baseline", "main", "high"):
        run(args.program.resolve(strict=True), profile, args.unavailable)
