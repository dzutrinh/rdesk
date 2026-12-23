// Platform-neutral clipboard access for the host.
// Windows: clipboard listener window (clipboard_win.cpp).
// macOS:   NSPasteboard changeCount polling (clipboard_mac.mm, to do).
#pragma once
#include <functional>
#include <memory>
#include <string>

namespace rd {

class Clipboard {
 public:
  // Called on a background thread with the new clipboard text (UTF-8, "\n"
  // line endings) whenever another app changes it. Changes made by setText()
  // are not reported.
  using OnChange = std::function<void(const std::string& utf8)>;

  static std::unique_ptr<Clipboard> create();
  virtual ~Clipboard() = default;

  virtual bool start(OnChange onChange) = 0;
  // Thread-safe; returns immediately (the clipboard is updated asynchronously).
  virtual void setText(const std::string& utf8) = 0;
};

}  // namespace rd
