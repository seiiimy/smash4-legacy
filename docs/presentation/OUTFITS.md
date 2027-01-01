# Outfit selection

Fighter and outfit picks for two controllers, from the pads to what each player's panel shows. Legacy only.

**Simulation only.** It passes with made-up fighters and scripted pads. None of it has run in the game.

| File | What it holds |
|---|---|
| [outfits.h](../../game/presentation/outfits.h) | `OutfitSelect`, the `View` and `Event` it gives back, and the `Catalog` the host supplies |
| [menu_pads.h](../../game/presentation/menu_pads.h) | Fresh presses from `driver::Pads`, for any menu |
| [outfit_binding.h](../../game/presentation/outfit_binding.h) | `OutfitBinding`: from both locked picks to the files the game uses for them |
| [example.cpp](../../tests/presentation/example.cpp) | The smallest complete host |

## Use

```cpp
presentation::MenuPads pads;                        // one for all menus
presentation::OutfitSelect select;
select.open(catalog, descriptor.profile);           // when fighter select opens

const auto events = select.tick(pads.read(frame));  // every menu frame, with the pads driver::step gets
const auto view = select.view(port);                // draw this
```

`view.focus` is the ID of the fighter under that port's cursor. `view.preview` is one catalog slot with the IDs of its
costume, portrait and stock. IDs are the catalog's own and do not depend on its order.

| Event | What the host does |
|---|---|
| `Preview` | Draws the portrait and stock of `view.preview` |
| `Confirm` | Loads the costume and keeps the stock and portrait for the HUD and results. Comes again with each later change of outfit |
| `Cancel` | Removes the ready mark |
| `Back` | Leaves the screen. The view is back on the last confirmed pick, if it is still free |

| Control | Action |
|---|---|
| Left and right, on the D-pad or left stick | Fighter |
| X and Y | Next and previous outfit |
| R and L | Forward and back by a quarter of the outfits |
| A | Confirm |
| B | Cancel, and once more to leave |

A held button never repeats. One that is already down in a controller's first sample does nothing until it is pressed
again. Two presses in the same frame are ambiguous and do nothing.

## Rules

- **A slot is whole or not offered.** One with a missing costume, portrait or stock is passed over and cannot be
  requested. A fighter with no whole slot is passed over too.
- **Duplicates.** Outside team battles a port passes over the outfit that the other one shows on the same fighter, as
  [Melee does](https://github.com/doldecomp/melee/blob/80d9ed0001f2223d4f6efd61be093d1d489cd5fd/src/melee/mn/mncharsel.c#L2133-L2168).
  If both want it in the same frame, player one gets it. They share only when a fighter has nothing else left.
- **Teams.** Without glow a team limits the outfits to its color, also over the tag's own. With glow any outfit can be
  worn, also the same one twice, and `view.glow` and `view.team` say what to draw.
- **Tags.** A tag brings back the outfit its player last chose for that fighter. It is saved on confirming, and only if the
  player chose it. What a team color or a mirror match left them with is not saved. Without a tag nothing is read or saved.
- **After confirming** a player can still change outfit, tag or team, and stays confirmed with the result. Only the fighter
  needs a cancel first.
- **Refused requests change nothing.** Unknown IDs, ports, teams and profiles, a taken or incomplete outfit, a tag that is
  on the other port, `choose` on a confirmed port and an invalid catalog all return false.
- **Vanilla** never calls the catalog. The view stays empty and no event is given, also right after a Legacy session.

The quarter jump, tag outfits and team glow follow the Legacy TE 2.5 headings listed in `tools/legacy_te_inventory.py`.
The size of a jump is our reading of "1/4 of a character's costume count". It has not been compared in Legacy TE.

## Host hook needed

These are the calls. At `1e98f08` the driver, host and launcher have none of the signals on the left. `choose`, `set_tag`
and `set_team` give no event, so read the view again after them.

| The host knows that | It calls |
|---|---|
| The game opened fighter select in a Legacy session | `select.open(catalog, descriptor.profile)`. Not on the way back from stage select, so the picks stay |
| One menu frame passed on that screen | `select.tick(pads.read(frame))` with committed pads, then `select.view(0)` and `select.view(1)` |
| The game's own cursor is on a fighter, if it keeps one | `select.choose(port, fighter)` |
| A player picked a tag, or none | `select.set_tag(port, tag)` |
| Team battle, a team or glow changed | `select.set_team(port, team, glow)` for each port. False if, without glow, its fighter has no outfit in that color |
| The menus are back after a match | `pads = {}` |

It also has to supply two things:

- **A `Catalog`.** `fighters()` lists the private content. `saved` and `save` keep one outfit ID per tag and fighter in the
  Legacy profile folder, never in Vanilla's.
- **The way back into the game.** On `Confirm`, set the costume of that port in the guest. While the screen is open keep X, Y,
  L and R away from the guest, or its own color change runs as well.

Online, a tag's outfit is only on its player's PC. Both sides need the confirmed fighter and outfit IDs before the match,
since whatever the guest keeps about them is part of the memory hash.

## What the match gets

`OutfitBinding` turns both locked picks into one `OutfitPair`: for each seat the model, select portrait, HUD stock icon, results
portrait, team and glow, all of one slot. It is both seats or nothing, and nothing can change it afterwards.

```cpp
const OutfitBinding binding(installed);                     // once, when the content is installed

// Go::Game or Go::Practice, rematches included, next to the match settings
const auto settings = menus.match_settings();
const auto looks = binding.bind(menus);
if (!settings || !looks.pair) return refuse(looks.error, looks.port);
const BoundOutfit& seat = looks.pair->seat(port);           // model, select, stock, results, team, glow
```

| The host fills in, for each slot | |
|---|---|
| `slot` | The same `Outfit` that its `Catalog` gives for that slot |
| `parts` | Four files in the order of `PartKind`. `fighter`, `outfit` and `kind` are what the file was made for, from its own record or name. Copying them from the slot would hide a mixed one |

| It refuses | `BindError` |
|---|---|
| A slot that is not installed, or lacks a part | `Unknown`, `Missing` |
| A part of another slot, fighter or kind, a file that is in two slots, one file as two of body, portrait and icon, a slot that is there twice, or other files than the menus showed | `Mixed` |
| A team color the outfit does not have without glow, or glow without a team | `Team` |
| A seat that is not locked, or a pick and settings of different tags | `NotLocked`, `Tags` |
| No running match, a replay, or Vanilla | `NoMatch` |

- **A bad slot refuses only itself**, and the one it shares a file with. `check(fighter, outfit)` says so before anybody can pick it.
- **Both portraits may be one file**, if they come as one bundle, also the catalog's. Nothing else shares a file, in the catalog
  or the parts.
- **The pair stays the same** through a lost controller, the results and a rematch, whatever the menus do meanwhile.
- **In a solo practice** the empty seat has `present` false and nothing else.
- **Keep it on this machine.** It has no tag, which are in the match settings, but its file IDs are the host's own and can be
  private paths. Leave it out of reports, logs and sessions. `BindError` and the port are safe to show.
- **Which of the game's four portraits is which** (`chr_00`, `chr_11`, `chr_12`, `chr_13`) is for the host to say. It is not
  decided here.

## Checks

```text
python tests/presentation/run.py
```

It needs Clang and builds in a temporary folder. The cases cover each rule above on both ports, broken pads, and eight
seeded runs of 4,000 frames with random pads and requests. `outfit_binding.cpp` plays every slot on both seats into a match. Run on Linux x64. For Windows it has
only been cross-compiled with MinGW, not run.

Still open, in the game: the model, select portrait, HUD stock and results portrait of all outfits on both ports, mirror
matches with and without teams, how team glow looks, and tags after a restart.
