"""Synthetic emitter tests. Pass --native for the Linux x86-64 AVX differential."""
# SPDX-License-Identifier: GPL-3.0-or-later
from contextlib import redirect_stdout
from io import StringIO
import json
import os
from pathlib import Path
import platform
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_adjacent_psq import ROOT, load, program, recomp, store, unit


def mul(d, a, k):
    return 4 << 26 | d << 21 | a << 16 | k << 6 | 25 << 1


def add(d, a, b):
    return 4 << 26 | d << 21 | a << 16 | b << 11 | 21 << 1


def group(d=18, a=1, k=2, e=19, b=3, j=4, total=20, reverse=False):
    return [mul(d,a,k), mul(e,b,j), add(total,e,d) if reverse else add(total,d,e)]


def enabled(p, wide=False, adjacent=False):
    return unit(p, wide, False, False, adjacent, adjacent, True)


class GeneratorTests(unittest.TestCase):
    def test_defaults_and_order(self):
        p = program(group())
        original = unit(p, False)
        self.assertEqual(len(original[1]),5)
        self.assertNotIn("paired_products",original[0])
        for n in range(2,7):
            self.assertEqual(unit(p,*([False]*n)),original)
        for reverse in (False,True):
            guest = program(group(reverse=reverse))
            text, result = enabled(guest)
            self.assertEqual(result[5]["paired_products"],1)
            self.assertIn(f'try_paired_products<{str(reverse).lower()}>(c, 18, 19, 20, 1, 2, 3, 4)',text)
            self.assertEqual(text.count('#include "paired_products.h"'),1)
            scalar = unit(guest,False)[0]
            for helper in ('ppc::mul(', 'ppc::add('):
                lines = lambda t: [line.strip() for line in t.splitlines() if helper in line]
                self.assertTrue(lines(scalar))
                self.assertEqual(lines(text),lines(scalar))

    def test_aliases_and_dependencies(self):
        for d in (0,1,2,31):
            for e in (0,1,2,3,4,31):
                for total in (d,e,4,31):
                    for reverse in (False,True):
                        p = program(group(d,2,31,e,1,4,total,reverse))
                        valid = d not in (e,1,4)
                        text, report = enabled(p)
                        self.assertEqual(report[5]["paired_products"],int(valid))
                        if not valid:
                            self.assertEqual(text,unit(p,False)[0])

    def test_invalid_forms_and_control_flow(self):
        words = group()
        invalid = [words[:1],words[:2],words[:2]+[add(20,18,18)],
                   words[:2]+[add(20,19,9)],words[:1]+[0x60000000]+words[1:],
                   [0x48000008]+words,[0x4800000c]+words,
                   words+[0x4082fff8],words+[0x4082fffc]]
        for i in range(3):
            for word in (words[i]|1,words[i]|(1 << (6 if i==2 else 11)),0x60000000):
                invalid.append(words[:i]+[word]+words[i+1:])
        for case in invalid:
            p = program(case)
            self.assertEqual(enabled(p)[0],unit(p,False)[0])
        for kind in ("entries","switch"):
            for offset in (4,8):
                p = program(words)
                setattr(p,kind,{0:{offset}})
                self.assertEqual(enabled(p)[0],unit(p,False)[0])
        text, result = enabled(program(words+[0x4200fff4]))
        self.assertIn("L_00000000:;",text)
        self.assertEqual(result[5]["paired_products"],1)
        self.assertEqual(text.count("ppc::backedge(c)"),1)
        self.assertLess(text.index("try_paired_products<"),text.index("--c.ctr"))

    def test_options_compose(self):
        words = [load(0,2),load(8,4)] + group() + [mul(1,3,d) for d in (18,19,20)]
        words += [store(0),store(8)] + group()
        p = program(words)
        text, result = enabled(p,True,True)
        self.assertEqual(result[5],dict(psq_l=1,psq_st=1,paired_products=2))
        self.assertEqual(text.count("try_paired_products<"),2)
        self.assertIn("adjacent_psq_loads<",text)
        self.assertIn("adjacent_psq_stores<",text)
        self.assertNotIn("ppc::f25(",text)

    def test_native_fixture_layout(self):
        text = native_source()
        self.assertEqual(text.count("if (!ppc::try_paired_products<"),6)
        for i in range(6):
            self.assertIn(f"{{stock{i},trial{i}}}",text)
            self.assertIn(f"void stock{i}(ppc::Context& __restrict",text)
            self.assertIn(f"void trial{i}(ppc::Context& __restrict",text)

    def test_cli_switch_and_reset(self):
        p = program(group()+group(reverse=True))
        with tempfile.TemporaryDirectory(dir=ROOT) as td, patch.object(recomp,"Rpx",return_value=p.rpx), \
                patch.object(recomp,"Program",return_value=p), patch.object(recomp,"program",None), \
                patch.object(recomp,"out_dir",None), redirect_stdout(StringIO()):
            fake = Path(td,"synthetic")
            fake.write_bytes(b"fixture")
            for active in (False,True,False):
                args = ["recomp.py",str(fake),td,"--jobs","1"]
                if active:
                    args.append("--paired-products")
                with patch.object(sys,"argv",args):
                    self.assertEqual(recomp.main(),0)
                report = json.loads(Path(td,"report.json").read_bytes())
                self.assertEqual("paired_products" in report,active)
                self.assertEqual(report.get("paired_product_sites"),2 if active else None)
                expected = enabled(p) if active else unit(p,False)
                self.assertEqual(Path(td,"code_0000.cpp").read_bytes(),expected[0].encode())


def native_source():
    code = []
    cases = [group(), group(reverse=True), group(1,1,2,3,3,4,1),
             group(2,1,2,4,3,4,4,True), group(18,1,2,2,3,4,3), group(0,31,29,31,29,29,29)]
    for i, words in enumerate(cases):
        p = program(words)
        combined, result = enabled(p)
        if result[5]["paired_products"] != 1:
            raise RuntimeError("fixture missed optimization")
        code.append(unit(p,False)[0].replace("f_00000000",f"stock{i}"))
        code.append(combined.replace("f_00000000",f"trial{i}"))
    code.append("static const ppc::Fn runs[][2] = {" +
                ",".join(f"{{stock{i},trial{i}}}" for i in range(len(cases))) + "};")
    code.append(Path(__file__).with_name("paired_products.cpp").read_text())
    return "\n".join(code)


def native():
    if platform.system() != "Linux" or platform.machine() != "x86_64":
        raise SystemExit("Use Linux x86-64 for the scalar and AVX comparison")
    flags = [line.split() for line in Path("/proc/cpuinfo").read_text().splitlines() if line.startswith("flags")]
    if not flags or not all("avx" in row for row in flags):
        raise SystemExit("AVX unavailable, comparison incomplete")
    with tempfile.TemporaryDirectory() as folder:
        src = Path(folder,"fixture.cpp")
        exe = Path(folder,"fixture")
        src.write_text(native_source())
        opts = dict(cwd=folder,timeout=120,check=True,stdin=subprocess.DEVNULL,
                    env=dict(os.environ,TMPDIR=folder))
        for extra in (["-mno-avx"],["-mavx"],["-mavx","-frounding-math"]):
            print("Testing",*extra,flush=True)
            subprocess.run([os.environ.get("CXX","clang++"),"-std=c++20","-O3","-ffp-contract=off",
                            "-fno-fast-math","-fno-strict-aliasing","-DS4_COUNT_PAIRED_PRODUCTS",
                            *extra,"-I",ROOT/"runtime/ppc",src,"-o",exe],**opts)
            subprocess.run([exe],**opts)


if __name__ == "__main__":
    if sys.argv[1:] == ["--native"]:
        native()
    else:
        unittest.main()
