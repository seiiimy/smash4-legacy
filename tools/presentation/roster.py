"""Check the private outfits of every planned fighter and list what is missing or wrong. Read-only.

    python tools/presentation/roster.py --manifest private/roster.json --content private/review --catalog private/catalog.json

Prints counts only. --details adds the fighter and slot of each finding: keep that output private.
Exit 0 means no findings, 1 findings, 2 an input that cannot be used. See docs/presentation/ROSTER.md.
SPDX-License-Identifier: GPL-3.0-or-later
"""
import argparse
import collections
import hashlib
import json
from pathlib import Path
import re
import sys
import zipfile
import zlib

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/release"))
import audit  # noqa: E402  The release audit's own rules for IDs, files and s4-catalog-1
from audit import FILES, PARTS, Invalid, need  # noqa: E402

LEAST = 10
SOURCES = ("original", "permission", "license", "dump", "unclear")    # nothing unclear is accepted
VIEWS = ("chr_00", "chr_11", "chr_12", "chr_13")                      # the portraits the game has for every single outfit
VIEW = re.compile(r"(chrn?_\d\d)\.[A-Za-z0-9]{1,16}")                # some fighters have more, and chrn_ is only the name
PORTRAITS = ("unchanged", "recolored", "repainted")                   # from the original art, never a new render
KINDS = (("model", "costume"), ("select", "portrait"), ("stock", "stock"), ("results", "portrait"))    # both portraits are in one file
COLORS = ("red", "blue", "green")


def planned():
    """The 58 fighters the tracker lists. The catalog and the manifest could both forget one."""
    course = json.loads((ROOT / "tracker/public/course.json").read_text("utf-8"))
    checks = next(stage["checks"] for stage in course["stages"] if stage["id"] == "roster")
    names = [c["name"] for c in checks if c["id"].startswith("fighter-")]
    need(len(names) == len(set(names)) == 58 and FILES.keys() < set(names), "tracker", "unexpected roster")
    return names


def id_map(value, where):
    """IDs as in the catalog, but unfinished work can still be empty."""
    need(type(value) is dict, where, "expected an ID map")
    return audit.mapping(value, where) if value else set()


def manifest(data):
    doc = audit.strict(data, "manifest")
    audit.exact(doc, ("schema", "sources", "fighters"), "manifest")
    need(doc["schema"] == "s4-roster-1", "manifest", "wrong manifest version")
    id_map(doc["sources"], "sources")
    for key, row in doc["sources"].items():
        audit.exact(row, ("kind", "by", "record"), key)
        need(row["kind"] in SOURCES and audit.text(row["by"]) and audit.text(row["record"]), key, "incomplete source")
    id_map(doc["fighters"], "fighters")
    for code, row in doc["fighters"].items():
        audit.exact(row, ("name", "outfits"), code)
        need(audit.text(row["name"]), code, "no name")
        id_map(row["outfits"], code)
        for slot, parts in row["outfits"].items():
            where = f"{code}/{slot}"
            need(type(parts) is dict and parts.keys() <= set(PARTS), where, "unknown part")
            for part, asset in parts.items():
                audit.exact(asset, ("sha256", "for", "source", *(["art"] if part == "portrait" else [])), f"{where}/{part}")
                need(all(type(v) is str for v in asset.values()) and re.fullmatch("[0-9a-f]{64}", asset["sha256"]),
                     f"{where}/{part}", "invalid record")
    return doc


def portraits(path):
    """The pictures in a portrait.zip by name, as digests, or what is wrong with the file."""
    try:
        with zipfile.ZipFile(path) as archive:
            rows = archive.infolist()
            names = [m[1] if (m := VIEW.fullmatch(row.filename)) else None for row in rows]
            if None in names or len(set(names)) != len(names):
                return {}, "unexpected or repeated picture"
            if lacking := [view for view in VIEWS if view not in names]:
                return {}, "no " + ", ".join(lacking)
            if not all(row.file_size for row in rows):
                return {}, "empty picture"
            found = {}
            for name, row in zip(names, rows):
                with archive.open(row) as stream:
                    found[name] = hashlib.file_digest(stream, "sha256").hexdigest()
            return found, ""
    except (zipfile.BadZipFile, NotImplementedError, RuntimeError, EOFError, zlib.error):
        return {}, "not a zip of pictures"


def lists(fighters):
    """outfits.txt and parts.txt, which the game's menus read, as rows in the order of the fighters and slots given."""
    outfits = [(code, row["name"], slot) for code, row in fighters.items() for slot in row["outfits"]]
    parts = [(code, slot, kind, files[part]["for"], files[part]["sha256"]) for code, row in fighters.items()
             for slot, files in row["outfits"].items() for kind, part in KINDS if part in files]
    return outfits, parts


def text(name, rows):
    return ("\n".join([name, *("\t".join(row) for row in rows)]) + "\n").encode("utf-8")


def check_lists(doc, folder):
    """Whether the lists beside the manifest say what it says. One that is not there is not checked."""
    findings = []

    def rows(file, name, columns):
        path = folder / file
        if not path.exists() and not path.is_symlink():
            return None
        try:
            audit.check_file(path, file)
            lines = path.read_text("utf-8").splitlines()
        except (Invalid, OSError, UnicodeDecodeError):
            lines = []
        found = [tuple(line.split("\t")) for line in lines[1:]]
        if lines[:1] != [name] or any(len(row) != columns for row in found):
            findings.append(("list", file, "damaged"))
            return None
        return collections.Counter(found)

    slots = {(code, slot) for code, row in doc["fighters"].items() for slot in row["outfits"]}
    for file, name, own in zip(("outfits.txt", "parts.txt"), ("s4-outfits-1", "s4-parts-1"), lists(doc["fighters"])):
        found = rows(file, name, len(own[0]) if own else 3)
        if found is None:
            continue
        for row in sorted({(r[0], r[2] if file == "outfits.txt" else r[1]) for r in (found - collections.Counter(own)) + (collections.Counter(own) - found)}):
            findings.append(("list", "/".join(row), f"{file} says something else"))
    teams = rows("teams.txt", "s4-teams-1", 3) or {}
    times = collections.Counter()
    for (code, slot, color), n in teams.items():
        times[code, slot] += n
        if color not in COLORS or (code, slot) not in slots:
            findings.append(("list", f"{code}/{slot}", "unknown slot or color in teams.txt"))
    findings += [("list", "/".join(slot), "more than one team color") for slot, n in sorted(times.items()) if n > 1]
    return findings


def check(doc, catalog, content):
    findings = []
    seen = {}
    used = collections.Counter()
    whole = {}

    def flag(kind, where, problem):
        findings.append((kind, where, problem))

    def folder(path, where):
        try:
            audit.check_file(path, where, folder=True)
            return {p.name: p for p in path.iterdir()}
        except Invalid:
            flag("missing", where, "no folder")
            return {}

    def asset(where, part, record, path):
        """True if this one file is there, unchanged, for this slot, distinct and allowed."""
        before = len(findings)
        at = f"{where}/{part}"
        if path is None:
            flag("missing", at, "no file")
        else:
            try:
                audit.check_file(path, at)
                with path.open("rb") as stream:
                    digest = hashlib.file_digest(stream, "sha256").hexdigest()
            except (Invalid, OSError):
                flag("missing", at, "empty, unreadable or a link")
            else:
                if digest in seen:
                    flag("duplicate", at, "same file as " + seen[digest])
                elif part == "portrait":
                    pictures, problem = portraits(path)
                    if problem:
                        flag("portrait", at, problem)
                    for name, picture in pictures.items():
                        if picture in seen and not name.startswith("chrn"):
                            flag("duplicate", f"{at}/{name}", "same picture as " + seen[picture])
                        seen.setdefault(picture, f"{at}/{name}")
                seen.setdefault(digest, at)
                if record and record["sha256"] != digest:
                    flag("changed", at, "not the file that was recorded")
        if record is None:
            flag("provenance", at, "no record")
            return False
        if record["for"] != where:
            flag("mismatch", at, "made for " + record["for"])
        source = doc["sources"].get(record["source"])
        if source is None:
            flag("provenance", at, "unknown source")
        elif source["kind"] == "unclear":
            flag("provenance", at, "source is not cleared")
        else:
            used[source["kind"]] += 1
        if part == "portrait" and record["art"] not in PORTRAITS:
            flag("provenance", at, "portrait is not based on the original art")
        return len(findings) == before

    # Every planned fighter once, and the known codes for the veterans.
    names = planned()
    rows = doc["fighters"]
    codes = collections.defaultdict(list)
    for code, row in rows.items():
        codes[row["name"]].append(code)
        if row["name"] not in names:
            flag("mismatch", code, "not a planned fighter")
        elif FILES.get(row["name"], code) != code or (code in audit.VETERANS and row["name"] not in FILES):
            flag("mismatch", code, "code of another fighter")
    for name in names:
        if not codes[name]:
            flag("missing", name, "no fighter")
        elif len(codes[name]) > 1:
            flag("duplicate", name, "more than one code")

    for code in sorted(catalog["fighters"].keys() - rows.keys()):
        flag("catalog", code, "only in the catalog")
    folders = folder(content / "fighters", "fighters")
    for name in sorted(folders.keys() - rows.keys()):
        flag("unlisted", name, "not in the manifest")
    for code in sorted(rows):
        outfits = rows[code]["outfits"]
        if code not in catalog["fighters"]:
            flag("catalog", code, "not in the catalog")
        else:
            slots = set(catalog["fighters"][code]["costumes"])
            for slot in sorted(slots ^ outfits.keys()):
                flag("catalog", f"{code}/{slot}", "only in the catalog" if slot in slots else "not in the catalog")
        here = folder(folders[code], code) if code in folders else {}
        for name in sorted(here.keys() - outfits.keys()):
            flag("unlisted", f"{code}/{name}", "not in the manifest")
        whole[code] = 0
        for slot in sorted(outfits):
            where = f"{code}/{slot}"
            files = collections.defaultdict(list)
            for path in sorted(folder(here[slot], where).values()) if slot in here else ():
                files[path.stem].append(path)
            tidy = True
            for stem, paths in files.items():
                if stem not in PARTS or len(paths) > 1:
                    flag("unlisted", f"{where}/{stem}", "unexpected or repeated file")
                    tidy = False
            good = [asset(where, part, outfits[slot].get(part), files[part][0] if files[part] else None) for part in PARTS]
            whole[code] += tidy and all(good)
        if whole[code] < LEAST:
            flag("short", code, f"{whole[code]} of {LEAST} outfits complete")

    complete = sum(any(whole[c] >= LEAST for c in codes[name]) for name in names)
    return findings, {"planned_fighters": len(names), "fighters_with_ten": complete,
                      "complete_outfits": sum(whole.values()), "cleared_files_by_source": dict(sorted(used.items()))}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for name in ("manifest", "content", "catalog"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--details", action="store_true", help="list each finding. Private")
    args = parser.parse_args(argv)
    try:
        for path in (args.manifest, args.catalog):
            audit.check_file(path, "input")
        audit.check_file(args.content, "content", folder=True)
        doc = manifest(args.manifest.read_bytes())
        catalog = audit.catalog(args.catalog.read_bytes())
        findings, counts = check(doc, catalog, args.content)
        findings += check_lists(doc, args.manifest.parent)
    except Invalid as exc:
        print(json.dumps({"status": "unusable", "error": str(exc) if args.details else exc.problem}, indent=2))
        return 2
    except (OSError, ValueError):
        print(json.dumps({"status": "unusable", "error": "unreadable input"}, indent=2))
        return 2
    result = {"status": "findings" if findings else "complete", **counts,
              "findings": dict(sorted(collections.Counter(kind for kind, _, _ in findings).items()))}
    if args.details:
        result["details"] = [f"{kind}: {where}: {problem}" for kind, where, problem in findings]
    print(json.dumps(result, indent=2, ensure_ascii=False))
    return int(bool(findings))


if __name__ == "__main__":
    sys.exit(main())
