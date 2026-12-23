// Screen capture with DXGI Desktop Duplication (Windows 8+).
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <vector>

#include "common/protocol.h"
#include "host/capture.h"

using Microsoft::WRL::ComPtr;

namespace rd {
namespace {

std::string hrText(const char* what, HRESULT hr) {
  char buf[96];
  snprintf(buf, sizeof buf, "%s failed (HRESULT 0x%08lX)", what, static_cast<unsigned long>(hr));
  return buf;
}

// DXGI pointer shape -> straight-alpha BGRA. Pixels that invert the screen
// can't be drawn as a plain image: make them black and outline them in
// white so they show on any background.
bool convertPointer(const DXGI_OUTDUPL_POINTER_SHAPE_INFO& si, const uint8_t* buf, CursorShape& out) {
  const bool mono = si.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME;
  const int w = static_cast<int>(si.Width);
  const int h = static_cast<int>(mono ? si.Height / 2 : si.Height);
  if (w <= 0 || h <= 0 || w > kMaxCursorSize || h > kMaxCursorSize) return false;

  std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4, 0), invert(static_cast<size_t>(w) * h, 0);
  auto set = [&](int x, int y, uint8_t b, uint8_t g, uint8_t r, uint8_t a) {
    uint8_t* p = &px[(static_cast<size_t>(y) * w + x) * 4];
    p[0] = b; p[1] = g; p[2] = r; p[3] = a;
  };
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      if (mono) {  // AND mask rows, then XOR mask rows, 1 bit per pixel
        const uint8_t bit = static_cast<uint8_t>(0x80 >> (x % 8));
        const bool andBit = buf[y * si.Pitch + x / 8] & bit;
        const bool xorBit = buf[(y + h) * si.Pitch + x / 8] & bit;
        if (!andBit) xorBit ? set(x, y, 255, 255, 255, 255) : set(x, y, 0, 0, 0, 255);
        else if (xorBit) invert[y * w + x] = 1;
      } else {
        const uint8_t* p = buf + y * si.Pitch + x * 4;
        if (si.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR) {
          set(x, y, p[0], p[1], p[2], p[3]);
        } else {  // masked color: alpha 0 = replace pixel, 0xFF = XOR with it
          if (p[3] == 0) set(x, y, p[0], p[1], p[2], 255);
          else if (p[0] | p[1] | p[2]) invert[y * w + x] = 1;
        }
      }
    }
  }
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      if (invert[y * w + x]) { set(x, y, 0, 0, 0, 255); continue; }
      if (px[(static_cast<size_t>(y) * w + x) * 4 + 3]) continue;
      bool nearInvert = false;
      for (int dy = -1; dy <= 1 && !nearInvert; ++dy)
        for (int dx = -1; dx <= 1; ++dx) {
          int nx = x + dx, ny = y + dy;
          if (nx >= 0 && ny >= 0 && nx < w && ny < h && invert[ny * w + nx]) { nearInvert = true; break; }
        }
      if (nearInvert) set(x, y, 255, 255, 255, 255);
    }

  out.width = w;
  out.height = h;
  out.hotX = std::clamp(static_cast<int>(si.HotSpot.x), 0, w - 1);
  out.hotY = std::clamp(static_cast<int>(si.HotSpot.y), 0, h - 1);
  out.bgra.swap(px);
  return true;
}

class DxgiCapture final : public ScreenCapture {
 public:
  bool init(std::string& err) override {
    // Find the adapter that drives the primary monitor. On hybrid-GPU laptops
    // this is often the integrated GPU, and duplication only works on the
    // adapter the output is attached to.
    HMONITOR primary = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    ComPtr<IDXGIFactory1> factory;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) { err = hrText("CreateDXGIFactory1", hr); return false; }

    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput> output;
    for (UINT a = 0; !output && factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
      ComPtr<IDXGIOutput> o;
      for (UINT i = 0; adapter->EnumOutputs(i, &o) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_OUTPUT_DESC d;
        if (SUCCEEDED(o->GetDesc(&d)) && d.Monitor == primary) { output = o; break; }
      }
    }
    if (!output) { err = "primary monitor not found among DXGI outputs"; return false; }

    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                        D3D_FEATURE_LEVEL_10_0};
    hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, levels,
                           ARRAYSIZE(levels), D3D11_SDK_VERSION, &dev_, nullptr, &ctx_);
    if (FAILED(hr)) { err = hrText("D3D11CreateDevice", hr); return false; }

    ComPtr<IDXGIOutput1> output1;
    hr = output.As(&output1);
    if (FAILED(hr)) { err = hrText("IDXGIOutput1", hr); return false; }
    hr = output1->DuplicateOutput(dev_.Get(), &dup_);
    if (FAILED(hr)) { err = hrText("DuplicateOutput", hr); return false; }

    DXGI_OUTDUPL_DESC dd;
    dup_->GetDesc(&dd);
    width_ = static_cast<int>(dd.ModeDesc.Width);
    height_ = static_cast<int>(dd.ModeDesc.Height);

    D3D11_TEXTURE2D_DESC td{};
    td.Width = dd.ModeDesc.Width;
    td.Height = dd.ModeDesc.Height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    hr = dev_->CreateTexture2D(&td, nullptr, &staging_);
    if (FAILED(hr)) { err = hrText("CreateTexture2D(staging)", hr); return false; }

    pixels_.resize(static_cast<size_t>(width_) * height_ * 4);
    haveFrame_ = false;
    return true;
  }

  Result grab(int timeoutMs, FrameView& out) override {
    if (!dup_) return Result::Lost;

    DXGI_OUTDUPL_FRAME_INFO info{};
    ComPtr<IDXGIResource> res;
    HRESULT hr = dup_->AcquireNextFrame(static_cast<UINT>(timeoutMs), &info, &res);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) return Result::NoChange;
    if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL) {
      dup_.Reset();
      return Result::Lost;
    }
    if (FAILED(hr)) return Result::Error;
    updatePointer(info);

    // LastPresentTime == 0 means only the mouse pointer changed; the texture
    // may then be empty (all black), so never copy it.
    bool imageChanged = info.LastPresentTime.QuadPart != 0;
    if (imageChanged) {
      ComPtr<ID3D11Texture2D> tex;
      if (SUCCEEDED(res.As(&tex))) ctx_->CopyResource(staging_.Get(), tex.Get());
    }
    dup_->ReleaseFrame();
    if (!imageChanged) return Result::NoChange;

    D3D11_MAPPED_SUBRESOURCE map;
    if (FAILED(ctx_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &map))) return Result::Error;
    const size_t row = static_cast<size_t>(width_) * 4;
    for (int y = 0; y < height_; ++y)
      std::memcpy(pixels_.data() + y * row, static_cast<const uint8_t*>(map.pData) + y * map.RowPitch, row);
    ctx_->Unmap(staging_.Get(), 0);
    haveFrame_ = true;

    out.bgra = pixels_.data();
    out.width = width_;
    out.height = height_;
    out.pitch = static_cast<int>(row);
    return Result::NewFrame;
  }

 const CursorState& cursor() const override { return cursor_; }

 private:
  // Must run before ReleaseFrame(). DXGI reports the image's top-left corner,
  // relative to this output; we publish the hotspot.
  void updatePointer(const DXGI_OUTDUPL_FRAME_INFO& info) {
    bool moved = false;
    if (info.LastMouseUpdateTime.QuadPart != 0) {
      ptrX_ = info.PointerPosition.Position.x;
      ptrY_ = info.PointerPosition.Position.y;
      ptrVisible_ = info.PointerPosition.Visible != FALSE;
      moved = true;
    }
    if (info.PointerShapeBufferSize > 0) {
      shapeBuf_.resize(info.PointerShapeBufferSize);
      UINT needed = 0;
      DXGI_OUTDUPL_POINTER_SHAPE_INFO si{};
      if (SUCCEEDED(dup_->GetFramePointerShape(info.PointerShapeBufferSize, shapeBuf_.data(), &needed, &si)) &&
          convertPointer(si, shapeBuf_.data(), cursor_.shape)) {
        ++cursor_.shapeSerial;
        moved = true;  // the hotspot may have moved
      }
    }
    if (!moved || width_ <= 0 || height_ <= 0) return;
    const int hx = ptrX_ + cursor_.shape.hotX, hy = ptrY_ + cursor_.shape.hotY;
    const bool visible = ptrVisible_ && hx >= 0 && hy >= 0 && hx < width_ && hy < height_;
    const auto nx = static_cast<uint16_t>(std::clamp(hx, 0, width_ - 1) * 65536LL / width_);
    const auto ny = static_cast<uint16_t>(std::clamp(hy, 0, height_ - 1) * 65536LL / height_);
    if (visible != cursor_.visible || nx != cursor_.nx || ny != cursor_.ny) {
      cursor_.visible = visible;
      cursor_.nx = nx;
      cursor_.ny = ny;
      ++cursor_.posSerial;
    }
  }

  CursorState cursor_;
  std::vector<uint8_t> shapeBuf_;
  int ptrX_ = 0, ptrY_ = 0;
  bool ptrVisible_ = false;
  ComPtr<ID3D11Device> dev_;
  ComPtr<ID3D11DeviceContext> ctx_;
  ComPtr<IDXGIOutputDuplication> dup_;
  ComPtr<ID3D11Texture2D> staging_;
  std::vector<uint8_t> pixels_;
  int width_ = 0, height_ = 0;
  bool haveFrame_ = false;
};

}  // namespace

std::unique_ptr<ScreenCapture> ScreenCapture::create() { return std::make_unique<DxgiCapture>(); }

bool ScreenCapture::checkAccess(std::string&) { return true; }  // no permission needed

}  // namespace rd
