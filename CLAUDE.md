# rdesk — notes for Claude

A small, cross-platform remote-desktop tool (think TeamViewer, LAN-only for now) in C++20.
`README.md` covers usage, security and roadmap; this file covers what a coding session needs.
**On the Windows PC, start with "Windows: catch up with the Mac".**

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
- **Done on macOS** (macOS 27, M4 Pro, Apple Clang 21): host, viewer and GUI with the same
  features. Tested on one Mac: login, wrong password, version mismatch, a picture of the whole
  desktop (before H.264 was merged), a test window at 3024×1964 and 30 fps through
  `h264_videotoolbox` and JPEG, clipboard both ways without echo (on a private pasteboard),
  files (200 MB byte-identical, bad names, refusals, .part cleanup), and the input code with a
  recorder in place of `CGEventPost`: AppKit understands its typing, shortcuts, clicks, drags
  and scrolling. GUI, driven by a script: missing permissions, sharing (also minimized), Copy
  buttons, stopping with a viewer connected, viewing, view-only, a dropped file. Remote cursor,
  with a pointer the test controls: shape, position, hidden, on another display; the viewer draws
  it to within half a pixel, and its own pointer takes the remote shape. Cmd and Ctrl trade
  places between a Mac and a PC: checked with real key events in all four combinations, but
  with the PC side played by the same program on the Mac.
  Files on the clipboard, Mac to Mac on private pasteboards: both directions byte-identical
  (folders, accents, empty files, 5000 files), the buttons for large ones in viewer and host,
  something else copied meanwhile, a new list or a lost connection during a download, unreadable
  files, a full disk, lists that lie about names and sizes, ThreadSanitizer.
  The GUI is an app bundle, `rdesk.app`, with permissions of its own. Checked: its signature, what
  a rebuild signs again, and that an app like it, started with `open`, counts as itself to macOS.
  New main window and the list of computers on the network, on one Mac with a pretended network:
  found, restarted, gone, two adapters, in use, other version, no network, blocked by macOS,
  thousands of false answers, picked with the mouse, typed by name, this computer left out,
  narrow window, ThreadSanitizer.
  While someone is connected, the window hides behind an icon in the menu bar. Checked with a script
  that picks from its menu: connecting and leaving, several viewers in a row, wrong password; the
  window opened, closed, minimized before and during; a window that shows, or is just connecting
  to, another computer; copied files; opening the app a second time; Dock, memory,
  ThreadSanitizer. Only simulated: rdesk having the focus when somebody connects, and full screen.
- **Not yet tested:** anything between two real computers, so neither the list on a real network
  nor remote mouse/keyboard control, in either direction. A paste in the real Finder: the tests
  copied the files the way Finder does, but not with it. Signing `rdesk.app` with a certificate.
- **Not tested:** the viewer's half of keyframe recovery (decode error → `KeyframeRequest`). The
  Mac host answers a request, and a new decoder can start from that picture.
- **Windows caught up (2026-12-24):** builds clean with GCC 15.2, tests pass. Checked on the PC:
  `--find` lists the PC by name and address, connecting by name, the new window at 150 %
  (sharp, both panels, icon in the title bar), hiding while a viewer is connected (window and
  taskbar button go, the tray icon is registered, the window comes back when the viewer leaves),
  and `cmake --install build --prefix dist` starts with only `C:\Windows\System32` on PATH.
  Windows viewer → Mac host over the LAN: 3024×1964 H.264 at ~25 fps, control works, but
  scrolling on the Mac is too slow (1 line per notch).

## Windows: catch up with the Mac

The Mac got a new main window with a list of the computers on the network, an app that starts with a
double click, an icon, and it hides while someone is connected. Nearly all of it is shared code, but
none of it was ever compiled on Windows. In this order:

1. **Build.** Pull `main`, run both commands under Build (there are new source files), then
   `build/rdesk-tests`. Windows code nobody has compiled yet, all in `src/common/net.cpp`:
   `localNets()` (`WSAIoctl`, `SIO_GET_INTERFACE_LIST`), `hostName()` (`GetComputerNameExW`),
   `Socket::openUdp()`, `sendTo()`, `recvFrom()`. The Mac could only check its types against the
   declarations in MinGW's headers. Older changes that weren't built either: the `*_win.cpp` files
   of capture and input (slightly), `clipfiles.h`, `clip_transfer.*`, one line in
   `clipfiles_win.cpp`, swapping Cmd and Ctrl in `viewer_session.cpp`. New for Windows only:
   `src/app/rdesk.rc` (compiled by windres, which looks for `icon/rdesk.ico` next to it) and
   `tray_icon_sdl.cpp` (needs SDL 3.2; compiled and tested on the Mac).
2. **Let the PC be found.** A host now also listens on **UDP** 47800, whatever its TCP port is. The
   question Windows Firewall asks covers TCP and UDP; a rule made by hand for TCP only doesn't:
   then others can connect, but don't see the PC. Private networks only. To check on the PC alone:
   run `rdesk-host --view-only`, and `rdesk-viewer --find` in a second window. It should print the
   PC's own name and address; if not, it says why, and step 1's functions are the first suspects.
3. **Look at the window** at 100, 125 and 150 % scaling (150 % checked), wide and at its smallest: `home.cpp` (the
   two panels), `ui.cpp` (colors, Segoe UI, rows of the list), the toolbar in `src/app/main.cpp`. It
   was only ever seen on a Retina Mac at scale 1. Fix problems there, so that both systems
   keep the same window; no `#ifdef` for looks, except for the font.
4. **Look at the icon** in Explorer, the taskbar, the title bar and the system tray, at the same
   scalings (title bar at 150 % checked; the tray icon sits under *^* and wasn't seen yet). `rdesk.ico` has every size from 16 to 256 px, but for the tray SDL calls `LoadIcon`,
   which takes 32 px, and Windows shrinks that. If it is blurred, give `SDL_CreateTray` a picture of
   the right size. To change the icon, edit the drawings and run `make_icons.swift` on the Mac.
5. **Hide while someone is connected** (hiding and coming back checked; not yet: *Open rdesk*,
   minimized/maximized cases, focus, quitting). `tray.cpp` does it on both systems, so fix problems there.
   Connect with `rdesk-viewer 127.0.0.1 --view-only` and check: the window also leaves the taskbar;
   when the viewer stops, it comes back without taking the keyboard, and minimized if it was. *Open
   rdesk* brings it to the front, even after minimizing it. Closing and minimizing hide it again.
   Quitting removes the icon. A maximized window may take the keyboard when it comes back, because SDL
   maximizes it again with `SW_MAXIMIZE`.
6. **Done: a folder that starts with a double click:** `cmake --install build --prefix dist`
   (`install(... RUNTIME_DEPENDENCIES)` in `CMakeLists.txt`, searching `mingw64/bin`, Windows' own
   DLLs left out). Checked with only `C:\Windows\System32` on PATH. The firewall asks again for
   programs in `dist`, because its rules belong to the program's path.
7. **Don't port** what exists only because of macOS: the bundle (`Info.plist.in`,
   `RDESK_SIGN_IDENTITY`), the permissions (`permission_mac.h`), `HostFinder::State::Blocked` and
   the retries in `Socket::connectTo()` (never used on Windows), the Download button for copied
   files (Explorer pulls them when pasting), and every `*_mac.mm`.
8. **Test with the Mac,** both ways: each one appears in the other's list, with the right name, a few
   seconds after *Start sharing*, becomes *In use* while somebody is connected, and disappears
   about 15 s after *Stop sharing*. A click and the password connect; so does typing the name.
   With Hyper-V, WSL or a VPN on the PC, it must still show the address the Mac can reach. If the Mac
   doesn't see the PC, suspect the PC's firewall (UDP); if the PC doesn't see the Mac, the Mac's Local
   Network permission. Then do the older tests under "macOS: what is left".
9. **Afterwards** update Status, and remove what is done from this section.

## Layout

| Path | Portable? | What |
|---|---|---|
| `src/common/protocol.h` | yes | Message types, `Writer`/`Reader` (little-endian) |
| `src/common/net.*` | yes | TCP and UDP sockets, this computer's name and networks; Winsock or BSD via `#ifdef _WIN32` |
| `src/common/discovery.*` | yes | `HostAnnouncer` (host: answers questions), `HostFinder` (viewer: keeps the list) |
| `src/common/jpeg.*` | yes | libjpeg-turbo (tj3 API), BGRA in/out. Temporary codec |
| `src/common/secure.*` | yes | SPAKE2 handshake + `SecureChannel` (libsodium) |
| `src/common/video.*` | yes | `H264Encoder` (BGRA in, Annex-B out) / `H264Decoder` (YUV 4:2:0 out), FFmpeg |
| `src/host/capture.h` | yes | `ScreenCapture` interface: `checkAccess()`, `create()`, `init()`, `grab()` |
| `src/host/capture_win.cpp` | Windows | DXGI Desktop Duplication |
| `src/host/capture_mac.mm` | macOS | ScreenCaptureKit |
| `src/host/input.h` | yes | `rd::input::checkAccess/mouseMove/mouseButton/mouseWheel/key` |
| `src/host/input_win.cpp` | Windows | `SendInput`, HID usage → set-1 scan code table |
| `src/host/input_mac.mm` | macOS | `CGEventPost`, HID usage → `kVK_*` table |
| `src/host/permission_mac.h` | macOS | Name of the app that needs the permissions, for the messages |
| `src/host/clipboard.h` | yes | `Clipboard`: `start(onChange)`, `setText()` |
| `src/host/clipboard_win.cpp` | Windows | Message-only window + `AddClipboardFormatListener` |
| `src/host/clipboard_mac.mm` | macOS | Timer polling `NSPasteboard.changeCount` |
| `src/common/pasteboard_mac.h` | macOS | `pasteboardQueue()`: where everything that touches `NSPasteboard` runs |
| `src/host/file_receiver.*` | yes | Saves dropped files; `sanitizeFileName()` |
| `src/common/utf8.h` | yes | `validUtf8()`, `cutUtf8()` for text from the other computer |
| `src/common/paths.h` | yes | UTF-8 ↔ `std::filesystem::path`, `downloadsDir()` |
| `src/common/paths_mac.mm` | macOS | `pathToUtf8()` with composed accents (NFC): macOS often stores them split |
| `src/viewer/file_sender.*` | yes | Background sender, 1 MiB in-flight window (`kFileWindow`) |
| `src/common/clip_transfer.*` | yes | `ClipTransfer`: announce copied files (`ClipFiles`), serve/consume `Pull*` |
| `src/common/clipfiles.h` | yes | OS clipboard side: `onCopy` (paths copied locally), `offer` (peer's list), `Download` (where files must come first) |
| `src/common/clipfiles_win.cpp` | Windows | CF_HDROP detection; OLE data object with FileGroupDescriptorW + FileContents IStreams |
| `src/common/clipfiles_mac.mm` | macOS | Polls for file URLs; downloads the peer's files, then puts them on the pasteboard |
| `src/common/clipfiles_none.cpp` | other | Stub: `create()` returns nullptr |
| `src/host/host_server.*` | yes | `HostServer`: accept loop, auth + backoff, stream, input, clipboard, files; status for the GUI |
| `src/host/main.cpp` | yes | `rdesk-host` CLI; the Windows-only bits are behind `#ifdef _WIN32` |
| `src/viewer/viewer_session.*` | yes | `ViewerSession`: connect (blocking, any thread), decode, `update`/`render`/`handleEvent` on the UI thread |
| `src/viewer/menu_keys.h` | yes | `keepCmdKeysFromMenu()`: Cmd+Q, Cmd+W... go to the host, not to the viewer's own menu |
| `src/viewer/menu_keys_mac.mm` | macOS | `NSEvent` monitor that drops them after SDL has seen them |
| `src/viewer/menu_keys_none.cpp` | other | Does nothing: SDL adds a menu only on macOS |
| `src/viewer/main.cpp` | yes | `rdesk-viewer` CLI |
| `src/app/main.cpp` | yes | `rdesk` GUI: window, main loop, remote view with its toolbar |
| `src/app/home.*` | yes | `Home`, the main window: sharing, the list, connecting. Hosting is compiled in when the `rdesk_host` target exists (`RDESK_HAS_HOST`) |
| `src/app/ui.*` | yes | The look: colors, font, cards, list rows, the box for copied files |
| `src/app/settings.*` | yes | `settings.ini`, `ActivityLog` |
| `src/app/tray.*` | yes | `Tray`: hides the window behind an icon while someone is connected; its menu |
| `src/app/tray_icon.h` | yes | `TrayIcon` interface: an icon with a menu |
| `src/app/tray_icon_mac.mm` | macOS | `NSStatusItem`; shows and hides the Dock icon |
| `src/app/tray_icon_sdl.cpp` | other | `SDL_Tray`. Works on a Mac too, which is good for tests |
| `src/app/icon/` | yes | `rdesk.svg`, `rdesk-small.svg` (up to 40 px, Windows); `make_icons.swift` turns them into `rdesk.icns` and `rdesk.ico` |
| `src/app/rdesk.rc` | Windows | Puts the icon into `rdesk.exe` |
| `src/app/Info.plist.in` | macOS | Bundle id, icon, and the reasons macOS shows when it asks for a permission |

## Build

Windows (MSYS2 MinGW64 shell or with `C:\msys64\mingw64\bin` on PATH):
```sh
cmake -S . -B build -G Ninja && cmake --build build
```

macOS (Apple Clang, not GCC — ScreenCaptureKit needs Clang's blocks/ARC):
```sh
brew install cmake ninja pkg-config sdl3 jpeg-turbo libsodium ffmpeg
cmake -S . -B build -G Ninja && cmake --build build
open build/rdesk.app
```
Dear ImGui is fetched with git at configure time (network needed once).

## Contracts every host must keep (the viewer depends on them)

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
- **Wheel:** 120 units per notch, +dy = up, +dx = right. Touchpads send fractions of a notch,
  so carry the remainder. On macOS: line units (dy/120), and Quartz's horizontal axis is
  the other way round (positive = left).
- **Keys:** `key(hidUsage, down)` gets **USB HID usage IDs** (same numbers as `SDL_Scancode`),
  mapped by `buildKeyTable()` in each `input_*` file. Modifiers 0xE0–0xE7:
  Ctrl/Shift/Alt(Option)/GUI(Cmd). On macOS every event must carry the modifier flags, or
  shortcuts like Cmd+C won't register. A Mac host sets `kFeatureCmdKey` in `Welcome`
  (`input::shortcutsUseCmd()`); the viewer then swaps Cmd and Ctrl if it isn't a Mac itself, and
  also in the opposite case. The host never swaps.
- **Cursor:** the capture must not include the pointer; instead `cursor()` returns a
  `CursorState` that `grab()` keeps current: hotspot position normalized 0..65535 over the
  captured image, `visible`, and the shape as straight-alpha BGRA (≤ 256 px, `CursorShape`) in
  captured pixels (Retina: 2 per point), each with a serial that changes when that part changes.
  The host sends `CursorPos` / `CursorShape` when a serial changes.
- **Being found** (`discovery.h`, messages in `protocol.h`): a host answers questions on UDP port
  47800 even if it shares on another port, because viewers ask only there. These messages don't
  depend on `kProtocolVersion`, so that different versions still see each other and can say so:
  only ever add fields at the end. No answer may be longer than a question, and shorter questions
  are ignored, or a host could be used to multiply traffic. Names from the network are untrusted
  (`cleanName()`).
- **Clipboard text** (`clipboard.h`): `start(onChange)` calls back with UTF-8 text (convert
  `\r\n`/`\r` with `toLf()`), `setText()` writes it; both follow the clipboard rules in
  Conventions. The host already wires it up in `host_server.cpp`.
- **Files on the clipboard** (`clipfiles.h`, used by host *and* viewer): `onCopy(paths)` when
  files are copied locally (absolute paths; `ClipTransfer` walks folders), `offer(listId,
  entries)` to make the peer's files pasteable, `open` to pull one. On Windows data moves only
  on paste. A Mac downloads first and reports through `download()`; the GUI shows that and calls
  `startDownload()` / `cancelDownload()`.
- `grab(timeoutMs, out)` must block up to `timeoutMs` and return `NoChange` when nothing new
  arrived; `out` must stay valid until a later `grab()` returns `NewFrame` or `Lost` (the host
  re-encodes the last image a few times while the screen is idle, to sharpen it).

## macOS host: what isn't obvious from the code

- **Permissions** (Screen Recording, Accessibility, Local Network) belong to `rdesk.app` itself, but
  for `rdesk-host` to the app that starts it: Terminal, or whatever runs the shell. `checkAccess()`
  reports at startup what is missing and for which app. The Terminal panel in the Claude app counts
  as Claude, not as Terminal. Only the user can grant them.
- **Every build of `rdesk.app` is a new app to macOS:** signed without a certificate, it is
  recognized by the hash of its code, so it must be approved again. The old entry stays switched on
  in System Settings, hence the extra line in `permissionSteps()`. A certificate avoids that
  (`RDESK_SIGN_IDENTITY`, how-to in the README); creating one is up to the user. Never change the
  bundle id. Don't sign with a requirement that names only the id: any program could then claim it
  and use the permissions.
- **The bundle must not change after signing.** The build signs last, and deletes the app if that
  fails: Ninja would take a half-signed one for finished.
- **Local Network** (macOS 15 or later, Apple's technote TN3179): connecting to an address on the
  network, `.local` names, and sending or receiving broadcasts need it; accepting connections
  doesn't. Until the user answers, and after a no, sockets fail with `EHOSTUNREACH`. So
  `Socket::connectTo()` tries again for 15 s, and the list says what is wrong (`State::Blocked`).
  Programs started from Terminal are exempt; from Claude's shell, macOS would ask for Claude.
- **Downloads folder:** macOS may ask before that app can open it, and the host then waits for
  the answer. `openFilesFolder()` triggers this when sharing starts, on the accept thread: the
  input thread would block the very mouse and keyboard needed to answer, the main thread the
  GUI. (The prompt itself hasn't come up in a test.)
- **Quartz takes injected events literally.** Click counts, drag events, modifier flags and the
  Caps Lock latch are all worked out in `input_mac.mm`; Windows does that by itself.
- **ScreenCaptureKit can lose a reply for good** when two processes start capturing at the same
  moment (seen on macOS 27 with Apple's API alone). Hence the 3 s limit; `openCapture()` retries.
- **Don't skip frames by their dirty rects:** the first full frame reports an empty one.
- **`h264_videotoolbox` needs `AV_CODEC_FLAG_LOW_DELAY`.** Without it FFmpeg returns each picture
  only with the next `encode()`. With it `encode()` waits for the hardware, about 18 ms at
  3024×1964, so `--fps 60` reaches 47 fps. A single change shows after ~45 ms (without: ~65 ms).
- **`NSPasteboard` crashes when two threads use it at once** (macOS 27.2). So everything that
  touches it runs on `pasteboardQueue()`: the main queue in the GUI, where SDL uses it too. Never
  wait for that queue: the GUI's main thread waits for the session to end in `HostServer::stop()`.
- **Pasting files:** Finder has no lazy paste (file promises are for drag and drop only), so
  `clipfiles_mac.mm` downloads into `$TMPDIR/rdesk-clip/XXXXXX` first: up to `pasteLimit` (200 MB)
  by itself, more after a click (`Waiting`), because copying a huge folder on a PC mustn't fill the
  Mac's disk unasked. It never replaces something newer on the pasteboard, seen by the
  `changeCount` from when the download was wanted: then the files are dropped, or, if the user had
  asked for them, `Held`. A download is complete or it fails; there are no partial folders.
- **Received files carry a marker type** on the pasteboard (`rdesk.received-files`, the value is
  their folder). No rdesk announces those, or two sessions on one Mac would send them back and forth.
- **Downloaded files outlive the session**, so they can still be pasted. The next session or
  download removes folders that left the pasteboard more than an hour ago (a paste to a slow disk
  may still be reading); macOS removes the rest after three days.
- **Pointer:** `grab()` polls it, the position 60 times a second and the shape 20 times.
  `NSCursor.currentSystemCursor` works on any thread and without a permission, but Apple says it
  will return nil one day: then the video includes the pointer (`showsCursor`) and no shape is
  sent. `CGCursorIsVisible` is deprecated since 10.9, yet still right on macOS 27.2. A pointer on
  a display that isn't shared counts as hidden.
- **Viewer on Retina:** SDL takes a cursor's size in points, so `applyLocalCursor()` adds a second
  version with all the pixels. Without it macOS enlarges the small one and it looks blurry.
- **Clipboard:** files copied in Finder also offer their names as text; host and viewer skip that
  (`ClipFiles::textIsFileNames()`). Newer macOS versions can ask the user before a program reads the clipboard
  (`NSPasteboard.accessBehavior`); on the test Mac it is "always allow".
- **Menu bar icon:** `SDL_CreateTray` would take the keyboard focus on a Mac, and its icon doesn't
  follow the color of the menu bar; hence our own. The app leaves the Dock while its window is
  hidden (`setActivationPolicy`). Taken away within a second after it appeared, a Dock icon can stay
  for good (known from Electron), so `setBackground()` waits.
- **Showing a window without taking the focus:** `SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN` does it, but
  `SDL_RestoreWindow` on a minimized window takes the focus in any case.
- **AppKit calls from the main loop need an `@autoreleasepool`.** SDL has one only around its own
  code; without it, everything AppKit returns stays in memory.
- **`rdesk.icns` has no 16 and 32 px pictures** on purpose: macOS 27 puts those on a gray tile, but
  shrinks the larger ones well.
- **Testing the GUI without taking the focus:** `SDL_MAC_BACKGROUND_APP=1`,
  `SDL_WINDOW_ACTIVATE_WHEN_SHOWN=0`, and replace `-[NSApplication activateIgnoringOtherApps:]`. Menu
  items can be picked with `sendAction:to:from:`.
- **Testing without the permission:** a process may always capture its own windows, through
  `getCurrentProcessShareableContentWithCompletionHandler:`. To test input safely, link
  `input_mac.mm` with your own `CGEventPost` that records the events. For the clipboard, redirect
  `+[NSPasteboard generalPasteboard]` to a named pasteboard, in the finished programs with a
  library in `DYLD_INSERT_LIBRARIES`. `SDL_VIDEO_DRIVER=dummy` runs the viewer without a window, but
  copied files still go through the real clipboard unless you do that or pass `--no-clipboard`.
  `NSTemporaryDirectory()` ignores `TMPDIR`; interpose it too. Pass `--files-dir`. Run such captures
  one at a time: of two that start together, macOS refuses both ("declined TCCs", -3801).
- **Testing the list on one Mac:** link a library ahead of the system's that has its own `bind`,
  `sendto`, `recvfrom` and `connect`, and sends everything to 127.0.0.1. Other computers can then be
  a script that answers. Without it, a test asks the real network, answers real questions as this
  Mac, and makes macOS ask for the Local Network permission.
- **Testing keys in the viewer** without taking the user's focus: send SDL's window an
  `NSWindowDidBecomeKeyNotification` (without the focus SDL drops key-downs), then post real
  `NSEvent`s with `[NSApp postEvent:atStart:]`. ImGui then reads the real pointer position, so
  override `SDL_GetGlobalMouseState` too.

## macOS: what is left

The first plan (viewer and GUI, the host, files on the clipboard, the app bundle) is done. Open:

1. **Libraries in the app bundle:** it uses Homebrew's, so it runs only on Macs that have them; for
   others they must be copied into the bundle and signed with it.
2. **Tests between two machines,** in both directions, after a rebuild on Windows: real mouse and
   keyboard (drags, double clicks, shortcuts with Cmd and Ctrl swapped and not, non-US keys;
   scrolling 1 line per notch on the Mac may turn out too slow), clipboard with Vietnamese and
   multi-line text, files copied and pasted between Explorer and Finder (small, large, folders),
   dropped files and *Send files...*, remote cursor shapes. They are also the
   first real test of everything marked "one PC" in Status.
3. **On the Mac host while connected:** change the resolution, let the display sleep, and stop
   the sharing from the menu bar (the viewer should be disconnected).
4. **Cancel while connecting** (both systems): `Socket::connectTo()` blocks until the system gives up,
   which takes over a minute if the other computer is off, and quitting `rdesk` waits for it.

## Conventions

- C++20, no exceptions in the hot path; functions report failure with `bool` or `Result`.
- Platform code lives behind the interfaces in `capture.h` / `input.h`; keep `#ifdef`s out of
  shared code where a separate file will do.
- Testing on one machine: always pass `--view-only` (GUI: tick *View only*), or injected input
  feeds back into itself.
- The GUI draws with ImGui inside SDL: forward events to the session only when ImGui doesn't
  want them (`io.WantCaptureMouse` / `WantCaptureKeyboard`), and destroy the `ViewerSession`
  before the renderer (it owns a texture). Don't switch on ImGui's keyboard navigation: it would
  swallow keys meant for the remote computer.
- One look on both systems: take colors and widgets from `ui.*`, and sizes from the font size or
  the scale, never in plain pixels.
- The network is searched only while the list can be seen (`Home::setVisible()`).
- While someone is connected, closing the window only hides it (`Tray::hideWindow()`). It mustn't end
  the program: whoever controls this computer would cut themself off.
- `rdesk` keeps the computer awake only while it shares or shows another one. On a Mac that also
  protects a hidden window from App Nap, which would slow down the sharing.
- Automated checks: `rdesk-viewer ... --view-only --stats --seconds 10 --save last.jpg` prints
  fps/bitrate/decode time and saves the last picture. Host `--codec jpeg` / `--encoder NAME`
  switch codecs for comparison.
- Files on the clipboard: copying announces only names/sizes (`ClipFiles`); data moves when
  pasted, or on macOS just before (`PullOpen` → `PullData`… → `PullEnd`, acked like dropped files). Owners serve only
  entries of the list they announced last; pullers run every path component through
  `sanitizeClipPath()` (tests in `tests/sanitize_test.cpp`). Teardown order matters: call
  `ClipTransfer::close()` before destroying `ClipFiles`, or a paste blocked in `IStream::Read`
  on the clipboard thread deadlocks the join (on macOS: it waits for a running download). Needs
  host `files` + `clipboard` (Welcome feature bit `kFeatureClipFiles`).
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
