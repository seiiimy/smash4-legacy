# SPDX-License-Identifier: GPL-3.0-or-later
"""Check the same generation gate as the title peer, without a game or dependencies."""
import json
from pathlib import Path
import subprocess
import unittest

GUARD = Path(__file__).parent / "session/standard_generation.cmake"


class PeerGeneration(unittest.TestCase):
    def check(self, ok, report, *switches):
        command = ["cmake", "-Dreport=" + json.dumps(report), *switches, "-P", str(GUARD)]
        run = subprocess.run(command, capture_output=True, text=True)
        self.assertEqual(run.returncode == 0, ok, run.stderr)
        if not ok:
            self.assertIn("Full title peers require", run.stderr)

    def test_standard(self):
        self.check(True, {})
        self.check(True, {"batch_reverse": False, "countdown_sites": 0},
                   "-DS4_LOCAL_PGO=OFF", "-DS4_LOCAL_PROFILE=", "-DS4_LOCAL_MUTEX_PAIR=OFF")

    def test_experiments(self):
        for key in ("batch_reverse", "widened_single", "inline_leaves", "fold_countdowns",
                    "multi_transfer", "paired_products", "adjacent_psq_stores", "adjacent_psq_loads"):
            self.check(False, {key: True})
            self.check(False, {key: "OFF"})
        for key in ("inline_leaf_sites", "countdown_sites", "paired_product_sites",
                    "adjacent_psq_store_sites", "adjacent_psq_load_sites"):
            self.check(False, {key: 1})
            self.check(False, {key: False})
        for key in ("LOCAL_PACKED_TRANSFER", "LOCAL_MUTEX_PAIR", "NEUTRAL_LANDING",
                    "LOCAL_HOT_UNITS", "LOCAL_FRAME_STEP"):
            self.check(False, {}, "-DS4_" + key + "=ON")


if __name__ == "__main__":
    unittest.main()
