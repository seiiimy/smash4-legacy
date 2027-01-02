"""Mounted stage exports through StageRun plus static, synthetic probe trajectories.

Build tests/modes/stage_contract.cpp with clang++ -std=c++20 -O1
-I runtime/ppc. From checkout root pass PROGRAM BASE UPDATE PRIVATE_SCRATCH.
No live title, approval, moving-model playback or real alternate is inferred.
"""
# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
from collections import Counter
import json
import math
import struct
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/presentation"))
import stages
import level
from dump import Dump, need


def reference(layouts, parts):
    """Compare decoded LVD words before either of the two look copies is written."""
    for family in ("camera", "blast"):
        fields = []
        for form, one in enumerate(layouts):
            for zone, words in enumerate(one[family]):
                key = f"{form} {zone}"
                fields.extend((f"{key} {side}", value) for side, value in
                              zip(("left", "right", "top", "bottom"), words[-4:], strict=True))
        need(parts[family] == fields, family, "boundary export differs from source")
    # Placed coordinates and model references live in the collision export.
    # Compare their raw bits as well as all vertices, including supplemental forms.
    collision = dict(parts["collision"])
    need(len(collision) == len(parts["collision"]), "collision", "duplicate export key")
    for form, one in enumerate(layouts):
        def match(prefix, words):
            for i, value in enumerate(words):
                need(collision.get(f"{form} {prefix} {i}") == value, "collision", "source word differs")
        for family in ("camera", "blast"):
            for zone, words in enumerate(one[family]):
                match(f"{family} {zone} placed", words[:-4])
        for piece, body in enumerate(one["collisions"]):
            match(f"piece {piece} placed", body["placed"])
            for vertex, xy in enumerate(body["vertices"]):
                match(f"piece {piece} vertices {vertex}", xy)


def expected(one, counts):
    for family in ("camera", "blast"):
        zones = one[family]
        need(zones or not one["collisions"], family, "missing boundary in collision layout")
        for words in zones:
            need(len(words) >= 4, family, "incomplete rectangle")
            box = struct.unpack(">4f", struct.pack(">4I", *words[-4:]))
            need(all(map(math.isfinite, box)) and box[0] < box[1] and box[3] < box[2],
                 family, "nonfinite or inverted boundary")
        counts[family + "_sides"] += 4 * len(zones)
    if not one["collisions"]:
        counts["supplemental"] += 1
        return
    counts["forms"] += 1
    counts["motion_refs"] += bool(one["models"])
    counts["points"] += 2 * stages.PORTS
    counts["sides"] += 4
    for piece in one["collisions"]:
        counts["ledges"] += len(piece["ledges"])
        # Match C++ segment math: signed zeros are the same position.
        # reference() still requires every original bit in the export.
        v = [struct.unpack(">2f", struct.pack(">2I", *xy)) for xy in piece["vertices"]]
        need(all(math.isfinite(x) and math.isfinite(y) for x, y in v), "collision", "nonfinite vertex")
        for a, b in zip(v, v[1:]):
            if a == b:
                counts["degenerate"] += 1
                continue
            counts["edges"] += 1
            if a[0] == b[0]:
                counts["vertical"] += 1
            elif a[1] != b[1]:
                counts["slopes"] += 1


def run(program, game, update, scratch):
    return probe(program, Dump(game, update), scratch)


def probe(program, dump, scratch):
    program = program.resolve(strict=True)
    scratch = scratch.resolve(strict=True)
    need(scratch.is_relative_to(stages.ROOT / "private"), "scratch", "private directory required")
    names = stages.stages(dump)
    need(len(names) == len({stages.stage_id(k) for k in names}) == 110, "stages", "unexpected scope")
    counts = Counter(stages=len(names))
    with tempfile.TemporaryDirectory(dir=scratch) as temp:
        root = Path(temp)
        for i, name in enumerate(names):
            files, read = stages.legal(dump, name)
            layouts = [level.read(read(p), name) for p in sorted(files)
                       if p.startswith("param/") and p.endswith(".lvd")]
            for layout in layouts:
                expected(layout, counts)
            parts = stages.geometry(files, read, name)
            reference(layouts, parts)
            # Control = modelled visual-only alternate with the exact same
            # exported geometry. Neither the ID nor the look is approved.
            for look in ("legal", "control"):
                stages.write(root / str(i) / look, parts)
        test = subprocess.run([program, root], input=str(len(names)) + "\n", text=True,
                              cwd=root, capture_output=True, timeout=90,
                              creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0) |
                              getattr(subprocess, "BELOW_NORMAL_PRIORITY_CLASS", 0))
        need(test.returncode == 0, "worker", test.stderr.strip()[:180])
        keys = "stages forms points ledges edges slopes vertical degenerate sides camera_sides blast_sides".split()
        measured = list(map(int, test.stdout.split()))
        need(measured == [counts[k] for k in keys], "probe", f"independent totals differ {measured}")
        return dict(counts, rejection_cases=len(names)*5, changed_restore_cases=len(names)*5,
                    matched_restores=len(names), synthetic_looks=len(names), live_title=False,
                    layout_approved=False, scope="static exports with synthetic trajectories")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("program", "game", "update", "scratch"):
        parser.add_argument(arg, type=Path)
    print(json.dumps(run(**vars(parser.parse_args())), sort_keys=True))
