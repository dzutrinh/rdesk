// Clipboard sync on macOS. NSPasteboard doesn't announce changes, so a background
// thread watches its change counter.
#import <AppKit/AppKit.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

#include "common/protocol.h"
#include "host/clipboard.h"

namespace rd {
namespace {

// A change is read one poll after it was noticed: by then the copying app has finished.
constexpr std::chrono::milliseconds kPoll{150};

class MacClipboard final : public Clipboard {
 public:
  ~MacClipboard() override {
    {
      std::lock_guard<std::mutex> lock(mu_);
      stop_ = true;
    }
    cv_.notify_one();
    if (thread_.joinable()) thread_.join();
  }

  bool start(OnChange onChange) override {
    onChange_ = std::move(onChange);
    seen_ = noticed_ = NSPasteboard.generalPasteboard.changeCount;  // don't send what was there before
    thread_ = std::thread([this] { run(); });
    return true;
  }

  void setText(const std::string& utf8) override {
    {
      std::lock_guard<std::mutex> lock(mu_);
      incoming_ = utf8;
    }
    cv_.notify_one();
  }

 private:
  void run() {
    std::unique_lock<std::mutex> lock(mu_);
    while (!stop_) {
      cv_.wait_for(lock, kPoll, [this] { return stop_ || incoming_; });
      if (stop_) return;
      const auto text = std::exchange(incoming_, std::nullopt);
      lock.unlock();
      @autoreleasepool {
        if (text) write(*text);
        else poll();
      }
      lock.lock();
    }
  }

  // Current clipboard text with "\n" line endings; empty if none.
  static std::string readText() {
    NSPasteboard* board = NSPasteboard.generalPasteboard;
    // Files copied in Finder also offer their names as text. Nobody copied those.
    if ([board.types containsObject:NSPasteboardTypeFileURL]) return {};
    NSData* utf8 = [[board stringForType:NSPasteboardTypeString] dataUsingEncoding:NSUTF8StringEncoding
                                                              allowLossyConversion:YES];
    if (!utf8.length) return {};
    return toLf(std::string(static_cast<const char*>(utf8.bytes), utf8.length));
  }

  void poll() {
    const NSInteger count = NSPasteboard.generalPasteboard.changeCount;
    if (count == seen_) return;
    if (count != noticed_) { noticed_ = count; return; }
    seen_ = count;
    const std::string text = readText();
    if (text.empty() || text == synced_) return;  // the viewer already has it
    synced_ = text;
    onChange_(text);
  }

  void write(const std::string& text) {
    if (text != readText()) {  // rewriting identical text would drop its formatting
      NSString* s = [[NSString alloc] initWithBytes:text.data()
                                             length:text.size()
                                           encoding:NSUTF8StringEncoding];
      if (!s) return;
      NSPasteboard* board = NSPasteboard.generalPasteboard;
      seen_ = noticed_ = [board clearContents];
      [board setString:s forType:NSPasteboardTypeString];
    }
    synced_ = text;
  }

  std::thread thread_;
  OnChange onChange_;
  std::mutex mu_;
  std::condition_variable cv_;
  bool stop_ = false;
  std::optional<std::string> incoming_;  // from the viewer, not yet on the clipboard

  // Used by the background thread only.
  NSInteger seen_ = 0, noticed_ = 0;  // change counts: handled / waiting for the app to finish
  std::string synced_;                // text both sides have; never echoed back
};

}  // namespace

std::unique_ptr<Clipboard> Clipboard::create() { return std::make_unique<MacClipboard>(); }

}  // namespace rd
