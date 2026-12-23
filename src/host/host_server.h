// The host side as a reusable component: listens for viewers, authenticates
// them, streams the screen and applies their input, clipboard and files.
// Used by the rdesk-host CLI and the rdesk GUI. Runs on its own threads.
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

#include "common/clipfiles.h"
#include "common/discovery.h"
#include "common/net.h"
#include "common/protocol.h"
#include "common/secure.h"

namespace rd {

struct HostConfig {
  uint16_t port = kDefaultPort;
  std::string password;   // required
  int fps = 30;
  Codec codec = Codec::H264;
  int quality = 70;       // JPEG only
  int bitrateKbps = 0;    // H.264; 0 = automatic
  std::string encoder;    // H.264; empty = best available
  bool viewOnly = false;  // ignore remote mouse/keyboard/clipboard/files
  bool clipboard = true;
  bool files = true;
  std::string filesDir;   // UTF-8; empty = Downloads/rdesk
  uint64_t pasteLimit = kPasteLimit;  // files copied on the viewer: see ClipFiles::Callbacks
  bool canAsk = false;                // the app shows copiedFiles() and its buttons
  bool announce = true;   // other computers on the network can list this one (HostFinder)
  bool logStats = false;  // log fps/bitrate every 5 s
};

struct HostStatus {
  enum class State { Stopped, Listening, Connected } state = State::Stopped;
  std::string peer;       // "ip:port" while connected
  int width = 0, height = 0;
  std::string video;      // e.g. "H.264 (h264_nvenc, 8777 kbps)"
  double fps = 0, mbps = 0;
  void sessionEnded() { peer.clear(); video.clear(); width = height = 0; fps = mbps = 0; }

  // As long as it is sharing:
  std::string filesDir;   // where received files go (UTF-8)
  std::string warning;    // what doesn't work and how to fix it (several lines), or empty
  std::string name;       // how other computers list this one; empty if they can't
  uint64_t id = 0;        // its FoundHost::id
};

// A random 8-character password without look-alike characters (~40 bits).
std::string randomPassword();

class HostServer {
 public:
  using Log = std::function<void(const std::string&)>;  // called from worker threads

  explicit HostServer(Log log);
  ~HostServer();
  HostServer(const HostServer&) = delete;
  HostServer& operator=(const HostServer&) = delete;

  // Binds the port and starts accepting. Fails if already running, or if the OS
  // doesn't let this process capture the screen (`err` then says what to do).
  bool start(const HostConfig& cfg, std::string& err);
  void stop();        // ends any session and stops listening; blocks briefly
  void disconnect();  // ends the current session but keeps listening
  bool running() const { return running_; }
  HostStatus status() const;

  // Files copied on the viewer, where they must be downloaded before they can be pasted.
  ClipFiles::Download copiedFiles() const;
  void downloadCopied();
  void dismissCopied();

 private:
  void acceptLoop();
  void openFilesFolder();
  void serveViewer(Socket& sock);
  void logf(const char* fmt, ...);
  void setStatus(const std::function<void(HostStatus&)>& f);

  Log log_;
  HostConfig cfg_;
  PasswordSecret secret_{};
  Socket listener_;
  HostAnnouncer announcer_;
  std::thread thread_;
  std::atomic<bool> running_{false};
  int failures_ = 0;  // consecutive wrong passwords

  mutable std::mutex mu_;
  std::condition_variable cv_;  // interrupts the backoff wait on stop()
  HostStatus status_;
  Socket* session_ = nullptr;   // current viewer socket, for disconnect()
  ClipFiles* clipFiles_ = nullptr;  // of the current session
};

}  // namespace rd
