"""Offline source reconciliation, no private files required."""
# SPDX-License-Identifier: GPL-3.0-or-later
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import roster_reconcile as audit
import hero_specials


class Reconciliation(unittest.TestCase):
    def setUp(self):
        self.sources = {"accepted": False, "fighters": []}
        self.moves = {"accepted": False, "fighters": []}
        self.floor = {"fighters": {}}
        course = audit.roster.course()
        for index, (actor, name) in enumerate(audit.roster.outfits.NAMES.items()):
            mii = actor.startswith("mii")
            slots = [] if mii else list(range(8))
            attacks = [dict(side=side, attack=i, landing=i+5, landing_script=False, native_landing_lag=10,
                            flag13_signature="paired", flag13_set_then_clear_signature=True,
                            attack_field_2=3, attack_timing_review=False)
                       for i, side in enumerate(("n", "f", "b", "hi", "lw"))]
            self.moves["fighters"].append(dict(name=name, moves=attacks, attribute_row=index, veteran=False))
            self.sources["fighters"].append(dict(
                name=name, check=course[name], dlc=actor in audit.roster.DLC, modular=mii, modular_sources=mii,
                native_source_sets=slots, stock_css_slots=1 if mii else 8, additional_sets_needed=10-len(slots),
                body_indices=slots.copy(), melee_parameter_input_valid=False, motion_parameters_aligned=True,
                source_findings={}, action_keys={kind+"air"+m["side"]: dict(motion_indices=[m[kind]],
                                                game_script=kind == "attack")
                                                for kind in ("attack", "landing") for m in attacks}))
            self.floor["fighters"][actor] = dict(status=dict.fromkeys(audit.ground.ACTIONS, "positive_field_2"),
                variants=dict.fromkeys(audit.ground.VARIANTS.get(actor, {}), "positive_field_2"))
        self.summarize()
        self.specials = dict(fighters=58, gameplay_accepted=False, fighters_with_links_in_all_eight=58,
                             unresolved_families={}, stock_families={"special"+a+d: {"linked": 58}
                             for a in ("", "air") for d in audit.DIRS.values()})

    def summarize(self):
        self.floor["summary"] = audit.ground.summarize(
            [(f["status"], f["variants"]) for f in self.floor["fighters"].values()])

    def check(self):
        return audit.reconcile(self.sources, self.moves, self.floor, self.specials)

    def test_overlapping_actors_not_double_counted(self):
        i = next(i for i, f in enumerate(self.sources["fighters"]) if f["modular"])
        self.moves["fighters"][i]["moves"][1].update(attack_field_2=0, attack_timing_review=True)
        list(self.floor["fighters"].values())[i]["status"]["attack11"] = "no_body_script"
        self.summarize()
        self.moves["fighters"].reverse()
        self.specials["stock_families"]["specialn"] = {"linked": 56, "empty": 2}
        self.specials.update(fighters_with_links_in_all_eight=56, unresolved_families={"no_canonical_animation": 2})
        result = self.check()
        self.assertEqual((result["known_review_slots_min"], result["known_review_slots_max"]), (3, 5))
        self.assertEqual(result["aerial_and_outfit_reviews"]["combat_and_outfit"], 1)
        self.assertEqual(result["ground_gaps"], 1)
        self.assertEqual(result["aerials"], 290)
        self.assertFalse(result["catalog_verified"] or result["gameplay_accepted"])

    def test_horizontal_is_supplemental_and_must_match_every_fighter(self):
        baseline = self.check()
        actors = self.floor["fighters"]
        for row in actors.values():
            row["horizontal"] = {label: dict(default="missing_animation", variants={})
                                 for label in ("attacks3", "attacks4")}
        with self.assertRaises(ValueError):
            self.check()
        self.floor["summary"]["horizontal"] = audit.ground.horizontal_summary(actors)
        result = self.check()
        self.assertEqual(result.pop("ground_horizontal")["default_probes"], 116)
        self.assertEqual(result, baseline)
        sample = next(iter(actors.values()))
        sample["horizontal"]["attacks3"]["default"] = "source_link"
        with self.assertRaises(ValueError):
            self.check()
        sample["horizontal"]["attacks3"]["default"] = "missing_animation"
        sample["horizontal"]["attacks3"]["variants"]["attacks3"] = "source_link"
        with self.assertRaises(ValueError):
            self.check()
        sample.pop("horizontal")
        with self.assertRaises(ValueError):
            self.check()

    def test_absent_ground_actor(self):
        self.floor["fighters"].popitem()
        with self.assertRaises(ValueError):
            self.check()

    def test_stale_ground_summary(self):
        self.floor["summary"]["linked"] -= 1
        with self.assertRaises(ValueError):
            self.check()

    def test_clip_events_rebuilt_from_all_slots(self):
        self.assertNotIn("ground_clip_comparison", self.check())
        self.floor["interval_units"] = "1-based [start,end) script ticks"
        actors = self.floor["fighters"]
        for entry in actors.values():
            entry.update(field_2=dict.fromkeys(entry["status"], 2), clip_frames=dict.fromkeys(entry["status"], 10),
                         intervals={}, throw_applications={})
        actors["fox"]["intervals"]["catchattack"] = [[3, 10]]
        summary = self.floor["summary"]
        summary["clip_comparison"] = audit.ground.clip_summary(actors)
        summary["linear_hitboxes"] = audit.ground.interval_summary(actors)
        self.assertEqual(self.check()["ground_clip_comparison"]["with_event"], 1)
        actors["fox"]["intervals"]["catchattack"] = [[3, 11]]
        with self.assertRaises(ValueError):
            self.check()
        actors["fox"]["intervals"]["catchattack"] = [[3, 10]]
        del summary["clip_comparison"]
        with self.assertRaises(ValueError):
            self.check()

    def revision(self):
        from aerial_revision import command_coverage
        actions = [dict(actor=actor, side=m["side"], review=False, update=dict(
                   commands=[dict(command="set", timer=2), dict(command="clear", timer=6)],
                   field_2=3, landing="absent", signature="paired"))
                   for actor, f in zip(audit.roster.outfits.NAMES, self.moves["fighters"])
                   for m in f["moves"]]
        actions[0]["update"]["commands"] = None
        actions.reverse()
        return dict(actions=actions, summary=dict(gameplay_accepted=False, command_coverage=command_coverage(actions)))

    def cross(self, report):
        return audit.reconcile(self.sources, self.moves, self.floor, self.specials, aerial_revision=report)

    def test_command_scope_joins_by_name_and_direction(self):
        legacy = self.check()
        self.assertEqual(legacy["aerial_command_scope"], "signatures_only")
        report = self.revision()
        self.moves["fighters"].reverse()
        result = self.cross(report)
        self.assertEqual(result["aerial_command_scope"], "cross_checked")
        self.assertEqual(result["known_review_slots_min"], legacy["known_review_slots_min"] + 1)
        self.assertEqual(result["aerial_and_outfit_reviews"]["combat_moves"], 1)
        self.assertFalse(result["gameplay_accepted"] or result["catalog_verified"])
        self.assertEqual(legacy, self.check())  # inputs unchanged
        self.moves = audit.with_commands(self.moves, report)
        self.assertEqual(self.cross(report), result)
        self.assertEqual(self.check(), dict(result, aerial_command_scope="commands"))
        complete = next(m for f in self.moves["fighters"] for m in f["moves"] if m["flag13_commands"])
        complete["flag13_commands"][0]["timer"] = 2.0
        with self.assertRaises(ValueError):
            self.cross(report)
        complete["flag13_commands"][0]["timer"] = 1
        with self.assertRaises(ValueError):
            self.cross(report)

    def test_reject_revision_drift(self):
        for change in (dict(landing="neither"), dict(field_2=9), dict(signature="set_only")):
            report = self.revision()
            report["actions"][0]["update"].update(change)
            with self.assertRaises(ValueError):
                self.cross(report)
        report = self.revision()
        report["actions"][0] = report["actions"][1]
        with self.assertRaises(ValueError):
            self.cross(report)
        report = self.revision()
        report["summary"]["command_coverage"]["incomplete"] += 1
        with self.assertRaises(ValueError):
            self.cross(report)

    def test_wrong_dlc_slot(self):
        row = self.sources["fighters"][0]
        row["dlc"] = not row["dlc"]
        with self.assertRaises(ValueError):
            self.check()

    def test_duplicate_set(self):
        row = next(f for f in self.sources["fighters"] if not f["modular"])
        row["native_source_sets"][1] = 0
        with self.assertRaises(ValueError):
            self.check()

    def test_unlinked_family_without_reason(self):
        self.specials["stock_families"]["specialn"] = {"linked": 57, "unlinked": 1}
        with self.assertRaises(ValueError):
            self.check()

    def test_bad_aggregate(self):
        self.specials["fighters_with_links_in_all_eight"] = 57
        with self.assertRaises(ValueError):
            self.check()

    def test_duplicate_json_key_and_public_report(self):
        with self.assertRaises(ValueError):
            json.loads('{"a":1,"a":2}', object_pairs_hook=audit.unique)
        with self.assertRaises(ValueError):
            audit.read(audit.roster.ROOT / "tracker/public/course.json")

    def detailed(self):
        course = audit.roster.course()
        slots = {actor: dict(check=course[name]["id"], families={
            family: dict(labels={"linked": 1}, reason=None) for family in self.specials["stock_families"]})
            for actor, name in audit.roster.outfits.NAMES.items()}
        # One overlapping Mii review plus one fighter with special gaps only.
        for mii in (True, False):
            actor = next(a for a in slots if a.startswith("mii") == mii)
            slots[actor]["families"]["specialn"] = dict(labels={}, reason="no_canonical_animation")
        self.specials["stock_families"]["specialn"] = {"linked": 56, "empty": 2}
        self.specials.update(fighters_with_links_in_all_eight=56, unresolved_families={"no_canonical_animation": 2},
                             schema=1, by_slot=slots, stock_labels={"linked": 462})
        return slots

    def test_exact_overlap(self):
        self.detailed()
        result = self.check()
        self.assertEqual((result["known_review_slots_min"], result["known_review_slots_max"]), (4, 4))
        self.assertFalse(result["special"]["aggregate_only"])
        self.assertEqual(result["special"]["overlap_with_other_reviews"], 1)
        self.assertEqual(result["special"]["special_only"], 1)
        self.assertFalse(result["catalog_verified"] or result["gameplay_accepted"])

    def test_swapped_identities(self):
        a, b = list(self.detailed().values())[:2]
        a["check"], b["check"] = b["check"], a["check"]
        with self.assertRaises(ValueError):
            self.check()

    def test_slot_counts(self):
        self.detailed()
        self.specials["stock_labels"]["linked"] += 1
        with self.assertRaises(ValueError):
            self.check()

    def test_impossible_lane(self):
        slots = self.detailed()
        row = next(iter(slots.values()))
        row["families"]["specials"]["labels"]["linked"] = True
        with self.assertRaises(ValueError):
            self.check()

    def test_incomplete_report_cannot_fall_back(self):
        self.detailed()
        del self.specials["by_slot"]
        with self.assertRaises(ValueError):
            self.check()

    def test_wrong_slot_reason(self):
        slots = self.detailed()
        entry = next(s["families"]["specialn"] for s in slots.values() if not s["families"]["specialn"]["labels"])
        entry["reason"] = "no_unique_motion"
        with self.assertRaises(ValueError):
            self.check()

    def test_private_report_round_trip(self):
        slots = self.detailed()
        summary = {k: v for k, v in self.specials.items() if k not in ("schema", "by_slot")}
        with tempfile.TemporaryDirectory() as temp, patch.object(audit.roster, "ROOT", Path(temp).resolve()):
            path = audit.roster.ROOT / "private/specials.json"
            path.parent.mkdir()
            hero_specials.write_private(path, summary, slots)
            self.assertEqual(audit.read(path), self.specials)
            with self.assertRaises(FileExistsError):
                hero_specials.write_private(path, summary, slots)
            with self.assertRaises(ValueError):
                hero_specials.write_private(audit.roster.ROOT / "public.json", summary, slots)


if __name__ == "__main__":
    unittest.main()
