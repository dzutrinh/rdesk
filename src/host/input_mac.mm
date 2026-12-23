// Input injection with Quartz events (CGEvent). Needs the Accessibility permission.
#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>
#import <IOKit/hidsystem/IOHIDLib.h>
#import <IOKit/hidsystem/IOHIDParameter.h>

#include <array>
#include <bitset>
#include <chrono>
#include <cmath>

#include "host/input.h"
#include "host/permission_mac.h"

namespace rd::input {
namespace {

using Clock = std::chrono::steady_clock;

// USB HID usage -> macOS virtual key code. 0 is a real key (A), so unmapped is 0xFFFF.
constexpr uint16_t kNone = 0xFFFF;

std::array<uint16_t, 256> buildKeyTable() {
  std::array<uint16_t, 256> t;
  t.fill(kNone);
  const uint8_t letters[26] = {
      kVK_ANSI_A, kVK_ANSI_B, kVK_ANSI_C, kVK_ANSI_D, kVK_ANSI_E, kVK_ANSI_F, kVK_ANSI_G,
      kVK_ANSI_H, kVK_ANSI_I, kVK_ANSI_J, kVK_ANSI_K, kVK_ANSI_L, kVK_ANSI_M, kVK_ANSI_N,
      kVK_ANSI_O, kVK_ANSI_P, kVK_ANSI_Q, kVK_ANSI_R, kVK_ANSI_S, kVK_ANSI_T, kVK_ANSI_U,
      kVK_ANSI_V, kVK_ANSI_W, kVK_ANSI_X, kVK_ANSI_Y, kVK_ANSI_Z};
  for (int i = 0; i < 26; ++i) t[0x04 + i] = letters[i];  // A..Z
  const uint8_t digits[10] = {kVK_ANSI_1, kVK_ANSI_2, kVK_ANSI_3, kVK_ANSI_4, kVK_ANSI_5,
                              kVK_ANSI_6, kVK_ANSI_7, kVK_ANSI_8, kVK_ANSI_9, kVK_ANSI_0};
  for (int i = 0; i < 10; ++i) t[0x1E + i] = digits[i];  // 1..9, 0
  t[0x28] = kVK_Return;
  t[0x29] = kVK_Escape;
  t[0x2A] = kVK_Delete;  // Backspace
  t[0x2B] = kVK_Tab;
  t[0x2C] = kVK_Space;
  t[0x2D] = kVK_ANSI_Minus;
  t[0x2E] = kVK_ANSI_Equal;
  t[0x2F] = kVK_ANSI_LeftBracket;
  t[0x30] = kVK_ANSI_RightBracket;
  t[0x31] = kVK_ANSI_Backslash;
  t[0x32] = kVK_ANSI_Backslash;  // non-US #
  t[0x33] = kVK_ANSI_Semicolon;
  t[0x34] = kVK_ANSI_Quote;
  t[0x35] = kVK_ANSI_Grave;
  t[0x36] = kVK_ANSI_Comma;
  t[0x37] = kVK_ANSI_Period;
  t[0x38] = kVK_ANSI_Slash;
  t[0x39] = kVK_CapsLock;
  const uint8_t f1to12[12] = {kVK_F1, kVK_F2, kVK_F3, kVK_F4,  kVK_F5,  kVK_F6,
                              kVK_F7, kVK_F8, kVK_F9, kVK_F10, kVK_F11, kVK_F12};
  for (int i = 0; i < 12; ++i) t[0x3A + i] = f1to12[i];
  t[0x46] = kVK_F13;   // Print Screen (macOS treats a PC keyboard's the same way)
  t[0x47] = kVK_F14;   // Scroll Lock
  t[0x48] = kVK_F15;   // Pause
  t[0x49] = kVK_Help;  // Insert
  t[0x4A] = kVK_Home;
  t[0x4B] = kVK_PageUp;
  t[0x4C] = kVK_ForwardDelete;
  t[0x4D] = kVK_End;
  t[0x4E] = kVK_PageDown;
  t[0x4F] = kVK_RightArrow;
  t[0x50] = kVK_LeftArrow;
  t[0x51] = kVK_DownArrow;
  t[0x52] = kVK_UpArrow;
  t[0x53] = kVK_ANSI_KeypadClear;  // Num Lock
  t[0x54] = kVK_ANSI_KeypadDivide;
  t[0x55] = kVK_ANSI_KeypadMultiply;
  t[0x56] = kVK_ANSI_KeypadMinus;
  t[0x57] = kVK_ANSI_KeypadPlus;
  t[0x58] = kVK_ANSI_KeypadEnter;
  const uint8_t keypad[10] = {kVK_ANSI_Keypad1, kVK_ANSI_Keypad2, kVK_ANSI_Keypad3, kVK_ANSI_Keypad4,
                              kVK_ANSI_Keypad5, kVK_ANSI_Keypad6, kVK_ANSI_Keypad7, kVK_ANSI_Keypad8,
                              kVK_ANSI_Keypad9, kVK_ANSI_Keypad0};
  for (int i = 0; i < 10; ++i) t[0x59 + i] = keypad[i];  // Keypad 1..9, 0
  t[0x63] = kVK_ANSI_KeypadDecimal;
  t[0x64] = kVK_ISO_Section;  // non-US backslash
  t[0x65] = 0x6E;             // Application / Menu (kVK_ContextualMenu, missing from older SDKs)
  t[0x67] = kVK_ANSI_KeypadEquals;
  const uint8_t f13to20[8] = {kVK_F13, kVK_F14, kVK_F15, kVK_F16, kVK_F17, kVK_F18, kVK_F19, kVK_F20};
  for (int i = 0; i < 8; ++i) t[0x68 + i] = f13to20[i];
  t[0xE0] = kVK_Control;
  t[0xE1] = kVK_Shift;
  t[0xE2] = kVK_Option;
  t[0xE3] = kVK_Command;
  t[0xE4] = kVK_RightControl;
  t[0xE5] = kVK_RightShift;
  t[0xE6] = kVK_RightOption;
  t[0xE7] = kVK_RightCommand;
  return t;
}

const std::array<uint16_t, 256> kKeyTable = buildKeyTable();

// Flags for HID usages 0xE0..0xE7: the modifier itself plus its left/right bit.
constexpr CGEventFlags kModifierFlags[8] = {
    kCGEventFlagMaskControl | NX_DEVICELCTLKEYMASK, kCGEventFlagMaskShift | NX_DEVICELSHIFTKEYMASK,
    kCGEventFlagMaskAlternate | NX_DEVICELALTKEYMASK, kCGEventFlagMaskCommand | NX_DEVICELCMDKEYMASK,
    kCGEventFlagMaskControl | NX_DEVICERCTLKEYMASK, kCGEventFlagMaskShift | NX_DEVICERSHIFTKEYMASK,
    kCGEventFlagMaskAlternate | NX_DEVICERALTKEYMASK, kCGEventFlagMaskCommand | NX_DEVICERCMDKEYMASK};

struct Button {
  CGMouseButton number;
  CGEventType down, up, dragged;
};
constexpr Button kButtons[5] = {
    {kCGMouseButtonLeft, kCGEventLeftMouseDown, kCGEventLeftMouseUp, kCGEventLeftMouseDragged},
    {kCGMouseButtonCenter, kCGEventOtherMouseDown, kCGEventOtherMouseUp, kCGEventOtherMouseDragged},
    {kCGMouseButtonRight, kCGEventRightMouseDown, kCGEventRightMouseUp, kCGEventRightMouseDragged},
    {static_cast<CGMouseButton>(3), kCGEventOtherMouseDown, kCGEventOtherMouseUp, kCGEventOtherMouseDragged},
    {static_cast<CGMouseButton>(4), kCGEventOtherMouseDown, kCGEventOtherMouseUp, kCGEventOtherMouseDragged}};

// What the viewer is holding down. Quartz takes injected events literally, so
// modifiers, drags and double clicks have to be worked out here. Only the
// host's input thread calls into this file.
std::bitset<256> gKeys;
std::bitset<5> gButtons;
CGPoint gPos;  // last injected position
bool gPosKnown = false;
int gClicks = 1;  // 2 = double click, ...
int gLastButton = -1;
CGPoint gLastDownPos;
Clock::time_point gLastDown;

CGEventSourceRef source() {
  static const CGEventSourceRef src = [] {
    // Private state: keys held on this Mac's own keyboard don't mix with the viewer's.
    CGEventSourceRef s = CGEventSourceCreate(kCGEventSourceStatePrivate);
    // By default each injected event may block the local mouse and keyboard for
    // 0.25 s. The person at this Mac must always be able to take over.
    const CGEventFilterMask all = kCGEventFilterMaskPermitLocalMouseEvents |
                                  kCGEventFilterMaskPermitLocalKeyboardEvents |
                                  kCGEventFilterMaskPermitSystemDefinedEvents;
    CGEventSourceSetLocalEventsFilterDuringSuppressionState(s, all, kCGEventSuppressionStateSuppressionInterval);
    CGEventSourceSetLocalEventsFilterDuringSuppressionState(s, all, kCGEventSuppressionStateRemoteMouseDrag);
    return s;
  }();
  return src;
}

// Caps Lock is a latch inside the HID system; injecting its key event doesn't flip it.
io_connect_t hidSystem() {
  static const io_connect_t connection = [] {
    io_connect_t c = IO_OBJECT_NULL;
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(kIOHIDSystemClass));
    if (service) {
      IOServiceOpen(service, mach_task_self(), kIOHIDParamConnectType, &c);
      IOObjectRelease(service);
    }
    return c;
  }();
  return connection;
}

bool capsLockOn() {
  bool on = false;
  IOHIDGetModifierLockState(hidSystem(), kIOHIDCapsLockState, &on);
  return on;
}

CGEventFlags modifiers() {
  CGEventFlags flags = capsLockOn() ? kCGEventFlagMaskAlphaShift : 0;
  for (int i = 0; i < 8; ++i)
    if (gKeys[0xE0 + i]) flags |= kModifierFlags[i];
  return flags;
}

void post(CGEventRef e) {
  // Keep the bits the system sets by key (arrows, F-keys, keypad): shortcuts such
  // as Ctrl+Left only match with them. Replace just the modifiers.
  CGEventFlags modifierBits = kCGEventFlagMaskAlphaShift;
  for (CGEventFlags f : kModifierFlags) modifierBits |= f;
  CGEventSetFlags(e, (CGEventGetFlags(e) & ~modifierBits) | modifiers());
  CGEventPost(kCGHIDEventTap, e);
  CFRelease(e);
}

void findPointer() {
  if (gPosKnown) return;
  if (CGEventRef now = CGEventCreate(nullptr)) {
    gPos = CGEventGetLocation(now);
    CFRelease(now);
  }
  gPosKnown = true;
}

}  // namespace

bool checkAccess(std::string& err) {
  // Shows the system prompt the first time and adds the app to the list in Settings.
  NSDictionary* prompt = @{(__bridge NSString*)kAXTrustedCheckOptionPrompt : @YES};
  if (AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef)prompt)) return true;
  err = "Accessibility permission is missing, so remote mouse and keyboard input won't work.\n"
        "  1. Open System Settings > Privacy & Security > Accessibility.\n"
        "  2. Turn it on for " + permissionApp() + ".\n"
        "  3. Start sharing again. (Not needed for view-only sharing.)";
  return false;
}

bool shortcutsUseCmd() { return true; }

void mouseMove(uint16_t nx, uint16_t ny) {
  findPointer();
  const CGRect screen = CGDisplayBounds(CGMainDisplayID());  // points, not pixels
  const CGPoint to = CGPointMake(screen.origin.x + nx / 65535.0 * (screen.size.width - 1),
                                 screen.origin.y + ny / 65535.0 * (screen.size.height - 1));

  const Button* held = nullptr;
  for (size_t i = 0; i < gButtons.size() && !held; ++i)
    if (gButtons[i]) held = &kButtons[i];

  CGEventRef e = CGEventCreateMouseEvent(source(), held ? held->dragged : kCGEventMouseMoved, to,
                                         held ? held->number : kCGMouseButtonLeft);
  if (!e) return;
  if (held) CGEventSetIntegerValueField(e, kCGMouseEventClickState, gClicks);
  CGEventSetIntegerValueField(e, kCGMouseEventDeltaX, std::lround(to.x) - std::lround(gPos.x));
  CGEventSetIntegerValueField(e, kCGMouseEventDeltaY, std::lround(to.y) - std::lround(gPos.y));
  gPos = to;
  post(e);
}

void mouseButton(uint8_t button, bool down) {
  if (button < 1 || button > 5) return;
  const int i = button - 1;
  // Click where the viewer last pointed. The real cursor may not be there yet:
  // the window server handles the preceding move asynchronously.
  findPointer();

  if (down) {
    const auto now = Clock::now();
    const std::chrono::duration<double> since = now - gLastDown;
    const bool again = i == gLastButton && since.count() <= NSEvent.doubleClickInterval &&
                       std::hypot(gPos.x - gLastDownPos.x, gPos.y - gLastDownPos.y) <= 5;
    gClicks = again ? gClicks + 1 : 1;
    gLastButton = i;
    gLastDown = now;
    gLastDownPos = gPos;
  }
  gButtons[i] = down;

  const Button& b = kButtons[i];
  CGEventRef e = CGEventCreateMouseEvent(source(), down ? b.down : b.up, gPos, b.number);
  if (!e) return;
  CGEventSetIntegerValueField(e, kCGMouseEventClickState, gClicks);
  post(e);
}

void mouseWheel(int16_t dx, int16_t dy) {
  // Touchpads send fractions of a notch: add them up instead of rounding them away.
  static int restX = 0, restY = 0;
  restX += dx;
  restY += dy;
  const int linesX = restX / 120, linesY = restY / 120;
  restX %= 120;
  restY %= 120;
  if (!linesX && !linesY) return;

  // Quartz counts horizontal lines the other way round: positive is left.
  CGEventRef e = CGEventCreateScrollWheelEvent(source(), kCGScrollEventUnitLine, 2, linesY, -linesX);
  if (!e) return;
  findPointer();
  CGEventSetLocation(e, gPos);
  post(e);
}

void key(uint16_t hidUsage, bool down) {
  if (hidUsage >= kKeyTable.size() || kKeyTable[hidUsage] == kNone) return;
  const bool repeat = down && gKeys[hidUsage];
  gKeys[hidUsage] = down;

  if (kKeyTable[hidUsage] == kVK_CapsLock) {
    if (down && !repeat) IOHIDSetModifierLockState(hidSystem(), kIOHIDCapsLockState, !capsLockOn());
    return;
  }
  if (repeat && hidUsage >= 0xE0) return;  // held modifiers don't repeat on a Mac

  uint16_t code = kKeyTable[hidUsage];
  // On ISO keyboards macOS swaps the codes of the key left of 1 and the one next to left Shift.
  if (KBGetLayoutType(static_cast<SInt16>(CGEventSourceGetKeyboardType(source()))) == kKeyboardISO) {
    if (code == kVK_ANSI_Grave) code = kVK_ISO_Section;
    else if (code == kVK_ISO_Section) code = kVK_ANSI_Grave;
  }

  CGEventRef e = CGEventCreateKeyboardEvent(source(), code, down);
  if (!e) return;
  CGEventSetIntegerValueField(e, kCGKeyboardEventAutorepeat, repeat);
  post(e);
}

}  // namespace rd::input
