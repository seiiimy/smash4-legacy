"""Read-only ground action source audit, aggregate stdout only.

python -B tools/hero_ground.py --game BASE --update UPDATE [--reference ZSS_FINISH] [--report private/ground.json]
Add --horizontal to check default side tilts and smashes separately from
the original ground totals. Suffixed labels never fill a missing default.
A split-name candidate has a body key and a separate clip name. The two
are not a verified link. This check does not establish input dispatch.
Checks exact labels only. A gap may be a variant, article or shared action.
Positive field 2 and a bounded script do not establish in-game timing.
Optional reference verifies the linear decoder against twelve local body scripts.
Only the private report lists actors, one-based throw application command
ticks, and half-open, one-based hitbox intervals. Neither implies a connection.
Compare recorded event ticks to OMO sample counts as a structural cross-check.
No assumption that a clip length or a zero field gives the first actionable tick.
SPDX-License-Identifier: GPL-3.0-or-later
"""
import argparse
from collections import Counter
import json
import math
from pathlib import Path
import re
import struct
import zlib

import hero_moves as moves

# Use the full animation namespace. Do not infer e.g. attacks3 from attacks3s.
GROUPS = {
    "c00": ("attack11", "attackdash"),
    "c02": ("attackhi3", "attacklw3"),
    "c04": ("attackhi4", "attacklw4"),
    "e00": ("catch", "catchdash", "catchturn", "catchattack"),
    "e01": ("throwf", "throwb", "throwhi", "throwlw"),
    "f03": ("downattacku",),
    "f04": ("downattackd",),
    "g02": ("cliffattackquick",),
    "g03": ("slipattack",),
}
ACTIONS = {label: group for group, labels in GROUPS.items() for label in labels}
DASH_PAIR = ("attackdash", "attackhi4")
# Separately count other exact actor-specific labels. Never substitute a rapid
# jab for a first jab or collapse distinct weak and strong attacks.
VARIANTS = {
    "metaknight": {"attack100": "c00"},
    "ryu": {"attack11s": "c00", "attack11w": "c00", "attackhi3s": "c02",
            "attackhi3w": "c02", "attacklw3s": "c02", "attacklw3w": "c02"},
    "rockman": {"attacks3fast": "c02", "attacks3middle": "c02", "attacks3slow": "c02"},
}


def action(actor, label, group, ids, params, names, commands):
    key = zlib.crc32(label.encode("ascii"))
    if ids.count(key) != 1:
        return "ambiguous_motion" if key in ids else "no_exact_motion"
    expected = f"fit{actor}bodymain{group}{label}.omo".encode("ascii")
    if names.get(expected) != [True]:
        return "unresolved_animation"
    if key not in commands:
        return "no_body_script"
    # probe also looks for aerial-only flags. Here only its boundary checks apply.
    moves.probe(commands[key])
    index = ids.index(key)
    field, = struct.unpack_from("b", params, 14 + 12*index + 4)
    return "positive_field_2" if field > 0 else "review_field_2"


# Command widths in 32-bit words, including the opcode. No scanning inside
# operands. Unknown commands, subroutines, loops and frame-rate changes stop
# the entire probe. Only simultaneous presence of any hitbox is considered.
ABS, WAIT, CLEAR = 0x42ACFE7D, 0x4B7B6E51, 0x9245E1A8
HITS = {0xB738EABD: ("Hitbox", 25), 0x14FCC7E4: ("Special_Hitbox", 42),
        0x2988D50F: ("Extended_Hitbox", 28), 0x7075DC5A: ("Extended_Special_Hitbox", 44)}
SPECIFY, APPLY, REVERSE = 0xDF057B20, 0xD8DF1DCC, moves.REVERSE
MODEL = 0x96114CFC  # existing model changer in hero_moves.LINEAR
NODE = 0xAC811479  # Attack reference node. Do not infer contact geometry from its two operands.
# These commands change bone collision or hitbox weighting, never the
# interval clock. Only their boundaries are relevant to this inventory.
BODY_FLAGS = {op: (moves.aerial_body.COMMANDS[op][0], moves.aerial_body.WIDTHS[op])
              for op in (0xF13BFE8D, 0xCEDC237E, 0x853CD75E)}
OPS = {**HITS, **BODY_FLAGS, SPECIFY: ("Throw_Specifier", 18), APPLY: ("Throw_Applier", 6),
       REVERSE: ("Reverse_Direction", moves.LINEAR[REVERSE]),
       ABS: ("Asynchronous_Timer", 2), WAIT: ("Synchronous_Timer", 2),
       MODEL: ("Model_Changer", moves.LINEAR[MODEL]),
       NODE: ("ATK_REFERENCE_NODE", moves.LINEAR[NODE]),
       moves.SET[0]: ("Bit_Variable_Set", 2), CLEAR: ("Remove_All_Hitboxes", 1),
       moves.DELETE_HITBOX: ("Delete_Hitbox", moves.LINEAR[moves.DELETE_HITBOX]),
       moves.END: ("Script_End", 1)}
ANCHORS = ("Attack11", "AttackDash", "AttackLw3", "AttackLw4", "CatchAttack",
           "DownAttackU", "DownAttackD", "CliffAttackQuick", "SlipAttack", "ThrowB", "ThrowHi", "ThrowLw")


def linear(data, *, terminal_momentum=None, selective=False, variable_clear=False):
    """Return intervals, names and throw application ticks for a complete linear body."""
    pos, tick, active = 0, 1, None
    intervals, names, applications = [], [], []
    slots = set()
    multipart = deleted = False
    while pos + 4 <= len(data):
        op, = struct.unpack_from(">I", data, pos)
        # Optional, independently labeled trailer for the directional throws.
        # Never allow momentum before an application or between timers.
        if op == terminal_momentum:
            if (op in OPS or moves.LINEAR.get(op) != 4 or not names
                    or names[-1] != "Throw_Applier" or pos+20 != len(data)):
                return None
            names.append("Add/Set_Momentum")
            pos += 16
            continue
        if variable_clear and op == moves.CLEAR[0]:
            # Only the separate variant audit opts in. The independent
            # down-air command reference in verify_node anchors this width.
            if moves.LINEAR.get(op) != 2 or pos+8 > len(data):
                return None
            names.append("Bit_Variable_Clear")
            pos += 8
            continue
        if op not in OPS:
            return None
        name, size = OPS[op]
        if pos + 4*size > len(data):
            return None
        names.append(name)
        if op in (ABS, WAIT):
            value, = struct.unpack_from(">f", data, pos+4)
            if not value.is_integer() or not 1 <= value <= 1024 or (op == WAIT and tick == 1):
                return None
            nxt = int(value) + (tick if op == WAIT else 0)
            if not tick <= nxt <= 1024:
                return None
            tick = nxt
        elif op == APPLY:
            if "Throw_Specifier" not in names or applications:
                return None
            applications.append(tick)
        elif op in HITS:
            slot, part = struct.unpack_from(">II", data, pos+4)
            slots.add(slot)
            multipart |= part != 0
            if active is None:
                active = tick
        elif op == moves.DELETE_HITBOX:
            # Only extend an existing interval while another declared ID
            # survives. A replacement reuses a slot. Never assume compaction,
            # part selection, or a deletion that terminates the interval.
            # Per-ID geometry consumers must explicitly handle the event.
            if not selective:
                return None
            slot, = struct.unpack_from(">I", data, pos+4)
            if active is None or slot not in slots or len(slots) < 2 or multipart:
                return None
            slots.remove(slot)
            deleted = True
        elif op == CLEAR:
            if active is None or tick <= active:
                return None
            slots.clear()
            intervals.append((active, tick))
            active = None
        elif op == moves.END:
            if pos+4 != len(data) or active is not None or not (intervals or applications):
                return None
            if deleted and multipart:
                return None
            return intervals, names, applications
        pos += 4*size
    return None


def verify_anchor(label, motion, ids, params, data, reports):
    key = zlib.crc32(label.lower().encode("ascii"))
    index = ids.index(key)
    fields = list(struct.unpack("6b", params[14+12*index:26+12*index:2]))
    moves.need(motion["name"] == label and motion["owner"] == "body" and motion["hash_decimal"] == key
               and motion["motion_table_index"] == index and motion["raw_action_values"] == fields,
               "reference action mismatch")
    decoded = linear(data)
    moves.need(decoded is not None, "unsupported reference script")
    windows, commands, applications = decoded
    ab = moves.bindings
    rows = [r for r in reports[ab.COMMANDS] if r["file"] == ab.BODY+"/game.bin" and r["hash"] == key]
    moves.need(len(rows) == 1 and [c.split("(")[0] for c in rows[0]["commands"]] == commands,
               "reference commands differ")
    pos = 0
    for command in rows[0]["commands"]:
        op, = struct.unpack_from(">I", data, pos)
        name, width = OPS[op]
        if op in (ABS, WAIT):
            value, = struct.unpack_from(">f", data, pos+4)
            moves.need(command == f"{name}(Frames={int(value)})", "different reference timer")
        if op in HITS or op in (SPECIFY, APPLY):
            moves.need(len(command.split(",")) == width-1, "different command width")
        pos += width*4
    variant = motion["variants"]["default"]
    ticks = variant["ticks"]
    # linear() requires at least one window or application. A throw may
    # have no collateral hitbox, or its application may follow the clear.
    required_tick = max([end for _, end in windows] + applications)
    moves.need(set(motion["variants"]) == {"default"} and not variant["conditions"]
               and not variant["anomalies"] and variant["uses_frame_speed_change"] is False
               and variant["hitbox_timing_same_in_other_clock_modes"] == {"exact": True, "f32acc": True}
               and len(ticks) >= required_tick and len(ticks) == variant["tick_count"]
               and all(t["t"] == i and type(t["hitboxes"]) is list for i, t in enumerate(ticks, 1))
               and [t["t"] for t in ticks if t["hitboxes"]] == [i for a, b in windows for i in range(a, b)],
               "reference active ticks differ")
    if label.startswith("Throw"):
        observed = [t["t"] for t in ticks for e in t["events"]
                    if e["script"] == "game" and e["cmd"] == "Throw_Applier"]
        moves.need(len(applications) == 1 and applications == observed, "different throw timing")
    else:
        moves.need(not applications, "unexpected throw")


def verify_model_endings(data, rows):
    """Bind the shared opcode and both operands to labeled terminal commands.

    The terminator fixes the end offset. Never scan an unknown prefix for
    opcode-shaped operands or infer any gameplay effect from the model change.
    """
    scripts = moves.scripts(data)
    moves.need(len(rows) == len(scripts) and {r["hash"] for r in rows} == scripts.keys(),
               "different model reference directory")
    matched = 0
    for row in rows:
        commands = row["commands"]
        if len(commands) < 2 or commands[-2].split("(")[0] != "Model_Changer":
            continue
        match = re.fullmatch(r"Model_Changer\(ChangerID=(0x[0-9a-fA-F]{1,8}), "
                             r"ChangerState=(0x[0-9a-fA-F]{1,8})\)", commands[-2])
        moves.need(match and commands[-1] == "Script_End()", "different model reference command")
        script = scripts[row["hash"]]
        expected = struct.pack(">4I", MODEL, *(int(x, 16) for x in match.groups()), moves.END)
        moves.need(script.endswith(expected) and len(expected) == 4*(OPS[MODEL][1]+1),
                   "different model reference operands")
        matched += 1
    moves.need(matched, "no terminal model change")
    return matched


def verify_model_channels(dump, folder, reports):
    ab = moves.bindings
    # Check independent expression and weapon directories. Neither supplies
    # a missing fighter body action or counts as another ground motion.
    for path in (ab.BODY+"/expression.bin", ab.BODY.rsplit("/", 1)[0]+"/weapon/whip/game.bin"):
        data = ab.read(folder/"references/source-contracts-update"/path)
        moves.need(dump.read(path.removeprefix("data/")) == data, "different model reference revision")
        verify_model_endings(data, [r for r in reports[ab.COMMANDS] if r["file"] == path])


def verify_node(data, labels, motion):
    """Bind the node width to the complete ZSS down-air export and its first active tick."""
    # These extra commands delimit this particular reference only. They do
    # not become supported operations in the ground event decoder.
    known = {op: OPS[op] for op in (*HITS, NODE, ABS, CLEAR, moves.SET[0], moves.END)}
    known.update({moves.CLEAR[0]: ("Bit_Variable_Clear", 2),
             0x26E9C6BE: ("Add/Set_Momentum2", 5), 0x6D8D18B7: ("Disallow_Certain_Movements", 2),
             0x3D155C42: ("Enable_Certain_Movements", 2)})
    key = zlib.crc32(b"attackairlw")
    moves.need(motion["name"] == "AttackAirLw" and motion["owner"] == "body"
               and motion["hash_decimal"] == key and set(motion["variants"]) == {"default"},
               "wrong reference node motion")
    pos, timer, node = 0, 1, None
    for i, label in enumerate(labels):
        moves.need(pos+4 <= len(data), "short attack node reference")
        op, = struct.unpack_from(">I", data, pos)
        moves.need(op in known, "unsupported attack node reference")
        name, width = known[op]
        words = 1 if label.endswith("()") else 2 + label.count(",")
        moves.need(pos+4*width <= len(data) and label.startswith(name+"(") and label.endswith(")") and words == width
                   and (op == moves.END) == (i == len(labels)-1), "wrong reference node boundary")
        if op == ABS:
            tick, = struct.unpack_from(">f", data, pos+4)
            moves.need(tick.is_integer() and timer <= tick <= 1024
                       and label == f"Asynchronous_Timer(Frames={int(tick)})", "different node timer")
            timer = int(tick)
        if op == NODE:
            moves.need(pos+16 <= len(data), "short attack node or missing following command")
            a, b, after = struct.unpack_from(">III", data, pos+4)
            moves.need(node is None and after in HITS
                       and label == f"ATK_REFERENCE_NODE(Unknown=0x{a:X}, Unknown=0x{b:X})",
                       "different attack node operands")
            node = i, timer
        pos += 4*width
    moves.need(node and pos == len(data), "missing or truncated reference node")
    index, tick = node
    variant = motion["variants"]["default"]
    ticks = variant["ticks"]
    moves.need(not variant["conditions"] and not variant["anomalies"]
               and variant["uses_frame_speed_change"] is False
               and variant["hitbox_timing_same_in_other_clock_modes"] == {"exact": True, "f32acc": True}
               and len(ticks) >= tick and all(t["t"] == i for i, t in enumerate(ticks, 1))
               and ticks[tick-1]["hitboxes"]
               and not any(t["hitboxes"] for t in ticks[:tick-1]), "different first active tick")
    events = [e for e in ticks[tick-1]["events"] if e["script"] == "game"]
    for n in (index, index+1):
        matched = [e for e in events if e["src"]["index"] == n]
        moves.need(len(matched) == 1 and matched[0]["t"] == tick and matched[0]["raw"] == labels[n]
                   and int(matched[0]["src"]["hash"], 16) == key, "different node or hitbox event")


def verify_reference(dump, folder, binary, game, params, ids, commands, status):
    ab = moves.bindings
    digest = ab.inspect(dump.patch, folder).table_digest
    source = folder/"references/source-contracts-update"/ab.BODY
    moves.need(moves.sha256(binary).hexdigest() == digest and game == ab.read(source/"game.bin"),
               "different body revision")
    reports = ab.load_reports(folder/"reports")
    moves.aerial_body.verify(commands, reports[ab.COMMANDS], ab.BODY+"/game.bin", moves.LINEAR)
    moves.verify_delete_reference(commands, reports[ab.COMMANDS])
    verify_model_channels(dump, folder, reports)
    ticks = json.loads(ab.read(folder/"reports/source-ticks.json", 12 << 20), object_pairs_hook=ab.unique)
    key = zlib.crc32(b"attackairlw")
    rows = [r for r in reports[ab.COMMANDS] if r["file"] == ab.BODY+"/game.bin" and r["hash"] == key]
    moves.need(len(rows) == 1, "missing or duplicate attack node reference")
    verify_node(commands[key], rows[0]["commands"], ticks["motions"]["AttackAirLw"])
    for label in ANCHORS:
        name = label.lower()
        moves.need(status[name] in ("positive_field_2", "review_field_2"), "unlinked anchor")
        verify_anchor(label, ticks["motions"][label], ids, params,
                      commands[zlib.crc32(name.encode("ascii"))], reports)


def pikmin_articles(read, status):
    """Independent weapon evidence only. Never identify a weapon as a fighter body."""
    base = "fighter/pikmin/"
    anim = moves.animation_names(read(base+"motion/y/main.pac"))
    script = base+"script/animcmd/weapon/"
    motion = read(script+"pikmin/motion.mtable")
    ids = [value for value, in struct.iter_unpack(">I", motion)]
    groups = ("pikmin", "blue", "red", "white", "violet", "yellow")
    commands = [moves.scripts(read(script+group+"/game.bin")) for group in groups]
    found = []
    for label in ("catchattack", "throwf", "throwhi", "throwlw"):
        key = zlib.crc32(label.encode("ascii"))
        name = f"fitpikminymain{ACTIONS[label]}{label}.omo".encode("ascii")
        if (status[label] == "no_body_script" and ids.count(key) == 1 and anim.get(name) == [True]
                and all(key in directory for directory in commands)):
            for directory in commands:
                moves.probe(directory[key])
            found.append(label)
    return found


def duplicate_jab(ids, params, names, commands):
    # Same six parameter fields on both records would still not identify which
    # motion the game requests. Never choose the first CRC match.
    key = zlib.crc32(b"attack11")
    rows = [params[14+12*i:26+12*i:2] for i, value in enumerate(ids) if value == key]
    if (len(rows) != 2 or len(rows[0]) != 6 or rows[0] != rows[1] or key not in commands
            or names.get(b"fitrockmanbodymainc00attack11.omo") != [True]):
        return False
    moves.probe(commands[key])
    return True


def momentum_prefix(data, rows):
    """Identify a single existing four-word operation from a matching labeled body."""
    scripts = moves.scripts(data)
    candidates = [r for r in rows if r["commands"][0].startswith("Add/Set_Momentum(")]
    moves.need(len(candidates) == 1, "missing or ambiguous momentum reference")
    row = candidates[0]
    moves.need(sum(r["hash"] == row["hash"] for r in rows) == 1, "duplicate momentum script")
    script = scripts[row["hash"]]
    moves.need(len(script) >= 24 and len(row["commands"]) >= 2, "short momentum reference")
    op, = struct.unpack_from(">I", script)
    match = re.fullmatch(r"Add/Set_Momentum\(Horizontal=([^,]+), Vertical=([^,]+), Mode=([^)]+)\)",
                         row["commands"][0])
    moves.need(match and moves.LINEAR.get(op) == 4 and op not in OPS, "different momentum opcode")
    x, y, mode = float(match[1]), float(match[2]), int(match[3], 0)
    timer, value = struct.unpack_from(">If", script, 16)
    moves.need(math.isfinite(x) and math.isfinite(y) and 0 <= mode < 1 << 32
               and struct.pack(">ffI", x, y, mode) == script[4:16]
               and timer == ABS and value.is_integer() and 1 <= value <= 1024
               and row["commands"][1] == f"Asynchronous_Timer(Frames={int(value)})",
               "different momentum operands or boundary")
    return op


def directional_throws(ids, params, names, commands, cues, momentum):
    """Separate body evidence only. No inference about which throw is dispatched."""
    entry = commands.get(zlib.crc32(b"throwf"), b"")
    moves.need(len(entry) == 4*(OPS[SPECIFY][1]+1) and entry.startswith(struct.pack(">I", SPECIFY))
               and entry.endswith(struct.pack(">I", moves.END)), "different forward throw entry")
    moves.need(set(cues) == {"effect", "sound", "expression"}, "missing throw channels")
    events = {}
    for label in ("throwf", "throwff", "throwfb", "throwfhi", "throwflw"):
        result = action("donkey", label, "e01", ids, params, names, commands)
        moves.need(result in ("positive_field_2", "review_field_2"), "unlinked throw motion")
        key = zlib.crc32(label.encode("ascii"))
        for channel in cues.values():
            moves.need(key in channel, "missing throw cue")
            moves.probe(channel[key])
        if label != "throwf":
            decoded = linear(commands[key], terminal_momentum=momentum)
            moves.need(decoded and len(decoded[2]) == 1, "unsupported directional throw")
            events[label] = decoded[2][0]
    return events


def clip_summary(evidence):
    """Compare straight-line event magnitudes to clip sizes, without equating clocks."""
    counts = Counter(dict(linked=0, with_event=0, beyond_clip=0, zero=0, negative=0,
                          zero_with_event=0, zero_pummels=0, zero_pummels_with_event=0))
    for actor, row in evidence.items():
        fields, clips = row["field_2"], row["clip_frames"]
        windows, throws = row["intervals"], row["throw_applications"]
        # This entry only selects a directional script. Never attribute a
        # branch's application to the entry, even if the tick would fit.
        if actor == "donkey" and row["status"].get("throwf") == "review_field_2":
            branches = row.get("directional_throws")
            moves.need(isinstance(branches, dict)
                       and set(branches) == {"throwff", "throwfb", "throwfhi", "throwflw"}
                       and all(type(n) is int and 1 <= n <= 1024 for n in branches.values())
                       and "throwf" not in throws and "throwf" not in windows,
                       "inconsistent directional throw evidence")
        else:
            moves.need("directional_throws" not in row, "unexpected directional throws")
        linked = {k for k, v in row["status"].items() if v in ("positive_field_2", "review_field_2")}
        moves.need(fields.keys() == clips.keys() == linked and windows.keys() <= linked
                   and throws.keys() <= (linked & set(GROUPS["e01"])), "unlinked clip or event")
        for label, frames in clips.items():
            field = fields[label]
            moves.need(type(frames) is int and 1 <= frames <= 65535 and type(field) is int
                       and -128 <= field <= 127 and (field > 0) == (row["status"][label] == "positive_field_2"),
                       "invalid clip length or field")
            end = 0
            if label in windows:
                spans = windows[label]
                moves.need(isinstance(spans, list) and spans, "empty hitbox evidence")
                for span in spans:
                    moves.need(isinstance(span, (tuple, list)) and len(span) == 2
                               and all(type(n) is int for n in span)
                               and max(1, end) <= span[0] < span[1] <= 1024, "invalid hitbox ticks")
                    end = span[1]
            if label in throws:
                ticks = throws[label]
                moves.need(isinstance(ticks, list) and len(ticks) == 1 and type(ticks[0]) is int
                           and 1 <= ticks[0] <= 1024, "invalid throw tick")
                end = max(end, ticks[0])
            counts["linked"] += 1
            counts["with_event"] += end > 0
            counts["beyond_clip"] += end > frames
            counts["negative"] += field < 0
            if field == 0:
                counts["zero"] += 1
                counts["zero_with_event"] += end > 0
                if label == "catchattack":
                    counts["zero_pummels"] += 1
                    counts["zero_pummels_with_event"] += end > 0
    return dict(counts)


# Separate from ACTIONS so existing 18-action reports stay comparable.
# A matching label is not evidence that an input selects it. In particular,
# never truncate an angle, strength, speed or sequence suffix to get a match.
HORIZONTAL = {"attacks3": "c01", "attacks4": "c03"}
HORIZONTAL_STATES = {"no_exact_motion", "ambiguous_motion", "missing_animation",
                     "ambiguous_animation", "wrong_group", "invalid_animation",
                     "unchecked_animation", "no_body_script", "invalid_body_script", "source_link"}


def split_shape(stem, default, variants):
    # A separate straight clip can share a stem with a body key. Don't
    # interpret the suffix as straight when strength labels also exist.
    return (default == "missing_animation" and variants.get(stem+"s") == "no_exact_motion"
            and not any(stem+s in variants for s in ("w", "ss", "sw")))


def horizontal_sources(actor, ids, names, commands):
    """Keep default and suffixed labels independent, including absent defaults."""
    pattern = re.compile(rb"fit" + re.escape(actor.encode("ascii")) +
                         rb"bodymain([a-z][0-9]{2})([a-z0-9_]+)\.omo")
    clips = {}
    labels = set()
    for path, headers in names.items():
        match = pattern.fullmatch(path)
        if match:
            group, label = (v.decode("ascii") for v in match.groups())
            labels.add(label)
            key = zlib.crc32(label.encode("ascii"))
            clips.setdefault(key, []).extend((label, group, ok) for ok in headers)
    counts = Counter(ids)

    def status(label, group):
        key = zlib.crc32(label.encode("ascii"))
        if not counts[key]:
            return "no_exact_motion"
        if counts[key] != 1:
            return "ambiguous_motion"
        found = clips.get(key, [])
        if not found:
            return "missing_animation"
        if len(found) != 1 or found[0][0] != label:
            return "ambiguous_animation"
        if found[0][1] != group:
            return "wrong_group"
        if found[0][2] is None:  # Directory-only inventories lack clip headers.
            return "unchecked_animation"
        if found[0][2] is not True:
            return "invalid_animation"
        if key not in commands:
            return "no_body_script"
        try:
            moves.signature(commands[key])  # Script boundaries only.
        except ValueError:
            return "invalid_body_script"
        return "source_link"

    result = {}
    for stem, group in HORIZONTAL.items():
        variants = {n for n in labels if n.startswith(stem) and n != stem}
        # Also retain unresolved suffix keys even if the clip is absent.
        for suffix in ("w", "s", "ss", "sw"):
            key = zlib.crc32((stem + suffix).encode("ascii"))
            if key in commands or key in counts:
                variants.add(stem + suffix)
        row = dict(default=status(stem, group),
                   variants={n: status(n, group) for n in sorted(variants)})
        result[stem] = row
        if not split_shape(stem, row["default"], row["variants"]):
            continue
        body = zlib.crc32(stem.encode("ascii"))
        name = stem + "s"
        key = zlib.crc32(name.encode("ascii"))
        # Keep both original outcomes. A second script, colliding label,
        # bad header or an unexpected group makes the pairing ambiguous.
        found = clips.get(key, [])
        if (body not in commands or key in commands or len(found) != 1
                or found[0][:2] != (name, group)):
            continue
        try:
            moves.signature(commands[body])
        except ValueError:
            continue
        if found[0][2] is True:
            row["split_candidate"] = "checked_header"
        elif found[0][2] is None:
            row["split_candidate"] = "directory_only"
    return result


def horizontal_summary(evidence):
    totals = {stem: dict(default=Counter(), variants=Counter()) for stem in HORIZONTAL}
    candidates = {stem: Counter() for stem in HORIZONTAL}
    for row in evidence.values():
        items = row.get("horizontal")
        moves.need(isinstance(items, dict) and items.keys() == HORIZONTAL.keys(), "horizontal scope")
        for stem, item in items.items():
            moves.need(isinstance(item, dict) and
                       item.keys() - {"split_candidate"} == {"default", "variants"}
                       and item["default"] in HORIZONTAL_STATES and isinstance(item["variants"], dict),
                       "bad horizontal record")
            if "split_candidate" in item:
                value = item["split_candidate"]
                moves.need(value in ("directory_only", "checked_header") and
                           split_shape(stem, item["default"], item["variants"]), "bad split candidate")
                candidates[stem][value] += 1
            totals[stem]["default"][item["default"]] += 1
            for name, state in item["variants"].items():
                moves.need(re.fullmatch(stem + "[a-z0-9_]+", name) and state in HORIZONTAL_STATES,
                           "bad horizontal variant")
                totals[stem]["variants"][state] += 1
    return dict(fighters=len(evidence), default_probes=len(evidence)*len(HORIZONTAL),
                actions=totals, split_candidates=candidates, dispatch_verified=False,
                gameplay_accepted=False)


def fighter(dump, actor, evidence=None, reference=None, *, horizontal=False):
    def read(path):
        _, stored, size, _ = dump.files[path]
        moves.need(0 < stored <= 24 << 20 and 0 < size <= 24 << 20, "bad resource length")
        return dump.read(path)

    body = f"fighter/{actor}/script/animcmd/body/"
    binary = read(body + "motion.mtable")
    params = read(f"param/fighter/fighter_param_vl_{actor}.bin")
    moves.need(moves.roster.aligned_params(params, binary), "unaligned parameters")
    ids = [value for value, in struct.iter_unpack(">I", binary)]
    frames = {} if evidence is not None and reference is not None else None
    names = moves.animation_names(read(f"fighter/{actor}/motion/body/main.pac"), frame_counts=frames)
    game = read(body + "game.bin")
    commands = moves.scripts(game)

    def check(labels):
        return {label: action(actor, label, group, ids, params, names, commands)
                for label, group in labels.items()}

    status, variants = check(ACTIONS), check(VARIANTS.get(actor, {}))
    if reference is not None and actor == moves.bindings.ACTOR:
        verify_reference(dump, reference, binary, game, params, ids, commands, status)
    if evidence is not None:
        windows, throws, other = {}, {}, {}
        if horizontal:
            other["horizontal"] = horizontal_sources(actor, ids, names, commands)
        if reference is not None:
            other.update(field_2={}, clip_frames={})
            for label, result in status.items():
                if result in ("positive_field_2", "review_field_2"):
                    key = zlib.crc32(label.encode("ascii"))
                    name = f"fit{actor}bodymain{ACTIONS[label]}{label}.omo".encode("ascii")
                    other["clip_frames"][label], = frames[name]
                    other["field_2"][label], = struct.unpack_from("b", params, 18+12*ids.index(key))
                    decoded = linear(commands[key], selective=True)
                    if decoded and decoded[0]:
                        windows[label] = decoded[0]
                    if decoded and decoded[2] and label.startswith("throw"):
                        throws[label] = decoded[2]
            if actor == "pikmin":
                other["weapon_only"] = pikmin_articles(read, status)
            if actor == "rockman" and status["attack11"] == "ambiguous_motion":
                other["duplicate_jab_equal_fields"] = duplicate_jab(ids, params, names, commands)
            if actor == "donkey" and status["throwf"] == "review_field_2":
                ab = moves.bindings
                path = ab.BODY+"/game.bin"
                source = ab.read(reference/"references/source-contracts-update"/path)
                moves.need(read(path.removeprefix("data/")) == source, "different momentum body revision")
                rows = ab.load_reports(reference/"reports")[ab.COMMANDS]
                momentum = momentum_prefix(source, [r for r in rows if r["file"] == path])
                cues = {c: moves.scripts(read(body+c+".bin")) for c in ("effect", "sound", "expression")}
                other["directional_throws"] = directional_throws(ids, params, names, commands, cues, momentum)
        evidence[actor] = dict(status=status, variants=variants, intervals=windows,
                               throw_applications=throws, **other)
    return status, variants


def summarize(rows):
    counts = {label: Counter(row[label] for row, _ in rows) for label in ACTIONS}
    total = sum(counts.values(), Counter())
    return dict(fighters=len(rows), probes=len(rows)*len(ACTIONS),
                linked=total["positive_field_2"] + total["review_field_2"],
                dash_and_up_smash_positive=sum(all(row[k] == "positive_field_2" for k in DASH_PAIR)
                                               for row, _ in rows),
                separate_variants=Counter(result for _, extra in rows for result in extra.values()),
                totals=total, actions=counts, gameplay_accepted=False)


def interval_summary(evidence):
    moves.need(moves.bindings.ACTOR in evidence, "missing reference actor")
    rows = [(record["status"][label], spans) for record in evidence.values()
            for label, spans in record["intervals"].items()]
    records = list(evidence.values())
    return dict(reference_scripts=len(ANCHORS), linked_scripts=len(rows),
                separate_directional_applications=sum(len(r.get("directional_throws", {})) for r in records),
                weapon_only=sum(len(r.get("weapon_only", [])) for r in records),
                equal_field_duplicates=sum(r.get("duplicate_jab_equal_fields", False) for r in records),
                throw_applications=sum(len(r.get("throw_applications", {})) for r in records),
                nonpositive_with_event=sum(r["status"][label] == "review_field_2" for r in records
                                           for label in set(r["intervals"]) | set(r.get("throw_applications", {}))),
                fighters_with_intervals=sum(bool(r["intervals"]) for r in evidence.values()),
                intervals=sum(len(spans) for _, spans in rows),
                nonpositive_field_scripts=sum(result == "review_field_2" for result, _ in rows))


def write_private(path, summary, evidence):
    private = moves.roster.ROOT / "private"
    moves.need(private.resolve() == private and path.resolve().parent == private
               and path.suffix == ".json" and ":" not in path.name, "invalid report destination")
    with path.open("x", encoding="utf8") as out:
        json.dump(dict(summary=summary, fighters=evidence, interval_units="1-based [start,end) script ticks"),
                  out, sort_keys=True, allow_nan=False)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game", required=True, type=Path)
    parser.add_argument("--update", required=True, type=Path)
    parser.add_argument("--reference", type=Path)
    parser.add_argument("--report", type=Path)
    parser.add_argument("--horizontal", action="store_true", help="audit side tilt and side smash sources")
    args = parser.parse_args()
    try:
        moves.roster.course()
        dump = moves.roster.Dump(args.game, args.update)
        evidence = {}
        rows = [fighter(dump, actor, evidence, args.reference, horizontal=args.horizontal)
                for actor in moves.roster.outfits.NAMES]
        summary = summarize(rows)
        if args.horizontal:
            summary["horizontal"] = horizontal_summary(evidence)
        if args.reference:
            summary["linear_hitboxes"] = interval_summary(evidence)
            summary["clip_comparison"] = clip_summary(evidence)
        if args.report:
            write_private(args.report, summary, evidence)
    except (ValueError, KeyError, OSError, OverflowError, struct.error, TypeError, IndexError, AttributeError):
        raise SystemExit("Ground action audit incomplete. Check source files and update.") from None
    print(json.dumps(summary, sort_keys=True))


if __name__ == "__main__":
    main()
