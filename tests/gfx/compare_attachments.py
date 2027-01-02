# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare two private diagnostic repeats. Does not verify pacing or issue release credit."""
from dataclasses import dataclass
from pathlib import Path
import argparse
import re
import sys


class Bad(ValueError):
    pass


def need(ok, message="Invalid attachment trace"):
    if not ok:
        raise Bad(message)


def number(text, limit=2**32):
    need(re.fullmatch(r"0|[1-9][0-9]{0,19}", text) and int(text) < limit)
    return int(text)


def sha(value):
    return re.fullmatch(r"[a-f0-9]{64}", value)


@dataclass(frozen=True)
class Observation:
    ordinal: int
    kind: str
    draw: int
    slot: int
    gx: int
    vk: int
    w: int
    h: int
    active_w: int
    active_h: int
    each: int
    surface: str


@dataclass
class Trace:
    frame: int
    selected: int
    draws: int
    events: list
    values: list
    displays: dict


def trace(data):
    need(data.endswith(b"\n") and len(data) <= 4 << 20)
    lines = data.decode("ascii").splitlines()
    head, end = lines[0].split(), lines[-1].split()
    need(len(head) == 4 and head[:2] == ["ATTACHMENTS", "1"] and len(end) == 5 and end[0] == "END")
    frame, selected = map(number, head[2:])
    total, draws = map(number, end[1:3])
    tv, pad = (number(v, 2**64) for v in end[3:])
    need(frame and draws and 0 < total == len(lines)-2 and selected <= total and tv and pad and tv != pad)
    events, values, kept = [], [], {}
    for ordinal, line in enumerate(lines[1:-1], 1):
        x = line.split()
        need(len(x) == 15 and x[0] == "E" and number(x[1]) == ordinal)
        kind = x[2]
        need(kind in ("draw", "clear", "copy", "depth_copy", "screen"))
        rec = Observation(ordinal, kind, *map(number, x[3:12]), x[13])
        handle = number(x[12], 2**64)
        need(sha(rec.surface) and (handle > 0) == (kind == "screen"))
        need(rec.gx and rec.vk and rec.each in (1, 2, 4, 8, 16) and
             0 < rec.active_w <= rec.w <= 65536 and 0 < rec.active_h <= rec.h <= 65536)
        previous = events[-1] if events else None
        need((previous.draw if previous else 0) <= rec.draw <= draws)
        if kind == "draw":
            need(rec.draw and rec.slot < 8)
            if previous and previous.draw == rec.draw:
                need(previous.kind == "draw" and previous.slot < rec.slot)
        else:
            need(rec.slot == 0)
        if handle:
            kept[handle] = ordinal  # A released handle can be recycled.
        need(sha(x[14]) if selected in (0, ordinal) else x[14] == "-")
        events.append(rec)
        values.append(x[14])
    need(tv in kept and pad in kept, "No fresh source for both displayed screens")
    return Trace(frame, selected, draws, events, values, {"tv": kept[tv], "gamepad": kept[pad]})


def read_trace(folder):
    with (folder / "attachments.txt").open("rb") as stream:
        return trace(stream.read((4 << 20) + 1))


def report(a, b, rgb):
    need((a.frame, a.selected, a.draws, a.displays) == (b.frame, b.selected, b.draws, b.displays),
         "Different trace coverage or displayed source ordering")
    for i, (x, y) in enumerate(zip(a.events, b.events), 1):
        need(x == y, f"Different operation or surface descriptor at event {i}, cannot compare pixels")
    need(len(a.events) == len(b.events), "Different operation counts")
    aliases = {}
    for rec in a.events:
        aliases.setdefault(rec.surface, len(aliases) + 1)
    def label(rec):
        used = [display for display, index in a.displays.items()
                if rec.ordinal <= index and a.events[index - 1].surface == rec.surface]
        return (f"event {rec.ordinal} {rec.kind}, draw count {rec.draw}, slot {rec.slot}, "
                f"surface #{aliases[rec.surface]}, GX2 {rec.gx} Vk {rec.vk}, "
                f"active {rec.active_w}x{rec.active_h} of {rec.w}x{rec.h}, "
                f"same descriptor at display copy {','.join(used) or 'none'}")
    def status(index):
        if a.values[index - 1] == "-":
            return "unobserved"
        return "same" if a.values[index - 1] == b.values[index - 1] else "different"
    out = [f"Tick {a.frame}, {a.draws} issued draws, {len(a.events)} observations"]
    if a.selected:
        out.append(f"Selected event only, raw {status(a.selected)}. " + label(a.events[a.selected - 1]))
    for name, index in a.displays.items():
        if not a.selected:
            changed = [e for e in a.events[:index-1] if e.kind != "screen" and status(e.ordinal) == "different"]
            if not changed:
                out.append(f"{name} no differing observed target before display copy")
            else:
                first = changed[0]
                group = [first]
                if first.kind == "draw":
                    group = [e for e in changed if e.kind == "draw" and e.draw == first.draw]
                for event in group:
                    out.append(f"{name} earliest observed unequal target. " + label(event))
        out.append(f"{name} sampled BMP RGB {'different' if rgb[name] else 'same'}, "
                   f"raw source {status(index)}. " + label(a.events[index - 1]))
    out.append("Physical bytes include alpha. Earlier state and unrelated writes remain possible.")
    return out


def difference(a, b):
    need(a[:2] == b[:2], "Mismatched picture sizes")
    return any(a[2][channel::4] != b[2][channel::4] for channel in range(3))


def stats(folder):
    seen, final = 0, None
    with (folder / "run.txt").open(encoding="utf-8", errors="replace") as stream:
        for row in stream:
            if row.startswith("Private attachment readbacks enabled."):
                seen += 1
            elif row.startswith(("Private attachment trace unavailable.", "Attachment diagnostic incomplete.")):
                raise Bad("Diagnostic failed at capture")
            elif row.startswith("DRAWN "):
                # Normal progress reports carry partial totals every 600 frames.
                match = re.match(r"DRAWN (\d+) of (\d+) draws, (\d+) streamed vertices, ", row)
                need(match, "Missing streamed vertex count")
                counts = tuple(map(int, match.groups()))
                need(counts[0] <= counts[1] and (not final or all(a <= b for a, b in zip(final, counts))),
                     "Inconsistent progress report")
                final = counts
    need(seen == 1 and final == (5688862, 5688862, 220575287),
         "Expected one complete capture with original draws and vertices")


def controls(route, left, right, frame):
    need(route.FIRST <= frame <= route.LAST, "Tick outside measurement window")
    need(not left.samefile(right) and not (left / "attachments.txt").samefile(right / "attachments.txt"),
         "Expected two independent captures")
    stats(left)
    stats(right)
    a, b = route.Capture(left), route.Capture(right)
    need(a.log.header["from"] == "25420" and a.log.header["frames"] == "25421", "Unexpected frame log range")
    need(a.log.header == b.log.header and a.log.rows == b.log.rows, "Route, build or guest frame mismatch")
    need(a.draws == b.draws == (5688862, 5688862, 0), "Unexpected draw totals or approximations")
    need(a.guest.keys() == a.screens.keys() and a.guest == b.guest and
         all(a.guest[f] == a.screens[f]["swaps"] for f in a.screens),
         "Changed guest swap counts or measured shortfall")
    need(all(a.screens[f]["swaps"] == b.screens[f]["swaps"] for f in a.screens), "Swap traces differ")
    gaps = [f for f in a.rows if not a.screens[f]["swaps"]]
    need(len(gaps) == 40 and min(gaps) == 2628, "Original 40 holds not reproduced")
    for cap in (a, b):
        need(cap.screens[frame]["swaps"] == 1 and all(cap.screens[frame][d][0] == "new" for d in route.DISPLAYS),
             "Selected tick needs exactly one fresh TV and GamePad pair")
    rgb = {}
    frames = None
    for name in route.DISPLAYS:
        x, y = route.samples(left, name), route.samples(right, name)
        need(x.keys() == y.keys() and (frames is None or frames == x.keys()) and len(x) == 29 and frame in x,
             "Expected matching 29 picture ticks including diagnostic tick")
        frames = x.keys()
        need(not x[frame].samefile(y[frame]), "Identical sample file supplied twice")
        rgb[name] = difference(route.read_picture(x[frame]), route.read_picture(y[frame]))
    return rgb


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--same-base-and-flags", action="store_true", required=True)
    parser.add_argument("left", type=Path)
    parser.add_argument("right", type=Path)
    args = parser.parse_args()
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    try:
        import continuous_swaps as route
        a, b = read_trace(args.left), read_trace(args.right)
        rgb = controls(route, args.left, args.right, a.frame)
        print(*report(a, b, rgb), sep="\n")
        print("Diagnostic only. Strict verification still fails with 40 holds, first at 2628. Exclude timings.")
        return 1
    except Bad as exc:
        print("Incomparable.", exc, file=sys.stderr)
    except Exception:
        print("Incomparable. Check route, trace and picture inputs privately.", file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main())
