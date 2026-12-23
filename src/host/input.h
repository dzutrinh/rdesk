// Platform-neutral input injection.
// Windows: SendInput (input_win.cpp). macOS: CGEvent (input_mac.mm).
#pragma once
#include <cstdint>
#include <string>

namespace rd::input {

// Whether the OS lets this process inject input. If not, `err` tells the user
// what to do. Call once at startup.
bool checkAccess(std::string& err);

// True on macOS: shortcuts use Cmd there, not Ctrl. The viewer swaps the two if its OS differs.
bool shortcutsUseCmd();

// Normalized coordinates on the captured (primary) display: 0..65535.
void mouseMove(uint16_t nx, uint16_t ny);
// button: 1=left 2=middle 3=right 4=X1 5=X2
void mouseButton(uint8_t button, bool down);
// 120 units per wheel notch; positive dy scrolls up, positive dx scrolls right.
void mouseWheel(int16_t dx, int16_t dy);
// hidUsage: USB HID keyboard usage ID (same values as SDL_Scancode).
void key(uint16_t hidUsage, bool down);

}  // namespace rd::input
