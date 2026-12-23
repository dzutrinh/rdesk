// Platform-neutral screen capture interface.
// Windows: DXGI Desktop Duplication (capture_win.cpp).
// macOS:   ScreenCaptureKit (capture_mac.mm).
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace rd {

struct FrameView {
  const uint8_t* bgra = nullptr;  // 32-bit BGRA pixels
  int width = 0;
  int height = 0;
  int pitch = 0;  // bytes per row
};

// Mouse pointer image: straight (not premultiplied) alpha BGRA, at most
// kMaxCursorSize square. Pixels the OS draws by inverting the screen (the
// classic I-beam) come out as black with a white outline.
struct CursorShape {
  int width = 0, height = 0;
  int hotX = 0, hotY = 0;  // hotspot within the image
  std::vector<uint8_t> bgra;
};

// Pointer as last reported by grab(). A serial changes each time that part
// changes (0 = nothing reported yet).
struct CursorState {
  bool visible = false;
  uint16_t nx = 0, ny = 0;  // hotspot, normalized 0..65535 over the captured image
  uint32_t posSerial = 0;
  uint32_t shapeSerial = 0;
  CursorShape shape;
};

class ScreenCapture {
 public:
  enum class Result { NewFrame, NoChange, Lost, Error, Stopped };

  static std::unique_ptr<ScreenCapture> create();  // primary display
  // Whether the OS lets this process capture the screen. If not, `err` tells
  // the user what to do. Call once at startup.
  static bool checkAccess(std::string& err);
  virtual ~ScreenCapture() = default;

  virtual bool init(std::string& err) = 0;
  // Waits up to timeoutMs for a screen update. On NewFrame, `out` points at
  // an internal buffer that stays valid until a later grab() returns NewFrame
  // or Lost: the host re-encodes the last image while the screen is idle.
  // Lost means the capture must be re-created (mode change, UAC, lock screen).
  // Stopped means the user of this machine ended the sharing (macOS menu bar).
  virtual Result grab(int timeoutMs, FrameView& out) = 0;
  // Pointer state, updated by grab() (pointer-only changes return NoChange).
  virtual const CursorState& cursor() const = 0;
};

}  // namespace rd
