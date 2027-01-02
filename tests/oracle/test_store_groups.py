"""Synthetic D-form guest stores only."""
# SPDX-License-Identifier: GPL-3.0-or-later
from contextlib import redirect_stdout
from io import StringIO
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_adjacent_psq import ROOT, program, recomp, store


def d(op=36, reg=5, base=1, offset=0):
    return op << 26 | reg << 21 | base << 16 | (offset & 65535)


def emit(p, on=True, options=(False,)):
    with patch.object(recomp, "program", p), patch.object(recomp, "out_dir", ROOT), \
            patch.object(recomp, "write_if_changed", return_value=True) as save:
        result = recomp._write_file((0, 0, 1, *options), store_groups=on)
        if result[2]:
            raise ValueError("invalid synthetic guest instruction")
        return save.call_args.args[1], result


class Groups(unittest.TestCase):
    def test_default_no_change(self):
        p = program([d(), d(offset=4)])
        original, result = emit(p, False)
        self.assertEqual(len(result), 5)
        self.assertNotIn("store_group", original)
        self.assertEqual(original.count("ppc::st32("), 2)
        text, result = emit(p)
        self.assertIn('#include "store_group.h"', text)
        self.assertEqual(result[5]["grouped_stores"], 2)
        self.assertEqual(result[5]["store_runs"], 1)
        self.assertEqual(text.count("ppc::store_group("), 1)

    def test_signed_mixed_width_overlap_order(self):
        words = [d(54, 2, 31, 4), d(38, 4, 31, -5), d(52, 3, 31, -6),
                 d(44, 6, 31, -5), d(36, 31, 31, 0)]
        text = emit(program(words))[0]
        self.assertIn("ppc::store_group(c, m, (c.r[31] - 6u), "
                      "ppc::store_field<10>(c.f[2].u0), ppc::store_field<1>(uint8_t(c.r[4])), "
                      "ppc::store_field<0>(ppc::to_single(c.f[3].ps0)), "
                      "ppc::store_field<1>(uint16_t(c.r[6])), ppc::store_field<6>(c.r[31]));", text)
        text = emit(program([d(base=0, offset=-3), d(base=0, offset=2)]))[0]
        self.assertIn("store_group(c, m, 0xFFFFFFFDu", text)

    def test_span_and_limit(self):
        text, result = emit(program([d(offset=4*i) for i in range(17)]))
        self.assertEqual(result[5]["store_runs"], 2)
        self.assertEqual(result[5]["grouped_stores"], 16)
        self.assertEqual(text.count("ppc::st32("), 1)
        self.assertIn("store_group(", emit(program([d(offset=4092), d()]))[0])
        p = program([d(), d(offset=4093)])
        self.assertEqual(emit(p)[0], emit(p, False)[0])

    def test_boundaries(self):
        for other in (d(base=2), d(37), d(32), store(4), 0x60000000, 31 << 26 | 7 << 21 | 151 << 1):
            for words in ([d(), other], [other, d()]):
                p = program(words)
                self.assertEqual(emit(p)[0], emit(p, False)[0])
        for words in ([0x48000008, d(), d()], [d(), d(), 0x4082fffc]):
            p = program(words)
            self.assertEqual(emit(p)[0], emit(p, False)[0])
        for field in ("entries", "switch"):
            p = program([d(), d()])
            setattr(p, field, {0: {4}})
            self.assertEqual(emit(p)[0], emit(p, False)[0])
        text = emit(program([d(), d(), 0x4082fff8]))[0]
        self.assertIn("store_group(", text)
        self.assertEqual(text.count("ppc::backedge(c)"), 1)

    def test_cli_counts_and_adjacent_psq(self):
        p = program([d(), d(offset=4), store(0), store(8)])
        with tempfile.TemporaryDirectory() as td, patch.object(recomp, "Rpx", return_value=p.rpx), \
                patch.object(recomp, "Program", return_value=p), patch.object(recomp, "program", None), \
                patch.object(recomp, "out_dir", None), redirect_stdout(StringIO()):
            fixture = Path(td, "fixture")
            fixture.write_bytes(b"synthetic")
            for enabled in (False, True, False):
                args = ["recomp.py", str(fixture), td, "--jobs", "1", "--adjacent-psq-stores"]
                if enabled:
                    args.append("--store-groups")
                with patch.object(sys, "argv", args):
                    recomp.main()
                report = json.loads(Path(td, "report.json").read_text())
                self.assertEqual(report["adjacent_psq_store_sites"], 1)
                for key, value in (("store_groups", True), ("store_runs", 1), ("grouped_stores", 2)):
                    self.assertEqual(report.get(key), value if enabled else None)


if __name__ == "__main__":
    unittest.main()
