# Locate the first differing draw at a sampled tick

Use an isolated matching build with `-DS4_PRIVATE_ATTACHMENT_TRACE=ON`.
The headless Vulkan renderer reads back color images only on the chosen tick.
Windows uses CNG. For this optional build on Linux install the OpenSSL
development headers. Leave this option off in all performance runs.

1. Keep one exact instrumented baseline revision. Use two fresh private
   working directories with the same full-game inputs and GPU settings.
   Set `S4_PRIVATE_ATTACHMENT_FRAME=9097` for the duplicate-base difference
   seen in #235. The sampled 9095 difference was between two variants.
2. Reproduce the continuous #235 route in each folder with `--draw card`,
   `--frames 25421 --from 25420 --draw-from-to 2490-25420 --warm-up 60`,
   the same 29 picture ticks including the target, and the original image,
   time, game and script. Keep the frame log in `frames.txt` and stderr
   in UTF-8 `run.txt`. Do not reuse files or add another guest counter.
   The instrumented executable emits the counters and creates
   `attachments.txt` exclusively. Leave `S4_PRIVATE_ATTACHMENT_EVENT` unset.
3. Run `python -IB tests/gfx/compare_attachments.py --same-base-and-flags LEFT RIGHT`.
   Exit 1 denotes a completed diagnostic with the known holds still present.
   Exit 2 means the pair was incomparable. The strict pacing check is separate.
4. Confirm a specific write with another pair and
   `S4_PRIVATE_ATTACHMENT_EVENT` set to that positive event number on both.
   This reduces extra GPU synchronization. It cannot establish the earliest
   write. Remove both environment variables afterward.

Only share the short summary. The utility pairs TV and GamePad with the
specific copy that supplied each screen. Raw physical bytes include alpha,
prior contents and wide signed formats. A differing intermediate texture
may have no downstream effect. If readback changes the symptom, record that
fact. A difference already present at the first observation requires
investigating earlier frames. No diagnosis here substitutes a picture or
justifies a performance, compatibility or release claim.
