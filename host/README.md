# Devices and extra display frames

The driver runs on a single simulation thread. Decode one calibrated 37-byte
GameCube report with decode_adapter or call windows::read_pad with an XInput
port. The latter maps button names, uses the SDK trigger threshold, and
retains full signed stick travel. Apply any user dead zones before encoding.
On the simulation thread, use DriverMatch::report for provisional changes
between ticks and pass the final sample to advance. With a bound device, use
device_event or adapter_event and latch the local pad before advance. Use pack
and unpack for offline comparisons so both paths see identical hundredths.
Disconnect clears the pad.

For a rendered network match, construct a fresh `GraphicsRestore` around
the attached draw bridge. Call `match.bind_graphics(pair)` once after
`start()` and before the first input. Keep the bridge and pair alive until
the match is destroyed. The peer owns captures and restores during play.
Do not issue a second capture or restore from the display callback.
The bridge follows hidden correction commands and draws the last frame.
If that picture needs earlier pixels, DriverMatch rebuilds once with full
drawing, starting one frame earlier when possible. Rebuilds reuse the
recorded inputs. Keep action and effect callbacks deterministic and
restrict writes to the restored guest. Publish feedback in the observer.
Check `advance()` and `pair.needs_redraw()` before presenting. On a failed
advance stop the match. The host still selects the display sink.
See `runtime/gfx/HOST.md`.

The sender treats a change in fast-fall eligibility at -0.67 on the wire,
horizontal shield displacement at ±0.70, and damage-stick deflection after
filtering through ±0.28 as immediate input edges. Jump edges include main Y
at +0.67 for tap jump, either Y falling below +0.30 for a short hop, and
main X at ±0.13 for takeoff facing. Both directions are sent, including
retractions. The earlier ±0.66 vertical notification remains active.
This only changes when the
sender offers a provisional sample. It does not change committed values or
decide whether a fighter is eligible for an action. The portable subframe
test checks both directions of each relevant one-unit crossing, including
a reversal during the analog throttle interval.

Give a PcmPipe to std::ref as the playback callback. It routes one device,
TV by default. A second pipe can handle the GamePad. ConfirmedAudio owns the
driver sound callback during play. Only the driver's reversible digest sees
predicted samples and pause redraws. A previously installed speaker callback
is restored on teardown. Pass it as the playback callback for confirmed
frames if using that same device. A missed device deadline yields silence.
A full pipe drops one complete 144-pair block. Track dropped() and silenced()
for delivery problems. Clear only after producer and consumer stop.

On a dedicated Windows thread, create windows::Output, call start(pipe) with
a prefilled queue and wait on a stop event and the event() handle using
WaitForMultipleObjects. The local player also checks the endpoint padding
after 20 ms without a render signal. Each check uses the same refill path,
so a late wake on a full endpoint consumes no extra PCM. The player reports
timeout checks separately from missing samples. Stop or a failed wait or
refill ends the worker. Later TV blocks count as dropped without filling
an abandoned pipe. Close the endpoint on that thread. The shared endpoint
receives stereo 48 kHz signed PCM with OS format conversion. The helper never
adjusts endpoint settings or volume. The test injects a memory device.

DisplayClock::plan prioritizes the next simulation tick. Recheck the budget
after catching up. For a spare period use Preview::run only between ticks.
Render inside the callback and copy any referenced resources before return.
A failed restore is fatal. Repeat the previous picture on NoPicture or
TooLarge. A preview is one guessed tick, so unchanged input can repeat the
same picture on multiple display periods. Never commit a preview as a tick.
Use the owner checkpoint fix before combining repeated previews with the
rollback history. CPU preview cost excludes a GPU and display scanout.

Use gc_usb.h to acquire a caller-selected adapter on a device thread.
Use gc_inputs.h to route its decoded reports to one or two local input
providers. See tests/devices for the dependency, menu routing and injected
endpoint checks.
Tests use synthetic input and muted sinks. Physical USB, end-to-end device
timing, physical playback, drift under real clocks and the final renderer
still need independent checks.

## Measuring host input boundaries

With --frames N, the player prints HOST READ summaries at exit. Each focused
successful XInput read or keyboard snapshot has its own steady-clock timestamp.
In [optional GameCube mode](../tests/devices/README.md) both seats share
the transfer completion timestamp. Each seat counts a delivered packet once.
Holding its state across steps does not produce extra latency observations.
Inactive windows and failed reads contribute no samples. Each player and input
source has a separate set of up to 65,536 observations. Reports show p50, p95,
p99 and max to step entry, step return, and the return from presenting a new
picture in that same step. Repeated, skipped and unavailable pictures do not
enter the last distribution. The counts can therefore differ. Finite runs also
include the existing frame inspection work before presentation. No pad values,
identifiers or per-frame input logs are saved.

These are host intervals. A poll may read unchanged state. The markers cannot
measure physical input, guest response to a particular press or monitor scanout.
For the callback path, pass an optional host::subframe::Report pointer to
DriverMatch::latch or latch_read to retrieve the exact game, target, serial and
capture time that accompanied the selected pad. Only use the output on success.
A later event can update the next target without rewriting that receipt. The
provider clock must match the comparison clock before computing any age.

Headless regressions use tests/driver/play_pads.cpp and tests/session/subframe.cpp.

Ledge choices can change inside one analog band. For example, a fighter
facing right on an armed ledge climbs at (40, -47) and drops at (40, -48)
in hundredths. The sender reports the crossing on either stick without
waiting for the analog timer. It checks both possible facings, since a
rollback can reverse the character. The fighter still decides the action.
The subframe test checks adjacent stick positions against the ledge callback.
tests/netplay/late_hints.cpp checks when a peer replays that change and
whether an authoritative correction restores the original input.

## Movement under late input

Run `python -B tests/host/run.py --dependencies PATH` with the parent directory
of monocypher. The dash, ledge, support and impact programs compare corrected
ticks with timely inputs through the peer transport. Pass a locally prepared
parameter table to the built dash_rewind executable for the fighter sweep.

Legacy callers supply the current ground action, forward tilt age and eligible
transition checks. Apply the entry impulse once and restore the action and
timers with fighter state. The reference functions are ftCo_Dash, ftCo_Run,
ftCo_RunBrake and ftCommon_CalcGroundAccel_DashRun from the NTSC 1.02 decomp.
The two-seat ledge helper must be checkpointed with the fighters. Call it in
collision traversal order using the current edge connectivity. A release is
visible to a later claimant in that tick. The tests supply those contacts and
animation windows. Live collision callbacks and input timing need separate runs.
