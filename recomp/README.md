# recomp

Reads `cross_f.rpx` and writes C++: one C++ function per Wii U function.

    python recomp/recomp.py private/dumps/cross_f.rpx private/generated

| File | What it does |
|---|---|
| `rpx.py` | Reads the RPX: sections, symbols, imports, relocations |
| `functions.py` | Finds every function, their inner entries and switch tables |
| `gekko.py` | Decodes instructions (from Melee Unlocked) |
| `emit.py` | Writes the C++ (from Melee Unlocked, without its Melee and Slippi parts) |
| `recomp.py` | Runs it all and writes `report.json` |

It ends with `OK: every instruction in every function decodes`, or lists what is wrong. The output is made
from the game: it stays in `private/`.

Function boundaries come from the file's symbols if it has them. Everything else is found from calls and
from code addresses stored in the file. A wrong split costs speed, not correctness.

Compile the output with the settings in the plan: `-O3 -march=x86-64-v3 -ffp-contract=off -fno-strict-aliasing`.
Add `-DS4_CHECK_RETURNS` while looking for problems: it stops at a function that returns to the wrong place.

For a separate private comparison directory, add `--widened-single`. This
experimental option skips 25-bit factor rounding only after the generator
has proved both register lanes are widened single values in the current
straight-line block. It preserves fused rounding, result precision and NaN
selection. Branches, entry labels, calls and partial FPR writes clear the proof.
Run `python -B tests/oracle/test_widened_single.py -v` with clang++ on PATH
for synthetic code generation and bit checks. Compare the full oracle and
replay traces before changing the default.

`--multi-transfer` is a separate, opt-in experiment for `lmw` and `stmw`.
For a complete main RAM range it checks the address once per instruction
and marks just the affected pages on a store. Other addresses retain the
word-by-word path, including partial writes before a fault. The generator
records `multi_transfer` in `report.json`. Use a separate private build and
compare against the same inputs with this flag off. Run
`python -B tests/oracle/test_multi_transfer.py -v` with clang++ on PATH
for the synthetic differential checks. Full replay agreement and matched
timings are still required to judge the experiment.

The experimental `--batch-reverse` option recognizes in-place word reversal
loops confined to a single locked-cache bank. The generated fast path
stops before the next scheduler poll and leaves the final iteration to
the original scalar instructions. Invalid or partial ranges use the
original accesses, including their fault order. The generator records
`batch_reverse` in `report.json`. Test with clang++ on PATH using
`python -B tests/oracle/test_reverse_words.py -v`. Keep it off in release
builds pending matched full-game results.

Use `--adjacent-psq-stores` or `--adjacent-psq-loads` in a separate private
comparison build. The flags work independently and together. Each pair
contains two consecutive non-updating `psq_st` or two `psq_l` instructions
with W and I both zero. They must share a base register, differ by eight
bytes in either direction and have no branch or alternate entry into the
second instruction. The guest GQR load and store types are checked
independently at execution time. Only complete unquantized 16-byte spans
in main RAM use the combined path. All other cases retain scalar execution
order, including partial writes and complete register pairs before faults.

Each enabled option adds its flag and the number of nonoverlapping sites
(`adjacent_psq_store_sites` or `adjacent_psq_load_sites`) to `report.json`.
A separate diagnostic build can define `S4_COUNT_ADJACENT_PSQ` consistently
across generated units to read the `fast` and `fallback` fields of
`ppc::adjacent_psq_counts` (stores) and `ppc::adjacent_psq_load_counts`
on the simulation thread.
These counters count attempts, including fallbacks that fault. Leave them
off when timing. Run `python -B tests/oracle/test_adjacent_psq.py -v` with
clang++ on PATH for the synthetic generator and native differential tests.
Keep this experiment disabled in release builds pending matched full-game
replay, seven-step correction and timing comparisons.

For hit counts only, use a private diagnostic copy of the
[`correction_cost` driver](../tests/rollback/correction_cost.cpp). In
`window`, sample the counters immediately before and after
`checked_step(pads[n])` for `trial && n < depth` on the simulation thread.
Keep deltas in a fixed seven-element array. Exclude predictions, warmups,
captures, hashes and the eighth check. After every corrected point agrees
with its reference, write the seven rows to a separate private file with
start, seat, trial, step and changed-prediction flag. Leave the standard
driver output unchanged. Discard timings from this instrumented build and
compare speed only on separate uninstrumented runs.

### Independent paired products

`--paired-products` opts into packing two independent `ps_mul` operations
and a `ps_add` consuming both products. Only non-recording instructions
in a single basic block qualify. Each product rounds to binary32 before
the addition. The generated unit retains all three scalar instructions
for unsupported targets, unsuitable operands and host modes. Use strict
floating-point settings with contraction disabled. Build for AVX only on
hosts that support it. No default compiler options change.

`paired_product_sites` in `report.json` counts eligible groups. To count
actual attempts define `S4_COUNT_PAIRED_PRODUCTS` consistently across
generated units and inspect `ppc::paired_product_counts.fast` and
`.fallback` on the simulation thread. Disable counters for timings.

Run the synthetic emitter tests and the three standalone native comparisons
on Linux x86-64 with AVX and Clang 18. No game files are needed.

    python3 -B tests/oracle/test_paired_products.py -v
    CXX=clang++-18 python3 -B tests/oracle/test_paired_products.py --native

Use a separate private output directory for opt-in builds. Keep this
experiment off in release builds pending matched full-game replay,
seven-step correction and timing checks.

### Cross-unit leaf calls

Use `--inline-leaves` in a separate private comparison build. The generator
substitutes up to four ordinary accessor or integer instructions followed by
a plain return at direct linked calls to another generated translation
unit. It keeps the standalone functions, LR writes and return checks. Calls
within one unit, indirect and tail branches, imported functions, alternate
entries and nonlocal jumps keep their normal paths. The report includes
`inline_leaf_sites`, a static count of eligible calls. This experiment
does not enable link-time optimization or change release defaults.

Run the synthetic checks on Linux with Clang or GCC. The optional timing
fixture compiles two separate generated units plus the harness without LTO.
The native check enables return assertions. The benchmark repeats correctness
checks with the normal return policy before timing.
It measures three cross-unit leaf calls per iteration, with changing inputs,
polls, matching checksums, a warmup and nine ABBA repetitions. A ratio below
one means the trial took less time in this workload. The compiler may also
simplify the arithmetic and loads it can now see. This does not establish a
title speedup. Compare code size and whole-game traces, polls, recovery
hashes and matched seven-step timings before adopting the option.

    python3 -B tests/oracle/test_inline_leaves.py -v
    CXX=clang++-18 python3 -B tests/oracle/test_inline_leaves.py --native
    CXX=clang++-18 python3 -B tests/oracle/test_inline_leaves.py --bench

Use `--fold-countdowns` only in a separate comparison build. A recognized
loop contains exactly an addic. with a negative immediate and identical
source and destination followed by a relative non-linking bge on CR0
back to that instruction. The generated helper combines nonnegative
decrements before the next poll. It retains the original instructions
for the poll and exit, and recomputes its prefix from the live register
on every resume. Negative inputs and noncanonical sticky overflow retain
scalar execution. No memory instruction or scheduler callback is removed.

With this option, `countdown_sites` in the report counts recognized static
loops. Run the source tests and separate C++20 differential as follows.

    python -I -B tests/oracle/test_countdown.py -v
    python -I -B tests/oracle/test_countdown.py --native

The synthetic comparison reports callback snapshots and both timing orders
for several loop lengths. Measure real hit counts, replay agreement and
whole-correction timings separately before considering a default change.

### Native simulation comparison

Use two different names below `private` on an x86-64-v3 host. This builds
the player, headless, rollback_trial and correction_cost without starting
them. Use the same source revision, compiler, return checks and input files.

```powershell
py -3.12 tools/build_game.py --game "$game" --folder private/control --player --full-route-build
py -3.12 tools/build_game.py --game "$game" --folder private/simulation-trial --simulation-trial
py -3.12 -m launcher.client --profile vanilla --player-build simulation-trial --check-player "$game"
```

The trial combines word reversal, widened single arithmetic, cross-unit
leaf calls, countdowns, paired-single transfers and mutex writes.
It now emits paired arithmetic and scalar fused operations, inlines
two-lane transfers, groups consecutive scalar stores and combines eligible
copy loops. The report
lists the emitted site counts. These are static counts. Use fresh
directories to preserve any earlier pair for comparison.

The generation receipt includes the exact switches. A normal rebuild
resets the native experiments and the private wait, color and slice
diagnostics. The default launcher and direct title peers exclude trials.

For a synthetic comparison on x86-64-v3 with Clang, run
`python -IB tests/oracle/bench_combined.py --run` in a development shell.
This compares the previous trial against the new paired helpers. It
includes feedback into an overlapping coefficient, the same loop with
disjoint memory, and a scheduler that changes both data and quantization.
The benchmark checks CPU state, memory and dirty pages at polls and step
boundaries. It measures seven passes of a small guest loop without
restoring a game. Use `python -IB tests/oracle/test_scalar_mac.py --native`
and `--bench` separately for scalar correctness and timings.

Use the same independently reviewed two-player input and file set on
each PC. Plan all four runs in order from the repository root.

```powershell
py -3.12 tests/rollback/run_pair.py --game "$game" --control private/control --trial private/simulation-trial --script "$script" --review "$review" --out private/new-pair
```

Use repo-relative paths under `private/` for the two builds, script,
review and fresh output folder. The plan uses the checks in
`tests/rollback/full_route.py`. Review it before adding `--run` on an
idle machine. `--diagnostic` allows a shorter reviewed route.

Each arm runs separately in A1, B1, B2, A2 order. The next arm starts
only after the current pair of straight traces, trial receipt and
correction sweep have passed validation against the available controls.
A mismatch withholds all timing results. Keep the complete output private.

To recheck existing results in their original order, use
`python -B tests/rollback/compare_routes.py private/new-pair/A1 private/new-pair/B1 private/new-pair/B2 private/new-pair/A2`.
Raw sweep samples include every outlier. Continuous trials retain only
verifier counts and timing summaries, so compare those per run. The reader
cannot independently prove chronology, binary provenance or trial hashes
that were never written. No synthetic or diagnostic timing grants release
credit.
