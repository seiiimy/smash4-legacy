"""Synthetic register countdown proof. --native also runs the C++ oracle and timing."""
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
from test_adjacent_psq import ROOT, decode, program, recomp, unit

STEPS = (1, 3, 16, 32, 257, 32768)
MASK = 0xffffffff


def loop(step, reg=19):
    return [13 << 26 | reg << 21 | reg << 16 | (-step & 65535), 0x4080fffc]


def enabled(p, combine=False):
    return unit(p, *([combine]*6), True)


def simulate(value, edges, step, folded):
    # Include one visible change from the poll and return an exact trace.
    trace = []
    so = 0
    while True:
        if folded and value < (1 << 31):
            n = min(value // step, 1023 - (edges & 1023))
            value -= n * step
            edges += n
        carry = int(value >= step)
        value = (value - step) & MASK
        cr = so | (8 if value >> 31 else 4 if value else 2)
        if cr & 8:
            return trace, value, edges, carry, cr
        edges = (edges + 1) & MASK
        if edges % 1024 == 0:
            trace.append((value, edges, carry, cr))
            if len(trace) == 1:
                value = step * 1025 + 1
                so = 1


class GeneratorTests(unittest.TestCase):
    def test_pattern(self):
        for k in STEPS:
            for r in (0, 1, 19, 31):
                p = program(loop(k, r))
                plain = unit(p, False)
                self.assertNotIn("countdown", plain[0])
                self.assertEqual(plain, unit(p, *([False]*7)))
                for combined in (False, True):
                    text, result = enabled(p, combined)
                    self.assertEqual(result[5]["countdowns"], 1)
                    self.assertIn(f"countdown_prefix<{k}>(c, c.r[{r}]);", text)
                    self.assertEqual(text.count("ppc::backedge(c);"), 1)
                    self.assertLess(text.index("L_00000000:;"), text.index("countdown_prefix"))
                    self.assertLess(text.index("countdown_prefix"), text.index("ppc::addc"))
                    self.assertEqual(text.split("ppc::addc",1)[1], plain[0].split("ppc::addc",1)[1])

    def test_rejected_forms(self):
        dec, branch = loop(5)
        for words in (loop(0), loop(-1), [dec ^ (1 << 16), branch],
                      [dec ^ (1 << 26), branch], [dec, branch ^ (1 << 16)],
                      [dec, branch ^ (1 << 24)], [dec, 0x60000000, 0x4080fff8],
                      [dec, 0x40800000], [dec]):
            p = program(words)
            self.assertEqual(enabled(p)[0], unit(p, False)[0])
        for name in ("entries", "switch"):
            p = program(loop(9))
            setattr(p, name, {0: {4}})
            self.assertEqual(enabled(p)[0], unit(p, False)[0])
        # Reject every single-bit mutation of the branch, including LK and
        # AA. Inspect only the matcher so invalid targets are never emitted.
        e = recomp.Emitter(program(loop(5)), fold_countdowns=True)
        for bit in range(32):
            code = [(0, decode(0, dec)), (4, decode(4, branch ^ (1 << bit)))]
            self.assertIsNone(e._countdown_prefix(code, 0, {0}))

    def test_poll_oracle(self):
        for step in STEPS:
            for edges in (0, 1, 1022, 1023, MASK-17, MASK):
                for v in (0, 1, step-1, step, step+1, step*1023, step*1024,
                          0x7fffffff, 0x80000000, 0x80000000+step-1, MASK):
                    self.assertEqual(simulate(v, edges, step, False), simulate(v, edges, step, True))

    def test_cli(self):
        p = program(loop(5) + loop(9))
        with tempfile.TemporaryDirectory(dir=ROOT) as td, patch.object(recomp, "Rpx", return_value=p.rpx), \
                patch.object(recomp, "Program", return_value=p), patch.object(recomp, "program", None), \
                patch.object(recomp, "out_dir", None), redirect_stdout(StringIO()):
            fake = Path(td, "fixture")
            fake.write_bytes(b"synthetic")
            for on in (True, False):
                args = ["recomp.py", str(fake), td, "--jobs", "1"] + (["--fold-countdowns"] if on else [])
                with patch.object(sys, "argv", args):
                    self.assertEqual(recomp.main(), 0)
                report = json.loads(Path(td, "report.json").read_bytes())
                self.assertEqual(report.get("fold_countdowns"), True if on else None)
                self.assertEqual(report.get("countdown_sites"), 2 if on else None)
        self.assertEqual(native_source().count("ppc::countdown_prefix<"), len(STEPS))


def native_source():
    pieces = []
    for i, step in enumerate(STEPS):
        reg = 0 if i == 0 else 19
        p = program(loop(step, reg))
        for label, cpp in (("plain", unit(p, False)[0]), ("trial", enabled(p)[0])):
            pieces.append(cpp.replace("f_00000000", label+str(i)))
    pieces.append("struct Case { unsigned step, reg; ppc::Fn functions[2]; };")
    pieces.append("static constexpr Case cases[] = {" + ",".join(
        f"{{{k},{0 if i == 0 else 19},{{plain{i},trial{i}}}}}" for i,k in enumerate(STEPS)) + "};")
    pieces.append(Path(__file__).with_name("countdown.cpp").read_text())
    return "\n".join(pieces)


def native():
    with tempfile.TemporaryDirectory() as folder:
        src = Path(folder, "loops.cpp")
        binary = Path(folder, "loops.exe" if os.name == "nt" else "loops")
        src.write_text(native_source())
        opts = dict(cwd=folder, timeout=120, check=True, stdin=subprocess.DEVNULL)
        subprocess.run([os.environ.get("CXX", "clang++"), "-O3", "-std=c++20", "-ffp-contract=off",
                        "-fno-strict-aliasing", "-I", ROOT/"runtime/ppc", src, "-o", binary], **opts)
        subprocess.run([binary], **opts)


if __name__ == "__main__":
    if sys.argv[1:] == ["--native"]:
        native()
    else:
        unittest.main()
