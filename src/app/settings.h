// What the rdesk app remembers between runs (never passwords), and its activity log.
#pragma once
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "common/protocol.h"

namespace rd {

struct Settings {
  struct Recent { std::string address, name; };  // the name is empty if it was never found by itself
  std::vector<Recent> recent;  // most recent first
  uint16_t hostPort = kDefaultPort;
  bool hostAllowControl = true, hostClipboard = true, hostFiles = true, hostAnnounce = true;
  std::string filesDir;  // empty = Downloads/rdesk
  bool viewOnly = false, viewerClipboard = true, swapKeys = true;
  bool showLog = false;

  void load();  // settings.ini in the prefs folder, key=value
  void save() const;
  void remember(const std::string& address, const std::string& name);
};

struct ActivityLog {  // add() from any thread
  std::mutex mu;
  std::deque<std::string> lines;
  bool added = false;
  void add(const std::string& line);
};

}  // namespace rd
