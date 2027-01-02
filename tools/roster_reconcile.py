"""Reconcile private roster, aerial, ground and special audits. Print counts only.

Run python -B tools/roster_reconcile.py ROSTER MOVES GROUND SPECIALS
with the four JSON reports under private/. Add --aerial-revision REPORT to
compare the v304 actions to a separate aerial_revision audit. An older
signature-only move inventory can use the same command evidence that way.
Add --ground-sources BASE UPDATE REFERENCE IMAGE for an independent source check
of the exact body gaps. Supplemental counts never change the roster score.
Exit 1 means review is still
required, 2 means invalid evidence. Use hero_specials.py --report for exact
slot overlap. Older special-family histograms give bounds only. Native sets
exclude assembled outfits and overlays.
"""
# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
from collections import Counter
import json
from pathlib import Path
import struct
import sys

import hero_ground as ground
import hero_roster as roster
from hero_specials import DIRS

sys.path.insert(0, str(roster.ROOT / "tests/game"))
from roster_landings import command_scope, prepare, require, review_counts


def unique(pairs):
    row = dict(pairs)
    require(len(row) == len(pairs), "duplicate key")
    return row


def read(path):
    private = roster.ROOT / "private"
    resolved = path.resolve(strict=True)
    require(private.resolve() == private and resolved.is_relative_to(private)
            and resolved.suffix == ".json" and resolved.stat().st_size <= 16 << 20, "private input required")
    return json.loads(resolved.read_text(encoding="utf8"), object_pairs_hook=unique)


def counts(row):
    require(isinstance(row, dict) and all(type(v) is int and v >= 0 for v in row.values()), "bad counts")
    return sum(row.values())


def slot_gaps(report, course):
    """Rebuild the stock histograms before trusting any actor attribution."""
    names = roster.outfits.NAMES
    actors = report["by_slot"]
    require(type(report["schema"]) is int and report["schema"] == 1 and
            isinstance(actors, dict) and actors.keys() == names.keys(), "wrong slot scope")
    labels, reasons = Counter(), Counter()
    lanes = {lane: Counter() for lane in report["stock_families"]}
    missing = set()
    for actor, name in names.items():
        row = actors[actor]
        require(row["check"] == course[name]["id"] and row["families"].keys() == lanes.keys(),
                "wrong slot or family identity")
        for family, entry in row["families"].items():
            observed, reason = entry["labels"], entry["reason"]
            counts(observed)
            require(all(observed.values()) and set(observed) <= {"linked", "no_motion", "duplicate_motion",
                    "script_without_motion", "no_body_script"}, "invalid slot labels")
            labels.update(observed)
            if "linked" in observed:
                require(reason is None, "linked lane marked unresolved")
                lanes[family]["linked"] += 1
                continue
            allowed = {"no_unique_motion"} if observed else {"no_canonical_animation"}
            if "duplicate_motion" in observed:
                allowed.update(("duplicate_motion_with_script_equal_fields",
                                "duplicate_motion_with_script_different_fields"))
            if "no_body_script" in observed:
                allowed = (allowed - {"no_unique_motion"}) | {"motion_without_body_script", "separate_weapon_link"}
            require(reason in allowed, "missing or contradictory reason")
            lanes[family]["unlinked" if observed else "empty"] += 1
            reasons[reason] += 1
            missing.add(row["check"])
    counts(report["stock_labels"])
    require(dict(labels) == report["stock_labels"] and dict(reasons) == report["unresolved_families"]
            and all(dict(v) == report["stock_families"][k] for k, v in lanes.items())
            and len(missing) == len(names)-report["fighters_with_links_in_all_eight"], "slot totals disagree")
    return missing


def families(report, size):
    lanes = {"special" + air + direction for air in ("", "air") for direction in DIRS.values()}
    rows = report["stock_families"]
    require(report["gameplay_accepted"] is False and type(report["fighters"]) is int and report["fighters"] == size
            and set(rows) == lanes, "bad special scope")
    for row in rows.values():
        require(counts(row) == size and set(row) <= {"linked", "empty", "unlinked"}, "bad family")
    linked = sum(r.get("linked", 0) for r in rows.values())
    gaps = size * len(rows) - linked
    complete = report["fighters_with_links_in_all_eight"]
    require(counts(report["unresolved_families"]) == gaps and
            report["unresolved_families"].get("no_canonical_animation", 0)
            == sum(r.get("empty", 0) for r in rows.values()), "special gap count")
    require(type(complete) is int and max(0, size - gaps) <= complete
            <= min(r.get("linked", 0) for r in rows.values()), "impossible special overlap")
    return dict(families=linked + gaps, linked=linked, unresolved=gaps,
                slots_with_gaps=size - complete, aggregate_only=True)


def identical(left, right):
    """Reject numeric coercion between bool, integer and float in JSON data."""
    return json.dumps(left, sort_keys=True, allow_nan=False) == json.dumps(right, sort_keys=True, allow_nan=False)


def with_commands(moves, revision):
    """Join by exact slot and direction. Preserve the original motion and lag evidence."""
    from aerial_revision import command_coverage
    from copy import deepcopy

    moves = deepcopy(moves)
    traced = command_scope(moves)
    names = roster.outfits.NAMES
    summary, actions = revision["summary"], revision["actions"]
    require(summary["gameplay_accepted"] is False and isinstance(actions, list)
            and all(a["actor"] in names for a in actions), "invalid aerial revision")
    rows = {(names[a["actor"]], a["side"]): a for a in actions}
    require(len(rows) == len(actions) == len(names)*5, "duplicate or missing revision action")
    for fighter in moves["fighters"]:
        for m in fighter["moves"]:
            key = fighter["name"], m["side"]
            require(key in rows, "missing revision action")
            row = rows.pop(key)
            u = row["update"]
            require(type(u["field_2"]) is int and u["field_2"] == m["attack_field_2"]
                    and u["signature"] == m["flag13_signature"]
                    and row["review"] is (u["signature"] != "paired" or u["field_2"] <= 0)
                    and u["landing"] in ("absent", "paired", "set_only", "clear_only", "reverse_only", "neither")
                    and (u["landing"] != "absent") is m["landing_script"], "aerial revision disagreement")
            require("commands" in u, "missing revision commands")
            for origin, dest in (("commands", "flag13_commands"), ("incomplete", "flag13_incomplete"),
                                 ("counted_loops", "counted_loops"), ("frame_durations", "frame_durations"),
                                 ("landing", "landing_flag13_signature")):
                if traced or dest in m:
                    require((dest in m) == (origin in u) and identical(m.get(dest), u.get(origin)),
                            "conflicting command evidence")
                if origin in u:
                    m[dest] = deepcopy(u[origin])
    require(not rows and identical(command_coverage(actions), summary["command_coverage"]),
            "aerial revision totals disagree")
    return moves


def reconcile(source, moves, floor, specials, *, aerial_revision=None):
    if aerial_revision is not None:
        moves = with_commands(moves, aerial_revision)
    names = roster.outfits.NAMES
    course = roster.course()
    ids = {row["id"]: name for name, row in course.items()}
    require(len(ids) == 58 and set(floor["fighters"]) == set(names), "ground roster mismatch")
    reasons, by_move = {}, {}
    _, reviews = prepare(source, moves, ids, reasons=reasons, move_reasons=by_move)
    by_name = {r["name"]: r for r in source["fighters"]}
    affected = set(reviews)
    rows = []
    native = retained = modular = dlc = 0
    for actor, name in names.items():
        row = by_name[name]
        mii = actor.startswith("mii")
        require(row["dlc"] is (actor in roster.DLC) and row["modular"] is mii
                and row["modular_sources"] is mii, "slot class mismatch")
        dlc += row["dlc"]
        modular += mii
        slots = row["native_source_sets"]
        css = row["stock_css_slots"]
        minimum = roster.outfits.LEAST
        require(type(css) is int and 1 <= css <= 256 and isinstance(slots, list)
                and all(type(x) is int and x in range(css) and x in row["body_indices"] for x in slots)
                and len(set(slots)) == len(slots)
                and (not mii or (css == 1 and not slots))
                and row["additional_sets_needed"] == max(0, minimum - len(slots)), "invalid outfit counts")
        native += len(slots)
        retained += min(minimum, len(slots))
        entry = floor["fighters"][actor]
        status, variants = entry["status"], entry["variants"]
        require(set(status) == set(ground.ACTIONS) and set(variants) == set(ground.VARIANTS.get(actor, {})),
                "wrong ground scope")
        states = set(status.values()) | set(variants.values())
        require(states <= {"positive_field_2", "review_field_2", "ambiguous_motion", "no_body_script",
                           "unresolved_animation", "no_exact_motion"}, "unknown ground state")
        if set(status.values()) != {"positive_field_2"}:
            affected.add(row["check"]["id"])
        rows.append((status, variants))
    require((dlc, modular) == (7, 3), "wrong roster")
    summary = ground.summarize(rows)
    require(floor["summary"]["gameplay_accepted"] is False and
            all(floor["summary"][k] == v for k, v in summary.items()), "ground totals disagree")
    # Old reports without OMO counts cannot provide this cross-check.
    clips = {}
    if "clip_comparison" in floor["summary"] or any(
            "clip_frames" in row or "field_2" in row for row in floor["fighters"].values()):
        comparison = ground.clip_summary(floor["fighters"])
        recorded = floor["summary"].get("clip_comparison")
        require(floor["interval_units"] == "1-based [start,end) script ticks"
                and recorded == comparison and all(type(x) is int for x in recorded.values())
                and floor["summary"]["linear_hitboxes"] == ground.interval_summary(floor["fighters"]),
                "ground event or clip totals disagree")
        clips["ground_clip_comparison"] = comparison
    if "horizontal" in floor["summary"] or any("horizontal" in row for row in floor["fighters"].values()):
        horizontal = ground.horizontal_summary(floor["fighters"])
        require(identical(horizontal, floor["summary"].get("horizontal")), "horizontal totals disagree")
        clips["ground_horizontal"] = horizontal
    sc = families(specials, len(names))
    lower = max(len(affected), sc["slots_with_gaps"])
    upper = min(len(names), len(affected) + sc["slots_with_gaps"])
    if "schema" in specials or "by_slot" in specials:
        require("schema" in specials and "by_slot" in specials, "missing slot evidence")
        missing = slot_gaps(specials, course)
        lower = upper = len(affected | missing)
        sc.update(aggregate_only=False, overlap_with_other_reviews=len(affected & missing),
                  special_only=len(missing - affected))
    return dict(slots=len(names), dlc=dlc, modular=modular, native_sets=native,
                native_used_in_first_ten=retained, requires_separate_outfit_evidence=len(names)*minimum-retained,
                aerials=sum(len(r["moves"]) for r in moves["fighters"]),
                aerial_command_scope=("cross_checked" if aerial_revision is not None else
                                      "commands" if command_scope(moves) else "signatures_only"),
                aerial_and_outfit_reviews=review_counts(reasons, by_move),
                ground_probes=summary["probes"], ground_linked=summary["linked"],
                ground_gaps=summary["probes"]-summary["linked"],
                ground_fields_for_review=summary["totals"]["review_field_2"],
                ground_and_aerial_and_outfit_review_slots=len(affected),
                special=sc, known_review_slots_min=lower, known_review_slots_max=upper,
                catalog_verified=False, gameplay_accepted=False, **clips)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("roster", "moves", "ground", "specials"):
        parser.add_argument(name, type=Path)
    parser.add_argument("--aerial-revision", type=Path)
    parser.add_argument("--ground-sources", nargs=4, metavar=("BASE", "UPDATE", "REFERENCE", "IMAGE"),
                        type=Path)
    args = parser.parse_args()
    try:
        revision = read(args.aerial_revision) if args.aerial_revision else None
        if args.aerial_revision:
            require(isinstance(revision, dict), "invalid aerial revision")
        reports = [read(p) for p in (args.roster, args.moves, args.ground, args.specials)]
        result = reconcile(*reports, aerial_revision=revision)
        if args.ground_sources:
            from ground_routes import inspect_sources
            result["ground_routes"], _ = inspect_sources(*args.ground_sources, reports[2])
    except (OSError, ValueError, TypeError, KeyError, AttributeError, IndexError, OverflowError,
            RecursionError, struct.error):
        print("Roster audit unavailable or inconsistent.", file=sys.stderr)
        return 2
    print(json.dumps(result, sort_keys=True))
    return 1


if __name__ == "__main__":
    sys.exit(main())
