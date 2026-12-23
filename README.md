# rdesk — remote desktop prototype

A cross-platform remote-desktop tool for Windows and macOS.

**Current state:** LAN-only, encrypted. The host captures the primary screen (DXGI Desktop
Duplication on Windows, ScreenCaptureKit on macOS), encodes JPEG frames (libjpeg-turbo),
and streams them over TCP. The viewer (SDL3) displays them and sends mouse/keyboard input
back, which the host injects with `SendInput` or Quartz events.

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
                   mingw-w64-x86_64-libsodium
cmake -S . -B build -G Ninja
cmake --build build
```

The executables need `C:\msys64\mingw64\bin` on `PATH` (for the SDL3, turbojpeg and
libsodium DLLs).

## Build (macOS 12.3 or later, Apple Clang)

```sh
brew install cmake ninja pkg-config sdl3 jpeg-turbo libsodium
cmake -S . -B build -G Ninja
cmake --build build
```

## Run

On the machine to be controlled:

```
rdesk-host [--password P] [--port 47800] [--fps 30] [--quality 70] [--view-only]
```

If `--password` is omitted a random 8-character one is printed. Windows Firewall asks
once whether to allow `rdesk-host` on the network; allow **private** networks only.

On macOS, the app you start `rdesk-host` from (for example Terminal) needs two permissions
under System Settings > Privacy & Security: **Screen & System Audio Recording**, and
**Accessibility** for remote input (not needed with `--view-only`). macOS asks on the first
run. Turn them on, quit and reopen that app, then start `rdesk-host` again. A terminal built
into another app, such as an editor, needs them for that app, not for Terminal.

On the controlling machine:

```
rdesk-viewer <host-ip> --password P [--port 47800] [--view-only] [--save first.jpg]
```

`--save` writes the first received frame to a file and exits (handy for testing).

## Layout

| Path | What |
|---|---|
| `src/common/protocol.h` | Wire format (framed messages) |
| `src/common/net.*` | Portable TCP sockets (Winsock / BSD) |
| `src/common/jpeg.*` | JPEG codec (temporary) |
| `src/common/secure.*` | SPAKE2 handshake + encrypted channel |
| `src/host/capture.h`, `capture_win.cpp`, `capture_mac.mm` | Screen capture interface, DXGI and ScreenCaptureKit |
| `src/host/input.h`, `input_win.cpp`, `input_mac.mm` | Input injection interface, SendInput and CGEvent |
| `src/host/permission_mac.h` | Names the app that needs the macOS permissions |
| `src/viewer/main.cpp` | SDL3 viewer (portable as-is) |

Keys travel as USB HID usage codes; each host maps them to its own key codes.

## Known limitations

- Primary monitor only; no remote cursor shape (your local cursor is shown).
- JPEG at full resolution is bandwidth-heavy (several MB/s at 30 fps).
- No NAT traversal: host must be reachable directly by IP.
- Windows: UAC prompts and the lock screen aren't capturable (needs a SYSTEM service).
- System shortcuts (Alt+Tab, Win key) are handled by the viewer's OS.

## Roadmap

1. ~~LAN prototype: capture, JPEG, TCP, input~~
2. ~~Encryption and password authentication (SPAKE2 + XChaCha20-Poly1305)~~
3. H.264 via Media Foundation / VideoToolbox; dirty-rect updates
4. ~~macOS host (ScreenCaptureKit, CGEvent, permissions)~~
5. Rendezvous server + NAT traversal (ICE/STUN/TURN)
6. Clipboard, file transfer, multi-monitor, Windows service
