# Check Windows decoder setup separately

In an x64 Windows development prompt with the project's compiler on PATH,
build just the standalone checker in a fresh private directory. No title
files, device access, FFmpeg or full player rebuild are needed for this part.

```powershell
$dir = New-Item -ItemType Directory -Path ("private/video-" + [guid]::NewGuid())
$exe = Join-Path $dir.FullName "video_group.exe"
clang++ -std=c++20 -O2 tests/os/video_group.cpp -o "$exe"
if ($LASTEXITCODE) { throw "Decoder checker failed to build" }
& $exe --check-init
```

Success covers decoder creation, H.264 input negotiation, NV12 output
negotiation and stream startup for both modes at 1920 by 1080. It does
not exercise packets, the first displayed picture, menus or combat.

On rejection, report just the stage and eight-digit code. A nonzero
result from a Media Foundation call preserves its HRESULT bits. Zero
means a local layout check failed. Exit 77 means the build lacks this
backend. If setup succeeds, use the same binary for the existing
`tests/os/video_group.py` synthetic and private movie comparisons. The
success receipt's invalid-order rejection is the expected negative test.

The same failure events are available in headless runs with
`S4_VIDEO_TRACE=1`. Those rows use unsigned decimal results in the existing
trace format. A failure before the Windows decoder or during guest parsing
can still return a guest error without a Media Foundation event.
Never post the movie, trace or raw log.
