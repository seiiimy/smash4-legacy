# tests

No game file is needed for any of these.

| Test | What it proves |
|---|---|
| `python tests/test_no_game_files.py` | Checks ignore rules, paths, file signatures and sizes in HEAD history, the index and tracked edits. Run before every push |
| `python tests/test_privacy_guard.py` | Exercises the file checks in temporary repositories using synthetic data |
| `python tests/test_tools.py` | The dump and Melee tools fail when the file is not the right one, and never leave wrong numbers behind |
| `python tests/test_bad_inputs.py` | Wrong updates, wrong disc revisions, and empty, cut and mislabeled files: every tool that reads a dump says no and leaves nothing behind |
| `python tests/test_local_checks.py` | What `tools/local_checks.py` says about made-up games and discs. Needs cmake, ninja and clang |
| `python tools/local_checks.py --game "<your .wua>" --melee "<Melee .iso>" --stats private/stats.json` | On a PC with the real files: answers the checks `base-content`, `dlc-content` and `global-rules`. Reads only, no window |
| `tests\windows\run.bat` | Windows x64 only. Uses CMake and Ninja to compile, link and run a C++20 probe with Clang 23, Visual Studio 2022 and the Windows SDK |
| `tests\windows\run.bat scheduler` | Adds 33 native scheduler, locking and save-state checks |
| `tests\windows\run.bat rollback` | Adds two independent 2,000-frame logs and a seven-frame rollback test with 10,000 confirmed frames |
| `tests\windows\run.bat os` | Runs synthetic display, controller and storage tests. Checks the save tree twice |
| `tests\windows\run.bat core` | Runs the general OS guest, checks all 1,185 assertions and guest shutdown, then verifies 1,000 seven-frame rollbacks |
| `python tests/gfx/aperture.py --output`, `--card`, `--shaders` | Depth, stencil, blending, surfaces and streamed vertices on the CPU, the same with Vulkan, and random shaders compared bit for bit. See `tests/gfx/draw_bridge.md` |
| `python tools/play.py private/complete "<your .wua>" --fast` | Plays the original game in a window, with controllers, keyboard and sound. `--measure N` only times it. Not run on Windows or on the real game yet |
| `python tools/card_check.py private/complete "<your .wua>"` | Plays the scripted match without a window, draws it with the new renderer, saves pictures in `private/` and lists what is still missing. Needs a real build. `--fast` compiles the game's code with optimization first. Fails when a screen is black while the match is paused (3230 and 3520 are such frames) or played |
| `python tools/card_check.py private/complete "<your .wua>" --rematch-look` | Plays through the first match and says in lines with `REMATCH` whether a second one starts, from a few pictures. A hint and `DIAGNOSTIC ONLY`, never a pass |
| `python tools/card_check.py private/complete "<your .wua>" --rematch-result` | Plays the second match to its end too and says in lines with `REMATCH END` whether its results and the selection came. The same hint and `DIAGNOSTIC ONLY`. After `--timed-match --rematch` it draws every frame, and `SPEED` says how long they took |
| `python tools/card_check.py private/complete "<your .wua>" --light-check` | Draws every frame of three windows of the known route and only looks at the rest. `SPEED` says how long the frames of each window took. With `--no-scene-clears --same-light-as <the run with them>` the lines with `LIGHT` say whether the light stays right without the provisional clears. A hint and `DIAGNOSTIC ONLY`. After `--rematch-result` one run does both. Not run on the real game yet |
| `python tools/run_evidence.py private/<with clears> private/<without> --light` | The same verdict on two runs that are already there |
| `python tools/cemu_parity.py private/<run>/pictures private/<screenshots>` | Compares the pictures of a run with Cemu screenshots of the same moments and names the parts of the screen that differ. A hint, not a proof |
| `python tests/driver/test_cemu_parity.py` | What that command says about made-up pictures. No build needed |
| `python tests/driver/test_card_check.py` | What that command and `tools/run_evidence.py` say about made-up runs. No build needed |
| `python tests/driver/test_rematch.py` | The inputs of the second match, and what `REMATCH` says about made-up pictures of it. No build needed |
| `python3 tests/preview/run.py` | Draws a synthetic triangle in the optional CPU preview from 18 camera directions and refuses flat or broken matrices. Linux only so far |
| `python tests/sched/order.py [frames]` | Three cores, contended locks, timers, events and queues: every system call comes at the same time, on the same core and with the same registers in separate runs and after going back. Needs only clang, `ld.lld` and `llvm-nm` |
| `tests/oracle/run.sh <dolphin source> 3000` | Every instruction, every kind of branch and random small programs give the same bits as Dolphin's interpreter |
| `tests/gfx/run.sh <Cemu source> 100000` | Layouts, state and the place of every pixel are the same as in Cemu's code. Linux. Needs a Cemu newer than 2.6, tested with `c9f3f1b43562e819a393f1cc92ce877484aeb368` |
| `tests/program/run.sh` | A whole PowerPC program gives the same output through our recompiler and in qemu |
| `python tests/driver/fixture.py` | Builds the small made-up game and `headless`, on Windows or Linux, and compares two runs. **Start here to write rollback tests** |
| `tests/driver/run.sh` | The frame-by-frame driver, input scripts, and one command from a made-up `.wua` to two equal runs |
| `tests/sched/run.sh [frames]` | The scheduler keeps its rules, runs always go the same way, and rollback changes nothing |

The last three need Linux, or WSL on Windows, with clang, python3, libfmt-dev, gcc-powerpc-linux-gnu and qemu-user.
With g++-aarch64-linux-gnu, g++-mingw-w64-x86-64-posix and wine64, `tests/sched` also checks ARM64 and Windows.
Dolphin commit used: `232654f2b72d27f84bd72951233a5c822f126ee2`.

## Windows synthetic tests

Use a terminal with the [Windows build tools](../docs/TASK-4.md) on PATH.
The `rollback`, `os` and `core` commands also need `python`, `zig`, `ld.lld.exe` and
`llvm-nm`. Tested with Zig 0.14.1 for the freestanding PowerPC C fixtures and
LLVM 23.1.7 for linking and native C++. The optional Python package
`zstandard` adds compressed blocks to the synthetic archive. Without it the
storage test covers uncompressed blocks. The Linux/qemu oracle stays separate.

The standalone `core` build uses a test-only unsigned remainder helper for
the PowerPC guest. The expected guest exit code is 7 after cleanup. The
Windows runner returns 0 only when the checks and comparisons also pass.

Each command builds below `build/`. They only use test programs in this
repository. The long replay can take several minutes. It waits for the
first frame request, checks the guest completion counter on every step,
and uses seven initial predictions before timing the requested number of
full rollbacks. A 10,000-frame run must report `10000 compared, 0 different`.
These tests do not prove performance or correctness on real gameplay.

## File audit

The file check needs a full clone. It checks the current branch's reachable history, index and tracked edits. It also rejects any tracked layer marked `in_repo: false` in the committed or staged menu manifests, even after a manifest is removed. Exit 1 means a policy finding and 2 means the audit could not finish. Review assets manually too. A clean scan cannot establish provenance or detect every renamed file.
