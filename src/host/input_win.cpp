// Input injection with SendInput.
#include <windows.h>

#include <array>

#include "host/input.h"

namespace rd::input {
namespace {

void send(INPUT& in) { SendInput(1, &in, sizeof(INPUT)); }

// USB HID usage -> PC/AT set-1 scan code. Bit 0x100 marks an E0 (extended) key.
// A few keys are easier to send as virtual keys; those use kVk | VK_code.
constexpr uint16_t kExt = 0x100;
constexpr uint16_t kVk = 0x8000;

std::array<uint16_t, 256> buildKeyTable() {
  std::array<uint16_t, 256> t{};
  const uint8_t letters[26] = {0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17,
                               0x24, 0x25, 0x26, 0x32, 0x31, 0x18, 0x19, 0x10, 0x13,
                               0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C};
  for (int i = 0; i < 26; ++i) t[0x04 + i] = letters[i];          // A..Z
  for (int i = 0; i < 10; ++i) t[0x1E + i] = static_cast<uint16_t>(0x02 + i);  // 1..9, 0
  t[0x28] = 0x1C;  // Enter
  t[0x29] = 0x01;  // Escape
  t[0x2A] = 0x0E;  // Backspace
  t[0x2B] = 0x0F;  // Tab
  t[0x2C] = 0x39;  // Space
  t[0x2D] = 0x0C;  // -
  t[0x2E] = 0x0D;  // =
  t[0x2F] = 0x1A;  // [
  t[0x30] = 0x1B;  // ]
  t[0x31] = 0x2B;  // backslash
  t[0x32] = 0x2B;  // non-US #
  t[0x33] = 0x27;  // ;
  t[0x34] = 0x28;  // '
  t[0x35] = 0x29;  // `
  t[0x36] = 0x33;  // ,
  t[0x37] = 0x34;  // .
  t[0x38] = 0x35;  // /
  t[0x39] = 0x3A;  // Caps Lock
  for (int i = 0; i < 10; ++i) t[0x3A + i] = static_cast<uint16_t>(0x3B + i);  // F1..F10
  t[0x44] = 0x57;  // F11
  t[0x45] = 0x58;  // F12
  t[0x46] = kExt | 0x37;      // Print Screen
  t[0x47] = 0x46;             // Scroll Lock
  t[0x48] = kVk | VK_PAUSE;   // Pause
  t[0x49] = kExt | 0x52;      // Insert
  t[0x4A] = kExt | 0x47;      // Home
  t[0x4B] = kExt | 0x49;      // Page Up
  t[0x4C] = kExt | 0x53;      // Delete
  t[0x4D] = kExt | 0x4F;      // End
  t[0x4E] = kExt | 0x51;      // Page Down
  t[0x4F] = kExt | 0x4D;      // Right
  t[0x50] = kExt | 0x4B;      // Left
  t[0x51] = kExt | 0x50;      // Down
  t[0x52] = kExt | 0x48;      // Up
  t[0x53] = kVk | VK_NUMLOCK; // Num Lock
  t[0x54] = kExt | 0x35;      // Keypad /
  t[0x55] = 0x37;             // Keypad *
  t[0x56] = 0x4A;             // Keypad -
  t[0x57] = 0x4E;             // Keypad +
  t[0x58] = kExt | 0x1C;      // Keypad Enter
  const uint8_t keypad[10] = {0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49, 0x52};
  for (int i = 0; i < 10; ++i) t[0x59 + i] = keypad[i];  // Keypad 1..9, 0
  t[0x63] = 0x53;             // Keypad .
  t[0x64] = 0x56;             // non-US backslash
  t[0x65] = kExt | 0x5D;      // Application / Menu
  t[0xE0] = 0x1D;             // Left Ctrl
  t[0xE1] = 0x2A;             // Left Shift
  t[0xE2] = 0x38;             // Left Alt
  t[0xE3] = kExt | 0x5B;      // Left Windows
  t[0xE4] = kExt | 0x1D;      // Right Ctrl
  t[0xE5] = 0x36;             // Right Shift
  t[0xE6] = kExt | 0x38;      // Right Alt
  t[0xE7] = kExt | 0x5C;      // Right Windows
  return t;
}

const std::array<uint16_t, 256> kKeyTable = buildKeyTable();

}  // namespace

bool checkAccess(std::string&) { return true; }  // no permission needed

bool shortcutsUseCmd() { return false; }

void mouseMove(uint16_t nx, uint16_t ny) {
  // Without MOUSEEVENTF_VIRTUALDESK, absolute coordinates map onto the
  // primary monitor, which is the one we capture.
  INPUT in{};
  in.type = INPUT_MOUSE;
  in.mi.dx = nx;
  in.mi.dy = ny;
  in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
  send(in);
}

void mouseButton(uint8_t button, bool down) {
  INPUT in{};
  in.type = INPUT_MOUSE;
  switch (button) {
    case 1: in.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP; break;
    case 2: in.mi.dwFlags = down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP; break;
    case 3: in.mi.dwFlags = down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP; break;
    case 4:
    case 5:
      in.mi.dwFlags = down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
      in.mi.mouseData = button == 4 ? XBUTTON1 : XBUTTON2;
      break;
    default: return;
  }
  send(in);
}

void mouseWheel(int16_t dx, int16_t dy) {
  INPUT in{};
  in.type = INPUT_MOUSE;
  if (dy) {
    in.mi.dwFlags = MOUSEEVENTF_WHEEL;
    in.mi.mouseData = static_cast<DWORD>(static_cast<int>(dy));
    send(in);
  }
  if (dx) {
    in.mi.dwFlags = MOUSEEVENTF_HWHEEL;
    in.mi.mouseData = static_cast<DWORD>(static_cast<int>(dx));
    send(in);
  }
}

void key(uint16_t hidUsage, bool down) {
  if (hidUsage >= kKeyTable.size()) return;
  uint16_t code = kKeyTable[hidUsage];
  if (!code) return;

  INPUT in{};
  in.type = INPUT_KEYBOARD;
  if (code & kVk) {
    in.ki.wVk = static_cast<WORD>(code & 0xFF);
    in.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP;
  } else {
    in.ki.wScan = static_cast<WORD>(code & 0xFF);
    in.ki.dwFlags = KEYEVENTF_SCANCODE;
    if (code & kExt) in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    if (!down) in.ki.dwFlags |= KEYEVENTF_KEYUP;
  }
  send(in);
}

}  // namespace rd::input
