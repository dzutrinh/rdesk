#include "app/settings.h"

#include <SDL3/SDL.h>

#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>

#include "common/paths.h"

namespace rd {
namespace {

constexpr size_t kMaxRecent = 8;

std::filesystem::path settingsPath() {
  char* pref = SDL_GetPrefPath("rdesk", "rdesk");
  std::filesystem::path p = pref ? pathFromUtf8(pref) / "settings.ini" : std::filesystem::path("rdesk.ini");
  SDL_free(pref);
  return p;
}

}  // namespace

void Settings::load() {
  std::ifstream in(settingsPath());
  std::string line;
  while (std::getline(in, line)) {
    size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    std::string k = line.substr(0, eq), v = line.substr(eq + 1);
    if (k == "recent" && !v.empty() && recent.size() < kMaxRecent) {  // "address" or "address name"
      const size_t space = v.find(' ');
      recent.push_back({v.substr(0, space), space == std::string::npos ? "" : v.substr(space + 1)});
    }
    else if (k == "host_port") hostPort = static_cast<uint16_t>(std::atoi(v.c_str()));
    else if (k == "host_allow_control") hostAllowControl = v == "1";
    else if (k == "host_clipboard") hostClipboard = v == "1";
    else if (k == "host_files") hostFiles = v == "1";
    else if (k == "host_announce") hostAnnounce = v == "1";
    else if (k == "files_dir") filesDir = v;
    else if (k == "view_only") viewOnly = v == "1";
    else if (k == "viewer_clipboard") viewerClipboard = v == "1";
    else if (k == "swap_keys") swapKeys = v == "1";
    else if (k == "show_log") showLog = v == "1";
  }
  if (hostPort == 0) hostPort = kDefaultPort;
}

void Settings::save() const {
  std::ofstream out(settingsPath(), std::ios::trunc);
  for (const Recent& r : recent) out << "recent=" << r.address << (r.name.empty() ? "" : " ") << r.name << "\n";
  out << "host_port=" << hostPort << "\n"
      << "host_allow_control=" << hostAllowControl << "\n"
      << "host_clipboard=" << hostClipboard << "\n"
      << "host_files=" << hostFiles << "\n"
      << "host_announce=" << hostAnnounce << "\n"
      << "files_dir=" << filesDir << "\n"
      << "view_only=" << viewOnly << "\n"
      << "viewer_clipboard=" << viewerClipboard << "\n"
      << "swap_keys=" << swapKeys << "\n"
      << "show_log=" << showLog << "\n";
}

void Settings::remember(const std::string& address, const std::string& name) {
  // A computer that got a new address replaces its old entry.
  std::erase_if(recent, [&](const Recent& r) { return r.address == address || (!name.empty() && r.name == name); });
  recent.insert(recent.begin(), {address, name});
  if (recent.size() > kMaxRecent) recent.resize(kMaxRecent);
}

void ActivityLog::add(const std::string& line) {
  auto t = std::time(nullptr);
  char stamp[16];
  std::strftime(stamp, sizeof stamp, "%H:%M:%S ", std::localtime(&t));
  std::lock_guard<std::mutex> lock(mu);
  lines.push_back(stamp + line);
  if (lines.size() > 300) lines.pop_front();
  added = true;
}

}  // namespace rd
