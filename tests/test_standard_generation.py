# SPDX-License-Identifier: GPL-3.0-or-later
"""Check the same generation gate as the title peer, without a game or dependencies."""
import json
from pathlib import Path
import subprocess
import unittest

GUARD = Path(__file__).parent / "session/standard_generation.cmake"
FLAGS = ("batch_reverse", "widened_single", "inline_leaves", "fold_countdowns",
         "multi_transfer", "paired_products", "adjacent_psq_stores", "adjacent_psq_loads",
         "paired_math", "inline_transfers", "store_groups", "scalar_mac", "single_copy", "indexed_singles")
COUNTS = ("inline_leaf_sites", "countdown_sites", "paired_product_sites",
          "adjacent_psq_store_sites", "adjacent_psq_load_sites", "paired_math_sites",
          "inline_transfer_sites", "store_runs", "grouped_stores",
          "scalar_mac_sites", "scalar_mac_wide_sites", "single_copy_sites", "indexed_single_pairs")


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
        self.check(True, {**dict.fromkeys(FLAGS, False), **dict.fromkeys(COUNTS, 0)},
                   "-DS4_TRACE_WAITS=OFF", "-DS4_PRIVATE_ATTACHMENT_TRACE=OFF", "-DS4_PROFILE_SLICES=OFF")

    def test_experiments(self):
        # A standalone flag or a counter with no corresponding flag must
        # fail on its own, even if the other passes were never requested.
        for key in FLAGS:
            for value in (True, "OFF", 0, None):
                with self.subTest(key=key, value=value):
                    self.check(False, {key: value})
        for key in COUNTS:
            for value in (1, -1, False, "0", None):
                with self.subTest(key=key, value=value):
                    self.check(False, {key: value})
        for key in ("LOCAL_PACKED_TRANSFER", "LOCAL_MUTEX_PAIR", "NEUTRAL_LANDING",
                    "LOCAL_HOT_UNITS", "LOCAL_FRAME_STEP", "TRACE_WAITS",
                    "PRIVATE_ATTACHMENT_TRACE", "PROFILE_SLICES"):
            with self.subTest(switch=key):
                self.check(False, {}, "-DS4_" + key + "=ON")


if __name__ == "__main__":
    unittest.main()
