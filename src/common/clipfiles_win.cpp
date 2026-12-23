// Files on the Windows clipboard.
//
// Copy: a message-only window gets WM_CLIPBOARDUPDATE; if the clipboard holds
// CF_HDROP (files copied in Explorer), the paths go to onCopy.
//
// Paste: the peer's list is put on the clipboard as an OLE data object with
// virtual files (FileGroupDescriptorW + FileContents), like Remote Desktop
// does. Nothing is transferred until something pastes: then Explorer asks
// for each file's contents as an IStream and we pull it from the peer while
// it reads (Explorer shows its usual progress dialog). The data object lives
// in this thread's single-threaded apartment, so COM delivers those calls
// here through the message loop.
#include <windows.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>

#include <future>
#include <mutex>
#include <thread>

#include "common/clipfiles.h"
#include "common/paths.h"

namespace rd {
namespace {

constexpr UINT kMsgOffer = WM_APP + 1;
constexpr UINT_PTR kSettleTimer = 1;
constexpr UINT kSettleMs = 150;

std::wstring widen(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

// ---- IStream over a PullReader ------------------------------------------------

class PullStream final : public IStream {
 public:
  PullStream(std::shared_ptr<PullReader> reader, std::wstring name)
      : reader_(std::move(reader)), name_(std::move(name)) {}

  // IUnknown
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
    if (riid == IID_IUnknown || riid == IID_ISequentialStream || riid == IID_IStream) {
      *out = static_cast<IStream*>(this);
      AddRef();
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&ref_); }
  ULONG STDMETHODCALLTYPE Release() override {
    LONG r = InterlockedDecrement(&ref_);
    if (r == 0) delete this;  // an unfinished pull is cancelled with the reader
    return static_cast<ULONG>(r);
  }

  // ISequentialStream
  HRESULT STDMETHODCALLTYPE Read(void* pv, ULONG cb, ULONG* pcbRead) override {
    ULONG total = 0;
    while (total < cb) {
      long long n = reader_->read(static_cast<char*>(pv) + total, cb - total);
      if (n < 0) {
        if (pcbRead) *pcbRead = total;
        return STG_E_READFAULT;
      }
      if (n == 0) break;
      total += static_cast<ULONG>(n);
    }
    if (pcbRead) *pcbRead = total;
    return total < cb ? S_FALSE : S_OK;
  }
  HRESULT STDMETHODCALLTYPE Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }

  // IStream: forward-only. Seeking to where we already are is allowed (callers
  // use it to ask for the position).
  HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER move, DWORD origin, ULARGE_INTEGER* newPos) override {
    const long long pos = static_cast<long long>(reader_->position());
    long long target = move.QuadPart;
    if (origin == STREAM_SEEK_CUR) target += pos;
    else if (origin == STREAM_SEEK_END) target += static_cast<long long>(reader_->size());
    else if (origin != STREAM_SEEK_SET) return STG_E_INVALIDFUNCTION;
    if (target != pos) return STG_E_INVALIDFUNCTION;
    if (newPos) newPos->QuadPart = static_cast<ULONGLONG>(pos);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE CopyTo(IStream* dst, ULARGE_INTEGER cb, ULARGE_INTEGER* read,
                                   ULARGE_INTEGER* written) override {
    std::vector<char> buf(64 << 10);
    ULONGLONG done = 0;
    HRESULT hr = S_OK;
    while (done < cb.QuadPart) {
      ULONG want = static_cast<ULONG>(std::min<ULONGLONG>(buf.size(), cb.QuadPart - done)), got = 0;
      hr = Read(buf.data(), want, &got);
      if (FAILED(hr) || got == 0) break;
      ULONG put = 0;
      hr = dst->Write(buf.data(), got, &put);
      done += put;
      if (FAILED(hr) || put != got) break;
      hr = S_OK;
    }
    if (read) read->QuadPart = done;
    if (written) written->QuadPart = done;
    return FAILED(hr) ? hr : S_OK;
  }
  HRESULT STDMETHODCALLTYPE Commit(DWORD) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE Revert() override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override {
    return STG_E_INVALIDFUNCTION;
  }
  HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override {
    return STG_E_INVALIDFUNCTION;
  }
  HRESULT STDMETHODCALLTYPE Stat(STATSTG* st, DWORD flags) override {
    *st = STATSTG{};
    st->type = STGTY_STREAM;
    st->cbSize.QuadPart = reader_->size();
    st->grfMode = STGM_READ;
    if (!(flags & STATFLAG_NONAME)) {
      size_t bytes = (name_.size() + 1) * sizeof(wchar_t);
      st->pwcsName = static_cast<LPOLESTR>(CoTaskMemAlloc(bytes));
      if (st->pwcsName) std::memcpy(st->pwcsName, name_.c_str(), bytes);
    }
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE Clone(IStream** out) override {
    *out = nullptr;
    return E_NOTIMPL;
  }

 private:
  LONG ref_ = 1;
  std::shared_ptr<PullReader> reader_;
  std::wstring name_;
};

// ---- IDataObject with virtual files -----------------------------------------

struct Offered {
  std::wstring path;  // relative, backslashes, < MAX_PATH
  uint64_t size = 0;
  bool folder = false;
  uint32_t remoteIndex = 0;
};

class VirtualFiles final : public IDataObject {
 public:
  VirtualFiles(uint32_t listId, std::vector<Offered> files, ClipTransfer::Opener open)
      : listId_(listId), files_(std::move(files)), open_(std::move(open)) {
    cfDesc_ = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"FileGroupDescriptorW"));
    cfContents_ = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"FileContents"));
    cfEffect_ = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"Preferred DropEffect"));
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
    if (riid == IID_IUnknown || riid == IID_IDataObject) {
      *out = static_cast<IDataObject*>(this);
      AddRef();
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&ref_); }
  ULONG STDMETHODCALLTYPE Release() override {
    LONG r = InterlockedDecrement(&ref_);
    if (r == 0) delete this;
    return static_cast<ULONG>(r);
  }

  HRESULT STDMETHODCALLTYPE GetData(FORMATETC* f, STGMEDIUM* m) override {
    *m = STGMEDIUM{};
    if (f->cfFormat == cfDesc_ && (f->tymed & TYMED_HGLOBAL)) {
      const size_t bytes = sizeof(FILEGROUPDESCRIPTORW) + (files_.size() - 1) * sizeof(FILEDESCRIPTORW);
      HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
      if (!h) return E_OUTOFMEMORY;
      auto* g = static_cast<FILEGROUPDESCRIPTORW*>(GlobalLock(h));
      g->cItems = static_cast<UINT>(files_.size());
      for (size_t i = 0; i < files_.size(); ++i) {
        FILEDESCRIPTORW& d = g->fgd[i];
        d.dwFlags = FD_ATTRIBUTES | FD_FILESIZE | FD_PROGRESSUI;
        d.dwFileAttributes = files_[i].folder ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
        d.nFileSizeHigh = static_cast<DWORD>(files_[i].size >> 32);
        d.nFileSizeLow = static_cast<DWORD>(files_[i].size);
        wcsncpy(d.cFileName, files_[i].path.c_str(), MAX_PATH - 1);
      }
      GlobalUnlock(h);
      m->tymed = TYMED_HGLOBAL;
      m->hGlobal = h;
      return S_OK;
    }
    if (f->cfFormat == cfContents_ && (f->tymed & TYMED_ISTREAM)) {
      if (f->lindex < 0 || static_cast<size_t>(f->lindex) >= files_.size() || files_[f->lindex].folder)
        return DV_E_LINDEX;
      const Offered& o = files_[f->lindex];
      std::shared_ptr<PullReader> reader = open_ ? open_(listId_, o.remoteIndex) : nullptr;
      if (!reader) return E_FAIL;  // disconnected, or the peer copied something else
      size_t slash = o.path.find_last_of(L'\\');
      m->tymed = TYMED_ISTREAM;
      m->pstm = new PullStream(std::move(reader), slash == std::wstring::npos ? o.path : o.path.substr(slash + 1));
      return S_OK;
    }
    if (f->cfFormat == cfEffect_ && (f->tymed & TYMED_HGLOBAL)) {
      HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
      if (!h) return E_OUTOFMEMORY;
      *static_cast<DWORD*>(GlobalLock(h)) = DROPEFFECT_COPY;
      GlobalUnlock(h);
      m->tymed = TYMED_HGLOBAL;
      m->hGlobal = h;
      return S_OK;
    }
    return DV_E_FORMATETC;
  }
  HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* f) override {
    if ((f->cfFormat == cfDesc_ || f->cfFormat == cfEffect_) && (f->tymed & TYMED_HGLOBAL)) return S_OK;
    if (f->cfFormat == cfContents_ && (f->tymed & TYMED_ISTREAM)) return S_OK;
    return DV_E_FORMATETC;
  }
  HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC* out) override {
    out->ptd = nullptr;
    return E_NOTIMPL;
  }
  // Explorer reports "Performed DropEffect" etc. here; accept and ignore.
  HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM* m, BOOL release) override {
    if (release) ReleaseStgMedium(m);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD dir, IEnumFORMATETC** out) override {
    if (dir != DATADIR_GET) return E_NOTIMPL;
    FORMATETC fmts[] = {
        {cfDesc_, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
        {cfContents_, nullptr, DVASPECT_CONTENT, -1, TYMED_ISTREAM},
        {cfEffect_, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
    };
    return SHCreateStdEnumFmtEtc(3, fmts, out);
  }
  HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override {
    return OLE_E_ADVISENOTSUPPORTED;
  }
  HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
  HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }

 private:
  LONG ref_ = 1;
  uint32_t listId_;
  std::vector<Offered> files_;
  ClipTransfer::Opener open_;
  CLIPFORMAT cfDesc_, cfContents_, cfEffect_;
};

// ---- the clipboard thread ------------------------------------------------------

class WinClipFiles final : public ClipFiles {
 public:
  ~WinClipFiles() override {
    if (hwnd_) PostMessageW(hwnd_, WM_CLOSE, 0, 0);
    if (thread_.joinable()) thread_.join();
  }

  bool start(Callbacks cb) override {
    cb_ = std::move(cb);
    std::promise<bool> ready;
    auto started = ready.get_future();
    thread_ = std::thread([this, &ready] { run(ready); });
    return started.get();
  }

  void offer(uint32_t listId, const std::vector<ClipEntry>& entries) override {
    {
      std::lock_guard<std::mutex> lk(mu_);
      pendingId_ = listId;
      pending_ = entries;
      hasPending_ = true;
    }
    if (hwnd_) PostMessageW(hwnd_, kMsgOffer, 0, 0);
  }

 private:
  void log(const std::string& s) {
    if (cb_.log) cb_.log(s);
  }

  void run(std::promise<bool>& ready) {
    if (FAILED(OleInitialize(nullptr))) {
      ready.set_value(false);
      return;
    }
    static const wchar_t* kClass = L"rdesk_clipfiles";
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = &WinClipFiles::wndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);  // fails harmlessly if already registered
    hwnd_ = CreateWindowExW(0, kClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    if (!hwnd_ || !AddClipboardFormatListener(hwnd_)) {
      if (hwnd_) DestroyWindow(hwnd_);
      hwnd_ = nullptr;
      OleUninitialize();
      ready.set_value(false);
      return;
    }
    SetWindowLongPtrW(hwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    lastSeq_ = GetClipboardSequenceNumber();  // don't offer what was copied before connecting
    ready.set_value(true);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }

    if (obj_) {  // our virtual files can't be pasted once we're gone
      if (OleIsCurrentClipboard(obj_) == S_OK) OleSetClipboard(nullptr);
      CoDisconnectObject(obj_, 0);
      obj_->Release();
      obj_ = nullptr;
    }
    RemoveClipboardFormatListener(hwnd_);
    DestroyWindow(hwnd_);
    OleUninitialize();
  }

  static LRESULT CALLBACK wndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    auto* self = reinterpret_cast<WinClipFiles*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (!self) return DefWindowProcW(h, m, w, l);
    switch (m) {
      case WM_CLIPBOARDUPDATE:
        SetTimer(h, kSettleTimer, kSettleMs, nullptr);
        return 0;
      case WM_TIMER:
        KillTimer(h, kSettleTimer);
        self->checkCopied();
        return 0;
      case kMsgOffer:
        self->takeOffer();
        return 0;
      case WM_CLOSE:
        PostQuitMessage(0);
        return 0;
      default:
        return DefWindowProcW(h, m, w, l);
    }
  }

  void checkCopied() {
    const DWORD seq = GetClipboardSequenceNumber();
    if (seq == lastSeq_) return;
    lastSeq_ = seq;
    if (obj_ && OleIsCurrentClipboard(obj_) == S_OK) return;  // our own virtual files
    if (!IsClipboardFormatAvailable(CF_HDROP)) return;
    bool opened = false;
    for (int i = 0; i < 20 && !(opened = OpenClipboard(hwnd_)); ++i) Sleep(10);
    if (!opened) return;
    std::vector<std::filesystem::path> paths;
    if (HANDLE h = GetClipboardData(CF_HDROP)) {
      HDROP drop = static_cast<HDROP>(h);
      UINT n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
      for (UINT i = 0; i < n; ++i) {
        UINT len = DragQueryFileW(drop, i, nullptr, 0);
        std::wstring p(len + 1, L'\0');
        DragQueryFileW(drop, i, p.data(), len + 1);
        p.resize(len);
        paths.emplace_back(p);
      }
    }
    CloseClipboard();
    if (!paths.empty() && cb_.onCopy) cb_.onCopy(paths);
  }

  void takeOffer() {
    uint32_t listId;
    std::vector<ClipEntry> entries;
    {
      std::lock_guard<std::mutex> lk(mu_);
      if (!hasPending_) return;
      hasPending_ = false;
      listId = pendingId_;
      entries.swap(pending_);
    }
    std::vector<Offered> files;
    size_t tooLong = 0;
    for (uint32_t i = 0; i < entries.size(); ++i) {
      std::wstring p = widen(entries[i].path);
      for (wchar_t& c : p)
        if (c == L'/') c = L'\\';
      if (p.size() >= MAX_PATH) { ++tooLong; continue; }  // FILEDESCRIPTORW's limit
      files.push_back(Offered{p, entries[i].size, entries[i].folder, i});
    }
    if (tooLong) log(std::to_string(tooLong) + " copied item(s) skipped: path longer than 259 characters");
    if (files.empty()) return;

    auto* obj = new VirtualFiles(listId, std::move(files), cb_.open);
    HRESULT hr = E_FAIL;
    for (int i = 0; i < 20; ++i) {  // another app may have the clipboard open for a moment
      if (SUCCEEDED(hr = OleSetClipboard(obj))) break;
      Sleep(25);
    }
    if (FAILED(hr)) {
      obj->Release();
      log("couldn't put the copied files on the clipboard");
      return;
    }
    if (obj_) obj_->Release();
    obj_ = obj;  // keeps our reference
    lastSeq_ = GetClipboardSequenceNumber();
  }

  Callbacks cb_;
  std::thread thread_;
  HWND hwnd_ = nullptr;
  DWORD lastSeq_ = 0;
  IDataObject* obj_ = nullptr;
  std::mutex mu_;
  bool hasPending_ = false;
  uint32_t pendingId_ = 0;
  std::vector<ClipEntry> pending_;
};

}  // namespace

std::unique_ptr<ClipFiles> ClipFiles::create() { return std::make_unique<WinClipFiles>(); }
bool ClipFiles::textIsFileNames() { return false; }  // Explorer copies files without text

}  // namespace rd
