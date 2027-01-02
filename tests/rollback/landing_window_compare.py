"""Compare private stock and auto logs from landing_window_match.

python -B tests/rollback/landing_window_compare.py MOVES.json STOCK AUTO

MOVES.json is the local tools/hero_moves.py report for this installation.
The controls are first *immediate* X responses, not buffered presses.
This checks native lag and the offline half-lag overlay, not Melee parity.
"""
# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
import hashlib
import json
import math
from pathlib import Path
import re
import struct


LENGTH = 96
SIDES = ("n", "f", "b", "hi", "lw")


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def scalar(word):
    return struct.unpack(">f", struct.pack(">I", word))[0]


def reference(audit, kind, side):
    fighter, = (f for f in audit["fighters"] if f["attribute_row"] == kind)
    move, = (m for m in fighter["moves"] if m["side"] == side)
    a, b, lag = move["attack"], move["landing"], move["native_landing_lag"]
    require("error" not in fighter and "error" not in move and type(a) is type(b) is int and
            min(a, b) > 0 and a != b and type(lag) in (float, int) and 2 <= lag <= 255
            and int(lag) == lag, "invalid move reference")
    return a, b, int(lag)


def body(row, seat):
    i = 5 + 30 * seat
    return row[i:i + 30]


def first_difference(expected, actual):
    """Describe the first changed field without exporting samples or hashes."""
    labels = ("pictures", "memory", "threads", "draw", "audio")
    for label, old, new in zip(labels, expected, actual):
        if old != new:
            return label
    fields = ("seat", "owner", "fighter", "status", "motion", "clock", "previous",
              "offset", "rate", "x", "y", "z", "gate", "mask")
    for s in range(2):
        for i, (old, new) in enumerate(zip(body(expected, s), body(actual, s))):
            if old != new:
                label = fields[i] if i < len(fields) else f"kinetic component {i-14}"
                return f"P{s+1} {label}"
    return None


def dy(b):
    require(b[12] == 0 and 0 <= b[13] <= 255, "kinetic gate or mask")
    # Reproduce both binary32 accumulators. A double-precision sum can
    # misclassify a cancelled velocity as the first positive takeoff.
    total = [0.0, 0.0]
    for i in range(7, -1, -1):
        if b[13] & (1 << i):
            for axis in (0, 1):
                value = total[axis] + scalar(b[14 + 2*i + axis])
                try:
                    total[axis] = struct.unpack(">f", struct.pack(">f", value))[0]
                except OverflowError as exc:
                    raise ValueError("nonfinite velocity") from exc
                require(math.isfinite(total[axis]), "nonfinite velocity")
    return total[1]


def jump(b, elapsed, up, floor):
    if elapsed < up:
        require(b[3:5] == (10, 24) and b[10] == floor and dy(b) == 0, "startup")
    else:
        require(b[3:5] == (11, 26) and scalar(b[10]) > scalar(floor) and dy(b) > 0, "takeoff")


def read(raw, mode, audit, *, check_clocks=False):
    lines = iter(raw.decode("ascii").splitlines())
    header = next(lines, "").split()
    require(len(header) == 9 and header[:3] == ["landing-window", "1", mode] and
            re.fullmatch("[0-9A-F]{16}", header[3]) and int(header[3], 16), "header")
    a, b, p, q, count = map(int, header[4:])
    kinds, up = (a, b), (p, q)
    require(0 <= min(kinds) and max(kinds) < 58 and 1 <= min(up) <= max(up) <= 9
            and 2 <= count <= 6, "route")
    start = None

    def event(phase, trial, k):
        fields = next(lines, "").split()
        require(len(fields) == 69 and fields[:4] == ["obs", str(phase), str(trial), str(k)] and
                fields[4].isdigit() and 0 < int(fields[4]) < 2**32 and
                all(re.fullmatch("[0-9A-F]{16}", x) for x in fields[5:9]) and
                all(re.fullmatch("[0-9A-F]{8}", x) for x in fields[9:]),
                f"missing observation or failed trial {trial} phase {phase} tick {k}")
        row = (int(fields[4]), *(int(x, 16) for x in fields[5:]))
        for seat in range(2):
            actor = body(row, seat)
            require(actor[0] == seat and actor[1] < (1 << 28) and actor[2] == kinds[seat] and
                    (start is None or actor[1] == body(start, seat)[1]), "seat or owner")
            require(all(math.isfinite(scalar(actor[i])) for i in (*range(5, 12), *range(14, 30))),
                    "nonfinite sample")
        require(body(row, 0)[1] != body(row, 1)[1], "duplicate owner")
        return row

    routes, seen = [], set()
    for j in range(count):
        spec = next(lines, "").split()
        require(len(spec) == 5 and spec[:2] == ["trial", str(j)], "trial order")
        side, hits = spec[2], tuple(map(int, spec[3:]))
        if j:
            require(side in SIDES and side not in seen and
                    all(up[s] < hits[s] <= LENGTH - 9 for s in range(2)), "invalid aerial")
        else:
            require(side == "plain" and hits == (LENGTH, LENGTH), "missing plain control")
        seen.add(side)
        neutral = event(0, j, -1)
        if start is None:
            start = neutral
        require(start == neutral and all(body(start, s)[3] == 0 and dy(body(start, s)) == 0
                                        for s in range(2)), "neutral checkpoint")
        trace = [event(0, j, k) for k in range(LENGTH)]
        if j:
            first = min(hits)
            require(trace[:first] == routes[0][2][:first], "changed approach before the first strike")
        routes.append((side, hits, trace))

    observed = {}
    for j in reversed(range(count)):
        side, hits, trace = routes[j]
        for s in range(2):
            floor = body(start, s)[10]
            hit = hits[s]
            base = [body(row, s) for row in trace]
            context = f"{mode} {side} P{s+1}"
            for k in range(up[s]+1):
                jump(base[k], k, up[s], floor)
            land = next((k for k in range(up[s]+1, LENGTH) if scalar(base[k][10]) <= scalar(floor)), None)
            # A ladder can intercept the attack before the fighter ever
            # gets back to the floor. Report the earliest unexpected state.
            end = LENGTH if land is None else land
            for k in range(up[s], min(hit, end)):
                require(base[k][3] == 11, f"{context} interrupted jump at tick {k}")
            if j:
                attack, landing, lag = reference(audit, kinds[s], side)
                for k in range(hit, end):
                    state, motion = base[k][3:5]
                    require((state, motion) == (52, attack),
                            f"{context} wrong aerial at tick {k}, status {state}, motion {motion}")
            require(land is not None and base[land][10] == floor and dy(base[land]) == 0 and
                    base[land][5] == 0, f"{context} invalid floor contact")
            if not j:
                require(base[land][3] in (22, 23) and next(lines, "") == f"plain {s} {land}", "plain landing")
                observed[side, s] = (base if check_clocks else base[:land + 1], land, 0)
                continue
            require(hit < land, f"{context} strike tick {hit} at or after contact {land}")
            rate = scalar(base[land][8])
            require(base[land][3:5] == (24, landing) and rate > 0,
                    f"{context} wrong landing motion at tick {land}")
            action = land + (lag if mode == "stock" else lag // 2)
            after = max(6, up[s])
            require(action + after < LENGTH, "probe exceeds trace")
            clock = previous = 0
            for k in range(land, action):
                probe = event(1+s, j, k)
                held = body(probe, s)
                require(held[3:5] == base[k][3:5] == (24, landing) and
                        held[5:9] == base[k][5:9] and
                        held[10] == base[k][10] == floor,
                        f"{context} premature action or departure at tick {k}")
                if check_clocks:
                    require(held[5:9] == (clock, previous, 0, base[land][8]),
                            f"{context} unrecognized landing clock at tick {k}")
                    require(probe[5:] == trace[k][5:], f"{context} rejected press changed actor at tick {k}")
                    # Round after every binary32 add, exactly as in the input filter.
                    previous, clock = clock, struct.unpack(">I", struct.pack(">f", scalar(clock)+rate))[0]
            accepted = []
            for n in range(after + 1):
                e = event(1+s, j, action+n)
                if check_clocks:
                    require(body(e, 1-s) == body(trace[action+n], 1-s),
                            f"{context} jump changed other actor at tick {action+n}")
                if n <= up[s]:
                    jump(body(e, s), n, up[s], floor)
                accepted.append(e)
            require(base[action][3] != 10, "unchanged prediction")
            for n in range(7):
                actual = event(3+s, j, action+n)
                if actual != accepted[n]:
                    field = first_difference(accepted[n], actual)
                    raise ValueError(f"{context} correction {n+1}/7 at tick {action+n} differs in {field}")
            require(next(lines, "") == f"window {j} {s} {land} {action}", "reported window")
            observed[side, s] = (base[:land + 1], land, action)
    require(next(lines, "") == f"done {count} {2*(count-1)} {14*(count-1)}" and
            next(lines, None) is None, "incomplete run")
    return (header[3:], [(side, hits) for side, hits, _ in routes]), observed


def paired(stock, auto, audit, *, check_clocks=False):
    control, a = read(stock, "stock", audit, check_clocks=check_clocks)
    candidate, b = read(auto, "auto", audit, check_clocks=check_clocks)
    require(control == candidate, "different script, fighters, startup or attack ticks")
    results = []
    for key, (old, land, at) in a.items():
        new, new_land, new_at = b[key]
        side, s = key
        require(land == new_land and old[:-1] == new[:-1] and
                old[-1][9:12] == new[-1][9:12], "different approach or contact")
        if side == "plain":
            require(old == new, "changed plain hop")
            continue
        require(new_at < at and scalar(new[-1][8]) > scalar(old[-1][8]), "landing unaltered")
        results.append(f"{side} P{s+1} contact {land} immediate X {at}->{new_at} lag {at-land}->{new_at-land}")
    return results, a, b


def compare(stock, auto, audit):
    return paired(stock, auto, audit)[0]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("moves", "stock", "auto"):
        parser.add_argument(name, type=Path)
    args = parser.parse_args()
    try:
        stock, auto = args.stock.read_bytes(), args.auto.read_bytes()
        results = compare(stock, auto, json.loads(args.moves.read_bytes()))
    except (ValueError, OSError, KeyError, TypeError) as error:
        parser.error(str(error))
    print("stock", hashlib.sha256(stock).hexdigest())
    print("auto", hashlib.sha256(auto).hexdigest())
    print(*results, sep="\n")
    print(f"Compared {len(results)} seat windows, {14*len(results)} corrected steps across both runs.")


if __name__ == "__main__":
    main()
