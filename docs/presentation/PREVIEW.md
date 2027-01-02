# What to draw

`preview(menus)` gives the example renderer the screen, both player panels, the stage cursor and the match in one value.
A full renderer also needs the roster, layout, option definitions and art. [SCREENS.md](SCREENS.md) has the layout and the
words of every screen. Legacy only.

**Simulation only.** A made-up renderer draws from it. No real one does yet.

```cpp
const Preview now = preview(menus);       // after menus.frame or menus.ended
if (now != last) draw(now);               // two equal snapshots look the same
```

**Reading changes nothing.** No save, no catalog call, no random number. Read it any number of times in a frame, or skip frames.

| Field | When | What it is |
|---|---|---|
| `place` | Always | The screen. `Closed` in Vanilla, with everything else empty |
| `players` | Every screen | Both panels, by port, updated from the most recent menu or end-of-game pads |
| `entry` | Main menu | The lit entry |
| `practice_available` | Main menu | Show Practice only when the menu offers it. Competitive sessions skip it. |
| `practice` | Fighter select | It is for practice, where one player is enough |
| `can_continue` | Fighter select | Start goes on to the stages |
| `can_retry_stages` | Fighter select | Everyone is ready, but the last Start found no stage. Start looks again |
| `stage` | Stage select | Where the cursor is |
| `match` | Game, practice and results | What was confirmed |
| `playing` | `Place::Play` | `Game`, `Practice` or `Replay` |
| `score`, `outcome` | Results | Wins and ties of the session, and how the last game ended |
| `options` | Options | Each player's page, setting and value |
| `replay_retry` | Results and stage select | The next game waits for a failed autosave, and A tries it again |
| `unsaved_replays` | Every screen but a running game | How many autosaves are only in memory. Show it where `replay_retry` is false too |
| `options_save_failed` | Main menu and Options | Show the retry hint while a failed write still has unsaved edits |
| `unsaved` | Main menu and Options | Whose edits those are: `players` by seat, `rules` for the shared page, `elsewhere` for a tag that no seat holds |
| `values` | Options | All values of each player, in the order of `presentation::options` |
| `replays`, `replay` | Replays | The list with the state of each, and the row under the cursor |

## Player panels

| State | Filled in |
|---|---|
| `Absent` | Port, tag, team and glow. **No fighter and no outfit**, so nothing of an earlier pick can stay on the screen |
| `Choosing` | Also `fighter` and `outfit` |
| `Ready` | The same, confirmed. The outfit can still change |

`outfit` has the IDs of one catalog slot: `portrait`, `stock` and `costume`. **Draw its portrait and stock together or not at
all.** If one cannot be loaded, show neither and say that it is unavailable. Do not keep the last one, and do not pick another:
the snapshot is what the player has. A tag can have any length and any text.

## Stage cursor and match

| `stage.state` | Show |
|---|---|
| `Look` | `stage`, `variant` and `preview` |
| `AnyLook` | The stage with its legal picture. Its look is drawn on confirming |
| `AnyStage` | The random entry. All three are empty |

The cursor is not what gets played. **Use `match` for that**, also after a random stage. It stays the same until the results are
left. Unplugging a controller on the results screen clears its live panel and preserves the finished match.
A direct rematch keeps those confirmed players and takes the stage from the rotation. A replay has no match,
because the players in fighter select are not the ones in it.

## Who takes which ID

| ID | From | For |
|---|---|---|
| `fighter`, `outfit.id` | The outfit list. The same in every session and catalog order | Names, HUD |
| `outfit.portrait`, `.stock`, `.costume` | The same slot | Loading. With `FileCatalog` they are [file IDs](HOST.md#installed-outfits), not paths. Another catalog's can be paths, so never log or send them |
| `stage.pick.stage`, `.variant`, `.preview` | The stage catalog | Loading the picture |
| Layers | `mod/menus/layers/layout.json`, through [fighter_screen.h](../../game/presentation/fighter_screen.h) | `missing_layers` lists those that do not exist yet |

Missing for Seimy today: `panel-p2-empty`, `cell-selected-p2`, `token-p2`, and `team-` and `glow-` with `red`, `blue` and `green`.

## Checks

```text
python tests/presentation/run.py
python -B tests/presentation/test_screen_script.py
```

In a screen preview script, `zr+a` presses GameCube Z or Pro ZR together with A to discard the current page's edits.
On separate Assist pages, `zr+a,.` restores P1's page, `.,zr+a` restores P2's, and `zr+a,zr+a` restores both.
The Rules page is shared. B saves the remaining edits. The script test reopens a temporary profile between checks.

`preview.cpp` covers both panels alone and in a mirror match, an unplugged controller on either port, teams, long tags, random
stages and looks, missing pictures, and 16,000 random frames next to the same menus without a reader. `session.cpp` plays whole
sessions on the example host. Run on Linux x64. For Windows it was only compiled with MinGW.
