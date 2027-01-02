"""Run synthetic stage failures against the private stage_contract worker.

Both files are changed on purpose for some checks. Exact equality alone
cannot protect against matching, invalid geometry. The shape probes are
stricter than StageSelect. These are harness rejections, not title results.
"""
# SPDX-License-Identifier: GPL-3.0-or-later
from copy import deepcopy
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/presentation"))
import stages


def bits(x):
    return struct.unpack(">I", struct.pack(">f", x))[0]


def example():
    parts = dict(collision=[("0 pieces 0", 1), ("0 piece 0 vertices count", 3)],
                 ledges=[("0 count 0", 2), ("0 piece 0 ledges count", 2)], spawns=[])
    for name, points in [("vertices", [(-5, 0), (0, 0), (5, 2)]),
                         ("ledges", [(-5, 0), (5, 2)])]:
        for i, point in enumerate(points):
            target = "collision" if name == "vertices" else "ledges"
            for j, x in enumerate(point):
                parts[target].append((f"0 piece 0 {name} {i} {j}", bits(x)))
    for name in ("starts", "respawns"):
        for i in (0, 1):
            parts["spawns"].extend([(f"0 {name} {i} 0", bits(2*i-1)),
                                    (f"0 {name} {i} 1", bits(3))])
    for name, extent in (("camera", 8), ("blast", 12)):
        parts[name] = [(f"0 0 {key}", bits(x)) for key, x in
                       zip(stages.SIDES, (-extent, extent, extent, -extent), strict=True)]
    return parts


def run(program, scratch):
    program = program.resolve(strict=True)
    scratch = scratch.resolve(strict=True)
    if not scratch.is_relative_to(stages.ROOT / "private"):
        raise ValueError("private scratch required")
    clean = example()
    cases = 0
    with tempfile.TemporaryDirectory(dir=scratch) as temp:
        root = Path(temp)

        def check(legal, control, valid=False, sides="4 4"):
            nonlocal cases
            stages.write(root / "0/legal", legal)
            stages.write(root / "0/control", control)
            result = subprocess.run([program, root], input="1\n", text=True, capture_output=True,
                                    cwd=root, timeout=10, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0)
                                    | getattr(subprocess, "BELOW_NORMAL_PRIORITY_CLASS", 0))
            if valid:
                if result.returncode or result.stdout.strip() != "1 1 4 2 2 1 0 0 4 " + sides:
                    raise ValueError("invented control was not accepted")
            elif result.returncode != 1 or not result.stderr.startswith("stage ordinal 0: "):
                raise ValueError("expected a clean rejection")
            else:
                cases += 1

        check(clean, clean, valid=True)
        for part in clean:
            # Two identical empty parts, duplicated keys, one-sided bit flips.
            check(clean | {part: []}, clean | {part: []})
            duplicate = clean | {part: clean[part] + [clean[part][0]]}
            check(duplicate, duplicate)
            changed = deepcopy(clean)
            name, value = changed[part][-1]
            changed[part][-1] = (name, value ^ 1)
            check(clean, changed)
        for part in clean:
            # Matching non-finite coordinate pairs must not produce a trace.
            changed = deepcopy(clean)
            name, _ = changed[part][-1]
            changed[part][-1] = (name, bits(float("nan")))
            check(changed, changed)
        for part in ("camera", "blast"):
            inverted = deepcopy(clean)
            key, _ = inverted[part][0]
            inverted[part][0] = (key, bits(22))
            check(inverted, inverted)
        for part in ("spawns", "ledges", "collision"):
            truncated = clean | {part: clean[part][:-1]}
            check(truncated, truncated)
        for part in ("camera", "blast"):
            extra = deepcopy(clean)
            extra[part] += [(name.replace("0 0 ", "0 1 "), word) for name, word in clean[part]]
            check(extra, extra, valid=True, sides="8 4" if part == "camera" else "4 8")
            for bad in (bits(float("nan")), bits(-50)):
                changed = deepcopy(extra)
                name, _ = changed[part][-3]  # only the second right edge is broken
                changed[part][-3] = name, bad
                check(changed, changed)
            for prefix in ("0 2 ", "1 0 "):
                gap = deepcopy(clean)
                gap[part] += [(k.replace("0 0 ", prefix), v) for k, v in clean[part]]
                check(gap, gap)
            reordered = deepcopy(extra)
            reordered[part][-2:] = reversed(reordered[part][-2:])
            check(reordered, reordered)
        supplemental = deepcopy(clean)
        supplemental["collision"].append(("1 pieces 0", 0))
        supplemental["camera"] += [(n.replace("0 0 ", "1 0 "), v) for n, v in clean["camera"]]
        check(supplemental, supplemental, valid=True, sides="8 4")
        supplemental["camera"][-1] = "1 0 bottom", bits(float("inf"))
        check(supplemental, supplemental)
        check(clean, clean, valid=True)
    return dict(synthetic_controls=5, malformed_rejected=cases, approved=False)


if __name__ == "__main__":
    print(json.dumps(run(Path(sys.argv[1]), Path(sys.argv[2]))))
