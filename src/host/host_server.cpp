#include "host/host_server.h"

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <set>
#include <vector>

#include "common/clip_transfer.h"
#include "common/jpeg.h"
#include "common/paths.h"
#include "common/video.h"
#include "host/capture.h"
#include "host/clipboard.h"
#include "host/file_receiver.h"
#include "host/input.h"

using Clock = std::chrono::steady_clock;

namespace rd {

std::string randomPassword() {
  // 32 symbols without look-alikes (0/o, 1/l/i): 8 chars = 40 bits.
  const char alphabet[] = "abcdefghjkmnpqrstuvwxyz23456789";
  std::string pw;
  for (int i = 0; i < 8; ++i) pw += alphabet[randombytes_uniform(sizeof alphabet - 1)];
  return pw;
}

static std::filesystem::path filesFolder(const HostConfig& cfg) {
  return cfg.filesDir.empty() ? downloadsDir() / "rdesk" : pathFromUtf8(cfg.filesDir);
}

HostServer::HostServer(Log log) : log_(std::move(log)) {}

HostServer::~HostServer() { stop(); }

void HostServer::logf(const char* fmt, ...) {
  char buf[1024];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  if (log_) log_(buf);
}

void HostServer::setStatus(const std::function<void(HostStatus&)>& f) {
  std::lock_guard<std::mutex> lock(mu_);
  f(status_);
}

HostStatus HostServer::status() const {
  std::lock_guard<std::mutex> lock(mu_);
  return status_;
}

ClipFiles::Download HostServer::copiedFiles() const {
  std::lock_guard<std::mutex> lock(mu_);
  return clipFiles_ ? clipFiles_->download() : ClipFiles::Download{};
}

void HostServer::downloadCopied() {
  std::lock_guard<std::mutex> lock(mu_);
  if (clipFiles_) clipFiles_->startDownload();
}

void HostServer::dismissCopied() {
  std::lock_guard<std::mutex> lock(mu_);
  if (clipFiles_) clipFiles_->cancelDownload();
}

bool HostServer::start(const HostConfig& cfg, std::string& err) {
  if (running_) { err = "already running"; return false; }
  if (cfg.password.empty()) { err = "a password is required"; return false; }
  cfg_ = cfg;
  cfg_.fps = cfg.fps < 1 ? 1 : cfg.fps > 60 ? 60 : cfg.fps;
  if (cfg_.quality < 1 || cfg_.quality > 100) cfg_.quality = 70;

  // Report everything that is missing in one go.
  std::string inputErr;
  if (!cfg_.viewOnly && !input::checkAccess(inputErr)) logf("%s", inputErr.c_str());
  if (!ScreenCapture::checkAccess(err)) return false;

  // Derive the password secret once, with a fresh salt per start.
  uint8_t salt[kSaltBytes];
  randombytes_buf(salt, sizeof salt);
  if (!derivePasswordSecret(cfg_.password, salt, secret_)) {
    err = "password hashing failed (out of memory?)";
    return false;
  }
  listener_ = Socket::listenOn(cfg_.port, err);
  if (!listener_.valid()) return false;

  failures_ = 0;
  std::string findErr;
  const auto busy = [this] { return status().state == HostStatus::State::Connected; };
  if (cfg_.announce && !announcer_.start(cfg_.port, busy, findErr))
    logf("other computers can't find this one by themselves: %s", findErr.c_str());
  std::filesystem::path filesDir = filesFolder(cfg_);
  setStatus([&](HostStatus& s) {
    s = HostStatus{};
    s.state = HostStatus::State::Listening;
    s.filesDir = pathToUtf8(filesDir.make_preferred());
    s.warning = inputErr;
    s.name = announcer_.name();
    s.id = announcer_.id();
  });
  running_ = true;
  thread_ = std::thread([this] { acceptLoop(); });
  logf("listening on port %u (encrypted: SPAKE2 + XChaCha20-Poly1305)%s", cfg_.port,
       cfg_.viewOnly ? ", view-only" : "");
  if (!announcer_.name().empty())
    logf("other computers on this network can find this one as %s", announcer_.name().c_str());
  return true;
}

void HostServer::stop() {
  if (!running_ && !thread_.joinable()) return;
  running_ = false;
  announcer_.stop();
  cv_.notify_all();
  disconnect();
  if (thread_.joinable()) thread_.join();
  listener_.close();
  sodium_memzero(&secret_, sizeof secret_);
  setStatus([](HostStatus& s) { s = HostStatus{}; });
  logf("stopped");
}

void HostServer::disconnect() {
  std::lock_guard<std::mutex> lock(mu_);
  if (session_) session_->shutdown();
}

// macOS asks the user before a program may open Downloads, and the program waits for
// the answer. That has to happen before a viewer is let in: during a transfer it would
// block the viewer's mouse and keyboard, so a remote user could never click "Allow".
void HostServer::openFilesFolder() {
  std::error_code ec;
  std::filesystem::path p = std::filesystem::absolute(filesFolder(cfg_), ec);
  while (!std::filesystem::exists(p, ec) && p.has_relative_path()) p = p.parent_path();
  std::filesystem::directory_iterator contents(p, ec);
  if (ec) logf("files from the viewer can't be saved: no access to %s", pathToUtf8(p).c_str());
}

void HostServer::acceptLoop() {
  if (cfg_.files && !cfg_.viewOnly) openFilesFolder();
  while (running_) {
    if (!listener_.waitReadable(200)) continue;  // poll so stop() is noticed
    std::string peer;
    Socket s = listener_.accept(&peer);
    if (!s.valid()) continue;
    logf("connection from %s", peer.c_str());
    {
      std::lock_guard<std::mutex> lock(mu_);
      session_ = &s;
      status_.peer = peer;
    }
    serveViewer(s);
    {
      std::lock_guard<std::mutex> lock(mu_);
      session_ = nullptr;
      if (status_.state == HostStatus::State::Connected || !status_.peer.empty()) {
        status_.sessionEnded();
        status_.state = running_ ? HostStatus::State::Listening : HostStatus::State::Stopped;
      }
    }
  }
}

namespace {

void inputLoop(SecureChannel& s, std::atomic<bool>& alive, std::atomic<bool>& wantKey,
               Clipboard* clipboard, FileReceiver& files, ClipTransfer& clipXfer, bool viewOnly,
               const std::function<void(const char*, size_t)>& note) {
  Msg type;
  std::vector<uint8_t> p;
  std::set<uint16_t> keysDown;
  std::set<uint8_t> buttonsDown;
  while (alive && s.recvMessage(type, p)) {
    if (type == Msg::KeyframeRequest) { wantKey = true; continue; }
    if (files.handle(type, p)) continue;     // refuses by itself when disabled
    if (clipXfer.handle(type, p)) continue;  // likewise
    if (viewOnly) continue;
    Reader r(p);
    switch (type) {
      case Msg::Clipboard: {
        uint32_t fmt;
        if (clipboard && r.get(fmt) && fmt == static_cast<uint32_t>(ClipFormat::Text) &&
            r.remaining() <= kMaxClipboardBytes) {
          clipboard->setText(std::string(reinterpret_cast<const char*>(r.rest()), r.remaining()));
          note("clipboard <- viewer", r.remaining());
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
  // A viewer that quits or loses its connection never sends the key-up. Release
  // whatever it still holds, or this machine is left with a stuck key.
  for (uint16_t usage : keysDown) input::key(usage, false);
  for (uint8_t b : buttonsDown) input::mouseButton(b, false);
  alive = false;
}

}  // namespace

void HostServer::serveViewer(Socket& sock) {
  SecureChannel s(sock);
  switch (s.acceptHost(secret_)) {
    case SecureChannel::Auth::Ok:
      failures_ = 0;
      break;
    case SecureChannel::Auth::BadPassword: {
      ++failures_;
      int wait = 1 << (failures_ < 6 ? failures_ : 6);
      if (wait > 60) wait = 60;
      logf("wrong password (%d in a row); next login accepted in %d s", failures_, wait);
      sock.close();
      std::unique_lock<std::mutex> lock(mu_);
      cv_.wait_for(lock, std::chrono::seconds(wait), [this] { return !running_; });
      return;
    }
    case SecureChannel::Auth::VersionMismatch:
      logf("viewer rejected: protocol version mismatch");
      return;
    case SecureChannel::Auth::ProtocolError:
      logf("viewer rejected: handshake failed");
      return;
  }

  std::atomic<bool> alive{true};
  std::atomic<bool> wantKey{false};
  auto live = [&] { return alive && running_; };

  // Retries while the desktop is unavailable (UAC prompt, lock screen, mode change).
  auto openCapture = [&]() -> std::unique_ptr<ScreenCapture> {
    std::string err, lastErr;
    while (live()) {
      auto cap = ScreenCapture::create();
      if (cap->init(err)) return cap;
      if (err != lastErr) logf("capture: %s (retrying)", err.c_str());
      lastErr = err;
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    return nullptr;
  };
  auto cap = openCapture();
  if (!cap) return;

  // Grab one frame so the viewer learns the screen size immediately.
  FrameView fv;
  ScreenCapture::Result res;
  while ((res = cap->grab(100, fv)) == ScreenCapture::Result::NoChange && live()) {}
  if (res != ScreenCapture::Result::NewFrame) return;

  Codec codec = cfg_.codec;
  H264Encoder h264;
  JpegEncoder jpeg(cfg_.quality);
  auto openH264 = [&](int w, int h) {
    std::string err;
    EncoderConfig ec{w, h, cfg_.fps, cfg_.bitrateKbps, cfg_.encoder};
    if (h264.open(ec, err)) return true;
    logf("H.264: %s", err.c_str());
    return false;
  };
  if (codec == Codec::H264 && !openH264(fv.width, fv.height)) {
    logf("falling back to JPEG");
    codec = Codec::Jpeg;
  }

  // Files on the clipboard need both the clipboard and file transfer allowed. Where the
  // OS part doesn't exist yet, the viewer is told so and doesn't offer its files.
  std::unique_ptr<ClipFiles> clipFiles;
  if (cfg_.clipboard && cfg_.files && !cfg_.viewOnly) clipFiles = ClipFiles::create();
  const bool clipFilesOk = clipFiles != nullptr;
  uint32_t features = 0;
  if (clipFilesOk) features |= kFeatureClipFiles;
  if (input::shortcutsUseCmd()) features |= kFeatureCmdKey;
  Writer w;
  w.put<uint32_t>(fv.width).put<uint32_t>(fv.height).put(static_cast<uint32_t>(codec)).put(features);
  if (!s.sendMessage(Msg::Welcome, w.data())) return;

  char video[128];
  if (codec == Codec::H264)
    std::snprintf(video, sizeof video, "H.264 (%s, %d kbps)", h264.name().c_str(), h264.bitrateKbps());
  else
    std::snprintf(video, sizeof video, "JPEG (quality %d)", cfg_.quality);
  logf("viewer connected, sharing %dx%d at up to %d fps, %s", fv.width, fv.height, cfg_.fps, video);
  setStatus([&](HostStatus& st) {
    st.state = HostStatus::State::Connected;
    st.width = fv.width;
    st.height = fv.height;
    st.video = video;
  });

  std::function<void(const char*, size_t)> note = [this](const char* what, size_t n) {
    logf("%s (%zu bytes)", what, n);
  };

  // Clipboard: host -> viewer always (unless disabled); viewer -> host only
  // when remote input is allowed.
  std::unique_ptr<Clipboard> clipboard;
  if (cfg_.clipboard) {
    clipboard = Clipboard::create();
    bool ok = clipboard->start([&s, &note](const std::string& text) {
      if (text.size() > kMaxClipboardBytes) return;
      Writer cw;
      cw.put(static_cast<uint32_t>(ClipFormat::Text)).bytes(text.data(), text.size());
      s.sendMessage(Msg::Clipboard, cw.data());
      note("clipboard -> viewer", text.size());
    });
    if (!ok) {
      logf("clipboard sync unavailable");
      clipboard.reset();
    }
  }

  FileReceiver files(s, filesFolder(cfg_), cfg_.files && !cfg_.viewOnly,
                     cfg_.viewOnly ? "host is view-only" : "host doesn't accept files",
                     [this](const std::string& line) { logf("%s", line.c_str()); });

  // Files copied on either side can be pasted on the other (pulled on paste).
  auto logLine = [this](const std::string& line) { logf("%s", line.c_str()); };
  ClipTransfer clipXfer(s, "viewer", clipFilesOk, logLine);
  if (clipFiles) {
    ClipFiles::Callbacks cb;
    cb.onCopy = [&clipXfer](const std::vector<std::filesystem::path>& paths) { clipXfer.announce(paths); };
    cb.open = clipXfer.opener();
    cb.log = logLine;
    cb.pasteLimit = cfg_.pasteLimit;
    cb.canAsk = cfg_.canAsk;
    if (!clipFiles->start(cb)) {
      logf("clipboard files unavailable");
      clipFiles.reset();
    }
  }
  clipXfer.setListHandler([&clipFiles, logLine](uint32_t id, const std::vector<ClipEntry>& entries) {
    if (!clipFiles) return;
    const ClipTotal total = clipTotal(entries);
    logLine("viewer copied " + total.text() + ": " + clipFiles->offerHint(total.bytes));
    clipFiles->offer(id, entries);
  });
  auto showClipFiles = [this](ClipFiles* files) {  // to copiedFiles()
    std::lock_guard<std::mutex> lock(mu_);
    clipFiles_ = files;
  };
  showClipFiles(clipFiles.get());

  std::thread inputThread(inputLoop, std::ref(s), std::ref(alive), std::ref(wantKey),
                          clipboard.get(), std::ref(files), std::ref(clipXfer), cfg_.viewOnly,
                          std::cref(note));

  // After the screen stops changing, H.264 re-encodes the last image a few
  // times so a blurry frame from a big change sharpens up.
  constexpr int kRefreshFrames = 4;
  const auto interval = std::chrono::microseconds(1000000 / cfg_.fps);
  const int timeoutMs = static_cast<int>(1000 / cfg_.fps);
  auto lastSent = Clock::now(), nextSend = lastSent;
  uint32_t sentCursorPos = 0, sentCursorShape = 0;  // serials last sent
  bool haveFrame = true;  // fv points at a valid image
  bool dirty = true;      // fv holds a change not yet sent
  bool forceKey = true;
  int refreshLeft = 0;
  std::vector<uint8_t> packet, msg;
  uint64_t frames = 0, bytes = 0, logFrames = 0, logBytes = 0;
  auto statsStart = Clock::now(), logStart = Clock::now();

  while (live()) {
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
          logf("H.264 encode failed");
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
      ++logFrames;
      bytes += msg.size();
      logBytes += msg.size();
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
        sentCursorPos = sentCursorShape = 0;  // a new capture counts from 0 again
        cap = openCapture();
        if (!cap) alive = false;
        break;
      case ScreenCapture::Result::Stopped:
        logf("screen sharing was stopped on this machine");
        alive = false;
        break;
    }

    // The pointer isn't in the video: send it separately (tiny, and right away
    // rather than with the next encoded frame).
    if (cap) {
      const CursorState& c = cap->cursor();
      if (c.shapeSerial != sentCursorShape && !c.shape.bgra.empty()) {
        Writer cw;
        cw.put(static_cast<uint16_t>(c.shape.width)).put(static_cast<uint16_t>(c.shape.height))
            .put(static_cast<uint16_t>(c.shape.hotX)).put(static_cast<uint16_t>(c.shape.hotY))
            .bytes(c.shape.bgra.data(), c.shape.bgra.size());
        if (!s.sendMessage(Msg::CursorShape, cw.data())) break;
        sentCursorShape = c.shapeSerial;
      }
      if (c.posSerial != sentCursorPos) {
        Writer cw;
        cw.put(c.nx).put(c.ny).put<uint8_t>(c.visible ? 1 : 0);
        if (!s.sendMessage(Msg::CursorPos, cw.data())) break;
        sentCursorPos = c.posSerial;
      }
    }

    auto elapsed = Clock::now() - statsStart;
    if (elapsed >= std::chrono::seconds(1)) {
      double secs = std::chrono::duration<double>(elapsed).count();
      setStatus([&](HostStatus& st) {
        st.fps = frames / secs;
        st.mbps = bytes * 8 / secs / 1e6;
      });
      frames = bytes = 0;
      statsStart = Clock::now();
    }
    auto logElapsed = Clock::now() - logStart;
    if (cfg_.logStats && logElapsed >= std::chrono::seconds(5)) {
      double secs = std::chrono::duration<double>(logElapsed).count();
      logf("  %.1f fps, %.2f Mbit/s", logFrames / secs, logBytes * 8 / secs / 1e6);
      logFrames = logBytes = 0;
      logStart = Clock::now();
    }
  }

  alive = false;
  sock.shutdown();
  inputThread.join();
  showClipFiles(nullptr);
  clipXfer.close();   // wakes a paste blocked on the clipboard thread, or a download...
  clipFiles.reset();  // ...so this can stop
  logf("viewer disconnected");
}

}  // namespace rd
