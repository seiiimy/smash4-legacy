# Friendlies

What follows a game: the results, another game or fighter select. Legacy only. **Simulation only**, with made-up results.

| Rotation | The next game |
|---|---|
| Off | None. The results lead to fighter select |
| Same | The same stage and look |
| Random | Draw from the pool sorted by stage ID and then variant ID, using the seed |
| RoundRobin | The next one of the pool, around the end |

These are the four choices Legacy TE has for Endless Friendlies. With two controllers it is the stage that rotates. Players
taking turns would need more than two.

- **On the results**, A goes on and B goes to fighter select, from either controller.
- **With skip**, the next game starts at once. Holding B as a game ends leaves instead.
- **A tie** is a game like any other: it is counted and the rotation moves on. A game that was called off is not counted.
- **A missing controller** stops at the results, also with skip. A new game needs both. Leaving does not.
- **In competition** no rotation or skip applies. The settings are only read, so they are still there afterwards.
- **Vanilla** does nothing here.

## Replay recovery between games

Pass the finished recording to `Menus::ended` once. A failed automatic
write leaves those bytes in memory. With rotation enabled, skip results
then pauses on the results screen. The next fresh A press with both
controllers present retries the save. A failed retry leaves the score,
fighters and stage sequence unchanged. B still exits to fighter select.
The next stage confirmation retries before drawing a random stage.
Results and stage select show the pending write until it succeeds.

X in Replays saves the same pending game. Switching to manual retention
explicitly allows the next finish to replace the in-memory game. Exiting
the application loses unsaved data. The standalone regression in
`tests/presentation/friendly_retry.cpp` uses temporary in-memory storage.

## Capturing a finished local match

`host/friendly_capture.h` joins the confirmed input collector to
`Menus::ended`. Construct one `host::menu::FriendlyCapture` per local
Legacy `Go::Game` with the open menus, committed StageRun, canonical
match settings and completed driver frame before the match. Check
`ready()` before launch. The settings must describe the actual fighters,
rules, content, initial clock and save identity needed for playback.

Call `confirm` once per completed, committed step with the absolute
post-step frame, exact quantized pads and hashes. Discard the capture
on failure, desync or abort. Call `complete` once with the observed final
outcome, corresponding confirmed frame and hashes, and current raw
controllers. A missing return value indicates invalid completion. Keep
the existing session and handle the error. Never substitute a tie.
On success handle the returned `next` exactly as a menu event. Do not call
`Menus::ended` again. A failed automatic write is reported separately
and uses the retry flow above.

`tests/presentation/friendly_capture.cpp` exercises this boundary with
synthetic inputs. The real player still needs an authoritative title
result, an active menu owner and a way to launch the next selected game.
Neither exit nor reaching a requested frame count establishes a winner.

## Host hook needed

| When | Call |
|---|---|
| The first game starts | `games.open(pool, select.pick(), settings, seed, competitive, descriptor.profile)` |
| A game ends | `games.finished(outcome, pads.read(frame))`, once |
| Every menu frame on the results | `games.tick(pads.read(frame))` |

Both answer with what to do: `Results`, `Game` on `games.stage()`, `Select`, or `None`. The host decides what competitive means.
Outfits and fighters stay as fighter select has them.

Still open, in the game: long real runs, skipping the real results screen, and pulling a controller during a game.
