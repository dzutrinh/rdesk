// rdesk-viewer: shows a remote screen and sends mouse/keyboard input to it.
// Command-line front end for ViewerSession (the rdesk GUI app uses it too).
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "common/discovery.h"
#include "common/net.h"
#include "common/secure.h"
#include "viewer/viewer_session.h"

using namespace rd;
using Clock = std::chrono::steady_clock;

namespace {

struct Options {
  ViewerConfig cfg;
  int seconds = 0;                     // quit after N seconds (0 = run until closed)
  std::string savePath;                // on exit, save the last picture as JPEG
  std::vector<std::string> sendFiles;  // send right after connecting
  bool find = false;                   // only list the hosts on the network
};

void usage() {
  std::printf(
      "usage: rdesk-viewer <host> --password P [--port N] [--view-only] [--no-clipboard] [--stats]\n"
      "                    [--no-swap-keys] [--seconds N] [--save last.jpg] [--send FILE]...\n"
      "                    [--paste-limit MB] [--pull-dir DIR]\n"
      "       rdesk-viewer --find    lists the computers on this network that share their screen\n"
      "  Drop files on the window to send them to the host. --send FILE does the\n"
      "  same from the command line (repeatable).\n"
      "  --no-swap-keys between a Mac and a PC, Cmd and Ctrl trade places; this keeps them\n"
      "  --paste-limit MB  on macOS: files copied on the host are downloaded at once, to be\n"
      "                 pasted here, if they aren't larger than this together (default: 200)\n"
      "  --seconds N    quit after N seconds; with --save, handy for tests\n"
      "  --save FILE    on exit, write the last picture shown to FILE as JPEG\n"
      "  --pull-dir DIR save files copied on the host into DIR right away\n"
      "  Files copied on either side can be pasted on the other (Windows).\n");
}

bool parseArgs(int argc, char** argv, Options& o) {
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
    const char* v = nullptr;
    if (a == "--port" && (v = next())) o.cfg.port = static_cast<uint16_t>(std::atoi(v));
    else if (a == "--password" && (v = next())) o.cfg.password = v;
    else if (a == "--view-only") o.cfg.viewOnly = true;
    else if (a == "--no-clipboard") o.cfg.clipboard = false;
    else if (a == "--no-swap-keys") o.cfg.swapKeys = false;
    else if (a == "--paste-limit" && (v = next())) o.cfg.pasteLimit = std::strtoull(v, nullptr, 10) * 1'000'000;
    else if (a == "--stats") o.cfg.logStats = true;
    else if (a == "--seconds" && (v = next())) o.seconds = std::atoi(v);
    else if (a == "--save" && (v = next())) o.savePath = v;
    else if (a == "--send" && (v = next())) o.sendFiles.push_back(v);
    else if (a == "--pull-dir" && (v = next())) o.cfg.pullDir = v;
    else if (a == "--find") o.find = true;
    else if (!a.empty() && a[0] != '-' && o.cfg.host.empty()) o.cfg.host = a;
    else { usage(); return false; }
  }
  if (o.cfg.host.empty() && !o.find) { usage(); return false; }
  return true;
}

int findHosts() {
  HostFinder finder;
  finder.setActive(true);
  std::this_thread::sleep_for(std::chrono::milliseconds(2500));  // it asks four times in this time
  const std::vector<FoundHost> hosts = finder.hosts();
  for (const FoundHost& h : hosts)
    std::printf("%-21s %s%s%s\n", h.address().c_str(), h.name.c_str(), h.busy ? "  (in use)" : "",
                h.version == kProtocolVersion ? "" : "  (incompatible rdesk version)");
  if (!hosts.empty()) return 0;
  switch (finder.state()) {
    case HostFinder::State::Searching: std::fprintf(stderr, "no computer answered\n"); break;
    case HostFinder::State::NoNetwork: std::fprintf(stderr, "no network connection\n"); break;
    case HostFinder::State::Blocked:
      std::fprintf(stderr, "macOS is blocking it: see System Settings > Privacy & Security > Local Network\n");
      break;
  }
  return 1;
}

}  // namespace

int main(int argc, char** argv) {
  Options opt;
  if (!parseArgs(argc, argv, opt)) return 1;
  setvbuf(stdout, nullptr, _IONBF, 0);
  if (!netInit() || !cryptoInit()) { std::fprintf(stderr, "init failed\n"); return 1; }
  if (opt.find) return findHosts();
  if (!SDL_Init(SDL_INIT_VIDEO)) { std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError()); return 1; }

  // Must be destroyed (with its texture) before the renderer: see the end of main.
  auto session = std::make_unique<ViewerSession>(
      [](const std::string& line) { std::printf("%s\n", line.c_str()); });
  std::string err;
  if (!session->connect(opt.cfg, err)) { std::fprintf(stderr, "%s\n", err.c_str()); return 1; }
  if (session->keysDiffer() && session->swapKeys() && !opt.cfg.viewOnly)
    std::printf("Cmd and Ctrl trade places (--no-swap-keys to keep them)\n");

  // Initial window: remote size, scaled down to fit 85% of the usable desktop.
  int winW = session->remoteWidth(), winH = session->remoteHeight();
  SDL_Rect usable;
  if (SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &usable)) {
    double scale = std::min({1.0, usable.w * 0.85 / winW, usable.h * 0.85 / winH});
    winW = static_cast<int>(winW * scale);
    winH = static_cast<int>(winH * scale);
  }
  const std::string title = "rdesk - " + opt.cfg.host + (opt.cfg.viewOnly ? " (view only)" : "");
  SDL_Window* window = SDL_CreateWindow(title.c_str(), winW, winH, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
  SDL_Renderer* renderer = window ? SDL_CreateRenderer(window, nullptr) : nullptr;
  if (!renderer) { std::fprintf(stderr, "SDL window: %s\n", SDL_GetError()); return 1; }

  for (const std::string& f : opt.sendFiles) session->sendFile(f);
  const auto deadline = Clock::now() + std::chrono::seconds(opt.seconds);
  bool running = true;

  while (running) {
    SDL_Event ev;
    bool redraw = false;
    if (SDL_WaitEventTimeout(&ev, 100)) {
      do {
        if (ev.type == SDL_EVENT_QUIT) { running = false; break; }
        if (ev.type == ViewerSession::sdlEventType()) {
          if (ev.user.code == ViewerSession::kEnded) { running = false; break; }
          if (ev.user.code == ViewerSession::kStatus)
            SDL_SetWindowTitle(window, (title + "  -  " + session->statusLine()).c_str());
        }
        if (ev.type >= SDL_EVENT_WINDOW_FIRST && ev.type <= SDL_EVENT_WINDOW_LAST) redraw = true;
        session->handleEvent(ev, true, true);
      } while (running && SDL_PollEvent(&ev));
    }
    if (opt.seconds > 0 && Clock::now() >= deadline) running = false;

    if (session->update(renderer) || redraw) {
      matchRenderScaleToWindow(window, renderer);
      int w = 0, h = 0;
      SDL_GetWindowSize(window, &w, &h);
      SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
      SDL_RenderClear(renderer);
      session->render(renderer, SDL_FRect{0, 0, float(w), float(h)});
      SDL_RenderPresent(renderer);
    }
  }

  if (!session->active() && !session->endReason().empty() && session->endReason() != "disconnected")
    std::printf("%s\n", session->endReason().c_str());
  if (!opt.savePath.empty()) {
    if (session->saveSnapshot(opt.savePath))
      std::printf("saved %dx%d picture to %s\n", session->remoteWidth(), session->remoteHeight(),
                  opt.savePath.c_str());
    else
      std::fprintf(stderr, "no picture to save\n");
  }
  session.reset();
  SDL_DestroyRenderer(renderer);
  SDL_DestroyWindow(window);
  SDL_Quit();
  return 0;
}
