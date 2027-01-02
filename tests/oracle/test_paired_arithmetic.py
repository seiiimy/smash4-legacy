"""Generate and compare synthetic paired instructions in the real recompiler."""
# SPDX-License-Identifier: GPL-3.0-or-later
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_adjacent_psq import program, unit, ROOT

OPS = (20, 21, 25, 12, 13, 28, 29, 30, 31, 14, 15)


def op(xo, dst, left=1, right=2, factor=3, record=0):
    b = 0 if xo in (12, 13, 25) else right
    k = 0 if xo in (20, 21) else factor
    return 4 << 26 | dst << 21 | left << 16 | b << 11 | k << 6 | xo << 1 | record


def emit(words, enabled=True):
    return unit(program(words), True, *([False]*7), enabled)


def streams():
    # Same-register feedback, independent channels, and broadcast matrix rows.
    # Each operation must round before the next instruction reads its result.
    return [
        [op(21, 5, 2, 3), op(20, 6, 3, 2)] + [
            w for i in range(4) for w in (op(25, 10+i, 10+i, factor=5),
                                         op(25, 14+i, 14+i, factor=6),
                                         op(21, 10+i, 10+i, 14+i))],
        [op(21, 5, 2, 3)] + [
            w for i in range(4) for w in (op(12, 10+i, 10+i, factor=5),
                                         op(15, 10+i, 1, 10+i, 5), op(20, 14+i, 10+i, 2))],
        [w for i in range(4) for w in (op(25, 10+i, 10+i), op(21, 14+i, 10+i, 2),
                                       op(29, 10+i, 1, 14+i, 3))],
    ]


class EmitterChecks(unittest.TestCase):
    def test_default_and_receipt(self):
        words = [op(x, 4) for x in OPS]
        source, result = emit(words, False)
        self.assertEqual((source, result), unit(program(words), True))
        self.assertNotIn("paired_math", source)
        enabled, report = emit(words)
        self.assertEqual(report[5]["paired_math"], len(OPS))
        self.assertEqual(enabled.count("ppc::paired_math<"), len(OPS))
        self.assertEqual(enabled.count('#include "paired_math.h"'), 1)
        self.assertEqual(emit([op(18, 4)])[1][5]["paired_math"], 0)

    def test_overwrite_and_join(self):
        words = [op(21, 3), op(25, 3, factor=3)]
        self.assertIn("PairMath::Mul, -1, true>", emit(words)[0])
        p = program(words)
        p.entries[0] = {4}
        self.assertIn("PairMath::Mul, -1, false>", unit(p, True, *([False]*7), True)[0])
        for code, lane in [(12, 0), (13, 1), (14, 0), (15, 1)]:
            s = emit([op(code, 3, record=1)])[0]
            self.assertIn(f", {lane}, false>", s)
            self.assertIn("c.cr[1]", s)


def build_source():
    sets = streams() + [[op(x, d, record=d & 1)] for x in OPS for d in (1, 2, 3, 4)]
    sets += [[op(21, 3), op(x, 3, factor=3)] for x in OPS]
    code, pairs = [], []
    for i, words in enumerate(sets):
        names = []
        for trial in (False, True):
            text, _ = emit(words, trial)
            name = ("vector" if trial else "reference") + str(i)
            names.append(name)
            text = text.replace("f_00000000", name)
            text = text.replace("wide_mac", "wide_mac_" + name).replace("exceptional_mac", "exceptional_mac_" + name)
            code.append(text)
        pairs.append("{" + ", ".join(names) + "}")
    code.append("static const ppc::Fn pairs[][2] = {" + ", ".join(pairs) + "};")
    code.append(Path(__file__).with_name("paired_arithmetic.cpp").read_text())
    return "\n".join(code)


def native():
    with tempfile.TemporaryDirectory() as temp:
        path = Path(temp)
        src = path/"paired.cpp"
        src.write_text(build_source(), encoding="utf8")
        exe = path/("paired.exe" if os.name == "nt" else "paired")
        for flags in (["-mno-avx"], ["-march=x86-64-v3", "-frounding-math"], ["-march=x86-64-v3"]):
            subprocess.run([os.environ.get("CXX", "clang++"), "-std=c++20", "-O3", "-ffp-contract=off",
                            "-fno-strict-aliasing", "-I", ROOT/"runtime/ppc", *flags, src, "-o", exe], check=True)
            subprocess.run([exe, *(["--measure"] if len(flags) == 1 and flags[0].startswith("-march") else [])],
                           check=True, stdin=subprocess.DEVNULL)


if __name__ == "__main__":
    if sys.argv[1:] == ["--native"]:
        native()
    else:
        unittest.main()
