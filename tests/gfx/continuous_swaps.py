"""Diagnose the continuous two-match capture. Keep logs and pictures local."""
# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from match_pacing import EXTENDED, WINDOWS, costs, measure, verify_window
from run_evidence import Log, SAME_ROUTE, read_picture, read_screens, read_timing_rows, read_windows

FIRST, LAST = 2490, 25420
FOCUS = (2628, 13144, 23240, 23241)
DISPLAYS = ("tv", "gamepad")


def counters(lines, rows=None):
    """Only explicit guest observations count. Uninstrumented logs have none."""
    def check_pictures(frame, count):
        # --from can leave only the final frame. Cross-check overlaps
        # without treating unlogged frames as zero or inventing deltas.
        if rows is not None and frame in rows and int(rows[frame][0]) != count:
            raise ValueError(f"picture count differs from frame log at {frame}")

    guest = {}
    previous = None
    draws = None
    complete = False
    approximate = 0
    for line in lines:
        line = line.rstrip("\r\n")
        if complete and line.startswith(("DRAWN ", "APPROXIMATE ", "GUEST_SWAP")):
            raise ValueError("counter after run summary")
        if re.match(r"[0-9]+ frames in\b", line):
            match = re.fullmatch(rf"{LAST + 1} frames in [0-9]+\.[0-9] s, ([0-9]+) pictures asked for", line)
            if complete or not match or int(match[1]) >= 2**32:
                raise ValueError("invalid or duplicate run summary")
            final = int(match[1])
            check_pictures(LAST, final)
            if LAST in guest and previous != final:
                raise ValueError("final guest counter differs from run summary")
            complete = True
        elif line.startswith("GUEST_SWAP"):
            match = re.fullmatch(r"GUEST_SWAP (\d+) (\d+) (\d+)", line.strip())
            if not match:
                raise ValueError("malformed GUEST_SWAP")
            frame, before, after = map(int, match.groups())
            if not next(reversed(guest), -1) < frame <= LAST or not before <= after < 2**32:
                raise ValueError(f"invalid guest counter at {frame}")
            if frame - 1 in guest and previous != before:
                raise ValueError(f"discontinuous guest counter at {frame}")
            check_pictures(frame - 1, before)
            check_pictures(frame, after)
            guest[frame] = after - before
            previous = after
        elif line.startswith("DRAWN "):
            match = re.match(r"DRAWN (\d+) of (\d+) draws,", line)
            if not match or int(match[1]) > int(match[2]):
                raise ValueError("invalid draw counts")
            draws = tuple(map(int, match.groups()))
            approximate = 0
        elif line.startswith("APPROXIMATE "):
            match = re.match(r"APPROXIMATE (\d+) draws ", line)
            if not match:
                raise ValueError("invalid approximation count")
            approximate = int(match[1])
    if not complete or not draws or not draws[1]:
        raise ValueError("missing draw summary")
    return guest, (*draws, approximate)


def first_unserved(guest, screens):
    """First measured request shortfall. A missing guest counter is unknown."""
    return min((f for f, count in guest.items()
                if f in screens and count > screens[f]["swaps"]), default=None)


class Capture:
    def __init__(self, folder):
        self.folder = folder
        self.log = Log(folder / "frames.txt")
        if self.log.problems or self.log.last != LAST:
            raise ValueError("incomplete frame log")
        self.record = read_windows(folder)
        self.rows = read_timing_rows(folder, windows=[(FIRST, LAST)])
        self.screens = read_screens(folder)
        if (not self.record or self.record["clears_on"] or self.record["clears"]
                or self.record["warm_up"] != 60
                or self.record["windows"] != {(FIRST, LAST): (FIRST - 60, LAST - FIRST + 1, 0)}
                or not self.rows or not self.screens
                or list(self.screens) != list(range(FIRST - 60, LAST + 1))):
            raise ValueError("expected complete 2490-25420 route, 60 warm-up frames, no clears")
        with (folder / "run.txt").open(encoding="utf8", errors="replace") as source:
            self.guest, self.draws = counters(source, self.log.rows)
        costs(self.rows, FIRST, LAST)

    def report(self):
        times = {f: row[0] for f, row in self.rows.items()}
        drawn, total, approximate = self.draws
        gaps = [f for f in times if not self.screens[f]["swaps"]]
        held = sum(self.guest.get(f) == 0 for f in gaps)
        unknown = sum(f not in self.guest for f in gaps)
        unserved = first_unserved(self.guest, self.screens)
        print(f"first measured request shortfall {unserved}, "
              f"first uninstrumented gap {next((f for f in gaps if f not in self.guest), None)}")
        print(f"issued {drawn}/{total}, skipped {total - drawn}, approximate {approximate}")
        print(f"missing {len(gaps)}, first {next(iter(gaps), None)}, "
              f"guest delta zero {held}, positive {len(gaps)-held-unknown}, unknown {unknown}")
        for f in sorted(set(FOCUS).union(gaps[:1])):
            row = self.screens[f]
            print(f"{f} guest={self.guest.get(f, 'unknown')} swaps={row['swaps']} "
                  f"tv={row['tv'][0]} gamepad={row['gamepad'][0]} {times[f]:.3f} ms")
        for phase, a, b in (*WINDOWS[1:], *EXTENDED[2:]):
            fps, p95, late, *_ = measure(times, self.screens, a, b)
            ordered = sorted(times[f] for f in range(a, b + 1))
            p99 = ordered[(99 * len(ordered) - 1) // 100]
            means, misses = costs(self.rows, a, b)
            print(f"{phase} {a}-{b} {fps:.2f} fps p95 {p95:.3f} p99 {p99:.3f} ms "
                  f"late {late}/{len(ordered)}, game/drawing/waiting mean ms "
                  f"{'/'.join(f'{v:.3f}' for v in means)}, first exceeded {misses}")
        try:
            verify_window(self.record, self.rows, self.screens, FIRST, LAST)
        except ValueError as err:
            print(f"strict verification failed: {err}")
            return False
        return drawn == total and unserved is None


def samples(folder, name):
    paths = {}
    for path in (folder / "pictures").glob(f"*-{name}.bmp"):
        frame = int(path.stem.removesuffix(f"-{name}"))
        if frame in paths or not FIRST - 60 <= frame <= LAST:
            raise ValueError("unexpected picture sample")
        paths[frame] = path
    if not paths:
        raise ValueError(f"missing {name} pictures")
    return paths


def color_difference(left, right):
    """Summarize top-down BMP color changes independently of padding/alpha."""
    w, h, pixels = left
    if (w, h) != right[:2]:
        raise ValueError("different display dimensions")
    other = right[2]
    if pixels == other:
        return None
    first, count, peak = None, 0, 0
    for offset in range(0, len(pixels), 4):
        if pixels[offset:offset + 3] == other[offset:offset + 3]:
            continue
        if first is None:
            first = (offset // 4 % w, offset // 4 // w)
        count += 1
        for c in range(offset, offset + 3):
            peak = max(peak, abs(pixels[c] - other[c]))
    return (first, count, peak) if count else None


def compare(a, b):
    for key in SAME_ROUTE:
        if a.log.header[key] != b.log.header[key]:
            raise ValueError(f"different route field: {key}")
    same_sums = a.log.rows == b.log.rows
    same = same_sums and a.draws == b.draws
    print(f"logged frame sums equal={same_sums}, draw totals equal={a.draws == b.draws}")
    for name in ("swaps", *DISPLAYS):
        first = next((f for f in a.screens if a.screens[f][name] != b.screens[f][name]), None)
        print(f"{name} first screen row difference: {first}")
        same &= first is None
    sample_frames = None
    for name in DISPLAYS:
        left, right = samples(a.folder, name), samples(b.folder, name)
        if left.keys() != right.keys() or (sample_frames is not None and left.keys() != sample_frames):
            raise ValueError(f"different {name} sample sets")
        sample_frames = left.keys()
        changes = [f for f in sorted(left) if read_picture(left[f]) != read_picture(right[f])]
        print(f"{name} differing captures {len(changes)}/{len(left)}, first {next(iter(changes), None)}")
        for f in changes:
            delta = color_difference(read_picture(left[f]), read_picture(right[f]))
            if delta:
                xy, count, peak = delta
                print(f"{name} first RGB difference at frame {f}, pixel {xy}, "
                      f"{count} pixels, max channel delta {peak}")
                break
        same &= not changes
    return same


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("candidate", type=Path, nargs="?")
    parser.add_argument("--same-flags", action="store_true",
                        help="confirm identical render and synchronization settings externally")
    args = parser.parse_args()
    if args.candidate and not args.same_flags:
        parser.error("paired captures require --same-flags")
    try:
        baseline = Capture(args.reference)
        print("Reference")
        ok = baseline.report()
        if args.candidate:
            candidate = Capture(args.candidate)
            print("Candidate")
            ok &= candidate.report()
            ok &= compare(baseline, candidate)
        return 0 if ok else 1
    except (ValueError, OSError) as err:
        parser.error(str(err))


if __name__ == "__main__":
    sys.exit(main())
