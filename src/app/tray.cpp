#include "app/tray.h"

#include <utility>

#include "app/ui.h"

namespace rd {
namespace {
enum : int { kOpen = TrayIcon::kOpen, kDownload, kDismiss, kDisconnect, kStop, kQuit };
}

Tray::Tray(SDL_Window* window, HostServer& host) : window_(window), host_(host), wakeUp_(SDL_RegisterEvents(1)) {}

void Tray::update(bool inUse) {
  const HostStatus status = host_.status();
  const bool connected = status.state == HostStatus::State::Connected;
  if (connected && !connected_) {
    icon_ = TrayIcon::create([this](int id) {
      picked_ = id;
      SDL_Event e{};
      e.type = wakeUp_;
      SDL_PushEvent(&e);
    });
    tooltip_.clear();
    menu_.clear();
    if (!inUse) hideWindow();
  } else if (!connected && connected_) {
    icon_.reset();
    hiding_ = false;
    if (hidden()) showWindow(false);
  }
  connected_ = connected;
  if (const int id = std::exchange(picked_, 0)) act(id);
  if (hiding_) {
    // Full screen has to end first, which takes a moment on a Mac: it has a desktop of its own there,
    // which would stay behind, empty.
    if (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) {
      SDL_SetWindowFullscreen(window_, false);
    } else {
      SDL_HideWindow(window_);
      hiding_ = false;
    }
  }
  TrayIcon::setBackground(icon_ && hidden());
  if (!icon_) return;

  const std::string who = status.peer.substr(0, status.peer.find(':')) + " is connected";
  std::vector<TrayIcon::Item> menu = {{who}};
  std::string text;
  if (const ClipFiles::Download copied = host_.copiedFiles(); ui::worthShowing(copied)) {
    const ui::CopiedText say = ui::copiedText(copied);
    text = say.brief;
    menu.push_back({});
    menu.push_back({say.text});
    if (say.start) menu.push_back({say.start, kDownload});
    if (say.cancel) menu.push_back({say.cancel, kDismiss});
  }
  menu.insert(menu.end(), {{}, {"Open rdesk", kOpen}, {"Disconnect them", kDisconnect}, {"Stop sharing", kStop},
                           {}, {"Quit rdesk", kQuit}});
  const std::string tooltip = "rdesk: " + who;
  if (tooltip != tooltip_ || text != text_) icon_->setText(tooltip_ = tooltip, text_ = text);
  if (menu != menu_) icon_->setMenu(menu_ = menu);
}

void Tray::act(int id) {
  switch (id) {
    case kOpen: showWindow(true); break;
    case kDownload: host_.downloadCopied(); break;
    case kDismiss: host_.dismissCopied(); break;
    case kDisconnect: host_.disconnect(); break;
    case kStop: host_.stop(); break;
    case kQuit: quit_ = true; break;
  }
}

bool Tray::hideWindow() {
  hiding_ = icon_ != nullptr;
  return hiding_;
}

void Tray::showWindow(bool toFront) {
  hiding_ = false;
  TrayIcon::setBackground(false);
  if (toFront) {
    const auto unminimize = [this] {
      if (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) SDL_RestoreWindow(window_);
    };
    unminimize();  // a Mac needs it before the window is shown, Windows afterwards
    SDL_ShowWindow(window_);
    unminimize();
    SDL_RaiseWindow(window_);
  } else {  // don't take the keyboard from what the user is doing
    SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
    SDL_ShowWindow(window_);
    SDL_ResetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN);
  }
}

}  // namespace rd
