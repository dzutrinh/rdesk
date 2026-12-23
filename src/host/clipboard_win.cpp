// Clipboard sync on Windows: a message-only window registered with
// AddClipboardFormatListener receives WM_CLIPBOARDUPDATE on every change.
#include <windows.h>

#include <cstring>
#include <cwchar>
#include <future>
#include <mutex>
#include <thread>

#include "common/protocol.h"
#include "host/clipboard.h"

namespace rd {
namespace {

constexpr UINT kMsgSetText = WM_APP + 1;
constexpr UINT_PTR kSettleTimer = 1;
constexpr UINT kSettleMs = 150;  // let the copying app finish before we open the clipboard

std::wstring widen(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

std::string narrow(const wchar_t* w, size_t len) {
  if (len == 0) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w, static_cast<int>(len), nullptr, 0, nullptr, nullptr);
  std::string s(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w, static_cast<int>(len), s.data(), n, nullptr, nullptr);
  return s;
}

// Another app may hold the clipboard for a moment; retry briefly.
bool openClipboard(HWND owner) {
  for (int i = 0; i < 20; ++i) {
    if (OpenClipboard(owner)) return true;
    Sleep(10);
  }
  return false;
}

class WinClipboard final : public Clipboard {
 public:
  ~WinClipboard() override {
    if (hwnd_) PostMessageW(hwnd_, WM_CLOSE, 0, 0);
    if (thread_.joinable()) thread_.join();
  }

  bool start(OnChange onChange) override {
    onChange_ = std::move(onChange);
    std::promise<bool> ready;
    auto started = ready.get_future();
    thread_ = std::thread([this, &ready] { run(ready); });
    return started.get();
  }

  void setText(const std::string& utf8) override {
    {
      std::lock_guard<std::mutex> lock(mu_);
      pending_ = utf8;
    }
    PostMessageW(hwnd_, kMsgSetText, 0, 0);
  }

 private:
  void run(std::promise<bool>& ready) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = &WinClipboard::wndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"rdesk-clipboard";
    RegisterClassExW(&wc);  // fails harmlessly if already registered
    hwnd_ = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                            wc.hInstance, nullptr);
    if (!hwnd_) { ready.set_value(false); return; }
    SetWindowLongPtrW(hwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    if (!AddClipboardFormatListener(hwnd_)) {
      DestroyWindow(hwnd_);
      hwnd_ = nullptr;
      ready.set_value(false);
      return;
    }
    ready.set_value(true);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
  }

  static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<WinClipboard*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
      case WM_CLIPBOARDUPDATE:  // (re)start the settle timer; bursts collapse into one read
        SetTimer(hwnd, kSettleTimer, kSettleMs, nullptr);
        return 0;
      case WM_TIMER:
        if (wp == kSettleTimer) {
          KillTimer(hwnd, kSettleTimer);
          if (self) self->onUpdate();
        }
        return 0;
      case kMsgSetText:
        if (self) self->applyPending();
        return 0;
      case WM_DESTROY:
        RemoveClipboardFormatListener(hwnd);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
  }

  // Current clipboard text with "\n" line endings; empty if none.
  std::string readText() {
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT) || !openClipboard(hwnd_)) return {};
    std::string text;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
      if (auto* w = static_cast<const wchar_t*>(GlobalLock(h))) {
        size_t maxChars = GlobalSize(h) / sizeof(wchar_t);
        size_t len = wcsnlen(w, maxChars);
        text = toLf(narrow(w, len));
        GlobalUnlock(h);
      }
    }
    CloseClipboard();
    return text;
  }

  void onUpdate() {
    std::string text = readText();
    if (text.empty() || text == synced_) return;  // the viewer already has it (or we set it)
    synced_ = text;
    if (onChange_) onChange_(text);
  }

  void applyPending() {
    std::string text;
    {
      std::lock_guard<std::mutex> lock(mu_);
      text.swap(pending_);
    }
    // Already there (e.g. both ends share one clipboard): don't rewrite it.
    if (text == synced_ || text == readText()) {
      synced_ = text;
      return;
    }
    // Windows apps expect CRLF.
    std::string crlf;
    crlf.reserve(text.size() + text.size() / 16);
    for (char c : text) {
      if (c == '\n') crlf += '\r';
      crlf += c;
    }
    std::wstring w = widen(crlf);

    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t));
    if (!mem) return;
    auto* dst = static_cast<wchar_t*>(GlobalLock(mem));
    std::memcpy(dst, w.c_str(), (w.size() + 1) * sizeof(wchar_t));
    GlobalUnlock(mem);

    if (!openClipboard(hwnd_)) { GlobalFree(mem); return; }
    EmptyClipboard();
    if (SetClipboardData(CF_UNICODETEXT, mem)) synced_ = text;  // clipboard owns mem now
    else GlobalFree(mem);
    CloseClipboard();
  }

  HWND hwnd_ = nullptr;
  std::thread thread_;
  OnChange onChange_;
  std::mutex mu_;
  std::string pending_;
  std::string synced_;  // text both sides have; never echoed back
};

}  // namespace

std::unique_ptr<Clipboard> Clipboard::create() { return std::make_unique<WinClipboard>(); }

}  // namespace rd
