// Screen capture with ScreenCaptureKit (macOS 12.3+). Needs the Screen Recording permission.
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <IOKit/pwr_mgt/IOPMLib.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include <chrono>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <utility>
#include <vector>

#include "host/capture.h"
#include "host/permission_mac.h"

using Result = rd::ScreenCapture::Result;

// ScreenCaptureKit pushes frames on its own queue. The sink keeps the newest one
// until grab() asks for it, and remembers whether the stream has ended.
@interface RdFrameSink : NSObject <SCStreamOutput, SCStreamDelegate>
// Waits up to timeoutMs. On NewFrame the caller owns *frame.
- (Result)take:(CVPixelBufferRef*)frame timeoutMs:(int)timeoutMs;
@end

@implementation RdFrameSink {
  std::mutex _mu;
  std::condition_variable _cv;
  CVPixelBufferRef _latest;
  bool _ended;
  bool _endedByUser;
}

- (void)dealloc {
  CVPixelBufferRelease(_latest);
}

- (void)stream:(SCStream*)stream
    didOutputSampleBuffer:(CMSampleBufferRef)sample
                   ofType:(SCStreamOutputType)type {
  if (type != SCStreamOutputTypeScreen) return;
  @autoreleasepool {
    // Samples also arrive while nothing changes; those are marked idle and have no image.
    CFArrayRef list = CMSampleBufferGetSampleAttachmentsArray(sample, false);
    if (!list || CFArrayGetCount(list) == 0) return;
    NSDictionary* info = (__bridge NSDictionary*)CFArrayGetValueAtIndex(list, 0);
    const NSInteger status = [info[SCStreamFrameInfoStatus] integerValue];
    if (status != SCFrameStatusComplete && status != SCFrameStatusStarted) return;
    CVPixelBufferRef frame = CMSampleBufferGetImageBuffer(sample);
    if (!frame) return;

    CVPixelBufferRetain(frame);
    {
      std::lock_guard<std::mutex> lock(_mu);
      std::swap(frame, _latest);
    }
    _cv.notify_one();
    CVPixelBufferRelease(frame);  // the previous frame, if grab() never took it
  }
}

- (void)stream:(SCStream*)stream didStopWithError:(NSError*)error {
  {
    std::lock_guard<std::mutex> lock(_mu);
    _ended = true;
    _endedByUser = [error.domain isEqualToString:SCStreamErrorDomain] &&
                   error.code == SCStreamErrorUserStopped;
  }
  _cv.notify_one();
}

- (Result)take:(CVPixelBufferRef*)frame timeoutMs:(int)timeoutMs {
  std::unique_lock<std::mutex> lock(_mu);
  _cv.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] { return _latest || _ended; });
  if (_ended) return _endedByUser ? Result::Stopped : Result::Lost;
  if (!_latest) return Result::NoChange;
  *frame = _latest;
  _latest = nullptr;
  return Result::NewFrame;
}

@end

namespace rd {
namespace {

std::string errorText(const char* what, NSError* e) {
  std::string s = std::string(what) + " failed";
  if (e) s += ": " + std::string(e.localizedDescription.UTF8String) + " (" + std::to_string(e.code) + ")";
  return s;
}

// ScreenCaptureKit answers within about 0.3 s, but it can lose a reply for good
// when another app starts capturing at the same moment. The host then retries.
bool waitFor(dispatch_semaphore_t done) {
  return dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC)) == 0;
}

struct Display {
  CGDirectDisplayID id = kCGNullDirectDisplay;
  long width = 0, height = 0;  // physical pixels
  bool operator==(const Display&) const = default;
};

// Asks the window server each time (about 0.1 ms), so the answer is never stale.
Display mainDisplay() {
  Display d;
  d.id = CGMainDisplayID();
  CGDisplayModeRef mode = CGDisplayCopyDisplayMode(d.id);
  if (!mode) return d;
  // Bounds are in points and follow rotation; the mode knows the pixels per point.
  const double scale = static_cast<double>(CGDisplayModeGetPixelWidth(mode)) /
                       static_cast<double>(CGDisplayModeGetWidth(mode));
  CGDisplayModeRelease(mode);
  const CGSize points = CGDisplayBounds(d.id).size;
  d.width = std::lround(points.width * scale);
  d.height = std::lround(points.height * scale);
  return d;
}

class SckCapture final : public ScreenCapture {
 public:
  ~SckCapture() override {
    @autoreleasepool {
      if (stream_) {
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        [stream_ stopCaptureWithCompletionHandler:^(NSError*) { dispatch_semaphore_signal(done); }];
        waitFor(done);
      }
      if (awake_) [NSProcessInfo.processInfo endActivity:awake_];
    }
  }

  bool init(std::string& err) override {
    @autoreleasepool {
      // A sleeping display can't be captured: wake it, and keep it on until the viewer leaves.
      static IOPMAssertionID activity = kIOPMNullAssertionID;
      IOPMAssertionDeclareUserActivity(CFSTR("rdesk viewer connected"), kIOPMUserActiveLocal, &activity);
      awake_ = [NSProcessInfo.processInfo
          beginActivityWithOptions:NSActivityUserInitiated | NSActivityIdleDisplaySleepDisabled
                            reason:@"rdesk viewer connected"];

      display_ = mainDisplay();
      if (display_.width <= 0 || display_.height <= 0) { err = "no main display"; return false; }

      dispatch_semaphore_t done = dispatch_semaphore_create(0);
      __block SCShareableContent* content = nil;
      __block NSError* error = nil;
      [SCShareableContent getShareableContentWithCompletionHandler:^(SCShareableContent* c, NSError* e) {
        content = c;
        error = e;
        dispatch_semaphore_signal(done);
      }];
      if (!waitFor(done)) { err = "SCShareableContent timed out"; return false; }
      if (!content) { err = errorText("SCShareableContent", error); return false; }

      SCDisplay* display = nil;
      for (SCDisplay* d in content.displays)
        if (d.displayID == display_.id) display = d;
      if (!display) { err = "main display can't be captured (asleep?)"; return false; }

      SCStreamConfiguration* cfg = [[SCStreamConfiguration alloc] init];
      cfg.width = static_cast<size_t>(display_.width);
      cfg.height = static_cast<size_t>(display_.height);
      cfg.pixelFormat = kCVPixelFormatType_32BGRA;
      cfg.colorSpaceName = kCGColorSpaceSRGB;        // the viewer assumes sRGB; Macs are usually P3
      cfg.minimumFrameInterval = CMTimeMake(1, 60);  // the host never sends faster than this
      cfg.showsCursor = NO;                          // the viewer shows its own cursor

      SCContentFilter* filter = [[SCContentFilter alloc] initWithDisplay:display excludingWindows:@[]];
      sink_ = [[RdFrameSink alloc] init];
      SCStream* stream = [[SCStream alloc] initWithFilter:filter configuration:cfg delegate:sink_];
      NSError* outputError = nil;
      if (![stream addStreamOutput:sink_
                              type:SCStreamOutputTypeScreen
                sampleHandlerQueue:dispatch_queue_create("rdesk.capture", DISPATCH_QUEUE_SERIAL)
                             error:&outputError]) {
        err = errorText("addStreamOutput", outputError);
        return false;
      }

      [stream startCaptureWithCompletionHandler:^(NSError* e) {
        error = e;
        dispatch_semaphore_signal(done);
      }];
      const bool answered = waitFor(done);
      if (!answered || error) {
        [stream stopCaptureWithCompletionHandler:nil];
        err = answered ? errorText("startCapture", error) : "startCapture timed out";
        return false;
      }
      stream_ = stream;
      return true;
    }
  }

  Result grab(int timeoutMs, FrameView& out) override {
    @autoreleasepool {
      // After a resolution or main-display change the stream keeps running, but
      // scales the new screen into the old size. Start over instead.
      if (!stream_ || mainDisplay() != display_) return Result::Lost;

      CVPixelBufferRef frame = nullptr;
      const Result r = [sink_ take:&frame timeoutMs:timeoutMs];
      if (r != Result::NewFrame) return r;

      const bool locked = CVPixelBufferLockBaseAddress(frame, kCVPixelBufferLock_ReadOnly) == kCVReturnSuccess;
      if (locked) {
        const auto* p = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddress(frame));
        const size_t pitch = CVPixelBufferGetBytesPerRow(frame);
        const size_t height = CVPixelBufferGetHeight(frame);
        pixels_.assign(p, p + pitch * height);
        CVPixelBufferUnlockBaseAddress(frame, kCVPixelBufferLock_ReadOnly);

        out.bgra = pixels_.data();
        out.width = static_cast<int>(CVPixelBufferGetWidth(frame));
        out.height = static_cast<int>(height);
        out.pitch = static_cast<int>(pitch);
      }
      CVPixelBufferRelease(frame);
      return locked ? Result::NewFrame : Result::Error;
    }
  }

 private:
  Display display_;
  SCStream* stream_ = nil;
  RdFrameSink* sink_ = nil;
  id<NSObject> awake_ = nil;
  std::vector<uint8_t> pixels_;
};

}  // namespace

std::unique_ptr<ScreenCapture> ScreenCapture::create() { return std::make_unique<SckCapture>(); }

bool ScreenCapture::checkAccess(std::string& err) {
  // The request shows the system prompt the first time and adds the app to the list in Settings.
  if (CGPreflightScreenCaptureAccess() || CGRequestScreenCaptureAccess()) return true;
  err = "Screen Recording permission is missing, so this screen can't be shared.\n"
        "  1. Open System Settings > Privacy & Security > Screen & System Audio Recording.\n"
        "  2. Turn it on for " + permissionApp() + ".\n"
        "  3. Quit and reopen that app, then start rdesk-host again.";
  return false;
}

}  // namespace rd
