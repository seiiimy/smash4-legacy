# Roster content

Checks that every planned fighter has at least ten whole outfits, each with its own costume, portrait and stock and a
cleared source. It reads private files and changes nothing.

The earlier 580-outfit check used a private catalog with placeholder moves. [recolor.py](RECOLORS.md) with
`--all` now keeps all 16 of Little Mac’s stock outfits. A complete export has 586 entries, including 30 Mii
kit entries. Those kits do not add Mii slots to fighter select. Include Little Mac’s `c10` through `c15` in the
independent catalog and regenerate older lists to include them. Adding digests to an old list preserves its slot count.

```text
python tools/presentation/roster.py --manifest private/roster.json --content private/review --catalog private/catalog.json
```

The output has counts only. `--details` adds the fighter and slot of every finding, so keep that output private.

| Exit | Meaning |
|---|---|
| 0 | No findings |
| 1 | Findings. All of them are reported, not just the first |
| 2 | The manifest, catalog or folder cannot be used |

It also compares the lists beside the manifest with it, if they are there: `outfits.txt`, `parts.txt` and `teams.txt`, which
the menus read. See [HOST.md](HOST.md#installed-outfits).

## What goes in

- **Content** is the folder of the [release audit](../../tests/release/README.md):
  `fighters/<fighter>/<slot>/{costume,portrait,stock}.<extension>`. The portrait is a zip, because the game has four for every
  outfit: `chr_00`, `chr_11`, `chr_12` and `chr_13`, each with any extension and no folder. More pictures named like these are
  fine. The Koopalings and Villagers have them.
- **Catalog** is the same `s4-catalog-1` file.
- **Manifest** is new and private. It says which planned fighter each code is and where every file came from.

```json
{
  "schema": "s4-roster-1",
  "sources": {
    "our-recolors": {"kind": "original", "by": "Artist", "record": "where the note or permission is kept"}
  },
  "fighters": {
    "Fx": {
      "name": "Fox",
      "outfits": {
        "c0": {
          "costume": {"sha256": "<64 digits>", "for": "Fx/c0", "source": "our-recolors"},
          "portrait": {"sha256": "<64 digits>", "for": "Fx/c0", "source": "our-recolors", "art": "recolored"},
          "stock": {"sha256": "<64 digits>", "for": "Fx/c0", "source": "our-recolors"}
        }
      }
    }
  }
}
```

- `name` is the name in the tracker. Its 58 fighters are the planned roster, so one that both private files forgot is still
  found. Veterans keep their codes from `tools/melee_stats.py`.
- `for` is the slot that the artist or exporter made the file for, not the folder it was found in. That is what finds a swap.
- `kind` is `original`, `permission`, `license`, `dump` (from the player's own copy, never distributed) or `unclear`. Files
  with an unclear source never count.
- `art` is `unchanged`, `recolored` or `repainted`. Portraits come from the original art, as section 2 of the plan decided.

Unfinished work is fine. Leave out what does not exist yet and the check lists it.

## What it finds

| Finding | Meaning |
|---|---|
| `missing` | A planned fighter, folder or file is not there, or the file is empty or a link |
| `short` | A fighter has fewer than ten outfits without any finding |
| `portrait` | One of the four portraits is missing or empty, or the file is not a zip of portraits |
| `duplicate` | The same file or portrait is used twice anywhere in the roster, or one fighter has two codes |
| `mismatch` | A file was made for another slot, or a code or name belongs to another fighter |
| `changed` | The file is not the one that was recorded |
| `list` | `outfits.txt` or `parts.txt` is damaged or differs from the manifest, or `teams.txt` has an unknown slot or color, or a slot twice |
| `provenance` | No record, an unknown or unclear source, or a portrait not based on the original art |
| `catalog` | A fighter or slot is only in the catalog or only in the manifest |
| `unlisted` | A file or folder that the manifest does not have |

The rules for IDs, links and the catalog are the release audit's own code. A complete roster passes its content check too.

It compares bytes. Two files that look the same but differ in one byte are distinct to it, and it cannot tell whether a
record is true, a pose is right or a portrait shows its costume. A person still has to look.

## Checks

```text
python tests/presentation/test_roster.py
```

It builds 58 made-up fighters with ten outfits each in a temporary folder. Only run on Linux so far.
