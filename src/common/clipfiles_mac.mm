// Files on the macOS pasteboard.
//
// Copy: NSPasteboard doesn't announce changes, so a timer watches its change counter, as in
// clipboard_mac.mm. The paths of files copied in Finder go to onCopy.
//
// Paste: Finder can only paste files that are on this Mac already. So the peer's files are
// downloaded into a temporary folder, and then go on the pasteboard like any others. Up to
// `pasteLimit` bytes that starts by itself; more waits for startDownload().
#import <AppKit/AppKit.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>

#include "common/clipfiles.h"
#include "common/pasteboard_mac.h"
#include "common/paths.h"

namespace fs = std::filesystem;

namespace rd {
namespace {

using Clock = std::chrono::steady_clock;
using State = ClipFiles::Download::State;

constexpr uint64_t kSpaceMargin = 64ull << 20;  // keep 64 MiB free

// Marks files that rdesk put on the pasteboard; the value is the folder they are in. No rdesk
// announces those: with two sessions on one Mac they would go back and forth for ever.
NSPasteboardType const kReceived = @"rdesk.received-files";

struct Job {  // one list from the peer
  uint32_t listId = 0;
  std::vector<ClipEntry> entries;
  ClipTotal total;
  bool asked = false;  // the user clicked, and wants the files however long it takes
  std::atomic<bool> cancelled{false};
  std::atomic<uint64_t> done{0};
  NSInteger changeCount = 0;    // of the pasteboard, when the download was wanted
  Clock::time_point began;
  fs::path dir;                 // the downloaded files
  std::vector<fs::path> items;  // what is directly in `dir`: this gets pasted
};

// Shared with the queued blocks, which may outlive the MacClipFiles.
struct Shared {
  const dispatch_queue_t board = pasteboardQueue();
  // For everything that can block. All callbacks run on these two; the destructor waits for them.
  const dispatch_queue_t own = dispatch_queue_create("rdesk.clipfiles", DISPATCH_QUEUE_SERIAL);
  const dispatch_queue_t loads = dispatch_queue_create("rdesk.clipfiles.loads", DISPATCH_QUEUE_SERIAL);
  ClipFiles::Callbacks cb;
  std::atomic<bool> stopped{false};

  // Used on `board` only.
  NSInteger seen = 0, noticed = 0;  // change counts: handled / waiting for the app to finish
  std::string onBoard;              // folder of the received files that are on the pasteboard

  std::mutex mu;  // guards everything below
  std::shared_ptr<Job> job;
  State state = State::None;
  Clock::time_point since;
  std::string error;

  void set(State s) { state = s; since = Clock::now(); }
};

void say(std::shared_ptr<Shared> s, std::string line) {
  dispatch_async(s->own, ^{
    if (!s->stopped) s->cb.log(line);
  });
}

// ---- the folders with downloaded files -----------------------------------------

// Private to this user, and on the volume of the home folder: a paste there takes no extra space.
// macOS itself removes what is left in it after three days.
fs::path downloadsRoot() { return fs::path(NSTemporaryDirectory().fileSystemRepresentation) / "rdesk-clip"; }

void touch(const fs::path& dir) {
  std::error_code ec;
  fs::last_write_time(dir, fs::file_time_type::clock::now(), ec);
}

// Removes what earlier downloads left, but not the files on the pasteboard, `inUse`. A paste to a
// slow disk may still be reading files that left the pasteboard: they stay an hour longer.
void sweep(const std::string& inUse) {
  std::error_code ec;
  for (fs::directory_iterator it(downloadsRoot(), ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code e2;
    const auto age = fs::file_time_type::clock::now() - fs::last_write_time(it->path(), e2);
    if (!e2 && age > std::chrono::hours(1) && it->path() != inUse) fs::remove_all(it->path(), e2);
  }
}

void discard(std::shared_ptr<Shared> s, fs::path dir) {
  dispatch_async(s->own, ^{
    std::error_code ec;
    fs::remove_all(dir, ec);
  });
}

// ---- downloading, on `loads` -----------------------------------------------------

// Files called the same can be copied together, from different folders: "name (1).txt".
fs::path unusedName(const fs::path& p) {
  std::error_code ec;
  fs::path name = p;
  for (int i = 1; fs::exists(name, ec); ++i)
    name = p.parent_path() / (p.stem().string() + " (" + std::to_string(i) + ")" + p.extension().string());
  return name;
}

bool download(Job& job, const ClipTransfer::Opener& open, std::string& err) {
  if (job.cancelled) return false;
  std::error_code ec;
  fs::create_directories(downloadsRoot(), ec);
  std::string dir = (downloadsRoot() / "XXXXXX").string();
  if (!mkdtemp(dir.data())) { err = "cannot create a temporary folder"; return false; }
  job.dir = dir;
  const uint64_t space = fs::space(job.dir, ec).available;
  if (ec || space < kSpaceMargin || job.total.bytes > space - kSpaceMargin) {
    err = "not enough disk space";
    return false;
  }

  auto touched = Clock::now();
  const auto onData = [&](size_t n) {
    job.done += n;
    if (Clock::now() - touched > std::chrono::minutes(1)) {  // keeps other sessions' sweep() away
      touch(job.dir);
      touched = Clock::now();
    }
    return !job.cancelled;
  };
  for (uint32_t i = 0; i < job.entries.size() && !job.cancelled; ++i) {
    const ClipEntry& e = job.entries[i];
    const fs::path target = job.dir / pathFromUtf8(e.path);  // sanitized by ClipTransfer
    fs::create_directories(e.folder ? target : target.parent_path(), ec);
    if (ec) { err = e.path + ": " + ec.message(); return false; }
    if (!e.folder && !pullFile(open, job.listId, i, unusedName(target), err, onData)) {
      err = e.path + ": " + err;
      return false;
    }
  }
  job.items.clear();
  for (fs::directory_iterator it(job.dir, ec), end; !ec && it != end; it.increment(ec))
    job.items.push_back(it->path());
  std::sort(job.items.begin(), job.items.end());
  return !job.cancelled;
}

// Puts the files on the pasteboard, unless something was copied since the download was wanted:
// then that is what the user expects to paste. `replace`: the user clicked, so do it anyway.
void deliver(std::shared_ptr<Shared> s, std::shared_ptr<Job> job, bool replace) {
  dispatch_async(s->board, ^{
    @autoreleasepool {
      std::lock_guard<std::mutex> lock(s->mu);
      if (s->stopped || s->job != job) return discard(s, job->dir);
      NSPasteboard* board = NSPasteboard.generalPasteboard;
      if (!replace && board.changeCount != job->changeCount) {
        if (job->asked) {
          s->set(State::Held);
          return say(s, job->total.text() + ": downloaded, but something else was copied meanwhile");
        }
        s->job = nullptr;
        s->set(State::None);
        discard(s, job->dir);
        return say(s, job->total.text() + ": dropped, something else was copied meanwhile");
      }
      NSMutableArray<NSURL*>* urls = [NSMutableArray array];
      for (const fs::path& p : job->items) {
        std::error_code ec;
        [urls addObject:[NSURL fileURLWithFileSystemRepresentation:p.c_str()
                                                       isDirectory:fs::is_directory(p, ec)
                                                     relativeToURL:nil]];
      }
      touch(s->onBoard);
      touch(job->dir);
      s->seen = s->noticed = [board clearContents];
      [board writeObjects:urls];
      [board addTypes:@[ kReceived ] owner:nil];
      [board setString:@(job->dir.c_str()) forType:kReceived];
      s->onBoard = job->dir;
      s->set(State::Ready);
      say(s, job->total.text() + ": ready to paste");
    }
  });
}

void load(std::shared_ptr<Shared> s, std::shared_ptr<Job> job) {
  std::string err;
  if (download(*job, s->cb.open, err)) return deliver(s, job, false);
  std::error_code ec;
  if (!job->dir.empty()) fs::remove_all(job->dir, ec);
  {
    std::lock_guard<std::mutex> lock(s->mu);
    if (s->job != job) return;  // cancelled, or replaced by a newer list
    s->error = err;
    s->set(State::Failed);
  }
  if (!s->stopped) s->cb.log("download failed: " + err);
}

// ---- on the pasteboard's queue ------------------------------------------------------

std::string receivedFolder() {
  return [NSPasteboard.generalPasteboard stringForType:kReceived].UTF8String ?: "";
}

void begin(std::shared_ptr<Shared> s, std::shared_ptr<Job> job) {
  dispatch_async(s->board, ^{
    @autoreleasepool {
      if (s->stopped) return;
      job->changeCount = NSPasteboard.generalPasteboard.changeCount;
      const std::string inUse = receivedFolder();
      dispatch_async(s->loads, ^{
        if (s->stopped) return;
        sweep(inUse);
        load(s, job);
      });
    }
  });
}

void poll(std::shared_ptr<Shared> s) {
  NSPasteboard* board = NSPasteboard.generalPasteboard;
  const NSInteger count = board.changeCount;
  if (count == s->seen) return;
  if (count != s->noticed) { s->noticed = count; return; }  // next time the copying app has finished
  s->seen = count;
  if (!s->onBoard.empty()) touch(s->onBoard);  // from now on sweep() counts
  s->onBoard = receivedFolder();
  if (!s->onBoard.empty()) return;  // another rdesk session received these

  std::vector<fs::path> paths;
  for (NSURL* url in [board readObjectsForClasses:@[ NSURL.class ]
                                          options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}])
    if (NSURL* file = url.filePathURL)  // Finder's URLs hold an ID; nil if the file is gone
      paths.emplace_back(file.fileSystemRepresentation);
  if (paths.empty()) return;
  dispatch_async(s->own, ^{  // walks through folders and sends
    if (!s->stopped) s->cb.onCopy(paths);
  });
}

// ----------------------------------------------------------------------------------------

class MacClipFiles final : public ClipFiles {
 public:
  ~MacClipFiles() override {
    if (!timer_) return;
    const auto s = s_;
    dispatch_source_cancel(timer_);
    dispatch_sync(s->loads, ^{
      s->stopped = true;
    });
    {
      std::lock_guard<std::mutex> lock(s->mu);
      if (s->state == State::Held) discard(s, s->job->dir);
    }
    dispatch_sync(s->own, ^{});
  }

  bool start(Callbacks cb) override {
    const auto s = s_;
    s->cb = std::move(cb);
    dispatch_async(s->board, ^{
      @autoreleasepool {
        s->seen = s->noticed = NSPasteboard.generalPasteboard.changeCount;  // not what was there before
        const std::string inUse = s->onBoard = receivedFolder();
        dispatch_async(s->own, ^{
          sweep(inUse);
        });
      }
    });
    timer_ = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, s->board);
    dispatch_source_set_timer(timer_, dispatch_time(DISPATCH_TIME_NOW, kPasteboardPollNs),
                              kPasteboardPollNs, kPasteboardPollNs / 10);
    dispatch_source_set_event_handler(timer_, ^{
      @autoreleasepool {
        if (!s->stopped) poll(s);
      }
    });
    dispatch_activate(timer_);
    return true;
  }

  void offer(uint32_t listId, const std::vector<ClipEntry>& entries) override {
    const auto job = std::make_shared<Job>();
    job->listId = listId;
    job->entries = entries;
    job->total = clipTotal(entries);
    job->began = Clock::now();
    const bool now = job->total.bytes <= s_->cb.pasteLimit;
    {
      std::lock_guard<std::mutex> lock(s_->mu);
      forget();
      s_->job = job;
      s_->set(now ? State::Running : State::Waiting);
    }
    if (now) begin(s_, job);
  }

  std::string offerHint(uint64_t bytes) const override {
    if (bytes <= s_->cb.pasteLimit) return "downloading";
    const std::string limit = "more than " + std::to_string(s_->cb.pasteLimit / 1'000'000) + " MB";
    return s_->cb.canAsk ? limit + ", click Download to receive them"
                         : "not downloaded, " + limit + " (see --paste-limit)";
  }

  Download download() const override {
    std::lock_guard<std::mutex> lock(s_->mu);
    Download d;
    d.state = s_->state;
    if (!s_->job) return d;
    d.total = s_->job->total;
    d.done = s_->job->done;
    d.seconds = std::chrono::duration<double>(Clock::now() - s_->since).count();
    d.took = std::chrono::duration<double>(s_->since - s_->job->began).count();
    d.error = s_->error;
    return d;
  }

  void startDownload() override {
    std::shared_ptr<Job> job;
    bool here = false;
    {
      std::lock_guard<std::mutex> lock(s_->mu);
      here = s_->state == State::Held;
      if (!here && s_->state != State::Waiting && s_->state != State::Failed) return;
      job = s_->job;
      job->asked = true;
      if (!here) {
        job->done = 0;
        job->began = Clock::now();
        s_->set(State::Running);
      }
    }
    if (here) deliver(s_, job, true);
    else begin(s_, job);
  }

  void cancelDownload() override {
    std::lock_guard<std::mutex> lock(s_->mu);
    if (s_->state == State::Running) say(s_, "download cancelled");
    forget();
  }

 private:
  void forget() {  // `mu` is held. Files on the pasteboard stay there.
    if (!s_->job) return;
    s_->job->cancelled = true;
    if (s_->state == State::Held) discard(s_, s_->job->dir);
    s_->job = nullptr;
    s_->set(State::None);
  }

  const std::shared_ptr<Shared> s_ = std::make_shared<Shared>();
  dispatch_source_t timer_ = nil;
};

}  // namespace

std::unique_ptr<ClipFiles> ClipFiles::create() { return std::make_unique<MacClipFiles>(); }

bool ClipFiles::textIsFileNames() {
  return [NSPasteboard.generalPasteboard.types containsObject:NSPasteboardTypeFileURL];
}

}  // namespace rd
