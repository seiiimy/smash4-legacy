# Inspecting GX2 draw requests

Use an x64 Visual Studio developer shell with the existing synthetic driver
fixture described by [aperture.py](aperture.py).

```
python tests/gfx/aperture.py --shader
python tests/gfx/aperture.py --draws
python tests/gfx/aperture.py --output
python tests/gfx/aperture.py --card
python tests/gfx/aperture.py --shaders
python tests/gfx/aperture.py
```

The first command exercises the Latte interpreter. The second calls the
registered GX2 functions with synthetic guest data. It verifies 64 individual
pixels from a triangle strip, the indexed path, scissor, uniform updates and
failure handling. The third checks depth, stencil, blending, culling, clipping,
copies and reused targets against colors worked out by hand. The last runs the
original aperture and scanout checks.
None uses a game, display, audio device or controller.

## Private boot diagnostics

Add `--probe-draws` to an existing private `headless --probe-update-only`
invocation. This option defaults to off. The headless observer sees the forward
steps and skips replay steps, just like the existing GX2 counters. It reports
the first unsupported scan opcode, counts per failure and the formats and
instruction types in up to twelve distinct vertex and pixel program address
pairs. The opcode sets are hexadecimal. A complete census means a bounded linear
scan reached an end instruction. Branches are never followed.

This mode skips full-frame drawing and presentation. When a sampled
non-indexed draw has valid bindings, the probe executes the first vertex. For
untextured programs it also searches at most 4,096 candidate pixels and
evaluates at most one covered fragment. An isolated export is a pixel shader
result before depth tests and blending. It cannot establish that a complete
draw or frame was produced. The probe rejects texture reads so a skipped
copy cannot silently substitute stale image data. The diagnostic writes no
shader code, addresses, uniforms or images.

## Using the bridge in another driver

Install after `driver::start` on the guest thread. The observer must run
synchronously and must leave guest memory untouched.

```cpp
gfx::DrawBridge bridge(on_draw, &counts);
if (!bridge.attach()) return false;
// Run forward steps here. Rebuild state from a known start after a rewind.
bridge.detach();
```

The callback signature is `void(const gfx::DrawPacket&, void*)`. The callback
and `last()` borrow storage until the next draw. A copied packet preserves the
binding values, including uniform registers. References to shader programs,
vertex buffers and images are numeric guest addresses. Read their contents
only during the callback. Do not log raw pointers, uniform values or media.

The previous sink receives each original command once. Other instrumentation
that already owns the sink can call `bridge.submit(words, count)` directly,
as headless does. Use one method. The bridge expands nested big-endian display
lists, capped at eight levels and 4 MiB per top-level call. A malformed packet
sets `stream_error()` and invalidates the stream. Each GX2 context keeps the
state it was left with, as the console does in the context's memory. Cemu and
decaf agree on that. Going back in time also gives back the other contexts.

`gfx::explain(packet.draw.issue)` identifies the first issue for that draw.
The stage and slot narrow down resource failures. `occurrences(issue)`
provides totals. Target and texture bounds are lower bounds for one image.
Sampling must separately check tile layout, pitch, view, mip, layer and sample
count. The fetch records match the runtime's `GX2InitFetchShaderEx` layout.
Descriptor offsets and index formats follow wut's
[shader structures](https://github.com/devkitPro/wut/blob/master/include/gx2/shaders.h),
[buffer structures](https://github.com/devkitPro/wut/blob/master/include/gx2r/buffer.h)
and [enums](https://github.com/devkitPro/wut/blob/master/include/gx2/enum.h).
The opcode census uses the
[Latte instruction fields](https://github.com/decaf-emu/decaf-emu/blob/master/src/libgpu/latte/latte_instructions.h)
and [opcode definitions](https://github.com/decaf-emu/decaf-emu/blob/master/src/libgpu/latte/latte_instructions_def.inl).

A successful clear, copy to screen and swap can supply `presented(1)` for TV
or `presented(4)` for the GamePad. Pixels are tightly packed 0xRRGGBBAA
integers, top row first. Fighter attribution is unavailable. The first
unsupported scan action sets `first_unrendered()` and suppresses stale
pictures. Draw inspection continues independently.

## CPU rendering limits

Outside the diagnostic mode, a bridge can execute supported draws. The raw
`Scanout::submit` method still rejects draws without binding state. A successful
bridge draw increments `rendered()` and records `DrawIssue::Rendered`.
`fragments()` counts completed pixel writes. An unsupported operation
invalidates the stream. Check `render_error()`, `first_unrendered()` and
`stream_error()` before interpreting results.

The CPU path supports fetch, arithmetic, position and parameter exports, point
and bilinear sampling, pixel exports, points, lines and all polygons (`primitives.h`). It uses GPU
byte order for [uniform blocks](https://github.com/aboood40091/rio#uniformblock)
and obeys explicit attribute byte order. There are
[18 hardware sampler slots](https://docs.amd.com/api/khub/documents/_8iTi6Mi8l0HpFCy7MHNEA/content#page=29)
per stage. Varyings follow the
[shader interpolation registers](https://github.com/decaf-emu/decaf-emu/blob/master/src/libgpu/latte/latte_registers_spi.h).
Hardware rounding and full instruction equivalence remain unverified.

After the shader a pixel goes through kill, alpha test, stencil, depth, blending
and the channel mask. Triangles are cut at the depth limits. Up to eight color
targets can be drawn at once.

`scanout.h` keeps the surfaces. A target does not have to be cleared: its first
use reads what memory has. When two surfaces, formats or tile layouts share
memory, pixels go back to bytes in the console's layout, so all of them agree.
Those bytes live in `gpu_memory.h`, never in guest memory. What the game writes
over them counts again, one cache line of 32 bytes at a time. Vertices streamed
out by a shader (how the game bends its characters) go the same way.

Whether the game wrote somewhere is decided by a sum for each page of 4 KiB
(`GuestPages`). A sum holds until the game says that it changed something there. In
case it does not say so, a sixteenth of the page is checked in every frame. A page
that nobody asked about for more than two frames is read as a whole again.

Vertices past the end of their buffer are zero. The chip's register reference
(R6xx 3D registers, `SQ_VTX_CONSTANT_WORD2.CLAMP_X`) says so. A color target that
the pixel program has no color for keeps what it has (`CB_SHADER_MASK`). Polygon
offset follows `PA_SU_POLY_OFFSET`: slopes in sixteenths, constants in steps of the
depth format. The texture instructions follow the R600 instruction set. Points and
lines are as wide as `PA_SU_POINT_SIZE` and `PA_SU_LINE_CNTL` say. A line has one
pixel in each column, or in each row when it is steep. At its ends the diamond exit
rule decides: a pixel belongs to the line that leaves the diamond around its centre,
and the pixel a line ends in is left out. Only the `LAST_PIXEL` bit of
`PA_SC_LINE_CNTL` would keep it, and the console's library sets that register to 0
(same reference, and decaf-emu's list below). `lines.h` has the rule for both paths.
Three things are not known of the console: a line exactly between two pixels, an end
exactly on the border of a diamond, and the ends of wide lines, which here follow
the thin line in their middle, as in Vulkan.

Clears and copies take one mipmap and one slice at a time, wherever it lies.
Compressed pictures, formats that nobody draws into and thick tiles are copied block by
block (`Scanout::copy_blocks`).

`GX2SetDefaultState` sets the values listed in
[decaf-emu](https://github.com/decaf-emu/decaf-emu/blob/master/src/libdecaf/src/cafe/libraries/gx2/gx2_contextstate.cpp).
In a context that nobody has set up, state the game has not set is unknown and the
draw is refused. The state for clearing (`GX2SetSpecialState` 0) is refused while it
is on. Turning it off sets the usual clipping again.

One difference from both references is left as it was: here `GX2SetDefaultState` also
lets go of buffers, textures and shaders. There it does not touch them. A game that
does not bind them again has its draws refused, never drawn wrong.

Shaders can branch, loop, use integers, address registers and the matrices of a
uniform block by index. Textures can have mipmaps, sRGB colors and depth
comparison. They can be flat, cubes, several slices or in three dimensions, with one
row only, and with thick tiles. A slice is chosen by the nearest whole number, within
the view. In three dimensions the filter between slices may differ from the one within
them (`Z_FILTER`). The card can take the nearest slice while it mixes texels, without
mipmaps, and refuses the other combinations by name. A texel outside of a texture with
a border has the border's color in the channels its format has, and 0 and 1 in the
others. That is Vulkan's rule. It has not been checked on the console.

A program can read one texture in several ways: through two samplers, with a comparison
and without, and with `FETCH4`. On the card each way has a binding of its own, up to 18
for a program. Texels by number and sizes take any of them.

Vertex programs can read textures too (`GX2SetVertexTexture`), with every instruction but
the slopes on the screen. They have no neighbours, so a level can only come from the
instruction. The manuals do not say what a plain sample does there: slopes of zero would
give the smallest level, a level of 0 the first one. Both end at the first level the
sampler allows unless something above 0 is added, so that one case is refused. A program
that streams vertices with a texture runs on the processor (`BY HAND`), and the bytes of a
vertex program's textures are always put in memory for that.

Shapes, where the registers alone do not say enough:

- Rectangles by three corners (type 17). The chip works out the fourth. Mesa has given it
  the corners with the right angle first (r600g,
  [2012](https://lists.freedesktop.org/archives/mesa-dev/2012-August/026372.html)) and
  second ([2017](https://lists.freedesktop.org/archives/mesa-dev/2017-August/166608.html)),
  so the missing one is across from whichever corner has the right angle. They have to
  [lie along the screen](https://lists.freedesktop.org/archives/mesa-dev/2014-August/066415.html)
  and are not cut. What they carry goes on evenly from the three corners. Refused: slanted
  ones, corners with different depths or w, depths past the limits, and culling, because
  nothing says whether they have a side. The card gets two triangles from the processor.
- Flat colors. With `PROVOKING_VTX_LAST` at 0 the first vertex counts, "D3D" in the R6xx 3D
  registers. Line i of a loop has the color of vertex i, also the one that closes it, and
  triangle i of a fan that of vertex i + 1
  ([ARB_provoking_vertex](https://skia.googlesource.com/external/github.com/KhronosGroup/OpenGL-Registry/+/master/extensions/ARB/ARB_provoking_vertex.txt),
  the same as [Direct3D 9](https://learn.microsoft.com/en-us/windows/win32/direct3d9/triangle-fans)).
  Neither settles it for quads, and for polygons it is not known of the chip.
- Polygon offset for points, lines and rectangles: only with `POLY_OFFSET_PARA_ENABLE`,
  "Enables polygon offset for non-triangle primitives", and then the front's numbers (same
  registers). Their depth is even, except along a line. Which slope a line would count
  with is not written anywhere, so that is refused.

A depth target can be one slice of several or one side of a cube, with its banks and pipes
turned as for colors.

Not supported, and refused by name: antialiased targets, geometry shaders,
loops counted by a loop constant, subroutines, textures
with several samples or several cubes, a slice chosen by a fraction, adjacency, points
with a size from the vertex program, drawing into thick tiles, dual-source blending and
logic operations. What a game might still ask for, as we judge it without having seen one do it:

| Refused as | Would come from | Likely? |
|---|---|---|
| `unsupported raster state` | A geometry shader: particles or outlines | Possible, and the largest gap |
| `unsupported control flow` | A loop with a constant number of turns that the compiler did not unroll, a subroutine | Possible in blurs and lights |
| `relative ALU write ...` | An array of temporary values that is written by index. Reading one works | Possible, rare |
| `unsupported OP2 n`, `unsupported OP3 n` | Integer division, `lit`, predicates that push | Possible, rare |
| `color target layout or memory` | Drawing into a 3D texture, which GX2 gives thick tiles: a color table | Possible, once a scene |
| `flat color of four corners or more` | Quads with an input that is not interpolated | Rare |
| `points whose size the vertex program gives` | Point sprites | Rare: sprites are mostly quads |
| `a filter between slices unlike the one within them` | A color table with its own filter in depth | Rare |
| `texture overlaps a target being drawn` | Reading what is being drawn, which is not defined | Rare |
| `texture with several samples`, `... several samples and slices` | Antialiasing | Rare |
| `integer texture`, `texture byte order`, `unsupported texture format n` | Data in textures | Rare |
| `color target with several slices`, `depth target with several slices` | A geometry shader that chooses the slice | Only with one |
| `unsupported logic operation`, `unsupported blend equation` | Inverted cursors, two colors for one target | Very rare |
| `a rectangle ...`, `polygon offset by the slope of a line` | See above | Very rare |
| `a level from the screen in a vertex program` | A shader that forgot its level, with a sampler that adds one | Very rare |
| `more textures and samplers together than bindings` | More than 18 pairs in one program | Very rare |

`FETCH4` (instruction 15) gives one channel of the four texels that a filter would mix.
AMD's R700 manual only names it, so the rules come from other places:

- Order: x is the texel right of the first one, y the one below it, z the one across, w
  the first one. This is not the order of Direct3D 10.1 and Vulkan. Mesa changes it that
  way for Evergreen (`tgsi_tex` in `r600_shader.c`; only Cayman has Direct3D's), Wine for
  the older Fetch4 of Direct3D 9, and Cemu for this chip.
- Which four: as for a linear filter, half a texel back, whatever the sampler's filter
  (`AMD_texture_texture4`, Direct3D 10.1 `gather4`). The place keeps eight bits of a
  fraction and is rounded, not cut off: the R600 and R700 do that
  ([bug 25871](https://bugs.freedesktop.org/show_bug.cgi?id=25871)). So the last 1/512
  before a texel belongs to it already. The CPU's linear filter does not round, because
  there the difference is less than 1/512 of a color.
- Always the first level, and no depth comparison (`AMD_texture_texture4`). The edge
  modes, the offsets, the choice of a slice and the way from sRGB to linear are those of
  a sample, as in Direct3D 10.1.
- Channel: the first one stored. Mesa's authors found that Evergreen ignores the
  channel order of the texture here. Cemu uses that order. When the two differ, the draw
  counts as approximate.
- Refused by name: cubes, three dimensions and textures with one row.

On the card the place moves to the point where the four texels meet. There no rounding
can choose others. This holds up to about four million texels from the edge.

Some rules are not proven, so they only count where pictures may be wrong
(`keep_going`, as in `headless --draw`). A vertex input or a vertex buffer that nothing
is bound to is zero, and so is what a uniform block lacks. Index `FFFF` of 16 bits
starts a new strip while the number for that is still `FFFFFFFF`, if there is no vertex
65535. The report counts such draws as `TAKEN AS`.

## Drawing on the graphics card

`vulkan_draw.cpp` does the same work with Vulkan 1.3. `latte_spirv.h` translates
the shaders. `Scanout` still decides which surface is where, and fetches pixels
from the card only when somebody needs their bytes.

The Vulkan path supports up to 16 interpolated parameters and uses
alpha-to-coverage with a single sample. The CPU rasterizer still rejects
alpha-to-mask. Both vertex execution paths recognize indexed uniform fetches
inside a texture clause. Stream exports write all enabled component lanes
even when the spacing between burst entries is one word.

Colors from -1 to 1 (signed RGBA8, RGB10A2 and the others) keep their sign. A
card that cannot draw one of them gets a wider picture that stands in (tests:
`S4_SIGNED=0` and `1` choose the way). Cube
textures work, and so does drawing on one of their sides.

Games draw into the console's fast memory again and again, each time in another
form. The card has a copy of those parts of memory, and `retile_spirv.h` moves
pictures into it and out of it with compute shaders, so nothing comes back.
`GpuMemory::own` notes which pieces of 256 bytes are newest there. Everything else
is filled in just before the card reads it. A form that the shaders do not know goes
through the processor as before: signed formats other than RGB10A2 on a card that
cannot draw them, textures in 16 bits a pixel. `BACK` names them. With `S4_TILES=0` in
the environment all of it is left to the processor, for comparing the two ways with the
same program. Depth with 24 bits becomes the nearest float on a card without D24, and
the way back gives the same 24 bits (worked out in whole numbers, checked for all of
them; `S4_D24=0` makes the tests take this way).

A picture that the next draw covers as a whole is neither fetched nor laid out in
memory. `Scanout::covers` decides that from the corners, the viewport, the scissor and
the program, and says no when in doubt. What lies outside of the drawn part, the edge of
the last tiles, stays in memory until somebody wants it (`Scanout::whole`). On the card
a picture that has to leave waits (`Parked`) until something reads its memory.

A target of 10, 10, 10 and 2 bits with signs is drawn in a wider format where the card
has no such target. The pixel program then rounds to the steps of the real one: an alpha
of 0.6 is 1 on the console. When a target is blended the rounding comes before the next
draw that reads its alpha. Without this the alpha kept fractions that the console never
has, and they added up from frame to frame.

Work goes to the card in batches, at the end of each frame. Three can be under
way at once. Streamed vertices are worked out by a compute shader and stay on
the card (see `GpuMemory::hold`), depth buffers are used as textures directly,
clears and copies happen there too, and a finished screen only comes back when
somebody asks for its pixels. A texture is read again after the game says that
it changed. In between, a sixteenth of it is checked in each frame.

Cards disagree about the ends of lines, and so do versions of one driver. In
Vulkan's Bresenham mode an Intel UHD 630 on Windows also drew the pixel each line
ends in, which the console leaves out. So nothing here goes by the name of a card.
Before the first line of each width the card draws 54 lines whose pixels are known,
in the Bresenham mode and then in its default one, and the first mode without a
wrong pixel is used (`line_mode`). When there is none, as on that Intel, or the card
has no lines of this width, they are drawn pixel by pixel. So are lines with alpha to
mask where the mode would be Bresenham's, since Vulkan does not allow both, and lines
with only one of the two depth limits.

Pixel by pixel means that the processor runs the vertex program of this draw and the
CPU rasterizer says which pixels each line has (`latte::Raster::pixels`): the same code
that draws lines without a card, so nothing depends on how a driver covers them. The
card gets a small triangle for each pixel. It lies around that pixel's centre and holds
no other, with an eighth of a pixel or more to spare, and its corners are whole eighths,
which every card can tell apart. Depth is the same in all of it. Colors and coordinates
are right at the centre and go on to the next pixel as they do along the line, so a
texture gets its level. The pixel program, the tests and the blending are the usual ones
of the card, and no picture comes back. Only vertices that the card itself streamed do,
because the processor needs them then. A line of 1000 pixels with two inputs takes about
150 kB of the batch, and a draw with more than fits is made in several parts.

The report says which way it is once for each width, in a line that begins with
`LINES`: `Bresenham mode`, `default mode` or `pixel by pixel` and why. A game without
lines never gets there. For tests `S4_LINES=bresenham` or `default` names the only mode
that seems right. If the card has it wrong all the same, the report says that this is
only a setting and draws pixel by pixel. With `exact` neither seems right, and with
`none` all lines are refused by name. `--output --card` runs every test of lines with
`exact` as well, and 800 random pictures with lines, points and rectangles between
triangles: depth and its offset, blending, scissor, clipping, alpha test, dropped pixels,
two targets and all three kinds of inputs. Points of a size the card lacks, or higher than
wide, go the same way as those lines, and so does whatever has an offset and no back.

Two things are worked out in the shader because cards disagree about them:
sines, and the upper half of an integer product. An Intel UHD 630 on Windows
gave other results in the programs that used the second.

```
python tests/gfx/aperture.py --card
python tests/gfx/aperture.py --shaders
```

The first repeats every check of `--output` on the card. One step of 255 is
allowed. The second runs random programs through the interpreter and the card
and compares all 32 bits of the registers they leave. The SPIR-V was also
checked with the official validator, `spirv-val`.

Tested on Linux with llvmpipe and on Windows x64 with an Intel UHD 630.
Windows checks include a scripted game from the owner's complete USA
archive, with the renderer before signed colors, cubes, batches and the window.
Those have only been tried on Linux with made-up data. No Cemu comparison has
been established. Every draw still copies its vertices.

To see the game, add `--draw card --pictures 1500,2940` to `headless`, or use
`tools/card_check.py`. There, what cannot be drawn is left out and counted by
name instead of ending the picture.

## Speed and the window

`tests/gfx/speed.cpp` times our side of a made-up frame the size of a match. It
says nothing about the card. On the same Linux machine it went from 692 ms to
under 5 ms with the changes above. Its second part is a chain of ten effects, six of
them in 1920x1080, that share two places in memory. Keeping them on the card took it
from 667 ms to about 1 ms, from 770 ms to 160 ms for the whole frame with llvmpipe,
and to no pixels coming back. Nine of its ten pictures are covered as a whole, so 1.15
pictures a frame go into the card's memory instead of 3.2, and 0.27 come out instead
of 2.9. The real game has not been measured with this yet.

At the end of a run `headless` prints where the time went: `CARD` for each
frame, `BACK` for pixels that had to be fetched and why, `BY HAND` for vertex
streams the card could not do, `TAKEN AS` for draws that needed an unproven rule.
`LEFT OUT` describes the first draw of each kind in numbers: its corners, indices,
buffers and strides. That is part of a private log, not for a public report.

`tools/play.py` plays the game in a window with controllers, keyboard and
sound. `--fast` compiles the game's code with optimization first. `--measure N`
prints frame times without waiting for the clock. The Windows parts have not
been compiled or run yet.

`output.cpp` draws random pictures into memory that they share, in every layout, and
the card has to agree with the processor about every bit. `S4_SEEDS=1000` tries 400
other scenes, and `random_textures` 3,000 other textures instead of 400: any kind,
format, layout, filter and view over random bytes. `random_lines` draws 600 pictures
of separate lines, strips and loops, or 6,000. It keeps a hundredth of a pixel away
from what is not known of the console. `random_uses` reads one texture in four to seven ways at
once, 400 times in a pixel program and 400 in a vertex program. `S4_FILL=0` to `255` puts that byte into all of the card's memory that
nobody has written yet: a picture that depends on the number read something it should
not have. It works in normal runs too. A card that draws signs in half floats loses one of the two codes for
-1, so there the scenes avoid it. `S4_SIGNED=1` includes it.

## Accounts of a run

`headless --draw` accounts for every frame it draws, and `card_check.py` judges it:

- `SCREENS`: which frames gave the TV and the GamePad a new picture, which were
  black, the same as before, or got nothing. `screens.txt` has a line for each.
- `PAUSED` and `PLAYING`: the parts of the match that the inputs make. The first
  match preview had two empty pictures, frames 3230 and 3520. Both are paused.
- `SINCE`: what was left out, and the first frame with it.
- `TIME`, `PACE`: the game, our side, waiting and the card apart from each other,
  and speed and memory every 600 frames. `PRESENT`: only with a window.
- `RESULT`: the card, the counts and the first failure, in one line.

`--before LOG` wants all of another run's log to agree, `--same-as FOLDER` its
pictures too. `--shares-start-with LOG` compares only the frames both have, and
says how many. `tools/run_evidence.py A B --until 3190` does that for two scripts
that part at some frame.

`--with both --sample-only` draws on the card and the CPU at once and names the
first draw in each sample after which their targets differ, with its programs,
state and textures, and which of those were already different (`DIFFER`).

`output.cpp` plays a made-up match of 2,400 frames with a pause of 800, a black
transition and new textures, and a small game that guesses its inputs wrong in 36
ways, goes back seven frames each time and has to end up with the pictures of a
straight run. The real game has not been judged this way yet.

`tools/cemu_parity.py` compares those pictures with screenshots of the same moments in
Cemu, in small, and says which parts of the screen differ and whether ours is brighter.
Its pictures stay in `private/parity`.

## Windows match diagnostics

From a Visual Studio x64 developer shell, with the existing private boot
build and the path to your own archive in WUA, run either command.

```powershell
python tools/card_check.py private/complete "$env:WUA" --frames 3650 --pictures 1500,1900,2760,2940,3000,3050,3100,3160,3230,3435,3520,3649
python tools/card_check.py private/complete "$env:WUA" --timed-match
python tools/card_check.py private/complete "$env:WUA" --with both --sample-only
```

The first draws every frame from boot. The second does the same for 12,101
frames: the same inputs through frame 3649, then it resumes after the second
pause and both players move. With `--rematch` it goes on to frame 14,600: both
leave the results and go from the selection into another match. On the real game
that has been seen to its last frame, in the middle of the second match. The third
compares the card with the CPU, draw by draw, in the default samples.
`--sample-only` draws each requested frame and the two before it. The commands of the
other frames are only looked at (`DrawBridge::learn`), so buffers, shaders and render
state are known, but what they would have drawn is missing: use it to narrow a fault
down. The diagnostic uses 4 MiB host stacks and does not open a window or read input devices.

### Does the second match start?

```powershell
python tools/run_evidence.py private/<an earlier run> --rematch
python tools/card_check.py private/complete "$env:WUA" --rematch-look
```

The first takes seconds and plays nothing: it says whether the pictures that a run
left, even one that was stopped, tell a match from the selection. The second plays
the 14,601 frames of `--timed-match --rematch` and draws 24 of them with the two
before each. `REMATCH` lines compare the pictures after the first match with those
of its selection, stage screen and play, whose frames are known. Another stage does
not matter: only the portraits and damage at the bottom count for a match, and it
has to move in three pictures in a row. It is a hint. Look at the frames it names:
both fighters, and a clock that started again. In the runs so far it started in
13,390, on Orbital Gate Assault, and frame 13,430 shows 1:59.33.

Anything but a moving match fails a run with `--rematch`, with the first frame of
the reason. A match never excuses another failure, and a black sample still fails
the full run. `--rematch-short-untried` is an experiment of 6,521 frames that quits
the first match from its pause with L, R, A and then Plus. Nobody has seen the game
take it, and it proves nothing about the end of a match.

Review the private images. In particular check the selection grid, both
fighters, the platform edges and the camera after unpausing. A matching
frame log covers the simulation and graphics commands, not rendered pixels.
Use `--before` with an earlier log of the same script for comparison.
Do not treat sparse timings as continuous rendering performance.

### Does the second match end?

```powershell
python tools/card_check.py private/complete "$env:WUA" --rematch-result --shares-start-with private/<an earlier run>/frames.txt
python tools/card_check.py private/complete "$env:WUA" --timed-match --rematch --rematch-result --gamepad --fast
python tools/run_evidence.py private/<a run of either> --rematch-result
```

Both play 25,501 frames. The first draws only some pictures and is `DIAGNOSTIC
ONLY`, the second draws every frame. The inputs up to frame 14,600 are byte for byte
those of `--timed-match --rematch`, so the log can be compared with an earlier one.
Nobody has seen the game take the rest yet. What it reckons with:

| Frames | What should be there |
|---|---|
| 14,640-17,940 | Both run at each other, hit and jump, by turns from either side |
| 18,000-20,390 | Player 2 runs off the stage again and again. Each fall costs a point, so a tie is unlikely |
| 20,590 | The time is up: the clock started in 13,390 and nothing pauses it |
| 20,770-21,720 | Player 2 runs off once more. That only matters in a sudden death. If there is none, these are the results |
| 21,790-23,640 | The A presses of the first match (10,940-12,790), 10,850 frames later. Without a tie frame 23,450 looks like 12,600: the selection, ready to fight |
| 23,850-25,420 | More A presses, for results that come late because nobody fell before the bombs of a sudden death |

`REMATCH END` compares the pictures from 20,490 on with the first results (10,850 to
11,800), the selection and a match. It is good only when a match is followed by
results like the first ones and by the selection. Otherwise it names the reason and
the frames to look at, and the run fails: still in a match, standing still, black,
no selection, or something it does not know. Another winner can look different
enough for that. It names a match on screen after 20,790 as sudden death. A picture
after 20,590 may be black, because nobody knows when those screens fade. Frames
13,430 to 20,560 are judged like the first match: no black, nothing that stands still.

### How fast was it?

When every frame was drawn, `times.txt` has the milliseconds of each one, without the
time to save pictures, and `SPEED` lines give the median, 95%, 99%, the longest and
its frame, how many took more than 1/60 of a second and the longest row of those.
Loading, the start of each match and the rest of it have a line each. Such a run waits for no
window, so this is how long the work takes, not how evenly it is shown. A run that
leaves frames out writes no `times.txt` and prints no `SPEED`, except for windows.

`--draw-from-to 2673-3190,5400-6000` plays everything and draws every frame of these
windows and nothing outside. Each window has a `SPEED` line of its own, which also
splits the time into the game, our side and waiting for the card, and says whether the
game's code was optimized (`--fast`). Without that the game's part is far too slow, and
only our side and the waiting say something. The 60 frames before each window
(`--warm-up`) are drawn and neither judged nor timed. `windows.txt` says what was drawn.

What a window can and cannot show: when drawing starts again the renderer looks at all
textures and buffers anew, because the game's notes about changes went by meanwhile.
(`--sample-only` alone does not do that, and may show an old texture for up to 16 drawn
frames.) What the game makes in every frame is there after one frame. What it makes once,
long before the window, is missing in it.

### Checking for accumulated light

An image can be fresh and still have a white stage behind a moving HUD.
The checker prints `REVIEW` for a saved picture when at least half of its
pixels have all three RGB channels at 245 or above. Check the surrounding
frames because an intentional flash can also trigger this warning.

The headless card preview remembers signed RGB10A2 targets in slot zero
after a three-vertex RGB-only blend with the observed lighting settings.
On the first signed reuse after a swap it clears that target to zero to
avoid feeding light back into the next scene. An intervening game clear
or copy cancels the marker. Overlays in the same swap preserve it.

For comparison, `--clear-signed-scene` applies this reset to all stale
signed RGB10A2 targets in slot zero, even without the lighting blend.
Both approaches can remove intentional history. The checker reports
`SCENE CLEARS` and marks affected runs as diagnostic. Inspect the pictures
separately. Strict rendering and CPU comparison retain the original contents.

The rounding described above may be all that was wrong with the light. To find out, play
the same windows with the clears and without them. `--no-scene-clears` is the same as
`S4_SCENE_CLEARS=0` in the environment.

```powershell
python tools/card_check.py private/complete "$env:WUA" --light-check --rematch-result
python tools/card_check.py private/complete "$env:WUA" --light-check --no-scene-clears --same-light-as private/card-check-<the first>
python tools/run_evidence.py private/card-check-<the first> private/card-check-<the second> --light
```

A run of single pictures cannot answer this. The light collects over frames in a row, and
with three of them the target still holds a picture of hundreds of frames ago, so it would
look wrong without the clears for that reason alone. `--light-check` draws all of these:

| Frames | Warm-up from | What is there |
|---|---|---|
| 2,673-3,190 | 2,613, a black screen | The first match appears, its clock starts in 2,903 |
| 5,400-6,000 | 5,340 | The middle of it |
| 13,163-13,763 | 13,103, a black screen | The second match on another stage, its clock starts in 13,390 |

Alone it plays 13,764 frames and draws 1,945. With `--rematch-result` it plays 25,501 and
draws 2,059. Until 13,763 both draw the same frames, so only the clears can tell them apart.
The last of the three commands judges two runs that are already there.

`LIGHT` lines give, for each picture of both, the mean brightness, how much is nearly white
or black, and how far the two are apart. The verdict for each window is one of these:

- It stays: at most 1% of the pixels are more than 8 of 255 apart. Two equal runs were up
  to 8 apart by rounding, so rounding alone never counts against a run.
- It goes white (or black) from a frame on: a fifth of the picture or more, in the run
  without the clears alone, in two samples at least and to the end of the window.
- It gets brighter and brighter: the mean moves away by 4 of 255 or more, and upwards in
  three steps of four. The light feeds back and is not white yet.
- Unclear: anything else, such as the same distance all the time. Then either run may be
  the wrong one. The clears can remove light that belongs there.

Nothing is judged when the second run had clears or the first none, or when the inputs, the
frame hashes up to the end of the shorter run, the windows or the frames drawn are not the
same. It is a hint. Growth too slow to show in ten seconds stays unseen. Look at the
pictures, and if the light stays right the clears should go. Nobody has run this on the
real game yet.
