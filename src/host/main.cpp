// rdesk-host: shares this machine's primary screen and accepts remote input.
#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <set>
#include <string>
#include <thread>

#include "common/jpeg.h"
#include "common/net.h"
#include "common/protocol.h"
#include "common/secure.h"
#include "common/video.h"
#include "host/capture.h"
#include "host/clipboard.h"
#include "host/file_receiver.h"
#include "common/paths.h"
#include "host/input.h"

using namespace rd;
using Clock = std::chrono::steady_clock;

namespace {

struct Options {
  uint16_t port = kDefaultPort;
  std::string password;
  int fps = 30;
  int quality = 70;       // JPEG only
  Codec codec = Codec::H264;
  int bitrateKbps = 0;    // H.264; 0 = automatic
  std::string encoder;    // H.264; empty = best available
  bool viewOnly = false;  // ignore remote input
  bool clipboard = true;  // sync clipboard text with the viewer
  bool files = true;      // accept files dropped on the viewer
  std::string filesDir;   // UTF-8; empty = ~/Downloads/rdesk
};

void usage() {
  std::printf(
      "usage: rdesk-host [--port N] [--password P] [--fps N] [--view-only] [--no-clipboard]\n"
      "                  [--no-files] [--files-dir DIR]\n"
      "                  [--codec h264|jpeg] [--bitrate KBPS] [--encoder NAME] [--quality 1-100]\n"
      "  If --password is omitted, a random 8-character one is generated and printed.\n"
      "  --encoder forces an FFmpeg H.264 encoder (h264_nvenc, h264_qsv, h264_amf,\n"
      "  h264_mf, libx264; on macOS h264_videotoolbox, libx264); by default the first\n"
      "  one that works is used.\n"
      "  --quality applies to --codec jpeg only.\n"
      "  Files dropped on the viewer are saved to --files-dir (default: Downloads/rdesk).\n");
}

bool parseArgs(int argc, char** argv, Options& o) {
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
    const char* v = nullptr;
    if (a == "--port" && (v = next())) o.port = static_cast<uint16_t>(std::atoi(v));
    else if (a == "--password" && (v = next())) o.password = v;
    else if (a == "--fps" && (v = next())) o.fps = std::atoi(v);
    else if (a == "--quality" && (v = next())) o.quality = std::atoi(v);
    else if (a == "--view-only") o.viewOnly = true;
    else if (a == "--no-clipboard") o.clipboard = false;
    else if (a == "--no-files") o.files = false;
    else if (a == "--files-dir" && (v = next())) o.filesDir = v;
    else if (a == "--bitrate" && (v = next())) o.bitrateKbps = std::atoi(v);
    else if (a == "--encoder" && (v = next())) o.encoder = v;
    else if (a == "--codec" && (v = next()) && (std::string(v) == "h264" || std::string(v) == "jpeg"))
      o.codec = std::string(v) == "h264" ? Codec::H264 : Codec::Jpeg;
    else { usage(); return false; }
  }
  if (o.fps < 1) o.fps = 1;
  if (o.fps > 60) o.fps = 60;
  if (o.quality < 1 || o.quality > 100) o.quality = 70;
  return true;
}

std::string randomPassword() {
  // 32 symbols without look-alikes (0/o, 1/l/i): 8 chars = 40 bits.
  const char alphabet[] = "abcdefghjkmnpqrstuvwxyz23456789";
  std::string pw;
  for (int i = 0; i < 8; ++i) pw += alphabet[randombytes_uniform(sizeof alphabet - 1)];
  return pw;
}

std::filesystem::path filesFolder(const Options& o) {
  return o.filesDir.empty() ? downloadsDir() / "rdesk" : pathFromUtf8(o.filesDir);
}

// macOS asks the user before a program may open Downloads, and the program waits for
// the answer. That has to happen at startup: during a transfer it would block the
// viewer's mouse and keyboard, so a remote user could never click "Allow".
void openFilesFolder(const Options& o) {
  std::error_code ec;
  std::filesystem::path p = std::filesystem::absolute(filesFolder(o), ec);
  while (!std::filesystem::exists(p, ec) && p.has_relative_path()) p = p.parent_path();
  std::filesystem::directory_iterator contents(p, ec);
  if (ec) std::printf("files from the viewer can't be saved: no access to %s\n", pathToUtf8(p).c_str());
}

// Consecutive failed logins; each one doubles the wait before the next
// connection is accepted (2 s, 4 s, ... capped at 60 s).
int gFailures = 0;

void inputLoop(SecureChannel& s, std::atomic<bool>& running, std::atomic<bool>& wantKey,
               Clipboard* clipboard, FileReceiver& files, bool viewOnly) {
  Msg type;
  std::vector<uint8_t> p;
  std::set<uint16_t> keysDown;
  std::set<uint8_t> buttonsDown;
  while (running && s.recvMessage(type, p)) {
    if (type == Msg::KeyframeRequest) { wantKey = true; continue; }
    if (files.handle(type, p)) continue;  // refuses by itself when disabled
    if (viewOnly) continue;
    Reader r(p);
    switch (type) {
      case Msg::Clipboard: {
        uint32_t fmt;
        if (clipboard && r.get(fmt) && fmt == static_cast<uint32_t>(ClipFormat::Text) &&
            r.remaining() <= kMaxClipboardBytes) {
          clipboard->setText(std::string(reinterpret_cast<const char*>(r.rest()), r.remaining()));
          std::printf("  clipboard <- viewer (%zu bytes)\n", r.remaining());
        }
        break;
      }
      case Msg::MouseMove: {
        uint16_t x, y;
        if (r.get(x) && r.get(y)) input::mouseMove(x, y);
        break;
      }
      case Msg::MouseButton: {
        uint8_t b, down;
        if (r.get(b) && r.get(down)) {
          input::mouseButton(b, down != 0);
          if (down) buttonsDown.insert(b); else buttonsDown.erase(b);
        }
        break;
      }
      case Msg::MouseWheel: {
        int16_t dx, dy;
        if (r.get(dx) && r.get(dy)) input::mouseWheel(dx, dy);
        break;
      }
      case Msg::Key: {
        uint16_t usage;
        uint8_t down;
        if (r.get(usage) && r.get(down)) {
          input::key(usage, down != 0);
          if (down) keysDown.insert(usage); else keysDown.erase(usage);
        }
        break;
      }
      default: break;  // ignore unknown messages
    }
  }
  // A viewer that quits with Cmd+Q or Alt+F4 never sends the key-up. Release
  // whatever it still holds, or this machine is left with a stuck key.
  for (uint16_t usage : keysDown) input::key(usage, false);
  for (uint8_t b : buttonsDown) input::mouseButton(b, false);
  running = false;
}

std::unique_ptr<ScreenCapture> openCapture(const std::atomic<bool>& running) {
  // Retries while the desktop is unavailable (UAC prompt, lock screen, mode change).
  std::string err, lastErr;
  while (running) {
    auto cap = ScreenCapture::create();
    if (cap->init(err)) return cap;
    if (err != lastErr) std::fprintf(stderr, "capture: %s (retrying)\n", err.c_str());
    lastErr = err;
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
  }
  return nullptr;
}

void serveViewer(Socket& sock, const Options& opt, const PasswordSecret& secret) {
  SecureChannel s(sock);
  switch (s.acceptHost(secret)) {
    case SecureChannel::Auth::Ok:
      gFailures = 0;
      break;
    case SecureChannel::Auth::BadPassword: {
      ++gFailures;
      int wait = 1 << (gFailures < 6 ? gFailures : 6);
      if (wait > 60) wait = 60;
      std::printf("wrong password (%d in a row); next login accepted in %d s\n", gFailures, wait);
      sock.close();
      std::this_thread::sleep_for(std::chrono::seconds(wait));
      return;
    }
    case SecureChannel::Auth::VersionMismatch:
      std::printf("viewer rejected: protocol version mismatch\n");
      return;
    case SecureChannel::Auth::ProtocolError:
      std::printf("viewer rejected: handshake failed\n");
      return;
  }

  std::atomic<bool> running{true};
  std::atomic<bool> wantKey{false};
  auto cap = openCapture(running);
  if (!cap) return;

  // Grab one frame so the viewer learns the screen size immediately.
  FrameView fv;
  ScreenCapture::Result res;
  while ((res = cap->grab(100, fv)) == ScreenCapture::Result::NoChange) {}
  if (res != ScreenCapture::Result::NewFrame) return;

  Codec codec = opt.codec;
  H264Encoder h264;
  JpegEncoder jpeg(opt.quality);
  auto openH264 = [&](int w, int h) {
    std::string err;
    EncoderConfig cfg{w, h, opt.fps, opt.bitrateKbps, opt.encoder};
    if (h264.open(cfg, err)) return true;
    std::printf("H.264: %s\n", err.c_str());
    return false;
  };
  if (codec == Codec::H264 && !openH264(fv.width, fv.height)) {
    std::printf("falling back to JPEG\n");
    codec = Codec::Jpeg;
  }

  Writer w;
  w.put<uint32_t>(fv.width).put<uint32_t>(fv.height).put(static_cast<uint32_t>(codec));
  if (!s.sendMessage(Msg::Welcome, w.data())) return;
  std::printf("viewer connected, sharing %dx%d at up to %d fps, ", fv.width, fv.height, opt.fps);
  if (codec == Codec::H264)
    std::printf("H.264 via %s at %d kbps\n", h264.name().c_str(), h264.bitrateKbps());
  else
    std::printf("JPEG quality %d\n", opt.quality);

  // Clipboard: host -> viewer always (unless disabled); viewer -> host only
  // when remote input is allowed.
  std::unique_ptr<Clipboard> clipboard;
  if (opt.clipboard) {
    clipboard = Clipboard::create();
    bool ok = clipboard->start([&s](const std::string& text) {
      if (text.size() > kMaxClipboardBytes) return;
      Writer cw;
      cw.put(static_cast<uint32_t>(ClipFormat::Text)).bytes(text.data(), text.size());
      s.sendMessage(Msg::Clipboard, cw.data());
      std::printf("  clipboard -> viewer (%zu bytes)\n", text.size());
    });
    if (!ok) {
      std::printf("clipboard sync unavailable\n");
      clipboard.reset();
    }
  }

  FileReceiver files(s, filesFolder(opt), opt.files && !opt.viewOnly,
                     opt.viewOnly ? "host is view-only" : "host doesn't accept files");

  std::thread inputThread(inputLoop, std::ref(s), std::ref(running), std::ref(wantKey),
                          clipboard.get(), std::ref(files), opt.viewOnly);

  // After the screen stops changing, H.264 re-encodes the last image a few
  // times so a blurry frame from a big change sharpens up.
  constexpr int kRefreshFrames = 4;
  const auto interval = std::chrono::microseconds(1000000 / opt.fps);
  const int timeoutMs = static_cast<int>(1000 / opt.fps);
  auto lastSent = Clock::now(), nextSend = lastSent;
  bool haveFrame = true;  // fv points at a valid image
  bool dirty = true;      // fv holds a change not yet sent
  bool forceKey = true;
  int refreshLeft = 0;
  std::vector<uint8_t> packet, msg;
  uint64_t frames = 0, bytes = 0;
  auto statsStart = Clock::now();

  while (running) {
    auto now = Clock::now();
    bool keyRequested = codec == Codec::H264 && wantKey.load();
    bool refresh = refreshLeft > 0 && now - lastSent >= interval * 3;
    if (haveFrame && (dirty || keyRequested || refresh) && now >= nextSend) {
      msg.clear();
      Writer hdr;
      if (codec == Codec::H264) {
        if ((fv.width & ~1) != h264.width() || (fv.height & ~1) != h264.height()) {
          if (!openH264(fv.width, fv.height)) break;  // resolution changed
          forceKey = true;
        }
        if (wantKey.exchange(false)) forceKey = true;
        bool isKey = false;
        if (!h264.encode(fv.bgra, fv.pitch, forceKey, packet, isKey)) {
          std::printf("H.264 encode failed\n");
          break;
        }
        forceKey = false;
        if (!packet.empty()) {
          hdr.put<uint32_t>(h264.width()).put<uint32_t>(h264.height()).put<uint8_t>(isKey ? 1 : 0);
          msg.insert(msg.end(), hdr.data().begin(), hdr.data().end());
          msg.insert(msg.end(), packet.begin(), packet.end());
          if (!s.sendMessage(Msg::Video, msg)) break;
        }
        refreshLeft = dirty ? kRefreshFrames : refreshLeft - 1;
      } else {
        if (!jpeg.encode(fv.bgra, fv.width, fv.height, fv.pitch)) break;
        hdr.put<uint32_t>(fv.width).put<uint32_t>(fv.height);
        msg.insert(msg.end(), hdr.data().begin(), hdr.data().end());
        msg.insert(msg.end(), jpeg.data(), jpeg.data() + jpeg.size());
        if (!s.sendMessage(Msg::Frame, msg)) break;
      }
      lastSent = now;
      // Count from when this frame was due. Screen updates come at fixed times, so
      // counting from now would skip one whenever a frame is a little late.
      nextSend = std::max(nextSend + interval, now);
      dirty = false;
      ++frames;
      bytes += msg.size();
    }

    FrameView next;
    switch (cap->grab(timeoutMs, next)) {
      case ScreenCapture::Result::NewFrame:
        fv = next;
        haveFrame = dirty = true;
        break;
      case ScreenCapture::Result::NoChange: break;
      case ScreenCapture::Result::Lost:
      case ScreenCapture::Result::Error:
        haveFrame = dirty = false;  // fv pointed into the old capture
        refreshLeft = 0;
        cap = openCapture(running);
        break;
      case ScreenCapture::Result::Stopped:
        std::printf("screen sharing was stopped on this machine\n");
        running = false;
        break;
    }

    auto elapsed = Clock::now() - statsStart;
    if (elapsed >= std::chrono::seconds(5)) {
      double secs = std::chrono::duration<double>(elapsed).count();
      std::printf("  %.1f fps, %.2f Mbit/s\n", frames / secs, bytes * 8 / secs / 1e6);
      frames = bytes = 0;
      statsStart = Clock::now();
    }
  }

  running = false;
  sock.shutdown();
  inputThread.join();
  std::printf("viewer disconnected\n");
}

}  // namespace

int main(int argc, char** argv) {
  Options opt;
  if (!parseArgs(argc, argv, opt)) return 1;

  // Report everything that is missing in one go.
  std::string err;
  const bool canCapture = ScreenCapture::checkAccess(err);
  if (!canCapture) std::fprintf(stderr, "%s\n", err.c_str());
  if (!opt.viewOnly && !input::checkAccess(err)) std::fprintf(stderr, "%s\n", err.c_str());
  if (!canCapture) return 1;
  if (opt.files && !opt.viewOnly) openFilesFolder(opt);

  if (!cryptoInit()) { std::fprintf(stderr, "libsodium init failed\n"); return 1; }
  if (opt.password.empty()) opt.password = randomPassword();

  // Derive the password secret once, with a fresh salt per host run.
  PasswordSecret secret;
  uint8_t salt[kSaltBytes];
  randombytes_buf(salt, sizeof salt);
  if (!derivePasswordSecret(opt.password, salt, secret)) {
    std::fprintf(stderr, "password hashing failed (out of memory?)\n");
    return 1;
  }

#ifdef _WIN32
  // Work in physical pixels so capture size and mouse mapping agree.
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
#endif
  setvbuf(stdout, nullptr, _IONBF, 0);

  if (!netInit()) { std::fprintf(stderr, "network init failed\n"); return 1; }
  Socket listener = Socket::listenOn(opt.port, err);
  if (!listener.valid()) { std::fprintf(stderr, "%s\n", err.c_str()); return 1; }

  std::printf("rdesk-host listening on port %u\n", opt.port);
  std::printf("password: %s\n", opt.password.c_str());
  std::printf("connections are encrypted (SPAKE2 + XChaCha20-Poly1305)\n");
  if (opt.viewOnly) std::printf("view-only: remote input is ignored\n");

  for (;;) {
    std::string peer;
    Socket s = listener.accept(&peer);
    if (!s.valid()) continue;
    std::printf("connection from %s\n", peer.c_str());
    serveViewer(s, opt, secret);
  }
}
