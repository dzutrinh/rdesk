// The viewer side as a reusable component: connects to a host, decodes its
// screen into an SDL texture, and forwards mouse/keyboard/clipboard/files.
// Used by the rdesk-viewer CLI and the rdesk GUI.
//
// Threads: connect() may run on a worker thread (it blocks on the network and
// the password hash). Everything marked "UI thread" must run on the thread
// that owns the SDL window and renderer. Destroy the session before the renderer.
#pragma once
#include <SDL3/SDL.h>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "common/net.h"
#include "common/protocol.h"
#include "common/secure.h"
#include "common/video.h"

namespace rd {

class FileSender;

struct ViewerConfig {
  std::string host;
  uint16_t port = kDefaultPort;
  std::string password;
  bool viewOnly = false;   // don't send mouse/keyboard
  bool clipboard = true;   // sync clipboard text
  bool logStats = false;   // log fps/bitrate/decode time every 5 s
};

struct ViewerStats {
  double fps = 0, mbps = 0, decodeMs = 0;
};

class ViewerSession {
 public:
  using Log = std::function<void(const std::string&)>;  // called from any thread

  // SDL user events this session posts (event.user.code). Register after SDL_Init.
  enum EventCode : Sint32 { kFrame = 1, kClipboard = 2, kStatus = 3, kEnded = 4 };
  static Uint32 sdlEventType();

  explicit ViewerSession(Log log);
  ~ViewerSession();
  ViewerSession(const ViewerSession&) = delete;
  ViewerSession& operator=(const ViewerSession&) = delete;

  // Connects, authenticates and starts receiving. Blocking; any thread.
  bool connect(const ViewerConfig& cfg, std::string& err);
  void disconnect();
  bool active() const { return active_; }
  std::string endReason() const;

  int remoteWidth() const { return remoteW_; }
  int remoteHeight() const { return remoteH_; }
  Codec codec() const { return codec_; }
  ViewerStats stats() const;
  std::string statusLine() const;  // latest file-transfer status
  void setViewOnly(bool v);
  bool viewOnly() const { return viewOnly_; }
  void sendFile(const std::string& utf8Path);

  // ---- UI thread ----
  // Returns true if the event was consumed. Pointer events are forwarded only
  // when `pointerAllowed` and over the picture; keys only when `keyboardAllowed`.
  bool handleEvent(const SDL_Event& ev, bool pointerAllowed, bool keyboardAllowed);
  // Uploads a new frame and applies host clipboard text. True if the picture changed.
  bool update(SDL_Renderer* r);
  // Draws the remote screen letterboxed into `area` (window coordinates).
  void render(SDL_Renderer* r, const SDL_FRect& area);
  bool saveSnapshot(const std::string& path);
  void releaseInput();  // sends key/button releases (e.g. on focus loss)

 private:
  void receiveLoop();
  void post(Sint32 code);
  void send(Msg m, const Writer& w);
  bool toRemote(float x, float y, uint16_t& nx, uint16_t& ny) const;

  Log log_;
  ViewerConfig cfg_;
  std::unique_ptr<Socket> sock_;
  std::unique_ptr<SecureChannel> chan_;
  std::unique_ptr<FileSender> files_;
  std::thread recv_;
  std::atomic<bool> active_{false};
  std::atomic<bool> viewOnly_{false};
  bool closing_ = false;
  int remoteW_ = 0, remoteH_ = 0;
  Codec codec_ = Codec::H264;

  mutable std::mutex mu_;  // guards everything below
  bool isYuv_ = false, fresh_ = false;
  std::vector<uint8_t> bgra_;
  YuvFrame yuv_;
  int frameW_ = 0, frameH_ = 0;
  std::string clipPending_;
  bool clipFresh_ = false;
  std::string status_, endReason_;
  ViewerStats stats_;

  // UI thread only
  SDL_Texture* tex_ = nullptr;
  int texW_ = 0, texH_ = 0;
  bool texYuv_ = false;
  SDL_FRect dst_{};          // where the picture was last drawn
  bool clipInit_ = false;
  std::string clipSynced_;   // text both sides have; never echoed back
  std::set<int> keysDown_;
  unsigned buttonsDown_ = 0;
};

// Makes render coordinates equal window coordinates (HiDPI / Retina).
void matchRenderScaleToWindow(SDL_Window* w, SDL_Renderer* r);

}  // namespace rd
