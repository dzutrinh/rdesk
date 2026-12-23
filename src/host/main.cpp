// rdesk-host: shares this machine's primary screen and accepts remote input.
#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <thread>

#include "common/jpeg.h"
#include "common/net.h"
#include "common/protocol.h"
#include "common/secure.h"
#include "host/capture.h"
#include "host/input.h"

using namespace rd;
using Clock = std::chrono::steady_clock;

namespace {

struct Options {
  uint16_t port = kDefaultPort;
  std::string password;
  int fps = 30;
  int quality = 70;
  bool viewOnly = false;  // ignore remote input
};

void usage() {
  std::printf(
      "usage: rdesk-host [--port N] [--password P] [--fps N] [--quality 1-100] [--view-only]\n"
      "  If --password is omitted, a random 8-character one is generated and printed.\n");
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

// Consecutive failed logins; each one doubles the wait before the next
// connection is accepted (2 s, 4 s, ... capped at 60 s).
int gFailures = 0;

void inputLoop(SecureChannel& s, std::atomic<bool>& running, bool viewOnly) {
  Msg type;
  std::vector<uint8_t> p;
  std::set<uint16_t> keysDown;
  std::set<uint8_t> buttonsDown;
  while (running && s.recvMessage(type, p)) {
    if (viewOnly) continue;
    Reader r(p);
    switch (type) {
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
  auto cap = openCapture(running);
  if (!cap) return;

  // Grab one frame so the viewer learns the screen size immediately.
  FrameView fv;
  ScreenCapture::Result res;
  while ((res = cap->grab(100, fv)) == ScreenCapture::Result::NoChange) {}
  if (res != ScreenCapture::Result::NewFrame) return;

  Writer w;
  w.put<uint32_t>(fv.width).put<uint32_t>(fv.height);
  if (!s.sendMessage(Msg::Welcome, w.data())) return;
  std::printf("viewer connected, sharing %dx%d at up to %d fps\n", fv.width, fv.height, opt.fps);

  std::thread inputThread(inputLoop, std::ref(s), std::ref(running), opt.viewOnly);

  JpegEncoder enc(opt.quality);
  const auto interval = std::chrono::microseconds(1000000 / opt.fps);
  const int timeoutMs = static_cast<int>(1000 / opt.fps);
  auto nextSend = Clock::now();
  bool dirty = true;  // fv holds a frame not yet sent
  std::vector<uint8_t> msg;
  uint64_t frames = 0, bytes = 0;
  auto statsStart = Clock::now();

  while (running) {
    const auto now = Clock::now();
    if (dirty && now >= nextSend) {
      if (!enc.encode(fv.bgra, fv.width, fv.height, fv.pitch)) break;
      msg.clear();
      Writer hdr;
      hdr.put<uint32_t>(fv.width).put<uint32_t>(fv.height);
      msg.insert(msg.end(), hdr.data().begin(), hdr.data().end());
      msg.insert(msg.end(), enc.data(), enc.data() + enc.size());
      if (!s.sendMessage(Msg::Frame, msg)) break;
      // Count from when this frame was due, not from when it was sent: encoding a
      // large screen takes a good part of the interval.
      nextSend = std::max(nextSend + interval, now);
      dirty = false;
      ++frames;
      bytes += msg.size();
    }

    FrameView next;
    switch (cap->grab(timeoutMs, next)) {
      case ScreenCapture::Result::NewFrame: fv = next; dirty = true; break;
      case ScreenCapture::Result::NoChange: break;
      case ScreenCapture::Result::Lost:
      case ScreenCapture::Result::Error:
        cap = openCapture(running);
        if (!cap) break;
        dirty = false;  // wait for the first frame from the new capture
        break;
      case ScreenCapture::Result::Stopped:
        std::printf("screen sharing was stopped on this machine\n");
        running = false;
        break;
    }

    auto elapsed = Clock::now() - statsStart;
    if (elapsed >= std::chrono::seconds(5)) {
      double secs = std::chrono::duration<double>(elapsed).count();
      std::printf("  %.1f fps, %.2f MB/s\n", frames / secs, bytes / secs / 1e6);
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
