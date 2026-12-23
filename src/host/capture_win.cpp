// Screen capture with DXGI Desktop Duplication (Windows 8+).
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <cstring>
#include <vector>

#include "host/capture.h"

using Microsoft::WRL::ComPtr;

namespace rd {
namespace {

std::string hrText(const char* what, HRESULT hr) {
  char buf[96];
  snprintf(buf, sizeof buf, "%s failed (HRESULT 0x%08lX)", what, static_cast<unsigned long>(hr));
  return buf;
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

 private:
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
