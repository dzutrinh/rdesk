// Clipboard sync on macOS. NSPasteboard doesn't announce changes, so a timer watches its
// change counter.
//
// NSPasteboard crashes when two threads use it at once. In the GUI, SDL uses it on the
// main thread, so there everything here that touches it runs on the main queue. rdesk-host
// has no event loop to serve that queue, but no other user of the pasteboard either: it
// uses a queue of its own.
#import <AppKit/AppKit.h>

#include <atomic>
#include <memory>
#include <utility>

#include "common/protocol.h"
#include "host/clipboard.h"

namespace rd {
namespace {

// A change is read one poll after it was noticed: by then the copying app has finished.
constexpr uint64_t kPollNs = 150 * NSEC_PER_MSEC;

// Shared with the queued blocks, which may outlive the MacClipboard.
struct Sync {
  dispatch_queue_t own = dispatch_queue_create("rdesk.clipboard", DISPATCH_QUEUE_SERIAL);
  dispatch_queue_t board = NSApp ? dispatch_get_main_queue() : own;
  Clipboard::OnChange onChange;  // called on `own`
  std::atomic<bool> stopped{false};

  // Used on `board` only.
  NSInteger seen = 0, noticed = 0;  // change counts: handled / waiting for the app to finish
  std::string synced;               // text both sides have; never echoed back
};

// Current clipboard text with "\n" line endings; empty if none.
std::string readText() {
  NSPasteboard* board = NSPasteboard.generalPasteboard;
  // Files copied in Finder also offer their names as text. Nobody copied those.
  if ([board.types containsObject:NSPasteboardTypeFileURL]) return {};
  NSData* utf8 = [[board stringForType:NSPasteboardTypeString] dataUsingEncoding:NSUTF8StringEncoding
                                                            allowLossyConversion:YES];
  if (!utf8.length) return {};
  return toLf(std::string(static_cast<const char*>(utf8.bytes), utf8.length));
}

void poll(std::shared_ptr<Sync> s) {
  const NSInteger count = NSPasteboard.generalPasteboard.changeCount;
  if (count == s->seen) return;
  if (count != s->noticed) { s->noticed = count; return; }
  s->seen = count;
  const std::string text = readText();
  if (text.empty() || text == s->synced) return;  // the viewer already has it
  s->synced = text;
  dispatch_async(s->own, ^{  // sending can block, which the GUI's main thread must not
    if (!s->stopped) s->onChange(text);
  });
}

void write(Sync& s, const std::string& text) {
  if (text != readText()) {  // rewriting identical text would drop its formatting
    NSString* str = [[NSString alloc] initWithBytes:text.data()
                                             length:text.size()
                                           encoding:NSUTF8StringEncoding];
    if (!str) return;
    NSPasteboard* board = NSPasteboard.generalPasteboard;
    s.seen = s.noticed = [board clearContents];
    [board setString:str forType:NSPasteboardTypeString];
  }
  s.synced = text;
}

class MacClipboard final : public Clipboard {
 public:
  ~MacClipboard() override {
    if (!timer_) return;
    sync_->stopped = true;
    dispatch_source_cancel(timer_);
    // Wait for a text that is being sent. Never wait for `board` here: the main thread may
    // itself be waiting for this session to end.
    dispatch_sync(sync_->own, ^{});
  }

  bool start(OnChange onChange) override {
    const auto s = sync_;
    s->onChange = std::move(onChange);
    dispatch_async(s->board, ^{  // don't send what was there before
      s->seen = s->noticed = NSPasteboard.generalPasteboard.changeCount;
    });
    timer_ = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, s->board);
    dispatch_source_set_timer(timer_, dispatch_time(DISPATCH_TIME_NOW, kPollNs), kPollNs, kPollNs / 10);
    dispatch_source_set_event_handler(timer_, ^{
      @autoreleasepool {
        if (!s->stopped) poll(s);
      }
    });
    dispatch_activate(timer_);
    return true;
  }

  void setText(const std::string& utf8) override {
    const auto s = sync_;
    const std::string text = utf8;
    dispatch_async(s->board, ^{
      @autoreleasepool {
        if (!s->stopped) write(*s, text);
      }
    });
  }

 private:
  const std::shared_ptr<Sync> sync_ = std::make_shared<Sync>();
  dispatch_source_t timer_ = nil;
};

}  // namespace

std::unique_ptr<Clipboard> Clipboard::create() { return std::make_unique<MacClipboard>(); }

}  // namespace rd
