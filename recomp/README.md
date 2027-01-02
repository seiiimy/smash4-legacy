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

### Indirect call sites

For an isolated comparison build define `S4_LOCAL_CALL_SITES=1` consistently
in **all** generated and runtime translation units. Start with a fresh build
directory. This inlines the mutable dispatch lookup and indirect call so
different guest sites can have separate host branches. Every call still
consults the current table. No dispatch target, alignment check, guest
instruction or scheduling point is skipped. Keep this option off by default.
Increased code size and instruction-cache pressure can outweigh any benefit.
Do not enable it on mock targets that provide their own `ppc::call`.

Synthetic Linux tests need the real dispatch implementation and no game data.
Build the two files separately without link-time optimization. Use Clang 18
or GCC with C++20.

    clang++-18 -std=c++20 -O3 -fno-lto -ffp-contract=off -Iruntime/ppc tests/oracle/call_sites.cpp runtime/ppc/dispatch.cpp -o stock
    clang++-18 -std=c++20 -O3 -fno-lto -ffp-contract=off -DS4_CHECK_RETURNS -DS4_LOCAL_CALL_SITES=1 -Iruntime/ppc tests/oracle/call_sites.cpp runtime/ppc/dispatch.cpp -o local
    ./local
    ./stock --bench

Only the stock executable includes both paths. Its benchmark compares
the shared branch against the inlined implementation in one process.
Mode 0 uses eight distinct fixed destinations, mode 1 one shared destination,
and mode 2 changes one destination per group. Each reports ns/call and
the median trial/stock ratio after one warmup and nine ABBA repetitions.
Lower is faster. The trial includes lookup inlining and any compiler changes
it enables. A difference does not isolate the branch predictor. Compare
binary size, full simulation, replay hashes and matched seven-step costs
before adopting any change.
