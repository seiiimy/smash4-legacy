"""Make the two outfits each fighter lacks for ten, from the player's own Smash 4 dump. Needs NumPy, and Pillow for --sheet.

    python tools/presentation/recolor.py --game "<game folder>" --update "<update folder>" --out private/review --sheet private/sheets

With --all it also writes the game's own outfits, the Miis and the manifest, which is what roster.py checks.

recolors.json says which costume each outfit starts from and how far its colors turn. It has no game data. What this
writes is made from the game: keep it in private/. See docs/presentation/RECOLORS.md.
SPDX-License-Identifier: GPL-3.0-or-later
"""
import argparse
from concurrent.futures import ProcessPoolExecutor
import functools
import hashlib
import io
import json
from pathlib import Path
import re
import sys
import tempfile
import zipfile

import numpy as np

from dump import Dump, Invalid, need
import outfits
import roster
from stages import plain
import textures

ROOT = Path(__file__).resolve().parents[2]
CODES = roster.FILES  # Veterans keep the codes of tools/melee_stats.py

SOURCES = {"game": {"kind": "dump", "by": "Nintendo", "record": "The player's own copy. Never distributed"},
           "recolors": {"kind": "dump", "by": "tools/presentation/recolors.json", "record": "Made from the player's own copy. Never distributed"}}
RECIPES = Path(__file__).with_name("recolors.json")
FIRST = 8               # the new outfits are c08 and c09
EXTRA_STOCK = {"littlemac": 16}   # the stock table already has c00 through c15
PART = re.compile(r"fighter/(\w+)/model/(\w+)/c(\d\d)/")
PORTRAITS = [kind for kind in outfits.PICTURES if kind != "stock_90"]
MIIS = {"miifighter": [15, 60], "miigunner": [36, 60], "miiswordsman": [15, 60]}     # with the hues of skin and gold
# How the game goes from a costume slot to the voice, for those with more than one. Read from the USA v304 program, in the
# function at 0x030C0C34. A new outfit has to look like the one its slot sounds like.
VOICES = {"wiifit": lambda slot: slot % 2, "reflet": lambda slot: slot % 2, "cloud": lambda slot: slot % 2, "kamui": lambda slot: slot % 2,
          "bayonetta": lambda slot: slot >= 4, "pikmin": lambda slot: slot >= 4,
          "koopajr": lambda slot: slot if slot < 8 else 0}      # there is no file for 8 and 9, and then the first one counts
OPTIONAL = {"saturation", "brightness", "keep"}


def recipes(path=RECIPES):
    """{fighter: [recipe, recipe]}, checked."""
    try:
        rows = json.loads(path.read_text("utf-8"))
    except ValueError as error:
        raise Invalid(f"{path.name}: {error}") from None
    for fighter, two in rows.items():
        need(len(two) == 2, fighter, "expected two outfits")
        for slot, r in enumerate(two, FIRST):
            need({"from", "turn", "learn"} <= r.keys() <= {"from", "turn", "learn"} | OPTIONAL, fighter, "unknown recipe")
            need(isinstance(r["learn"], list) and
                 all(type(s) is int and s in range(8) for s in (r["from"], *r["learn"])),
                 fighter, "unknown costume slot")
            need(not r["learn"] or (r["from"] in r["learn"] and len(set(r["learn"])) > 1), fighter, "cannot learn from these")
            need(r["learn"] or "keep" in r, fighter, "says nothing about what stays")
            voice = VOICES.get(fighter, lambda slot: 0)
            need(voice(slot) == voice(r["from"]), fighter, "would have the voice of another costume")
        need(two[0] != two[1], fighter, "the same outfit twice")
    return rows


def turned(recipe, colors):
    """The same colors with their hue turned. Black, gray and white have none and stay."""
    top, low = colors.max(-1), colors.min(-1)
    hue = hue_of(colors) + recipe["turn"] / 60
    strength = np.clip((top - low) / np.where(top > 0, top, 1) * recipe.get("saturation", 1), 0, 1)
    value = np.clip(top * recipe.get("brightness", 1), 0, 255)
    parts = [(n + hue) % 6 for n in (5, 3, 1)]
    return np.stack([value * (1 - strength * np.clip(np.minimum(k, 4 - k), 0, 1)) for k in parts], -1)


def hue_of(colors):
    """0 to 6, from red over green and blue."""
    red, green, blue = np.moveaxis(colors, -1, 0)
    top = colors.max(-1)
    span = np.where(top > colors.min(-1), top - colors.min(-1), 1)
    return np.where(top == red, (green - blue) / span % 6, np.where(top == green, (blue - red) / span + 2, (red - green) / span + 4))


def clothes(recipe, own, others):
    """0 to 1 for each pixel: what the fighter's own costumes change is clothing, and what they all share is not."""
    colors = own[..., :3]
    if recipe["learn"]:
        apart = np.zeros(colors.shape[:2])
        for other in others:
            apart = np.maximum(apart, np.abs(other[..., :3] - colors).max(-1))
        mask = np.clip((apart - 20) / 30, 0, 1)
    else:
        mask = np.ones(colors.shape[:2])
    if "keep" in recipe:
        first, last = recipe["keep"]
        hue = hue_of(colors) * 60
        away = np.maximum(first - hue, hue - last)
        gray = colors.max(-1) - colors.min(-1) < .1 * colors.max(-1)
        mask = mask * np.where(gray, 1, np.clip(away / 8, 0, 1))
    return mask


def is_relief(own):
    """A map of the surface's shape, stored as colors around light blue. It must not turn."""
    away = np.abs(own[..., :3] - (128, 128, 235))
    level = np.abs(own[..., :3].reshape(-1, 3).mean(0) - (128, 128, 235))
    return (away < (50, 50, 55)).all(-1).mean() > .6 or (level < (10, 10, 21)).all()


def is_ramp(own):
    """A gradient from side to side, which says how light falls on the surface and is no paint."""
    return np.ptp(own[..., :3], 0).max() < 16 and np.ptp(own[..., :3], 1).max() > 60


class Fighter:
    def __init__(self, dump, name):
        self.dump, self.name = dump, name
        self.pictures = {}                      # {kind: {slot: path}}
        for path in dump.files:
            m = outfits.PICTURE.fullmatch(path) or outfits.NAME.fullmatch(path)
            if m and m[2].lower() == outfits.OTHER_NAME.get(name, name):
                self.pictures.setdefault(m[1], {})[int(m[3]) - 1] = path
        self.read = functools.lru_cache(maxsize=None)(dump.read)

    def parts(self):
        """The weapons and other models that have a folder for each of the eight costumes, such as the gun of Samus."""
        slots = {}
        for path in self.dump.files:
            if (m := PART.fullmatch(path)) and m[1] == self.name and m[2] != "body":
                slots.setdefault(m[2], set()).add(int(m[3]))
        return sorted(part for part, own in slots.items() if own >= set(range(FIRST)))

    def body(self, kind, slot, part="body"):
        """{name: path} of a costume's files. c is the model, l the one for eight players."""
        start = f"fighter/{self.name}/model/{part}/{kind}{slot:02}/"
        return {p[len(start):]: p for p in self.dump.files if p.startswith(start) and not p.endswith("/")}

    def paint(self, path, recipe, other_paths, split=0):
        """The texture file with its clothes in other colors. split is what separates slot and number in its IDs."""
        data = bytearray(self.read(path))
        others = [(self.read(p), {t.id % split if split else 0: t for t in textures.parse(self.read(p), p)}) for p in other_paths]
        changed = 0
        for t in textures.parse(data, path):
            own = textures.picture(data, t)
            if is_relief(own) or is_ramp(own):
                continue
            same = []
            for file, found in others:
                other = found.get(t.id % split if split else 0)
                if other and (other.width, other.height) == (t.width, t.height):
                    same.append(textures.picture(file, other))
            if not same and recipe["learn"]:
                continue
            mask = clothes(recipe, own, same)
            if mask.max() > 0:
                textures.recolor(data, t, mask, functools.partial(turned, recipe))
                changed += 1
        need(changed or split == textures.PART, path, "nothing to recolor")     # not every part has colors of its own
        return data

    def costume(self, recipe, slot):
        """{c/<file>: bytes}, l/ if the fighter has them, and parts/<part>/ for each part."""
        made = {}
        for start, kind, part in [("c", "c", "body"), ("l", "l", "body"), *((f"parts/{p}", "c", p) for p in self.parts())]:
            files, split = self.body(kind, recipe["from"], part), textures.SPLIT if part == "body" else textures.PART
            for name, path in files.items():
                data = bytearray(self.read(path))
                if name == "model.nut":
                    others = [p for s in recipe["learn"] if s != recipe["from"] and (p := self.body(kind, s, part).get(name))]
                    data = self.paint(path, recipe, others, split)
                    textures.move(data, [t.id_at for t in textures.parse(data, path)], recipe["from"], slot, split)
                elif name.endswith(".nud"):
                    textures.move(data, textures.model_ids(data, path), recipe["from"], slot, split)
                made[f"{start}/{name}"] = bytes(data)
        need("c/model.nut" in made and "c/model.nud" in made, self.name, "no model to start from")
        return made

    def picture(self, kind, recipe, slot):
        paths = self.pictures[kind]
        if kind.startswith("chrn"):             # the name, drawn once for each of the Koopalings and Villagers
            return self.read(paths[recipe["from"]])
        data = self.paint(paths[recipe["from"]], recipe, [paths[s] for s in recipe["learn"] if s != recipe["from"]])
        t = textures.parse(data, kind)[0]
        data[t.id_at] = 0x2A                    # the game's own pictures start with 0x28, so this one stays apart
        data[t.id_at + 1] = (data[t.id_at + 1] + slot) & 255
        return bytes(data)

    def portraits(self, recipe, slot):
        """The four every outfit has, and any other that this fighter has for each of the eight."""
        kinds = [k for k, paths in sorted(self.pictures.items()) if len(paths) >= FIRST and k != "stock_90"]
        need(set(PORTRAITS) <= set(kinds), self.name, "a portrait is missing")
        return {f"{kind}.nut": self.picture(kind, recipe, slot) for kind in kinds}


    def own(self, slot):
        """One of the game's outfits as it is."""
        costume = {f"{kind}/{name}": self.read(path) for kind in "cl" for name, path in self.body(kind, slot).items()}
        costume |= {f"parts/{part}/{name}": self.read(path) for part in self.parts() for name, path in self.body("c", slot, part).items()}
        kinds = [k for k, paths in sorted(self.pictures.items()) if len(paths) >= FIRST and k != "stock_90"]
        return costume, {f"{k}.nut": self.read(self.pictures[k][slot]) for k in kinds}, self.read(self.pictures["stock_90"][slot])

    def mii(self, slot):
        """One of the suits a Mii can wear. The game has one picture for all of them, so its clothes tell the slots apart."""
        costume = {f"c/{name}": self.read(path) for name, path in self.body("c", slot).items()}
        recipe = {"from": 0, "turn": 36 * slot, "learn": [], "keep": MIIS[self.name]}
        paint = self.picture if slot else lambda kind, *_: self.read(self.pictures[kind][0])
        portraits = {f"{kind}.nut": paint(kind, recipe, slot) for kind in PORTRAITS}
        return costume, portraits, paint("stock_90", {**recipe, "keep": [0, 0]}, slot)


def bundle(files):
    """The same bytes for the same files, on every machine."""
    out = io.BytesIO()
    with zipfile.ZipFile(out, "w", zipfile.ZIP_STORED) as archive:
        for name in sorted(files):
            archive.writestr(zipfile.ZipInfo(name, (1980, 1, 1, 0, 0, 0)), files[name])
    return out.getvalue()


def check_output(path, *, folder=False):
    """Validate the entire destination, including pre-existing nested directories."""
    need(".." not in path.parts, "output", "use a path without parent traversal")
    path = path.absolute()
    for parent in reversed(path.parents):
        plain(parent, True, optional=True)
    plain(path, folder, optional=True)
    dest = path.resolve()
    need(not dest.is_relative_to(ROOT) or dest.is_relative_to(ROOT / "private"),
         "output", "inside the repository only private/ is ignored by git")


def publish(path, data, *, expected=None):
    """Replace a regular file atomically without opening existing links for writing."""
    check_output(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = tempfile.NamedTemporaryFile(dir=path.parent, delete=False)
    temp = Path(tmp.name)
    try:
        with tmp:
            tmp.write(data)
        if expected is not None:
            # A migration read the old list before inspecting every part.
            # Only compare after staging, immediately before replacement.
            check_output(path)
            need(path.read_bytes() == expected, "output", "list changed during upgrade")
        temp.replace(path)
    finally:
        temp.unlink(missing_ok=True)


def make(game, update, name, two, out, sheet, everything):
    """The new outfits of one fighter, or all ten. Returns its part of the manifest."""
    fighter = Fighter(Dump(game, update), name)
    row = [fighter.read(fighter.pictures["chr_13"][s]) for s in range(FIRST)] if sheet and two else []
    record = {}

    def save(slot, costume, portraits, stock, source):
        files = {"costume": bundle(costume), "portrait": bundle(portraits), "stock": stock}
        code = CODES.get(outfits.NAMES[name], name)
        folder = out / "fighters" / code / f"c{slot:02}"
        record[folder.name] = {}
        for part, data in files.items():
            publish(folder / f"{part}.{'nut' if part == 'stock' else 'zip'}", data)
            record[folder.name][part] = {"sha256": hashlib.sha256(data).hexdigest(), "for": f"{code}/{folder.name}", "source": source}
        record[folder.name]["portrait"]["art"] = "unchanged" if source == "game" else "recolored"

    if everything and out:
        count = EXTRA_STOCK.get(name, outfits.LEAST if name in MIIS or not two else FIRST)
        if name in EXTRA_STOCK:
            need(not two, name, "cannot overwrite stock outfits")
            required = set(range(count))
            for kind in outfits.PICTURES:
                need(required <= fighter.pictures.get(kind, {}).keys(), name, "incomplete stock pictures")
            for slot in range(count):
                body = f"fighter/{name}/model/body/c{slot:02}/"
                need(all(body + file in fighter.dump.files for file in ("model.nud", "model.nut")),
                     name, "incomplete stock model")
        for slot in range(count):
            new = name in MIIS and slot
            save(slot, *(fighter.mii if name in MIIS else fighter.own)(slot), "recolors" if new else "game")
    for slot, recipe in enumerate(two, FIRST):
        costume, portraits = fighter.costume(recipe, slot), fighter.portraits(recipe, slot)
        stock = fighter.picture("stock_90", recipe, slot)
        if out:
            save(slot, costume, portraits, stock, "recolors")
        if sheet:
            row += [portraits["chr_13.nut"], costume["c/model.nut"], stock]
    if row:
        draw(sheet / f"{name}.png", row)
    return record


def draw(path, files):
    """The eight portraits, then portrait, most colorful body texture and stock of each new outfit."""
    from PIL import Image
    side = 200
    page = Image.new("RGB", (side * len(files), side), (70, 70, 75))
    for i, data in enumerate(files):
        shown = [textures.picture(data, t) for t in textures.parse(data, path.name)]
        own = max(shown, key=lambda p: 0 if is_relief(p) else np.ptp(p[..., :3], -1).sum())
        image = Image.fromarray(np.rint(own).astype(np.uint8))
        image.thumbnail((side, side))
        page.paste(image, (side * i, 0), image if len(shown) == 1 else None)
    buffer = io.BytesIO()
    page.save(buffer, format="PNG")
    publish(path, buffer.getvalue())


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--game", type=Path, required=True, help="extracted base game")
    parser.add_argument("--update", type=Path, required=True, help="extracted update")
    parser.add_argument("--out", type=Path, help="write fighters/<fighter>/<slot>/ here")
    parser.add_argument("--sheet", type=Path, help="write a picture of each fighter's old and new outfits here")
    parser.add_argument("--all", action="store_true", help="complete roster, requires --out <folder>/review and no --fighter; writes roster.json, parts.txt and outfits.txt next to review/")
    parser.add_argument("--fighter", action="append", help="only this one. Can be given again")
    args = parser.parse_args(argv)
    try:
        for path in (args.out, args.sheet):
            if path:
                check_output(path, folder=True)
        if args.all:
            need(not args.fighter, "--all", "cannot be combined with --fighter")
            need(args.out and args.out.name == "review", "--all", "needs --out <folder>/review")
            manifest_path = args.out.parent / "roster.json"
            list_path = args.out.parent / "outfits.txt"
            parts_path = args.out.parent / "parts.txt"
            check_output(manifest_path)
            check_output(parts_path)
            check_output(list_path)
        rows = recipes()
        known = outfits.NAMES if args.all else rows
        need(all(f in known for f in args.fighter or ()), "--fighter", "is not one of " + ", ".join(sorted(known)))
        todo = {f: rows.get(f, []) for f in args.fighter or known}
        with ProcessPoolExecutor(max_workers=min(8, len(todo))) as pool:
            jobs = {f: pool.submit(make, args.game, args.update, f, two, args.out, args.sheet, args.all) for f, two in todo.items()}
            records = {f: job.result() for f, job in jobs.items()}
        if args.all:
            for name, record in records.items():
                count = EXTRA_STOCK.get(name, outfits.LEAST)
                need(set(record) == {f"c{i:02}" for i in range(count)}, name, "incomplete outfits")
            manifest = {"schema": "s4-roster-1", "sources": SOURCES, "fighters": {
                CODES.get(outfits.NAMES[f], f): {"name": outfits.NAMES[f], "outfits": record} for f, record in records.items()}}
            order = roster.planned()
            fighters = manifest["fighters"]
            need(len(fighters) == len(order) and {row["name"] for row in fighters.values()} == set(order),
                 "--all", "incomplete roster")
            listed = {}
            for code, row in sorted(fighters.items(), key=lambda item: order.index(item[1]["name"])):
                listed[code] = {**row, "outfits": dict(sorted(row["outfits"].items()))}
            # What each file was made for is its own record, not where it is.
            slots, parts = roster.lists(listed)
            publish(manifest_path, json.dumps(manifest, indent=1).encode("utf-8"))
            publish(parts_path, roster.text("s4-parts-1", parts))
            publish(list_path, roster.text("s4-outfits-1", slots))
    except (Invalid, roster.Invalid, OSError) as error:
        print(f"Cannot be used. {error}", file=sys.stderr)
        return 2
    print(f"{sum(map(len, todo.values()))} new outfits for {sum(map(bool, todo.values()))} fighters.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
