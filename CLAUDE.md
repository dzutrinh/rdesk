# rdesk — notes for Claude

A small, cross-platform remote-desktop tool (think TeamViewer, LAN-only for now) in C++20.
`README.md` covers usage, security and roadmap; this file covers what a coding session needs.

## Status (2026-12-23)

- **Done on Windows** (MSYS2 MinGW64, GCC 15.2, CMake 4.2 + Ninja):
  host (`rdesk-host`) and viewer (`rdesk-viewer`), encrypted with SPAKE2 + XChaCha20-Poly1305,
  video as H.264 through FFmpeg (JPEG fallback), clipboard text sync both ways, file transfer
  viewer → host (drop on window / `--send`), and the `rdesk` GUI app (Dear ImGui v1.92.9 via
  CMake `FetchContent`) that hosts and views in one window.
  Tested on one PC: password accept/reject, wire traffic is ciphertext, H.264 with
  nvenc/qsv/mf/libx264 streams and decodes correctly; clipboard both directions, no echo
  loops (on one PC both ends share a clipboard, so cross-machine sync is still unverified);
  files: 200 MB byte-identical at ~430 MB/s loopback, Unicode names, duplicates, refusals,
  .part cleanup on disconnect, sanitizer unit tests (`build/rdesk-tests`).
  GUI tested on one PC: sharing (connect, live stats, file received, disconnect), viewing
  (connect, view-only, full screen, disconnect, wrong-password error, recent list).
  Remote cursor (protocol 5): position and shape from DXGI, drawn in view-only mode — checked
  on one PC (arrow and I-beam, scaled with the picture). Control mode (local pointer takes
  the remote shape) only smoke-tested: on one PC the viewer's own cursor feeds back.
  Files on the clipboard (protocol 6): copy in Explorer on one side, paste on the other;
  pulled on paste via OLE virtual files. Checked on one PC through real Explorer, both
  directions: folder tree + 63 MB + empty file + Vietnamese names byte-identical, 1.6 GB
  byte-identical, killing the serving side mid-paste → no hang, Explorer drops the partial
  file, our virtual files leave the clipboard. (Shell.Application InvokeVerb("paste") from
  PowerShell does NOT work as a test driver: it reads the descriptor and stops.)
- **Not yet tested:** remote mouse/keyboard control between two machines.
- **Not tested:** the keyframe-request recovery path (decode error → `KeyframeRequest`).
- **Next task: the macOS host** (see below). The viewer should already build on macOS unchanged.
  The host's H.264 path is shared code: on macOS `video.cpp` picks `h264_videotoolbox`.

## Layout

| Path | Portable? | What |
|---|---|---|
| `src/common/protocol.h` | yes | Message types, `Writer`/`Reader` (little-endian) |
| `src/common/net.*` | yes | TCP sockets, Winsock or BSD via `#ifdef _WIN32` |
| `src/common/jpeg.*` | yes | libjpeg-turbo (tj3 API), BGRA in/out. Temporary codec |
| `src/common/secure.*` | yes | SPAKE2 handshake + `SecureChannel` (libsodium) |
| `src/common/video.*` | yes | `H264Encoder` (BGRA in, Annex-B out) / `H264Decoder` (YUV 4:2:0 out), FFmpeg |
| `src/host/capture.h` | yes | `ScreenCapture` interface: `create()`, `init()`, `grab()` |
| `src/host/capture_win.cpp` | Windows | DXGI Desktop Duplication |
| `src/host/input.h` | yes | `rd::input::mouseMove/mouseButton/mouseWheel/key` |
| `src/host/input_win.cpp` | Windows | `SendInput`, HID usage → set-1 scan code table |
| `src/host/clipboard.h` | yes | `Clipboard`: `start(onChange)`, `setText()` |
| `src/host/clipboard_win.cpp` | Windows | Message-only window + `AddClipboardFormatListener` |
| `src/host/file_receiver.*` | yes | Saves dropped files; `sanitizeFileName()` |
| `src/common/paths.h` | yes | UTF-8 ↔ `std::filesystem::path`, `downloadsDir()` |
| `src/viewer/file_sender.*` | yes | Background sender, 1 MiB in-flight window (`kFileWindow`) |
| `src/common/clip_transfer.*` | yes | `ClipTransfer`: announce copied files (`ClipFiles`), serve/consume `Pull*` |
| `src/common/clipfiles.h` | yes | OS clipboard side: `onCopy` (paths copied locally), `offer` (peer's list) |
| `src/common/clipfiles_win.cpp` | Windows | CF_HDROP detection; OLE data object with FileGroupDescriptorW + FileContents IStreams |
| `src/common/clipfiles_none.cpp` | other | Stub: `create()` returns nullptr |
| `src/host/host_server.*` | yes | `HostServer`: accept loop, auth + backoff, stream, input, clipboard, files; status for the GUI |
| `src/host/main.cpp` | **mostly** | `rdesk-host` CLI. Includes `<windows.h>` and calls `SetProcessDpiAwarenessContext` — guard these |
| `src/viewer/viewer_session.*` | yes | `ViewerSession`: connect (blocking, any thread), decode, `update`/`render`/`handleEvent` on the UI thread |
| `src/viewer/main.cpp` | yes | `rdesk-viewer` CLI |
| `src/app/main.cpp` | **mostly** | `rdesk` GUI. Hosting is compiled in when the `rdesk_host` target exists (`RDESK_HAS_HOST`) |

## Build

Windows (MSYS2 MinGW64 shell or with `C:\msys64\mingw64\bin` on PATH):
```sh
cmake -S . -B build -G Ninja && cmake --build build
```

macOS (Apple Clang, not GCC — ScreenCaptureKit needs Clang's blocks/ARC):
```sh
brew install cmake ninja pkg-config sdl3 jpeg-turbo libsodium ffmpeg
cmake -S . -B build -G Ninja && cmake --build build
```
`CMakeLists.txt` currently only prints a message for `APPLE`; the host target must be added
there (enable `OBJCXX`, add the `.mm` files, link the frameworks). Define it as the
`rdesk_host` static library (like the Windows branch) and the GUI picks it up automatically.

## Contracts the macOS host must keep (the Windows side depends on them)

- **Protocol version 6** (`kProtocolVersion`). Don't change message layouts without bumping it
  on both sides. Handshake and record format are documented at the top of `secure.h`.
- **Pixels:** `FrameView` is 32-bit **BGRA**, `pitch` in bytes. ScreenCaptureKit can deliver
  `kCVPixelFormatType_32BGRA` directly.
- **Size:** capture in physical pixels (Retina: e.g. 2880×1800, not 1440×900). The viewer
  adapts to whatever width/height each `Frame` carries.
- **Mouse:** `mouseMove(nx, ny)` gets 0..65535 normalized over the captured display. Map to
  that display's bounds in points (`CGDisplayBounds`) for `CGEventCreateMouseEvent`. Buttons:
  1=left 2=middle 3=right 4/5=X1/X2. Send `kCGEventLeftMouseDragged` (etc.) while a button is
  held, or drags won't work.
- **Wheel:** 120 units per notch, +dy = up, +dx = right. Use
  `CGEventCreateScrollWheelEvent` with line units (dy/120).
- **Keys:** `key(hidUsage, down)` gets **USB HID usage IDs** (same numbers as `SDL_Scancode`).
  Write a HID → macOS virtual keycode (`kVK_*`, Carbon `Events.h`) table, the counterpart of
  `buildKeyTable()` in `input_win.cpp`. Modifiers 0xE0–0xE7: Ctrl/Shift/Alt(Option)/GUI(Cmd).
  Set modifier flags on key events, or shortcuts like Cmd+C won't register.
- **Cursor:** the capture must not include the pointer (`showsCursor = NO`); instead
  `cursor()` returns a `CursorState` that `grab()` keeps current: hotspot position normalized
  0..65535 over the captured image, `visible`, and the shape as straight-alpha BGRA (≤ 256 px,
  `CursorShape`), each with a serial that changes when that part changes. The host sends
  `CursorPos` / `CursorShape` when a serial changes. On macOS: position from
  `CGEventGetLocation(CGEventCreate(NULL))` (points → pixels), shape from
  `NSCursor.currentSystemCursor` (image + hotSpot), polled in `grab()`.
  Unverified on macOS: SDL color-cursor sizing on Retina in the viewer (`applyLocalCursor`).
- `grab(timeoutMs, out)` must block up to `timeoutMs` and return `NoChange` when nothing new
  arrived; `out` must stay valid until a later `grab()` returns `NewFrame` or `Lost` (the host
  re-encodes the last image a few times while the screen is idle, to sharpen it). ScreenCaptureKit is push-based:
  keep the latest frame under a mutex + condition variable and copy it out in `grab()`.

## macOS host: suggested steps

1. `src/host/capture_mac.mm`: `SCShareableContent` → main display → `SCContentFilter` +
   `SCStreamConfiguration` (BGRA, physical size, `minimumFrameInterval`, `showsCursor = NO`
   to match Windows) → `SCStream` with an `SCStreamOutput` delegate.
2. `src/host/input_mac.mm`: `CGEventPost(kCGHIDEventTap, ...)`.
2b. `src/host/clipboard_mac.mm`: NSPasteboard has no change notification, so poll
   `changeCount` (~250 ms) on a background thread; read/write `NSPasteboardTypeString`.
   Keep the Windows rules (see below).
3. `host/main.cpp` and `app/main.cpp`: guard Windows-only bits with `#ifdef _WIN32`
   (`app/main.cpp` already does).
4. CMake: `if(APPLE)` host target with frameworks ScreenCaptureKit, CoreGraphics,
   CoreMedia, CoreVideo, Foundation, ApplicationServices; ARC (`-fobjc-arc`).
5. Permissions: the host needs **Screen Recording** and **Accessibility** (System Settings →
   Privacy & Security). Check with `CGPreflightScreenCaptureAccess()` /
   `AXIsProcessTrusted()` and print a clear message instead of streaming black frames.
   When run from Terminal, the permission is granted to the terminal app.
6. Test: `rdesk-viewer 127.0.0.1 --password x --view-only --save first.jpg` on the Mac, then
   Windows viewer → Mac host and Mac viewer → Windows host over the LAN.

## Conventions

- C++20, no exceptions in the hot path; functions report failure with `bool` or `Result`.
- Platform code lives behind the interfaces in `capture.h` / `input.h`; keep `#ifdef`s out of
  shared code where a separate file will do.
- Testing on one machine: always pass `--view-only` (GUI: tick *View only*), or injected input
  feeds back into itself.
- The GUI draws with ImGui inside SDL: forward events to the session only when ImGui doesn't
  want them (`io.WantCaptureMouse` / `WantCaptureKeyboard`), and destroy the `ViewerSession`
  before the renderer (it owns a texture).
- Automated checks: `rdesk-viewer ... --view-only --stats --seconds 10 --save last.jpg` prints
  fps/bitrate/decode time and saves the last picture. Host `--codec jpeg` / `--encoder NAME`
  switch codecs for comparison.
- Files on the clipboard: copying announces only names/sizes (`ClipFiles`); data moves when
  pasted (`PullOpen` → `PullData`… → `PullEnd`, acked like dropped files). Owners serve only
  entries of the list they announced last; pullers run every path component through
  `sanitizeClipPath()` (tests in `tests/sanitize_test.cpp`). Teardown order matters: call
  `ClipTransfer::close()` before destroying `ClipFiles`, or a paste blocked in `IStream::Read`
  on the clipboard thread deadlocks the join. Needs host `files` + `clipboard` (Welcome
  feature bit `kFeatureClipFiles`). macOS plan: poll NSPasteboard for file URLs; to paste,
  pull into a temp folder first and put file URLs on the pasteboard (Finder has no lazy paste).
- Clipboard rules (both platforms, both ends): wire text is UTF-8 with `\n` line endings
  (`toLf()` in protocol.h); keep a "synced" copy and never send text equal to it (no echo
  loops); never rewrite the clipboard with identical text; wait ~150 ms after a change before
  reading (apps still writing it fail otherwise); don't send what was there before connecting.
- File transfer rules: names from the peer are untrusted, always go through
  `sanitizeFileName()` (and add a test case to `tests/sanitize_test.cpp` for any new rule);
  write to `.part`, rename on completion, delete on failure/disconnect; never overwrite.
  Always build paths with `pathFromUtf8()`: a plain `std::string` path breaks non-ASCII
  names on Windows.
- Colors: the encoder converts BGRA → YUV as BT.709 limited range and the viewer's SDL
  texture is created with `SDL_COLORSPACE_BT709_LIMITED`. Keep both sides in sync.
- Don't weaken the handshake (e.g. sending the password, skipping confirmation MACs).
