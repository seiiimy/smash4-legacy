"""Only fabricated instruction streams. --native runs the generated variants."""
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


def loop(n=16, src=1, dst=2, index=5, reg=9):
    return [49 << 26 | reg << 21 | src << 16 | 4,
            14 << 26 | index << 21 | index << 16 | 1,
            10 << 26 | index << 16 | n,
            53 << 26 | reg << 21 | dst << 16 | 4,
            0x4180fff0]


def emit(p, on=True, combined=False):
    with patch.object(recomp, "program", p), patch.object(recomp, "out_dir", ROOT), \
            patch.object(recomp, "write_if_changed", return_value=True) as write:
        result = recomp._write_file((0, 0, 1, *([combined]*9)), single_copy=on,
                                    store_groups=combined, inline_transfers=combined, scalar_mac=combined)
        if result[2]:
            raise ValueError("invalid guest instruction in synthetic case")
        return write.call_args.args[1], result


class CopyTests(unittest.TestCase):
    def test_basic_and_combined(self):
        for n in (4, 12, 16, 63, 64):
            for together in (False, True):
                p = program(loop(n))
                old, baseline = emit(p, False, together)
                self.assertNotIn("single_copy", old)
                if not together:
                    self.assertEqual(len(baseline), 5)
                text, report = emit(p, True, together)
                self.assertEqual(report[5]["single_copy"], 1)
                self.assertIn('#include "single_copy.h"', text)
                self.assertIn(f"if (ppc::single_copy<{n}>(c, m, c.r[1], c.r[2], c.r[5], c.f[9])) "
                              "goto L_00000014;", text)
                self.assertEqual(text.count("L_00000014:;"), 1)
                self.assertEqual(text.count("ppc::backedge(c)"), 1)
                self.assertEqual(old, "\n".join(l for l in text.split("\n")
                                               if "single_copy" not in l and l != "L_00000014:;"))

    def unchanged(self, p):
        self.assertEqual(emit(p)[0], emit(p, False)[0])

    def test_no_interior_entry(self):
        for field in ("entries", "switch"):
            for off in (4, 8, 12, 16):
                p = program(loop())
                setattr(p, field, {0: {off}})
                self.unchanged(p)
        self.unchanged(program([0x48000008] + loop()))

    def test_rejects_aliases_wrong_registers_and_boundaries(self):
        for kwargs in (dict(n=3), dict(n=65), dict(src=2), dict(src=5), dict(dst=5), dict(index=0)):
            self.unchanged(program(loop(**kwargs)))
        # Vary direction, increments, compare field and indices, and branch.
        for pos, bit in ((0, 0), (1, 1), (1, 16), (2, 23), (2, 16), (3, 0), (3, 21),
                         (4, 21), (4, 16), (4, 2)):
            altered = loop()
            altered[pos] ^= 1 << bit
            self.unchanged(program(altered))
        self.unchanged(program([*loop()[:2], 0x60000000, *loop()[2:]]))

    def test_multiple_loops_and_permuted_roles(self):
        text, report = emit(program(loop() + loop(11, 25, 7, 12, 0)))
        self.assertEqual(report[5]["single_copy"], 2)
        self.assertIn("single_copy<11>(c, m, c.r[25], c.r[7], c.r[12], c.f[0])", text)

    def test_cli(self):
        p = program(loop())
        with tempfile.TemporaryDirectory() as td, patch.object(recomp, "Rpx", return_value=p.rpx), \
                patch.object(recomp, "Program", return_value=p), patch.object(recomp, "program", None), \
                patch.object(recomp, "out_dir", None), redirect_stdout(StringIO()):
            fixture = Path(td, "fixture")
            fixture.write_bytes(b"synthetic")
            for on in (False, True, False):
                args = ["recomp.py", str(fixture), td, "--jobs", "1", "--widened-single"]
                if on:
                    args.append("--single-copy")
                with patch.object(sys, "argv", args):
                    recomp.main()
                fields = json.loads(Path(td, "report.json").read_text())
                self.assertEqual(fields.get("single_copy_sites"), 1 if on else None)


def native(bench):
    with tempfile.TemporaryDirectory() as td:
        generated = []
        for n in (4,16,64):
            for on in (False, True):
                text, _ = emit(program(loop(n)), on)
                name = ("fast" if on else "plain") + str(n)
                generated.append(text.replace("f_00000000", name))
        Path(td, "copy_cases.h").write_text("\n".join(generated))
        binary = Path(td, "copy.exe" if os.name == "nt" else "copy")
        args = [os.environ.get("CXX", "clang++"), "-std=c++20", "-O3", "-march=x86-64-v3", "-ffp-contract=off",
                "-Wall", "-Wextra", "-Werror", "-I", str(ROOT/"runtime/ppc"), "-I", td,
                str(Path(__file__).with_name("single_copy.cpp")), "-o", str(binary)]
        subprocess.run(args, check=True)
        subprocess.run([str(binary), *(["--bench"] if bench else [])], check=True)


if __name__ == "__main__":
    if sys.argv[1:] in (["--native"], ["--bench"]):
        native(sys.argv[1] == "--bench")
    else:
        unittest.main()
