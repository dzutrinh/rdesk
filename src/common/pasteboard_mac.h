// NSPasteboard crashes when two threads use it at once (macOS 27.2), so everything in this
// program that touches it runs on this queue.
#pragma once
#import <AppKit/AppKit.h>

namespace rd {

// In the GUI, SDL uses the pasteboard on the main thread, so there it is the main queue. Never
// wait for it: the main thread may itself be waiting for a session to end. rdesk-host has no
// event loop to serve the main queue, but no SDL either: it uses a queue of its own.
inline dispatch_queue_t pasteboardQueue() {
  static const dispatch_queue_t own = dispatch_queue_create("rdesk.pasteboard", DISPATCH_QUEUE_SERIAL);
  return NSApp ? dispatch_get_main_queue() : own;
}

constexpr uint64_t kPasteboardPollNs = 150 * NSEC_PER_MSEC;

}  // namespace rd
