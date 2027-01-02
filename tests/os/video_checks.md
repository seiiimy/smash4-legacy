# Video and compression service checks

The Windows OS test library now includes the pending misc.cpp module.
It implements zlib125 in guest memory. Its only external compression
reference is the separate test program. The host runtime does not link a
second copy of zlib.

## Reproduce with an x64 Windows developer shell

Use the project prerequisites for the existing screen and files fixtures.
The video comparison also needs an installed FFmpeg containing libx264.
Run from the repository root.

~~~powershell
python tests/windows/rollback.py prepare-os
cmake -S tests/windows -B build/windows-os -G Ninja -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_C_COMPILER=clang -DCMAKE_BUILD_TYPE=Release -DCHECK_SCHEDULER=ON -DCHECK_OS=ON
cmake --build build/windows-os --target video_check --parallel 1
python tests/os/video_fixture.py build/windows-os/video_check.exe
~~~

The generated screen program supplies the engine link symbols. The test
initializes clean guest memory and invokes the registered OS functions
directly. It opens no game, display, sound device or network connection.
Two original YUV patterns produce an IDR followed by a dependent P frame.
The Microsoft decoder's active NV12 bytes are compared with FFmpeg's own
decoder and the test also checks row guards, callbacks, user data and a
double timestamp. A restore must reproduce the dependent picture and
the entire guest memory hash. Bad ranges, a truncated SPS and a missing
stream must fail without a frame.

For a negative control, configure a separate prepared test build with
-DCMAKE_CXX_FLAGS=-DS4_NO_MF_VIDEO. Use the same script with --unavailable.
Even a valid stream must then produce a generic decoder error, no callback
and no guest mutation. Use that control only on the intentionally disabled
build.

## Interface and current limits

The call signatures follow the [wut decoder declarations](https://github.com/devkitPro/wut/blob/master/include/h264/decode.h).
In particular the user-memory setter takes a pointer to the guest pointer.
The callback descriptor contains a pointer to an array of result pointers.
The [wut stream definitions](https://github.com/devkitPro/wut/blob/master/include/h264/stream.h)
supply the offsets and error codes.

The [Windows Media Foundation software decoder](https://learn.microsoft.com/en-us/windows/win32/medfound/h-264-video-decoder)
accepts Annex B input. The implementation requests NV12 without a graphics
device manager. It supports one complete progressive picture per call
starting at an IDR containing SPS and PPS. Each picture is output immediately
with coded dimensions and a pitch rounded to 256 bytes. The buffered mode
flag is stored. Delayed output, B-frame display reordering, cropping,
interlaced inputs, VUI metadata, framing split across submissions and exact
console status conventions still need verification. No full movie or
throughput claim follows from the synthetic checks.

To keep rollback independent of host decoder state, each call reconstructs
the current group from compressed input saved in the guest work buffer.
The group is limited by that buffer, 16 MiB and 256 packets. Decoding cost
grows with group length. All native objects are gone before guest callback
execution. On hosts without this backend, execution returns a decoder error
without publishing pixels. Successful import resolution alone cannot prove
that playback works.

## Opening movie transition rehearsal

Run from the repository root with Python 3.12.

~~~powershell
python -B tests/driver/test_opening_timeline.py
python -B tests/driver/opening_timeline.py "<path to the locally installed US opening MP4>"
~~~

The default timing reference uses the US opening named in
`tools/base_readiness.py`. The test reads the container timing tables
and skips media payloads. It checks presentation order, edit offsets,
the number of packets and the largest interval between sync samples.
Counts of reordered timestamps describe the container. Only a decode
and display test can establish correct playback.

Two generated recordings use the existing input parser. The simulated
60 Hz clock runs through the edited duration or receives a Plus edge at
tick 370. Each branch must stop both clocks at the boundary, consume a
held skip once and allow a fresh confirmation. Five seven-tick replays
per branch compare every tick, including held input and transition state.
These are model ticks relative to the movie. The game may use a different
skip policy or transition time. The check does not start a title, play
audio, render frames or establish any real menu behavior.

## Windows picture order and restart

Build the `video_group_check` target alongside `video_check` on Windows.
Use FFmpeg and FFprobe from PATH. The default case creates 13 small
pictures in memory with B pictures between reference frames. The optional
full run expects the local US opening and its original timing tables.

~~~sh
python -B tests/os/test_video_group.py
python -B tests/os/video_group.py path/to/video_group_check.exe --movie path/to/crs-f_mov_01_OP_EN.mp4 --full
~~~

The first command checks the harness with synthetic metadata and receipts
only. The second runs the decoder. Without `--full`, a supplied movie is
checked through the first sync group. `--full` requires a movie.

The host decodes each independent group in coded order, draining the
Windows software decoder through a display-order callback. FFmpeg
separately decodes the original container to NV12 frame checksums.
Each reference timestamp must match the corresponding presentation
timestamp in the stream's original time base, even for repeated pictures.
The full check compares every packet's presentation time in decode order,
every sample size and every sync boundary to the MP4 tables. It also
checks cadence, maximum group sizes and the number of order reversals.
The check requires every output index and checksum in sequence, interrupts
delivery, then starts the group again from its sync picture. The simulated
Plus input at tick 370 determines the exact stop inside the relevant group.
Other groups stop after the first two pictures or at the end if shorter.
The test rejects invalid indices, repeated indices and missing order
entries. A build without Media Foundation returns 77 and cannot pass.

For the small generated group the check also replays all 13 compressed
prefixes in immediate mode. The expected picture is the display index
of the last coded packet in each prefix. The decoder reuses one
caller-supplied NV12 allocation within each output format and decode call.
The test checks that the next output request starts with zero valid bytes
and no previous timestamp. Storage never survives a call into the guest.
Replaying every prefix still requires quadratic decode work across a group.

The installed 1280 by 720 opening had 60 independent groups and 3,141
pictures. 2,339 had different coded and display indices. All pictures
matched twice, with 3,054 distinct reference checksums. The skip point
was after picture 185, 21 pictures into the second group. The check
streams compressed data and retains no movie or decoded image files.

This covers the host decoder and simulated transition. The guest still
uses immediate decoding. This does not establish the title's callback
timing, visible output, audio synchronization, input handling, menu
return or replay after a live transition.

## Compression

The video contract also exercises split inflation, the all-ones output
capacity sentinel, invalid window bits, allocation callbacks, free and
restore. For a broader comparison on Linux, run the existing independent
test against a local zlib source tree.

~~~sh
sh tests/os/zlib_diff.sh /path/to/zlib 3000
~~~

Alternatively set S4_ZLIB_SOURCE and optionally S4_ZLIB_ROUNDS when running
tests/os/run.sh. The compatibility guest is included in that script.
Keep the functional error count and the number of nonidentical compressed
streams separate. Correct decompression does not establish byte identity.

## Resuming a group in the title

Tested on Windows x64, starting with b20c51f and a local optimized
Clang build. The same private US game, update, no existing profile,
GamePad and Pro script and native Vulkan sampling were used. A trace
enabled by `S4_VIDEO_TRACE=1` writes `VIDEO frame event timestamp result`
to stderr. The timestamp is the guest's double from SetBitstream, in
milliseconds for this opening. Execute records cover packets reaching
the decoder after callback and work-area validation. They count decode
attempts, not displayed pictures. A restore may revisit an earlier frame.
No packet payload is logged.

On the original decoder the first 33 pictures succeeded. The first
End/Begin pair was followed by a dependent packet at frame 1133,
timestamp 1101. With the reference history cleared this returned
0x01000000. There were 21 failed decodes through the skip at 1150.

The change preserves the work area's reference history across End/Begin
on the same open decoder. Open and Close clear it. A new self-contained
IDR replaces the old history. No host decoder survives a guest callback.
An independent FFmpeg fixture for baseline, main and high profiles
passed 543 checks per profile. It compares the restored dependent frame
after End/Begin against the uninterrupted memory hash and NV12 data and
rejects a dependent packet alone after Close/Open.

With the change, the same skip at 1150 produced 45 successful packets
and no failures. A later skip at 1300 produced 120 successes and no
failures through 43 Begin/End pairs. The title screen returned at the
1350 sample. Main menu and Smash menu were visible at 1660 and 1820.
The number of attempts changed because rejected packets no longer cause
the same recovery path.

Playback remains open. Native TV and GamePad samples during the movie
were black. At frame 1130 the movie quad had empty program fields for
both shader stages and invalid texture and sampler slots. The trace also
reported invalid color and depth clears. The tests used headless output
without speakers or a physical display. They do not verify a complete
opening, output order, lip sync or physical input latency.

## Opening image recovery after #196

The US opening submitted an unindexed four-corner draw with no vertex
program address. Two invalid texture slots still described contiguous
1280x720 R8 and 640x360 RG8 linear planes. In keep-going mode this
specific full-screen draw can now convert those bytes into the existing
1920x1080 color surface before the ordinary TV and GamePad copies.
It is reported as approximate. Nearest sampling and limited-range
BT.709 are provisional. Strict mode continues to reject the bad slots.

Windows, local US WUA, native Vulkan, no scene clears, S4_HEAP_INDEX=1
and S4_VIDEO_TRACE=1. Draw from 1040 with 60 warm-up frames. Skip at
1150 and run through 1350. In the initial trial 45 executes succeeded.
The former black samples at 1130, 1140 and 1149 gained visible pixels
on both outputs. Ten other sampled BMPs and the final guest hashes
matched the control. At 1130 TV had 802185 lit pixels and GamePad 158592.

A second launch with skip at 1300 ran through 1820. All 120 execute
records returned zero. The renderer drew 74987 of 74987 draws, including
176 approximate movie conversions. Both outputs had lit pixels at 1299,
1350, 1660 and 1820. Frame 1504 missed a screen update. The packet log
still reports invalid slots and clears. This does not verify unskipped
playback, display order, exact color, audio sync or restore behavior.
Keep the playback check open.

For WUA add-on diagnostics build the content_inventory target and use
`content_inventory --check-addons game.wua`. Run
`python -B tests/os/check_addons.py path/to/content_inventory` with
synthetic archives. The local US v304 archive has a separate v96 tree
with 123 readable markers. Their presence establishes neither purchase
status nor runtime access. The test never mounts them as base files.

## Independent pictures that reuse parameter sets

On 0fdf461, leaving the opening running after 1046 exposed a failure
that both skip trials missed. After 256 successful packets the first
failure was execute at frame 1576, timestamp 8574, result 0x01000000.
The title supplies later IDRs without repeating SPS and PPS. Appending
every packet to the first history reached the 256-packet limit.

The initial fix copied parameter sets from the first saved access unit
for an IDR missing both sets. That IDR becomes the first packet
of a new group after successful decode. The packet limit is unchanged.
Open and Close still discard history. With S4_VIDEO_TRACE=1, idr and
resume-idr identify successful independent pictures. Execute is the
only event to count for packet totals.

On the first patched run, history restarted at 1392 and 1588. Execute
at 1576 returned zero and both screens were lit at 1576 and 1600.
The final build additionally requires an IDR in the saved first packet
and emits the boundary trace after successful decode. Rebuild video_check
and run tests/os/video_fixture.py as above. Baseline, main and high each
passed 1169 checks including malformed history, repeated IDR without
headers, dependent output, guest rollback and rejection after reopen.
This is a decode and replay check. It does not certify wall-clock
playback, audio sync, screen parity or an uninterrupted full opening.

## IDRs with partial headers

The old decoder kept the previous group when a later IDR supplied only
SPS or only PPS. The synthetic fixture reproduced this on c618e31. The
current decoder reads the picture parameter set ID from the new slice,
then the sequence ID from that picture parameter set. It fills missing
definitions from the latest matching IDs in the saved group. A dependent
picture can update a definition or announce another ID without activating
it. Only the selected sequence supplies the dimensions for the next IDR.
A leading access unit delimiter stays in front of both sets.

One call contains one picture. The decoder rejects a second delimiter,
mixed IDR and dependent slices, and parameter sets following a slice.
A full IDR can start a new group independently of the prior history.
Only sets in the restarted packet survive that boundary. A later switch
to a discarded pair requires the caller to supply its definitions again.

Run video_fixture.py as above. Each profile decodes 130 pairs of IDR and
dependent pictures without a flush, restores the checkpoint, then repeats
the sequence with 16 queued packets discarded via End and Begin. The IDRs
cycle through neither set, SPS alone and PPS alone. Checks cover packet
order and size, independent NV12 reference pixels, callback counts and
the final guest memory hash. A separate case closes, reopens, decodes a
fresh pair and rewinds across the restart.

Baseline, Main and High each passed 82,513 checks on Windows. These
synthetic results cover one active pair of parameter sets. Full title
playback and renderer output require separate runs.

## Forward mixer counters during a headless opening

Set `S4_AUDIO_TRACE=1` for a diagnostic run with `S4_VIDEO_TRACE=1`.
The headless runner writes one stderr row for each completed forward tick,
including ticks before `--from`. Internal seven-tick replays do not add rows.

```text
AUDIO 123 tv 6 5 pad 6 6
```

The two numbers per device count mixer blocks and blocks containing at
least one nonzero sample. Each block contains 144 stereo pairs at 48 kHz.
The example shows one silent TV block. A zero block count means no mixer
delivery at that tick. These counts cover all mixed sound and cannot prove
movie synchronization or physical playback. Keep traces local and disable
both flags for timing. Compare the frame log with an untraced control
using the same script and restore interval.

The synthetic `tests/driver/fixture.py` check exercises the trace with an
eight-tick restore interval, CPU drawing and a delayed frame log. It checks
that the trace has one row per forward tick and leaves the frame hashes intact.
