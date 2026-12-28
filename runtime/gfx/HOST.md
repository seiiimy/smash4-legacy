# What the renderer offers the program with the window

For the Windows player (`runtime/driver/play.cpp`) and any other host. The
renderer (`runtime/gfx/`) owns the Vulkan device, the swapchain, synchronization
and the count of what was shown. The host owns the window, its events, input,
sound, saves and rollback.
Everything here runs in `tests/gfx/output.cpp` with made-up pictures: `in_a_window`,
`presentation`, `going_back`, `accounts`. The Win32 surface itself has never run.

## Start

```cpp
std::string why;
std::unique_ptr<gfx::Card> card(gfx::open_vulkan(why, false, true));   // the last one: for a window
card->window(hinstance, hwnd, width, height);                          // size of the client area, in pixels
gfx::DrawBridge bridge;
bridge.use(card.get());                                                // before the first command
bridge.keep_going();                                                   // leave out what cannot be drawn, and count it
gfx::sink = ...;                                                       // give every command to bridge.submit(words, count)
```

- Vulkan 1.3 with dynamic rendering, BC textures, depth clamp and independent
  blending, and one queue that draws and presents. `open_vulkan` returns null
  and says what is missing.
- One thread for all calls to the card and the bridge. It must be the one that
  runs `driver::step`: textures, vertices and uniforms are read from guest
  memory while the command is submitted. A list of commands kept for later is
  not a picture any more once the game went on.

## Programs compiled before

The first use of a program makes the driver compile it, and that frame is late. To keep
what was compiled for the next start:

```cpp
card->use_compiled(bytes.data(), bytes.size());        // before the first draw. False: not from this card and driver
std::vector<uint8_t> bytes = card->compiled();         // at the end, before the card goes
```

- The file is made from the game's programs. Keep it beside the saves or in
  `private/`, never in the repository. `*.pipelines` is ignored by git.
- Write it under another name and rename it, so that a crash leaves the old one.
- `headless --draw card` does all this with `S4_PIPELINES=file`. The line
  `COMPILED` says how long the driver took, how long for one at most, and how
  many were known from before.

## Each frame

```cpp
driver::step(pads);                                    // the commands reach bridge.submit
if (uint64_t id = bridge.scan().on_card(1))            // 1: TV, 4: GamePad
  if (!card->present(id, driver::pictures())) fail(card->fault());
```

- The number counts the game's pictures and must grow by one for each. That is
  how skipped ones are found. The same number again shows the picture again and
  is counted apart. A smaller one is refused and counted.
- `present(id)` without a number counts by itself, as `play.cpp` does today. Then
  `skipped` only knows the pictures that were lost, not those never handed over.
- `present` waits for a free place only when the window has none, at most one
  second. It never stops the card, except when the window has another size.
- True with nothing shown is normal: minimized, no place in time, or the window
  changed under it. False means that the window or the card is gone.
- `on_card` stays valid until the next `SWAP` command. Without a new picture in
  a frame there is nothing to present: the window keeps the last one.
- The swapchain is mailbox if there is one, else FIFO. Pace the game by its own
  clock of 1001/60000 s, not by `present`.

## The window changes

- Size: `card->resize(width, height)`, from the same thread. Zero for either
  means hidden. The next `present` after a new size works.
- The window goes away: `card->close_window()` before `DestroyWindow`. Then
  `card->window(...)` can take another one. Surfaces and textures stay.
- End: the bridge first, then the card, then the window.

## What was shown

`card->presents()` counts by outcome: shown, again, older, hidden, no room, out
of date, failed. Only what the window took is shown. It also has the time
between pictures (p50, p95, p99, max), ticks without a new one, the most late
ones in a row, and the time spent waiting for a place and handing over.
`card->spent()` has the seconds spent waiting for the card, and
`card->card_times()` the card's own milliseconds for each frame.

## Going back in time

```cpp
auto moment = bridge.moment();                         // with driver::capture(), at the start of a frame
...
driver::restore(n);
bridge.back_to(moment_of_n, changed, count);           // where guest memory changed. Without the list: everywhere
gfx::sink = follow;                                    // bridge.follow(words, count) for frames nobody sees
driver::step(...);                                     // six times
gfx::sink = submit;                                    // the one that is shown
driver::step(...);
```

- Call `moment` right before `driver::capture()`, with nothing of the game in between, and
  once for each capture, as `host/graphics_restore.h` does. A capture takes away the marks of the pages that the game
  wrote, and `moment` notes them first. Without it the pictures are the same, but textures
  are read in part again in every frame.
- `follow` keeps what the commands set, reads what they say about memory and
  bends the characters. It draws nothing else. Leaving those commands out gives
  wrong pictures: the test does that too, and sees them.
- Present only what `submit` drew after going back. A frame drawn early for a
  high refresh rate is the same case: take a moment, draw and present it, go
  back. It has no number of its own yet: agree on one before using it.
- **Look at `bridge.scan().carried()` after the frame that is shown.** If it
  grew, that frame used a picture that only the frames taken back had drawn, for
  example because a pause begins among the ones played again and the last scene
  before it was never drawn. Go back once more, to one frame before the first
  wrong one, and give everything to `submit`. This needs one more capture than
  the longest correction. In the test it happens only around pauses, and with it
  all pictures equal a run without wrong guesses.
- A scene that already lasted over several frames, like the one behind a pause,
  is kept before something else is drawn over it, and put back. Depth buffers
  and signed colors with a stand-in are not: `carried()` tells.
- In a made-up scene of 137 draws, on one Linux machine: 5 ms for six frames
  that are followed, with the game's own calls, and 3 ms more in the next one.

## Wanted from the host

1. Frame numbers of confirmed pictures, in order, and which are guesses.
2. `changed` for `back_to`: the pages that `state::load` put back. Today it is
   everything, so every texture is looked at again.
3. When the player pauses, loses focus or closes, so that late pictures are not
   counted as slow drawing.
