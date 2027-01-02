"""Synthetic ground action sources only. No private inputs are needed."""
from pathlib import Path
import json
import struct
import tempfile
import sys
import unittest
from unittest.mock import patch
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import hero_ground as ground


def words(*values):
    return struct.pack(f">{len(values)}I", *values)


CLIP = b"OMO " + bytes(12) + struct.pack(">HHIII", 1, 2, 32, 32, 32) + bytes(2)


class Fixture:
    def __init__(self):
        self.body = "fighter/fox/script/animcmd/body/"
        self.params = "param/fighter/fighter_param_vl_fox.bin"
        self.pac = "fighter/fox/motion/body/main.pac"
        self.keys = [zlib.crc32(label.encode()) for label in ground.DASH_PAIR]
        first = b"FitFoxBodyMainC00AttackDash.omo\0"
        names = first + b"FitFoxBodyMainC04AttackHi4.omo\0"
        start = 40 + len(names)
        script = words(42, ground.moves.END)
        self.data = {
            self.pac: b"KCAP" + words(0, 2, 0, 40, 40+len(first), start, start+len(CLIP),
                                      len(CLIP), len(CLIP)) + names + CLIP*2,
            self.body+"motion.mtable": words(*reversed(self.keys)),
            self.body+"game.bin": b"ACMD"+words(2, 2, 0, self.keys[0], 32, self.keys[1], 40)+script*2,
            self.params: b"\xff\xff"+bytes(6)+b"\x20"+words(2)+b"\x02\x01"*12,
        }

    @property
    def files(self):
        return {path: (0, len(data), len(data), 0) for path, data in self.data.items()}

    def read(self, path):
        return self.data[path]


class TestGround(unittest.TestCase):
    def setUp(self):
        self.dump = Fixture()
        self.data = self.dump.data

    def row(self):
        return ground.fighter(self.dump, "fox")

    def test_horizontal_is_opt_in_and_does_not_change_the_baseline(self):
        # Reuse the synthetic PAC and command table with the two labels
        # changed, retaining the original string offsets and reversed rows.
        self.data[self.dump.pac] = (self.data[self.dump.pac]
            .replace(b"C00AttackDash.omo", b"C01AttackS3.omo\0\0")
            .replace(b"C04AttackHi4.omo", b"C03AttackS4.omo\0"))
        for path in (self.dump.body+"motion.mtable", self.dump.body+"game.bin"):
            for old, name in zip(self.dump.keys, (b"attacks3", b"attacks4")):
                self.data[path] = self.data[path].replace(words(old), words(zlib.crc32(name)))
        plain, extended = {}, {}
        row = ground.fighter(self.dump, "fox", plain)
        self.assertEqual(row, ground.fighter(self.dump, "fox", extended, horizontal=True))
        self.assertNotIn("horizontal", plain["fox"])
        summary = ground.horizontal_summary(extended)
        self.assertFalse(summary["dispatch_verified"] or summary["gameplay_accepted"])
        self.assertEqual(summary["default_probes"], 2)
        self.assertNotIn("fox", json.dumps(summary))
        for label in ("attacks3", "attacks4"):
            self.assertEqual(summary["actions"][label], dict(default={"source_link": 1}, variants={}))
        self.assertEqual(ground.summarize([row])["probes"], 18)
        extended["fox"].pop("horizontal")
        self.assertEqual(plain, extended)

    def test_horizontal_cli_reports_only_counts(self):
        argv = ["hero_ground.py", "--game", "unused", "--update", "unused", "--horizontal"]
        with (patch.object(sys, "argv", argv), patch.object(ground.moves.roster, "course"),
              patch.object(ground.moves.roster, "Dump", return_value=self.dump),
              patch.object(ground.moves.roster.outfits, "NAMES", {"fox": "Fox"}),
              patch("builtins.print") as output):
            ground.main()
        output.assert_called_once()
        result = json.loads(output.call_args.args[0])
        self.assertEqual((result["probes"], result["horizontal"]["default_probes"]), (18, 2))
        self.assertNotIn("fox", json.dumps(result).lower())

    def test_horizontal_suffixes_never_replace_default(self):
        names = {b"fitunitbodymainc01attacks3hi.omo": [True],
                 b"fitunitbodymainc03attacks4s.omo": [True],
                 b"fitunitbodymainc02attacks3fast.omo": [True]}
        ids = [zlib.crc32(s) for s in (b"attacks3hi", b"attacks4s", b"attacks3fast", b"attacks3w")]
        commands = dict.fromkeys(ids, words(1, ground.moves.END))
        row = ground.horizontal_sources("unit", ids, names, commands)
        self.assertTrue(all(v["default"] == "no_exact_motion" for v in row.values()))
        self.assertEqual(row["attacks3"]["variants"],
                         dict(attacks3hi="source_link", attacks3w="missing_animation", attacks3fast="wrong_group"))
        self.assertEqual(row["attacks4"]["variants"], dict(attacks4s="source_link"))

    def test_separate_clip_never_counts_as_exact(self):
        for stem, group in (("attacks3", "c01"), ("attacks4", "c03")):
            key = zlib.crc32(stem.encode())
            path = f"fitunitbodymain{group}{stem}s.omo".encode()
            for header, category in ((True, "checked_header"), (None, "directory_only")):
                items = ground.horizontal_sources("unit", [key], {path: [header]},
                                                  {key: words(1, ground.moves.END)})
                row = items[stem]
                self.assertEqual(row["default"], "missing_animation")
                self.assertEqual(row["variants"], {stem+"s": "no_exact_motion"})
                self.assertEqual(row["split_candidate"], category)
                report = ground.horizontal_summary({"unit": dict(horizontal=items)})
                self.assertEqual(report["split_candidates"][stem], {category: 1})
                self.assertFalse(report["dispatch_verified"])
                row["default"] = "source_link"
                with self.assertRaises(ValueError):
                    ground.horizontal_summary({"unit": dict(horizontal=items)})

    def test_split_excludes_competing_or_invalid_sources(self):
        key, other, weak = map(zlib.crc32, (b"attacks3", b"attacks3s", b"attacks3w"))
        name = b"fitunitbodymainc01attacks3s.omo"
        clip, body = {name: [True]}, {key: words(1, ground.moves.END)}
        for ids, names, scripts in (
            ([key, key], clip, body),
            ([key, other], clip, body),
            ([key], clip, {**body, other: body[key]}),
            ([key, weak], clip, body),
            ([key], {**clip, name.replace(b"s.omo", b"sw.omo"): [True]}, body),
            ([key], {name: [True, True]}, body),
            ([key], {name: [False]}, body),
            ([key], {name.replace(b"c01", b"c03"): [True]}, body),
            ([key], {**clip, name.replace(b"s.omo", b".omo"): [False]}, body),
            ([key], clip, {}),
            ([key], clip, {key: words(ground.moves.END)}),
        ):
            items = ground.horizontal_sources("unit", ids, names, scripts)
            self.assertNotIn("split_candidate", items["attacks3"])

    def test_horizontal_evidence_stays_ambiguous(self):
        key = zlib.crc32(b"attacks3")
        name = b"fitunitbodymainc01attacks3.omo"
        body = {key: words(1, ground.moves.END)}
        for ids, names, scripts, expected in (
            ([key, key], {name: [True]}, body, "ambiguous_motion"),
            ([key], {name: [True, False]}, body, "ambiguous_animation"),
            ([key], {name: [True], name.replace(b"c01", b"c02"): [True]}, body, "ambiguous_animation"),
            ([key], {name: [False]}, body, "invalid_animation"),
            ([key], {name: [None]}, body, "unchecked_animation"),
            ([key], {name.replace(b"unit", b"other"): [True]}, body, "missing_animation"),
            ([key], {name.replace(b"c01", b"c02"): [True]}, body, "wrong_group"),
            ([key], {name: [True]}, {}, "no_body_script"),
            ([key], {name: [True]}, {key: words(ground.moves.END)}, "invalid_body_script"),
        ):
            with self.subTest(expected=expected):
                result = ground.horizontal_sources("unit", ids, names, scripts)
                self.assertEqual(result["attacks3"]["default"], expected)

    def test_pair_and_separate_variants(self):
        with patch.dict(ground.VARIANTS, {"fox": {"other": "c02"}}):
            result = ground.summarize([self.row()])
        self.assertEqual(result["probes"], 18)
        self.assertEqual(result["linked"], 2)
        self.assertEqual(result["dash_and_up_smash_positive"], 1)
        self.assertEqual(result["separate_variants"], {"no_exact_motion": 1})
        self.assertFalse(result["gameplay_accepted"])

    def test_signed_field_in_reordered_table(self):
        data = bytearray(self.data[self.dump.params])
        data[18] = 255
        self.data[self.dump.params] = data
        actions, _ = self.row()
        self.assertEqual(actions["attackhi4"], "review_field_2")
        self.assertEqual(actions["attackdash"], "positive_field_2")
        self.assertEqual(ground.summarize([(actions, {})])["dash_and_up_smash_positive"], 0)

    def test_duplicate_motion(self):
        self.data[self.dump.body+"motion.mtable"] = words(self.dump.keys[0], self.dump.keys[0])
        actions, _ = self.row()
        self.assertEqual(actions["attackdash"], "ambiguous_motion")
        self.assertEqual(actions["attackhi4"], "no_exact_motion")

    def test_wrong_namespace(self):
        self.data[self.dump.pac] = self.data[self.dump.pac].replace(b"C04", b"C05")
        self.assertEqual(self.row()[0]["attackhi4"], "unresolved_animation")

    def test_clip_lengths_use_the_named_clip_and_signed_motion_row(self):
        pack = bytearray(self.data[self.dump.pac])
        pack[pack.index(b"OMO ")+16:pack.index(b"OMO ")+20] = struct.pack(">HH", 37, 0)
        self.data[self.dump.pac] = bytes(pack)
        params = bytearray(self.data[self.dump.params])
        params[18], params[30] = 255, 0
        self.data[self.dump.params] = params
        evidence = {}
        ground.fighter(self.dump, "fox", evidence, Path("unused"))
        self.assertEqual(evidence["fox"]["clip_frames"], {"attackdash": 37, "attackhi4": 1})
        self.assertEqual(evidence["fox"]["field_2"], {"attackdash": 0, "attackhi4": -1})
        result = ground.clip_summary(evidence)
        self.assertEqual((result["linked"], result["zero"], result["negative"]), (2, 1, 1))

    def test_clip_magnitude_checks_clear_and_throw_once_per_motion(self):
        row = dict(status=dict.fromkeys(["throwb", "catchattack"], "review_field_2"),
                   field_2={"throwb": 0, "catchattack": 0}, clip_frames={"throwb": 8, "catchattack": 6},
                   intervals={"throwb": [(3, 6)], "catchattack": [(2, 3), (4, 6)]},
                   throw_applications={"throwb": [9]})
        summary = ground.clip_summary({"fox": row})
        self.assertEqual((summary["with_event"], summary["zero_with_event"], summary["beyond_clip"]), (2, 2, 1))
        self.assertEqual((summary["zero_pummels"], summary["zero_pummels_with_event"]), (1, 1))
        row["throw_applications"]["throwb"] = [8]
        self.assertEqual(ground.clip_summary({"fox": row})["beyond_clip"], 0)
        for changes in [dict(field_2={"throwb": 1, "catchattack": 0}),
                        dict(clip_frames={"throwb": False, "catchattack": 6}),
                        dict(clip_frames={"throwb": 8}), dict(throw_applications={"catchattack": [1]}),
                        dict(throw_applications={"throwb": [True]}), dict(intervals={"other": [(3, 4)]}),
                        dict(intervals={"throwb": [(1, 4), (3, 5)]}), dict(intervals={"throwb": [(0, 1)]}),
                        dict(intervals={"throwb": []})]:
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                ground.clip_summary({"fox": dict(row, **changes)})

    def test_setup_motion_cannot_borrow_a_directional_event(self):
        branches = dict(throwff=15, throwfb=16, throwfhi=15, throwflw=17)
        row = dict(status={"throwf": "review_field_2"}, field_2={"throwf": 0},
                   clip_frames={"throwf": 20}, intervals={}, throw_applications={},
                   directional_throws=branches)
        self.assertEqual(ground.clip_summary({"donkey": row})["zero_with_event"], 0)
        for bad in [None, {}, dict(branches, extra=2), *(dict(branches, throwff=v)
                    for v in (True, 0, 1025))]:
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                ground.clip_summary({"donkey": dict(row, directional_throws=bad)})
        with self.assertRaises(ValueError):
            ground.clip_summary({"donkey": dict(row, throw_applications={"throwf": [15]})})
        with self.assertRaises(ValueError):
            ground.clip_summary({"fox": row})

    def test_no_article_fallback(self):
        path = self.dump.body+"game.bin"
        self.data[path.replace("/body/", "/weapon/")] = self.data[path]
        self.data[path] = self.data[path].replace(words(self.dump.keys[0]), words(10))
        self.assertEqual(self.row()[0]["attackdash"], "no_body_script")

    def test_invalid_end(self):
        path = self.dump.body+"game.bin"
        self.data[path] = self.data[path][:-4] + words(0)
        with self.assertRaises(ValueError):
            self.row()

    def test_misaligned(self):
        self.data[self.dump.params] = self.data[self.dump.params][:-1]
        with self.assertRaises(ValueError):
            self.row()


def timer(op, n):
    return struct.pack(">If", op, n)


HIT = words(0xB738EABD, *([ground.CLEAR]*24))
END = words(ground.moves.END)
CLEAR = words(ground.CLEAR)


class TestLinear(unittest.TestCase):
    def test_selective_delete_needs_a_surviving_single_part_id(self):
        def hit(slot, part=0):
            return words(0xB738EABD, slot, part, *([ground.moves.DELETE_HITBOX]*22))

        def remove(slot):
            return words(ground.moves.DELETE_HITBOX, slot)

        start = timer(ground.ABS, 4)
        wait = timer(ground.WAIT, 2)
        close = wait + CLEAR
        burst = hit(0) + hit(1) + hit(2) + wait + hit(1) + remove(2) + remove(1)
        body = start + burst + close + wait + hit(0) + close + END
        self.assertIsNone(ground.linear(body))
        result = ground.linear(body, selective=True)
        self.assertEqual(result[0], [(4, 8), (10, 12)])
        self.assertEqual(result[1].count("Delete_Hitbox"), 2)
        self.assertFalse(result[2])
        for bad in (remove(0), hit(0) + remove(0), hit(0) + hit(0) + remove(0),
                    burst + remove(2), burst + remove(0), burst + remove(3),
                    hit(0, 1) + hit(1) + remove(1), burst + hit(1, 1),
                    hit(3) + close + hit(0) + remove(0)):
            with self.subTest(size=len(bad)):
                self.assertIsNone(ground.linear(start + bad + close + END, selective=True))
        self.assertIsNone(ground.linear(start + burst[:-4], selective=True))
        self.assertIsNone(ground.linear(start + burst + END, selective=True))

    def test_collision_and_weight_operands_never_delimit_or_extend_an_interval(self):
        # Opcode-shaped operands must not change clocks or emit throw events.
        bone = words(0xF13BFE8D, ground.WAIT, ground.APPLY)
        undo = words(0xCEDC237E, ground.moves.END)
        weight = words(0x853CD75E, ground.CLEAR)
        start = timer(ground.ABS, 5)
        tail = timer(ground.WAIT, 3) + CLEAR + END
        decoded = ground.linear(start + bone + HIT + weight + undo + tail)
        self.assertEqual((decoded[0], decoded[2]), ([(5, 8)], []))
        self.assertEqual(decoded[1][1:5], ["Set_Bone_Intangability", "Hitbox",
                                          "Set_Weight_All_Hitboxes", "Undo_Bone_Collision"])
        for op in (bone, undo, weight):
            self.assertIsNone(ground.linear(start + HIT + op[:-4]))
            self.assertIsNone(ground.linear(start + op + END))
            for unknown in (0x1D09E516, 0xA1B6E607, ground.moves.DURATION, 0x0EB375E3):
                self.assertIsNone(ground.linear(start + HIT + op + words(unknown, 1) + tail))

    def test_attack_node_only_skips_its_two_operands(self):
        node = words(ground.NODE, ground.CLEAR, ground.moves.END)
        start = timer(ground.ABS, 7)
        end = HIT + timer(ground.WAIT, 2) + CLEAR + END
        self.assertEqual(ground.linear(start+node+end)[0], [(7, 9)])
        for bad in (node[:8], node+END, node+words(0xA1B6E607), words(0x1D09E516)+node):
            self.assertIsNone(ground.linear(start+bad+end))

    def test_attack_node_requires_exact_reference_and_first_active_tick(self):
        data = timer(ground.ABS, 2) + words(ground.NODE, 3, 8) + HIT + CLEAR + END
        labels = ["Asynchronous_Timer(Frames=2)", "ATK_REFERENCE_NODE(Unknown=0x3, Unknown=0x8)",
                  "Hitbox("+",".join(["x"]*24)+")", "Remove_All_Hitboxes()", "Script_End()"]
        key = zlib.crc32(b"attackairlw")
        events = [dict(t=2, script="game", src=dict(index=i, hash=hex(key)), raw=labels[i]) for i in (1, 2)]
        ticks = [dict(t=1, hitboxes=[]), dict(t=2, hitboxes=[1], events=events)]
        variant = dict(ticks=ticks, conditions={}, anomalies=[], uses_frame_speed_change=False,
                       hitbox_timing_same_in_other_clock_modes={"exact": True, "f32acc": True})
        motion = dict(name="AttackAirLw", owner="body", hash_decimal=key, variants={"default": variant})
        ground.verify_node(data, labels, motion)
        for bad in (data+END, data[:18], data[:12]+words(4)+data[16:],
                    timer(ground.ABS, 1)+data[8:], timer(ground.WAIT, 2)+data[8:]):
            with self.assertRaises(ValueError):
                ground.verify_node(bad, labels, motion)
        for obj, change in ((motion, dict(owner="weapon")), (ticks[0], dict(hitboxes=[1])),
                            (ticks[1], dict(events=events[:1])), (events[0], dict(t=3)),
                            (events[1]["src"], dict(hash="0x1234")), (variant, dict(anomalies=[1]))):
            with patch.dict(obj, change), self.assertRaises(ValueError):
                ground.verify_node(data, labels, motion)

    def test_model_changes_do_not_advance_the_clock_or_create_events(self):
        model = words(ground.MODEL, ground.APPLY, ground.CLEAR)
        pummel = model + model + timer(ground.ABS, 3) + HIT + model + timer(ground.WAIT, 2) + CLEAR + END
        windows, names, applications = ground.linear(pummel)
        self.assertEqual((windows, applications), ([(3, 5)], []))
        self.assertEqual(names.count("Model_Changer"), 3)
        spec = words(ground.SPECIFY, *([0]*17))
        apply = words(ground.APPLY, *([0]*5))
        throw = model + spec + spec + timer(ground.ABS, 6) + apply + model + END
        windows, _, applications = ground.linear(throw)
        self.assertEqual((windows, applications), ([], [6]))
        for bad in (model+END, throw[:-4]+model[:8], throw[:-4]+words(7)+END):
            self.assertIsNone(ground.linear(bad))

    def test_model_reference_requires_exact_terminal_operands_and_directory(self):
        header = b"ACMD"+words(2, 1, 0, 9, 24)
        tail = words(ground.MODEL, 17, 234) + END
        data = header + words(81, 22) + tail
        command = "Model_Changer(ChangerID=0x11, ChangerState=0xEA)"
        row = dict(hash=9, commands=["Other(a)", command, "Script_End()"])
        self.assertEqual(ground.verify_model_endings(data, [row]), 1)
        for bad in (data+END, data[:-4], header+tail+words(9)+END,
                    header+words(ground.APPLY, 17, 234)+END,
                    header+words(ground.MODEL, 234, 17)+END):
            with self.assertRaises(ValueError):
                ground.verify_model_endings(bad, [row])
        for bad in ([], [row, row], [dict(row, hash=10)], [dict(row, commands=["Script_End()"])],
                    [dict(row, commands=[command, "Other()"])],
                    [dict(row, commands=["Model_Changer(ChangerID=0x11)", "Script_End()"])],
                    [dict(row, commands=[command.replace("EA", "EB"), "Script_End()"])]):
            with self.assertRaises(ValueError):
                ground.verify_model_endings(data, bad)

    def test_model_reference_requires_both_matching_channels(self):
        ab = ground.moves.bindings
        body = ab.BODY+"/expression.bin"
        weapon = ab.BODY.rsplit("/", 1)[0]+"/weapon/whip/game.bin"
        data = b"ACMD"+words(2, 1, 0, 9, 24, ground.MODEL, 5, 2)+END
        commands = ["Model_Changer(ChangerID=0x5, ChangerState=0x2)", "Script_End()"]
        rows = [dict(file=path, hash=9, commands=commands) for path in (body, weapon)]
        dump = Fixture()
        dump.data.update({path.removeprefix("data/"): data for path in (body, weapon)})
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            for name in (body, weapon):
                path = folder/"references/source-contracts-update"/name
                path.parent.mkdir(parents=True)
                path.write_bytes(data)
            ground.verify_model_channels(dump, folder, {ab.COMMANDS: rows})
            with self.assertRaises(ValueError):
                ground.verify_model_channels(dump, folder, {ab.COMMANDS: rows[:1]})
            dump.data[weapon.removeprefix("data/")] = data+END
            with self.assertRaises(ValueError):
                ground.verify_model_channels(dump, folder, {ab.COMMANDS: rows})

    def test_half_open_and_refresh(self):
        script = (HIT + timer(ground.ABS, 2) + CLEAR + timer(ground.ABS, 5)
                  + HIT + timer(ground.WAIT, 2) + HIT + timer(ground.ABS, 9) + CLEAR + END)
        self.assertEqual(ground.linear(script)[0], [(1, 2), (5, 9)])

    def test_invalid_or_conditional_scripts_never_yield_partial_windows(self):
        start = timer(ground.ABS, 3) + HIT + timer(ground.WAIT, 1)
        for suffix in (END, CLEAR, CLEAR+END+END, CLEAR+words(123)+END, CLEAR+HIT[:36]+END,
                       timer(ground.ABS, 2)+CLEAR+END, timer(ground.WAIT, 1.5)+CLEAR+END,
                       timer(ground.ABS, float("nan"))+CLEAR+END, timer(ground.ABS, 4096)+CLEAR+END):
            with self.subTest(size=len(suffix)):
                self.assertIsNone(ground.linear(start + suffix))
        self.assertIsNone(ground.linear(HIT+timer(ground.WAIT, 3)+CLEAR+END))

    def test_anchor_rejects_different_ticks_and_commands(self):
        key = zlib.crc32(b"attackdash")
        reports = {ground.moves.bindings.COMMANDS: [
            dict(file=ground.moves.bindings.BODY+"/game.bin", hash=key,
                 commands=["Hitbox(" + ",".join(["x"]*24) + ")", "Asynchronous_Timer(Frames=2)",
                           "Remove_All_Hitboxes()", "Script_End()"])]}
        ticks = [dict(t=1, hitboxes=[{}]), dict(t=2, hitboxes=[])]
        default = dict(conditions={}, anomalies=[], uses_frame_speed_change=False, tick_count=2, ticks=ticks,
                       hitbox_timing_same_in_other_clock_modes=dict(exact=True, f32acc=True))
        motion = dict(name="AttackDash", owner="body", hash_decimal=key, motion_table_index=0,
                      raw_action_values=[0]*6, variants=dict(default=default))
        data = HIT + timer(ground.ABS, 2) + CLEAR + END
        args = ("AttackDash", motion, [key], bytes(26), data, reports)
        ground.verify_anchor(*args)
        with patch.dict(ticks[1], hitboxes=[{}]), self.assertRaises(ValueError):
            ground.verify_anchor(*args)
        with patch.dict(motion, owner="article"), self.assertRaises(ValueError):
            ground.verify_anchor(*args)
        reports[ground.moves.bindings.COMMANDS][0]["commands"][0] = "Special_Hitbox()"
        with self.assertRaises(ValueError):
            ground.verify_anchor(*args)

    def test_throw_command_without_collateral_hitbox(self):
        spec = words(ground.SPECIFY, *([ground.APPLY]*17))
        apply = words(ground.APPLY, *([ground.CLEAR]*5))
        script = spec + timer(ground.ABS, 4) + words(ground.REVERSE) + apply + END
        windows, _, events = ground.linear(script)
        self.assertEqual((windows, events), ([], [4]))
        for bad in (apply+END, spec+apply+apply+END, spec+apply[:8]+END, spec+END):
            self.assertIsNone(ground.linear(bad))

    def test_throw_anchor_requires_the_exact_application_even_without_a_hitbox(self):
        key = zlib.crc32(b"throwb")
        prefix = words(ground.SPECIFY, *([0]*17)) + timer(ground.ABS, 4) + words(ground.REVERSE)
        apply = words(ground.APPLY, *([0]*5))
        script = prefix + apply + END
        commands = ["Throw_Specifier(" + ",".join(["x"]*17) + ")", "Asynchronous_Timer(Frames=4)",
                    "Reverse_Direction()", "Throw_Applier(x,x,x,x,x)", "Script_End()"]
        reports = {ground.moves.bindings.COMMANDS: [
            dict(file=ground.moves.bindings.BODY+"/game.bin", hash=key, commands=commands)]}
        event = dict(script="game", cmd="Throw_Applier")
        ticks = [dict(t=n, hitboxes=[], events=[event] if n == 4 else []) for n in range(1, 5)]
        default = dict(conditions={}, anomalies=[], uses_frame_speed_change=False, tick_count=4, ticks=ticks,
                       hitbox_timing_same_in_other_clock_modes=dict(exact=True, f32acc=True))
        motion = dict(name="ThrowB", owner="body", hash_decimal=key, motion_table_index=0,
                      raw_action_values=[0]*6, variants=dict(default=default))
        args = ("ThrowB", motion, [key], bytes(26), script, reports)
        ground.verify_anchor(*args)
        for events in ([], [event, event], [dict(event, script="effect")]):
            with self.subTest(events=events), patch.dict(ticks[3], events=events), self.assertRaises(ValueError):
                ground.verify_anchor(*args)
        with patch.dict(ticks[2], events=[event]), patch.dict(ticks[3], events=[]), self.assertRaises(ValueError):
            ground.verify_anchor(*args)
        with patch.dict(ticks[1], hitboxes=[{}]), self.assertRaises(ValueError):
            ground.verify_anchor(*args)
        with patch.dict(default, ticks=ticks[:3], tick_count=3), self.assertRaises(ValueError):
            ground.verify_anchor(*args)

        # A collateral hitbox may persist past the throw. The reference
        # must still include the clear tick, even if every active tick fits.
        commands[3:3] = ["Hitbox(" + ",".join(["x"]*24) + ")"]
        commands[-1:-1] = ["Asynchronous_Timer(Frames=5)", "Remove_All_Hitboxes()"]
        extended = prefix + HIT + apply + timer(ground.ABS, 5) + CLEAR + END
        ticks[3]["hitboxes"] = [{}]
        with self.assertRaises(ValueError):
            ground.verify_anchor(*args[:4], extended, reports)
        ticks.append(dict(t=5, hitboxes=[], events=[]))
        default["tick_count"] = 5
        ground.verify_anchor(*args[:4], extended, reports)

    def test_duplicate_rows_are_not_unique_actions(self):
        key = zlib.crc32(b"attack11")
        params = bytes(37)
        anim = {b"fitrockmanbodymainc00attack11.omo": [True]}
        scripts = {key: words(1, ground.moves.END)}
        self.assertTrue(ground.duplicate_jab([key]*2, params, anim, scripts))
        self.assertFalse(ground.duplicate_jab([key]*2, params[:26]+b"x"+params[27:], anim, scripts))
        self.assertFalse(ground.duplicate_jab([key], params, anim, scripts))
        self.assertEqual(ground.action("rockman", "attack11", "c00", [key]*2, params, anim, scripts),
                         "ambiguous_motion")

    def test_momentum_requires_labeled_operands_and_the_next_timer(self):
        op = next(code for code, width in ground.moves.LINEAR.items() if width == 4)
        data = (b"ACMD"+words(2, 1, 0, 8, 24, op)+struct.pack(">ffI", -1.25, 3.5, 2)
                + timer(ground.ABS, 6)+END)
        commands = ["Add/Set_Momentum(Horizontal=-1.25, Vertical=3.5, Mode=2)",
                    "Asynchronous_Timer(Frames=6)", "Script_End()"]
        row = dict(hash=8, commands=commands)
        self.assertEqual(ground.momentum_prefix(data, [row]), op)
        for bad in ([], [row, row], [dict(row, commands=[commands[0]])],
                    [dict(row, commands=[commands[0].replace("-1.25", "1.25"), *commands[1:]])],
                    [dict(row, commands=[commands[0], "Asynchronous_Timer(Frames=5)"])]):
            with self.assertRaises(ValueError):
                ground.momentum_prefix(data, bad)
        for bad in (data[:24]+words(ground.APPLY)+data[28:], data[:-12]+timer(ground.WAIT, 6)+END):
            with self.assertRaises(ValueError):
                ground.momentum_prefix(bad, [row])

    def test_directional_throws_are_not_applied_to_the_entry(self):
        labels = ("throwf", "throwff", "throwfb", "throwfhi", "throwflw")
        ids = [zlib.crc32(label.encode()) for label in labels]
        names = {f"fitdonkeybodymaine01{label}.omo".encode(): [True] for label in labels}
        spec = words(ground.SPECIFY, *([ground.APPLY]*17))
        apply = words(ground.APPLY, *([0]*5))
        op = next(code for code, width in ground.moves.LINEAR.items() if width == 4)
        trailer = words(op, ground.APPLY, ground.CLEAR, ground.moves.END)
        scripts = {ids[0]: spec+END}
        for i, key in enumerate(ids[1:], 1):
            scripts[key] = spec+spec+timer(ground.ABS, i)+apply+END
        prefix = scripts[ids[-1]][:-4]
        scripts[ids[-1]] = prefix+trailer+END
        cues = {c: dict.fromkeys(ids, words(7)+END) for c in ("effect", "expression", "sound")}
        args = (ids, bytes(13+12*len(ids)), names, scripts, cues, op)
        events = ground.directional_throws(*args)
        self.assertEqual(events, dict(zip(labels[1:], range(1, 5))))
        evidence = {"szerosuit": dict(intervals={}),
                    "donkey": dict(status={"throwf": "review_field_2"}, intervals={}, directional_throws=events)}
        summary = ground.interval_summary(evidence)
        self.assertEqual(summary["separate_directional_applications"], 4)
        self.assertEqual((summary["throw_applications"], summary["nonpositive_with_event"]), (0, 0))
        self.assertIsNone(ground.linear(scripts[ids[-1]]))
        for bad in (prefix+trailer[:-4]+END, prefix+trailer+trailer+END, trailer+prefix+END, spec+END):
            with patch.dict(scripts, {ids[-1]: bad}), self.assertRaises(ValueError):
                ground.directional_throws(*args)
        with patch.dict(scripts, {ids[0]: spec+apply+END}), self.assertRaises(ValueError):
            ground.directional_throws(*args)
        with patch.dict(cues["sound"], {}, clear=True), self.assertRaises(ValueError):
            ground.directional_throws(*args)
        with self.assertRaises(ValueError):
            ground.directional_throws(ids+[ids[2]], *args[1:])

    def test_article_does_not_replace_body(self):
        key = zlib.crc32(b"throwhi")
        name = b"fitpikminymaine01throwhi.omo"
        status = {k: "no_body_script" for k in ("catchattack", "throwf", "throwhi", "throwlw")}
        missing = set()

        def read(path):
            if path.endswith("motion.mtable"):
                return words(key)
            if path.endswith("main.pac"):
                return b"KCAP"+words(0, 1, 0, 28, 29+len(name), len(CLIP))+name+b"\0"+CLIP
            entry = 42 if path.split("/")[-2] in missing else key
            return b"ACMD"+words(2, 1, 0, entry, 24, 1, ground.moves.END)

        self.assertEqual(ground.pikmin_articles(read, status), ["throwhi"])
        self.assertEqual(status["throwhi"], "no_body_script")
        missing.add("yellow")
        self.assertEqual(ground.pikmin_articles(read, status), [])

    def test_one_action_with_both_signals_counted_once(self):
        evidence = {"szerosuit": dict(status={"throwb": "review_field_2"}, intervals={"throwb": [(1, 3)]},
                                      throw_applications={"throwb": [3]})}
        summary = ground.interval_summary(evidence)
        self.assertEqual(summary["nonpositive_with_event"], 1)

    def test_private_output(self):
        evidence = {"szerosuit": dict(status={"pummel": "review_field_2"}, intervals={"pummel": [(2, 3)]})}
        summary = ground.interval_summary(evidence)
        self.assertEqual(summary["nonpositive_field_scripts"], 1)
        self.assertNotIn("szerosuit", json.dumps(summary))
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder).resolve()
            (root / "private").mkdir()
            path = root / "private/report.json"
            with patch.object(ground.moves.roster, "ROOT", root):
                ground.write_private(path, summary, evidence)
                self.assertIn("szerosuit", json.loads(path.read_text())["fighters"])
                with self.assertRaises(FileExistsError):
                    ground.write_private(path, summary, evidence)
                with self.assertRaises(ValueError):
                    ground.write_private(root / "public.json", summary, evidence)


if __name__ == "__main__":
    unittest.main()
