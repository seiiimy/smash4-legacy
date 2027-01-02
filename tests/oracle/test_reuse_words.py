"""Pure emitter tests. --native runs a synthetic host differential and microbenchmark."""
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
from test_adjacent_psq import ROOT, load, program, recomp, store, unit


def word(d, base=6, off=0, op=32):
    return op << 26 | d << 21 | base << 16 | (off & 65535)


def indexed(d, base=6, index=7, xo=23):
    return 31 << 26 | d << 21 | base << 16 | index << 11 | xo << 1


def enabled(p, combine=False):
    return unit(p, *([combine]*6), True)


def cases():
    # An artificial vector sum updates a destination. Re-read the independent
    # table afterwards with both exact and partial aliases in the native test.
    vec = [load(0, 2, 13), load(8, 3, 13),
           4 << 26 | 5 << 21 | 2 << 16 | 3 << 11 | 21 << 1, store(0, 5)]
    table = [word(14+i, off=4*i) for i in range(6)] + vec
    table += [word(22+i, off=4*i) for i in range(6)]
    # A counted branch returns to the first load and crosses the guest poll.
    looping = [indexed(14), store(0), indexed(15), 0x4200fff4]
    return [table, [indexed(4, xo=535), indexed(7, 9, 8, 663), indexed(5, xo=535)],
            [indexed(4, 0, 0), word(18, 9, 0, 36), indexed(5, 0, 0)],
            [word(3, 6, 0, 48), store(0, 3), word(9, 9, 17, 14), word(4, 6, 0, 48)],
            [word(5), word(5, 0, 7, 14), word(5)], looping,
            [word(11, 6, -4, 48), word(17, 9, 0, 52), word(12, 6, -4, 48)],
            [indexed(1), indexed(13), indexed(17), store(0, w=1, index=1), indexed(3)]]


class GeneratorTests(unittest.TestCase):
    def test_default_and_combinations(self):
        for i, words in enumerate(cases()):
            p = program(words)
            plain = unit(p, False)
            self.assertEqual(plain, unit(p, *([False]*7)))
            self.assertNotIn("word_", plain[0])
            for combine in (False, True):
                generated, result = enabled(p, combine)
                self.assertEqual(result[5]["reuse_words"], [6,1,1,1,1,1,1,3][i])
                self.assertEqual(generated.count("else c."), result[5]["reuse_words"])
                self.assertEqual(generated.count("ppc::backedge(c)"), int(i == 5))
                if i == 0 and combine:
                    self.assertEqual(result[5]["psq_l"], 1)
                if i == 1:
                    self.assertIn("c.f[5].u0 = c.f[5].u1 = word_", generated)
                if i == 3:
                    self.assertLess(generated.index("const uint32_t write_"), generated.index("c.r[9] ="))
        self.assertIn("word_", native_source())

    def test_barriers_and_address_writes(self):
        base, last = indexed(13), indexed(14)
        for barrier in ([word(6, 0, 6, 14)], [word(7, 0, 8, 14)], [word(6, 4, 0)],
                        [word(4, 6, 0, 33)], [store(0), store(8)],
                        [word(1, 9, 0, 38)], [0x48000004], [0x40820004],
                        [word(14, 6, 0, 24)], [word(8, 7, 0, 21)]):
            p = program([base, *barrier, last])
            for combined in (False, True):
                self.assertEqual(enabled(p, combined)[1][5]["reuse_words"], 0)
        for first, second in [(indexed(6), last), (indexed(7), last),
                              (base, indexed(4, 6, 8)), (word(6), word(7)),
                              (word(1), word(1, off=4)), (base, indexed(14, xo=535))]:
            p = program([first, second])
            self.assertEqual(enabled(p)[0], unit(p, False)[0])
        # An indexed zero is a register; a D-form zero base is a literal.
        change = word(0, 0, 4, 14)
        for first, expected in [(indexed(4, 0, 0), 0), (word(4, 0), 1)]:
            p = program([first, change, first])
            self.assertEqual(enabled(p)[1][5]["reuse_words"], expected)

    def test_labels_and_store_fusion(self):
        for kind in ("entries", "switch"):
            for at in (4, 8):
                p = program([word(4), store(0), word(3)])
                setattr(p, kind, {0: {at}})
                self.assertEqual(enabled(p)[0], unit(p, False)[0])
        p = program([word(4), store(0), store(8), word(3)])
        text, result = enabled(p, True)
        self.assertEqual(result[5]["psq_st"], 1)
        self.assertNotIn("word_", text)
        p = program([0x48000008, word(4), word(3)])
        self.assertEqual(enabled(p)[0], unit(p, False)[0])

    def test_cli(self):
        p = program(cases()[0])
        with tempfile.TemporaryDirectory(dir=ROOT) as td, patch.object(recomp, "Rpx", return_value=p.rpx), \
                patch.object(recomp, "Program", return_value=p), patch.object(recomp, "program", None), \
                patch.object(recomp, "out_dir", None), redirect_stdout(StringIO()):
            fake = Path(td, "fixture")
            fake.write_bytes(b"synthetic")
            for on in (False, True, False):
                args = ["recomp.py", str(fake), td, "--jobs", "1"] + (["--reuse-words"] if on else [])
                with patch.object(sys, "argv", args):
                    self.assertEqual(recomp.main(), 0)
                report = json.loads(Path(td, "report.json").read_bytes())
                self.assertEqual(report.get("reuse_words"), True if on else None)
                self.assertEqual(report.get("reuse_word_sites"), 6 if on else None)


def native_source():
    chunks = []
    for i, words in enumerate(cases()):
        p = program(words)
        for arm, text in (("plain", unit(p, False)[0]), ("reuse", enabled(p)[0])):
            chunks.append(text.replace("f_00000000", arm+str(i)))
    chunks.append("static const ppc::Fn arms[][2] = {" +
                  ",".join(f"{{plain{i},reuse{i}}}" for i in range(len(cases()))) + "};")
    chunks.append(Path(__file__).with_name("reuse_words.cpp").read_text())
    return "\n".join(chunks)


def native():
    cpu = ROOT/"runtime/ppc"
    with tempfile.TemporaryDirectory() as folder:
        src = Path(folder, "words.cpp")
        exe = Path(folder, "words.exe" if os.name == "nt" else "words")
        src.write_text(native_source())
        opts = dict(cwd=folder, check=True, stdin=subprocess.DEVNULL, timeout=120)
        for flags in ([], ["-frounding-math"]):
            print("Checking", flags, flush=True)
            subprocess.run([os.environ.get("CXX", "clang++"), "-std=c++20", "-O3", "-ffp-contract=off",
                            "-fno-fast-math", "-fno-strict-aliasing", *flags, "-I", cpu, src,
                            cpu/"ppc_runtime.cpp", "-o", exe], **opts)
            subprocess.run([exe], **opts)


if __name__ == "__main__":
    if sys.argv[1:] == ["--native"]:
        native()
    else:
        unittest.main()
