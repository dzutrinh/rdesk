// The main window: share this computer, or pick another one and connect to it.
#pragma once
#include <optional>
#include <string>
#include <vector>

#include "app/settings.h"
#include "common/discovery.h"
#include "viewer/viewer_session.h"
#if RDESK_HAS_HOST
#include "host/host_server.h"
#endif

struct ImVec2;

namespace rd {

class Home {
 public:
  Home(Settings& settings, ActivityLog& activity, float scale);

  // Draws the window. Returns where to connect to when the user asks for it.
  std::optional<ViewerConfig> draw(bool connecting);
  // What became of that:
  void connected();  // remembers the computer
  void failed(const std::string& error);
  void ended(const std::string& why);
  std::string target() const;  // "NAME (192.168.1.20)"
  const std::string& targetName() const { return target_.name.empty() ? target_.address : target_.name; }

  // The network is searched only while somebody can see the list.
  void setVisible(bool on) { finder_.setActive(on); }

#if RDESK_HAS_HOST
  HostServer& host() { return host_; }
#endif

 private:
  void drawShare(const ImVec2& size);
  void drawConnect(const ImVec2& size, bool connecting, std::optional<ViewerConfig>& out);
  void drawComputers(const std::vector<FoundHost>& found, float height, std::optional<ViewerConfig>& out);
  void drawActivity(float height);
  std::vector<FoundHost> others() const;  // found on the network, without this computer
  std::optional<ViewerConfig> connect();

  Settings& settings_;
  ActivityLog& activity_;
  const float scale_;
  std::string ip_, name_;  // of this computer
  double ipTime_ = -10;

#if RDESK_HAS_HOST
  HostServer host_;
  std::vector<uint64_t> ownIds_;  // also earlier ones: the list forgets a host after a few seconds
  std::string hostError_;
  char hostPassword_[64] = "";
  int hostPort_ = 0;
#endif

  HostFinder finder_;
  Settings::Recent target_;
  char address_[256] = "", password_[128] = "";
  bool focusPassword_ = false;
  float formHeight_ = 0;  // below the list, in the last frame
  std::string error_, message_;
};

}  // namespace rd
