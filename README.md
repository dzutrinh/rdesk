# rdesk — remote desktop prototype

A cross-platform remote-desktop tool for Windows and macOS.

**Current state:** LAN-only, encrypted. The host captures the primary screen (DXGI Desktop
Duplication on Windows, ScreenCaptureKit on macOS), encodes it as H.264 (FFmpeg, hardware
encoder when available), and streams it over TCP. Clipboard text syncs both ways, and files
dropped on the viewer window are sent to the host.
The viewer (SDL3) displays the stream and sends mouse/keyboard input back, which the host
injects with `SendInput` or Quartz events.

**Files** go both ways. Drop files on the viewer window (or use *Send files...*) to send
them to the host's `Downloads\rdesk`. Or simply **copy files in Explorer or Finder on one
side and paste them on the other** (folders too). To a PC, copying only announces names and
sizes; the data is pulled when you paste, with Explorer's usual progress dialog. Finder can
only paste files that are on the Mac already, so a Mac downloads them when they are copied:
up to 200 MB by itself, more when you click *Download* in the rdesk window. Both need the
host's *Allow file transfer* (and clipboard) option; the host logs every file that leaves it.

The remote mouse pointer isn't part of the video: the host sends its position and shape
separately. In view-only mode the viewer draws it where it is on the remote screen; while
you control the remote computer, your own pointer takes the remote shape (I-beam, hand,
resize arrows...) when it is over the picture, so it moves without lag.

Three programs are built: **`rdesk`**, the GUI app (Dear ImGui) that does both jobs in one
window, plus the command-line `rdesk-host` and `rdesk-viewer`, handy for scripts and tests.

## Security

Connections use a password-authenticated key exchange, **SPAKE2** over ristretto255
(libsodium), then **XChaCha20-Poly1305** (`crypto_secretstream`) for all traffic.

- The password is never sent, not even hashed. Both sides prove they know it.
- Recorded traffic can't be brute-forced offline. An attacker gets exactly one guess
  per connection attempt, and the host doubles its wait after each failure (2 s … 60 s).
- The viewer also checks the host: a fake host that doesn't know the password
  can't complete the handshake.
- Each direction has its own key. Messages that are tampered with, replayed or
  reordered are rejected and the connection drops.
- The password is stretched with Argon2id (fresh salt per host run).

Generated passwords are 8 characters (about 40 bits). Code: `src/common/secure.*`.

## Build (Windows, MSYS2 MinGW64, GCC 15)

```sh
pacman -S --needed mingw-w64-x86_64-cmake mingw-w64-x86_64-ninja \
                   mingw-w64-x86_64-sdl3 mingw-w64-x86_64-libjpeg-turbo \
                   mingw-w64-x86_64-libsodium mingw-w64-x86_64-ffmpeg
cmake -S . -B build -G Ninja
cmake --build build
```

The executables need `C:\msys64\mingw64\bin` on `PATH` (for the SDL3, turbojpeg,
libsodium and FFmpeg DLLs).

## Build (macOS 12.3 or later, Apple Clang)

```sh
brew install cmake ninja pkg-config sdl3 jpeg-turbo libsodium ffmpeg
cmake -S . -B build -G Ninja
cmake --build build
```

## Run

### GUI: `rdesk`

One window with two panels:

- **Allow remote control of this computer:** choose a password (a random one is suggested),
  what the other side may do (control, clipboard, files), then *Start sharing*. It shows the
  address and password to give out, who is connected, live stats, a *Disconnect them* button,
  and where received files go (`rdesk` in your Downloads folder, with an *Open* button).
- **Control a remote computer:** address (`192.168.1.20` or `host:port`), password, *Connect*.
  The remote screen then fills the window under a toolbar: *Disconnect*, *View only*,
  *Send files...*, *Full screen*, and live fps/bitrate. Dropping files on the window sends them.
  On a Mac, a small box over the picture asks before large copied files are downloaded, and
  shows the progress. (When the Mac is the one being controlled, that is in the first panel.)

Recent addresses and options are kept in `%APPDATA%\rdesk\rdesk\settings.ini`
(`~/Library/Application Support/rdesk/rdesk` on macOS). Passwords are never saved.

### Command line

On the machine to be controlled:

```
rdesk-host [--password P] [--port 47800] [--fps 30] [--view-only] [--no-clipboard]
           [--no-files] [--files-dir DIR] [--paste-limit MB]
           [--codec h264|jpeg] [--bitrate KBPS] [--encoder NAME] [--quality 70]
```

The host uses the first H.264 encoder that works: `h264_nvenc` (NVIDIA), `h264_qsv`
(Intel), `h264_amf` (AMD), `h264_mf` (Media Foundation), then `libx264` (CPU). On macOS:
`h264_videotoolbox`, then `libx264`. `--encoder` forces one; `--bitrate` defaults to
about 9 Mbit/s for 2560×1600 at 30 fps. If no H.264 encoder works, it falls back to JPEG
(`--quality` applies to JPEG only).

If `--password` is omitted a random 8-character one is printed. Windows Firewall asks
once whether to allow `rdesk-host` on the network; allow **private** networks only.

To share a Mac's screen, with `rdesk` or `rdesk-host`, the app you start it from (for example
Terminal) needs two permissions under System Settings > Privacy & Security: **Screen & System
Audio Recording**, and **Accessibility** for remote input (not needed when sharing view-only).
macOS asks the first time. Turn them on, quit and reopen that app, then share again. A
terminal built into another app, such as an editor, needs them for that app, not for Terminal.
macOS may also ask whether that app may open your Downloads folder, where received files are
saved.

On the controlling machine:

```
rdesk-viewer <host-ip> --password P [--port 47800] [--view-only] [--no-clipboard] [--stats]
             [--no-swap-keys] [--paste-limit MB] [--seconds N] [--save last.jpg] [--send FILE]...
```

**Keys:** shortcuts work as on the computer you're sitting at. When only one of the two is a
Mac, Cmd and Ctrl trade places: Cmd+C on the Mac copies on the PC, Ctrl+C on the PC copies on
the Mac. To send the keys as they are, for example Ctrl+C to the Mac's Terminal, untick *Swap
Cmd/Ctrl* in the toolbar (`--no-swap-keys`); Cmd is then the Windows key. While a Mac controls
another computer, Cmd+Q, Cmd+W, Cmd+M and Cmd+H go there too, instead of quitting, closing,
minimizing or hiding the viewer.

**Clipboard:** copied text (UTF-8, up to 8 MiB) syncs in both directions while connected;
what was on either clipboard before connecting isn't sent. `--no-clipboard` on either side
turns it off. Host `--view-only` ignores the viewer's mouse, keyboard *and* clipboard; viewer
`--view-only` only stops sending mouse and keyboard.

**Files:** drop files on the viewer window (or pass `--send FILE`, repeatable) and they're
sent, encrypted, to the host's `Downloads/rdesk` folder (`--files-dir` changes it). Progress
and the result show in the window title. Names are sanitized and never overwrite an existing
file (`report (1).pdf`); half-received files are deleted if the connection drops. Host
`--no-files` or `--view-only` refuses them. Folders can't be dropped, and nothing can be
dropped from the host to the viewer: copy and paste instead.

**Copied files on a Mac:** once they are downloaded they are on the clipboard like any others,
and can still be pasted after disconnecting. If you copy something else during the download,
that stays on the clipboard. The command-line programs can't ask about large files: they
download up to `--paste-limit` MB (200 if you don't set it) and only report anything larger.
Until they are cleaned up, by a later session or by macOS after three days, the files take
space in a temporary folder.

`--stats` prints fps, bitrate and decode time every 5 s (and clipboard transfers). `--seconds N` quits after N
seconds and `--save` writes the last picture shown as a JPEG on exit (handy for tests).

### Measured on one laptop (RTX 5070 + Intel iGPU, 2560×1600, constantly changing screen)

| Codec | Bandwidth | Viewer decode |
|---|---|---|
| H.264 `h264_nvenc` | ~5 Mbit/s | 3–6 ms |
| H.264 `h264_qsv` | ~5 Mbit/s | ~7 ms |
| H.264 `libx264` | ~2 Mbit/s | ~1.5 ms |
| JPEG q70 | ~42 Mbit/s | ~7 ms |

## Layout

| Path | What |
|---|---|
| `src/common/protocol.h` | Wire format (framed messages) |
| `src/common/net.*` | Portable TCP sockets (Winsock / BSD) |
| `src/common/jpeg.*` | JPEG codec (temporary) |
| `src/common/secure.*` | SPAKE2 handshake + encrypted channel |
| `src/common/video.*` | H.264 encoder (auto-picks hardware) + decoder, via FFmpeg |
| `src/host/capture.h`, `capture_win.cpp`, `capture_mac.mm` | Screen capture interface, DXGI and ScreenCaptureKit |
| `src/host/input.h`, `input_win.cpp`, `input_mac.mm` | Input injection interface, SendInput and CGEvent |
| `src/host/clipboard.h`, `clipboard_win.cpp`, `clipboard_mac.mm` | Clipboard interface, Windows listener and NSPasteboard polling |
| `src/host/permission_mac.h` | Names the app that needs the macOS permissions |
| `src/host/file_receiver.*` | Receives dropped files (portable) |
| `src/common/clip_transfer.*` | Files on the clipboard: announce lists, pull on paste (portable) |
| `src/common/clipfiles.h`, `clipfiles_win.cpp` | Detects copied files; offers the peer's as virtual files (OLE) |
| `src/common/clipfiles_mac.mm` | The same for Finder, which needs the peer's files downloaded first |
| `src/common/paths.h`, `paths_mac.mm` | UTF-8 paths; accents as single characters, as other systems expect |
| `src/viewer/file_sender.*` | Sends dropped files with flow control (portable) |
| `src/viewer/menu_keys*` | Keeps Cmd+Q, Cmd+W... from the viewer's own menu (macOS) |
| `tests/sanitize_test.cpp` | File-name sanitizer tests (`ctest --test-dir build`) |
| `src/host/host_server.*` | Host session (accept, auth, stream, input, clipboard, files) as a class |
| `src/host/main.cpp` | `rdesk-host` CLI on top of `HostServer` |
| `src/viewer/viewer_session.*` | Viewer session (connect, decode, render, input) as a class |
| `src/viewer/main.cpp` | `rdesk-viewer` CLI on top of `ViewerSession` |
| `src/app/main.cpp` | `rdesk` GUI app (Dear ImGui, fetched by CMake) |

Keys travel as USB HID usage codes; each host maps them to its own key codes. The viewer swaps
Cmd and Ctrl before sending, if the host says it is a Mac and the viewer isn't, or the reverse.

## Known limitations

- Primary monitor only.
- H.264 decoding is in software (fine up to ~4K); no hardware decode yet.
- No NAT traversal: host must be reachable directly by IP.
- Windows: UAC prompts and the lock screen aren't capturable (needs a SYSTEM service).
- System shortcuts (Alt+Tab and the Win key; Cmd+Tab and Cmd+Space on a Mac) are handled by the
  viewer's OS.
- Files arrive with their name and content, but without dates, permissions and symbolic links.
  Mac apps don't survive that: zip them first.

## Roadmap

1. ~~LAN prototype: capture, JPEG, TCP, input~~
2. ~~Encryption and password authentication (SPAKE2 + XChaCha20-Poly1305)~~
3. ~~H.264 via FFmpeg (NVENC / QSV / AMF / Media Foundation / VideoToolbox / x264)~~
4. ~~macOS host (ScreenCaptureKit, CGEvent, permissions)~~
5. Rendezvous server + NAT traversal (ICE/STUN/TURN)
6. ~~Clipboard text sync~~
7. ~~File transfer: viewer → host (drag and drop), both ways (copy and paste)~~
8. ~~GUI front-end (Dear ImGui)~~
9. Folders and host → viewer files, multi-monitor, Windows service
