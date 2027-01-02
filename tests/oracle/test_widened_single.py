"""Synthetic code generation and bit comparisons. No private inputs."""
# SPDX-License-Identifier: GPL-3.0-or-later
from pathlib import Path
from types import SimpleNamespace
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "recomp"))
import recomp
from emit import Emitter

LFS = 48 << 26 | 3 << 21
LFD = 50 << 26 | 3 << 21
PSQ = 56 << 26 | 3 << 21
BLR = 0x4E800020


def arithmetic(op, kind=59, dst=4):
    # destination = f1 op f3, with f2 the addend on fused operations
    return kind << 26 | dst << 21 | 1 << 16 | (2 << 11 if op >= 28 else 0) | 3 << 6 | op << 1


def program(words, entries=(), switch=()):
    words = [*words, BLR]
    return SimpleNamespace(start=[0], end=[4*len(words)], entries={0: set(entries)}, switch={0: set(switch)},
                           longjmp=set(), setjmp=set(), is_start=set(), index_of=lambda _: None,
                           branch_target=lambda a, w: a+(w & 0xfffc),
                           rpx=SimpleNamespace(words={0: words}, import_at={},
                                               code_section=lambda _: SimpleNamespace(addr=0)))


def emit(words, **options):
    text, bad = Emitter(program(words, **options), widened_single=True).function(0)
    assert not bad
    return text


class WidenedSingle(unittest.TestCase):
    def test_alias_and_lanes(self):
        mul = arithmetic(25, dst=3)
        # Only the second multiplication can trust its source.
        self.assertEqual(emit([mul, mul]).count("ppc::f25("), 1)
        for load in [LFS, PSQ]:
            for op in (25, 12, 13):
                with self.subTest(op=op, load=load):
                    text = emit([load, arithmetic(op, 4, 3)])
                    self.assertNotIn("ppc::f25(", text)
                    self.assertIn("ppc::mul(", text)
                    self.assertIn("y = ", text)
        for op in (28, 29, 30, 31):
            for kind in (59, 4):
                text = emit([LFS, arithmetic(op, kind)])
                self.assertEqual(text.count("wide_mac<"+("true" if op % 2 == 0 else "false")+">"),
                                 1 if kind == 59 else 2)
                self.assertEqual("ppc::negated(" in text, op >= 30)
        self.assertIn("ppc::madd(", emit([LFS, arithmetic(29, 63)]))

    def test_barriers(self):
        mul = arithmetic(25)
        for stop in [LFD, arithmetic(25, 63, 3), 0x48000011, 0x4E800421, 0x40820004]:
            self.assertIn("ppc::f25(", emit([LFS, stop, mul]))
        for options in (dict(entries=[4]), dict(switch=[4])):
            self.assertIn("ppc::f25(", emit([LFS, mul], **options))
        # A forward jump can bypass the proof, even at a seemingly straight-line use.
        self.assertIn("ppc::f25(", emit([0x40820008, LFS, mul]))
        self.assertIn("ppc::madds(", emit([LFS, LFD, arithmetic(29)]))
        self.assertIn("ppc::f25(", emit([LFS, LFD, arithmetic(13, 4)]))

    def test_worker_default_and_specialized(self):
        p = program([LFS, arithmetic(25), arithmetic(29)])
        with tempfile.TemporaryDirectory() as tmp, patch.object(recomp, "out_dir", Path(tmp)), \
                patch.object(recomp, "program", p):
            for active in (False, True, False):
                name, changed, bad, *_ = recomp._write_file((0, 0, 1, active))
                self.assertTrue(changed)
                self.assertEqual(bad, [])
                text = Path(tmp, name).read_text()
                self.assertEqual("static inline double wide_mac" in text, active)
                self.assertEqual("ppc::f25(" in text, not active)
                self.assertEqual("ppc::madds(" in text.replace(recomp.WIDE_MAC, ""), not active)
                self.assertNotIn("ppc::fs(c, wide_mac", text)
                if not active:
                    self.assertIn(Emitter(p).function(0)[0], text)

    @unittest.skipUnless(shutil.which("clang++"), "put clang++ on PATH to compare the generated helper")
    def test_exact_factors_and_mac(self):
        code = recomp.HEAD + recomp.WIDE_MAC + r"""
int main() {
  constexpr uint32_t edges[] = {0,1,0x7fffff,0x800000,0x3f800000,0x3f800001,
      0x7f7fffff,0x7f800000,0x7f800001,0x7fcabcde,0x80000000,0x80000001,
      0xbf800000,0xff800000,0xff800001,0xffcabcde};
  ppc::Context c{};
  for (uint32_t ni : {0u,4u}) {
    c.fpscr = ni;
    for (uint32_t word : edges) {
      const double k = ppc::from_single(word);
      if (ppc::bits(k) != ppc::bits(ppc::f25(k))) return 1;
      for (uint32_t x : edges) for (uint32_t y : edges) {
        const double a = ppc::from_single(x), b = ppc::from_single(y);
        if (ppc::bits(wide_mac<false>(c,a,k,b)) != ppc::bits(ppc::fs(c,ppc::madds(a,k,b)))) return 2;
        if (ppc::bits(wide_mac<true>(c,a,k,b)) != ppc::bits(ppc::fs(c,ppc::msubs(a,k,b)))) return 3;
        const double single = ppc::fs(c, ppc::mul(a,b));
        if (ppc::bits(single) != ppc::bits(ppc::f25(single))) return 4;
      }
    }
  }
  // Halfway with the last rounding bit changed by a small addend.
  for (double small : {-0x1p-60,0x1p-60})
    if (ppc::bits(wide_mac<false>(c,1+0x1p-24,1,small)) !=
        ppc::bits(ppc::fs(c,ppc::madds(1+0x1p-24,1,small)))) return 5;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            unit = Path(tmp, "test.cpp")
            unit.write_text("#include <initializer_list>\n"+code)
            binary = Path(tmp, "test.exe")
            opts = dict(cwd=tmp, timeout=40, check=True,
                        creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0) |
                        getattr(subprocess, "BELOW_NORMAL_PRIORITY_CLASS", 0),
                        env=dict(os.environ, TEMP=tmp, TMP=tmp, TMPDIR=tmp))
            subprocess.run(["clang++", "-std=c++20", "-O2", "-ffp-contract=off", "-fno-strict-aliasing",
                            "-I", ROOT / "runtime/ppc", unit, "-o", binary], **opts)
            subprocess.run([binary], **opts)


if __name__ == "__main__":
    unittest.main()
