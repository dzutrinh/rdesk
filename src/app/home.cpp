#include "app/home.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>

#include "app/tray_icon.h"
#include "app/ui.h"
#include "common/clipfiles.h"
#include "common/net.h"
#include "common/paths.h"

namespace rd {
namespace {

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

bool sameName(const std::string& a, const std::string& b) {
  return !a.empty() && SDL_strcasecmp(a.c_str(), b.c_str()) == 0;
}

// Names in the list work even if the network can't look them up.
bool isMeant(const FoundHost& h, const std::string& typed) {
  return h.address() == typed || sameName(h.name, typed);
}

template <size_t N>
void setText(char (&buffer)[N], const std::string& text) {
  std::snprintf(buffer, N, "%s", text.c_str());
}

#if RDESK_HAS_HOST
void openFolder(const std::string& utf8Path) {
  std::error_code ec;
  std::filesystem::create_directories(pathFromUtf8(utf8Path), ec);
  std::string url = (utf8Path.starts_with('/') ? "file://" : "file:///") + utf8Path;  // C:\... or /...
  for (char& c : url)
    if (c == '\\') c = '/';
  SDL_OpenURL(url.c_str());
}
#endif

}  // namespace

Home::Home(Settings& settings, ActivityLog& activity, float scale)
    : settings_(settings), activity_(activity), scale_(scale)
#if RDESK_HAS_HOST
      , host_([&activity](const std::string& line) { activity.add(line); })
#endif
{
#if RDESK_HAS_HOST
  setText(hostPassword_, randomPassword());
  hostPort_ = settings.hostPort;
#endif
  if (!settings.recent.empty()) setText(address_, settings.recent.front().address);
}

std::optional<ViewerConfig> Home::draw(bool connecting) {
  std::optional<ViewerConfig> out;
  if (ImGui::GetTime() - ipTime_ > 2) {  // it changes with the network
    ip_ = localIPv4();
    name_ = hostName();
    ipTime_ = ImGui::GetTime();
  }
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(vp->WorkPos);
  ImGui::SetNextWindowSize(vp->WorkSize);
  ImGui::Begin("##home", nullptr,
               ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
  const ImGuiStyle& style = ImGui::GetStyle();
  ImGui::PushFont(nullptr, style.FontSizeBase * 1.5f);
  ImGui::TextUnformatted("rdesk");
  const float titleHeight = ImGui::GetTextLineHeight();
  ImGui::PopFont();
  ImGui::SameLine();
  ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (titleHeight - ImGui::GetTextLineHeight()) / 2);
  const std::string self = "This computer: " + name_ + (ip_.empty() ? ", no network" : ", " + ip_);
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                       std::max(0.0f, ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(self.c_str()).x));
  ImGui::TextColored(ui::kDim, "%s", self.c_str());

  const float activityHeight = settings_.showLog ? ImGui::GetTextLineHeightWithSpacing() * 7 : 0;
  const ImVec2 area = ImGui::GetContentRegionAvail();
  if (area.x > 760 * scale_) {
    const float gap = style.ItemSpacing.x * 1.4f;
    const float height = area.y - activityHeight - ImGui::GetTextLineHeight() - 2 * style.ItemSpacing.y;
    drawShare(ImVec2(std::floor((area.x - gap) * 0.42f), height));
    ImGui::SameLine(0, gap);
    drawConnect(ImVec2(0, height), connecting, out);
  } else {  // one below the other, and the window scrolls
    drawShare(ImVec2(0, 0));
    drawConnect(ImVec2(0, 0), connecting, out);
  }
  drawActivity(activityHeight);
  ImGui::End();
  return out;
}

// ---- share this computer ----------------------------------------------------------

void Home::drawShare(const ImVec2& size) {
  const char* title = "Share this computer";
#if RDESK_HAS_HOST
  const HostStatus status = host_.status();
  if (!host_.running()) {
    ui::beginCard(title, size, "Off", ui::kDim);
    ui::note(ui::kDim, "People on your network can then see this screen. They need the password.");
    ui::caption("Password");
    const float newWidth = ImGui::CalcTextSize("New").x + 2 * ImGui::GetStyle().FramePadding.x;
    ImGui::SetNextItemWidth(-newWidth - ImGui::GetStyle().ItemSpacing.x);
    ImGui::InputText("##hostPassword", hostPassword_, sizeof hostPassword_);
    ImGui::SameLine();
    if (ImGui::Button("New")) setText(hostPassword_, randomPassword());
    ui::option("Let them use the mouse and keyboard", &settings_.hostAllowControl);
    ui::option("Sync clipboard##host", &settings_.hostClipboard);
    static const bool canPasteFiles = ClipFiles::create() != nullptr;  // not on every OS yet
    ui::option(canPasteFiles ? "Allow file transfer (drop, copy and paste)"
                                 : "Allow file transfer (dropped files)", &settings_.hostFiles);
    ui::option("Show it in the list on other computers", &settings_.hostAnnounce);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Port");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(80 * scale_);
    ImGui::InputInt("##hostPort", &hostPort_, 0);
    if (ui::mainButton("Start sharing")) {
      HostConfig cfg;
      cfg.port = static_cast<uint16_t>(hostPort_);
      cfg.password = hostPassword_;
      cfg.viewOnly = !settings_.hostAllowControl;
      cfg.clipboard = settings_.hostClipboard;
      cfg.files = settings_.hostFiles;
      cfg.filesDir = settings_.filesDir;
      cfg.announce = settings_.hostAnnounce;
      cfg.canAsk = true;
      hostError_.clear();
      if (std::strlen(hostPassword_) < 6) hostError_ = "Use a password of at least 6 characters.";
      else if (hostPort_ <= 0 || hostPort_ > 65535) hostError_ = "Port must be 1-65535.";
      else if (!host_.start(cfg, hostError_)) hostError_ = "Couldn't start: " + hostError_;
      else {
        ownIds_.push_back(host_.status().id);
        settings_.hostPort = cfg.port;
        settings_.save();
      }
    }
    if (!hostError_.empty()) ui::note(ui::kRed, hostError_);  // can be long (macOS permissions)
  } else {
    const bool connected = status.state == HostStatus::State::Connected;
    ui::beginCard(title, size, connected ? "Connected" : "Waiting for a connection", ui::kGreen);
    std::string address = ip_.empty() ? "(no network)" : ip_;
    if (hostPort_ != kDefaultPort) address += ":" + std::to_string(hostPort_);
    ui::copyableValue("Address", address);
    ui::copyableValue("Password", hostPassword_);
    if (!status.name.empty())
      ui::note(ui::kDim, "Other computers running rdesk show it as " + status.name + " in their list.");
    if (!connected)
      ui::note(ui::kDim, std::string("While someone is connected, rdesk hides behind its icon in the ") + TrayIcon::place() + ".");
    if (!status.warning.empty()) ui::note(ui::kAmber, status.warning);
    if (connected) {
      ImGui::TextColored(ui::kGreen, "%s is connected", status.peer.substr(0, status.peer.find(':')).c_str());
      ImGui::TextColored(ui::kDim, "%dx%d, %s", status.width, status.height, status.video.c_str());
      ImGui::TextColored(ui::kDim, "%.0f fps, %.1f Mbit/s", status.fps, status.mbps);
      if (ImGui::Button("Disconnect them")) host_.disconnect();
      ImGui::SameLine();
    }
    if (ImGui::Button("Stop sharing")) host_.stop();
    const bool files = settings_.hostFiles && settings_.hostAllowControl;
    ImGui::TextColored(ui::kDim, "%s%s%s", settings_.hostAllowControl ? "Control allowed" : "View only",
                       settings_.hostClipboard ? ", clipboard sync" : "", files ? ", file transfer" : "");
    if (files && !status.filesDir.empty()) {
      ui::note(ui::kDim, "Received files: " + status.filesDir);
      if (ImGui::Button("Open folder")) openFolder(status.filesDir);
    }
    const ClipFiles::Download copied = host_.copiedFiles();
    if (ui::worthShowing(copied)) {
      switch (ui::copiedFiles(copied)) {
        case ui::CopiedClick::Download: host_.downloadCopied(); break;
        case ui::CopiedClick::Dismiss: host_.dismissCopied(); break;
        case ui::CopiedClick::None: break;
      }
    }
  }
#else
  ui::beginCard(title, size, "", ui::kDim);
  ui::note(ui::kDim, "This isn't available on this system yet. You can still control other computers.");
#endif
  ui::endCard();
}

// ---- control another computer -------------------------------------------------------

std::vector<FoundHost> Home::others() const {
  std::vector<FoundHost> found = finder_.hosts();
#if RDESK_HAS_HOST
  std::erase_if(found, [this](const FoundHost& h) { return std::count(ownIds_.begin(), ownIds_.end(), h.id) != 0; });
#endif
  return found;
}

void Home::drawConnect(const ImVec2& size, bool connecting, std::optional<ViewerConfig>& out) {
  const std::vector<FoundHost> found = others();
  ui::beginCard("Control another computer", size,
                !found.empty() ? std::to_string(found.size()) + " on your network"
                : finder_.state() == HostFinder::State::Searching ? "Searching your network..." : "", ui::kDim);
  ImGui::BeginDisabled(connecting);
  const float row = ImGui::GetFontSize() * 3.6f;
  drawComputers(found, size.y == 0 ? row * 4 : std::max(row * 2, ImGui::GetContentRegionAvail().y - formHeight_), out);

  const ImVec2 form = ImGui::GetCursorPos();
  const float gap = ImGui::GetStyle().ItemSpacing.x;
  const float half = std::floor((ImGui::GetContentRegionAvail().x - gap) / 2);
  ImGui::BeginGroup();
  ui::caption("Address");
  ImGui::SetNextItemWidth(half);
  bool enter = ImGui::InputTextWithHint("##address", "192.168.1.20 or a name", address_, sizeof address_,
                                        ImGuiInputTextFlags_EnterReturnsTrue);
  ImGui::EndGroup();
  ImGui::SetCursorPos(ImVec2(form.x + half + gap, form.y));
  ImGui::BeginGroup();
  ui::caption("Its password");
  ImGui::SetNextItemWidth(half);
  if (focusPassword_) ImGui::SetKeyboardFocusHere();
  focusPassword_ = false;
  enter = ImGui::InputText("##password", password_, sizeof password_,
                           ImGuiInputTextFlags_Password | ImGuiInputTextFlags_EnterReturnsTrue) || enter;
  ImGui::EndGroup();
  ui::option("View only", &settings_.viewOnly);
  ImGui::SetItemTooltip("Don't send mouse and keyboard");
  ImGui::SameLine();
  ui::option("Sync clipboard##viewer", &settings_.viewerClipboard);

  const bool busy = std::any_of(found.begin(), found.end(),
                                [this](const FoundHost& h) { return h.busy && isMeant(h, address_); });
  ImGui::BeginDisabled(busy);
  if (ui::mainButton(connecting ? "Connecting...###connect" : "Connect###connect") || enter) out = connect();
  ImGui::EndDisabled();
  ImGui::EndDisabled();
  if (busy) ui::note(ui::kAmber, "Someone else is connected to this computer.");
  if (!error_.empty()) ui::note(ui::kRed, error_);
  if (!message_.empty()) ui::note(ui::kDim, message_);
  formHeight_ = ImGui::GetCursorPosY() - form.y;
  ui::endCard();
}

void Home::drawComputers(const std::vector<FoundHost>& found, float height, std::optional<ViewerConfig>& out) {
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyleColorVec4(ImGuiCol_WindowBg));
  ImGui::BeginChild("computers", ImVec2(0, height), ImGuiChildFlags_Borders);
  ImGui::PopStyleColor();
  auto pick = [&](const std::string& address) {  // a click fills in the address, a double click connects
    setText(address_, address);
    error_.clear();
    message_.clear();
    focusPassword_ = true;
    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && password_[0]) out = connect();
  };
  for (const FoundHost& h : found) {
    const std::string address = h.address();
    const char* os = h.os == HostOs::Windows ? "   Windows" : h.os == HostOs::Mac ? "   macOS" : "";
    const bool compatible = h.version == kProtocolVersion;
    const char* tag = !compatible ? "Other version" : h.busy ? "In use" : "Ready";
    if (ui::computerRow(address, h.name.empty() ? address : h.name, address + os, tag,
                        compatible && !h.busy ? ui::kGreen : ui::kAmber, isMeant(h, address_)))
      pick(address);
  }
  bool any = !found.empty();
  for (const Settings::Recent& r : settings_.recent) {
    if (std::any_of(found.begin(), found.end(), [&](const FoundHost& h) { return h.address() == r.address || sameName(h.name, r.name); }))
      continue;
    any = true;
    if (ui::computerRow(r.address, r.name.empty() ? r.address : r.name, r.name.empty() ? "" : r.address,
                        "Used before", ui::kDim, r.address == address_))
      pick(r.address);
  }
  if (found.empty()) {
    const HostFinder::State state = finder_.state();
    if (state == HostFinder::State::Blocked)
      ui::note(ui::kAmber, "macOS doesn't let rdesk look for computers on your network. Allow it when macOS asks, or in "
                           "System Settings > Privacy & Security > Local Network.");
    else if (state == HostFinder::State::NoNetwork)
      ui::note(ui::kAmber, "This computer isn't connected to a network.");
    else if (!any)
      ui::note(ui::kDim, "Computers that are being shared show up here. On the other computer, open rdesk and click "
                         "Start sharing.\n\nIf it doesn't show up, type its address below.");
  }
  ImGui::EndChild();
}

std::optional<ViewerConfig> Home::connect() {
  error_.clear();
  message_.clear();
  ViewerConfig cfg;
  if (!parseAddress(address_, cfg.host, cfg.port)) {
    error_ = "Pick a computer, or enter an address like 192.168.1.20.";
    return std::nullopt;
  }
  if (!password_[0]) {
    error_ = "Enter the password shown on the other computer.";
    focusPassword_ = true;
    return std::nullopt;
  }
  target_ = {cfg.port == kDefaultPort ? cfg.host : cfg.host + ":" + std::to_string(cfg.port), ""};
  for (const Settings::Recent& r : settings_.recent)
    if (r.address == target_.address) target_.name = r.name;
  for (const FoundHost& h : others()) {
    if (!isMeant(h, target_.address)) continue;
    if (h.busy) return std::nullopt;  // it would let this one wait until the other one leaves
    target_ = {h.address(), h.name};
    cfg.host = h.ip;
    cfg.port = h.port;
    break;
  }
  cfg.password = password_;
  cfg.viewOnly = settings_.viewOnly;
  cfg.clipboard = settings_.viewerClipboard;
  cfg.swapKeys = settings_.swapKeys;
  cfg.canAsk = true;
  return cfg;
}

void Home::connected() {
  settings_.remember(target_.address, target_.name);
  settings_.save();
}

void Home::failed(const std::string& error) {
  error_ = error;
  if (!error_.empty()) error_[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(error_[0])));
}

void Home::ended(const std::string& why) { message_ = why; }

std::string Home::target() const {
  return target_.name.empty() ? target_.address : target_.name + " (" + target_.address + ")";
}

// ---- activity log -------------------------------------------------------------------

void Home::drawActivity(float height) {
  ImGui::SetNextItemOpen(settings_.showLog);
  ImGui::PushStyleColor(ImGuiCol_Text, ui::kDim);
  settings_.showLog = ImGui::TreeNodeEx("Activity", ImGuiTreeNodeFlags_NoTreePushOnOpen);
  std::lock_guard<std::mutex> lock(activity_.mu);
  if (!settings_.showLog && !activity_.lines.empty()) {  // closed: the first line of the newest entry
    const std::string& last = activity_.lines.back();
    ImGui::SameLine();
    ImGui::TextUnformatted(last.substr(0, last.find('\n')).c_str());
  }
  if (settings_.showLog && height > 0) {
    ImGui::BeginChild("log", ImVec2(0, height), ImGuiChildFlags_Borders);
    for (const auto& line : activity_.lines) ImGui::TextUnformatted(line.c_str());
    if (activity_.added) ImGui::SetScrollHereY(1.0f);
    activity_.added = false;
    ImGui::EndChild();
  }
  ImGui::PopStyleColor();
}

}  // namespace rd
