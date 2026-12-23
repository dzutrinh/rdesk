// An icon with a menu: in the menu bar on a Mac (tray_icon_mac.mm), in the system tray on Windows
// (tray_icon_sdl.cpp). Everything here runs on the main thread.
#pragma once
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace rd {

class TrayIcon {
 public:
  struct Item {
    std::string label;  // empty: a line between two groups
    int id = 0;         // 0: only text
    bool operator==(const Item&) const = default;
  };
  static constexpr int kOpen = 1;  // the item that shows the window; macOS also when the app is opened again

  // `onPick` gets the item's id, in the middle of SDL waiting for events: only note it there.
  static std::unique_ptr<TrayIcon> create(std::function<void(int id)> onPick);  // nullptr: not possible
  virtual ~TrayIcon() = default;                                                // takes it away

  // `text` is shown next to the icon where that is possible (macOS).
  virtual void setText(const std::string& tooltip, const std::string& text) = 0;
  virtual void setMenu(const std::vector<Item>& items) = 0;

  static const char* place();  // "menu bar"

  // The window is hidden, only the icon is left: then a Mac shouldn't show the app in the Dock either, and
  // the keyboard belongs to the next app. Call it all the time, it does nothing if nothing changed.
  static void setBackground(bool on);
};

}  // namespace rd
