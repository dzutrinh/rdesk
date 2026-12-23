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
- **Next task: macOS.** Nothing has been compiled on a Mac yet. Start with the viewer and the
  GUI (portable today) against the Windows host, then write the Mac host. Plan, contracts and
  known gaps: "macOS: plan" below.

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
there (`enable_language(OBJCXX)`, add the `.mm` files, link the frameworks). Define it as the
`rdesk_host` static library (like the Windows branch) and the GUI picks it up automatically.
Dear ImGui is fetched with git at configure time (network needed once).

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
- **Clipboard text** (`clipboard.h`): `start(onChange)` calls back with UTF-8 text (convert
  `\r\n`/`\r` with `toLf()`), `setText()` writes it; both follow the clipboard rules in
  Conventions. The host already wires it up in `host_server.cpp`.
- **Files on the clipboard** (`clipfiles.h`, used by host *and* viewer): `onCopy(paths)` when
  files are copied locally (absolute paths; `ClipTransfer` walks folders), `offer(listId,
  entries)` to make the peer's files pasteable, `open` to pull one. Data moves only on paste
  on Windows; see the macOS plan for how a Mac does it.
- `grab(timeoutMs, out)` must block up to `timeoutMs` and return `NoChange` when nothing new
  arrived; `out` must stay valid until a later `grab()` returns `NewFrame` or `Lost` (the host
  re-encodes the last image a few times while the screen is idle, to sharpen it). ScreenCaptureKit is push-based:
  keep the latest frame under a mutex + condition variable and copy it out in `grab()`.

## macOS: plan

Order: get the portable parts running on the Mac first (they also validate the Windows host
from another machine), then write the host. Build with Apple Clang (Xcode command-line tools).

### 1. Viewer and GUI on the Mac (no new platform code)

- Build `rdesk-viewer` and `rdesk` with the Homebrew packages above; connect to the Windows
  host over the LAN. Neither has ever been compiled on macOS, so expect small fixes.
- Things to check there, all unverified so far:
  - Retina: `matchRenderScaleToWindow()` and the GUI's `io.DisplayFramebufferScale` path;
    mouse mapping (`toRemote`) must land where you click.
  - Remote cursor in control mode: `applyLocalCursor()` sizes the SDL color cursor in window
    coordinates; on Retina it may come out half or double size.
  - Clipboard text both ways (the viewer uses SDL's clipboard, so no Mac code is needed).
  - Drag-and-drop and *Send files...* (`SDL_ShowOpenFileDialog`) to the Windows host.
- Known gaps the Mac build will hit:
  - `src/app/main.cpp` `openFolder()` builds `"file:///" + path`; on macOS the path already
    starts with `/`, so use `"file://" + path` there.
  - **Cmd vs Ctrl**: keys travel as HID usages, so Cmd+C on a Mac viewer arrives on Windows as
    Win+C. Decide (ask the user) whether the viewer should map Cmd↔Ctrl when the two sides
    differ; that needs the host's OS in `Welcome` (protocol bump) or a viewer option.
  - Files on the clipboard are Windows-only (`clipfiles_none.cpp` on macOS): the Mac viewer
    simply won't offer or announce copied files until step 2e.

### 2. The Mac host

a. `src/host/capture_mac.mm` (ScreenCaptureKit, macOS 12.3+): `SCShareableContent`
   (async: wait on a semaphore in `init()`) → main display → `SCContentFilter` +
   `SCStreamConfiguration` (32BGRA, physical pixel size = points × backing scale,
   `minimumFrameInterval`, `showsCursor = NO`, `queueDepth` small) → `SCStream` with an
   `SCStreamOutput` on a serial dispatch queue. Keep the newest frame under a mutex +
   condition variable; `grab()` copies it out (see the `grab()` contract). Skip sample
   buffers whose `SCStreamFrameInfo` status isn't `complete` (idle frames carry no image).
   Cursor (`cursor()`): position from `CGEventGetLocation(CGEventCreate(NULL))` in global
   points, relative to `CGDisplayBounds(CGMainDisplayID())`, normalized 0..65535; shape from
   `[NSCursor currentSystemCursor]`: render its `NSImage` into a BGRA `CGBitmapContext` at the
   display's backing scale (so it matches capture pixels), un-premultiply alpha, scale the
   hotspot too; bump `shapeSerial` only when the image changes (hash the pixels). Poll both
   in `grab()`. If the main display changes size, return `Lost` so the host re-creates it.
b. `src/host/input_mac.mm`: `CGEventPost(kCGHIDEventTap, ...)` with a `CGEventSource`
   (`kCGEventSourceStateHIDSystemState`). Map 0..65535 to `CGDisplayBounds` (points). Track
   held buttons and send `kCGEvent*MouseDragged` while held; set the click count for double
   clicks (`kCGMouseEventClickState`, from timing/position). Wheel: `CGEventCreateScrollWheelEvent`
   in line units (dy/120). Keys: a HID usage → `kVK_*` table (counterpart of `buildKeyTable()`
   in `input_win.cpp`); keep a modifier mask from 0xE0–0xE7 and set it with
   `CGEventSetFlags` on every key event.
c. `src/host/clipboard_mac.mm`: NSPasteboard has no change notification; poll `changeCount`
   every ~250 ms on a background thread, read/write `NSPasteboardTypeString`, remember the
   `changeCount` after our own writes so they don't echo. Same rules as Windows.
d. `src/host/main.cpp`: guard `<windows.h>` / `SetProcessDpiAwarenessContext` with
   `#ifdef _WIN32`. Everything else in `host_server.cpp` is portable.
e. `src/common/clipfiles_mac.mm` (serves the host *and* the Mac viewer): detect copies by
   polling `changeCount` for `NSPasteboardTypeFileURL` items → `onCopy(paths)`. Pasting:
   Finder has no lazy "virtual file" paste (file promises exist only for drag and drop), so
   `offer()` must download first: pull the list with `open` into a per-list temp folder
   (e.g. `~/Library/Caches/rdesk/clip/<listId>/`), then write those file URLs to the
   pasteboard and record its `changeCount` (no echo). Ask the user for a size limit (e.g.
   automatic up to ~200 MB, otherwise skip with a log line) so copying a huge folder on
   Windows doesn't silently download it. Delete the temp folder on disconnect / next list.
   Keep the teardown order: `ClipTransfer::close()` first, so a running download fails fast.
   Also: the host sets the `kFeatureClipFiles` bit from config only; make it also require
   `ClipFiles::create()` to succeed, so a host without support doesn't advertise it.
f. CMake, `if(APPLE)`: `enable_language(OBJCXX)`; `rdesk_host` from `host_server.cpp` +
   the `.mm` files, ARC (`-fobjc-arc`), frameworks ScreenCaptureKit, CoreGraphics, CoreMedia,
   CoreVideo, AppKit, ApplicationServices; swap `clipfiles_none.cpp` for `clipfiles_mac.mm`
   in `rdesk_common` and link AppKit there.
g. Permissions: **Screen Recording** (ScreenCaptureKit) and **Accessibility** (`CGEventPost`)
   in System Settings → Privacy & Security. Check with `CGPreflightScreenCaptureAccess()` /
   `AXIsProcessTrusted()` at start and log a clear message instead of streaming black frames
   or dropping input (`CGRequestScreenCaptureAccess()` shows the prompt once). From Terminal
   the grant goes to the terminal app. For the GUI, build `rdesk` as an app bundle
   (`MACOSX_BUNDLE`, an `Info.plist` with a fixed bundle id) and sign it with a stable
   identity: macOS ties the grant to the code signature, so ad-hoc re-signed rebuilds can
   lose it and must be re-approved.

### 3. Tests

- On the Mac alone: `rdesk-host` + `rdesk-viewer 127.0.0.1 --password x --view-only --stats
  --seconds 10 --save first.jpg` (picture, colors, size, fps); `--codec jpeg` to compare;
  `--pull-dir` for clipboard files once 2e exists.
- Across the LAN, both directions (Windows viewer → Mac host, Mac viewer → Windows host):
  real mouse and keyboard (drags, double clicks, shortcuts, non-US keys), clipboard text
  with Vietnamese and multi-line text, drop/Send files, copy and paste of files, remote
  cursor shapes. Two machines are also the first real test of everything marked "one PC"
  in Status.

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
