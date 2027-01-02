"""Identify directly named special motions in one reviewed roster_match capture.

Supply the matching local base, update and attribute reference, the pad
recording, and the previously recorded SHA-256 of the captured log. A row
is selected only by the observed actor. This does not pick a row by hash,
prove posture, prove script execution or add to the unique-script count.
Only counts go to stdout. No title launch or write.

    python tools/special_routes.py --game BASE --update UPDATE --reference ZSS_FINISH
        --actors PLAYER_ONE PLAYER_TWO --seat 2 --pads PRIVATE_RECORDING
        --capture PRIVATE_LOG --sha256 REVIEWED_LOG_DIGEST

Use plain roster_match output without the optional timing batch. Only
runs with every non-idle prediction changed are eligible. The reported
script count means the selected key has a body game entry.
"""
# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
from collections import Counter
from hashlib import sha256
import json
from pathlib import Path
import re
import struct
import sys
import zlib

import hero_moves
import hero_specials as special
from hero_specials import crc, need, roster

sys.path.insert(0, str(roster.ROOT / "tests/rollback"))
from review_seats import script_id  # noqa: E402

TRIALS = ("idle tap1 hold2 hold3 hold4 hold5 hold6 hold7 hold8 hold9 hold walk dash flick retreat "
          "crouch guard grab jab up side down neutralB upB sideB downB double air nair fair uair bair dair "
          "aerial_guard roll spot second_jab dash_attack reverse stick_up stick_down early_dash_attack").split()
DIRECTION = {22: "n", 23: "hi", 24: "s", 25: "lw"}


def read_capture(blob, digest, script, kinds):
    """The two standard untimed rosters (older 39 or current 42 trials)."""
    need(sha256(blob).hexdigest() == digest and re.fullmatch("[0-9A-F]{16}", script) and int(script, 16),
         "capture identity")
    need(len(kinds) == 2 and all(type(k) is int and 0 <= k < 58 for k in kinds), "fighter identities")
    lines = iter(blob.decode("ascii").splitlines())
    header = next(lines, "").split()
    need(len(header) == 5 and header[:2] == ["route", script] and header[2] in ("stock", "movement", "dash", "squat")
         and header[3:] == list(map(str, kinds)), "recording or roster mismatch")
    count = 39 if header[2] == "squat" else 42
    rows = {}
    owners = None
    for trial in range(count):
        need(next(lines, "") == f"trial {trial} {TRIALS[trial]}", "trial order")
        for tick in range(-1, 18):
            fields = next(lines, "").split()
            need(len(fields) == 69 and fields[:4] == ["obs", "0", str(trial), str(tick)]
                 and fields[4].isdigit() and 0 < int(fields[4]) < 2**32
                 and all(re.fullmatch("[0-9A-F]{16}", x) for x in fields[5:9])
                 and all(re.fullmatch("[0-9A-F]{8}", x) for x in fields[9:]), "sample format")
            record = fields[4:]
            rows[trial, tick] = record
            need(tick != -1 or record == rows[0, -1], "checkpoint changed")
            if owners is None:
                owners = (record[6], record[36])
                need(owners[0] != owners[1], "shared actor")
            for seat, kind in enumerate(kinds):
                start = 5 + 30*seat
                body = record[start:start+30]
                need(body[:3] == [f"{seat:08X}", owners[seat], f"{kind:08X}"], "owner changed")
                need(all((int(body[k], 16) & 0x7f800000) != 0x7f800000 for k in (*range(5, 12), *range(14, 30))),
                     "nonfinite actor sample")
    for trial in reversed(range(count)):
        first = 7 if 26 <= trial <= 33 or trial in (39, 40) else 0
        for tick in range(first, first+7):
            need(next(lines, "").split() == ["obs", "2", str(trial), str(tick), *rows[trial, tick]], "replay mismatch")
    need(next(lines, "") == f"done {count} 18 {count*7} {count-1}" and next(lines, None) is None, "incomplete run")
    return rows


def selected(rows, seat, ids, families, scripted):
    """Return (trial, tick, family, label, row, same-key rows, script present).

    Like hero_specials.inventory, only direct stock labels are eligible.
    The 7 corrected ticks narrow what we can attribute to these branches.
    Preserve both motion-only and repeated keys as distinct observations.
    """
    need(type(seat) is int and seat in (0, 1), "invalid seat")
    names = {}
    for family, entries in families.items():
        need(family in {base+d for base in ("special", "specialair") for d in special.DIRS.values()}, "family")
        for label, state in entries.items():
            need(label.startswith("specialair") == family.startswith("specialair")
                 and re.fullmatch(family + "[a-z0-9]*", label), "noncanonical label")
            key = crc(label)
            need(key not in names, "alias")
            matches = tuple(i for i, token in enumerate(ids) if token == key)
            status = (("script_without_motion" if key in scripted else "no_motion") if not matches else
                      "duplicate_motion" if len(matches) > 1 else "linked" if key in scripted else "no_body_script")
            need(state == status, "label evidence mismatch")
            names[key] = family, label, matches

    def selector(trial, tick):
        offset = 8 + 30*seat
        status, index = (int(x, 16) for x in rows[trial, tick][offset:offset+2])
        need(index < len(ids), "row outside table")
        return status, index

    found = []
    for trial, direction in DIRECTION.items():
        for tick in range(7):
            status, index = selector(trial, tick)
            need(selector(0, tick) == (0, 0), "idle control")
            key = ids[index]
            if not status or not index or key not in names:
                continue
            family, label, matches = names[key]
            if family in ("special"+direction, "specialair"+direction):
                found.append((trial, tick, family, label, index, matches, key in scripted))
    return found


def local(args):
    bindings = hero_moves.bindings
    dump = roster.Dump(args.game, args.update)

    def read(path):
        _, stored, size, _ = dump.files[path]
        need(0 < stored <= 24 << 20 and 0 < size <= 24 << 20, "resource size")
        return dump.read(path)

    ref = json.loads(bindings.read(args.reference / "reports/source-zss-attributes.json", 1 << 20),
                     object_pairs_hook=bindings.unique)
    attrs = hero_moves.landing_rows(read("param/fighter/fighter_param.bin"), ref)
    kinds = [attrs[roster.outfits.NAMES[a]][0] for a in args.actors]
    script = bindings.read(args.pads, 1 << 20).decode("ascii").splitlines()
    need(script and script[0] == "s4 input script 1", "recording header")
    rows = read_capture(bindings.read(args.capture, 1 << 20), args.sha256, script_id(script), kinds)
    actor = args.actors[args.seat-1]
    root = f"fighter/{actor}/"
    body = root + "script/animcmd/body/"
    table = read(body + "motion.mtable")
    need(roster.aligned_params(read(f"param/fighter/fighter_param_vl_{actor}.bin"), table), "motion layout")
    ids = [k for k, in struct.iter_unpack(">I", table)]
    commands = special.scripts(read(body + "game.bin"))
    names = special.animation_names(read(root + "motion/body/main.pac"))
    families, _, _ = special.inventory(actor, names, ids, commands)
    result = selected(rows, args.seat-1, ids, families, commands)
    selection = {(f, label, row, len(matches) > 1, has_body) for _, _, f, label, row, matches, has_body in result}
    counts = Counter(("repeated" if repeat else "unique") + ("_script" if body else "_motion_only")
                     for _, _, _, repeat, body in selection)
    return dict(selected_rows=counts, matched_ticks=len(result), corrected_rows=len(rows)//19*7, gameplay_accepted=False)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("game", "update", "reference", "capture", "pads"):
        parser.add_argument("--"+arg, type=Path, required=True)
    parser.add_argument("--sha256", required=True)
    parser.add_argument("--actors", nargs=2, choices=sorted(roster.outfits.NAMES), required=True)
    parser.add_argument("--seat", type=int, choices=(1, 2), required=True)
    try:
        print(json.dumps(local(parser.parse_args(argv)), sort_keys=True))
    except (ValueError, KeyError, TypeError, IndexError, OSError, zlib.error, struct.error):
        print("Invalid input or inconsistent motion evidence.", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
