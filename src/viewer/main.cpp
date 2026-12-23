// rdesk-viewer: shows a remote screen and sends mouse/keyboard input to it.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common/jpeg.h"
#include "common/net.h"
#include "common/protocol.h"
#include "common/secure.h"
#include "common/video.h"
#include "viewer/file_sender.h"

using namespace rd;
using Clock = std::chrono::steady_clock;

namespace {

struct Options {
  std::string host;
  uint16_t port = kDefaultPort;
  std::string password;
  bool viewOnly = false;
  bool clipboard = true;  // sync clipboard text with the host
  std::vector<std::string> sendFiles;  // --send: files to send right after connecting
  bool stats = false;    // print fps / bitrate / decode time every 5 s
  int seconds = 0;       // quit after N seconds (0 = run until closed)
  std::string savePath;  // on exit, save the last picture as JPEG
};

void usage() {
  std::printf(
      "usage: rdesk-viewer <host> --password P [--port N] [--view-only] [--no-clipboard] [--stats]\n"
      "                    [--seconds N] [--save last.jpg] [--send FILE]...\n"
      "  Drop files on the window to send them to the host. --send FILE does the\n"
      "  same from the command line (repeatable).\n"
      "  --seconds N    quit after N seconds; with --save, handy for tests\n"
      "  --save FILE    on exit, write the last picture shown to FILE as JPEG\n");
}

bool parseArgs(int argc, char** argv, Options& o) {
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
    const char* v = nullptr;
    if (a == "--port" && (v = next())) o.port = static_cast<uint16_t>(std::atoi(v));
    else if (a == "--password" && (v = next())) o.password = v;
    else if (a == "--view-only") o.viewOnly = true;
    else if (a == "--no-clipboard") o.clipboard = false;
    else if (a == "--send" && (v = next())) o.sendFiles.push_back(v);
    else if (a == "--stats") o.stats = true;
    else if (a == "--seconds" && (v = next())) o.seconds = std::atoi(v);
    else if (a == "--save" && (v = next())) o.savePath = v;
    else if (!a.empty() && a[0] != '-' && o.host.empty()) o.host = a;
    else { usage(); return false; }
  }
  if (o.host.empty()) { usage(); return false; }
  return true;
}

// Latest decoded picture, handed from the network thread to the UI thread.
struct SharedFrame {
  std::mutex mu;
  bool isYuv = false;
  std::vector<uint8_t> bgra;  // JPEG stream
  YuvFrame yuv;               // H.264 stream
  int width = 0, height = 0;
  bool fresh = false;
};

Uint32 gFrameEvent = 0;
Uint32 gClipboardEvent = 0;
Uint32 gStatusEvent = 0;

// Latest file-transfer status line, shown in the window title.
struct StatusLine {
  std::mutex mu;
  std::string text;
  bool fresh = false;
};

// Clipboard text from the host, waiting for the UI thread (SDL's clipboard
// functions belong on the main thread).
struct PendingClipboard {
  std::mutex mu;
  std::string text;
  bool fresh = false;
};

void receiveLoop(SecureChannel& s, Codec codec, SharedFrame& shared, PendingClipboard& clip,
                 FileSender& files, std::atomic<bool>& running, const Options& opt) {
  JpegDecoder jpeg;
  H264Decoder h264;
  std::string err;
  if (codec == Codec::H264 && !h264.open(err)) {
    std::fprintf(stderr, "%s\n", err.c_str());
    running = false;
  }

  std::vector<uint8_t> payload, bgra;
  YuvFrame yuv;
  Msg type;
  auto lastKeyRequest = Clock::now() - std::chrono::seconds(1);
  uint64_t frames = 0, bytes = 0, keyframes = 0;
  double decodeMs = 0, maxDecodeMs = 0;
  auto statsStart = Clock::now();

  while (running && s.recvMessage(type, payload)) {
    Reader r(payload);
    if (type == Msg::FileAck) {
      uint32_t id = 0;
      uint64_t written = 0;
      if (r.get(id) && r.get(written)) files.onAck(id, written);
      continue;
    }
    if (type == Msg::FileResult) {
      uint32_t id = 0;
      uint8_t st = 0;
      if (r.get(id) && r.get(st) && st <= static_cast<uint8_t>(FileStatus::Failed))
        files.onResult(id, static_cast<FileStatus>(st),
                       std::string(reinterpret_cast<const char*>(r.rest()), r.remaining()));
      continue;
    }
    if (type == Msg::Clipboard) {
      uint32_t fmt = 0;
      if (opt.clipboard && r.get(fmt) && fmt == static_cast<uint32_t>(ClipFormat::Text) &&
          r.remaining() <= kMaxClipboardBytes) {
        {
          std::lock_guard<std::mutex> lock(clip.mu);
          clip.text.assign(reinterpret_cast<const char*>(r.rest()), r.remaining());
          clip.fresh = true;
        }
        SDL_Event ev{};
        ev.type = gClipboardEvent;
        SDL_PushEvent(&ev);
      }
      continue;
    }
    uint32_t w = 0, h = 0;
    if (!r.get(w) || !r.get(h)) continue;

    auto t0 = Clock::now();
    bool got = false;
    if (type == Msg::Video && codec == Codec::H264) {
      uint8_t flags = 0;
      if (!r.get(flags)) continue;
      if (flags & 1) ++keyframes;
      int res = h264.decode(r.rest(), r.remaining(), yuv);
      if (res < 0 && Clock::now() - lastKeyRequest >= std::chrono::seconds(1)) {
        s.sendMessage(Msg::KeyframeRequest, nullptr, 0);  // resync on the next IDR
        lastKeyRequest = Clock::now();
      }
      got = res > 0;
    } else if (type == Msg::Frame && codec == Codec::Jpeg) {
      int dw, dh;
      got = jpeg.decode(r.rest(), r.remaining(), bgra, dw, dh);
    } else {
      continue;
    }
    double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    ++frames;
    bytes += payload.size();
    decodeMs += ms;
    maxDecodeMs = std::max(maxDecodeMs, ms);

    if (got) {
      {
        std::lock_guard<std::mutex> lock(shared.mu);
        shared.isYuv = codec == Codec::H264;
        if (shared.isYuv) {
          std::swap(shared.yuv, yuv);
          shared.width = shared.yuv.width;
          shared.height = shared.yuv.height;
        } else {
          shared.bgra.swap(bgra);
          shared.width = static_cast<int>(w);
          shared.height = static_cast<int>(h);
        }
        shared.fresh = true;
      }
      SDL_Event ev{};
      ev.type = gFrameEvent;
      SDL_PushEvent(&ev);
    }

    auto elapsed = Clock::now() - statsStart;
    if (opt.stats && elapsed >= std::chrono::seconds(5)) {
      double secs = std::chrono::duration<double>(elapsed).count();
      std::printf("  %.1f fps, %.2f Mbit/s, decode avg %.1f ms / max %.1f ms, %llu keyframes\n",
                  frames / secs, bytes * 8 / secs / 1e6, frames ? decodeMs / frames : 0.0,
                  maxDecodeMs, static_cast<unsigned long long>(keyframes));
      frames = bytes = keyframes = 0;
      decodeMs = maxDecodeMs = 0;
      statsStart = Clock::now();
    }
  }
  running = false;
  SDL_Event quit{};
  quit.type = SDL_EVENT_QUIT;
  SDL_PushEvent(&quit);
}

uint16_t normalize(float v, int size) {
  if (size <= 1) return 0;
  float n = v / static_cast<float>(size - 1) * 65535.0f;
  if (n < 0) n = 0;
  if (n > 65535) n = 65535;
  return static_cast<uint16_t>(std::lround(n));
}

SDL_Texture* makeTexture(SDL_Renderer* r, bool yuv, int w, int h) {
  SDL_PropertiesID props = SDL_CreateProperties();
  SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER,
                        yuv ? SDL_PIXELFORMAT_IYUV : SDL_PIXELFORMAT_ARGB8888);
  SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_STREAMING);
  SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, w);
  SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, h);
  if (yuv)  // must match the encoder: BT.709, limited range
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_COLORSPACE_NUMBER, SDL_COLORSPACE_BT709_LIMITED);
  SDL_Texture* t = SDL_CreateTextureWithProperties(r, props);
  SDL_DestroyProperties(props);
  return t;
}

void saveSnapshot(SharedFrame& shared, const std::string& path) {
  std::lock_guard<std::mutex> lock(shared.mu);
  std::vector<uint8_t> bgra;
  if (shared.isYuv) {
    if (!yuvToBgra(shared.yuv, bgra)) { std::fprintf(stderr, "no picture to save\n"); return; }
  } else {
    bgra = shared.bgra;
  }
  if (bgra.empty()) { std::fprintf(stderr, "no picture to save\n"); return; }
  JpegEncoder enc(92);
  if (!enc.encode(bgra.data(), shared.width, shared.height, shared.width * 4)) return;
  if (FILE* f = std::fopen(path.c_str(), "wb")) {
    std::fwrite(enc.data(), 1, enc.size(), f);
    std::fclose(f);
    std::printf("saved %dx%d picture to %s\n", shared.width, shared.height, path.c_str());
  }
}

}  // namespace

int main(int argc, char** argv) {
  Options opt;
  if (!parseArgs(argc, argv, opt)) return 1;
  setvbuf(stdout, nullptr, _IONBF, 0);

  if (!netInit()) { std::fprintf(stderr, "network init failed\n"); return 1; }
  if (!cryptoInit()) { std::fprintf(stderr, "libsodium init failed\n"); return 1; }
  std::string err;
  Socket sock = Socket::connectTo(opt.host, opt.port, err);
  if (!sock.valid()) { std::fprintf(stderr, "%s\n", err.c_str()); return 1; }

  SecureChannel s(sock);
  switch (s.connectViewer(opt.password)) {
    case SecureChannel::Auth::Ok: break;
    case SecureChannel::Auth::BadPassword:
      std::fprintf(stderr, "wrong password\n");
      return 1;
    case SecureChannel::Auth::VersionMismatch:
      std::fprintf(stderr, "host runs an incompatible rdesk version\n");
      return 1;
    case SecureChannel::Auth::ProtocolError:
      std::fprintf(stderr, "handshake failed (connection closed?)\n");
      return 1;
  }

  Msg type;
  std::vector<uint8_t> payload;
  if (!s.recvMessage(type, payload)) { std::fprintf(stderr, "connection closed by host\n"); return 1; }
  uint32_t remoteW = 0, remoteH = 0, codecId = 0;
  Reader wr(payload);
  if (type != Msg::Welcome || !wr.get(remoteW) || !wr.get(remoteH) || !wr.get(codecId) ||
      codecId > static_cast<uint32_t>(Codec::H264)) {
    std::fprintf(stderr, "unexpected reply from host\n");
    return 1;
  }
  Codec codec = static_cast<Codec>(codecId);
  std::printf("connected (encrypted): remote screen %ux%u, %s\n", remoteW, remoteH,
              codec == Codec::H264 ? "H.264" : "JPEG");

  if (!SDL_Init(SDL_INIT_VIDEO)) { std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError()); return 1; }
  gFrameEvent = SDL_RegisterEvents(3);
  gClipboardEvent = gFrameEvent + 1;
  gStatusEvent = gFrameEvent + 2;

  // Initial window: remote size, scaled down to fit 85% of the usable desktop.
  int winW = static_cast<int>(remoteW), winH = static_cast<int>(remoteH);
  SDL_Rect usable;
  if (SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &usable)) {
    double scale = std::min({1.0, usable.w * 0.85 / winW, usable.h * 0.85 / winH});
    winW = static_cast<int>(winW * scale);
    winH = static_cast<int>(winH * scale);
  }
  std::string title = "rdesk - " + opt.host + (opt.viewOnly ? " (view only)" : "");
  SDL_Window* window = SDL_CreateWindow(title.c_str(), winW, winH, SDL_WINDOW_RESIZABLE);
  SDL_Renderer* renderer = window ? SDL_CreateRenderer(window, nullptr) : nullptr;
  if (!renderer) { std::fprintf(stderr, "SDL window: %s\n", SDL_GetError()); return 1; }

  SDL_Texture* texture = nullptr;
  int texW = 0, texH = 0;
  bool texYuv = false;

  SharedFrame shared;
  PendingClipboard clip;
  std::string clipSynced;  // text both sides have; never echoed back
  if (char* cur = SDL_GetClipboardText()) {  // don't push what was there before connecting
    clipSynced = toLf(cur);
    SDL_free(cur);
  }
  StatusLine status;
  FileSender files(s, [&status](const std::string& line) {
    std::printf("  %s\n", line.c_str());
    {
      std::lock_guard<std::mutex> lock(status.mu);
      status.text = line;
      status.fresh = true;
    }
    SDL_Event ev{};
    ev.type = gStatusEvent;
    SDL_PushEvent(&ev);
  });
  for (const std::string& f : opt.sendFiles) files.enqueue(f);  // --send (tests, scripts)

  std::atomic<bool> running{true};
  std::thread net(receiveLoop, std::ref(s), codec, std::ref(shared), std::ref(clip), std::ref(files),
                  std::ref(running), std::cref(opt));

  auto sendInput = [&](Msg m, const Writer& w) {
    if (!opt.viewOnly && texW > 0) s.sendMessage(m, w.data());
  };
  const auto deadline = Clock::now() + std::chrono::seconds(opt.seconds);

  while (running) {
    SDL_Event ev;
    bool redraw = false;
    if (SDL_WaitEventTimeout(&ev, 100)) {
      do {
        if (ev.type == SDL_EVENT_QUIT) { running = false; break; }
        if (ev.type == gFrameEvent) continue;
        if (ev.type == gStatusEvent) {
          std::lock_guard<std::mutex> lock(status.mu);
          if (status.fresh) {
            status.fresh = false;
            SDL_SetWindowTitle(window, (title + "  -  " + status.text).c_str());
          }
          continue;
        }
        if (ev.type == SDL_EVENT_DROP_FILE) {
          if (ev.drop.data) files.enqueue(ev.drop.data);
          continue;
        }
        if (ev.type == gClipboardEvent) {  // host -> local clipboard
          std::lock_guard<std::mutex> lock(clip.mu);
          if (clip.fresh) {
            clip.fresh = false;
            clipSynced = clip.text;
            char* cur = SDL_GetClipboardText();  // skip rewriting identical text
            if (toLf(cur ? cur : "") != clip.text) SDL_SetClipboardText(clip.text.c_str());
            SDL_free(cur);
            if (opt.stats) std::printf("  clipboard <- host (%zu bytes)\n", clip.text.size());
          }
          continue;
        }
        if (ev.type == SDL_EVENT_CLIPBOARD_UPDATE) {  // local clipboard -> host
          if (opt.clipboard && !ev.clipboard.owner && SDL_HasClipboardText()) {
            char* raw = SDL_GetClipboardText();
            std::string text = toLf(raw ? raw : "");
            SDL_free(raw);
            if (!text.empty() && text != clipSynced && text.size() <= kMaxClipboardBytes) {
              clipSynced = text;
              Writer cw;
              cw.put(static_cast<uint32_t>(ClipFormat::Text)).bytes(text.data(), text.size());
              s.sendMessage(Msg::Clipboard, cw.data());
              if (opt.stats) std::printf("  clipboard -> host (%zu bytes)\n", text.size());
            }
          }
          continue;
        }
        if (ev.type >= SDL_EVENT_WINDOW_FIRST && ev.type <= SDL_EVENT_WINDOW_LAST) redraw = true;
        SDL_ConvertEventToRenderCoordinates(renderer, &ev);  // window -> remote pixels
        switch (ev.type) {
          case SDL_EVENT_MOUSE_MOTION: {
            if (ev.motion.x < 0 || ev.motion.y < 0 || ev.motion.x >= texW || ev.motion.y >= texH) break;
            Writer w;
            w.put(normalize(ev.motion.x, texW)).put(normalize(ev.motion.y, texH));
            sendInput(Msg::MouseMove, w);
            break;
          }
          case SDL_EVENT_MOUSE_BUTTON_DOWN:
          case SDL_EVENT_MOUSE_BUTTON_UP: {
            Writer w;
            w.put<uint8_t>(ev.button.button).put<uint8_t>(ev.button.down ? 1 : 0);
            sendInput(Msg::MouseButton, w);
            break;
          }
          case SDL_EVENT_MOUSE_WHEEL: {
            float sign = ev.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.0f : 1.0f;
            Writer w;
            w.put(static_cast<int16_t>(std::lround(ev.wheel.x * 120 * sign)))
                .put(static_cast<int16_t>(std::lround(ev.wheel.y * 120 * sign)));
            sendInput(Msg::MouseWheel, w);
            break;
          }
          case SDL_EVENT_KEY_DOWN:
          case SDL_EVENT_KEY_UP: {
            Writer w;
            w.put(static_cast<uint16_t>(ev.key.scancode)).put<uint8_t>(ev.key.down ? 1 : 0);
            sendInput(Msg::Key, w);
            break;
          }
          default: break;
        }
      } while (running && SDL_PollEvent(&ev));
    }
    if (opt.seconds > 0 && Clock::now() >= deadline) running = false;

    {
      std::lock_guard<std::mutex> lock(shared.mu);
      if (shared.fresh) {
        if (!texture || texW != shared.width || texH != shared.height || texYuv != shared.isYuv) {
          if (texture) SDL_DestroyTexture(texture);
          texW = shared.width;
          texH = shared.height;
          texYuv = shared.isYuv;
          texture = makeTexture(renderer, texYuv, texW, texH);
          SDL_SetRenderLogicalPresentation(renderer, texW, texH, SDL_LOGICAL_PRESENTATION_LETTERBOX);
        }
        if (texYuv)
          SDL_UpdateYUVTexture(texture, nullptr, shared.yuv.y.data(), shared.yuv.pitchY,
                               shared.yuv.u.data(), shared.yuv.pitchUV, shared.yuv.v.data(),
                               shared.yuv.pitchUV);
        else
          SDL_UpdateTexture(texture, nullptr, shared.bgra.data(), texW * 4);
        shared.fresh = false;
        redraw = true;
      }
    }
    if (redraw) {
      SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
      SDL_RenderClear(renderer);
      if (texture) SDL_RenderTexture(renderer, texture, nullptr, nullptr);
      SDL_RenderPresent(renderer);
    }
  }

  running = false;
  sock.shutdown();
  net.join();
  if (!opt.savePath.empty()) saveSnapshot(shared, opt.savePath);
  if (texture) SDL_DestroyTexture(texture);
  SDL_DestroyRenderer(renderer);
  SDL_DestroyWindow(window);
  SDL_Quit();
  return 0;
}
