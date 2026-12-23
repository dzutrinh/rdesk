// rdesk: the GUI app. One window to share this computer (HostServer) and to
// control another one (ViewerSession). Built with Dear ImGui on SDL3.
#ifdef _WIN32
#include <windows.h>
#endif

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>

#include <algorithm>
#include <chrono>
#include <ctime>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "common/clipfiles.h"
#include "common/net.h"
#include "common/paths.h"
#include "common/secure.h"
#include "viewer/viewer_session.h"
#if RDESK_HAS_HOST
#include "host/host_server.h"
#endif

using namespace rd;

namespace {

// ---- activity log (any thread) -------------------------------------------------

struct ActivityLog {
  std::mutex mu;
  std::deque<std::string> lines;
  bool added = false;
  void add(const std::string& line) {
    auto t = std::time(nullptr);
    char stamp[16];
    std::strftime(stamp, sizeof stamp, "%H:%M:%S ", std::localtime(&t));
    std::lock_guard<std::mutex> lock(mu);
    lines.push_back(stamp + line);
    if (lines.size() > 300) lines.pop_front();
    added = true;
  }
};

// ---- settings (prefs folder, key=value) ----------------------------------------

struct Settings {
  std::vector<std::string> recent;  // most recent first; never passwords
  uint16_t hostPort = kDefaultPort;
  bool hostAllowControl = true, hostClipboard = true, hostFiles = true;
  std::string filesDir;  // empty = Downloads/rdesk
  bool viewOnly = false, viewerClipboard = true, swapKeys = true;
};

std::filesystem::path settingsPath() {
  char* pref = SDL_GetPrefPath("rdesk", "rdesk");
  std::filesystem::path p = pref ? pathFromUtf8(pref) / "settings.ini" : std::filesystem::path("rdesk.ini");
  SDL_free(pref);
  return p;
}

void loadSettings(Settings& s) {
  std::ifstream in(settingsPath());
  std::string line;
  while (std::getline(in, line)) {
    size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    std::string k = line.substr(0, eq), v = line.substr(eq + 1);
    if (k == "recent" && !v.empty() && s.recent.size() < 8) s.recent.push_back(v);
    else if (k == "host_port") s.hostPort = static_cast<uint16_t>(std::atoi(v.c_str()));
    else if (k == "host_allow_control") s.hostAllowControl = v == "1";
    else if (k == "host_clipboard") s.hostClipboard = v == "1";
    else if (k == "host_files") s.hostFiles = v == "1";
    else if (k == "files_dir") s.filesDir = v;
    else if (k == "view_only") s.viewOnly = v == "1";
    else if (k == "viewer_clipboard") s.viewerClipboard = v == "1";
    else if (k == "swap_keys") s.swapKeys = v == "1";
  }
  if (s.hostPort == 0) s.hostPort = kDefaultPort;
}

void saveSettings(const Settings& s) {
  std::ofstream out(settingsPath(), std::ios::trunc);
  for (const auto& r : s.recent) out << "recent=" << r << "\n";
  out << "host_port=" << s.hostPort << "\n"
      << "host_allow_control=" << s.hostAllowControl << "\n"
      << "host_clipboard=" << s.hostClipboard << "\n"
      << "host_files=" << s.hostFiles << "\n"
      << "files_dir=" << s.filesDir << "\n"
      << "view_only=" << s.viewOnly << "\n"
      << "viewer_clipboard=" << s.viewerClipboard << "\n"
      << "swap_keys=" << s.swapKeys << "\n";
}

// "host", "host:port" -> host, port
bool parseAddress(const std::string& in, std::string& host, uint16_t& port) {
  std::string s = in;
  while (!s.empty() && s.back() == ' ') s.pop_back();
  while (!s.empty() && s.front() == ' ') s.erase(s.begin());
  if (s.empty()) return false;
  port = kDefaultPort;
  size_t colon = s.rfind(':');
  if (colon != std::string::npos && s.find(':') == colon) {  // one colon: host:port
    int p = std::atoi(s.c_str() + colon + 1);
    if (p <= 0 || p > 65535) return false;
    port = static_cast<uint16_t>(p);
    s = s.substr(0, colon);
  }
  host = s;
  return !host.empty();
}

void openFolder(const std::string& utf8Path) {
  std::error_code ec;
  std::filesystem::create_directories(pathFromUtf8(utf8Path), ec);
  std::string url = (utf8Path.starts_with('/') ? "file://" : "file:///") + utf8Path;  // C:\... or /...
  for (char& c : url)
    if (c == '\\') c = '/';
  SDL_OpenURL(url.c_str());
}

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

void loadFont(float baseSize) {
  ImGuiIO& io = ImGui::GetIO();
  const char* candidates[] = {
#ifdef _WIN32
      "C:\\Windows\\Fonts\\segoeui.ttf",
#elif defined(__APPLE__)
      "/System/Library/Fonts/Supplemental/Arial.ttf",
      "/Library/Fonts/Arial Unicode.ttf",
#else
      "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
#endif
  };
  for (const char* path : candidates) {
    std::error_code ec;
    if (std::filesystem::exists(path, ec) && io.Fonts->AddFontFromFileTTF(path, baseSize)) return;
  }
  io.Fonts->AddFontDefault();  // ASCII only
}

const ImVec4 kRed(0.95f, 0.45f, 0.40f, 1.0f);
const ImVec4 kGreen(0.45f, 0.85f, 0.50f, 1.0f);
const ImVec4 kDim(0.65f, 0.65f, 0.70f, 1.0f);

// Big selectable value with a Copy button.
void copyableValue(const char* label, const std::string& value) {
  ImGui::TextColored(kDim, "%s", label);
  ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.6f);
  ImGui::TextUnformatted(value.c_str());
  ImGui::PopFont();
  ImGui::SameLine();
  ImGui::PushID(label);
  if (ImGui::SmallButton("Copy")) ImGui::SetClipboardText(value.c_str());
  ImGui::PopID();
}

// Files copied on the other computer. On macOS they are downloaded before they can be pasted, large
// ones only when asked to; elsewhere there is never anything to show.
bool worthShowing(const ClipFiles::Download& d) {
  using State = ClipFiles::Download::State;
  if (d.state == State::Running) return d.seconds > 0.4;  // small files are here before anyone looks
  if (d.state == State::Ready) return d.took > 0.4 && d.seconds < 5;
  return d.state != State::None;
}

std::string sizeText(uint64_t bytes) {
  char s[32];
  std::snprintf(s, sizeof s, bytes < 1'000'000'000 ? "%.1f MB" : "%.2f GB", bytes / (bytes < 1'000'000'000 ? 1e6 : 1e9));
  return s;
}

template <class Session>  // HostServer or ViewerSession
void showCopiedFiles(Session& session, const ClipFiles::Download& d) {
  using State = ClipFiles::Download::State;
  const std::string files = d.total.files == 1 ? "1 file" : std::to_string(d.total.files) + " files";
  const std::string size = sizeText(d.total.bytes);
  const char *start = nullptr, *cancel = "Dismiss";
  ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetFontSize() * 24);
  switch (d.state) {
    case State::None: break;
    case State::Waiting:
      ImGui::Text("Copied on the other computer: %s, %s", files.c_str(), size.c_str());
      start = "Download";
      break;
    case State::Running:
      ImGui::Text("Downloading %s: %s of %s", files.c_str(), sizeText(d.done).c_str(), size.c_str());
      ImGui::ProgressBar(d.total.bytes ? float(double(d.done) / d.total.bytes) : 0,
                         ImVec2(ImGui::GetFontSize() * 20, 0));
      cancel = "Cancel";
      break;
    case State::Ready:
      ImGui::TextColored(kGreen, "%s, %s: ready to paste", files.c_str(), size.c_str());
      cancel = nullptr;
      break;
    case State::Held:
      ImGui::Text("Downloaded: %s, %s. Something else was copied meanwhile and is still on the clipboard.",
                  files.c_str(), size.c_str());
      start = "Copy the files";
      break;
    case State::Failed:
      ImGui::TextColored(kRed, "Download failed: %s", d.error.c_str());
      start = "Try again";
      break;
  }
  ImGui::PopTextWrapPos();
  if (start && ImGui::Button(start)) session.downloadCopied();
  if (start) ImGui::SameLine();
  if (cancel && ImGui::Button(cancel)) session.dismissCopied();
}

}  // namespace

int main(int, char**) {
#ifdef _WIN32
  // Physical pixels everywhere: the screen capture and mouse mapping rely on it.
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
#endif
  if (!netInit() || !cryptoInit()) return 1;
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
  ImGui::StyleColorsDark();
  ImGuiStyle& style = ImGui::GetStyle();
  style.WindowRounding = 0;
  style.FrameRounding = 4;
  style.ScaleAllSizes(uiScale);
  style.FontScaleDpi = uiScale;
  loadFont(16.0f);
  ImGui_ImplSDL3_InitForSDLRenderer(window, renderer);
  ImGui_ImplSDLRenderer3_Init(renderer);

  ActivityLog activity;
  auto logLine = [&activity](const std::string& line) { activity.add(line); };

  Settings settings;
  loadSettings(settings);
  const std::string localIp = localIPv4();

  // Host state
#if RDESK_HAS_HOST
  HostServer host(logLine);
  bool hostAsked = false;  // the user was told that a download waits
#endif
  char hostPassword[64];
  std::snprintf(hostPassword, sizeof hostPassword, "%s", randomPassword().c_str());
  int hostPort = settings.hostPort;
  std::string hostError;

  // Viewer state
  char address[256] = "";
  if (!settings.recent.empty()) std::snprintf(address, sizeof address, "%s", settings.recent.front().c_str());
  char viewerPassword[128] = "";
  std::string connectError, endMessage, connectedTo;
  std::unique_ptr<ViewerSession> session;
  std::future<bool> connecting;
  std::string connectErr;  // written by the connect task
  PickedFiles picked;
  bool remote = false, fullscreen = false;
  float toolbarH = 0;

  auto startConnect = [&] {
    std::string h;
    uint16_t p;
    if (!parseAddress(address, h, p)) { connectError = "Enter an address, like 192.168.1.20"; return; }
    if (!viewerPassword[0]) { connectError = "Enter the password shown on the other computer"; return; }
    ViewerConfig cfg;
    cfg.host = h;
    cfg.port = p;
    cfg.password = viewerPassword;
    cfg.viewOnly = settings.viewOnly;
    cfg.clipboard = settings.viewerClipboard;
    cfg.swapKeys = settings.swapKeys;
    cfg.canAsk = true;
    connectError.clear();
    endMessage.clear();
    connectedTo = address;
    session = std::make_unique<ViewerSession>(logLine);
    connecting = std::async(std::launch::async, [cfg, s = session.get(), &connectErr] {
      return s->connect(cfg, connectErr);
    });
  };

  auto leaveRemote = [&](const std::string& why) {
    if (session) session->disconnect();
    session.reset();
    remote = false;
    if (fullscreen) { SDL_SetWindowFullscreen(window, false); fullscreen = false; }
    SDL_SetWindowTitle(window, "rdesk");
    endMessage = why;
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
        if (ev.type == SDL_EVENT_QUIT ||
            (ev.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && ev.window.windowID == SDL_GetWindowID(window)))
          running = false;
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
      if (connecting.get()) {
        remote = true;
        SDL_SetWindowTitle(window, ("rdesk - " + connectedTo).c_str());
        auto& r = settings.recent;
        r.erase(std::remove(r.begin(), r.end(), std::string(address)), r.end());
        r.insert(r.begin(), address);
        if (r.size() > 8) r.resize(8);
        saveSettings(settings);
      } else {
        connectError = connectErr;
        if (!connectError.empty()) connectError[0] = static_cast<char>(std::toupper(connectError[0]));
        session.reset();
      }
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
    // Whoever controls this computer sees the Dock icon jump, even if the window is hidden.
    const ClipFiles::Download hostCopied = host.copiedFiles();
    const bool hostAsks = hostCopied.state == ClipFiles::Download::State::Waiting;
    if (hostAsks && !hostAsked) SDL_FlashWindow(window, SDL_FLASH_BRIEFLY);
    hostAsked = hostAsks;
#endif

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
            saveSettings(settings);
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
        ViewerStats st = session->stats();
        ImGui::SameLine();
        ImGui::TextColored(kDim, "  %s  |  %dx%d %s  |  %.0f fps  %.1f Mbit/s  decode %.1f ms",
                           connectedTo.c_str(), session->remoteWidth(), session->remoteHeight(),
                           session->codec() == Codec::H264 ? "H.264" : "JPEG", st.fps, st.mbps, st.decodeMs);
        std::string status = session->statusLine();
        if (!status.empty()) {
          ImGui::SameLine();
          ImGui::TextColored(kDim, "  |  %s", status.c_str());
        }
        ImGui::SetItemTooltip("Drop files on the window to send them to the remote computer");
      }
      toolbarH = ImGui::GetWindowHeight();
      ImGui::End();
      const ClipFiles::Download copied = session ? session->copiedFiles() : ClipFiles::Download{};
      if (worthShowing(copied)) {  // on top of the picture, which would jump if this took room from it
        const float gap = 10 * uiScale;
        ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x - gap, vp->Pos.y + toolbarH + gap),
                                ImGuiCond_Always, ImVec2(1, 0));
        ImGui::Begin("##copied", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing);
        showCopiedFiles(*session, copied);
        ImGui::End();
      }
    } else {
      ImGui::SetNextWindowPos(vp->WorkPos);
      ImGui::SetNextWindowSize(vp->WorkSize);
      ImGui::Begin("##home", nullptr,
                   ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                       ImGuiWindowFlags_NoBringToFrontOnFocus);
      ImGui::PushFont(nullptr, style.FontSizeBase * 1.5f);
      ImGui::TextUnformatted("rdesk");
      ImGui::PopFont();
      ImGui::SameLine();
      ImGui::TextColored(kDim, "  remote desktop, end-to-end encrypted");
      ImGui::Spacing();

      const float logH = ImGui::GetTextLineHeightWithSpacing() * 7;
      const bool twoColumns = ImGui::GetContentRegionAvail().x > 760 * uiScale;
      if (ImGui::BeginTable("panels", twoColumns ? 2 : 1, ImGuiTableFlags_BordersInnerV,
                            ImVec2(0, ImGui::GetContentRegionAvail().y - logH))) {
        // ---- left: share this computer ----
        ImGui::TableNextColumn();
        ImGui::SeparatorText("Allow remote control of this computer");
#if RDESK_HAS_HOST
        HostStatus hs = host.status();
        if (!host.running()) {
          ImGui::TextWrapped("Start sharing, then give the address and password to the person who "
                             "will connect.");
          ImGui::Spacing();
          ImGui::SetNextItemWidth(260 * uiScale);
          ImGui::InputText("Password##host", hostPassword, sizeof hostPassword);
          ImGui::SameLine();
          if (ImGui::Button("New")) std::snprintf(hostPassword, sizeof hostPassword, "%s", randomPassword().c_str());
          ImGui::SetNextItemWidth(260 * uiScale);
          ImGui::InputInt("Port", &hostPort);
          ImGui::Checkbox("Let them control the mouse and keyboard", &settings.hostAllowControl);
          ImGui::Checkbox("Sync clipboard", &settings.hostClipboard);
          static const bool canPasteFiles = ClipFiles::create() != nullptr;  // not on every OS yet
          ImGui::Checkbox(canPasteFiles ? "Allow file transfer (drop, copy and paste)"
                                        : "Allow file transfer (dropped files)", &settings.hostFiles);
          ImGui::Spacing();
          if (ImGui::Button("Start sharing", ImVec2(200 * uiScale, 0))) {
            HostConfig cfg;
            cfg.port = static_cast<uint16_t>(hostPort);
            cfg.password = hostPassword;
            cfg.viewOnly = !settings.hostAllowControl;
            cfg.clipboard = settings.hostClipboard;
            cfg.files = settings.hostFiles;
            cfg.filesDir = settings.filesDir;
            cfg.canAsk = true;
            hostError.clear();
            if (strlen(hostPassword) < 6) hostError = "Use a password of at least 6 characters.";
            else if (hostPort <= 0 || hostPort > 65535) hostError = "Port must be 1-65535.";
            else if (!host.start(cfg, hostError)) hostError = "Couldn't start: " + hostError;
            else {
              settings.hostPort = cfg.port;
              saveSettings(settings);
            }
          }
          if (!hostError.empty()) {  // can be several long lines (macOS permissions)
            ImGui::PushStyleColor(ImGuiCol_Text, kRed);
            ImGui::TextWrapped("%s", hostError.c_str());
            ImGui::PopStyleColor();
          }
        } else {
          std::string addr = localIp.empty() ? "(no network)" : localIp;
          if (hostPort != kDefaultPort) addr += ":" + std::to_string(hostPort);
          copyableValue("Address", addr);
          copyableValue("Password", hostPassword);
          ImGui::Spacing();
          if (hs.state == HostStatus::State::Connected) {
            ImGui::TextColored(kGreen, "Connected: %s", hs.peer.c_str());
            ImGui::TextColored(kDim, "%dx%d, %s, %.0f fps, %.1f Mbit/s", hs.width, hs.height,
                               hs.video.c_str(), hs.fps, hs.mbps);
            if (ImGui::Button("Disconnect them")) host.disconnect();
            ImGui::SameLine();
          } else {
            ImGui::TextColored(kDim, "Waiting for a connection...");
          }
          if (ImGui::Button("Stop sharing")) host.stop();
          ImGui::Spacing();
          ImGui::TextColored(kDim, "%s%s%s", settings.hostAllowControl ? "Control allowed" : "View only",
                             settings.hostClipboard ? ", clipboard sync" : "",
                             settings.hostFiles && settings.hostAllowControl ? ", file transfer" : "");
          if (settings.hostFiles && settings.hostAllowControl && !hs.filesDir.empty()) {
            ImGui::TextColored(kDim, "Received files: %s", hs.filesDir.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("Open")) openFolder(hs.filesDir);
          }
          if (worthShowing(hostCopied)) {
            ImGui::Spacing();
            showCopiedFiles(host, hostCopied);
          }
        }
#else
        ImGui::TextWrapped("Sharing this computer isn't available on this platform yet. "
                           "You can still control other computers.");
#endif
        // ---- right: control another computer ----
        if (twoColumns) ImGui::TableNextColumn();
        else ImGui::Spacing();
        ImGui::SeparatorText("Control a remote computer");
        const bool busy = connecting.valid();
        ImGui::BeginDisabled(busy);
        ImGui::SetNextItemWidth(260 * uiScale);
        ImGui::InputTextWithHint("Address", "192.168.1.20 or name:port", address, sizeof address);
        ImGui::SetNextItemWidth(260 * uiScale);
        bool enter = ImGui::InputText("Password##viewer", viewerPassword, sizeof viewerPassword,
                                      ImGuiInputTextFlags_Password | ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::Checkbox("View only (don't send mouse and keyboard)", &settings.viewOnly);
        ImGui::Checkbox("Sync clipboard##viewer", &settings.viewerClipboard);
        ImGui::Spacing();
        if (ImGui::Button("Connect", ImVec2(200 * uiScale, 0)) || enter) startConnect();
        ImGui::EndDisabled();
        if (busy) { ImGui::SameLine(); ImGui::TextColored(kDim, "Connecting..."); }
        if (!connectError.empty()) ImGui::TextColored(kRed, "%s", connectError.c_str());
        if (!endMessage.empty()) ImGui::TextColored(kDim, "%s", endMessage.c_str());

        if (!settings.recent.empty()) {
          ImGui::Spacing();
          ImGui::TextColored(kDim, "Recent");
          for (const auto& r : settings.recent)
            if (ImGui::Selectable(r.c_str(), r == address))
              std::snprintf(address, sizeof address, "%s", r.c_str());
        }
        ImGui::EndTable();
      }

      // ---- activity log ----
      ImGui::SeparatorText("Activity");
      ImGui::BeginChild("log", ImVec2(0, 0), ImGuiChildFlags_None);
      {
        std::lock_guard<std::mutex> lock(activity.mu);
        for (const auto& l : activity.lines) ImGui::TextColored(kDim, "%s", l.c_str());
        if (activity.added) { ImGui::SetScrollHereY(1.0f); activity.added = false; }
      }
      ImGui::EndChild();
      ImGui::End();
    }

    // ---- draw ----
    ImGui::Render();
    SDL_SetRenderScale(renderer, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
    SDL_SetRenderDrawColor(renderer, 18, 18, 22, 255);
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
  host.stop();
#endif
  saveSettings(settings);
  ImGui_ImplSDLRenderer3_Shutdown();
  ImGui_ImplSDL3_Shutdown();
  ImGui::DestroyContext();
  SDL_DestroyRenderer(renderer);
  SDL_DestroyWindow(window);
  SDL_Quit();
  return 0;
}
