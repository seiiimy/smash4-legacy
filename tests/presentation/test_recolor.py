"""The outfit maker on made-up textures and a made-up fighter. No game file is needed. Needs NumPy.

    python tests/presentation/test_recolor.py

SPDX-License-Identifier: GPL-3.0-or-later
"""
import contextlib
import io
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest import mock
import zipfile

try:
    import numpy as np
except ImportError:
    raise unittest.SkipTest("needs NumPy") from None

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/presentation"))
import dump  # noqa: E402
import outfits  # noqa: E402
import recolor  # noqa: E402
import textures  # noqa: E402

FORMS = (textures.BC1, textures.BC2, textures.BC3, textures.RGBA)
RED, SKIN, GRAY = (220, 20, 20), (240, 190, 150), (90, 90, 90)


def nut(*rows, noise=None):
    """A texture file. Each row is (ID, format, width, height, swizzle, small levels)."""
    head, data, tail, at = b"", bytearray(), b"", 0
    size = 0x90
    for i, (name, form, width, height, swizzle, small) in enumerate(rows):
        step, unit = 1 if form == textures.RGBA else 4, textures.SIZE[form]
        pitch = max(32, -(-width // step // 32) * 32)
        top = pitch * max(16, -(-height // step // 16) * 16) * unit
        start = 16 + size * len(rows) + len(data)
        data += (noise or bytes)(top + small)
        here = 16 + size * i
        head += struct.pack(">IIIHH", 0, 0, top + small, size, 0) + struct.pack(">BBBBHH", 0, 2 if small else 1, 0, form, width, height)
        head += struct.pack(">II", 1, 0) + struct.pack(">III", start - here, start + top - here if small else 0, 0) + bytes(4)
        head += b"eXt\0" + bytes(12) + b"GIDX" + struct.pack(">III", 16, name, 0)
        head = head.ljust(size * (i + 1), b"\0")
        tail += struct.pack(">16I", 1, width, height, 1, 1, 0, 0, 1, top, 0, small, 0, 4, swizzle, 0, pitch)
    body = bytearray(b"NTWU\2\x0e" + struct.pack(">H", len(rows)) + bytes(8) + head + data + tail)
    for i in range(len(rows)):
        struct.pack_into(">I", body, 16 + size * i + 40, len(body) - len(tail) + 64 * i - 16 - size * i)
    return body


def fill(data, t, colors):
    """Flat blocks or pixels: colors(y, x) for each."""
    at = textures.places(t)
    for y, x in np.ndindex(at.shape):
        r, g, b = colors(y, x)
        if t.form == textures.RGBA:
            data[at[y, x]:at[y, x] + 4] = bytes((r, g, b, 255))
        else:
            word = r * 31 // 255 << 11 | g * 63 // 255 << 5 | b * 31 // 255
            start = at[y, x] + textures.SIZE[t.form] - 8
            data[start:start + 8] = struct.pack("<HHI", word, word, 0)
            if t.form == textures.BC2:
                data[start - 8:start] = b"\xff" * 8
            elif t.form == textures.BC3:
                data[start - 8:start] = b"\xff\xff" + bytes(6)


def nud(*names):
    """A model with one part whose material names these textures."""
    data = bytearray(b"NDP3" + bytes(6) + struct.pack(">H", 1) + bytes(0x24))
    data += bytes(0x2A) + struct.pack(">HI", 1, 0x60)
    data += bytes(0x10) + struct.pack(">4I", 0x90, 0, 0, 0) + bytes(0x10)
    data += bytes(10) + struct.pack(">H", len(names)) + bytes(0x14)
    for name in names:
        data += struct.pack(">I", name) + bytes(0x14)
    return data + struct.pack(">I", names[0])       # a number that only looks like one


class Fake:
    """What recolor needs from a dump: a fighter with a shirt that changes, and a face and pants that do not."""
    shirts = [(220, 20, 20), (20, 20, 220), (20, 220, 20), (220, 220, 20), (20, 220, 220), (220, 20, 220), (120, 20, 20), (20, 20, 120)]

    def __init__(self):
        self.files = {}
        for slot, shirt in enumerate(self.shirts):
            def colors(y, x, shirt=shirt):
                return shirt if y < 8 else SKIN if x < 4 else GRAY
            name = 0x40630000 + slot * textures.SPLIT
            body = nut((name + 7, textures.BC1, 64, 64, 0x40000, 0), (name + 8, textures.BC3, 64, 64, 0x40300, 0))
            shirt_file, relief = textures.parse(body, "body")
            fill(body, shirt_file, colors)
            fill(body, relief, lambda y, x: (128, 128, 255 - 20 * (slot % 3)))
            for kind in "cl":
                start = f"fighter/hero/model/body/{kind}{slot:02}/"
                self.files[start + "model.nut"] = bytes(body)
                self.files[start + "model.nud"] = bytes(nud(name + 7, name + 8, 0x10080400, 0x40630C09))
                self.files[start + "model.vbn"] = b"bones"
            for kind in outfits.PICTURES:
                picture = nut((0x28000000 + slot, textures.RGBA, 32, 32, 0x100, 0))
                fill(picture, textures.parse(picture, "picture")[0], colors)
                self.files[f"ui/replace/chr/{kind}/{kind}_Hero_{slot + 1:02}.nut"] = bytes(picture)

    def read(self, path):
        return self.files[path]


class FakeWithFolders:
    """The same with a row for each folder, as a real index has."""
    def __init__(self, fake):
        self.files = dict.fromkeys(sorted({p.rsplit("/", 1)[0] + "/" for p in fake.files} | set(fake.files)))
        self.read = fake.files.__getitem__


class Textures(unittest.TestCase):
    def setUp(self):
        self.random = np.random.default_rng(1)

    def noise(self, size):
        return self.random.integers(0, 256, size, np.uint8).tobytes()

    def file(self, form, small=4096):
        return nut((0x40060401, form, 200, 120, 0x40600, small), (0x40060402, form, 64, 64, 0x40100, 0), noise=self.noise)

    def test_every_block_has_its_own_place(self):
        for form in FORMS:
            for swizzle in range(0, 0x800, 0x100):
                t = textures.parse(nut((1, form, 200, 120, swizzle, 0)), "x")[0]
                at = np.sort(textures.places(t).ravel())
                self.assertTrue((np.diff(at) >= textures.SIZE[form]).all() and at[0] >= t.start)
                self.assertLessEqual(at[-1] + textures.SIZE[form], t.end)

    def test_banks_and_pipes(self):
        """The numbers GX2 mixes into the address move whole groups of 256 bytes."""
        for swizzle, place in ((0, 0), (0x100, 256), (0x200, 512), (0x400, 1024), (0x700, 1792)):
            t = textures.parse(nut((1, textures.BC1, 256, 256, swizzle, 0)), "x")[0]
            self.assertEqual(textures.places(t)[0, 0] - t.start, place)

    def test_one_color_left(self):
        """Two ends that become equal would mean three colors and black in this format."""
        data = nut((1, textures.BC1, 64, 64, 0, 0), noise=self.noise)
        t = textures.parse(data, "x")[0]
        solid = textures.picture(data, t)[..., :3].sum(-1) > 0
        textures.recolor(data, t, np.ones((64, 64)), lambda colors: colors * 0 + 90)
        self.assertLess(np.abs(textures.picture(data, t)[..., :3] - 90)[solid].max(), 6)

    def test_nothing_changes_without_a_change(self):
        for form in FORMS:
            data = self.file(form)
            t = textures.parse(data, "x")[0]
            before = bytes(data)
            textures.recolor(data, t, np.ones((120, 200)), lambda colors: colors)
            # Three-color blocks with equal ends may be written the other way round. They look the same.
            self.assertTrue(np.allclose(textures.picture(before, t), textures.picture(data, t)))
            textures.recolor(data, t, np.zeros((120, 200)), lambda colors: 255 - colors)
            self.assertTrue(np.allclose(textures.picture(before, t), textures.picture(data, t)))

    def test_change_stays_inside_the_mask_and_the_texture(self):
        for form in FORMS:
            data = self.file(form)
            first, second = textures.parse(data, "x")
            before = bytes(data)
            mask = np.zeros((120, 200))
            mask[:60] = 1
            textures.recolor(data, first, mask, lambda colors: 255 - colors)
            old, new = textures.picture(before, first), textures.picture(data, first)
            self.assertTrue(np.array_equal(old[60:], new[60:]))
            self.assertTrue(np.array_equal(old[..., 3], new[..., 3]))
            solid = np.ones((60, 200), bool)
            if form == textures.BC1:            # the clear pixels of three-color blocks are black, and stay so
                solid = old[:60, :, :3].sum(-1) > 0
            self.assertLess(np.abs(new[:60, :, :3] - (255 - old[:60, :, :3]))[solid].max(), 9)
            changed = np.flatnonzero(np.frombuffer(before, np.uint8) != np.frombuffer(data, np.uint8))
            self.assertTrue(first.start <= changed.min() and changed.max() < first.end)
            self.assertTrue((changed >= first.mips).any())          # the small levels too
            self.assertTrue(np.array_equal(textures.picture(before, second), textures.picture(data, second)))

    def test_known_colors(self):
        for form in FORMS:
            data = nut((1, form, 64, 64, 0x300, 0))
            t = textures.parse(data, "x")[0]
            fill(data, t, lambda y, x: RED if x < y else GRAY)
            seen = textures.picture(data, t)
            self.assertLess(np.abs(seen[-1, 0] - (*RED, 255)).max(), 9)
            self.assertLess(np.abs(seen[0, -1] - (*GRAY, 255)).max(), 9)

    def test_damaged_files(self):
        good = self.file(textures.BC1)
        for data in (b"NTP3" + good[4:], good[:len(good) - 5000], good[:16 + 19] + b"\5" + good[16 + 20:]):
            with self.assertRaises((dump.Invalid, struct.error)):
                textures.parse(data, "x")
        for data in (b"NDWU", nud(1, 2)[:0xA0]):
            with self.assertRaises((dump.Invalid, struct.error)):
                textures.model_ids(data, "x")


class Outfits(unittest.TestCase):
    recipe = {"from": 1, "turn": 120, "learn": [0, 1, 2]}

    def setUp(self):
        self.fighter = recolor.Fighter(Fake(), "hero")

    def test_recipes_cover_everyone_who_needs_them(self):
        rows = recolor.recipes()
        self.assertEqual(rows.keys() | {"littlemac"} | recolor.MIIS.keys(), outfits.NAMES.keys())
        self.assertEqual(len(set(outfits.NAMES.values())), 58)
        for text in ('{"fox": [{"from": 0, "turn": 1, "learn": [0, 1]}]}', '{"fox": 1', '{"fox": [{"from": 8, "turn": 1, "learn": [8, 1]}, {}]}',
                     '{"fox": [{"from": 0, "turn": 1, "learn": []}, {"from": 0, "turn": 2, "learn": [0, 1]}]}',
                     '{"fox": [{"from": 0, "turn": 1, "learn": [1, 2]}, {"from": 0, "turn": 2, "learn": [0, 1]}]}'):
            path = Path(self.enterContext(tempfile.TemporaryDirectory())) / "r.json"
            path.write_text(text, "utf-8")
            with self.assertRaises(dump.Invalid):
                recolor.recipes(path)

    def test_integer_costume_slots(self):
        path = Path(self.enterContext(tempfile.TemporaryDirectory())) / "r.json"
        for first, learn in [(False, []), (1.0, []), (0, [0, True]), (0, [0, 1.0]), (0, None), (0, {})]:
            rows = [{"from": first, "turn": 0, "learn": learn, "keep": [0, 9]},
                    {"from": 2, "turn": 1, "learn": [], "keep": [0, 9]}]
            path.write_text(json.dumps({"fox": rows}), "utf-8")
            with self.assertRaisesRegex(dump.Invalid, "unknown costume slot"):
                recolor.recipes(path)

    def test_voices_fit(self):
        """Slots 8 and 9 sound like an even and an odd one, or like the second half, or like the first costume."""
        def two(first, second):
            path = Path(self.enterContext(tempfile.TemporaryDirectory())) / "r.json"
            rows = [{"from": slot, "turn": turn, "learn": [], "keep": [0, 9]} for turn, slot in enumerate((first, second))]
            path.write_text(json.dumps({fighter: rows}), "utf-8")
            return path
        for fighter, good, bad in (("reflet", (4, 3), (3, 4)), ("cloud", (0, 1), (0, 2)), ("bayonetta", (4, 7), (3, 7)), ("pikmin", (5, 4), (5, 0)),
                                   ("koopajr", (0, 0), (0, 3)), ("fox", (1, 6), None)):
            self.assertIn(fighter, recolor.recipes(two(*good)))
            if bad:
                with self.assertRaisesRegex(dump.Invalid, fighter + ": would have the voice"):
                    recolor.recipes(two(*bad))

    def test_only_the_shirt_changes_on_model_and_pictures(self):
        costume = self.fighter.costume(self.recipe, 8)
        self.assertEqual(sorted(costume), [f"{k}/model.{e}" for k in "cl" for e in ("nud", "nut", "vbn")])
        shirt, relief = textures.parse(costume["c/model.nut"], "x")
        files = [textures.picture(costume["c/model.nut"], shirt)]
        for data in [*self.fighter.portraits(self.recipe, 8).values(), self.fighter.picture("stock_90", self.recipe, 8)]:
            files.append(textures.picture(data, textures.parse(data, "x")[0]))
        for seen in files:                      # blue turned by 120 is red. Skin and gray stay
            self.assertLess(np.abs(seen[0, 0, :3] - RED).max(), 10)
            self.assertLess(np.abs(seen[-1, 0, :3] - SKIN).max(), 10)
            self.assertLess(np.abs(seen[-1, -1, :3] - GRAY).max(), 10)
        source = self.fighter.read("fighter/hero/model/body/c01/model.nut")
        self.assertTrue(np.array_equal(textures.picture(costume["c/model.nut"], relief), textures.picture(source, relief)))
        self.assertEqual(costume["c/model.vbn"], b"bones")

    def test_ids_belong_to_the_new_slot(self):
        for slot in (8, 9):
            costume = self.fighter.costume(self.recipe, slot)
            ids = [t.id for t in textures.parse(costume["c/model.nut"], "x")]
            self.assertEqual(ids, [0x40630007 + slot * textures.SPLIT, 0x40630008 + slot * textures.SPLIT])
            model = costume["c/model.nud"]
            named = sorted(struct.unpack_from(">I", model, at)[0] for at in textures.model_ids(model, "x"))
            self.assertEqual(named, [0x10080400, 0x40630C09, *ids])     # what is not of this costume keeps its own
            self.assertEqual(model[-4:], struct.pack(">I", 0x40630007 + textures.SPLIT))
        pictures = {textures.parse(p, "x")[0].id for s in (8, 9) for p in [self.fighter.picture("chr_13", self.recipe, s)]}
        self.assertTrue(len(pictures) == 2 and all(i >> 24 == 0x2A for i in pictures))

    def test_parts(self):
        """A weapon with a folder for each of the eight is painted too. One that only some have is left out."""
        fake = Fake()
        for slot, shirt in enumerate(fake.shirts):
            name = 0x40631000 + slot * textures.PART
            for part in ("gun", *(["hair"] if slot < 7 else [])):
                gun = nut((name + 3, textures.BC1, 64, 64, 0x40000, 0))
                fill(gun, textures.parse(gun, "gun")[0], lambda y, x, c=shirt: c if y < 8 else GRAY)
                fake.files[f"fighter/hero/model/{part}/c{slot:02}/model.nut"] = bytes(gun)
                fake.files[f"fighter/hero/model/{part}/c{slot:02}/model.nud"] = bytes(nud(name + 3, 0x10080400))
            fake.files[f"fighter/hero/model/plain/c{slot:02}/model.nut"] = fake.files["fighter/hero/model/gun/c00/model.nut"]
        fighter = recolor.Fighter(FakeWithFolders(fake), "hero")
        self.assertEqual(fighter.parts(), ["gun", "plain"])
        for slot in (8, 9):
            costume = fighter.costume(self.recipe, slot)
            gun = costume["parts/gun/model.nut"]
            t = textures.parse(gun, "gun")[0]
            self.assertEqual(t.id, 0x40631003 + slot * textures.PART)
            self.assertLess(np.abs(textures.picture(gun, t)[0, 0, :3] - RED).max(), 10)
            self.assertLess(np.abs(textures.picture(gun, t)[-1, 0, :3] - GRAY).max(), 10)
            model = costume["parts/gun/model.nud"]
            self.assertEqual(sorted(struct.unpack_from(">I", model, at)[0] for at in textures.model_ids(model, "x")), [0x10080400, t.id])
            # The same for every costume, so there is nothing to paint.
            plain = costume["parts/plain/model.nut"]
            self.assertTrue(np.array_equal(textures.picture(plain, t), textures.picture(fake.files["fighter/hero/model/gun/c00/model.nut"], t)))
        self.assertIn("parts/gun/model.nut", fighter.own(2)[0])

    def test_what_stays(self):
        own = np.zeros((1, 4, 4))
        own[0, :, :3] = RED, SKIN, GRAY, (20, 20, 220)
        keep = recolor.clothes({"learn": [], "keep": [15, 60]}, own, [])
        self.assertEqual(keep.round(1).tolist(), [[1, 0, 1, 1]])
        other = own.copy()
        other[0, 0, 0] -= 60
        other[0, 3, 0] += 15                    # less than a costume, more like a rounding difference
        self.assertEqual(recolor.clothes({"learn": [0, 1]}, own, [other]).tolist(), [[1, 0, 0, 0]])
        turned = recolor.turned({"turn": 120}, np.array([[RED, GRAY, (0, 0, 0), (255, 255, 255)]], float))
        self.assertEqual(turned.round().tolist(), [[[20, 220, 20], list(GRAY), [0, 0, 0], [255, 255, 255]]])
        ramp = np.zeros((32, 256, 4)) + np.arange(256)[None, :, None]
        self.assertTrue(recolor.is_ramp(ramp) and not recolor.is_ramp(np.swapaxes(ramp, 0, 1)) and not recolor.is_ramp(ramp * 0 + 90))
        blue = np.zeros((8, 8, 4)) + (40, 70, 215, 255)
        self.assertTrue(recolor.is_relief(blue * 0 + (128, 128, 250, 255)) and not recolor.is_relief(blue))
        blue[:, ::2], blue[:, 1::2] = (60, 128, 215, 255), (196, 128, 250, 255)     # steep, but level on average
        self.assertTrue(recolor.is_relief(blue))

    def test_nothing_to_change_is_an_error(self):
        with self.assertRaises(dump.Invalid):
            own = "ui/replace/chr/chr_13/chr_13_Hero_01.nut"
            self.fighter.paint(own, {"turn": 1, "learn": [0, 1]}, [own], False)

    def test_same_files_every_time(self):
        files = {"b": b"2", "a": b"1"}
        self.assertEqual(recolor.bundle(files), recolor.bundle(dict(reversed(files.items()))))
        with zipfile.ZipFile(io.BytesIO(recolor.bundle(files))) as archive:
            self.assertEqual({n: archive.read(n) for n in archive.namelist()}, files)
        self.assertEqual(self.fighter.costume(self.recipe, 8), recolor.Fighter(Fake(), "hero").costume(self.recipe, 8))


class OutputTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve()
        self.private = self.root / "private"
        self.private.mkdir()
        self.out = self.private / "review"
        patch = mock.patch.object(recolor, "ROOT", self.root)
        patch.start()
        self.addCleanup(patch.stop)

    def generate(self, out, *extra, slots=10, mac=16):
        args = ["--game", "unused", "--update", "unused", "--all", "--out", str(out), *extra]
        with mock.patch.object(recolor, "ProcessPoolExecutor") as pool, \
                contextlib.redirect_stderr(io.StringIO()), contextlib.redirect_stdout(io.StringIO()):
            submit = pool.return_value.__enter__.return_value.submit
            submit.side_effect = lambda _, game, update, name, *rest: mock.Mock(**{"result.return_value": {
                f"c{i:02}": {part: {"for": f"{name}-c{i:02}-{part}", "sha256": f"{part}{i}"} for part in ("costume", "portrait", "stock")} for i in reversed(range(mac if name == "littlemac" else slots))}})
            return recolor.main(args), submit.call_count

    def test_full_roster_only(self):
        existing = self.private / "roster.json"
        existing.write_bytes(b"previous")
        self.assertEqual(self.generate(self.private), (2, 0))
        self.assertEqual(self.generate(self.root / "review"), (2, 0))
        self.assertEqual(self.generate(self.out, "--fighter", "fox"), (2, 0))
        self.assertEqual(self.generate(self.out, slots=9), (2, 58))
        for count in (10, 15, 17):
            self.assertEqual(self.generate(self.out, mac=count), (2, 58))
        self.assertEqual(existing.read_bytes(), b"previous")
        self.assertFalse((self.root / "roster.json").exists())
        self.assertFalse((self.private / "outfits.txt").exists())
        self.assertFalse((self.private / "parts.txt").exists())
        self.assertEqual(self.generate(self.out), (0, 58))
        manifest = json.loads(existing.read_bytes())
        codes = {row["name"]: code for code, row in manifest["fighters"].items()}
        lines = [f"{codes[name]}\t{name}\tc{i:02}\n" for name in recolor.roster.planned() for i in range(16 if name == "Little Mac" else 10)]
        self.assertEqual(len(lines), 586)
        self.assertEqual((self.private / "outfits.txt").read_bytes(),
                         ("s4-outfits-1\n" + "".join(lines)).encode("utf-8"))
        # Each part says what its own record does, in the order of the outfits. Both portraits are one bundle.
        names = {name: fighter for fighter, name in recolor.outfits.NAMES.items()}
        parts = [f"{codes[name]}\tc{i:02}\t{kind}\t{names[name]}-c{i:02}-{part}\t{part}{i}\n" for name in recolor.roster.planned()
                 for i in range(16 if name == "Little Mac" else 10)
                 for kind, part in (("model", "costume"), ("select", "portrait"), ("stock", "stock"), ("results", "portrait"))]
        self.assertEqual((self.private / "parts.txt").read_bytes(), ("s4-parts-1\n" + "".join(parts)).encode("utf-8"))

    def test_all_keeps_little_mac_stock(self):
        files = {}
        for slot in range(16):
            for part in ("model.nud", "model.nut"):
                files[f"fighter/littlemac/model/body/c{slot:02}/{part}"] = f"{part} {slot}".encode()
            for kind in outfits.PICTURES:
                files[f"ui/replace/chr/{kind}/{kind}_LittleMac_{slot + 1:02}.nut"] = f"{kind} {slot}".encode()
        fake = mock.Mock(files=files, read=files.__getitem__)
        with mock.patch.object(recolor, "Dump", return_value=fake):
            def run():
                return recolor.make(None, None, "littlemac", [], self.out, None, True)

            for missing in ("fighter/littlemac/model/body/c15/model.nud",
                            "ui/replace/chr/stock_90/stock_90_LittleMac_16.nut"):
                saved = files.pop(missing)
                with self.assertRaises(dump.Invalid):
                    run()
                self.assertFalse(self.out.exists())
                files[missing] = saved
            rows = run()
        self.assertEqual(list(rows), [f"c{i:02}" for i in range(16)])
        for i, (slot, record) in enumerate(rows.items()):
            folder = self.out / "fighters" / "littlemac" / slot
            self.assertEqual((folder / "stock.nut").read_bytes(), f"stock_90 {i}".encode())
            with zipfile.ZipFile(folder / "costume.zip") as costume:
                self.assertEqual(costume.read("c/model.nut"), f"model.nut {i}".encode())
            with zipfile.ZipFile(folder / "portrait.zip") as portrait:
                for kind in recolor.PORTRAITS:
                    self.assertEqual(portrait.read(kind + ".nut"), f"{kind} {i}".encode())
            self.assertEqual(record["portrait"]["art"], "unchanged")
            for part in record.values():
                self.assertEqual((part["for"], part["source"]), ("littlemac/" + slot, "game"))

    def test_linked_manifest_and_nested_file(self):
        target = self.root / "other"
        target.write_bytes(b"original")
        for filename in ("roster.json", "parts.txt", "outfits.txt"):
            path = self.private / filename
            path.hardlink_to(target)
            self.assertEqual(self.generate(self.out), (2, 0))
            path.unlink()
        nested = self.out / "fighters" / "test" / "c00" / "stock.nut"
        nested.parent.mkdir(parents=True)
        nested.hardlink_to(target)
        with self.assertRaises(dump.Invalid):
            recolor.publish(nested, b"changed")
        self.assertEqual(target.read_bytes(), b"original")

    def test_nested_directory_link(self):
        self.out.mkdir()
        link = self.out / "fighters"
        try:
            link.symlink_to(self.root, target_is_directory=True)
        except OSError as error:
            self.skipTest(str(error))
        with self.assertRaises(dump.Invalid):
            recolor.publish(link / "test" / "stock.nut", b"changed")
        self.assertFalse((self.root / "test").exists())


if __name__ == "__main__":
    unittest.main()
