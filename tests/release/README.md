# Private Task 12 evidence audit

## Rehearse one candidate

From a clean, trusted checkout containing the latest tests, run
`python -B tests/release/candidate.py "<US title parent>" --create`.
Omit `--create` when a reviewed source ZIP already exists for HEAD.
Keep the JSON output under the ignored private directory. Run
`python -B tests/release/test_candidate.py` for the negative cases.

The rehearsal checks that the upgrade and fresh install used the same
committed source ZIP. It reads the US base v16 layout, update v304 tables
and DLC v96 markers before and after both runs and rejects catalog changes.
The digest covers the reports, including rejected launcher attempts.
The inventory covers paths and source tables only. A native executable,
final asset review, device testing and release approval remain separate.

## Test a launcher update

In a full, trusted checkout run
`python -B tests/release/profile_upgrade.py "<US title parent>"`.
This recreates the previous reviewed source package and the committed
candidate in a fresh temporary folder. Both profiles must distinguish a
missing installation from a valid installation without a native build.
Settings, sample saves and reports must survive the update byte for byte.
Changing Vanilla settings afterward must leave Legacy untouched.

This exercises the command-line launcher. The installed native candidate,
first match, device checks and real save compatibility still require separate
evidence. Compare the reported candidate hash with the source audit receipt.

## First-run simulation

From the same trusted checkout, run
`python -B tests/release/first_run.py "<US title parent>"`.
Compare the reported candidate hash with the upgrade rehearsal.
The test installs the committed source in a temporary folder, exercises
both Save actions, then reloads each profile in a fresh interpreter. A
separate Python process checks the startup arguments, working directory
and idle inputs for both runner layouts. The launcher must accept four
complete synthetic logs and reject four truncations and four process
failures. Settings and sample saves must survive every attempt.

The test changes the executable only inside the temporary test process.
It never starts the native runner, draws a window or proves a real match.

## Local source review

Use a full checkout with the candidate commit at HEAD. In PowerShell, run
the following from the repository root. Use `--create` only once per revision.

~~~powershell
python -B tests/release/test_source_archive.py
$rev = git rev-parse HEAD
python -B tests/release/source_archive.py $rev --create --receipt
python -B tests/release/source_archive.py $rev --receipt
~~~

Keep `private/source-<revision>.zip` ignored and outside the review folder.
Copy the entire JSON object printed by `--receipt` into `reviews.json` at
`checks.source_audit.archive`. Both measurement and final audit rerun the
history and index checks, reconstruct the ZIP from committed objects and
compare all bytes, including modes, entry order and the commit comment.
Changing the receipt changes the evidence digest and requires fresh review.

Before writing a ZIP, check the committed GPL, Vulkan, zstd and Smash4PC
notices against the reviewed text digests in source_archive.py. CRLF and LF
compare alike. Keep the four notice links in CREDITS.md. Review upstream
changes before refreshing any digest. The source scan checks common shell
assignment forms, including Windows batch and PowerShell. It cannot certify
that every file is suitable to publish.

The source subset excludes `tracker/`, `mod/`, `tools/native-preview/`,
`tools/check_game/page/`, `AGENTS.md`, `CLAUDE.md` and
`tools/presentation/recolors.json`. Review permissions, source provenance
and any additional distribution files independently.

## Candidate evidence

The release identity also covers [the private same-PC comparison](../../docs/PC-COMPARISON.md). Include `shootout.json` for the exact candidate. Both cache groups must meet the target for every control.

For each `4glory-*` control, record the actual running 4Glory release as
`version` (three numeric components), `backend` (`native` or `cemu-poyo`)
and the runtime executable digest as `exe`. Keep the installer digest in
`package`. The `4glory-poyo` control requires `cemu-poyo`. For `4glory-4xm`
also record the separate `modVersion` of `1.8.2`. The offline benchmark checks
the reviewed minimum and consistency between controls. The combined audit
requires identical partner versions and executable digests across benchmark
and crossplay receipts. Only the final online check tests current availability
of version information. A matching release number alone cannot identify a build.

Run from the repository root with Python 3.12. The script reads a private
review folder. It never stages files, publishes a build or grants approval.
Keep that entire folder, the catalog and all measurements out of distribution.
The repository's source audit runs during archive verification.

~~~powershell
python tests/release/test_audit.py -v
python tests/release/test_shootout.py -v
python tests/release/test_crossplay.py -v
$rev = git rev-parse HEAD
$inputs = @('--catalog', 'private/catalog.json', '--candidate', 'private/review', '--revision', $rev)
python tests/release/audit.py @inputs --measure
python tests/release/audit.py @inputs
~~~

The first audit command checks the technical records and prints a **private**
identity object for binding a review to an exact revision and inventory. The
second checks that identity and the two manually recorded decisions. Use
`--details` locally for the first failing row. Default output contains counts,
the revision on success and a generic failure reason on error. Exit 1 means
an incomplete or inconsistent review. Exit 0 with `identity_only` is a
measurement. Exit 0 with `records_consistent` indicates consistent documents.
Every response keeps `release_authorized` false.

## Independent catalog

Supply the owner-reviewed scope outside the candidate folder. Its schema is
`s4-catalog-1`. The following shape shows one partial fighter row. The actual
file must include every veteran code from `tools/melee_stats.py`, all planned
newcomers, every move ID, all costume slots and all legal and alternate stages.
The six pilot codes form a subset of the 23 veteran codes. The catalog
establishes the complete newcomer list. Check it against the original roster
before review. The tool cannot detect an omission from both inputs.

~~~json
{
  "schema": "s4-catalog-1",
  "fighters": {
    "Unit": {
      "moves": ["action1", "action2"],
      "costumes": ["c0", "c1", "c2", "c3", "c4", "c5", "c6", "c7", "c8", "c9"]
    }
  },
  "stages": {"arena": ["alt1"]},
  "targets": ["windows-x64"],
  "regressions": ["match1", "match2"]
}
~~~

Use unique case-insensitive IDs of 1–48 ASCII letters, digits, hyphens or
underscores. Avoid reserved device names. Each fighter needs at least ten
slots. A stage without alternates takes an empty list. Include at least one
alternate in the full matrix.

## Private review folder

~~~text
fighters/<fighter>/<slot>/{costume,portrait,stock}.<extension>
stages/<stage>/{legal,<alternate>}/{collision,camera,blast}.<extension>
traces/<tested-platform>/<regression>-0.txt
traces/<tested-platform>/<regression>-1.txt
motion.json
platforms.json
reviews.json
CREDITS.md
LICENSE
NOTES.md
candidate.json
decisions.json
~~~

- Each slot contains exactly three nonempty regular files with a single
  alphanumeric extension each. Match the fighter and slot IDs to the source
  export. The checker rejects duplicate bytes, missing files, ambiguous
  components, extra catalog entries, links and unexpected directories.
  Its digest binds bytes to their exact locations. Review the visual match,
  portrait pose and source provenance by hand before recording decisions.
- Export each stage's collision, camera and blast zones separately using
  the same canonical representation. The three alternate exports must
  match the legal stage byte for byte. This compares the supplied exports.
  Verify that the runtime loads those exports independently.
- Save the UTF-8 JSON output of `tests/game/motion.py compare` for the
  extended roster as `motion.json`. The checker compares every move ID,
  all 24 movement cases per fighter, duration, revision and differences.
  Do not substitute the script fixture for a real comparison.
- Include the actual credits, license and release notes for review.
  Keep the complete archived `CREDITS.md` and `LICENSE` text in the candidate.
  Release-specific notices may follow either document after a blank line.
  LF and CRLF are equivalent for comparison, as are final newlines. Every
  byte of the candidate documents still contributes to the evidence digest.
  The verified Git archive must include nonempty Vulkan, zstd and Smash4PC
  notices. Review the content of all additions and the licenses of linked
  dependencies independently.
  For `reviews.json`, record the candidate `revision`, an empty
  `open_defects` list once resolved, and a `checks` object. Each of
  `credits`, `licenses`, `source_audit`, `integration` and `presentation`
  needs an object with integer `checked` greater than zero, `failed`
  equal to zero and a nonempty `record` reference to the local review.
  The `source_audit` row also requires the `archive` object described above.
  Run `python tests/test_no_game_files.py` separately for local diagnostics.
  A human still needs to verify the review references and distribution files.

## Native platform runs

In `platforms.json`, enter a row for each of `windows-x64`, `linux-x64`,
`mac-arm64` and `ios-arm64`. Include every platform in the catalog's targets
when it is part of the release under review. All targets need a passing row.
A planned platform outside the target list may be marked `untested` with its
`revision` and a nonempty `reason`. Never convert a failed run to untested.

Each tested row has the following shape with the actual 40-character lowercase
revision and the exact build line value from the native headless log.
Boot builds, slice instrumentation and host-specific CPU experiments cannot
stand in for a portable release. The audit rejects their build markers before
comparing platforms. For `legacy-cpu`, use an x64 row with the single
`-march=x86-64` target and `-ffp-contract=off`. Keep the separate
[older processor comparison](../rollback/README.md#older-x64-processors)
and actual machine evidence. A build label alone cannot prove compatibility.

~~~json
{
  "status": "passed",
  "scope": "real-match",
  "revision": "<full commit>",
  "build": "<compiler and flags>",
  "runs": {
    "match1": {"frames": 10000, "differences": 0},
    "match2": {"frames": 600, "differences": 0}
  }
}
~~~

For each regression use two straight headless logs with identical input,
start time and bounds. The recorded frame count excludes the preroll.
The existing rollback parser checks completeness, sequence, swap counts,
metadata and each frame. After matching repeats, the audit compares every
platform against the first, ignoring only compiler and platform labels.
It also binds the parsed traces into the private identity. Apple traces must
identify the target as `macos arm64` or `ios arm64`. Previous ambiguous
`apple arm64` logs, Catalyst builds and simulators cannot establish either
device result. Collect fresh logs on each target. Check machine provenance
and real-match status manually. A trace alone cannot establish either.

## Private crossplay receipts

Before scheduling paired tests, check both 4Glory release numbers against
one live public feed response. Substitute the versions reported by the
native and Cemu-Poyo installations. No client is launched.

```text
python -B tests/release/check_partner.py --native VERSION --cemu-poyo VERSION
```

Exit 0 means both reported versions match the current release. Exit 1
identifies a mismatch and exit 2 covers invalid inputs or an unavailable
feed. Verify the actual executables, backend, access and session evidence
separately. The release audit checks the feed again before approval.

Add `crossplay.json` to the private candidate folder. Its exact bytes enter
the evidence digest. `--measure` runs offline. Before checking decisions the
normal audit reads [the public 4Glory release feed](https://4glory.gg/v1/releases)
over HTTPS, sending no local fields. The tested version must be the current
latest and meet the online minimum. The audit stops on stale, invalid or
unavailable data. A release change requires fresh evidence and review.

Use independent devices and authorized test opponents for every game, including
ranked queues. Use only supported testing arrangements. Keep a pairing pending
if a backend, profile, room size, opponent, replay or comparison is unavailable.
Do not substitute two instances on one host, mocks, a private implementation
of guessed messages or one project's offline emulator for the other client.
The test module constructs synthetic receipts to exercise the checker only.

The receipt schema is exact. Digest fields use nonzero 64-character lowercase
hex SHA-256 values. Keep original logs and the normalization procedure for
human review. No accounts, IPs, credentials or private file names are needed.

- Root fields are `schema` (`s4-interop-2`), `scope` (`real-4glory`), `revision`
  (candidate commit), `authorized` (true), `title` (`0005000010144F00`), integer
  `update` (304), `version` (tested 4Glory x.y.z), `builds`, `profiles`,
  `sessions` and `refusals`. The build map pins a distinct executable digest
  for each tested platform and for `native` and `cemu-poyo` from 4Glory.
  The Windows digest must match `shootout.json`. The profile map pins the
  independently checked profile digests for `vanilla`, `legacy` and `4xm-1.8.2`.
- Each session records `candidate` and `peer` build keys, `role` (`host` or
  `join` for the candidate), `queue`, `profile`, integer `size`, unique
  `session` log digest, `players` and `games`. Include both roles for every
  unordered pair of tested ordinary platforms, with keys in lexical order,
  Vanilla direct and two players. Windows and Linux x64 are required.
- Additionally pair Windows against each 4Glory backend in both roles.
  For each combination include two-player `direct` for all three matching
  profiles, two-player `ranked` and `unranked` for Vanilla, and Vanilla
  `room` for every size from 2 through 8. This adds 48 sessions, 96 games.
- Players are ordered by slot. The candidate occupies slot 0 when hosting
  and slot 1 when joining. All other slots use the specified peer backend.
  Each player supplies a distinct within-session `machine` digest, `exe`
  digest, `version` (candidate revision for ordinary builds or tested
  4Glory version), `profileHash` and `authorized` (true).
- `games` contains the game and its rematch in that order. Each is an array
  with one row per slot. Record zero-based `slot`, matching `machine`,
  distinct raw `trace` and `replayTrace` digests, `finished` (true),
  integer `frames`, `corrections`, `desyncs` (zero), `played` and `replay`.
  Require a real correction on the candidate every game. Each comparison
  object contains `confirmed` (all frames), `startFrame` (first playable
  frame), `resultFrame` (completed result), `inputs` (digest of the complete
  confirmed input sequence for all slots), `states` (digest of the ordered
  canonical per-frame state sequence) and `result` (digest of the outcome).
  All peers and replay runs must agree. Never compare only the last frame.
- On the candidate row only, include `witness` and `witnessHash` for one
  observed correction per game. Use one-based game-relative frame numbers.
  The witness has `target` strictly between gameplay start and results, plus
  distinct `predicted` and `actual` digests of remote input for that frame.
  Its `events` array contains five strictly increasing positive record
  numbers in the raw trace, in order of gameplay start, prediction for
  that target, corrected simulation of that target, confirmation of that
  target and completed results. This tests event ordering without assuming
  a particular match duration.
- Record the candidate's `witnessHash` at capture using
  `crossplay.witness_digest(session, index, player, row)`. This hashes the
  compact ASCII JSON array of the session digest, game index (0 then 1),
  player object, slot, trace digest, replay trace digest, played object,
  correction count and witness object, with sorted object keys. Keep the
  original record for review. The checker detects swapped or inconsistent
  excerpts. It cannot establish that self-supplied digests came from genuine
  logs. Review each indicated event against its source before approval.
- `refusals` contains one negative control for each external `peer`, `role`
  and `reason` (`profile` or `version`). Include unique `trace`, distinct
  `candidateMachine` and `peerMachine`, `candidateExe`, `peerExe`,
  `candidateProfileHash` (Vanilla), peer `profileHash` and peer `version`,
  `refused` (true) and `frames` (zero). Test Legacy against Vanilla at
  matching versions, then a different 4Glory release with both Vanilla.

The audit reports aggregate external results in `counts.crossplay`. Ordinary
platform coverage appears separately in `counts.platformPairs` and
`counts.bothRoles`. These checks establish consistency of supplied receipts.
Review original recordings, device independence, permission, profile provenance,
test settings, real rollback events and the replay comparison before signing.

## Manual decisions

After measurement save the four identity fields with
`"schema": "s4-candidate-1"` in `candidate.json`. Keep `decisions.json`
pending until Hero has reviewed the playtest and the release separately.

~~~json
{"pilot_playtest": null, "release": null}
~~~

Each actual decision record carries the same four identity fields plus
`action` matching the enclosing key, `by` naming the reviewer, `decision`
and a `record` reference to the original decision. The audit accepts only
explicit `approved` records from Hero for both actions on this candidate.
The checker cannot authenticate a human. Keep the original references and
confirm authorization directly before public delivery. Earlier manual stops,
measured latency, the real rollback result and live online results still
need their own reviews.
## Fixture repeatability before hardware trials

Use a separate empty output tree for synthetic traces. With a matching
synthetic headless build, run the following from the repository root.

```text
python tests/release/platform_fixture.py --out build/fixture-pairs --revision FULL_SHA --collect build/session/driver/headless.exe
```

Two independent processes per input exercise neutral and changing pads.
To compare machines, place each machine's original platform directory in
the same fixture `traces` folder and rerun without `--collect`. A single host
reports zero cross-host comparisons. Only synthetic Windows x64, Linux x64
and macOS ARM64 logs belong here. This never writes a release manifest.
