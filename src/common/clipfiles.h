// Files on the OS clipboard (platform part; see clip_transfer.h).
// Windows: clipfiles_win.cpp. Elsewhere create() returns nullptr for now
// (macOS plan: detect file URLs on NSPasteboard; to paste, download first
// into a temp folder and put those file URLs on the pasteboard).
#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "common/clip_transfer.h"

namespace rd {

class ClipFiles {
 public:
  struct Callbacks {
    // Files were copied locally (not by us). Runs on the clipboard thread.
    std::function<void(const std::vector<std::filesystem::path>&)> onCopy;
    // Opens a remote file when something pastes it. Any thread.
    ClipTransfer::Opener open;
    std::function<void(const std::string&)> log;
  };

  static std::unique_ptr<ClipFiles> create();  // nullptr: not supported here
  virtual ~ClipFiles() = default;              // takes our files off the clipboard

  virtual bool start(Callbacks cb) = 0;
  // Puts the peer's files on the local clipboard as virtual files. Any thread.
  virtual void offer(uint32_t listId, const std::vector<ClipEntry>& entries) = 0;
};

}  // namespace rd
