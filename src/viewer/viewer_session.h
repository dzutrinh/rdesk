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

#include "common/clip_transfer.h"
#include "common/clipfiles.h"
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
  bool swapKeys = true;    // Cmd <-> Ctrl, when only one of the two computers is a Mac
  uint64_t pasteLimit = kPasteLimit;  // files copied on the host: see ClipFiles::Callbacks
  bool canAsk = false;                // the app shows copiedFiles() and its buttons
  bool logStats = false;   // log fps/bitrate/decode time every 5 s
  std::string pullDir;     // if set, save files copied on the host here (scripts, tests)
};

struct ViewerStats {
  double fps = 0, mbps = 0, decodeMs = 0;
};

class ViewerSession {
 public:
  using Log = std::function<void(const std::string&)>;  // called from any thread

  // SDL user events this session posts (event.user.code). Register after SDL_Init.
  enum EventCode : Sint32 { kFrame = 1, kClipboard = 2, kStatus = 3, kEnded = 4, kCursor = 5 };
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
  // Only one of the two computers is a Mac, so Cmd and Ctrl can trade places.
  bool keysDiffer() const { return keysDiffer_; }
  void setSwapKeys(bool v);  // UI thread
  bool swapKeys() const { return swapKeys_; }
  void sendFile(const std::string& utf8Path);

  // ---- UI thread ----
  // Files copied on the host, where they must be downloaded before they can be pasted.
  ClipFiles::Download copiedFiles() const { return clipFiles_ ? clipFiles_->download() : ClipFiles::Download{}; }
  void downloadCopied() { if (clipFiles_) clipFiles_->startDownload(); }
  void dismissCopied() { if (clipFiles_) clipFiles_->cancelDownload(); }
  // Returns true if the event was consumed. Pointer events are forwarded only
  // when `pointerAllowed` and over the picture; keys only when `keyboardAllowed`.
  bool handleEvent(const SDL_Event& ev, bool pointerAllowed, bool keyboardAllowed);
  // Uploads a new frame and cursor, and sets the local mouse cursor. True if
  // the picture or the remote cursor changed (redraw).
  bool update(SDL_Renderer* r);
  // Draws the remote screen letterboxed into `area` (window coordinates),
  // with the remote cursor on top when it isn't the local one.
  void render(SDL_Renderer* r, const SDL_FRect& area);
  // True while the local pointer is over the picture and shows the remote
  // cursor shape: the app must not change the mouse cursor meanwhile.
  bool localCursorActive() const { return localMode_ != LocalCursor::None; }
  bool saveSnapshot(const std::string& path);
  void releaseInput();  // sends key/button releases (e.g. on focus loss)

 private:
  void receiveLoop();
  void onRemoteFiles(uint32_t listId, const std::vector<ClipEntry>& entries);
  void pullAll(uint32_t listId, std::vector<ClipEntry> entries);
  void post(Sint32 code);
  void report(const std::string& line);  // log and status line; any thread
  void send(Msg m, const Writer& w);
  bool toRemote(float x, float y, uint16_t& nx, uint16_t& ny) const;
  uint16_t remoteKey(int scancode) const;
  float cursorScale() const;
  void applyLocalCursor(float density);  // window pixels per unit: 2 on Retina, 1 on Windows
  void restoreLocalCursor();

  Log log_;
  ViewerConfig cfg_;
  std::unique_ptr<Socket> sock_;
  std::unique_ptr<SecureChannel> chan_;
  std::unique_ptr<FileSender> files_;
  std::unique_ptr<ClipTransfer> clipXfer_;
  std::unique_ptr<ClipFiles> clipFiles_;
  std::thread pullThread_;
  std::atomic<bool> pulling_{false};
  std::thread recv_;
  std::atomic<bool> active_{false};
  std::atomic<bool> viewOnly_{false};
  std::atomic<bool> closing_{false};
  int remoteW_ = 0, remoteH_ = 0;
  Codec codec_ = Codec::H264;
  bool keysDiffer_ = false, swapKeys_ = true;

  mutable std::mutex mu_;  // guards everything below
  bool isYuv_ = false, fresh_ = false;
  std::vector<uint8_t> bgra_;
  YuvFrame yuv_;
  int frameW_ = 0, frameH_ = 0;
  std::string clipPending_;
  bool clipFresh_ = false;
  std::string status_, endReason_;
  ViewerStats stats_;
  bool curVisible_ = false, curDirty_ = false, curShapeFresh_ = false;
  uint16_t curNx_ = 0, curNy_ = 0;
  int curW_ = 0, curH_ = 0, curHotX_ = 0, curHotY_ = 0;
  std::vector<uint8_t> curPixels_;

  // UI thread only
  SDL_Texture* tex_ = nullptr;
  int texW_ = 0, texH_ = 0;
  bool texYuv_ = false;
  SDL_FRect dst_{};          // where the picture was last drawn
  bool clipInit_ = false;
  std::string clipSynced_;   // text both sides have; never echoed back
  // Remote cursor, UI-thread copies. While controlling with the pointer over
  // the picture, the local cursor takes the remote shape (no lag); otherwise
  // the remote cursor is drawn at the remote position.
  enum class LocalCursor { None, Custom, Hidden };
  SDL_Texture* curTex_ = nullptr;
  SDL_Cursor* localCur_ = nullptr;
  float localCurScale_ = 0, localCurDensity_ = 0;
  LocalCursor localMode_ = LocalCursor::None;
  bool pointerOver_ = false;
  bool uiCurVisible_ = false;
  uint16_t uiCurNx_ = 0, uiCurNy_ = 0;
  int uiCurW_ = 0, uiCurH_ = 0, uiHotX_ = 0, uiHotY_ = 0;
  std::vector<uint8_t> uiCurPixels_;
  std::set<int> keysDown_;
  unsigned buttonsDown_ = 0;
};

// Makes render coordinates equal window coordinates (HiDPI / Retina).
void matchRenderScaleToWindow(SDL_Window* w, SDL_Renderer* r);

}  // namespace rd
