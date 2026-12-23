// With SDL's tray functions. Used on Windows; they work the same on a Mac, which is good for tests.
#include <SDL3/SDL.h>

#include "app/tray_icon.h"

namespace rd {
namespace {

class SdlTrayIcon : public TrayIcon {
 public:
  explicit SdlTrayIcon(std::function<void(int)> onPick) : onPick_(std::move(onPick)) {
    SDL_SetHint(SDL_HINT_WINDOWS_INTRESOURCE_ICON_SMALL, "1");  // the icon in rdesk.rc
    tray_ = SDL_CreateTray(nullptr, "rdesk");
    menu_ = tray_ ? SDL_CreateTrayMenu(tray_) : nullptr;
  }
  ~SdlTrayIcon() override {
    if (tray_) SDL_DestroyTray(tray_);
  }
  bool ok() const { return menu_ != nullptr; }

  void setText(const std::string& tooltip, const std::string& text) override {
    SDL_SetTrayTooltip(tray_, (text.empty() ? tooltip : tooltip + "\n" + text).c_str());
  }

  void setMenu(const std::vector<Item>& items) override {
    for (Entry& e : entries_) SDL_RemoveTrayEntry(e.entry);
    entries_.assign(items.size(), {});
    for (size_t i = 0; i < items.size(); ++i) {
      const SDL_TrayEntryFlags flags = SDL_TRAYENTRY_BUTTON | (items[i].id ? 0u : SDL_TRAYENTRY_DISABLED);
      entries_[i] = {SDL_InsertTrayEntryAt(menu_, -1, items[i].label.empty() ? nullptr : items[i].label.c_str(), flags),
                     this, items[i].id};
      if (items[i].id && entries_[i].entry) SDL_SetTrayEntryCallback(entries_[i].entry, onClick, &entries_[i]);
    }
  }

 private:
  struct Entry {
    SDL_TrayEntry* entry = nullptr;
    SdlTrayIcon* icon = nullptr;
    int id = 0;
  };
  static void SDLCALL onClick(void* userdata, SDL_TrayEntry*) {
    const Entry& e = *static_cast<Entry*>(userdata);
    e.icon->onPick_(e.id);
  }

  std::function<void(int)> onPick_;
  SDL_Tray* tray_ = nullptr;
  SDL_TrayMenu* menu_ = nullptr;
  std::vector<Entry> entries_;
};

}  // namespace

std::unique_ptr<TrayIcon> TrayIcon::create(std::function<void(int)> onPick) {
  auto icon = std::make_unique<SdlTrayIcon>(std::move(onPick));
  return icon->ok() ? std::move(icon) : nullptr;
}

const char* TrayIcon::place() { return "system tray"; }

void TrayIcon::setBackground(bool) {}  // a hidden window has no button in the taskbar

}  // namespace rd
