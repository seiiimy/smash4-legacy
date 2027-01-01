# Same-PC performance review

Hero owns the before-release comparison. Record the result on [Legacy](https://smash4-legacy.pages.dev/#shootout) and Relay. Preserve the measurements when another team takes the lead. An architecture choice, a build or a higher interpolated frame count cannot establish a win.

## Windows comparison list · 26 December 2026

| Target | What to measure | Current evidence |
| --- | --- | --- |
| [Smash4PC v0.1.2](https://github.com/josiahg2502-glitch/Smash4PC/releases/tag/v0.1.2) | US Wii U native Windows port. Use the standard supported release build for performance. Separate its host video stream from rollback. | Download digest matched. A muted compatibility executable ran with the null backend and partial data. No rendered match. |
| [Cemu 2.6](https://github.com/cemu-project/Cemu/releases/tag/v2.6) | Stock US Wii U emulator control. Record all graphics packs and use stock physics. | Runtime located locally. No comparable match. |
| [4Glory](https://4glory.gg/) with Cemu-Poyo | Stock US rules. Distinguish the [experimental emulator](https://github.com/skierrz/Cemu-Poyo) from an actual shipped bundle. | [Release feed](https://4glory.gg/v1/releases) on January 1, 2027 listed 0.3.37 as current and 0.3.34 as the online minimum. The earlier installer check covered 0.3.17 only. [Setup](https://4glory.gg/setup/) requires game data and alpha access. |
| [4Glory with 4xM](https://4glory.gg/v1/changelogs) | Their integrated 1.8.2 package against Legacy in a matched workload. | Identified in their changelogs. This is a separate ruleset. [Upstream 4XM v1.8.1](https://github.com/stinny7/4XM/releases/tag/v1.8.1) is mod content. Record its version and host separately if tested. |
| 4Glory native | Record the executable and the running backend independently. Add a required stock control when accessible. | Advertised on [4Glory's site](https://4glory.gg/). The installer alone does not prove distribution of a separate native executable. |
| [SmashRecomp 0.1.0](https://github.com/ShadowHedgehog76/SmashRecomp/releases/tag/v0.1.0) | Historic EU build. Require matching EU data and a separate compatible candidate before making a speed claim. | Public repository and release lookup returned 404 during this review. Recheck at candidate freeze. |

Nintendo [For Glory](https://www.smashbros.com/wiiu-3ds/en-uk/howto/gamemode1.html) is an online mode. [SuperSmashBros3DSRECOMP](https://github.com/nvd123-YT/SuperSmashBros3DSRECOMP/releases/tag/v1.0.2) targets the separate 3DS title. Decaf remains a compatibility lead until it can play this workload. Keep console-only targets, fighters imported into other games, duplicate forks, 3DS timings and unavailable builds out of the Wii U ranking.

Repeat discovery before every release. Search GitHub releases and forks, upstream mod pages, official feeds and maintained emulator compatibility lists. Check package signatures and digests, region, mod revision and availability. Record the search date, new runnable targets, failures and access constraints. Add every independent applicable runtime to the required controls in both graders. Do not silently omit slow, broken or inaccessible controls or claim to beat a build we could not run.

## Initial local diagnostics

On the same Windows machine, the US update matched v304. Four loose archives lack the full base identity, opening movie and menu audio. The public [null backend](https://github.com/josiahg2502-glitch/Smash4PC/blob/v0.1.2/runtime/src/gpu/null_backend.cpp) reported 42.2 and 58.6 swaps per second in its first two ten-second windows. This was a bounded 26-second startup with no rendering, audio, account, real input or match. The separate optimized Legacy diagnostic labelled 5a5c36e-probe completed two neutral 1,200-frame startups in 19.469 and 23.172 seconds. Only the final two trace rows were retained and they agreed. The clocks, counters, executable variants and data mounts differ. No ratio or winner can be inferred.

## Measurement contract

1. Use the same PC, power policy, thermals, driver, USB path, display, supported resolution, Vulkan settings, VSync, 60 Hz simulation, exact region, game revision, DLC, stage, fighters, costumes, seed and timed inputs. Verify the running executable digest for every trial. Use independent disposable saves and caches. Keep all raw data private. Isolate every process and mute playback while preserving equivalent audio work. Never commandeer a player's live desktop or controllers.
2. Pair Vanilla with the stock controls. Pair Legacy with 4xM as a different-rules workload. Confirm gameplay using synchronized observable outcomes and event checkpoints. Never compare unrelated engines' internal memory hashes. Verify each build's own replay, results and effects. Reject desyncs, dropped or duplicated ticks, skipped rendering, slowed game clocks, animation interpolation as extra ticks, hidden quality reductions and incomplete matches.
3. Measure 14 independently restarted pairs per control for each of cold and warm shader caches. Alternate AB then BA. The candidate goes first in the first pair. Each run covers at least 3,600 actual match ticks and 30 instrumented presses. Keep menu-to-first-input, first visible frame, load times, CPU and GPU costs, missed vblanks, VRAM and a 30-minute soak with rematches separately. Repeat the release matrix for representative stages, fighters, effects and hardware tiers. Keep every run, including losses. Investigate outliers without picking a best run.
4. Measure active simulation work per unique tick with matching boundaries excluding sleeps and presentation waits. Measure actual displayed intervals and physical input-to-photon delay independently with a common capture method. A frame limiter, a null renderer or a CPU submission timestamp cannot provide these numbers. If a runner lacks equivalent timing hooks, keep it listed as unmeasured until instrumented.
5. Use the paired median approach from the Melee comparison. The proposed substantial lead is at least **20% less p95 simulation work** per control in each cache condition. Require a positive lower bound on the paired improvement and no median regression in p99 displayed intervals or p95 press-to-photon latency. Each improvement equals 100 × (reference time − candidate time) / reference time. The third and twelfth ordered improvements give a conservative median interval for 14 independent pairs. This is an engineering target pending Hero review. Report negative and inconclusive results.
6. Independently test direct rollback on two physical PCs. Repeat local, 40, 80 and 120 ms one-way, asymmetric links, jitter, loss, reordering, real internet and long-distance play. Alternate hosts and player slots. Track stalls, late corrections, early input gain, full restore plus seven steps, output agreement and rematches. Keep streaming and rollback in separate categories. Existing 10,000-window, sub-12 ms and release approval requirements still apply.

## Evidence

Run from the repo root with private paths. The preflight never starts the game.

```powershell
python -B tools/pc_benchmark_preflight.py --base $base --update $update --smash4pc-zip $zip --cemu $cemu --fourglory-installer $installer
python -B tests/release/shootout.py private/review/shootout.json --revision $revision
python -B tests/release/audit.py --candidate private/review --catalog private/catalog.json --revision $revision
```

The [grader](../tests/release/shootout.py) consumes the private file. The [schema example](../tests/release/test_shootout.py) is synthetic and for negative tests only. Use schema 1, scope `real-pc-match`, full candidate revision, a SHA-256 host fingerprint, executable digest and a reviewed inventory mapping each control ID to stock or mod. Under controls record version, executable and package digests, plus 28 ordered pairs, cold first. SHA-256 values bind individual raw traces, settings, input scripts, normalized outcomes and scenes. Use sorted unique [microseconds, count] histograms for work, displayed intervals and button response. Keep raw captures for independent review. The grader checks structure and statistics. It cannot establish that a claimed capture really happened. Review raw traces and verify their provenance before submitting aggregate metrics as `metrics.shootout` for candidate review. A changed receipt invalidates the private review identity. No game content, executable, private path or raw trace belongs on either site.
