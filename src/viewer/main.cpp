// rdesk-viewer: shows a remote screen and sends mouse/keyboard input to it.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <atomic>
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

using namespace rd;

namespace {

struct Options {
  std::string host;
  uint16_t port = kDefaultPort;
  std::string password;
  bool viewOnly = false;
  std::string savePath;  // save the first frame as JPEG and exit (for testing)
};

void usage() {
  std::printf(
      "usage: rdesk-viewer <host> --password P [--port N] [--view-only] [--save first.jpg]\n");
}

bool parseArgs(int argc, char** argv, Options& o) {
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
    const char* v = nullptr;
    if (a == "--port" && (v = next())) o.port = static_cast<uint16_t>(std::atoi(v));
    else if (a == "--password" && (v = next())) o.password = v;
    else if (a == "--view-only") o.viewOnly = true;
    else if (a == "--save" && (v = next())) o.savePath = v;
    else if (!a.empty() && a[0] != '-' && o.host.empty()) o.host = a;
    else { usage(); return false; }
  }
  if (o.host.empty()) { usage(); return false; }
  return true;
}

// Latest decoded frame, handed from the network thread to the UI thread.
struct SharedFrame {
  std::mutex mu;
  std::vector<uint8_t> pixels;
  int width = 0, height = 0;
  bool fresh = false;
};

Uint32 gFrameEvent = 0;

void receiveLoop(SecureChannel& s, SharedFrame& shared, std::atomic<bool>& running, const Options& opt) {
  JpegDecoder dec;
  std::vector<uint8_t> payload, pixels;
  Msg type;
  bool saved = false;
  while (running && s.recvMessage(type, payload)) {
    if (type != Msg::Frame) continue;
    Reader r(payload);
    uint32_t w = 0, h = 0;
    if (!r.get(w) || !r.get(h)) continue;

    if (!opt.savePath.empty() && !saved) {
      if (FILE* f = std::fopen(opt.savePath.c_str(), "wb")) {
        std::fwrite(r.rest(), 1, r.remaining(), f);
        std::fclose(f);
        std::printf("saved %ux%u frame (%zu bytes) to %s\n", w, h, r.remaining(), opt.savePath.c_str());
      }
      saved = true;
      break;
    }

    int dw, dh;
    if (!dec.decode(r.rest(), r.remaining(), pixels, dw, dh)) continue;
    {
      std::lock_guard<std::mutex> lock(shared.mu);
      shared.pixels.swap(pixels);
      shared.width = dw;
      shared.height = dh;
      shared.fresh = true;
    }
    SDL_Event ev{};
    ev.type = gFrameEvent;
    SDL_PushEvent(&ev);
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
  uint32_t remoteW = 0, remoteH = 0;
  Reader wr(payload);
  if (type != Msg::Welcome || !wr.get(remoteW) || !wr.get(remoteH)) {
    std::fprintf(stderr, "unexpected reply from host\n");
    return 1;
  }
  std::printf("connected (encrypted): remote screen %ux%u\n", remoteW, remoteH);

  if (!SDL_Init(SDL_INIT_VIDEO)) { std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError()); return 1; }
  gFrameEvent = SDL_RegisterEvents(1);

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

  SharedFrame shared;
  std::atomic<bool> running{true};
  std::thread net(receiveLoop, std::ref(s), std::ref(shared), std::ref(running), std::cref(opt));

  auto sendInput = [&](Msg m, const Writer& w) {
    if (!opt.viewOnly && texW > 0) s.sendMessage(m, w.data());
  };

  while (running) {
    SDL_Event ev;
    if (!SDL_WaitEvent(&ev)) break;
    do {
      if (ev.type == SDL_EVENT_QUIT) { running = false; break; }
      if (ev.type == gFrameEvent) continue;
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

    bool redraw = false;
    {
      std::lock_guard<std::mutex> lock(shared.mu);
      if (shared.fresh) {
        if (!texture || texW != shared.width || texH != shared.height) {
          if (texture) SDL_DestroyTexture(texture);
          texW = shared.width;
          texH = shared.height;
          texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888,
                                      SDL_TEXTUREACCESS_STREAMING, texW, texH);
          SDL_SetRenderLogicalPresentation(renderer, texW, texH, SDL_LOGICAL_PRESENTATION_LETTERBOX);
        }
        SDL_UpdateTexture(texture, nullptr, shared.pixels.data(), texW * 4);
        shared.fresh = false;
        redraw = true;
      }
    }
    if (redraw || texture) {
      SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
      SDL_RenderClear(renderer);
      if (texture) SDL_RenderTexture(renderer, texture, nullptr, nullptr);
      SDL_RenderPresent(renderer);
    }
  }

  running = false;
  sock.shutdown();
  net.join();
  if (texture) SDL_DestroyTexture(texture);
  SDL_DestroyRenderer(renderer);
  SDL_DestroyWindow(window);
  SDL_Quit();
  return 0;
}
