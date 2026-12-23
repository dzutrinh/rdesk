// While somebody is connected to this computer, the window hides behind an icon in the menu bar (macOS) or the
// system tray (Windows), so that it isn't in their way. When they leave, the window comes back.
#pragma once
#include <SDL3/SDL.h>

#include <memory>
#include <string>
#include <vector>

#include "app/tray_icon.h"
#include "host/host_server.h"

namespace rd {

class Tray {
 public:
  Tray(SDL_Window* window, HostServer& host);

  // Every round of the main loop. `inUse`: the window shows another computer, then it stays.
  void update(bool inUse);
  // The user closes or minimizes the window. True if the next update() hides it behind the icon.
  bool hideWindow();
  bool quit() const { return quit_; }  // picked in the menu

 private:
  void showWindow(bool toFront);
  bool hidden() const { return SDL_GetWindowFlags(window_) & SDL_WINDOW_HIDDEN; }
  void act(int id);

  SDL_Window* window_;
  HostServer& host_;
  const Uint32 wakeUp_;  // an event without a meaning
  std::unique_ptr<TrayIcon> icon_;
  std::string tooltip_, text_;         // what the icon shows
  std::vector<TrayIcon::Item> menu_;
  int picked_ = 0;
  bool connected_ = false, hiding_ = false, quit_ = false;
};

}  // namespace rd
