// Files on the OS clipboard (platform part; see clip_transfer.h).
// Windows: clipfiles_win.cpp. macOS: clipfiles_mac.mm. Elsewhere create() returns nullptr.
//
// Windows fetches the peer's files when something pastes them. macOS can only paste files it
// already has, so there offer() downloads them first; large ones wait for startDownload().
#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "common/clip_transfer.h"

namespace rd {

constexpr uint64_t kPasteLimit = 200'000'000;  // bytes; see Callbacks::pasteLimit

class ClipFiles {
 public:
  struct Callbacks {
    // Files were copied locally (not by us). Runs on the clipboard thread.
    std::function<void(const std::vector<std::filesystem::path>&)> onCopy;
    // Opens a remote file when something pastes it. Any thread.
    ClipTransfer::Opener open;
    std::function<void(const std::string&)> log;
    // Only where files are downloaded before they can be pasted: how much without asking, and
    // whether the user can be asked at all (the GUI has a button, the command line doesn't).
    uint64_t pasteLimit = kPasteLimit;
    bool canAsk = false;
  };

  // The peer's files on their way here. Stays None where they are fetched on paste.
  struct Download {
    enum class State {
      None,
      Waiting,  // over the limit: startDownload() or cancelDownload()
      Running,
      Ready,    // on the clipboard
      Held,     // here, but something else was copied meanwhile; startDownload() replaces it
      Failed,   // `error` says why; startDownload() tries again
    } state = State::None;
    ClipTotal total;
    uint64_t done = 0;    // bytes
    double seconds = 0;   // in this state
    double took = 0;      // Ready: how long the download was
    std::string error;
  };

  static std::unique_ptr<ClipFiles> create();  // nullptr: not supported here
  // True if the text on the clipboard is nothing but the names of copied files (macOS adds
  // them). Call it where the clipboard may be used: on the UI thread, if there is one.
  static bool textIsFileNames();

  // Windows: takes our files off the clipboard, they can't be fetched any more. macOS: complete
  // files stay. Call ClipTransfer::close() first, or this waits for a running transfer.
  virtual ~ClipFiles() = default;

  virtual bool start(Callbacks cb) = 0;
  // Makes the peer's files pasteable. Any thread.
  virtual void offer(uint32_t listId, const std::vector<ClipEntry>& entries) = 0;
  // What offer() will do with a list of this size, to complete "the peer copied 3 files: ...".
  virtual std::string offerHint(uint64_t /*bytes*/) const { return "paste to receive"; }

  // Any thread.
  virtual Download download() const { return {}; }
  virtual void startDownload() {}
  virtual void cancelDownload() {}  // also forgets the files, whatever the state
};

}  // namespace rd
