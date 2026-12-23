#include "viewer/viewer_session.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>

#include "common/paths.h"

#include "common/jpeg.h"
#include "viewer/file_sender.h"
#include "viewer/menu_keys.h"

using Clock = std::chrono::steady_clock;

namespace rd {

Uint32 ViewerSession::sdlEventType() {
  static Uint32 type = SDL_RegisterEvents(1);
  return type;
}

void matchRenderScaleToWindow(SDL_Window* w, SDL_Renderer* r) {
  int ww = 0, wh = 0, pw = 0, ph = 0;
  SDL_GetWindowSize(w, &ww, &wh);
  SDL_GetRenderOutputSize(r, &pw, &ph);
  if (ww > 0 && wh > 0) SDL_SetRenderScale(r, float(pw) / ww, float(ph) / wh);
}

ViewerSession::ViewerSession(Log log) : log_(std::move(log)) { sdlEventType(); }

ViewerSession::~ViewerSession() {
  disconnect();
  keepCmdKeysFromMenu(nullptr);
  restoreLocalCursor();
  if (localCur_) SDL_DestroyCursor(localCur_);
  if (curTex_) SDL_DestroyTexture(curTex_);
  if (tex_) SDL_DestroyTexture(tex_);
}

void ViewerSession::post(Sint32 code) {
  SDL_Event ev{};
  ev.type = sdlEventType();
  ev.user.code = code;
  SDL_PushEvent(&ev);
}

std::string ViewerSession::endReason() const {
  std::lock_guard<std::mutex> lock(mu_);
  return endReason_;
}

ViewerStats ViewerSession::stats() const {
  std::lock_guard<std::mutex> lock(mu_);
  return stats_;
}

std::string ViewerSession::statusLine() const {
  std::lock_guard<std::mutex> lock(mu_);
  return status_;
}

void ViewerSession::setViewOnly(bool v) {
  if (v) {
    releaseInput();
    pointerOver_ = false;
  }
  viewOnly_ = v;
}

void ViewerSession::setSwapKeys(bool v) {
  releaseInput();  // keys held now were pressed under the old rule
  swapKeys_ = v;
}

void ViewerSession::sendFile(const std::string& utf8Path) {
  if (files_) files_->enqueue(utf8Path);
}

bool ViewerSession::connect(const ViewerConfig& cfg, std::string& err) {
  disconnect();
  cfg_ = cfg;
  viewOnly_ = cfg.viewOnly;
  sock_ = std::make_unique<Socket>(Socket::connectTo(cfg.host, cfg.port, err));
  if (!sock_->valid()) return false;

  chan_ = std::make_unique<SecureChannel>(*sock_);
  switch (chan_->connectViewer(cfg.password)) {
    case SecureChannel::Auth::Ok: break;
    case SecureChannel::Auth::BadPassword: err = "wrong password"; return false;
    case SecureChannel::Auth::VersionMismatch: err = "the host runs an incompatible rdesk version"; return false;
    case SecureChannel::Auth::ProtocolError: err = "handshake failed (connection closed?)"; return false;
  }

  Msg type;
  std::vector<uint8_t> payload;
  if (!chan_->recvMessage(type, payload)) { err = "connection closed by host"; return false; }
  uint32_t w = 0, h = 0, codecId = 0, features = 0;
  Reader r(payload);
  if (type != Msg::Welcome || !r.get(w) || !r.get(h) || !r.get(codecId) || !r.get(features) ||
      codecId > static_cast<uint32_t>(Codec::H264)) {
    err = "unexpected reply from host";
    return false;
  }
  remoteW_ = static_cast<int>(w);
  remoteH_ = static_cast<int>(h);
  codec_ = static_cast<Codec>(codecId);
  const bool hostUsesCmd = features & kFeatureCmdKey;
  const bool weUseCmd = std::strcmp(SDL_GetPlatform(), "macOS") == 0;
  keysDiffer_ = hostUsesCmd != weUseCmd;
  swapKeys_ = cfg.swapKeys;

  files_ = std::make_unique<FileSender>(*chan_, [this](const std::string& line) {
    if (log_) log_(line);
    {
      std::lock_guard<std::mutex> lock(mu_);
      status_ = line;
    }
    post(kStatus);
  });
  // Files on the clipboard, both ways, if the host allows file transfer and this OS
  // has them (--pull-dir works everywhere).
  const bool hostAllows = features & kFeatureClipFiles;
  if (hostAllows && cfg.clipboard) clipFiles_ = ClipFiles::create();
  const bool clipFilesOk = clipFiles_ || (hostAllows && !cfg.pullDir.empty());
  clipXfer_ = std::make_unique<ClipTransfer>(*chan_, "host", clipFilesOk, log_);
  clipXfer_->setListHandler(
      [this](uint32_t id, const std::vector<ClipEntry>& entries) { onRemoteFiles(id, entries); });
  if (clipFiles_) {
    ClipFiles::Callbacks cb;
    ClipTransfer* x = clipXfer_.get();
    cb.onCopy = [x](const std::vector<std::filesystem::path>& paths) { x->announce(paths); };
    cb.open = clipXfer_->opener();
    cb.log = log_;
    if (!clipFiles_->start(cb)) clipFiles_.reset();
  }
  {
    std::lock_guard<std::mutex> lock(mu_);
    endReason_.clear();
    status_.clear();
    fresh_ = clipFresh_ = false;
    curVisible_ = curShapeFresh_ = false;
    curDirty_ = true;
  }
  closing_ = false;
  active_ = true;
  recv_ = std::thread([this] { receiveLoop(); });
  if (log_) {
    char line[160];
    std::snprintf(line, sizeof line, "connected to %s (encrypted): %dx%d, %s", cfg.host.c_str(),
                  remoteW_, remoteH_, codec_ == Codec::H264 ? "H.264" : "JPEG");
    log_(line);
  }
  return true;
}

void ViewerSession::disconnect() {
  closing_ = true;
  if (sock_) sock_->shutdown();
  if (recv_.joinable()) recv_.join();
  if (clipXfer_) clipXfer_->close();  // wakes pastes blocked on the clipboard thread
  clipFiles_.reset();
  if (pullThread_.joinable()) pullThread_.join();
  clipXfer_.reset();
  files_.reset();  // before the channel it uses
  chan_.reset();
  sock_.reset();
  active_ = false;
  keysDown_.clear();
  buttonsDown_ = 0;
}

void ViewerSession::send(Msg m, const Writer& w) {
  if (chan_ && active_) chan_->sendMessage(m, w.data());
}

void ViewerSession::receiveLoop() {
  JpegDecoder jpeg;
  H264Decoder h264;
  std::string err;
  bool ok = codec_ != Codec::H264 || h264.open(err);

  std::vector<uint8_t> payload, bgra;
  YuvFrame yuv;
  Msg type;
  auto lastKeyRequest = Clock::now() - std::chrono::seconds(1);
  uint64_t frames = 0, bytes = 0, logFrames = 0, logBytes = 0, keyframes = 0;
  double decodeMs = 0, logDecodeMs = 0, maxDecodeMs = 0;
  auto statsStart = Clock::now(), logStart = Clock::now();

  while (ok && chan_->recvMessage(type, payload)) {
    if (clipXfer_->handle(type, payload)) continue;
    Reader r(payload);
    if (type == Msg::FileAck) {
      uint32_t id = 0;
      uint64_t written = 0;
      if (r.get(id) && r.get(written)) files_->onAck(id, written);
      continue;
    }
    if (type == Msg::FileResult) {
      uint32_t id = 0;
      uint8_t st = 0;
      if (r.get(id) && r.get(st) && st <= static_cast<uint8_t>(FileStatus::Failed))
        files_->onResult(id, static_cast<FileStatus>(st),
                         std::string(reinterpret_cast<const char*>(r.rest()), r.remaining()));
      continue;
    }
    if (type == Msg::Clipboard) {
      uint32_t fmt = 0;
      if (cfg_.clipboard && r.get(fmt) && fmt == static_cast<uint32_t>(ClipFormat::Text) &&
          r.remaining() <= kMaxClipboardBytes) {
        {
          std::lock_guard<std::mutex> lock(mu_);
          clipPending_.assign(reinterpret_cast<const char*>(r.rest()), r.remaining());
          clipFresh_ = true;
        }
        post(kClipboard);
      }
      continue;
    }
    if (type == Msg::CursorPos) {
      uint16_t nx = 0, ny = 0;
      uint8_t visible = 0;
      if (r.get(nx) && r.get(ny) && r.get(visible)) {
        {
          std::lock_guard<std::mutex> lock(mu_);
          curNx_ = nx;
          curNy_ = ny;
          curVisible_ = visible != 0;
          curDirty_ = true;
        }
        post(kCursor);
      }
      continue;
    }
    if (type == Msg::CursorShape) {
      uint16_t cw = 0, ch = 0, hx = 0, hy = 0;
      if (r.get(cw) && r.get(ch) && r.get(hx) && r.get(hy) && cw > 0 && ch > 0 &&
          cw <= kMaxCursorSize && ch <= kMaxCursorSize && hx < cw && hy < ch &&
          r.remaining() == size_t(cw) * ch * 4) {
        {
          std::lock_guard<std::mutex> lock(mu_);
          curW_ = cw;
          curH_ = ch;
          curHotX_ = hx;
          curHotY_ = hy;
          curPixels_.assign(r.rest(), r.rest() + r.remaining());
          curShapeFresh_ = curDirty_ = true;
        }
        post(kCursor);
      }
      continue;
    }
    uint32_t w = 0, h = 0;
    if (!r.get(w) || !r.get(h)) continue;

    auto t0 = Clock::now();
    bool got = false;
    if (type == Msg::Video && codec_ == Codec::H264) {
      uint8_t flags = 0;
      if (!r.get(flags)) continue;
      if (flags & 1) ++keyframes;
      int res = h264.decode(r.rest(), r.remaining(), yuv);
      if (res < 0 && Clock::now() - lastKeyRequest >= std::chrono::seconds(1)) {
        chan_->sendMessage(Msg::KeyframeRequest, nullptr, 0);  // resync on the next IDR
        lastKeyRequest = Clock::now();
      }
      got = res > 0;
    } else if (type == Msg::Frame && codec_ == Codec::Jpeg) {
      int dw, dh;
      got = jpeg.decode(r.rest(), r.remaining(), bgra, dw, dh);
    } else {
      continue;
    }
    double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    ++frames;
    ++logFrames;
    bytes += payload.size();
    logBytes += payload.size();
    decodeMs += ms;
    logDecodeMs += ms;
    maxDecodeMs = std::max(maxDecodeMs, ms);

    if (got) {
      {
        std::lock_guard<std::mutex> lock(mu_);
        isYuv_ = codec_ == Codec::H264;
        if (isYuv_) {
          std::swap(yuv_, yuv);
          frameW_ = yuv_.width;
          frameH_ = yuv_.height;
        } else {
          bgra_.swap(bgra);
          frameW_ = static_cast<int>(w);
          frameH_ = static_cast<int>(h);
        }
        fresh_ = true;
      }
      post(kFrame);
    }

    auto elapsed = Clock::now() - statsStart;
    if (elapsed >= std::chrono::seconds(1)) {
      double secs = std::chrono::duration<double>(elapsed).count();
      std::lock_guard<std::mutex> lock(mu_);
      stats_.fps = frames / secs;
      stats_.mbps = bytes * 8 / secs / 1e6;
      stats_.decodeMs = frames ? decodeMs / frames : 0;
      frames = bytes = 0;
      decodeMs = 0;
      statsStart = Clock::now();
    }
    auto logElapsed = Clock::now() - logStart;
    if (cfg_.logStats && log_ && logElapsed >= std::chrono::seconds(5)) {
      double secs = std::chrono::duration<double>(logElapsed).count();
      char line[160];
      std::snprintf(line, sizeof line,
                    "  %.1f fps, %.2f Mbit/s, decode avg %.1f ms / max %.1f ms, %llu keyframes",
                    logFrames / secs, logBytes * 8 / secs / 1e6,
                    logFrames ? logDecodeMs / logFrames : 0.0, maxDecodeMs,
                    static_cast<unsigned long long>(keyframes));
      log_(line);
      logFrames = logBytes = keyframes = 0;
      logDecodeMs = maxDecodeMs = 0;
      logStart = Clock::now();
    }
  }

  {
    std::lock_guard<std::mutex> lock(mu_);
    endReason_ = !ok ? err : closing_ ? "disconnected" : "the host closed the connection";
  }
  active_ = false;
  post(kEnded);
}

void ViewerSession::onRemoteFiles(uint32_t listId, const std::vector<ClipEntry>& entries) {
  size_t files = 0;
  uint64_t total = 0;
  for (const auto& e : entries)
    if (!e.folder) { ++files; total += e.size; }
  char line[160];
  std::snprintf(line, sizeof line, "host copied %zu file(s), %.1f MB: paste to receive", files, total / 1e6);
  if (log_) log_(line);
  {
    std::lock_guard<std::mutex> lock(mu_);
    status_ = line;
  }
  post(kStatus);
  if (clipFiles_) clipFiles_->offer(listId, entries);
  if (!cfg_.pullDir.empty() && !pulling_.exchange(true)) {
    if (pullThread_.joinable()) pullThread_.join();
    pullThread_ = std::thread([this, listId, entries] { pullAll(listId, entries); });
  }
}

// --pull-dir: fetch a whole list into a folder (what a paste does, minus the
// OS clipboard). Paths were sanitized by ClipTransfer; never overwrites.
void ViewerSession::pullAll(uint32_t listId, std::vector<ClipEntry> entries) {
  namespace fs = std::filesystem;
  ClipTransfer::Opener open = clipXfer_->opener();
  const fs::path root = pathFromUtf8(cfg_.pullDir);
  size_t ok = 0, failed = 0;
  for (uint32_t i = 0; i < entries.size() && !closing_; ++i) {
    const fs::path target = root / pathFromUtf8(entries[i].path);
    std::error_code ec;
    if (entries[i].folder) { fs::create_directories(target, ec); continue; }
    fs::create_directories(target.parent_path(), ec);
    if (fs::exists(target, ec)) { if (log_) log_("pull: exists, skipped " + entries[i].path); ++failed; continue; }
    auto reader = open(listId, i);
    std::ofstream out(target, std::ios::binary);
    if (!reader || !out) { if (log_) log_("pull: cannot start " + entries[i].path); ++failed; continue; }
    std::vector<char> buf(64 << 10);
    long long n;
    while ((n = reader->read(buf.data(), buf.size())) > 0) out.write(buf.data(), n);
    out.close();
    if (n < 0 || !out) {
      fs::remove(target, ec);
      if (log_) log_("pull: failed " + entries[i].path + ": " + reader->error());
      ++failed;
    } else {
      ++ok;
    }
  }
  if (log_) log_("pull: " + std::to_string(ok) + " file(s) saved, " + std::to_string(failed) + " failed");
  pulling_ = false;
}

bool ViewerSession::toRemote(float x, float y, uint16_t& nx, uint16_t& ny) const {
  if (dst_.w <= 1 || dst_.h <= 1) return false;
  float fx = (x - dst_.x) / dst_.w, fy = (y - dst_.y) / dst_.h;
  if (fx < 0 || fy < 0 || fx >= 1 || fy >= 1) return false;
  nx = static_cast<uint16_t>(std::lround(fx * 65535.0f));
  ny = static_cast<uint16_t>(std::lround(fy * 65535.0f));
  return true;
}

// The key to press on the host. Between a Mac and a PC, Cmd (the Windows key on a PC) and Ctrl
// trade places, so that a shortcut typed the way this computer does it works on the other.
uint16_t ViewerSession::remoteKey(int scancode) const {
  if (keysDiffer_ && swapKeys_) {
    switch (scancode) {
      case SDL_SCANCODE_LCTRL: return SDL_SCANCODE_LGUI;
      case SDL_SCANCODE_RCTRL: return SDL_SCANCODE_RGUI;
      case SDL_SCANCODE_LGUI: return SDL_SCANCODE_LCTRL;
      case SDL_SCANCODE_RGUI: return SDL_SCANCODE_RCTRL;
      default: break;
    }
  }
  return static_cast<uint16_t>(scancode);
}

void ViewerSession::releaseInput() {
  for (int sc : keysDown_) {
    Writer w;
    w.put(remoteKey(sc)).put<uint8_t>(0);
    send(Msg::Key, w);
  }
  keysDown_.clear();
  for (uint8_t b = 1; b <= 5; ++b)
    if (buttonsDown_ & (1u << b)) {
      Writer w;
      w.put(b).put<uint8_t>(0);
      send(Msg::MouseButton, w);
    }
  buttonsDown_ = 0;
}

bool ViewerSession::handleEvent(const SDL_Event& ev, bool pointerAllowed, bool keyboardAllowed) {
  if (ev.type == sdlEventType()) {
    if (ev.user.code != kClipboard) return false;  // frames/status/end: for the app
    std::lock_guard<std::mutex> lock(mu_);
    if (clipFresh_) {  // host -> local clipboard
      clipFresh_ = false;
      clipSynced_ = clipPending_;
      char* cur = SDL_GetClipboardText();  // skip rewriting identical text
      if (toLf(cur ? cur : "") != clipPending_) SDL_SetClipboardText(clipPending_.c_str());
      SDL_free(cur);
      if (cfg_.logStats && log_) log_("  clipboard <- host (" + std::to_string(clipPending_.size()) + " bytes)");
    }
    return true;
  }
  if (!active_) return false;

  switch (ev.type) {
    case SDL_EVENT_DROP_FILE:
      if (ev.drop.data) sendFile(ev.drop.data);
      return true;
    case SDL_EVENT_CLIPBOARD_UPDATE: {  // local clipboard -> host
      if (!cfg_.clipboard || ev.clipboard.owner || !clipInit_ || !SDL_HasClipboardText()) return false;
      char* raw = SDL_GetClipboardText();
      std::string text = toLf(raw ? raw : "");
      SDL_free(raw);
      if (!text.empty() && text != clipSynced_ && text.size() <= kMaxClipboardBytes) {
        clipSynced_ = text;
        Writer w;
        w.put(static_cast<uint32_t>(ClipFormat::Text)).bytes(text.data(), text.size());
        send(Msg::Clipboard, w);
        if (cfg_.logStats && log_) log_("  clipboard -> host (" + std::to_string(text.size()) + " bytes)");
      }
      return false;
    }
    case SDL_EVENT_WINDOW_FOCUS_LOST:
      releaseInput();  // no stuck Ctrl/Alt on the host
      return false;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
      pointerOver_ = false;
      return false;
    case SDL_EVENT_MOUSE_MOTION: {
      uint16_t ignx, igny;
      pointerOver_ = !viewOnly_ && pointerAllowed && toRemote(ev.motion.x, ev.motion.y, ignx, igny);
      break;
    }
    default: break;
  }
  if (viewOnly_) return false;

  uint16_t nx, ny;
  switch (ev.type) {
    case SDL_EVENT_MOUSE_MOTION:
      if (!pointerAllowed || !toRemote(ev.motion.x, ev.motion.y, nx, ny)) return false;
      { Writer w; w.put(nx).put(ny); send(Msg::MouseMove, w); }
      return true;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
      if (!pointerAllowed || !toRemote(ev.button.x, ev.button.y, nx, ny)) return false;
      { Writer w; w.put(nx).put(ny); send(Msg::MouseMove, w); }
      { Writer w; w.put<uint8_t>(ev.button.button).put<uint8_t>(1); send(Msg::MouseButton, w); }
      buttonsDown_ |= 1u << ev.button.button;
      return true;
    case SDL_EVENT_MOUSE_BUTTON_UP:  // always release what we pressed
      if (!(buttonsDown_ & (1u << ev.button.button))) return false;
      { Writer w; w.put<uint8_t>(ev.button.button).put<uint8_t>(0); send(Msg::MouseButton, w); }
      buttonsDown_ &= ~(1u << ev.button.button);
      return true;
    case SDL_EVENT_MOUSE_WHEEL: {
      if (!pointerAllowed || !toRemote(ev.wheel.mouse_x, ev.wheel.mouse_y, nx, ny)) return false;
      float sign = ev.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.0f : 1.0f;
      Writer w;
      w.put(static_cast<int16_t>(std::lround(ev.wheel.x * 120 * sign)))
          .put(static_cast<int16_t>(std::lround(ev.wheel.y * 120 * sign)));
      send(Msg::MouseWheel, w);
      return true;
    }
    case SDL_EVENT_KEY_DOWN:
      if (!keyboardAllowed) return false;
      { Writer w; w.put(remoteKey(ev.key.scancode)).put<uint8_t>(1); send(Msg::Key, w); }
      keysDown_.insert(ev.key.scancode);
      return true;
    case SDL_EVENT_KEY_UP:
      if (!keysDown_.erase(ev.key.scancode)) return false;  // release only what we pressed
      { Writer w; w.put(remoteKey(ev.key.scancode)).put<uint8_t>(0); send(Msg::Key, w); }
      return true;
    default:
      return false;
  }
}

bool ViewerSession::update(SDL_Renderer* r) {
  if (!clipInit_) {  // don't push what was on the clipboard before connecting
    clipInit_ = true;
    if (char* cur = SDL_GetClipboardText()) {
      clipSynced_ = toLf(cur);
      SDL_free(cur);
    }
  }
  bool changed = false, newShape = false;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (curDirty_) {
      curDirty_ = false;
      changed = true;
      uiCurVisible_ = curVisible_;
      uiCurNx_ = curNx_;
      uiCurNy_ = curNy_;
      if (curShapeFresh_) {
        curShapeFresh_ = false;
        newShape = true;
        uiCurW_ = curW_;
        uiCurH_ = curH_;
        uiHotX_ = curHotX_;
        uiHotY_ = curHotY_;
        uiCurPixels_ = curPixels_;
      }
    }
    if (fresh_) {
      fresh_ = false;
      if (!tex_ || texW_ != frameW_ || texH_ != frameH_ || texYuv_ != isYuv_) {
        if (tex_) SDL_DestroyTexture(tex_);
        texW_ = frameW_;
        texH_ = frameH_;
        texYuv_ = isYuv_;
        SDL_PropertiesID props = SDL_CreateProperties();
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER,
                              texYuv_ ? SDL_PIXELFORMAT_IYUV : SDL_PIXELFORMAT_ARGB8888);
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_STREAMING);
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, texW_);
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, texH_);
        if (texYuv_)  // must match the encoder: BT.709, limited range
          SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_COLORSPACE_NUMBER, SDL_COLORSPACE_BT709_LIMITED);
        tex_ = SDL_CreateTextureWithProperties(r, props);
        SDL_DestroyProperties(props);
      }
      if (tex_) {
        if (texYuv_)
          SDL_UpdateYUVTexture(tex_, nullptr, yuv_.y.data(), yuv_.pitchY, yuv_.u.data(), yuv_.pitchUV,
                               yuv_.v.data(), yuv_.pitchUV);
        else
          SDL_UpdateTexture(tex_, nullptr, bgra_.data(), texW_ * 4);
        changed = true;
      }
    }
  }
  if (newShape) {
    if (curTex_) SDL_DestroyTexture(curTex_);
    // ARGB8888 is B,G,R,A in memory on little-endian machines: the wire order.
    curTex_ = SDL_CreateTexture(r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, uiCurW_, uiCurH_);
    if (curTex_) {
      SDL_UpdateTexture(curTex_, nullptr, uiCurPixels_.data(), uiCurW_ * 4);
      SDL_SetTextureBlendMode(curTex_, SDL_BLENDMODE_BLEND);
      SDL_SetTextureScaleMode(curTex_, SDL_SCALEMODE_LINEAR);
    }
    if (localCur_) localCurScale_ = 0;  // rebuild the local cursor too
  }
  SDL_Window* window = SDL_GetRenderWindow(r);
  applyLocalCursor(SDL_GetWindowPixelDensity(window));
  keepCmdKeysFromMenu(active_ && !viewOnly_ ? window : nullptr);
  return changed;
}

float ViewerSession::cursorScale() const {
  if (texW_ <= 0 || dst_.w <= 1) return 1.0f;
  return std::clamp(dst_.w / texW_, 0.6f, 4.0f);  // follow the picture, but stay usable
}

void ViewerSession::restoreLocalCursor() {
  if (localMode_ == LocalCursor::None) return;
  SDL_SetCursor(SDL_GetDefaultCursor());
  SDL_ShowCursor();
  localMode_ = LocalCursor::None;
}

void ViewerSession::applyLocalCursor(float density) {
  if (!active_ || !pointerOver_ || viewOnly_ || uiCurPixels_.empty()) {
    restoreLocalCursor();
    return;
  }
  if (!uiCurVisible_) {  // e.g. a video player hid it
    if (localMode_ != LocalCursor::Hidden) SDL_HideCursor();
    localMode_ = LocalCursor::Hidden;
    return;
  }
  const float scale = cursorScale();
  bool rebuilt = false;
  if (!localCur_ || std::fabs(scale - localCurScale_) > 0.05f || density != localCurDensity_) {
    SDL_Surface* src = SDL_CreateSurfaceFrom(uiCurW_, uiCurH_, SDL_PIXELFORMAT_ARGB8888,
                                             uiCurPixels_.data(), uiCurW_ * 4);
    if (!src) return;
    const int w = std::max(1, int(std::lround(uiCurW_ * scale)));
    const int h = std::max(1, int(std::lround(uiCurH_ * scale)));
    SDL_Surface* scaled = (w == uiCurW_ && h == uiCurH_) ? src : SDL_ScaleSurface(src, w, h, SDL_SCALEMODE_LINEAR);
    if (scaled && density > 1) {  // Retina: `scaled` sets the size, this version is the one shown
      SDL_Surface* sharp = SDL_ScaleSurface(src, int(std::lround(w * density)), int(std::lround(h * density)),
                                            SDL_SCALEMODE_LINEAR);
      if (sharp) SDL_AddSurfaceAlternateImage(scaled, sharp);
      SDL_DestroySurface(sharp);
    }
    SDL_Cursor* c = scaled ? SDL_CreateColorCursor(scaled, std::min(w - 1, int(uiHotX_ * scale)),
                                                   std::min(h - 1, int(uiHotY_ * scale)))
                           : nullptr;
    if (scaled && scaled != src) SDL_DestroySurface(scaled);
    SDL_DestroySurface(src);
    if (!c) return;
    if (localMode_ == LocalCursor::Custom) SDL_SetCursor(c);  // before freeing the one in use
    if (localCur_) SDL_DestroyCursor(localCur_);
    localCur_ = c;
    localCurScale_ = scale;
    localCurDensity_ = density;
    rebuilt = true;
  }
  if (localMode_ != LocalCursor::Custom || rebuilt) {
    SDL_SetCursor(localCur_);
    SDL_ShowCursor();
  }
  localMode_ = LocalCursor::Custom;
}

void ViewerSession::render(SDL_Renderer* r, const SDL_FRect& area) {
  if (!tex_ || area.w <= 0 || area.h <= 0) { dst_ = SDL_FRect{}; return; }
  float scale = std::min(area.w / texW_, area.h / texH_);
  dst_.w = texW_ * scale;
  dst_.h = texH_ * scale;
  dst_.x = area.x + (area.w - dst_.w) / 2;
  dst_.y = area.y + (area.h - dst_.h) / 2;
  SDL_RenderTexture(r, tex_, nullptr, &dst_);

  if (curTex_ && uiCurVisible_ && localMode_ == LocalCursor::None) {
    const float s = cursorScale();
    SDL_FRect c{dst_.x + uiCurNx_ / 65536.0f * dst_.w - uiHotX_ * s,
                dst_.y + uiCurNy_ / 65536.0f * dst_.h - uiHotY_ * s, uiCurW_ * s, uiCurH_ * s};
    SDL_RenderTexture(r, curTex_, nullptr, &c);
  }
}

bool ViewerSession::saveSnapshot(const std::string& path) {
  std::lock_guard<std::mutex> lock(mu_);
  std::vector<uint8_t> bgra;
  if (isYuv_) {
    if (!yuvToBgra(yuv_, bgra)) return false;
  } else {
    bgra = bgra_;
  }
  if (bgra.empty()) return false;
  JpegEncoder enc(92);
  if (!enc.encode(bgra.data(), frameW_, frameH_, frameW_ * 4)) return false;
  FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return false;
  std::fwrite(enc.data(), 1, enc.size(), f);
  std::fclose(f);
  return true;
}

}  // namespace rd
