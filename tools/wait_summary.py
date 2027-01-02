# SPDX-License-Identifier: GPL-3.0-or-later
"""Summarize private headless S4_WAIT_WINDOWS stderr. Only stdout is shareable.

python -B tools/wait_summary.py PRIVATE_STDERR --windows 3253-3259 --slot 4

Omit --slot for all pending queues. Slot numbers are scheduler indices.
Run from the exact build checkout for caller hints, or pass --runtime with
that build's runtime tree. No inference of the swap thread or real time.
"""
import argparse
from collections import defaultdict
from dataclasses import dataclass
from functools import lru_cache
from pathlib import Path
import re
import sys

HZ = 62156250
NEVER = (1 << 64) - 1
MAX32 = (1 << 32) - 1
DEC = r"(?:0|[1-9][0-9]{0,19})"
HEX = r"[0-9A-F]{8}"
EVENT = re.compile(
    rf"WAIT (start|pending|wake|timeout|cancel) frame=({DEC}) slot=({DEC}) "
    rf"thread=({HEX}) key=({HEX}) owner=({HEX}) actor=({HEX}) lr=({HEX}) "
    rf"id=({DEC}) first=({DEC}) start=({DEC}) now=({DEC}) ticks=({DEC}) "
    rf"deadline=({DEC}) site=([a-zA-Z0-9_]+\.cpp):({DEC})")
DISPLAY = re.compile(rf"WAIT display frame=({DEC}) asked=({DEC}) shown=({DEC}) syncs=({DEC}) queued=({DEC})")
BOUNDARY = re.compile(rf"WAIT boundary frame=({DEC}) now=({DEC}) hz=({DEC}) waiting=({DEC})")
COMPLETE = re.compile(rf"WAIT complete frames=({DEC}) rows=({DEC})")
FOOTER = re.compile(rf"({DEC}) frames in [0-9]{{1,20}}\.[0-9] s, ({DEC}) pictures asked for")


def require(value):
    if not value:
        raise ValueError


def ranges(text):
    result = []
    for part in text.split(","):
        require(re.fullmatch("[0-9]{1,9}-[0-9]{1,9}", part))
        a, b = map(int, part.split("-"))
        require(a <= b and (not result or a > result[-1][1]))
        result.append((a, b))
    return result


def tick(frame):
    return frame * HZ * 1001 // 60000


# Only consult known project files. Use the observed line in the build's
# source, not a line-number table. Never return arbitrary source or log text.
SITES = {
    "gx2.cpp": {"SCREEN_THREAD+1,": "display timer", "VSYNC_KEY)": "GX2WaitForVsync",
                "FLIP_KEY)": "display flip queue"},
    "sync.cpp": {"m,": "mutex acquisition", "c)": "condition variable", "e,": "event",
                 "s)": "semaphore", "q)": "message send (full)", "q+0x1C)": "message receive (empty)"},
    "scheduler.cpp": {"join_key(handle))": "thread join", "0,ticks)": "thread sleep"},
    "threads.cpp": {"alarm_key(core),": "alarm timer", "l,": "spin lock"},
    "network.cpp": {"CALLS)": "network callback queue"},
    "files.cpp": {"FILE_KEY)": "file queue"},
    "sound.cpp": {"SOUND_THREAD+2,": "audio timer"},
    "pads.cpp": {"PAD_THREAD+2,": "pad timer", "PAD_THREAD+2)": "pad callback queue"},
    "system.cpp": {"0)": "exit"},
}


@lru_cache(maxsize=12)
def source(root, name):
    folder = "sched" if name in ("scheduler.cpp", "sync.cpp") else "os"
    try:
        return (root / folder / name).read_text(encoding="utf8").splitlines()
    except (OSError, UnicodeError):
        return []


def operation(root, site):
    name, line = site
    if root and name in SITES:
        lines = source(root, name)
        if 0 < line <= len(lines):
            code = "".join(lines[line - 1].split("//")[0].split())
            for prefix, label in SITES[name].items():
                if "wait(" + prefix in code:
                    if name == "gx2.cpp" and prefix == "FLIP_KEY)":
                        if ">5)" in code:
                            return "GX2SwapScanBuffers backlog"
                        if ">n-2)" in code:
                            return "GX2WaitForFreeScanBuffer"
                    return label
    return "unresolved wait"


@dataclass
class Wait:
    slot: int
    thread: int
    key: int
    owner: int
    lr: int
    first: int
    start: int
    deadline: int
    site: tuple
    end: tuple = ()


def summarize(lines, windows, slot=None, runtime=None):
    require(slot is None or type(slot) is int and 0 <= slot < 128)
    spans = ranges(windows)
    expected = (f for a, b in spans for f in range(a, b + 1))
    wanted = next(expected)
    active, seen = {}, {}
    draws, cut, counts = {}, {}, {}
    pending, finished = defaultdict(list), defaultdict(list)
    last_frame = -1
    clock = last_id = rows = 0
    footer = complete = None

    def selected(f):
        return any(a <= f <= b for a, b in spans)

    def close(f):
        if selected(f):
            require(f in cut and len(pending[f]) == counts[f] and
                    set(active) == {wait.slot for wait in pending[f]})

    for raw in lines:
        text = raw.rstrip("\r\n")
        end = COMPLETE.fullmatch(text)
        if end:
            require(footer and not complete and raw.endswith("\n"))
            complete = tuple(map(int, end.groups()))
            continue
        done = FOOTER.fullmatch(text)
        if done:
            require(footer is None and raw.endswith("\n"))
            footer = tuple(map(int, done.groups()))
            continue
        if not text.startswith("WAIT "):
            require("WAIT " not in text and "pictures asked for" not in text and
                    not text.startswith(("WAIT", "STOPPED:", "a picture could not be written",
                                         "Legacy replay retry failed", "Legacy replay save failed",
                                         "test save failed")))
            continue
        require(not footer and raw.endswith("\n"))
        rows += 1
        display, boundary, event = DISPLAY.fullmatch(text), BOUNDARY.fullmatch(text), EVENT.fullmatch(text)
        require(display or boundary or event)
        f = int((display or boundary)[1] if not event else event[2])
        require(last_frame <= f < 10**9)
        if f != last_frame:
            close(last_frame)
            last_frame = f
        if display:
            _, asked, shown, syncs, queued = map(int, display.groups())
            require(f == wanted and max(asked, shown, syncs, queued) <= MAX32 and
                    shown <= syncs and queued + shown >= asked)
            if f - 1 in draws:
                require(queued == draws[f-1][3] + asked - shown)
            draws[f] = asked, shown, syncs, queued
            wanted = next(expected, None)
            continue
        if boundary:
            _, now, hz, waiting = map(int, boundary.groups())
            require(waiting <= 128)
            require(f in draws and f not in cut and hz == HZ and clock <= now < NEVER and
                    tick(f + 1) <= now < tick(f + 2))
            clock = cut[f] = now
            counts[f] = waiting
            continue
        kind, s = event[1], int(event[3])
        thread, key, owner, actor, lr = (int(event[i], 16) for i in range(4, 9))
        ident, first, start, now, elapsed, deadline = (int(event[i]) for i in range(9, 15))
        site = (event[15], int(event[16]))
        require(s < 128 and thread and not ((thread | owner | actor) & 3) and
                0 < ident <= NEVER and 0 < site[1] <= MAX32 and first <= f and
                tick(first) <= start < tick(first + 2) and tick(f) <= now < tick(f + 2) and
                clock <= now < NEVER and now - start == elapsed and start <= deadline <= NEVER)
        clock = now
        require((f not in draws) if kind != "pending" else cut.get(f) == now)
        item = Wait(s, thread, key, owner, lr, first, start, deadline, site)
        if ident not in seen:
            require(s not in active and all(v.thread != thread for v in active.values()))
            if kind == "start":
                require(f == first and now == start and selected(f) and ident > last_id)
            else:
                # A first observation without a start must come from a gap.
                require(selected(f) and not selected(first) and first < f)
                require(not any(first <= end < f for _, end in spans))
            if first - 1 in cut:
                require(start >= cut[first-1])
            last_id = max(last_id, ident)
            seen[ident] = active[s] = item
        else:
            require(kind != "start" and seen[ident] == item and active.get(s) is seen[ident])
            item = seen[ident]
        if kind in ("pending", "start", "timeout"):
            require(actor == 0)
        if kind == "pending":
            require(now < deadline and (not pending[f] or s > pending[f][-1].slot))
            pending[f].append(item)
        elif kind != "start":
            # A blocked thread cannot wake itself or cancel another wait.
            require(not actor or all(actor != v.thread for v in active.values()))
            if kind == "timeout":
                require(deadline != NEVER and now >= deadline)
            if kind == "wake":
                require(key != 0)
            item.end = (kind, f, elapsed, bool(actor and actor == owner))
            finished[f].append(item)
            del active[s]

    close(last_frame)
    require(footer and wanted is None and draws.keys() == cut.keys())
    frames, pictures = footer
    require(complete == (frames, rows) and last_frame < frames <= NEVER)
    require(sum(row[0] for row in draws.values()) <= pictures <= MAX32)
    require(sum(row[1] for row in draws.values()) <= pictures)
    require(all(row[3] + row[1] <= pictures for row in draws.values()))
    if slot is not None:
        require(len({wait.thread for wait in seen.values() if wait.slot == slot}) <= 1)
    # Order IDs count intervening scheduler operations, not just waits.
    prior = (-1, -1)
    occupants = {}
    for ident in sorted(seen):
        item = seen[ident]
        require(prior <= (item.first, item.start))
        prior = (item.first, item.start)
        for key in (("slot", item.slot), ("thread", item.thread)):
            earlier = occupants.get(key)
            if earlier:
                require(earlier.end and earlier.end[1] <= item.first and
                        earlier.start + earlier.end[2] <= item.start)
            occupants[key] = item
    require(all(wait.deadline > max(tick(frames), clock) for wait in active.values()))
    zeros = [f for f, row in draws.items() if not row[0]]
    scope = "all pending slots" if slot is None else f"slot {slot}"
    out = [f"Zero swap requests on {len(zeros)} of {len(draws)} selected frames ({scope}).",
           f"Guest ticks at {HZ} Hz. Waits show timing overlap. Caller labels are source hints."]
    for f in zeros:
        _, shown, syncs, queued = draws[f]
        out.append(f"Frame {f}  shown {shown}  syncs {syncs}  still queued {queued}")
        matches = [w for w in pending[f] if slot is None or w.slot == slot]
        if not matches:
            out.append("  No matching wait pending at the boundary.")
        if slot is not None:
            matches += [w for w in finished[f] if w.slot == slot]
        for w in matches:
            where = operation(runtime, w.site)
            ended_here = bool(w.end and w.end[1] == f)
            row = f"  Slot {w.slot}  {where}  began frame {w.first}"
            if not ended_here:
                row += f"  pending {cut[f] - w.start} ticks"
            if w.end:
                how, at, elapsed, by_owner = w.end
                row += f"  {how} frame {at} after {elapsed} ticks"
                if how == "wake" and by_owner:
                    row += " by lock owner"
            else:
                row += "  end unobserved"
            out.append(row)
    return "\n".join(out)


class Parser(argparse.ArgumentParser):
    def error(self, message):
        raise ValueError


def main(argv=None):
    parser = Parser(description=__doc__, allow_abbrev=False, prog="wait_summary")
    parser.add_argument("stderr")
    parser.add_argument("--windows", required=True)
    parser.add_argument("--slot", type=int)
    parser.add_argument("--runtime", type=Path, default=Path(__file__).resolve().parents[1] / "runtime")
    try:
        args = parser.parse_args(argv)
        with open(args.stderr, "r", encoding="ascii", errors="replace") as lines:
            report = summarize(lines, args.windows, args.slot, args.runtime)
    except (ValueError, OSError, OverflowError):
        print("Unable to verify wait trace. Check input, windows and slot privately.", file=sys.stderr)
        return 2
    print(report)
    return 0


if __name__ == "__main__":
    sys.exit(main())
