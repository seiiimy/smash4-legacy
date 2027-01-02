# Peace | Player menus and content

## Installed outfits and recovery

#230 distinguishes old lists from damaged ones. #232 queues failed autosaves, and #238 keeps the last failed automatic save when switching to manual. Test a disconnect while the other player retries. Check one result, one save per game, one rotation and no extra score on rejoin. Keep the per-seat settings snapshot through the retry.

For `costume-selection` and `te-outfits`, include all 16 stock Little Mac outfits after #233. Repeat the damaged file cases for Random and Round Robin, with results shown and skipped. Compare the next eight games with an uninterrupted set. Hero owns `host/menu_bridge.h`, the launch caller and cancellation. Coordinate any changes to the catalog interface first.

Compare synthetic installed files with `roster.py` and the per-seat settings snapshot. Swap a regular model or stock file, change a team assignment, swap tags and try a mirror match. Require rejection on the correct port, preserve the other seat and retest after repairing the file. Check the same path on rematch and after P2 reconnect. Document what older lists can detect. Preserve Vanilla isolation.

Send only source and synthetic tests. Keep all title content, local file names and captures private. No manual playtest requested.

## Historical coverage • 29 December 2026

[Seimy](SEIMY.md) takes all unfinished work in this group. Preserve completed work, working files and attribution. Link any existing branch, draft, tested revision and first failure to Seimy and Hero when authorized. Hold new implementation unless explicitly reassigned. Report conflicting edits before they are merged. Respect stops and local sync preferences.

---

The original brief below is historical. Seimy can use its interfaces, tests and prior results when continuing from current main. [START](START.md) takes precedence over old assignments and branch instructions.

## Mission and ownership

Make a two-player Legacy session navigable by controller from title through selections and back, with the correct clothing, portraits, stocks, tags and settings on both ports. Legacy is the default. Vanilla is a separate stock session with direct-connect rollback. Bypass every Legacy menu, setting, assist and cosmetic in Vanilla. Keep the presentation fast and legible in the Legacy TE style. Hero decides whether the visual comparisons pass.

The current estimate assigns Peace **13 of 100 project points**. Four cover outfit selection and teams, four cover roster content and provenance, two cover menu navigation and visual integration, and three cover controls and access. These are scope weights. The first four tasks below are milestones within them. The former 25-point assignment included 12 points now owned by T26. Preserve Peace's authorship of the initial models.

| Owner | Interface and boundary |
|---|---|
| Peace | Own the menu shell, selection, preview data, outfits, player options, tags and content auditing. Work inside `game/presentation/`, `tests/presentation/`, `tools/presentation/` and `docs/presentation/`. Favor additive files while Hero integrates. |
| Modes | Hero owns implementation. Peace owns the controls. T26 reviews independent results. |
| Seimy | Own Vulkan, graphics, visual direction, menu art and high refresh. Request named layers and report missing ones. Keep renderer edits with Seimy. |
| Hero | Own current PR fixes and integration, guest bindings, host, controls in gameplay, rollback, networking, launcher, tracker and release review. Route changes to shared files through Hero. |

## Find the right baseline

The upstream is [seiiimy/smash4-legacy](https://github.com/seiiimy/smash4-legacy). Peace's checked fork was `GurekamDhillon/smash4-legacy`. Use the existing checkout and check remotes first. Keep a clean worktree for new work. Never reset, force-push or overwrite another agent's branch.

```sh
git status --short --branch
git remote -v
git fetch upstream --prune
git log -8 --oneline upstream/main
git log -8 --oneline --all -- game/presentation tests/presentation
git ls-tree -r --name-only upstream/main -- game/presentation tools/presentation
```

If the fork lacks `upstream`, add it with `git remote add upstream https://github.com/seiiimy/smash4-legacy.git`. If the remote names differ, use the actual upstream name. Use the latest reviewed integration containing the model files and Hero's fixes. If main contains that work, start with `git switch -c peace/player-panels upstream/main`. Otherwise use the team integration ref in a separate worktree. If that ref is unavailable, inspect the PRs directly and build against #11 in isolation.

```sh
git fetch upstream refs/pull/11/head:refs/remotes/review/peace-11 refs/pull/4/head:refs/remotes/review/peace-4
git worktree add -b peace/player-panels ../peace-player-panels refs/remotes/review/peace-11
git worktree add --detach ../peace-roster-check refs/remotes/review/peace-4
```

Use those fallback commands only for missing worktrees. Resume an existing branch in place. Run the roster tests in the checkout that actually contains #4. If basing work on #11, identify it as a dependency in the PR and show only your new range with `git diff --stat refs/remotes/review/peace-11...HEAD`. Have Hero integrate the dependency before final review against main.

### What already exists

The reviewed stack is **#2 → #3 → #5 → #6 → #7 → #8 → #9 → #11**. Each later head contains the earlier changes. **#4 is independent.** Do not cherry-pick the entire stack into a branch that already contains it. Recheck updated heads and squash merges by inspecting the files.

| PR and reviewed head | Existing work |
|---|---|
| #2 `e51e01d` | `game/presentation/outfits.h`, `menu_pads.h`, synthetic two-port fixtures, sample host in `tests/presentation/example.cpp` |
| #3 `95c716f` | Shared `menu.h`, `stages.h`, geometry comparison, alternate selection and preview IDs |
| #4 `3a79b2a` | `tools/presentation/roster.py`, `tests/presentation/test_roster.py`, `docs/presentation/ROSTER.md`. Independent audit of whole costume, portrait and stock sets |
| #5 `3665027` | `options.h`, remapping, rumble, per-player buffer and manual landing, shared switches |
| #6 `0739075` | `friendlies.h`, rematch and rotation |
| #7 `054ef6d` | `practice.h`, frame stepping and training adapters |
| #8 `ef9d4f9` | `replays.h`, replay storage interface, listing and playback |
| #9 `c42375d` | `menus.h` joins these screens into one controller flow. Tests use scripted controllers |
| #11 `0d5e0a8` | `game/presentation/stage_files.h`, `tools/presentation/{dump,level,stages,outfits}.py`, `tests/presentation/stage_files.cpp`, `test_dump.py` and `docs/presentation/DUMP.md`. Extracted file checks cannot establish in-match parity |

Hero is handling the current review fixes for disconnects during stage selection, failed rotation setup, replay naming limits, and catalog-order stability with T26. Check for those fixes before proposing any overlapping change. The isolated review checkout was named `s4-stage-order` on Hero's machine. Its uncommitted edits are absent from the original PR heads.

## First four tasks

### 1. Complete the second player panel

Start with `docs/presentation/MENUS.md`, `OUTFITS.md`, `game/presentation/{menus,outfits,menu_pads}.h`, `tests/presentation/synthetic.h` and `mod/menus/layers/layout.json`. Add a renderer-independent pair of panel descriptions and a focused C++ test, for example `game/presentation/player_panels.h` and `tests/presentation/player_panels.cpp`. Keep existing model APIs intact.

Read each port's `View` separately. Supply fighter focus, player token, outfit, portrait, stock, tag, team, glow, ready state and disconnected state. Identify missing P2 cell, token and panel layers for Seimy, using named placeholders until approved. Never substitute a CPU layer for a human player. Test simultaneous mirror picks, independent cycling, disconnect/reconnect on either port, tag changes, team changes, long tags, cancel and a controller held across a screen transition. Completion means both ports have independently asserted panel output, including an empty P2 and solo practice.

### 2. Publish a stable preview contract

Add a small value snapshot for Seimy covering the menu place, focus, both panels, selected stage and variant, preview ID, and the random or unavailable state. Read `Menus::place()`, `focus()`, `fighters().view(port)`, `stage_screen().view()` and `game()`. Keep the cursor preview distinct from the confirmed match selection. Use a single `Outfit` tuple for costume, portrait and stock. Missing or incomplete content must not mix an old portrait with a new stock or silently change a pick.

Provide a fake renderer consumer that compares snapshots after rapid switching, held inputs, missing IDs, mirrored selections, backtracking and results. Repeated preview reads must not advance RNG, change settings, reload catalogs or write saves. Let T26 choose the stage. Document exactly which stable IDs Seimy renders and how missing layers are reported. Keep real previews private.

### 3. Persist Legacy player settings and tag outfits

Implement a Legacy-only adapter for `OptionStore::load/save` and `Catalog::saved/save`. Inject a temporary profile root in tests and have Hero supply the real isolated root later. Reuse the options serialization and validation already in `options.h`. Keep tag-specific settings separate from shared rules, guests and other profiles. Store only validated IDs. Map tags to safe filenames without allowing path traversal or reserved-name collisions. Use an atomic replacement for a complete settings record, and preserve the prior valid record on failure.

Test a fresh process reopening the same temporary profile, swapped controller ports, guest tags, duplicate tags, invalid tags, missing outfits, malformed records, interrupted writes and retry. `Catalog::save` returns void, so expose failure through the adapter and document the retry signal for Hero. Vanilla must produce zero Legacy file reads and writes. T26 owns replay persistence. Do not reuse settings replacement semantics for replay creation.

### 4. Exercise the host boundary end to end

Add a headless test in `tests/presentation/` using the real menu classes, synthetic catalogs, fake host and fake renderer. Drive two distinct committed pad streams through title, main, fighters, stages, play, results, rematch and back. Include the options path before play and a separate restart. Test both controller orders, a required pad disappearing at stage confirm, held buttons, invalid rotation, mismatched assets, failed saves and competitive mode. Check Vanilla leaves stock input, saves and descriptors untouched. Verify one transition per edge, one start per match and one end callback per completed game.

Package a minimal caller and expected snapshot sequence for Hero, T26 and Seimy. Check P1 and P2 receive the right tag, outfit, buffer and landing mode after swapping ports. Keep device, visual and real-match acceptance explicitly open until someone runs those checks on the linked game.

## Host contracts to preserve

1. The four `Sources` stores must outlive `Menus`. Check `menus.open({fighters, stages, options, replays}, setup)` before any frame. Use an explicit profile, build identity, seed, tags and competition flag.
2. Feed `menus.frame(pads)` once per committed menu frame. The container already handles edges. Never double-consume input, tick during gameplay, or save on a predicted or replayed frame. A preview reads state and cannot trigger audio or persistent effects.
3. At `Go::Game` or `Go::Practice`, hand Hero the confirmed matchup and validated settings. Before handshake, use `options().apply(descriptor)` for Legacy. Remap the local gameplay pad exactly once before packing. Keep menu buttons raw. Both peers must agree on shared rules. Automatic landing recovery is default. Manual mode is per player and uses Hero's existing green success and red miss feedback.
4. Deliver `Go::Replay` to T26 using `replays().pick()`. Pass one confirmed result to `menus.ended(outcome, rawPads, recording)`. A replay must never save itself as a new match. Honor `Go::Stay`, `Go::Moved` and all return paths. Competition disables practice and friendly-only shortcuts.

## Verification and remaining queue

From the checkout root use Python 3.12, Git and Clang C++20. On Windows use the x64 developer environment. Keep work low priority and headless. The C++ runner builds each `.cpp` as its own program. Run the Python suites separately.

```sh
python tests/presentation/run.py
python tests/presentation/test_dump.py
python tests/presentation/test_roster.py
python tests/test_legacy_te_inventory.py
python tests/release/test_audit.py
python tests/test_no_game_files.py
git diff --check
git status --short --branch
```

Run the dump suite where #11 exists and the roster suite where #4 exists. If the two heads are still separate, record both revisions and repeat all suites together after integration. Run the public-file audit again after explicitly staging only the reviewed source, test and documentation files. Keep game files, generated code, extracted data, screenshots, private paths, logs, credentials, Relay links and manifests outside public commits.

Continue with the following work while devices or host integration are pending.

- Reconcile all 58 planned fighters against the independent release catalog. Require ten or more complete distinct outfits per fighter with verified provenance. Create negative cases for duplicate data, incorrect associations, missing stock icons, unclear sources and incomplete catalogs. A count from #11 cannot substitute for this review.
- With authorized local inputs only, follow `docs/presentation/DUMP.md` and `ROSTER.md`. Run `python tools/presentation/outfits.py --game "<game folder>" --update "<update folder>"` and `python tools/presentation/roster.py --manifest private/roster.json --content private/review --catalog private/catalog.json`. Share aggregate counts only. Review original portrait pose and layer history privately with Hero.
- Finish access and visual review across navigation, visible focus, remapping, rumble, scrolling, tags, activation choices, item/page resets, results and repeated sessions. Ask Seimy for approved layers and Hero for the linked test build. Capture real two-controller evidence privately, including stock Vanilla isolation.
- Reference tracker IDs `costume-selection`, `te-outfits`, `portrait-art`, `content-audit`, `menu-navigation`, `menu-style`, `te-access` and `code-menu`. Report synthetic, file, device and live results separately. Hero updates the tracker.

## Resume when another teammate stalls

Check the [Relay journal](https://relay-duo.pages.dev/?smash&journal), [tracker](https://smash4-legacy.pages.dev/#activity), open PRs and last known revision. Relay snapshots expire. Silence alone does not transfer ownership. Compare actual file histories and identify the first untested boundary. If a hook is missing, publish the exact signature and a failing synthetic example, continue other rows, and keep the real gate open. If Hero hands over a stalled teammate's task, branch from that teammate's recorded head in a separate worktree, rerun their last test, and extend the smallest missing adapter. Preserve authorship. Avoid rewriting their branch or implementing a second stage or mode system.

End each work session with a resumable note. Include branch and SHA, base and dependencies, owned files, completed behavior, exact test commands and counts, remaining live checks, first failure, requested hook and next concrete task. Keep local commits visible through Peace's configured Relay hook. A draft PR or green synthetic test does not grant release acceptance.
