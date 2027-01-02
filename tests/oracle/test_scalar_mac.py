"""Scalar single fused arithmetic. All guest inputs are synthetic."""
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
from test_adjacent_psq import program, ROOT, recomp
from test_widened_single import LFS, LFD, PSQ, arithmetic
from emit import WIDE_MAC


def emit(p, enabled=True, wide=False):
    with patch.object(recomp, "program", p), patch.object(recomp, "out_dir", ROOT), \
            patch.object(recomp, "write_if_changed", return_value=True) as write:
        result = recomp._write_file((0, 0, 1, wide), scalar_mac=enabled)
        if result[2]:
            raise ValueError("synthetic guest decode failed")
        return write.call_args.args[1], result


class Scalar(unittest.TestCase):
    def test_opt_in_independent_of_widening(self):
        p = program([LFS, arithmetic(30)])
        self.assertIn("ppc::negated(ppc::fs(c, ppc::msubs(", emit(p, False)[0])
        self.assertIn("ppc::negated(wide_mac<true>(", emit(p, False, True)[0])
        self.assertEqual(len(emit(p, False)[1]), 5)
        for wide in False, True:
            text, result = emit(p, True, wide)
            self.assertIn('#include "scalar_mac.h"', text)
            self.assertIn(f"scalar_mac<true, true, {str(wide).lower()}>", text)
            self.assertEqual(result[5]["scalar_mac_sites"], 1)
            self.assertEqual(result[5]["scalar_mac_wide_sites"], int(wide))
            self.assertNotIn("wide_mac<", text)

    def test_sign_flags_lane_alias_and_record(self):
        for op in range(28, 32):
            for dst in (1, 2, 3):
                p = program([arithmetic(op, dst=dst) | 1])
                text, result = emit(p)
                flags = f"{str(op%2 == 0).lower()}, {str(op>=30).lower()}, false"
                self.assertIn(f"c.f[{dst}].ps0 = c.f[{dst}].ps1 = ppc::scalar_mac<{flags}>"
                              "(c, c.f[1].ps0, c.f[3].ps0, c.f[2].ps0);", text)
                self.assertIn("c.cr[1]", text)
                self.assertEqual(result[3], 1)

    def test_unaffected_forms(self):
        for op in range(28, 32):
            for kind in (4, 63):
                p = program([LFS, arithmetic(op, kind)])
                for wide in False, True:
                    self.assertEqual(emit(p, True, wide)[0], emit(p, False, wide)[0])
        p = program([LFS, arithmetic(25)])
        self.assertEqual(emit(p, True, True)[0], emit(p, False, True)[0])

    def test_proof_boundaries(self):
        for load in (LFS, PSQ):
            p = program([load, arithmetic(29)])
            self.assertEqual(emit(p, True, True)[1][5]["scalar_mac_wide_sites"], 1)
            for field in ("entries", "switch"):
                p = program([load, arithmetic(29)])
                setattr(p, field, {0: {4}})
                self.assertEqual(emit(p, True, True)[1][5]["scalar_mac_wide_sites"], 0)
        p = program([LFS, LFD, arithmetic(28, dst=3), arithmetic(29)])
        text, result = emit(p, True, True)
        self.assertEqual(result[5]["scalar_mac_wide_sites"], 1)
        self.assertIn("scalar_mac<true, false, false>", text)
        self.assertIn("scalar_mac<false, false, true>", text)

    def test_cli(self):
        p = program([LFS, arithmetic(28), arithmetic(29, 4)])
        with tempfile.TemporaryDirectory() as td, patch.object(recomp, "Rpx", return_value=p.rpx), \
                patch.object(recomp, "Program", return_value=p), patch.object(recomp, "program", None), \
                patch.object(recomp, "out_dir", None), redirect_stdout(StringIO()):
            fixture = Path(td, "fixture")
            fixture.write_bytes(b"synthetic")
            for enabled in (True, False):
                args = ["recomp.py", str(fixture), td, "--jobs", "1", "--widened-single"]
                if enabled:
                    args.append("--scalar-mac")
                with patch.object(sys, "argv", args):
                    recomp.main()
                fields = json.loads(Path(td,"report.json").read_text())
                for key in ("scalar_mac_sites", "scalar_mac_wide_sites"):
                    self.assertEqual(fields.get(key), 1 if enabled else None)


def native(bench):
    with tempfile.TemporaryDirectory() as td:
        # Use the actual emitted body for the widened control, no guest code.
        Path(td, "wide_reference.h").write_text(WIDE_MAC)
        binary = Path(td, "mac.exe" if os.name == "nt" else "mac")
        args = [os.environ.get("CXX", "clang++"), "-std=c++20", "-O3", "-march=x86-64-v3", "-ffp-contract=off",
                "-Wall", "-Wextra", "-Werror", "-I", str(ROOT/"runtime/ppc"), "-I", td,
                str(Path(__file__).with_name("scalar_mac.cpp")), "-o", str(binary)]
        if not bench:
            args[1:1] = ["-frounding-math", "-DS4_TEST_DIRECTED=1"]
        subprocess.run(args, check=True)
        subprocess.run([str(binary), *(["--bench"] if bench else [])], check=True)


if __name__ == "__main__":
    if sys.argv[1:] in (["--native"], ["--bench"]):
        native(sys.argv[1] == "--bench")
    else:
        unittest.main()
