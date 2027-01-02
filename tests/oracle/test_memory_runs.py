"""Synthetic D-form access runs. Use --native or --bench for differential C++."""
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
from test_widened_single import arithmetic


def d(op, reg, offset, base=1):
    return op << 26 | reg << 21 | base << 16 | (offset & 65535)


def emit(p, on=True, combined=True):
    flags = dict(store_groups=combined, inline_transfers=combined, single_copy=combined,
                 scalar_mac=combined, memory_runs=on)
    with patch.object(recomp, "program", p), patch.object(recomp, "out_dir", ROOT), \
            patch.object(recomp, "write_if_changed", return_value=True) as save:
        result = recomp._write_file((0, 0, 1, *([combined]*9)), **flags)
        if result[2]:
            raise ValueError("invalid synthetic guest instruction")
        return save.call_args.args[1], result


PAIRS = [d(32, 2, 4), d(32, 3, 0)]
FLOATS = [d(48, i, 4*i) for i in range(4)]
MIX = [d(32, 3, 0), d(36, 3, 4), d(42, 4, 5), d(14, 4, 7, 4),
       d(44, 4, 1), d(34, 6, 2), d(38, 6, 12), d(32, 7, 0)]
COPY = [d(50, 3, 0), d(54, 3, 4), d(48, 2, 7), d(52, 2, 2), d(40, 5, 1)]
SPARSE = [d(32, 7, -1), d(36, 7, 4091), d(34, 8, 4094)]
BASE = [d(32, 4, 8), d(32, 1, 0)]
CASES = [PAIRS, FLOATS, MIX, COPY, SPARSE, BASE]


class Runs(unittest.TestCase):
    def test_default_and_combined(self):
        p = program(MIX)
        orig, report = emit(p, False, False)
        self.assertEqual(len(report), 5)
        self.assertNotIn("memory_run", orig)
        for combined in (True, False):
            text, report = emit(p, True, combined)
            self.assertEqual(report[5]["memory_sites"], 1)
            self.assertEqual(report[5]["memory_accesses"], 7)
            self.assertEqual(report[5]["memory_writes"], 3)
            self.assertIn("ppc::memory_run<13, 1, 13>", text)
            self.assertIn("uint32_t(int32_t(int16_t(run.template read<uint16_t, 5>())))", text)
            self.assertLess(text.index("write<uint32_t, 4>"), text.index("read<uint16_t, 5>"))
            self.assertLess(text.index("c.r[4] = c.r[4] + 7u"), text.index("write<uint16_t, 1>"))

    def test_intervals_and_prior_stores(self):
        self.assertIn("memory_run<4096, 4092, 4096>", emit(program(SPARSE))[0])
        self.assertIn("memory_run<8, 0, 0>", emit(program(PAIRS))[0])
        self.assertIn("memory_run<8, 0, 0>(c, m, 0xFFFFFFFCu,",
                      emit(program([d(32, 0, -4, 0), d(32, 1, 0, 0)]))[0])
        p = program([d(36, 2, 4), d(36, 4, 8)])
        self.assertEqual(emit(p)[0], emit(p, False)[0])
        self.assertIn("store_group(", emit(p)[0])
        self.assertEqual(emit(program([d(32, 2, 4*i) for i in range(17)]))[1][5]["memory_sites"], 2)

    def test_reject_boundaries(self):
        first, last = PAIRS
        for stop in (d(14, 1, 4), d(32, 4, 3, 6), d(33, 4, 4), d(37, 4, 4),
                     0x48000008, 0x4e800421, 31 << 26 | 1 << 16 | 3 << 11 | 23 << 1,
                     24 << 26 | 2 << 21 | 1 << 16 | 1):
            p = program([first, stop, last])
            self.assertEqual(emit(p)[0], emit(p, False)[0])
        for name in ("switch", "entries"):
            p = program(PAIRS)
            setattr(p,name,{0:{4}})
            self.assertEqual(emit(p)[0], emit(p, False)[0])
        for words in ([d(32, 1, 4), last], [d(32, 4, 4093), last],
                      [first, d(14, 2, 7), d(14, 2, 3), last],
                      [0x48000008, first, last], [first, last, 0x4082fffc]):
            p = program(words)
            self.assertEqual(emit(p)[0], emit(p, False)[0])
        self.assertIn("memory_run<12, 0, 0>", emit(program(BASE))[0])

    def test_widened_proof(self):
        for load, known in ((48, True), (50, False)):
            p = program([*FLOATS, d(load, 3, 0), arithmetic(29)])
            text, _ = emit(p)
            self.assertIn(f"scalar_mac<false, false, {str(known).lower()}>", text)

    def test_cli(self):
        p = program(MIX)
        with tempfile.TemporaryDirectory() as td, patch.object(recomp, "Rpx", return_value=p.rpx), \
                patch.object(recomp, "Program", return_value=p), patch.object(recomp, "program", None), \
                patch.object(recomp, "out_dir", None), redirect_stdout(StringIO()):
            fixture = Path(td, "fixture")
            fixture.write_bytes(b"synthetic")
            for on in (True, False):
                args = ["recomp.py", str(fixture), td, "--jobs", "1", "--store-groups"]
                if on:
                    args.append("--memory-runs")
                with patch.object(sys, "argv", args):
                    recomp.main()
                report = json.loads(Path(td, "report.json").read_text())
                for key, value in (("memory_runs",True),("memory_sites",1),("memory_accesses",7),
                                   ("memory_writes",3)):
                    self.assertEqual(report.get(key), value if on else None)


def source():
    pieces = []
    for j, words in enumerate(CASES):
        for on in (False,True):
            text, meta = emit(program(words), on)
            if on and meta[5]["memory_sites"] != 1:
                raise ValueError("expected one group per case")
            pieces.append(text.replace("f_00000000", ("trial" if on else "stock") + str(j)))
    return "\n".join(pieces)


def native(bench):
    with tempfile.TemporaryDirectory() as td:
        Path(td, "memory_cases.h").write_text(source())
        binary = Path(td, "runs.exe" if os.name == "nt" else "runs")
        args = [os.environ.get("CXX","clang++"), "-std=c++20", "-O3", "-ffp-contract=off",
                "-Wall", "-Wextra", "-Werror", "-I", str(ROOT/"runtime/ppc"), "-I", td,
                str(Path(__file__).with_name("memory_run.cpp")), "-o", str(binary)]
        subprocess.run(args,check=True)
        subprocess.run([str(binary), *(["--bench"] if bench else [])],check=True)


if __name__=="__main__":
    if sys.argv[1:] in (["--native"],["--bench"]):
        native(sys.argv[1]=="--bench")
    else:
        unittest.main()
