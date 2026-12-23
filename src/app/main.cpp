// rdesk: the GUI app. One window to share this computer and to control another one: the main
// window (Home), or the remote screen (ViewerSession). Built with Dear ImGui on SDL3.
#ifdef _WIN32
#include <windows.h>
#endif

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>

#include <chrono>
#include <cstdio>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "app/home.h"
#include "app/settings.h"
#if RDESK_HAS_HOST
#include "app/tray.h"
#endif
#include "app/ui.h"
#include "common/clipfiles.h"
#include "common/net.h"
#include "common/secure.h"
#include "viewer/viewer_session.h"

using namespace rd;

namespace {

// Files picked in the "Send files" dialog (its callback may run on another thread).
struct PickedFiles {
  std::mutex mu;
  std::vector<std::string> paths;
};

void SDLCALL onFilesPicked(void* userdata, const char* const* list, int) {
  if (!list) return;
  auto* picked = static_cast<PickedFiles*>(userdata);
  std::lock_guard<std::mutex> lock(picked->mu);
  for (; *list; ++list) picked->paths.emplace_back(*list);
}

}  // namespace

int main(int, char**) {
#ifdef _WIN32
  // Physical pixels everywhere: the screen capture and mouse mapping rely on it.
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
#endif
  if (!netInit() || !cryptoInit()) return 1;
  SDL_SetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE, "0");  // closing it can also mean: behind the icon
  if (!SDL_Init(SDL_INIT_VIDEO)) return 1;

  const float uiScale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
  SDL_Window* window = SDL_CreateWindow("rdesk", int(980 * uiScale), int(640 * uiScale),
                                        SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY);
  SDL_Renderer* renderer = window ? SDL_CreateRenderer(window, nullptr) : nullptr;
  if (!renderer) {
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "rdesk", SDL_GetError(), nullptr);
    return 1;
  }
  SDL_SetRenderVSync(renderer, 1);
  SDL_SetWindowMinimumSize(window, int(560 * uiScale), int(420 * uiScale));
  SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
  SDL_ShowWindow(window);

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;  // our own settings file instead
  ui::setup(uiScale);
  ImGui_ImplSDL3_InitForSDLRenderer(window, renderer);
  ImGui_ImplSDLRenderer3_Init(renderer);

  ActivityLog activity;
  Settings settings;
  settings.load();
  Home home(settings, activity, uiScale);
#if RDESK_HAS_HOST
  Tray tray(window, home.host());
  bool hostAsked = false;  // the user was told that a download waits
#endif

  std::unique_ptr<ViewerSession> session;
  std::future<bool> connecting;
  std::string connectErr;  // written by the connect task
  bool giveUp = false;     // the window was closed while connecting
  PickedFiles picked;
  bool remote = false, fullscreen = false;
  float toolbarH = 0;
  std::string fileStatus;  // the toolbar's last one, and since when
  double fileStatusTime = 0;

  auto leaveRemote = [&](const std::string& why) {
    if (session) session->disconnect();
    session.reset();
    remote = false;
    if (fullscreen) { SDL_SetWindowFullscreen(window, false); fullscreen = false; }
    SDL_SetWindowTitle(window, "rdesk");
    home.ended(why);
  };

  bool running = true;
  int busyFrames = 2;  // render a few frames after any event (ImGui needs them)
  while (running) {
    // ---- events ----
    SDL_Event ev;
    int timeout = remote ? 16 : busyFrames > 0 ? 0 : connecting.valid() ? 50 : 250;
    if (SDL_WaitEventTimeout(&ev, timeout)) {
      busyFrames = 3;
      do {
        ImGui_ImplSDL3_ProcessEvent(&ev);
        if (ev.type == SDL_EVENT_QUIT) running = false;
        const bool close = ev.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED;
        const bool minimize = ev.type == SDL_EVENT_WINDOW_MINIMIZED &&
                              SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED;  // not open again since
        if ((close || minimize) && ev.window.windowID == SDL_GetWindowID(window)) {
#if RDESK_HAS_HOST
          const bool hides = tray.hideWindow();
#else
          const bool hides = false;
#endif
          if (close && !hides) running = false;
          if (close && remote) leaveRemote("");
          if (close) giveUp = connecting.valid();
        }
        if (remote && session) {
          if (ev.type == ViewerSession::sdlEventType() && ev.user.code == ViewerSession::kEnded) {
            leaveRemote("Disconnected: " + session->endReason());
            continue;
          }
          bool overUi = io.WantCaptureMouse;
          session->handleEvent(ev, !overUi, !io.WantCaptureKeyboard);
        }
      } while (SDL_PollEvent(&ev));
    } else if (busyFrames > 0) {
      --busyFrames;
    }

    // ---- background work ----
    if (connecting.valid() &&
        connecting.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
      if (connecting.get() && !giveUp) {
        remote = true;
        SDL_SetWindowTitle(window, ("rdesk - " + home.target()).c_str());
        home.connected();
      } else {
        home.failed(giveUp ? "" : connectErr);
        session.reset();
      }
      giveUp = false;
    }
    {
      std::lock_guard<std::mutex> lock(picked.mu);
      if (remote && session)
        for (const auto& p : picked.paths) session->sendFile(p);
      picked.paths.clear();
    }
    if (remote && session) session->update(renderer);
    // While the pointer shows the remote cursor, ImGui must leave it alone.
    if (remote && session && session->localCursorActive())
      io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    else
      io.ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;

#if RDESK_HAS_HOST
    tray.update(/*inUse=*/remote || connecting.valid());
    if (tray.quit()) running = false;
    // With the window open, whoever controls this computer sees the Dock icon jump.
    const bool hostAsks = home.host().copiedFiles().state == ClipFiles::Download::State::Waiting;
    if (hostAsks && !hostAsked) SDL_FlashWindow(window, SDL_FLASH_BRIEFLY);
    hostAsked = hostAsks;
#endif

    // Awake while this computer is shared or shows another one. SDL's default is always.
    bool inUse = remote;
#if RDESK_HAS_HOST
    inUse = inUse || home.host().running();
#endif
    if (inUse && SDL_ScreenSaverEnabled()) SDL_DisableScreenSaver();
    if (!inUse && !SDL_ScreenSaverEnabled()) SDL_EnableScreenSaver();

    const auto unseen = SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED;
    home.setVisible(!remote && !(SDL_GetWindowFlags(window) & unseen));

    // ---- UI ----
    ImGui_ImplSDLRenderer3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    const ImGuiViewport* vp = ImGui::GetMainViewport();

    if (remote && session) {
      // Toolbar along the top; the remote screen fills the rest.
      ImGui::SetNextWindowPos(vp->Pos);
      ImGui::SetNextWindowSize(ImVec2(vp->Size.x, 0));
      ImGui::Begin("##toolbar", nullptr,
                   ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                       ImGuiWindowFlags_AlwaysAutoResize);
      if (ImGui::Button("Disconnect")) leaveRemote("");
      if (session) {
        ImGui::SameLine();
        bool vo = session->viewOnly();
        if (ImGui::Checkbox("View only", &vo)) session->setViewOnly(vo);
        if (session->keysDiffer() && !vo) {  // one of the two computers is a Mac
          ImGui::SameLine();
          if (ImGui::Checkbox("Swap Cmd/Ctrl", &settings.swapKeys)) {
            session->setSwapKeys(settings.swapKeys);
            settings.save();
          }
          ImGui::SetItemTooltip("On: shortcuts work as on this computer.\n"
                                "Off: Ctrl stays Ctrl, and Cmd is the Windows key.");
        }
        ImGui::SameLine();
        if (ImGui::Button("Send files...")) SDL_ShowOpenFileDialog(onFilesPicked, &picked, window, nullptr, 0, nullptr, true);
        ImGui::SameLine();
        if (ImGui::Button(fullscreen ? "Exit full screen" : "Full screen")) {
          fullscreen = !fullscreen;
          SDL_SetWindowFullscreen(window, fullscreen);
        }
        const ViewerStats st = session->stats();
        char stats[128];
        std::snprintf(stats, sizeof stats, "%.0f fps  %.1f Mbit/s  |  %dx%d %s  |  decode %.1f ms", st.fps, st.mbps,
                      session->remoteWidth(), session->remoteHeight(),
                      session->codec() == Codec::H264 ? "H.264" : "JPEG", st.decodeMs);
        // Instead of the numbers: files on their way, and for a while what became of them.
        if (const std::string now = session->statusLine(); now != fileStatus) {
          fileStatus = now;
          fileStatusTime = ImGui::GetTime();
        }
        const bool files = !fileStatus.empty() && ImGui::GetTime() - fileStatusTime < 30;
        const std::string info = home.targetName() + "  |  " + (files ? fileStatus : stats);
        ImGui::SameLine();
        ImGui::TextColored(ui::kDim, "%s", ui::fit(info, ImGui::GetContentRegionAvail().x).c_str());
        ImGui::SetItemTooltip("Drop files on the window to send them to the remote computer");
      }
      toolbarH = ImGui::GetWindowHeight();
      ImGui::End();
      const ClipFiles::Download copied = session ? session->copiedFiles() : ClipFiles::Download{};
      if (ui::worthShowing(copied)) {  // on top of the picture, which would jump if this took room from it
        const float gap = 10 * uiScale;
        ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x - gap, vp->Pos.y + toolbarH + gap),
                                ImGuiCond_Always, ImVec2(1, 0));
        ImGui::Begin("##copied", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing);
        switch (ui::copiedFiles(copied)) {
          case ui::CopiedClick::Download: session->downloadCopied(); break;
          case ui::CopiedClick::Dismiss: session->dismissCopied(); break;
          case ui::CopiedClick::None: break;
        }
        ImGui::End();
      }
    } else if (const std::optional<ViewerConfig> target = home.draw(connecting.valid())) {
      session = std::make_unique<ViewerSession>([&activity](const std::string& line) { activity.add(line); });
      connecting = std::async(std::launch::async, [cfg = *target, s = session.get(), &connectErr] {
        return s->connect(cfg, connectErr);
      });
    }

    // ---- draw ----
    ImGui::Render();
    SDL_SetRenderScale(renderer, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
    SDL_SetRenderDrawColor(renderer, 21, 23, 28, 255);
    SDL_RenderClear(renderer);
    if (remote && session) {
      SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
      SDL_FRect area{0, toolbarH, vp->Size.x, vp->Size.y - toolbarH};
      SDL_RenderFillRect(renderer, &area);
      session->render(renderer, area);
    }
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
    SDL_RenderPresent(renderer);
  }

  if (connecting.valid()) connecting.wait();
  session.reset();  // before the renderer (owns a texture)
#if RDESK_HAS_HOST
  home.host().stop();
#endif
  settings.save();
  ImGui_ImplSDLRenderer3_Shutdown();
  ImGui_ImplSDL3_Shutdown();
  ImGui::DestroyContext();
  SDL_DestroyRenderer(renderer);
  SDL_DestroyWindow(window);
  SDL_Quit();
  return 0;
}
