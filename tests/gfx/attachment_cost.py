"""Read #235 ABBA text evidence locally. No rendering, BMPs or pass/fail substitution."""
# SPDX-License-Identifier: GPL-3.0-or-later
# Run with --same-flags-and-order A1 B1 B2 A2. Each directory contains
# frames.txt, run.txt, screens.txt, times.txt and windows.txt from #235.
# Confirm the same binary and route, switching only the attachment path.
# Exit 1 reports the known failed swaps. Exit 2 means inputs cannot be compared.
from __future__ import annotations

import argparse
import math
import re
import sys
from pathlib import Path
from statistics import fmean

TICK = 1000 / 60
RANGES = {"combat": (3000, 10199), "results": (11400, 11999), "rematch": (15000, 20399)}
PHASES = {"reading commands", "changes the game tells", "collecting a draw", "surfaces",
          "programs", "corners", "textures", "looking at their bytes", "sending them",
          "targets", "vertices and constants", "recording", "handing over", "waiting"}
PREFIX = "TIME inside our side, for each frame of "


def require(cond, why):
    if not cond:
        raise ValueError(why)


def phase(line):
    # runtime/gfx/phases.h orders the stages by cost, not by name.
    m = re.fullmatch(re.escape(PREFIX) + r"(\d+): (.+?) ms\. .*", line)
    require(m, "bad phase record")
    cells = m[2].split(", ")
    data = {}
    for cell in cells:
        k, _, v = cell.rpartition(" ")
        require(k in PHASES and k not in data and re.fullmatch(r"\d+\.\d\d", v),
                "unknown, repeated or invalid phase")
        data[k] = float(v)
        require(math.isfinite(data[k]), "nonfinite cost")
    require(data.keys() == PHASES, "missing phase")
    return int(m[1]), data


def parse(lines, swaps, last=25420):
    # headless.cpp reports after 599,1199,...,25199 and the final step.
    ends = [*range(599, last, 600), last]
    blocks, machine, totals = {}, {}, []
    for line in lines:
        if line.startswith("DRAWN "):
            m = re.fullmatch(r"DRAWN (\d+) of (\d+) draws, (\d+) streamed vertices, [0-9.]+ s spent drawing", line.rstrip())
            require(m and m[1] == m[2] and len(totals) == len(blocks), "draw report mismatch")
            x = (int(m[1]), int(m[3]))
            require(not totals or all(a <= b for a, b in zip(totals[-1], x)), "draw counters regressed")
            totals.append(x)
        elif line.startswith(PREFIX):
            require(len(totals) == len(blocks) + 1 and len(blocks) < len(ends), "phase sequence mismatch")
            blocks[ends[len(blocks)]] = phase(line.rstrip())
        elif line.startswith("TIME from frame "):
            m = re.fullmatch(r"TIME from frame (\d+), for each: .+ This thread had a processor (\d+)% of the time, (\d+) pages of memory were brought in", line.rstrip())
            require(m and int(m[1]) not in machine, "bad machine row")
            machine[int(m[1])] = (int(m[2]), int(m[3]))
    require(len(blocks) == len(totals) == len(ends), "missing reports")
    n = 0
    for f in range(last + 1):
        n += swaps.get(f, 0)
        if f in blocks:
            require(blocks[f][0] == max(1, n), f"swap denominator mismatch at {f}")
    return blocks, machine, totals


def diff(blocks, start, end):
    # The average is per swap, not per driver step. Multiply BEFORE subtracting.
    p, a = blocks[start - 1]
    q, b = blocks[end]
    size = end - start + 1
    # +/-0.005 ms per *cumulative* reading. Excludes measurement noise and clock drift.
    err = (p + q) * .005 / size
    ms = {k: (b[k] * q - a[k] * p) / size for k in PHASES}
    require(min(ms.values()) >= -err - 1e-8, "negative delta exceeds print precision")
    return ms, err


def need(times, fraction):
    # Optimistic fungible-time bound. Any p95 fix must first rescue enough of the
    # least-late frames. Allow for 0.001 ms time-file precision in the lower bound.
    extra = sorted(max(0., t - TICK - .0005) for t in times)
    return sum(extra[:math.ceil(len(extra) * fraction)]) / len(extra)


def read(route, folder):
    cap = route.Capture(folder)
    require(cap.draws == (5688862, 5688862, 0), "expected #235 draw totals and no approximations")
    require(int(cap.log.header["from"]) == 25420, "different hash schedule")
    swaps = {f: r["swaps"] for f, r in cap.screens.items()}
    with (folder / "run.txt").open(encoding="utf8", errors="replace") as fh:
        blocks, machine, totals = parse(fh, swaps)
    require(totals[-1] == (5688862, 220575287), "unexpected stream totals")
    gaps = [f for f in cap.rows if swaps[f] == 0]
    require(gaps and gaps[0] == 2628 and len(gaps) == 40 and {23240, 23241} <= set(gaps),
            "different hold pattern")
    require(all(cap.guest.get(f) == 0 for f in gaps), "positive or unknown request at hold")
    require(route.first_unserved(cap.guest, cap.screens) is None, "guest request shortfall")
    stats = {}
    for name, (lo, hi) in RANGES.items():
        route.verify_window(cap.record, cap.rows, cap.screens, lo, hi)
        rows = [cap.rows[f] for f in range(lo, hi + 1)]
        times = [r[0] for r in rows]
        ms, err = diff(blocks, lo, hi)
        require(all(i in machine for i in range(lo, hi + 1, 600)), "missing processor report")
        mv = [machine[i] for i in range(lo, hi + 1, 600)]
        stats[name] = (list(map(fmean, zip(*rows))), ms, err, need(times, .95), need(times, 1),
                       fmean(v[0] for v in mv), fmean(v[1] for v in mv))
    return (cap.log.header, cap.log.rows, swaps, totals), stats


def compare(runs):
    require(all(r[0] == runs[0][0] for r in runs[1:]), "different inputs, hashes, swaps or stream histories")
    print("Strict swap verification FAIL. All four have 40 zero-request holds, first 2628.")
    print("Text timing diagnostic only. Pixels and guest wait owners unverified.")
    for name, (lo, hi) in RANGES.items():
        print(f"{name} {lo}-{hi}    ms/step   game+driver    draw    wait    surfaces ± print   need95  needAll  threadCPU%  faults/step")
        data = [x[1][name] for x in runs]
        for label, (timing, ms, err, p95, full, ratio, faults) in zip(("A1", "B1", "B2", "A2"), data):
            print(label, " ".join(f"{v:8.3f}" for v in [*timing, ms["surfaces"], err, p95, full, ratio, faults]))
            if ms["surfaces"] + err < p95:
                print("  Even eliminating all surface work cannot meet p95 with other costs fixed.")
            print("  Largest exclusive buckets:", ", ".join(
                f"{k} {ms[k]:.3f}" for k in sorted(ms, key=ms.get, reverse=True)[:4]))
        for label, i, j in [("B1-A1", 0, 1), ("B2-A2", 3, 2), ("A2-A1", 0, 3), ("B2-B1", 1, 2)]:
            a, b = data[i], data[j]
            print(label,
                  "game+driver/draw/surfaces", *(f"{b[0][k]-a[0][k]:+.3f}" for k in (1, 2)),
                  f"{b[1]['surfaces'] - a[1]['surfaces']:+.3f} ±{a[2]+b[2]:.3f}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--same-flags-and-order", required=True, action="store_true",
                        help="confirm same #235 executable and route, switching only the attachment path ABBA")
    parser.add_argument("runs", nargs=4, type=Path, metavar="RUN")
    args = parser.parse_args()
    require(len({p.resolve() for p in args.runs}) == 4, "need four separate folders")
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import continuous_swaps
    compare([read(continuous_swaps, folder) for folder in args.runs])


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, ImportError) as error:
        print(f"Cannot compare #235 text records ({type(error).__name__}): " +
              (str(error) if isinstance(error, ValueError) else "check files and block coverage"),
              file=sys.stderr)
        sys.exit(2)
    sys.exit(1)  # The known holds always fail strict verification.
