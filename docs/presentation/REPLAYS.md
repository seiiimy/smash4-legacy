# Replay controls

Saves games, lists them and plays them back from the pads alone. Legacy only. **Simulation only**, with made-up games.

A recording has the build, the settings, both pads of every frame and a hash of the game at the end. The settings are the
host's own bytes for everything that has to be equal at the start, such as `mu_net::serialize` of the session descriptor.
Pads are stored as the eight bytes that already go over the network, so record the pad that the driver was given.

| In the replay list | Action |
|---|---|
| Up and down | Game, newest first |
| A | Play |
| X | Save the previous game, if autosave did not, and every autosave that failed |
| B | Leave |

- **Autosave** saves each game as it ends. Switching it off affects future games. Any failed autosaves
  still wait for a retry. In manual mode only the most recent manual game is kept.
- **An autosave that fails is not replaced by the next game.** It waits in memory, and every later save takes it along, in the
  order of the games. Friendlies with a rotation wait for it before the next game. Everything else goes on, a tournament set
  too, and the results, the main menu and the replay list say how many are not saved. Up to 64 MB wait, which is over a hundred
  games of eight minutes. Then the oldest go. Closing the program loses them.
- **One game is one file**, with the number after the highest one. An earlier file is never replaced. A failed save can be
  tried again.
- **A file that cannot be played stays in the list** and says why: `Missing`, `Corrupt` or `OtherBuild`. Each file has a
  checksum over all of it. It finds damage, not tampering.
- **Playback refuses** another build or other settings before the first frame. At the end `same_end` says whether the game
  got to the same place.
- **Vanilla** never touches the folder.

## Host integration

[The modes adapter](../../game/modes/replay.h) supplies a disk store and confirmed input collector. The visible player still needs to call it. Choose a private, dedicated Legacy directory on a filesystem supporting hard links. The store closes each temporary file before publishing it under a new name. If storage is unavailable, retain the menu and retry with `save_previous`.

1. Start a `modes::ConfirmedReplay` from the validated stage run and canonical match settings. Include content identity, both fighters, settings, save identity and initial clock. Use the same build as the menu. Keep private device names and credentials out of that payload.
2. Only in the live Legacy match observer, call `confirm(f.number, f.pads, f.hashes.memory)` on each confirmed frame from `DriverMatch`. Stop collecting on failure. Discard a desynchronized or aborted match.
3. After both sides agree on the end frame, pass the result of `finish(final_frame)` to `Replays::finished` if present. During playback use `replay_settings(stage, match)` with the independently reconstructed start state and require an exact match. Never feed playback into the recorder.

Run `python -B tests/modes/run.py` to check two processes using synthetic inputs. Its terminal value checks the input sequence only. The session test `checkpoint_match` checks that both confirmed pads reflect the corrected timeline through rematch.

| When | Call |
|---|---|
| A Legacy session starts | `replays.open(store, revision, autosave, descriptor.profile)` |
| A game ends | `replays.finished({"", settings, pads, driver::hashes().memory})` |
| The replay list opens, and every menu frame | `replays.refresh()`, then `replays.tick(pads.read(frame))` |
| `Confirm` | Start the game with `replays.pick()->settings`, then `playback.start(*replays.pick(), revision, settings)` |
| Every frame of a replay | `driver::step(*playback.next())` until `done()`, then `playback.same_end(driver::hashes().memory)` |

The `ReplayStore` is a folder in the Legacy profile. It has to write a file completely or not at all, for example under
another name first. It also needs the start time, the saves and the content that the game began with to be the same.

Recordings are made from a real game, so keep them private.

Still open, in the game: a real match played back to the same end, after a restart too.
