# Native launcher

Open `Smash4Legacy.pyw` at the repository root with Python 3.12 and Tk, or run `python -m launcher.client`. Run this yourself when you want a window. The command line checks below are headless.

### Use a separate Windows build

From the repository root, replace `YOUR_GAME` with your local title path. Keep the generated image in the same build folder as its receipt.

```bat
tools\build_game.bat --game "YOUR_GAME" --folder private\player229 --player --build-only
py -3.12 -m launcher.client --player-build player229 --check-player "YOUR_GAME"
py -3.12 -m launcher.client --profile vanilla --player-build player229
```

Choose the local game and **Play offline**. The title bar shows the requested build. **Check player** checks startup and restore without opening devices. The diagnostic uses the common engine and leaves saves alone. For a direct stock launch, add `--play-local "YOUR_GAME"` to the last command. The selection lasts only for this launcher session. Switching profiles keeps the same player and keeps their saves separate. A missing or changed pair blocks startup. Omit `--player-build` for the usual installation.

**Legacy** is selected on each normal start. It targets Melee-style movement, defense and landing recovery with the Legacy TE presentation. **Vanilla** selects regular Wii U gameplay with rollback. Its network path sends the stock pad state through without Legacy action, timing, assist, or hitlag callbacks. Both modes agree on the profile before frame one. There is no fallback between them.

The launcher is a development build. It can test native boot, run a local rollback trial, check a peer connection, and synchronize scripted input with a peer. Use **Play offline** to start the local Vulkan player with the selected game and profile. Vanilla starts with stock rules. Legacy applies automatic landing recovery and the limited jump filter described below. Legacy can also stage an outfit pack and load a movement file. Other Legacy movement, menus and online play are still in development.

Use the Windows player built with `tools/build_game.py --folder private/full --player` and your normal game and build options. Keep `private/full/generated/image.bin` with its matching build. An explicit `--player` build records its layout and the SHA-256 digests of both files in `build/.s4-player-v1`. Later headless reports leave this selection intact. Repeat `--player` if that build was interrupted or either file changed. For older or manual builds without a player receipt, the launcher looks for `play.exe` in `private/full/build/game` and `private/full/build/peers/driver`. When both exist, the standalone build wins unless a current successful `evidence/report.txt` identifies the peer player. The window diagnostic from `tools/play.py` in `build/game/play-card.exe` is a fallback when neither player is installed. An independently staged player in `private/full/optimized` is a fallback only. Its `pair.json` must hold the SHA-256 digests of the executable and generated image in the `player` and `image` fields. Pick a game location and switch profiles before pressing Play. Each run writes a separate log. Runs with the same profile reuse a local pipeline cache. Close the player to finish the run and save.

~~~text
python -m launcher.client --play-local "<title>" --profile legacy
python -m launcher.client --play-local "<title>" --profile vanilla
python -m launcher.client --play-local "<title>" --profile legacy --legacy-dash private/parameters.txt
python -m launcher.client --play-local "<title>" --profile legacy --legacy-movement private/parameters.txt
python -m launcher.client --play-local "<title>" --profile legacy --legacy-movement private/parameters.txt --legacy-run yes
python -m launcher.client --play-local "<title>" --profile legacy --legacy-auto-landing yes
python -m launcher.client --play-local "<title>" --profile legacy --legacy-stock-landing --legacy-stock-buffer
python -m launcher.client --play-local "<title>" --profile legacy --legacy-neutral-landing manual,auto
python -m launcher.client --play-local "<title>" --profile legacy --legacy-jump-window 0,10
python -m launcher.client --play-local "<title>" --profile legacy --legacy-jump-window 0,10 --legacy-jump-buttons x,y
python -m launcher.client --play-local "<title>" --profile legacy --legacy-aerial-window 0,10 --legacy-jump-buttons x,y
python -m launcher.client --play-local "<title>" --profile legacy --legacy-jump-tags "P1 name" "P2 name"
python -m launcher.client --play-local "<title>" --profile legacy --legacy-control-tags "P1 name" "P2 name"
~~~

**Movement file…** selects a private [prepared reference table](../game/README.md#private-parameter-import)
for offline Legacy on US v304. By default this applies initial dash speed
for 23 returning fighters. Additional fighter modifiers can affect measured
speed, including Dr. Mario's. After selecting a file, open **Movement options**.

* **Jump timing** applies the [ground jump startup counts](../docs/evidence/roster-movement.md).
* **Run speed** applies both acceleration terms and the run cap (`--legacy-run yes`).
* **Walk speed** applies walking acceleration and the walk cap (`--legacy-walk yes`).
* **Traction** applies shared ground friction including braking (`--legacy-traction yes`).
  It may also change slides and other grounded actions.
* **Air drift** applies horizontal air acceleration, speed cap and friction (`--legacy-air-drift yes`).
* **Fall speeds** applies normal and fast-fall speeds together (`--legacy-fall-speed yes`).
* **Gravity and jump heights** imports gravity and adjusts both ground jump heights
  to target the reference takeoff speeds (`--legacy-gravity yes`). This also changes
  gravity in other actions. **Jump timing** still controls startup independently.
* **Jump momentum** imports the horizontal stick impulse, carried ground
  speed multiplier and cap for takeoff (`--legacy-jump-momentum yes`). The
  impulse also applies to footstool jumps. Use the same settings for
  recording and replay. See the [horizontal jump test](../docs/evidence/legacy-parameters.md#horizontal-jump-test).

Each option starts off. Changing profiles or clearing the file resets every option.
Choose **Clear** to remove the selection. Use just one of `--legacy-dash` and
`--legacy-movement`. Keep the file outside the launcher profile folders
and out of source control.

Offline Legacy starts with **Auto · all aerials** for landing lag and
**After nair** for jump windows, set to **0,0**. To compare with unmodified
timing, select **Stock** in both menus. The CLI equivalents are
`--legacy-stock-landing` and `--legacy-stock-buffer`. Each switch controls
only its own setting.

- **Auto · all aerials** requests shorter landing lag on neutral, forward,
  back, up and down aerials for both players. It has no manual timing or
  flashes. Test each fighter and aerial separately.
- **Nair** choices set automatic or manual L-cancel timing independently
  for P1 and P2. These [neutral air trials](../docs/evidence/neutral-landing.md)
  apply only to Luigi and Meta Knight and need a player built with
  `-DS4_NEUTRAL_LANDING=ON`. The command example above sets manual for P1
  and automatic for P2. Do not combine this with all-aerial auto landing.

Both movement and landing options are experimental. Use a full US v304
installation. Switching profiles or restarting clears the file selection and
restores the landing default. Boot checks, Vanilla and peer play omit both.

### Jump windows

For offline Legacy, choose a **Jump** mode and the button each player
already uses to jump. For example, **P1 Y · P2 X** filters Y for player one
and X for player two. Other buttons pass through unchanged. The selector
leaves in-game bindings alone. This experiment covers Luigi and Meta Knight
on US v304. The jump menu is independent of landing lag.

- **Stock** leaves the original jump window in place.
- **After nair** is the default. It filters early presses after a neutral
  aerial. Use `--legacy-jump-window 0,10` for the example pair.
  Private builds with `S4_LOCAL_JUMP_TIMINGS` also filter the directional
  timings in their calibration table when **After nair** is selected.
- **All aerials** adds forward, back, up and down aerials. Use
  `--legacy-aerial-window 0,10` with a player that supports this flag.
  Choose **Stock** or **Auto · all aerials** for landing lag. Per-player
  nair landing rules cannot be combined with this jump option.

Choose 0 to 10 ticks per seat and press **Play offline**. Zero rejects
early presses until the first observed jump opportunity. Ten keeps the
original jump window. Switching profiles or restarting clears the
**All aerials** choice. **Save** remembers the buttons, window values or
tag names, and whether the filter is off. An enabled filter comes back as
**After nair**. Choose **P1 X · P2 X** and save to restore the original
button choice. Older profiles start with X for both players.

For either filter, turn on **Use tag buffers** and enter the two
names in seat order. Leave a guest seat blank. Switching names keeps the
button choices with their seats. With custom controls, choose **Stock**
for jumps and **Save** to keep the filter off. Your pair remains available.
The CLI uses its own arguments each run. Use `--legacy-stock-buffer` to
turn the filter off. Either explicit window pair overrides
`--legacy-jump-tags` for that run. Choose only one window flag.

The optional CLI flag `--legacy-jump-buttons` selects X or Y independently
for each seat. Use `x,x` (default), `x,y`, `y,x` or `y,y` with a window
or tag pair. The example above filters early X on P1 and leaves the
original Y window on P2. Other buttons pass through. The game must
already use that button for jumping. For native recording and replay,
use the same build, window flag, resolved pair, buttons, landing rules and
movement settings on both runs. The player distinguishes the two jump
scopes even when the pair matches. Full-match evidence for the Y option
and physical controller checks are still pending.

At launch the tag option reads the buffer values saved by the
[Options menu](../docs/presentation/OPTIONS.md) in
`private/launcher/legacy/options/`. Swapping names swaps the windows.
Guest, absent and malformed records use the menu default of zero.
Duplicate named seats, the reserved name `rules` and saved control
remaps are refused. Only the two numbers reach the player. The launcher
leaves the menu files untouched. This option imports only the jump
buffer for this test. It does not apply other assists or remap buttons.

For offline Legacy, open **Controllers → Saved button maps…**, enter two
saved tags in seat order and choose **Apply maps**. To return to standard
buttons while keeping your GameCube ports, choose **Clear maps** there.
**Default controls** clears both settings. Switch profiles or close the
launcher to forget the names. **Save** leaves this selection out.
For both settings together, enable **Use tag buffers**, enter the two
saved names, then open **Saved button maps…** and apply the same pair.
Select a jump window scope. Stock buffering keeps the maps alone.
Turn off GameCube checks before applying maps.

The launcher checks both records when you apply them and reads the maps
again at launch. The CLI uses `--legacy-control-tags` for the same
selection. Both names must have valid records and each
must keep A and B reachable on the four face buttons. To use the saved
windows too, pass the same two names to `--legacy-jump-tags` in the same
order. The launcher reads each record once per launch and passes only
numeric maps and windows to the player. Explicit windows still work.
Jump buttons refer to the mapped buttons. Device checks, recording,
playback and Vanilla cannot use these maps.

The US v304 player applies each map while the existing fighter reader can
verify that seat. A missing or ambiguous actor leaves new presses raw.
A held button whose binding changes at that boundary needs a release
before its next press. After a disconnect or controller type change,
release each held mapped button or trigger before using it again. Other
controls remain available. Overlays that retain fighters, including a possible
pause screen, can still receive mapped buttons. Confirm the behavior on
real hardware before relying on this pilot.

Use the US v304 installation and two local players in seat order.
Keep custom controls off for this test. The jump
buffer alone does not change landing lag. A held press that was
rejected stays consumed until release. Aerials outside the active timing table and
unrecognized motion clocks keep the stock path. The replay
used GamePad and Pro inputs. Two Pro or two GameCube devices need a
physical check. See [the test procedure](../docs/evidence/input-buffer.md).

On a USB-enabled Windows build, open **Controllers** beside **Game files**.
Choose **GameCube · choose ports…** and select the [calibration file](../tests/devices/README.md).
The first port shown is P1 and the second is P2. Check the assignment
before clicking **Play offline**. For travel and reconnection totals, use
**GameCube · choose ports and check…** instead. After play, open the
**GC** menu and select **View last check…**. Choosing a file reads its
current settings once. Reselect it to apply edits. **Default controls**,
changing profiles or closing the launcher clears the selection and report
from the menu. The private session log stays in your profile. Save and
peer tests ignore this choice.

For a single command-line session, add `--gc-pads private/ports.txt`. Add `--legacy-outfits <folder>` only for a single offline Legacy session. The launcher removes its temporary pack after the player exits. The standalone diagnostic `tools/play.py` keeps its own save locations outside the launcher profiles.

Add `--gc-check` alongside `--gc-pads` and `--play-local` for a private
controller check. The launcher prints the ports, missing travel directions,
reconnect observations and simultaneous button count when the session
closes. A minus sign means the low endpoint and a plus sign means the high
endpoint. For example, `R+` means the right trigger never reached full
travel. Use the [two-seat procedure](../tests/devices/README.md#checking-a-pair-during-normal-play)
to distinguish untested inputs from a calibration problem. This setting
expires when you close the player.

## Local setup

Choose **Save** to remember the selected game location and local port for
this profile. The checks use your current fields without overwriting the
saved settings. Switching profiles reloads the last saved values.

- The profile paths are `private/launcher/legacy/` and `private/launcher/vanilla/`. Each owns its settings, save input directory and reports. The boot check reads the selected save directory. Only the offline player writes game saves. Headless startup reads them.
- Select a complete US WUA or parent folder of matching US base and v304 update. Use the [build directions](../docs/HANDOFF-NATIVE.md) and `private/full` as the build folder. The game location is configured per mode. The common executable and unmodified input dump can be shared. Never modify the original title to install Legacy.
- Use the [network build instructions](../tests/session/README.md) with the synthetic fixture in `build/driver-fixture/gen`. Configure both peers with the same source revision. If you change revisions, refresh `S4_REVISION` before building. Build the launcher targets alongside the session trial and its offline reference.

```text
cmake --build build/session --target session_trial headless s4_direct s4_direct_session s4_session_io_test --parallel 1
```

## Local startup and renderer checks

From the repository root, use the same complete US title for the build and
each check. Replace `<game>` with a WUA or the parent of the extracted base
and v304 update. The first command builds the standalone runner. The next
two check 60 frames of startup with separate saves.

```text
python tools/build_game.py --folder private/full --game "<game>" --build-only
python -m launcher.client --profile legacy --boot-check "<game>"
python -m launcher.client --profile vanilla --boot-check "<game>"
```

The launcher prefers `private/full/build/game/headless` (with `.exe` on Windows).
If absent, it accepts `private/full/build/peers/driver/headless` from
`--full-route-build --peer-deps`. Both use `private/full/generated/image.bin`.
After a startup failure, inspect the selected build before retrying.

For a scripted renderer check from the development checkout, run
`python tools/card_check.py private/full "<game>"`. The source review ZIP excludes
the preview controls. In that installation add `--script "<input file>"`
to supply your own local replay. A custom script cannot establish that
the standard match route displayed correctly.
For interactive play, run `python tools/play.py private/full "<game>"` yourself.
Both scripts require the standalone build and also accept a text file with
the game path on its first line, relative to the working directory.
On Windows use an x64 Visual Studio developer shell. Optional `--fast`
builds optimized objects separately in `private/fast`.

Reserve `S4_LOCAL_HEAP_TAIL=ON` for isolated replay experiments.
Managed builds reset this option to OFF in the selected build directory.
The renderer scripts reject an enabled source or optimized cache. Preserve
experimental builds separately before rebuilding in the normal location.

## Check local Vanilla files for 4Glory

Run this offline check with the parent of the extracted USA title folders.

```text
python -B -m launcher.client --profile vanilla --4glory-check "<title parent>"
```

The [4Glory setup guide](https://4glory.gg/setup/) specifies USA base
`0005000010144F00`, update `0005000E10144F00` v304 and optional DLC
`0005000C10144F00`. Use a regular local parent with one directory per title
and `code/`, `content/`, `meta/` inside each. The check reads title metadata,
checks the project's expected paths and computes CRC32 over the entire update
`code/cross_f.rpx` against the published `0x63FAA900`. The separate
`legacy_update_matches` flag reports the Legacy target digest for comparison.
It cannot substitute for 4Glory's check. A null digest result means untested.

Exit 0 means the shallow path, identity, version and CRC checks passed.
Exit 1 means a setup issue. This cannot verify all payloads, detect every mod,
authenticate a client or establish crossplay. The check ignores saved settings
and uses no overlay, profile writes, executable launch or network connection.

## Diagnose an incomplete installation

Run this read-only check on the parent of your own extracted titles.
The optional second folder may contain loose data from a modding project.

```text
python -B tools/base_readiness.py --game "TITLE_PARENT" --probe-base-files "ARCHIVE_FOLDER" --explain
```

Use one subfolder per title. Folder names can vary. The launcher reads
the identity in each `code/app.xml`. The original US game is
`0005000010144F00`. Its `code/cross_f.rpx`, `content/dt00`, `content/dt01`,
`content/ls`, `content/movie/` and `content/sound/` belong together. The base
resource table may be indexed inside dt00 or dt01. Leave it there. The
v304 update has its own separate patch table. Keep the update beside
the original game folder. DLC is optional.
Loose archives can support a diagnostic. They cannot supply the base
manifest or all the startup media. A successful layout check still needs a
boot test. Omit `--explain` for JSON.

## Check a private Legacy outfit overlay

For an offline 60-frame startup diagnostic, pass a complete US title and a separate staging directory. Rebuild the native headless target with overlay support first.

```text
python -m launcher.client --profile legacy --boot-check "<complete title>" --legacy-outfits "private/outfit-stage"
```

Pass the root of one of the two layouts below. The launcher removes the temporary pack and saves from its private Legacy report folder after the check. It leaves the original title untouched. Ordinary startup uses no overlay. Vanilla, update-only probes and peer sessions cannot select this option.

### Packed overlay

Use the complete output folder from [Peace’s overlay builder](../docs/presentation/OVERLAY.md) with the parent of the extracted US base game and v304 update. A WUA cannot supply the individual update files for this check.

```text
python -m launcher.client --profile legacy --boot-check "<extracted title parent>" --legacy-outfits "private/overlay"
```

* Keep `overlay.json` next to `content/`. The launcher checks the exact file list, byte lengths and SHA-256 digests in the receipt, including every original update file replaced by the overlay. If the source files changed, regenerate the overlay on that installation. Use only an overlay you built locally. The receipt checks consistency and cannot authenticate an author.
* Keep the four resource indexes, four regional parameter packages, patch list, paired body packages, parts and UI packages together under `content/patch/`. The launcher checks package names, folder sizes, indexed body model ranges and agreement of the four decoded character tables. Only the `patch/` entries reach the guest. Never share the generated files.

### Loose staging

Use a directory containing only `patch/` with an extracted title or WUA.

* Supply `patch/resource` and `patch/data/param/ui/ui_character_db.bin`, plus the same pair for each of `(us_en)`, `(us_fr)` and `(us_sp)`. For example, `patch/resource(us_en)` corresponds to `patch/data(us_en)/param/ui/ui_character_db.bin`. The four decoded character tables must agree.
* Stage both `model.nud` and `model.nut` for each supported fighter under both `patch/data/fighter/<fighter>/model/body/c08/` and `c09/`. Include the other indexed files for those slots. Eight-player bodies use paired `l08/` and `l09/` directories. Matching portrait and stock textures can also be staged. The guest sees these files under `/vol/content/patch/`.
* Each index must describe the loose file names and their stored and decoded byte lengths. Packed body archives, review ZIPs and unrelated files are rejected. The optional binary `patch/patchlist` is carried through as supplied. Keep all derived content private.

The launcher reads existing resource indexes. It cannot generate new entries from a costume table and portraits alone. A successful diagnostic checks the mount and startup log. Selecting a new outfit, rendering it in a match and covering the full roster still require separate tests.

Run the synthetic checks without a game or controller. The mount test builds a standalone Clang harness and exercises extracted and WUA inputs. Use an x64 developer shell on Windows.

```text
python -B tests/test_outfit_pack.py
python -B tests/test_packed_outfits.py
python -B tests/test_outfit_mount.py
python -B tests/test_launcher_profiles.py
```

## Check two peers

Choose the same mode, build and test. One person chooses P1 and the other chooses P2. Each enters their own local UDP port and the other person's IPv4 address and port. Generate a fresh invitation and share it privately for that attempt. The launcher contacts only the specified endpoint. The remote address and invitation stay out of saved settings. Both peers need reachable UDP ports.

- **Check peer** closes the connection after both sides acknowledge setup. It does not load an image or exchange pad inputs.
- **Run peer simulation** keeps the connection open for 60 frames and a second 60-frame game. By default each peer creates its own temporary input script. The native driver sends provisional samples and committed pads, corrects past predictions, and confirms the final frame and input transcript before each game can pass. Both peers must agree on the build, profile, fixture image and simulation settings. The fixture uses no retail files, live controllers, display or sound device.
- **Poll synthetic pads** switches the simulation to changing synthetic GameCube and Pro controller reports. Select it on both peers, or add `--synthetic-pads` to both commands below. Each peer samples the upcoming frame at two points before the final input. A replay reuses the original committed input. It never polls a controller again for that frame.

For the same simulation on one computer, start these commands in separate terminals. Supply the same fresh 64-digit hexadecimal invitation at the private prompts. The launcher passes it to each helper through standard input.

```text
python -m launcher.client --profile legacy --slot 0 --port 51420 --session 127.0.0.1:51421
python -m launcher.client --profile legacy --slot 1 --port 51421 --session 127.0.0.1:51420
```

### Automated verification

```text
build/session/s4_session_io_test
python tests/launcher_connect.py
python tests/session/direct_session.py
```

The first command verifies the controller and presentation interfaces in memory. The last command launches independent loopback peers using temporary ports. It compares every confirmed frame against a separate two-controller offline run, including memory, threads, drawing and sound. It checks both input providers in both modes, a rematch, recovery after measured packet drops and reordering, setup mismatches, malformed input and stalled or exited guests.

Each replay replaces the corresponding pending graphics commands. Only confirmed frames deliver those commands alongside corrected TV and GamePad sound blocks. The consumer checks the order and digests the delivered commands and PCM after passing the samples through memory queues. The test compares that digest to the offline trace. The synthetic guest should request exactly one picture per frame. A clock that advances after the guest stops drawing fails this test.

This output path accepts only the synthetic guest's self-contained alpha-test and swap commands. CMake checks the generated guest against the local fixture and pins its image digest. A matching pair of other images still fails before startup. Retail graphics commands can reference mutable guest resources. A real renderer will need to capture those resources safely before restoring or replacing their frame.

For custom fixture scripts, `s4_direct_session` requires `--session --image FILE --script FILE --frames N --games N`, plus `--profile legacy|vanilla --slot 0|1 --port N --peer IPv4:port` and one of `--loopback` or `--direct`. Replace `--script FILE` with `--synthetic-pads` to poll a synthetic controller. Reserve `--direct` for a player initiating a connection to a specific non-loopback peer. The optional `--stress` injects packet faults on loopback only. Use 16 to 10,000 frames and one to five games. Each [script](../runtime/driver/script.h) starts at frame zero and contains strictly increasing changes for its own player only. Slot 0 uses player 1, slot 1 uses player 2. Repeated games reuse that local script.

The helper reads the invitation from redirected standard input. It emits a single JSON receipt with `status=simulated` and `playable=false` only after all games pass. Exit codes distinguish invalid input (2), local setup failure (3), unconfirmed setup (4), driver startup (5), input exchange or guest failure (6), and result disagreement or incomplete verification (7). No result is posted to a service.

### Local rollback diagnostics

**Test local rollback** exercises a mixed-mode rejection followed by a same-mode two-game simulation with 80 ms of artificial delay. To repeat without opening the launcher, use either of the following commands.

```text
python -m launcher.client --rollback-check
python -m launcher.client --profile vanilla --rollback-check
```

Use `--full-check` in place of `--rollback-check` for the complete 300-frame local test matrix. These are simulations. Both launch paths still need a rendered match, a stock comparison, separate save and content checks, real pads and an independent-machine direct match with rollback and rematch.

### Saved landing timing on both seats

Use a separate clean checkout of this revision, the complete supported
US v304 title and two saved Options tags. In PowerShell, set `$game` to
your own local title. Build and check the offline Legacy player first.

```powershell
py -3.12 tools/build_game.py --game "$game" --landing-player
py -3.12 -m launcher.client --profile legacy --player-build landing-player --check-player "$game"
```

For the launcher, start `py -3.12 -m launcher.client --profile legacy --player-build landing-player`.
Apply the two saved control maps in seat order, choose **Use tag buffers**
with the same pair and **All aerials**, then select **Saved tags · all aerials**
for landing. The equivalent local play command is

```powershell
py -3.12 -m launcher.client --profile legacy --player-build landing-player --play-local "$game" --legacy-control-tags P1 P2 --legacy-tag-landing
```

Replace P1 and P2 with the saved tag names. Each record supplies one map,
jump window and automatic or manual landing choice for that player. The
per-seat rule sets the window scope. Separate global reductions and
independent window overrides are incompatible. The player receives only
the settings. Edit or reset options between launches, then start the next
match to read both records again. The offline adapters are for the two
measured fighters and five aerial contacts. This mode is unavailable for
Vanilla and peers. A successful startup check verifies neither contact
timing nor controller input.
