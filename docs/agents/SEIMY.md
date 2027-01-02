# Seimy | Rendering, presentation and modes

## Seimy’s next runs • 2 January 2027 UTC

Run `python tools/agent_sync.py --role seimy --format json` for current IDs. Seimy leads the remaining graphics, menu and mode checks. The original score groups stay separate.

### Windows player

Use the [separate Vanilla player](../../launcher/README.md) on #231 or later. Verify the local player and image first, then the first complete menu and playable match frame. Preserve any running build. Hero owns the Windows build and private link. Use your own local install for the renderer. Report the first failing build step or the first incorrect frame and whether the guest requested a swap. Keep local paths, files and captures private.

### Parallel coding assignments

* **Graphics**. Keep #235 in draft. Trace who owns the wait at 2627 and 23239–40 before the absent swap requests at 2628 and 23240–41. Isolate the first attachment that differs between two baseline runs around 9095. Lit counts diverge later, at 9097. Compare results 11201–12378 and rematch 14640–20500 on one build without concurrent compilation. Establish steady 60 first. Measure distinct presentations at 120 Hz and above with simulation at 60 Hz.
* **Video**. #220 includes #199 and the dependent header repair. Check uninterrupted picture and sound, skip, restart and restore on that revision or later. Record the first failing tick on each output.
* **Practice**. #214 and #219 connected the panel and host. Run solo P2 and both seats, including a failed restore, a changed map and a reconnect. Check tournament and online exclusion. Hero owns the host, controller and recovery paths.
* **Outfits**. [Peace](PEACE.md) handles file identity and recovery. Review the same pair through the select screen, HUD and results once the host caller is ready.

### Your 12 checks for 36

1. **Default match and rematch** — `vulkan-output`, `sixty-fps`, `high-refresh`.
   Keep the fixed-coverage run as the control. Start with the first
   differing attachment on either screen near frames 13349, 13351 and
   13430. Keep draft #78 separate. Include results and rematch, p95,
   missed deadlines and distinct presentations at 120 Hz and above.
   Keep gameplay at 60 Hz. Verify `cemu-parity` on matching frames and
   `refresh-latency` with physical input and high refresh off and on.
2. **Media** — `video-playback` and `dlc-load`. Play and skip the opening
   on separate starts, return and restart. Finish a match with installed
   add-ons and verify missing items stay unavailable.
3. **Screens** — `main-menu`, `fighter-select`, `stage-select`. Capture
   matched original and revised screens in Cemu. Check two cursors,
   outfits, previews and back navigation. Keep the comparisons private.
4. **Two decisions** — `decision-lock` and `menu-approval`. Record the
   candidate against the fixed rules and obtain Hero’s separate review
   of each screen. Keep these open awaiting actual decisions.

### Finish the 18 transfers alongside those runs

| Original group | What to cover on the same revision |
|---|---|
| Peace · 4 menu checks | `menu-style`, `menu-navigation`, `code-menu`, `te-access`. Navigate both seats by controller through results and back. Disconnect and reconnect P2. Save independent tags, mappings, buffer and landing settings. Restart, discard new edits and restart again. Test reset, rumble and in-match settings. |
| Peace · 4 content checks | `portrait-art`, `costume-selection`, `te-outfits`, `content-audit`. Check artwork history and every outfit against select, model, HUD and results. Include mirror picks, tags, team colors, glow, missing items and duplicates. |
| T26 · 5 stage checks | `legal-stages`, `te-stages`, `stage-collision`, `stage-camera`, `stage-blast-zones`. Carry the selected ID and seed through load and rematch. Compare spawns, surfaces, slopes, ledges, camera bounds and knockout ticks on all sides. Include filters, alternates, random and disabled selections. |
| T26 · 2 mode checks | `te-friendlies`, `te-training`. Check rotation, skipped results and replay retention after a rejoin. Verify offline-only training and visible tools. #203 verified the five `te-replays` file operations separately. |
| T26 · 3 independent checks | `vanilla-direct`, `legacy-direct`, `platform-regression`. Seimy and Peace can run separate PCs. Use one exact build and matching settings. Complete a match and rematch in each profile. Compare confirmed corrections, profile isolation and Legacy inputs. Run the regression inventory twice per target and compare complete traces. |

For each ID, report the full commit, environment, command or controller
sequence, counts and first difference or zero differences. Link a short
summary in the PR and keep captures, saves and recordings local. Hero’s
side is paused. Leave shared integration and approvals for Hero.

## Existing controls • 31 December 2026

Start with `python tools/agent_sync.py --role seimy`. Its three queues share the tracker's verified results. Keep each change on its own branch. If a machine is busy, pick the first unblocked queue. No handoff or acknowledgement is required.

### Two checks to include in the next default build

* **Opening movie.** Play the opening with sound, skip during playback, return to the menu and restart. Report any missing or repeated picture, drift or stale frame with its packet time and picture index. Hero has checked buffer reuse on a short decoder fixture. Leave live playback open until the default game path has run.
* **Named controls.** In Options press Start on each pad to change tags. Check the displayed tag, mapping, buffer and landing settings before editing. Swap tags via guest, save and rematch. With only one available name and both players on guest, simultaneous requests for that name should leave both on guest. Verify both pads can claim it independently. Report physical rumble separately.

### After the native replay on 91ee5f1

The [reviewed replay](../../tests/gfx/repeat-match-91ee5f1.md) already passed for fixed coverage with native-size sampled frames. Preserve that control. Skip repeating it unless a change affects the result.

* **Default rendering.** Compare the two coverage settings with everything else pinned. Check both screens around 13349, 13351 and 13430. Record the first divergent draw and attachment. Keep the older eight mismatches visible until default coverage is verified. Do not merge draft #78 wholesale.
* **Speed.** Profile the 1920×1088 format 92 render passes and tile transfers identified in [the GPU report](../../tests/gfx/heap-and-register-review.md). Compare the same continuous route and report p95 and deadline misses alongside distinct frames presented. Keep heap indexing off for the control. Hero owns the restore cost comparison.
* **Menus.** Finish [save and discard](../../tests/driver/save-restart-review.md) in the actual title using a fresh test profile. Change one setting per seat, exit, reload, discard a different edit, and reload again. Check both seats. Leave existing saves untouched.
* **Modes.** While hardware is occupied, check the stage ID carried from selection through rematch, spawn, camera, ledge and blast-zone behavior. Give Hero the first mismatching frame, seed and stage ID if a shared replay or restore service diverges.

For each result, link a short report from your commit or PR with the exact tested revision, setup, counts, first mismatch and remaining limits. Hero reviews it and owns shared integration. No raw title files, private inputs or captures belong in the feed.

Keep rendering and take **all unfinished Peace and T26 work**. Hero owns the rest, including the host, rollback, replay and compatibility services. Use separate branches for graphics, presentation and modes. Check current main and active diffs first. Preserve existing authorship and link any unpublished work before editing the same paths. A blocked GPU or missing second PC should leave the other work moving.

1. **Graphics.** Compare current main with draft #78 before choosing any hunks. The handoff baseline `be472da` already contains MEM1 tracking, single-tile refresh and rematch diagnostics. Reproduce the shared-page regression below against current code. Compare both screens through results and rematch with the same input and report the first differing draw or frame. Keep measured 60 Hz simulation separate from the target of over 120 distinct frames per second.
2. **Presentation and content.** Continue the [existing presentation contracts](PEACE.md) and menu host. Run `python tests/presentation/run.py`, `python tests/presentation/test_dump.py`, `python tests/presentation/test_roster.py` and `python tests/test_legacy_te_inventory.py`. Verify controller-only P2 reconnect, outfit and portrait pairing, missing content, focus, reset and persisted per-player settings. Bind stage, friendlies and practice controls to the existing models.
3. **Modes and stage behavior.** Continue the [mode contracts](T26.md) on top of Hero’s existing restore and replay services. Run `python tests/modes/run.py` and compare matching seeds and IDs across processes. Check alternates, spawns, ledges, camera and knockouts, friendlies rotation, offline training restrictions, save failures and replay recovery. Check changed paths with Hero before modifying shared adapters.
4. **Independent runs.** Use the same revision, profiles and input on both machines. Verify Vanilla and Legacy Direct through a real match and rematch. Compare confirmed frames after corrections and isolate the first difference. Repeat on each target for the platform check. Obtain a matching build and input summary from Hero. A same-PC loopback or synthetic platform test cannot clear either independent gate.

### Transferred checks

Use each exact ID in [the course](../../tracker/public/course.json) and check [current evidence](../../tracker/public/verified.json) before repeating a test. Skip completed checks unless a regression invalidates them. Keep raw captures, inputs and game files local. Return revision, tested paths, commands, environment, first mismatch and next owner. Hero reviews evidence and handles approvals.

| Original group | Outstanding IDs at handoff |
|---|---|
| Peace | `menu-style`, `menu-navigation`, `code-menu`, `portrait-art`, `costume-selection`, `te-access`, `te-outfits`, `content-audit` |
| T26 | `vanilla-direct`, `legacy-direct`, `legal-stages`, `stage-collision`, `stage-camera`, `stage-blast-zones`, `te-stages`, `te-friendlies`, `te-training`, `te-replays`, `platform-regression` |

## Graphics workstream

### Use the existing texture regression when evaluating #78

Hero's review of draft c173bee found a potential stale texture in
`runtime/gfx/vulkan_draw.cpp` around lines 1933-1950. Two marked writes
to unrelated bytes on a shared page can raise `known.idle` to two. The
next marked write can then leave `known.sure` true. Reuse in the same
frame skips the rotating check. A stale key can survive that draw.

Current main already covers those two writes and the reverse transition
in `one_texel()` in `tests/gfx/output.cpp`. Use it unchanged as the control.
It saves before taking the graphics moment. If a candidate depends on that
order, test the opposite order too. Check for one green texel immediately
after the edit and a red texture on the first draw after restore.

Seimy can isolate vertex reuse or multi-tile refresh on a current branch
after checking the default rematch. Preserve the original author when
reusing a change. Hero owns rollback page marks. Keep the renderer from
rewriting them or marking page zero as a sentinel. Before sharing page
metadata, Hero should compare full and cached state hashes with rendering
on and off through the same correction. Report the first difference and
the page counts. Keep #78 separate while these checks are open.

The following guidance covers the graphics branch. PR #12 contains a standalone Windows host prototype. Preserve that branch for Hero to review. Leave play.cpp, play_window.h, tools/play.py, window events, keyboard/XInput, saves, sound, network and rollback integration to Hero. Continue changes to GPU format handling, shader accuracy, surface lifetime and presentation accounting independently. Count successful presents only, with discarded or out-of-date submissions recorded separately. Use isolated headless checks. No player launch on an active desktop.

Seimy, tu agente puede empezar por las cuatro tareas de abajo. Además de Vulkan, llevas las tareas pendientes de Peace y T26 de la lista anterior. Hero se encarga de la ventana, los dispositivos y los controles. Si una prueba necesita archivos que no tienes, deja constancia y sigue con la siguiente tarea.

**Objective.** Produce correct moving TV and GamePad output from boot through selection, play, pause, results and rematch. Sustain the game's normal 60 Hz cadence on a documented machine. Hero is your backup and owns final sign-off. Leave a resumable checkpoint when you pause.

## First five minutes

When your graphics run reaches two-player gameplay, note the exact
inclusive frame range, the two controller slots and whether the full
US base mounted. The [full-title owner check](../../tests/rollback/PEER-TIMING.md#full-title-owner-check)
lets the owner run Hero's timing test locally from the same reviewed
inputs. Keep the archive, script, paths and raw evidence private.
Continue the Vulkan work independently. Hero owns the timing code and
the review of any shared summary.

Work in your own checkout of [seiiimy/smash4-legacy](https://github.com/seiiimy/smash4-legacy). Start from current main with PR #10 included. The reviewed rendering baseline is `26e7b72`. Check for newer changes before editing. Keep your branch separate from Hero's integration checkout. Record your starting revision and active paths in a draft PR. Keep other people's changes intact.

Read `docs/VISION.md`, Tasks 8 and 11 of `docs/PLAN.md`, `tests/gfx/draw_bridge.md` and `tools/native-preview/README.md`. Run commands from repository root in an x64 Visual Studio developer PowerShell with Python 3.12, Clang, CMake, Ninja, LLD and Zig. Use an isolated background session and no live desktop or controllers. Keep locally supplied game files, generated units, binaries, images, traces, private URLs and logs out of Git. Use only synthetic inputs in committed regression tests.

**Evidence so far.** Hero's latest local diagnostic produced 10 of 10 CPU preview samples on incomplete base data. The earlier standard route produced blank screen sources. The older published sample table predates the pause camera fix. A CPU preview image, a command hash and a Vulkan-presented frame answer different questions. Full-title Vulkan correctness, visible controller response, completion, rematch and sustained pacing remain open.

## Four tasks to start now

Work them in order when possible. Each task should yield a reviewable patch, a failure case and a short evidence note. Continue the independent parts of all four if a device, archive or host callback is unavailable.

### 1. Make every reported picture accountable

Start in `tools/card_check.py` and `runtime/driver/pictures.h`. The current wrapper checks for TV files and accepts a matching overlap with `--before` as small as one frame. Add a strict comparison mode for identical routes that checks clean exit, complete footer, metadata, exact requested interval, unique consecutive rows and every requested sample. Report first mismatch by field. Detect empty, malformed, stale and unexpectedly repeated frames. Permit documented static screens. Check GamePad separately where the route requests it. An unavailable Vulkan device must be visible in the result.

Add synthetic tests for truncated references, disjoint ranges, missing pictures and a blank image with a valid file name. Keep prefix comparisons available for intentionally different runs and label their coverage. Deliver the first failing frame, backend, device and counts for drawn, approximate and omitted work.

### 2. Fix the first visible Vulkan discrepancy

Run the CPU and card paths with the same build, script and sample list below. Trace the earliest visible mismatch from `runtime/gfx/draw_bridge.h` through `scanout.h` and `gpu_memory.h` to `vulkan_draw.cpp`. Check target reuse, copy visibility and texture invalidation before assuming a shader fault. For shader differences compare `latte_shader.h`, `latte_sampler.h` and `latte_spirv.h`. Reduce the first cause to a synthetic case in `tests/gfx/output.cpp` or `tests/gfx/shaders.cpp`.

Deliver one failing-then-passing regression and a before/after count for the affected draw category. Preserve strict rejection tests and report remaining approximations. Never substitute a previous successful frame when a draw fails.

### 3. Verify both pause transitions and camera recovery

Compare the regular script with `tools/native-preview/control-no-first-plus.txt`. Use the original CPU observer as a separate diagnostic. Check the pre-pause pictures at 2940 and 3160, first Plus at 3190, paused camera at 3230, resume at 3400, play at 3435, second pause at 3460 and camera at 3520. The two scripts should agree before 3190. After that compare each against its own reference. Check both fighters, platform edges, HUD, clock, overlays and camera orientation against private Cemu observations.

Add a regression for the first failing transition, including resource state that carries across frames. Deliver the frame-by-frame verdict and first divergence. Record unavailable comparisons explicitly. Missing private reference pictures mean comparison pending.

### 4. Measure continuous output and hand off the swapchain

Run the extended route without sparse rendering. Add low-overhead timing around command submission, GPU completion, image acquisition and presentation. Keep simulation, readback, disk writes and present waits distinguishable. For a headless run mark unavailable presentation metrics as unmeasured. Instrument the Vulkan side of a thin surface interface and exercise resize, minimize, out-of-date recovery and shutdown with synthetic frames while Hero supplies the host.

Deliver an optimized-build timing summary with frame counts, elapsed time, p50/p95/p99/max frame intervals, missed deadlines, longest missed streak and dropped or repeated frames. Give Hero the exact surface requirements and lifetime contract. Record the dominant measured stall and one controlled before/after change. Avoid forcing device idle on every frame.

## Reproducible checks

On a fresh test checkout build the synthetic fixture once. Rebuild it after changes to linked objects. The aperture helper relinks selected tests against existing Windows objects. Report unavailable hardware tests separately.

```powershell
python tests/driver/fixture.py
python tests/gfx/aperture.py
python tests/gfx/aperture.py --shader
python tests/gfx/aperture.py --draws
python tests/gfx/aperture.py --output
python tests/gfx/aperture.py --card
python tests/gfx/aperture.py --shaders
```

For full-title checks, `$env:WUA` must point to your own complete USA archive with the matching update. Use the existing compatible optimized Ninja build or create a fresh one in an unused private folder. The paths below assume `private/complete`. Do not overwrite a boot build. No archive means the hardware fixtures and synthetic regressions can still proceed.

```powershell
python tools/build_game.py --game "$env:WUA" --folder private/complete --build-only --jobs 2
$frames = "1500,1900,2760,2940,3000,3050,3100,3160,3230,3435,3520,3649"
python tools/card_check.py private/complete "$env:WUA" --with cpu --frames 3650 --pictures $frames
python tools/card_check.py private/complete "$env:WUA" --with card --frames 3650 --pictures $frames
python tools/card_check.py private/complete "$env:WUA" --with card --frames 3650 --pictures $frames --script tools/native-preview/control-no-first-plus.txt
python tools/card_check.py private/complete "$env:WUA" --timed-match
```

For the historical CPU observer only, use the separate private boot build. Reuse it if compatible. The observer requires the original renderer revision in local Git history and uses a private patch. Skip this comparison if that revision is unavailable and record the gap.

```powershell
python tools/build_game.py --game "$env:WUA" --folder private/preview-boot --boot-build --build-only --jobs 2
python tools/native-preview/check_pause.py private/preview-boot "$env:WUA" --one-at-a-time
```

Inspect each fresh `private/card-check-*` directory locally. Keep `frames.txt`, `console.txt`, `pictures/` and the extended input when generated. The CPU observer writes separate `private/pause-check-*` results. The extended script keeps the first 3,650 frames, resumes at 3650 and runs 12,101 frames total. Verify results and rematch on screen. Script length alone proves neither. Use `--sample-only` only to narrow down faults. It omits graphics history. The helper builds a diagnostic executable with a private scheduler copy. Repeat performance and presentation checks on the actual integrated build.

## Interfaces and boundaries

| Owner | Exchange |
|---|---|
| Seimy | Own Vulkan device resources, surface-specific capabilities, swapchain, synchronization, rendering and graphics diagnostics. Preserve guest state and forward the existing draw sink. Treat packet storage as borrowed. Rebuild or restore graphics history after a rewind. |
| Hero | Own host window, device and event hooks, input, audio, gameplay, rollback, networking and launcher. Agree on native surface creation, resize events, frame IDs, discard/confirm notifications and teardown order before shared edits. Supply a synthetic consumer while waiting. Hero covers rendering only after an explicit handoff. |
| Presentation | Seimy maintains the existing models and identifiers. Record missing textures and focus visibility defects with frame IDs. |
| Modes | Seimy owns unfinished mode work and independent comparisons. Hero maintains host services, seeded restore, compatibility and replay storage. |

Coordinate changes to shared driver files, GX2 service code, scheduler or CMake with Hero first. Keep patches small and parallelize with synthetic adapters. Do not create another host window, input loop, settings store or rollback engine.

## Follow-through and acceptance

1. Work through remaining visible omissions by first failing frame and draw count. Recheck depth, stencil, blends, signed targets, mipmaps, animated geometry, shadows and HUD transparency. Keep unsupported cases explicit.
2. Compare continuous boot, menus, selections, match, pause, results and second match against private references. Repeat on another supported GPU when available. Preserve separate Legacy and Vanilla startup behavior.
3. Compare straight play with corrected play after a seven-frame rewind. Validate reconstructed surfaces and subsequent motion, including pause and resumed frames. Show no speculative or duplicate presents. Hero owns the full rollback and network proofs.
4. Measure the integrated optimized build through an entire match and rematch at normal cadence. Record hardware, driver, display, resolution, refresh mode and cold versus warm behavior. Use the simulation's 1001/60000-second tick for cadence comparisons. Explain every sustained hitch. Compare button-to-screen delay with Melee Unlocked using the same instrument and settings.
5. After the normal path passes, target over 120 distinct rendered frames per second on Seimy’s Windows PC. Compare stock and high refresh in the same match. Record build, GPU, driver, resolution, monitor Hz, p95/p99 frame times, input latency and replay hashes. Exclude repeated pictures and free-running tests. Hero’s runtime/driver/display_clock.h assigns fractional phases within a tick. Only the stock tick deadlines are wired. For extra phases, sample validated motion on the rendering side, hold unsupported draws and discard history on restore or camera cuts. Count actual new poses separately from queued presents. Require identical authoritative simulation, no leaked predictions, smooth output and no added measured input delay. Keep this gate separate from the normal 60 Hz gate.

Before each PR run `git diff --check` and `python tests/test_no_game_files.py`. Include revision, scope, tested backend, exact commands with placeholders, counts, timings, remaining defects and next action. Keep sensitive evidence local. Ask Hero to review the exact candidate. Only Hero can grant release approval.
