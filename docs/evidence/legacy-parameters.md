# Offline Legacy movement and landing checks

These switches require a local Legacy session with a full game. The [offline launcher](../../launcher/README.md) defaults to automatic landing and limited jump filtering. The native player and headless driver require explicit flags. Neither the launcher defaults nor the network profile import a movement file.

## What changes

* `--legacy-auto-landing yes` shortens the native landing parameter for neutral, forward, back, up and down aerials. Each duration becomes half its old value rounded down to an integer, with a one-tick minimum. The title decides whether the attack has a lagged landing. Other actions still use their own durations. This experiment uses the current title's parameter values. Matching Melee's individual move data and the optional manual timing rule are separate tasks.
* `--legacy-dash FILE` reads the 23 returning fighters' initial dash speeds from [the locally prepared table](../../game/prepare.py). It joins character codes to internal fighter kinds. Character-select positions are unsuitable for this lookup. The experiment preserves the other 42 parameter rows and every other attribute.
* `--legacy-run yes` adds the two acceleration terms and maximum speed to either `--legacy-dash FILE` or `--legacy-movement FILE` in the native player and headless driver. The latter also selects [jump startup](jump-squat.md). The existing private v1 file already carries all three run fields. Record and play back with the same switches. The player rejects a different run setting even if the file is identical.
* `--legacy-jump-window P1,P2` recognizes both measured neutral-air rates for Luigi and Meta Knight. The default button is X. See [jump window evidence](input-buffer.md) for the earlier sweep.

## Air movement experiments

All four options use the same private movement file as the ground controls.
Each is disabled by default and is included in replay identity. Together
with the four ground and startup controls there are 256 selections.

* `--legacy-jump-momentum yes` copies the horizontal stick impulse, ground-to-air
  speed multiplier and horizontal cap into US v304 fields 13 through 15.
  They correspond to the three terms in [Jump::takeoff](../../game/parameters.h).
  The source formula adds the stick impulse to the retained ground speed
  and clamps the result in either direction. The native player still
  performs its own jump calculation. Field 13 is shared with footstool
  jumps. The aerial jump impulse in field 16 remains unchanged.
* `--legacy-air-drift yes` copies the two horizontal acceleration terms,
  maximum air speed and air friction to US v304 float fields 20 through 23.
  The native game still processes stick thresholds, reversals and momentum.
* `--legacy-fall-speed yes` copies the terminal and fast-fall speeds to
  fields 25 and 27 together. A reference terminal speed can exceed the
  original fast-fall speed. The latter must exceed the former in the
  selected table. Field 26 and the input rules stay unchanged.
* `--legacy-gravity yes` changes gravity in field 24 and both ground jump
  heights in fields 17 and 18. For each positive reference launch speed
  `v` and reference gravity `g`, compute `(v + g/2)^2 / (2*g)` using binary64
  intermediates and round to binary32. Check the resulting launch with
  the guest reciprocal square root estimate, refinement and first gravity
  step. If the launch misses the target, try the adjacent lower height
  and then the adjacent higher one. Accept a change only for an exact
  velocity match that preserves the order of full and short heights.
  Recordings made with the older gravity conversion use a different
  replay tag. Other movement tags stay unchanged. The native aerial jump
  height in field 19 remains untouched. Gravity can still affect other
  actions. The startup switch controls the squat count independently.

Use the same unmodified prepared file and selections for recording and
playback. Compare an unmodified control to each option separately before
combining them. Check readback of the parameter words, both takeoff speeds,
gravity before terminal descent, and the [released-stick](released-drift.md)
and [down-tap](neutral-contact.md) controls. The earlier captures establish
stock baselines. They do not establish identical jump apexes, air control,
fast-fall eligibility or roster behavior with the experimental imports.

### Horizontal jump test

In a comparison of the prepared reference with the installed table,
18 of 23 returning fighters had a different horizontal impulse, one had
a different carry multiplier and three had a different cap. These counts
overlap. The native settings start with the original values.

Use the same dash file with the option off and on. On flat ground, compare
takeoff from rest at half and full tilt, then jump from a run with the
stick neutral, held and reversed. Measure the last grounded speed, the
first airborne velocity and the position on that step. Include both
directions and both seats. For example, a full tilt from rest can hit
Luigi's cap in both configurations and hide the impulse difference.
Check Falco for the carry multiplier and Mario for the cap. Repeat with
other movement options off before combining them. Verify footstools and
later air movement separately. The earlier captures below predate this
option and provide no in-game comparison of horizontal jump momentum.

## Two-seat air comparison on Windows x64

Two full US v304 runs used the same private mixed diagnostic executable,
level stage and Luigi mirror match. Both used the same prepared dash and
startup settings. The second enabled air drift, fall speeds and gravity together.
The decoded table matched the independent reconstruction in each run.
These are measurements from the movement implementation on the
`fb86304` base. The CLI file checks and newer controller rules were
tested separately.

Tick zero is the jump press. Both seats left the ground on tick 4.
Heights are the rise above the starting position. Both players gave
the same vertical results.

| Input | Control launch | Changed launch | Control apex tick / rise | Changed apex tick / rise | First ground tick, control → changed |
| --- | ---: | ---: | ---: | ---: | ---: |
| Short hop | 1.693882 | 1.400000 | 26 / 19.984276 | 24 / 14.909993 | 51 → 45 |
| Full hop | 2.531546 | 2.400000 | 37 / 43.997553 | 38 / 42.945002 | 81 → 77 |
| Short hop with down tap | 1.693882 | 1.400000 | 26 / 19.984276 | 24 / 14.909993 | 38 → 34 |

The changed full-hop launch matched the prepared reference exactly.
The short hop was one binary32 step below its target. An independent
trajectory calculation using the reference launch speeds matched all
three landing ticks. With measured launches and per-step binary32
rounding it matched all 1,484 observed airborne positions across the
two recordings. Twenty altered controls failed validation.

Both full hops changed to the fall action at tick 59. Include that
action when measuring terminal velocity. The control held −1.25 for
26 ticks and the changed run held −1.6 for 15. Down taps at ticks
28 and 26 led to speed −2 one step later for nine and seven ticks.
At full stick the six-step inward drift reached speeds of 0.45 and
0.24 respectively. At half stick the seats differed in both runs.
Controller processing and parity at partial tilt still need review.

Each recording covered 57 standard branches with 399 corrected steps
and eight air branches of 108 ticks each. All 864 air observations
matched a reverse-order repeat. All eight changed forecasts matched
through seven corrected steps each. Across both runs that makes 910
matching corrected steps. This comparison does not establish speed
under rollback, hardware behavior, isolated effects of each option,
or agreement across the roster.

The control and changed receipt SHA-256 digests are
`91fd7d280e14fc6ae40c69e80a2b55700983ce7694d3af0c01d948d289001ad5`
and `15738877388894afe33cad8a04266016491a1df3a698f8c7c4f28518915ea1ae`.

## Walking and traction experiments

Recording and playback use the exact movement file bytes accepted at boot, including line endings.
Replacing the file during startup cannot change the active rules or their replay fingerprint.
The next boot reads the new file. Unchanged input retains the previous replay fingerprint.
The recording contains the checksum and selected options, without the source path or parameter bytes.

The native headless and player command lines also accept `--legacy-walk yes` and `--legacy-traction yes`. Each requires either `--legacy-dash FILE` or `--legacy-movement FILE`. The two switches work independently, with or without `--legacy-run yes`. Replay settings distinguish all 16 combinations of jump startup, run, walk and traction for one file.

Walking selects the stick multiplier, additive term and speed cap in US v304 columns 1 through 3. The original motion thresholds in columns 4 through 6 remain unchanged. Traction selects the shared ground friction in column 7. It can affect other grounded states, including run braking and slowing down from an initial dash above the speed cap.

Use a level stage. Start from rest, ramp the stick to each tilt and release after a sustained walk. Compare the input, velocity, motion and position every tick. Keep the first transition to idle separate from later braking. Record the first stationary frame and require the final position to remain stable. Repeat for each rule independently and together. Matching the imported parameters alone cannot establish equivalent action timing or stopping distance.

## Run experiment

The opt-in overlay copies the stick multiplier, constant term and speed cap to float columns 9 through 11 of the verified US v304 table. Check both acceleration fields independently. Full stick measures only their sum, and saturation at the cap can hide even that difference. Leave traction disabled to check the run rule alone.

First record with only the initial dash option. Repeat with the same executable, inputs and file plus `--legacy-run yes`. Include both directions, a character below the cap after the first step, a character that reaches it on the first step and one whose initial impulse exceeds it. Compare kinetic components, displacement and action transitions separately on flat ground. Repeat at partial tilt, then release after run begins and retain every step through rest. Check restores, unaffected fighters and Vanilla separately. The earlier measurements below predate the run experiment.

The game validates and decompresses its original stream. Only an exact single-call US v304 table with the expected size, Adler checksum and CRC enters the overlay. Both options together use a temporary table and commit only after both transforms succeed. The source archive, disc, and saves receive no parameter writes. Only the game's decoded working copy changes. Replaying the decode computes the same copy again.

## Independent table check

All 115,063 bytes agreed with an independent reconstruction for each of the four configurations. The 65 rows contain 325 landing fields. Fifteen of the 23 initial dash values already matched the private reference. The eight differences were Mario, Kirby, Fox, Luigi, Captain Falcon, Peach, Zelda and Dr. Mario. A second read of the original local archive matched the original input.

| Configuration | SHA-256 of the decoded working copy |
| --- | --- |
| Unchanged | `1fe59897df70eddd462686657f436df0c3f766b01c0d9a0530ef01d1dbc108dc` |
| Dash | `2da8318a7502ceab4a950bef1b3e1dfc651dfa078abf1e2e94d0e84cc9129c20` |
| Landing | `541050179cb0ec47495a71aed1eb5c4d5ebf2ecfdb86cc2fc95a23b8f77fb364` |
| Both | `7dfeac7bcd28ec7a3c06f01a2b08aedcd0ddaafb21e9a69bca4fd6a1763828c2` |

## Full-title controls

All tests used isolated, muted native processes on Windows x64. The US v304 two-player route uses recorded GamePad and Pro inputs with script ID `38B97129C0872D9C`. Each process boots its own match, then branches from frame 3253. Keep the guest, inputs, captures, derived files and serial logs private.

The [dash test](../../tests/rollback/legacy_dash_match.cpp) tries the nine two-stick combinations, then three direction changes after a light turn. Stock matched 129 historical control frames and 108 archived fighter samples. In both directions the magnitude of Luigi's first dash impulse changed from 1.28 to 1.30. Initial displacement began the following tick. Meta Knight stayed at 1.75. His recorded body state agreed across all 180 samples. Both processes replayed all 12 branches in reverse order and reproduced 84 corrected steps per process. Changed parameters naturally change guest RAM across profiles. Other fighters still need live checks for additional multipliers.

The first dash comparison used the same observer before adding the explicit C++ velocity and displacement assertions. The independent offline verifier checked those assertions from the recorded samples.

| Capture | SHA-256 of the private console record |
| --- | --- |
| Stock dash | `c6eb5c8cf5df5b5812efb5d5f67edd8ab7fde90d5ed1b6739c059310bc22d5ea` |
| Legacy dash | `cc66bddbf5206b93fa54db19144166f94682ed5e23e14bb96b0af2a6bb003b12` |
| Stock aerial sweep | `81d12deb9118af3148d038e41b9ad47dabebd336a5a39355afe8b1a4b8310b6c` |
| Shorter aerial sweep | `e3d9c5aa2dbc7ace1fdef88b64192bc05a37eb7e78a9e8e697297a7334779e17` |

The private aerial sweep used 18 branches of 91 steps and three seven-step restores per branch in each profile. Every replay reproduced the original actor samples, picture count, memory, threads, drawing and sound hashes. A separate audit compared 2,184 overlapping rows with the exploratory build. It also verified the expected motion rates from the original parameters, common modifier and animation durations. The eight independent fighter and move pairs were Luigi's neutral, forward and back aerials and Meta Knight's five aerials. Three autocancels and two jumps without attacks kept their prior landing behavior. Luigi's vertical inputs took another route. Both vertical aerials remain unverified.

A neutral-air follow-up jump started after 7 ticks for Luigi and 8 for Meta Knight, down from 14 and 16. Without a follow-up action, the idle transitions occurred after 10 and 11 ticks, down from 19 and 22. Waiting for idle overstates the actionable delay.

## First available jump during a short-hop aerial

The [match program](../../tests/rollback/auto_landing_match.cpp) and [cross-run verifier](../../tests/rollback/auto_landing_compare.py) cover an accelerated descent with the same attack timing as a no-down control. The runtime and test sources in the linked observer match `7c3fbe2`. Its SHA-256 is `19c5962857397369efeb77a6892cf3754a88274c98c85b5cc5f3b3938e528c65`. A later path and diagnostic change is checked separately. All timings below count simulation steps from the first jump tap.

| Input or transition | Luigi on P1 | Meta Knight on P2 |
| --- | ---: | ---: |
| Takeoff | 5 | 4 |
| Neutral-air attack | 25 | 17 |
| Optional down tap | 28 | 20 |
| Contact without down | 52 | 35 |
| Contact with down | 38 | 26 |
| Stock jump squat after the down route | 52 | 42 |
| Legacy jump squat after the down route | 45 | 34 |
| Legacy airborne again after the down route | 50 | 38 |

The two Legacy sessions swapped their zero and ten tick windows. Each used no follow-up, an immediate tap, and taps one and five ticks early. The zero seat rejected early presses, the ten seat accepted both, and both seats jumped on an immediate press. No shoulder or manual cancel input was sent. The verifier checked that the fighter remained in the landing motion up to the expected action boundary. It also checked 446 common Legacy frames before input divergence or on identical branches.

| Mode | Forward steps | Replayed steps | Different predictions before correction | Output SHA-256 |
| --- | ---: | ---: | ---: | --- |
| Vanilla | 608 | 224 | 20 | `8ca60da0db50825c26b6103878e31437770460e0c24e891012d42fd6dd783765` |
| Legacy 0,10 | 608 | 224 | 21 | `a402077dcac7385d284946635770ee22ff3830f11119b8d8304d9e9d31a7b8f4` |
| Legacy 10,0 | 608 | 224 | 21 | `35b68c484b4720bc54849afab786d82898507ed0e6771fc3dc12f09cd0edea2f` |

All 96 seven-step replays agreed with their forward samples, including 62 forecasts that initially diverged. These are repeated branches inside three separate matches. There is no direct observation of the internal fast-fall flag, network link, visual flash, physical controller or player preference here. Full roster parity, profile defaults, manual timing and real peer sessions remain open.

To repeat, build the `auto_landing_match` and `legacy_dash_match` targets with the local title. Run the former with the private image, input script, game directory and mode `stock`, `0,10` or `10,0` in separate processes. Supply the three standard-output files in that order to the Python verifier. Run the latter with modes `stock` and `auto`. Only the `auto` run needs the prepared local `dash.txt` in its working directory.

## Windows host

The follow-up build `185f648` marks modified traces as diagnostic before their frame header. The host emits a message only when the table matches and an overlay actually applies. It reads UTF-8 filenames through a filesystem path on Windows. The Unicode filename test and all eight invalid CLI combinations passed. The three native fixtures checked jump edges, the 325 fields, all 23 dash owners, invalid inputs, and combined updates. The 32 launcher checks include a C++ Options menu writer feeding the Python launcher and native jump filter.

Both optimized binaries linked. The Windows player remains unlaunched here. The linker reported an imported DllMain warning from XInput, and the headless title repeated the earlier stock system-content lookup warning. Neither message establishes working physical devices or display output.

For a direct check of the production command line, use [the script and trace tool](../../tests/rollback/auto_landing_cli.py) to prepare the private route. Select `--profile legacy --legacy-auto-landing yes --legacy-jump-window 0,10` in the headless host with `--frames 3329 --from 3253 --check-restore 15`. Run the tool's `verify` command on the corresponding 0,10 match observer and the resulting trace.

A preliminary export sent down as −1 on a percentage axis. The comparison caught this at tick 20. The corrected export sends −100. The initial mismatch is retained privately and excluded from evidence.

Using both pilots together on revision `185f64893b881791e86e3e24960b35465ff097e2` completed 3,329 frames, 3,069 picture requests and 221 seven-step restores without a replay difference. The three diagnostic headers identified the 0,10 windows, automatic landing, and initial dash. A runtime message confirmed the decoded table was updated. The private trace SHA-256 was `c04aef6bf622f869440cab89a080c6c8d21cbb42bbf56199a0163b529920efd3`. The fast-descent route used scripted inputs in a headless host. This run says nothing about the visible frame rate or two-machine rollback performance.

The corrected production run with only automatic landing and the 0,10 windows matched all 76 recorded frames in the independent observer and passed all 221 restores. Its trace SHA-256 was `6b56ae63c1160081d133802512c970da32fa4219736989da4f79f80aa4b6cdc2`. The run with both options and the corrected landing run agreed on frame numbers, picture counts, thread state, draw and audio hashes for all 76 rows. Memory hashes differed on all 76 rows, as expected with different dash tables.

## Rollback cost

A separate instrumented full-game route compared a stock build (A) and an experimental scalar filter (B) with the same historical host `ec1c6c0`. The private comparison used the same initial state and inputs in each process. No experimental guest object ships with these changes. Each run covered 60 actual seven-step corrections and 480 comparison points. All reference checks passed. Both orderings favored B on the median paired ratio, with 36 of 60 faster corrections in A1/B1 and 48 of 60 in B2/A2.

| Restore plus seven steps | Median | p95 | Worst | Under 12 ms |
| --- | ---: | ---: | ---: | ---: |
| Control | 46.7058 ms | 56.7874 ms | 64.8212 ms | 0/120 |
| Candidate | 45.0061 ms | 53.5814 ms | 59.9007 ms | 0/120 |

The median of the 120 paired ratios was 0.9583. The timing includes the restore and all seven simulation steps. Profiling is enabled. This is a screening test, and the historical host differs from the current landing pilot. It cannot replace the required 10,000-correction test or establish online latency. The next performance work needs to reduce repeated guest simulation. Dropping graphics and audio hashes would break the test.

| Run order | Private output SHA-256 |
| --- | --- |
| A1 | `eb929b427061a162a6ac9a8099097e255a1e5cb89e48c488c912d6fd86c66f9d` |
| B1 | `eee905244dc366bcf60762c780e25db5bca402e01f8259a0aa0ee7fa4647526e` |
| B2 | `47bcace04ea2ae780e9dcf7d433dac122160761db6b2d8b52b759967153d5d37` |
| A2 | `3e974e663ce60fe8b2f92cdddf2574983c2181346f26c24519dca2d52e2a34f8` |

## Independent check of full hop and normal fall

The two Windows recordings above use the movement code published at
`7927c59c8a91001a6e16e3c448e4948d9e7155a0`. The Legacy rule and OS
parameter sources match that revision. The diagnostic linked those sources
on the earlier base described above. The file checks in the final launcher
were different. These results apply to the recorded configuration only.

Read both seats independently from the frame 2994 checkpoint. Require
a level floor at 0.01, zero initial vertical velocity and a neutral stick
on every step. Compare one X press against X held for ticks 0 through 9.
Repeat in reverse branch order and compare the entire 108 ticks each time.
Use the imported launch velocity, gravity and terminal velocity as the
reference. Start at takeoff on tick 4. Add velocity to height, subtract
gravity from velocity and clamp to the downward limit, rounding each
operation to binary32. Check the first floor crossing, grounded action and
zero vertical velocity independently of the airborne samples.

With all three air settings enabled, the reference predicted **all 146
height and vertical velocity pairs exactly** across both full hops.
The rise peaked at tick 38. Descent began on 39. With gravity 0.069,
both players reached −1.6 at tick 62, held that speed through 76 and
landed on 77. The one-tick jumps peaked on 24 and landed on 45.
The independent reader rejected 28 altered cases, including swapped
jump types and changes of one floating-point step.

The short launch was still one step below the imported speed. This closes
only the full-hop distinction and the normal descent comparison for the
recorded mirror. Keep short-hop accuracy, fast fall, other fighters,
physical pads and validation on the release build separate.
