"""Synthetic indexed loads. Use --native or --bench for generated C++."""
# SPDX-License-Identifier: GPL-3.0-or-later
from contextlib import redirect_stdout
from io import StringIO
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_adjacent_psq import ROOT, program, recomp


def indexed(f, a, b, op=535):
    return 31 << 26 | f << 21 | a << 16 | b << 11 | op << 1


def rotate(d, s, n=2, mb=0, me=29):
    return 21 << 26 | s << 21 | d << 16 | n << 11 | mb << 6 | me << 1


def stream(gap):
    words = [indexed(6, 3, 4)]
    if gap:
        words += [rotate(0, 4), rotate(11, 0, 1, 0, 30)]
    words += [indexed(7, 5, 11 if gap else 4),
              59 << 26 | 8 << 21 | 6 << 16 | 9 << 11 | 7 << 6 | 29 << 1,  # fmadds
              indexed(8, 10, 4, 663),
              14 << 26 | 4 << 21 | 4 << 16 | 4,
              10 << 26 | 4 << 16 | 512]
    return words + [0x41800000 | ((-4*len(words)) & 0xffff)]


def emit(guest, enabled=True, combined=True):
    with patch.object(recomp, "program", guest), patch.object(recomp, "out_dir", ROOT), \
            patch.object(recomp, "write_if_changed", return_value=True) as save:
        report = recomp._write_file((0, 0, 1, combined), indexed_singles=enabled,
                                    scalar_mac=combined, single_copy=combined)
        if report[2]:
            raise ValueError(report[2])
        return save.call_args.args[1], report


class IndexedTests(unittest.TestCase):
    def reject(self, guest):
        text, report = emit(guest)
        self.assertEqual(text, emit(guest, False)[0])
        self.assertEqual(report[5]["indexed_singles"], 0)

    def test_loop_and_widening(self):
        for gap in (False, True):
            text, report = emit(program(stream(gap)))
            self.assertEqual(report[5]["indexed_singles"], 1)
            self.assertEqual(report[5]["scalar_mac_wide_sites"], 1)
            self.assertEqual(text.count("ppc::backedge(c)"), 1)
            self.assertEqual(text.count("ppc::from_single("), 2)
            self.assertNotIn("indexed_singles", emit(program(stream(gap)), False)[0])
            self.assertIn("indexed_singles", emit(program(stream(gap)), True, False)[0])

    def test_rejections(self):
        x, y = indexed(2, 3, 4), indexed(5, 7, 4)
        for middle in ([rotate(0, 4) | 1], [rotate(0, 4)]*3,
                       [indexed(7, 3, 4, 663)], [0x60000000]):
            self.reject(program([x, *middle, y]))
        for a, b in ((x, x), (indexed(2, 3, 4, 567), y), (x, indexed(5, 7, 4, 567))):
            self.reject(program([a, b]))
        for entry in ("entries", "switch"):
            for offset in (4, 8, 12):
                p = program(stream(True))
                setattr(p, entry, {0: {offset}})
                self.reject(p)
        self.reject(program([0x48000008, x, y]))

    def test_zero_base_and_dependent_rotations(self):
        guest = program([indexed(2, 0, 3), rotate(3, 3), rotate(3, 3, 1, 29, 7), indexed(5, 0, 3)])
        text, _ = emit(guest)
        self.assertIn("std::rotl(index0, 1)", text)
        self.assertIn("indexed_singles(c, m, c.r[3], index1, 2, 5)", text)

    def test_cli(self):
        p = program(stream(True))
        with tempfile.TemporaryDirectory() as td, patch.object(recomp, "Rpx", return_value=p.rpx), \
                patch.object(recomp, "Program", return_value=p), patch.object(recomp, "program", None), \
                patch.object(recomp, "out_dir", None), redirect_stdout(StringIO()):
            fixture = Path(td, "fixture")
            fixture.write_bytes(b"synthetic")
            for on in (False, True, False):
                args = ["recomp.py", str(fixture), td, "--jobs", "1"]
                if on:
                    args.append("--indexed-singles")
                with patch.object(sys, "argv", args):
                    recomp.main()
                report = json.loads(Path(td, "report.json").read_text())
                self.assertEqual(report.get("indexed_single_pairs"), 1 if on else None)


def native(bench):
    with tempfile.TemporaryDirectory() as td:
        units = []
        for gap in (False, True):
            for enabled in (False, True):
                text, _ = emit(program(stream(gap)), enabled)
                name = ("packed" if enabled else "plain") + str(int(gap))
                units.append(text.replace("f_00000000", name))
        Path(td, "indexed_cases.h").write_text("\n".join(units))
        binary = Path(td, "indexed.exe" if os.name == "nt" else "indexed")
        args = [os.environ.get("CXX", "clang++"), "-std=c++20", "-O3", "-march=x86-64-v3",
                "-ffp-contract=off", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT/"runtime/ppc"),
                "-I", td, str(Path(__file__).with_name("indexed_singles.cpp")), "-o", str(binary)]
        subprocess.run(args, check=True)
        subprocess.run([str(binary), *(["--bench"] if bench else [])], check=True)


if __name__ == "__main__":
    if sys.argv[1:] in (["--native"], ["--bench"]):
        native(sys.argv[1] == "--bench")
    else:
        unittest.main()
