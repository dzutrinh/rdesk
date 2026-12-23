#include "app/tray_icon.h"

#import <AppKit/AppKit.h>
#import <objc/runtime.h>

#include <chrono>

@interface RdeskTrayTarget : NSObject
@property(copy) void (^onPick)(NSInteger);
- (void)pick:(NSMenuItem*)item;
@end

@implementation RdeskTrayTarget
- (void)pick:(NSMenuItem*)item { self.onPick(item.tag); }
@end

namespace rd {
namespace {

NSString* ns(const std::string& s) { return [NSString stringWithUTF8String:s.c_str()] ?: @""; }

// The screen and the pointer of the app's icon in one color; macOS picks it to suit the menu bar.
NSImage* shape() {
  NSImage* image = [NSImage imageWithSize:NSMakeSize(18, 18) flipped:YES drawingHandler:^BOOL(NSRect) {
    NSBezierPath* screen = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(1.25, 2.25, 14.5, 10) xRadius:2.2 yRadius:2.2];
    [screen moveToPoint:NSMakePoint(8.5, 12.25)];
    [screen lineToPoint:NSMakePoint(8.5, 15.5)];
    [screen moveToPoint:NSMakePoint(5.75, 15.5)];
    [screen lineToPoint:NSMakePoint(11.25, 15.5)];
    screen.lineWidth = 1.5;
    screen.lineCapStyle = NSLineCapStyleRound;

    NSPoint outline[] = {{9.9, 5.5}, {15.5, 10.14}, {12.78, 10.54}, {11.26, 12.94}};
    NSBezierPath* pointer = [NSBezierPath bezierPath];
    [pointer appendBezierPathWithPoints:outline count:4];
    [pointer closePath];
    outline[2] = {15.2, 13.1};  // the gap around it also takes away the corner of the screen
    NSBezierPath* gap = [NSBezierPath bezierPath];
    [gap appendBezierPathWithPoints:outline count:4];
    [gap closePath];
    gap.lineJoinStyle = pointer.lineJoinStyle = NSLineJoinStyleRound;
    gap.lineWidth = 3;
    pointer.lineWidth = 0.7;

    CGContextRef context = NSGraphicsContext.currentContext.CGContext;
    CGContextBeginTransparencyLayer(context, nullptr);  // so that the gap erases only the screen
    [NSColor.blackColor set];
    [screen stroke];
    CGContextSetBlendMode(context, kCGBlendModeClear);
    [gap fill];
    [gap stroke];
    CGContextSetBlendMode(context, kCGBlendModeNormal);
    [pointer fill];
    [pointer stroke];
    CGContextEndTransparencyLayer(context);
    return YES;
  }];
  [image setTemplate:YES];
  image.accessibilityDescription = @"rdesk";
  return image;
}

RdeskTrayTarget* gShown;  // while there is an icon

// The user opens rdesk in the Finder while it already runs, for example because the menu bar has no room left
// for the icon. SDL's delegate leaves that to AppKit, which would do nothing about a hidden window.
BOOL onReopen(id, SEL, NSApplication*, BOOL) {
  if (!gShown) return YES;  // what AppKit does by itself
  gShown.onPick(TrayIcon::kOpen);
  return NO;
}

// The pools: SDL's main loop has none around our code, so nothing AppKit returns would ever be freed.
class MacTrayIcon : public TrayIcon {
 public:
  explicit MacTrayIcon(std::function<void(int)> onPick) {
    @autoreleasepool {
      target_ = [RdeskTrayTarget new];
      target_.onPick = ^(NSInteger id) { onPick(static_cast<int>(id)); };
      item_ = [NSStatusBar.systemStatusBar statusItemWithLength:NSVariableStatusItemLength];
      item_.button.image = shape();
      gShown = target_;
      const SEL reopen = @selector(applicationShouldHandleReopen:hasVisibleWindows:);
      class_addMethod([NSApp.delegate class], reopen, reinterpret_cast<IMP>(onReopen),  // once: later calls fail
                      protocol_getMethodDescription(@protocol(NSApplicationDelegate), reopen, NO, YES).types);
    }
  }

  ~MacTrayIcon() override {
    @autoreleasepool {
      gShown = nil;
      [NSStatusBar.systemStatusBar removeStatusItem:item_];
      item_ = nil;
    }
  }

  void setText(const std::string& tooltip, const std::string& text) override {
    @autoreleasepool {
      item_.button.toolTip = ns(tooltip);
      item_.button.title = ns(text);
      item_.button.imagePosition = text.empty() ? NSImageOnly : NSImageLeading;
    }
  }

  void setMenu(const std::vector<Item>& items) override {
    @autoreleasepool {
      NSMenu* menu = [NSMenu new];
      menu.autoenablesItems = NO;
      for (const Item& i : items) {
        if (i.label.empty()) {
          [menu addItem:[NSMenuItem separatorItem]];
          continue;
        }
        NSMenuItem* entry = [menu addItemWithTitle:ns(i.label) action:@selector(pick:) keyEquivalent:@""];
        entry.target = target_;
        entry.tag = i.id;
        entry.enabled = i.id != 0;
      }
      item_.menu = menu;
    }
  }

 private:
  RdeskTrayTarget* target_;
  NSStatusItem* item_;
};

}  // namespace

std::unique_ptr<TrayIcon> TrayIcon::create(std::function<void(int)> onPick) {
  return std::make_unique<MacTrayIcon>(std::move(onPick));
}

const char* TrayIcon::place() { return "menu bar"; }

void TrayIcon::setBackground(bool on) {
  using Clock = std::chrono::steady_clock;
  static bool background = false;
  static Clock::time_point changed;
  if (on == background) return;
  // Removed right after it appeared, the app's icon can stay in the Dock for good (known from Electron).
  if (on && Clock::now() - changed < std::chrono::seconds(1)) return;
  background = on;
  changed = Clock::now();
  @autoreleasepool {
    if (on && NSApp.active) [NSApp hide:nil];  // the next app comes to the front
    [NSApp setActivationPolicy:on ? NSApplicationActivationPolicyAccessory : NSApplicationActivationPolicyRegular];
    if (!on && NSApp.hidden) [NSApp unhideWithoutActivation];
  }
}

}  // namespace rd
