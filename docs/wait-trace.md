# Measure a missed swap

For a **private diagnostic run only**, start from an isolated build of the
same revision, script, arguments and title as the control. Set `$build` to
its CMake directory and `$replayArgs` to the original headless argument array
with fresh log and picture destinations. Use a fresh directory for stderr.

```powershell
cmake -S . -B "$build" -DS4_TRACE_WAITS=ON
if ($LASTEXITCODE) { throw "Configure failed" }
cmake --build "$build" --target headless --parallel 2
if ($LASTEXITCODE) { throw "Build failed" }
$windows = "2626-2630,23238-23243"
$env:S4_WAIT_WINDOWS = $windows
try {
  & "$build/headless.exe" @replayArgs 2>waits.txt
  if ($LASTEXITCODE) { throw "Replay failed" }
} finally { Remove-Item Env:S4_WAIT_WINDOWS }
python -B tools/wait_summary.py waits.txt --windows $windows
```

Use PowerShell 7 with UTF-8 stderr, or redirect directly to a file from
a subprocess. The optional `--slot N` includes waits ending on zero-request
frames for the selected scheduler slot. Use the swap thread identified in
that exact run. Keep the raw trace, file paths and all game data private.

The half-open guest execution step for frame F can finish by expiring timers
before the next thread runs. The end of a wait is readiness, cancellation
or expiry, independent of dispatch latency. An owner is recorded at entry.
The thread issuing a wake may differ from the owner. An unknown actor or
owner is zero. A wait still open at the last observed boundary has only a
lower bound until it ends. Determine the exact OS call from the same build's
file and line. Wait keys alone are ambiguous.

The summary reports guest ticks at 62,156,250 Hz and per-frame counts of
requests, displayed pictures and vertical syncs. It cannot determine
causality or host milliseconds. Compare control hashes and swap counts
separately. Do not use these runs for timings, release checks or restored
runs. The normal build has no scheduler probes.
