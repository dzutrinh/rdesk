# rdesk — notes for Claude

A small, cross-platform remote-desktop tool (think TeamViewer, LAN-only for now) in C++20.
`README.md` covers usage, security and roadmap; this file covers what a coding session needs.

## Status (2026-12-23)

- **Done on Windows** (MSYS2 MinGW64, GCC 15.2, CMake 4.2 + Ninja):
  host (`rdesk-host`) and viewer (`rdesk-viewer`), encrypted with SPAKE2 + XChaCha20-Poly1305.
  Tested on one PC: password accept/reject, frame capture/stream, wire traffic is ciphertext.
- **Built on macOS** (macOS 27, M4 Pro, Apple Clang 21): host and viewer. Tested there: login,
  wrong password, version mismatch, a picture of the whole desktop, streaming real ScreenCaptureKit
  frames of a test window at 3024×1964 (30 and 55 fps), and the input code with a recorder in place
  of `CGEventPost`: AppKit understands its typing, shortcuts, multiple clicks, drags and scrolling.
- **Not yet tested:** remote mouse/keyboard control between two machines, in either direction.
- **Not rebuilt on Windows** since the macOS host was added: `main.cpp`, `capture_win.cpp` and
  `input_win.cpp` changed slightly.

## Layout

| Path | Portable? | What |
|---|---|---|
| `src/common/protocol.h` | yes | Message types, `Writer`/`Reader` (little-endian) |
| `src/common/net.*` | yes | TCP sockets, Winsock or BSD via `#ifdef _WIN32` |
| `src/common/jpeg.*` | yes | libjpeg-turbo (tj3 API), BGRA in/out. Temporary codec |
| `src/common/secure.*` | yes | SPAKE2 handshake + `SecureChannel` (libsodium) |
| `src/host/capture.h` | yes | `ScreenCapture` interface: `checkAccess()`, `create()`, `init()`, `grab()` |
| `src/host/capture_win.cpp` | Windows | DXGI Desktop Duplication |
| `src/host/capture_mac.mm` | macOS | ScreenCaptureKit |
| `src/host/input.h` | yes | `rd::input::checkAccess/mouseMove/mouseButton/mouseWheel/key` |
| `src/host/input_win.cpp` | Windows | `SendInput`, HID usage → set-1 scan code table |
| `src/host/input_mac.mm` | macOS | `CGEventPost`, HID usage → `kVK_*` table |
| `src/host/permission_mac.h` | macOS | Name of the app that needs the permissions, for the messages |
| `src/host/main.cpp` | yes | Host loop; the Windows-only bits are behind `#ifdef _WIN32` |
| `src/viewer/main.cpp` | yes | SDL3 window, sends input |

## Build

Windows (MSYS2 MinGW64 shell or with `C:\msys64\mingw64\bin` on PATH):
```sh
cmake -S . -B build -G Ninja && cmake --build build
```

macOS (Apple Clang, not GCC — ScreenCaptureKit needs Clang's blocks/ARC):
```sh
brew install cmake ninja pkg-config sdl3 jpeg-turbo libsodium
cmake -S . -B build -G Ninja && cmake --build build
```

## Contracts every host must keep (the viewer depends on them)

- **Protocol version 2** (`kProtocolVersion`). Don't change message layouts without bumping it
  on both sides. Handshake and record format are documented at the top of `secure.h`.
- **Pixels:** `FrameView` is 32-bit **BGRA**, `pitch` in bytes. ScreenCaptureKit can deliver
  `kCVPixelFormatType_32BGRA` directly.
- **Size:** capture in physical pixels (Retina: e.g. 2880×1800, not 1440×900). The viewer
  adapts to whatever width/height each `Frame` carries.
- **Mouse:** `mouseMove(nx, ny)` gets 0..65535 normalized over the captured display. Map to
  that display's bounds in points (`CGDisplayBounds`) for `CGEventCreateMouseEvent`. Buttons:
  1=left 2=middle 3=right 4/5=X1/X2. Send `kCGEventLeftMouseDragged` (etc.) while a button is
  held, or drags won't work.
- **Wheel:** 120 units per notch, +dy = up, +dx = right. Touchpads send fractions of a notch,
  so carry the remainder. On macOS: line units (dy/120), and Quartz's horizontal axis is
  the other way round (positive = left).
- **Keys:** `key(hidUsage, down)` gets **USB HID usage IDs** (same numbers as `SDL_Scancode`),
  mapped by `buildKeyTable()` in each `input_*` file. Modifiers 0xE0–0xE7:
  Ctrl/Shift/Alt(Option)/GUI(Cmd). On macOS every event must carry the modifier flags, or
  shortcuts like Cmd+C won't register.
- `grab(timeoutMs, out)` must block up to `timeoutMs` and return `NoChange` when nothing new
  arrived. `out` must stay valid until the next `NewFrame`: `main.cpp` still sends it after a
  `NoChange`.

## macOS host: what isn't obvious from the code

- **Permissions** (Screen Recording, Accessibility) belong to the app that starts the host:
  Terminal, or whatever runs the shell. `checkAccess()` reports at startup what is missing and
  for which app. The Terminal panel in the Claude app counts as Claude, not as Terminal.
- **Quartz takes injected events literally.** Click counts, drag events, modifier flags and the
  Caps Lock latch are all worked out in `input_mac.mm`; Windows does that by itself.
- **ScreenCaptureKit can lose a reply for good** when two processes start capturing at the same
  moment (seen on macOS 27 with Apple's API alone). Hence the 3 s limit; `openCapture()` retries.
- **Don't skip frames by their dirty rects:** the first full frame reports an empty one.
- **Testing without the permission:** a process may always capture its own windows, through
  `getCurrentProcessShareableContentWithCompletionHandler:`. To test input safely, link
  `input_mac.mm` with your own `CGEventPost` that records the events.

## Next: tests that need a second machine

1. Rebuild on Windows, then Windows viewer → Mac host and Mac viewer → Windows host over the
   LAN: typing, shortcuts, drags, double clicks, scrolling (1 line per notch on the Mac may turn
   out too slow).
2. On the Mac host while connected: change the resolution, let the display sleep, and stop the
   sharing from the menu bar (the viewer should be disconnected).

## Conventions

- C++20, no exceptions in the hot path; functions report failure with `bool` or `Result`.
- Platform code lives behind the interfaces in `capture.h` / `input.h`; keep `#ifdef`s out of
  shared code where a separate file will do.
- Testing on one machine: always pass `--view-only`, or injected input feeds back into itself.
- `--save file.jpg` on the viewer saves the first frame and exits: use it for automated checks.
- Don't weaken the handshake (e.g. sending the password, skipping confirmation MACs).
