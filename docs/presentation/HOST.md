# Menus on real files

What `Menus` needs from the host, on disk, and fighter select for both players. Legacy only.

**Runs outside the game.** Real outfits, settings that survive a restart and both players, from the real menu code, drawn to a
picture. The game itself does not call any of it yet.

| File | What it holds |
|---|---|
| [host_files.h](../../game/presentation/host_files.h) | `FileOptions` and `FileCatalog`: settings, tag outfits, and the outfits with their files and team colors |
| [fighter_screen.h](../../game/presentation/fighter_screen.h) | `fighter_screen`: every layer, portrait, stock and text with its place |
| [screen.py](../../tools/presentation/screen.py) | Plays presses on the menus and draws the result |

## Use

```cpp
FileCatalog fighters(content / "outfits.txt", profile);     // profile is the Legacy one, private/launcher/legacy
FileOptions options(profile);
Menus menus;
menus.open({fighters, stages, options, replays}, setup);

for (const Sprite& s : fighter_screen(menus.fighters(), list, name)) draw(s);   // list = fighters.fighters(), once
if (menus.place() == Place::Fighters) draw(fighter_status(preview(menus)));      // who is not ready yet, from screens.h
```

- **Settings** are one file per tag in `options/`, and the shared rules another. **Tag outfits** are in `tags/`. The file names
  are the bytes of the tag as digits, so any tag is a safe name on every system.
- **Saving** stages a file in an exclusively created `.new` directory before replacing the existing file. A stale directory blocks saves to that file until cleared. Close all writers and inspect it before recovering.
- **A damaged file** counts as none. **Storage that fails** keeps the game going, and `failed` says so. The outfits hold for the
  session and wait. Every later save tries them again, and so does `retry()`. Options do the same with `save()`.
- **Vanilla** makes no file and no folder.
- **The outfit list** comes from [recolor.py](RECOLORS.md) with `--all` and `--out private/full/review`. Keep the lists beside `review/`. Fighter and slot IDs allow ASCII letters, digits, underscores and dashes. Missing files are skipped. Reopen the screen if its selected outfit changes on disk and the sprite list comes back empty.
- **Keep profiles private.** The names on disk are reversible. Pass a dedicated Legacy folder under `private/` or outside the checkout. Use single-line preview tags without tabs.

## Installed outfits

Use [the host loader](../../host/menu_load.h) synchronously on each committed launch or rematch. Keep the same
`FileCatalog` alive from menu open through loading. Keep the reviewed numeric IDs and any installation and rights
filtering in place. The loader validates that the launch agrees with the catalog and returns both seats together.

```cpp
ids.outfits = OutfitBinding(fighters.installed());         // after opening menus, from that same reading
const auto result = host::menu::load_versus(menus, event, raw, ids, base, fighters);
if (!result.ready) return show_refusal(result.port);
const auto& match = *result.ready;
start(match.launch.descriptor, match.files.at(match.launch.outfits.seat(port).model));
```

Practice uses `load_practice(menus, event, raw, ids, mode, fighters)`. Skip absent seats. Pass the committed
`launch.settings` and raw controls to `PracticeSession`. Only the versus descriptor may go on the wire. Keep
these bytes and file IDs out of reports, replays and sessions.

| Beside `review/` | Each row, between tabs | Without it |
|---|---|---|
| `outfits.txt` | `Fx`, `Fox`, `c03` | No outfits |
| `parts.txt`, from `recolor.py --all` | `Fx`, `c03`, `model`, `Fx/c03`, its SHA-256. Also `select`, `stock` and `results`. The fourth column is the slot the file was made for | An older folder. A file's place is all there is to go by, so a file copied to the wrong slot is not noticed |
| `teams.txt`, written by hand | `Fx`, `c03`, `red`. Also `blue` and `green` | No team colors |

The first lines are `s4-outfits-1`, `s4-parts-1` and `s4-teams-1`.

- **A match takes `load()`.** It reads each file of both seats once and compares it with its record, so a file that is gone,
  edited or swapped for another one stops the launch and names the seat. A file check failure publishes no bytes or
  launch. The host loader calls `menus.cancel_launch(raw)` to return to fighter select, preserving both picks and
  the previous result and replay. Change the failed seat's outfit and confirm again. Reserve `ended()` for games
  that actually started, since it can advance the rotation. A rejected launch request alone has no side effects.
- **Once the right file is back, `load()` takes it again**, in the same menus and without reading the lists. After a change to
  `teams.txt` or `parts.txt`, call `fighters()` and make a new `OutfitBinding`. That leaves the picks alone.
- **In an older folder** `load()` and `resolve()` can only tell that a file was touched since the list was read, by its size and
  time. What was swapped before that is not noticed.
- **File IDs are not paths.** `Fx/c03/stock` says nothing about the PC. `resolve(id)` gives the path for the pictures of the
  menus, without looking inside, and nothing for an unknown ID or a file that is gone, a link or touched. Do not put its answer
  into a snapshot, log or session.
- **A slot is offered only if `OutfitBinding` takes it.** One with a missing file, a part without a record or with two, files made
  for another slot, or two rows in `outfits.txt` is passed over, and the others stay.
- **Team colors** are only for teams without glow. A slot without a row, or with more than one, is not offered for any color.
  It can still be worn otherwise. No team color is known yet: nobody has recorded which slots stand for which team.
- **A damaged `parts.txt`** opens nothing, as it cannot vouch for any slot. A damaged `teams.txt` gives no colors.
- **`findings()`** says what was passed over, by fighter and slot only.

Positions are in the units of `mod/menus/layers/layout.json`. The grid is the one of the v9 design, with 58 fighters instead of 56.

## See it

```text
python tools/presentation/recolor.py --game "<game folder>" --update "<update folder>" --out private/full/review --all
python tools/presentation/screen.py --outfits private/full/outfits.txt --out private/screen.png right,x a,a
```

Each word is one frame with both players' buttons, and `.` is no press. The picture has art from the game, so keep it private.

## For Seimy

These are proposals, all in `fighter_screen.h`. Three layers for player two do not exist yet: `panel-p2-empty`,
`cell-selected-p2` and `token-p2`. A player in a team also asks for `team-red`, `team-blue` or `team-green` on the panel, and
with glow for `glow-red`, `glow-blue` or `glow-green` behind it. `missing_layers` lists what a screen asks for and does not get.
Draw nothing in their place. Only `screen.py` marks them with plain boxes.

Text uses whatever font `--font` names, because the fonts in the repository are web fonts. There is no random cell, since the
model has no random fighter.

## Host hook needed

- Call `menus.frame(pads)` and draw from [the snapshot](PREVIEW.md) or the sprites instead of the game's own screen.
- Stages and replays still need their own sources. This only has settings and outfits.

## Checks

```text
python tests/presentation/run.py
```

`host.cpp` covers a restart, a disk that comes back, tags such as `a/b` and `con`, damaged, missing and oversized files, a folder that cannot be written,
Vanilla, a missing second controller, both players on one fighter, and the grid. Run on Linux x64. For Windows it was only
compiled with MinGW.
