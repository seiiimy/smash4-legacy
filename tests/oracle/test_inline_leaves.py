"""Cross-unit guest leaf tests. All inputs are synthesized here."""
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
from functions import Program

BLR = 0x4E800020
NOP = 0x60000000


def d(op, dst, base, imm=0):
    return op << 26 | dst << 21 | base << 16 | (imm & 65535)


def guest(caller, leaves):
    p = program([])
    p.start, p.end, p.guessed = [], [], []
    words = p.rpx.words[0] = []
    for group in [caller, *leaves]:
        p.start.append(4 * len(words))
        words.extend(group)
        p.end.append(4 * len(words))
        p.guessed.append(False)
    p.is_start = set(p.start)
    p.rpx.rel24 = {}
    p.index_of = lambda pc: Program.index_of(p, pc)
    p.word = lambda pc: Program.word(p, pc)
    p.branch_target = lambda pc, raw: Program.branch_target(p, pc, raw)
    return p


def link(target=8, cond=False):
    # bl / beql. A linked conditional updates LR even if not taken.
    return (0x41820001 if cond else 0x48000001) | target


def unit(p, enabled, first=0, last=1, others=False):
    options = (others,) * 6 + (enabled,)
    with patch.object(recomp, "program", p), patch.object(recomp, "out_dir", ROOT), \
            patch.object(recomp, "write_if_changed", return_value=True) as save:
        result = recomp._write_file((0, first, last, *options))
        if result[2]:
            raise ValueError("bad fixture instructions")
        return save.call_args.args[1], result


def workload(conditional=False):
    # Read a field, update its value, write back, perturb the next argument.
    # The guest loop ends at bdnz. Each target is outside the caller unit.
    caller = [d(14, 3, 15), NOP, NOP, NOP, d(14, 4, 4, 13), 0x4200FFEC, BLR]
    add = 31 << 26 | 3 << 21 | 3 << 16 | 4 << 11 | 266 << 1
    rotate = 21 << 26 | 3 << 21 | 3 << 16 | 7 << 11 | 31 << 1
    p = guest(caller, [[d(32, 3, 3), BLR], [add, rotate, d(26, 3, 3, 0x1234), BLR],
                       [d(36, 3, 15), BLR]])
    for i in range(1, 4):
        p.rpx.words[0][i] = link(p.start[i] - 4 * i, conditional and i == 2)
    return p


class Tests(unittest.TestCase):
    def test_unconditional_and_conditional(self):
        for conditional in (False, True):
            p = workload(conditional)
            old, result = unit(p, False)
            self.assertEqual(len(result), 5)
            self.assertIn("f_0000001C(c, m);", old)
            for others in (False, True):
                new, counts = unit(p, True, others=others)
                self.assertEqual(counts[5]["inline_leaves"], 3)
                self.assertNotIn("f_0000001C(", new)
                self.assertEqual(new.count("ppc::returned"), 3)
                self.assertEqual(new.count("ppc::backedge(c)"), 1)
                self.assertEqual(new.count("c.lr ="), 3)
                self.assertEqual("c.cr[0] & 2" in new, conditional)
                self.assertIn("ppc::st32", new)
                self.assertIn("ppc::ld32", new)
                if others:
                    self.assertEqual(counts[5]["paired_products"], 0)

    def test_declined_targets(self):
        for change in ("same", "entry", "setjmp", "longjmp", "switch", "import", "interior", "tail"):
            p = guest([link(), BLR], [[NOP, BLR]])
            if change == "entry":
                p.entries[1] = {12}
            if change == "setjmp":
                p.setjmp.add(8)
            if change == "longjmp":
                p.longjmp.add(1)
            if change == "switch":
                p.switch[1] = {8}
            if change == "import":
                p.rpx.import_at[8] = 0
            if change == "interior":
                p.entries[1] = {12}
                p.rpx.words[0][0] = link(12)
            if change == "tail":
                p.rpx.words[0][0] &= ~1
            last = 2 if change == "same" else 1
            old = unit(p, False, last=last)[0]
            new, counts = unit(p, True, last=last)
            self.assertEqual(new, old, change)
            self.assertEqual(counts[5]["inline_leaves"], 0)

    def test_body(self):
        for body in [[NOP] * 5 + [BLR], [BLR | 1], [NOP], [0], [0, BLR],
                     [link(), BLR], [0x4200FFFC, BLR], [0x7C0802A6, BLR]]:
            p = guest([link(), BLR], [body])
            self.assertEqual(unit(p, True)[0], unit(p, False)[0])
        for body in [[BLR], [NOP] * 4 + [BLR], [d(48, 2, 3), d(52, 2, 3), BLR]]:
            self.assertEqual(unit(guest([link(), BLR], [body]), True)[1][5]["inline_leaves"], 1)

    def test_cli(self):
        p = workload()
        with tempfile.TemporaryDirectory(dir=ROOT) as td, patch.object(recomp, "Rpx", return_value=p.rpx), \
                patch.object(recomp, "Program", return_value=p), patch.object(recomp, "program", None), \
                patch.object(recomp, "out_dir", None), redirect_stdout(StringIO()):
            fake = Path(td, "synthetic")
            fake.write_bytes(b"fixture")
            for active in (False, True, False):
                args = ["recomp.py", str(fake), td, "--jobs", "1", "--words-per-file", "7"]
                with patch.object(sys, "argv", args + (["--inline-leaves"] if active else [])):
                    self.assertEqual(recomp.main(), 0)
                report = json.loads(Path(td, "report.json").read_bytes())
                self.assertEqual(report.get("inline_leaf_sites"), 3 if active else None)
                self.assertEqual(Path(td, "code_0000.cpp").read_text(), unit(p, active)[0])
                self.assertIn("f_0000001C", Path(td, "table_000.cpp").read_text())

    def test_native_layout(self):
        code, leaves = generate()
        self.assertEqual(code.count("f_0000001C(c, m);"), 2)
        self.assertIn("void f_0000001C(ppc::Context& __restrict", leaves)
        self.assertEqual(code.count("ppc::backedge(c);"), 4)


def generate():
    code = []
    for conditional in (False, True):
        p = workload(conditional)
        for active, name in ((False, "stock"), (True, "trial")):
            text, result = unit(p, active)
            if active and result[5]["inline_leaves"] != 3:
                raise ValueError("fixture missed optimization")
            code.append(text.replace("f_00000000", name + str(int(conditional))))
    return "\n".join(code), unit(workload(), False, 1, 4)[0]


def native(bench):
    code, leaves = generate()
    with tempfile.TemporaryDirectory(dir=ROOT) as td:
        folder = Path(td)
        (folder / "calls.cpp").write_text(code)
        (folder / "leaves.cpp").write_text(leaves)
        exe = folder / "check"
        subprocess.run([os.environ.get("CXX", "clang++"), "-std=c++20", "-O3", "-fno-lto",
                        "-ffp-contract=off", "-fno-strict-aliasing",
                        *([] if bench else ["-DS4_CHECK_RETURNS"]),
                        "-I", str(ROOT / "runtime/ppc"), str(folder / "calls.cpp"),
                        str(folder / "leaves.cpp"), str(Path(__file__).with_name("inline_leaves.cpp")),
                        "-o", str(exe)], check=True)
        subprocess.run([str(exe)] + (["--bench"] if bench else []), check=True)


if __name__ == "__main__":
    if sys.argv[1:] in (["--native"], ["--bench"]):
        native(sys.argv[1] == "--bench")
    else:
        unittest.main()
