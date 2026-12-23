// macOS: an event monitor drops the keys after SDL has seen them and before the menu does.
#include "viewer/menu_keys.h"

#import <AppKit/AppKit.h>
#include <SDL3/SDL.h>

namespace rd {

void keepCmdKeysFromMenu(SDL_Window* window) {
  static SDL_Window* current = nullptr;
  static id monitor = nil;
  if (window == current) return;
  current = window;
  if (monitor) [NSEvent removeMonitor:monitor];
  monitor = nil;
  if (!window) return;

  NSWindow* ours = (__bridge NSWindow*)SDL_GetPointerProperty(
      SDL_GetWindowProperties(window), SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
  if (!ours) return;  // SDL's dummy video driver
  monitor = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown
                                                  handler:^NSEvent*(NSEvent* e) {
                                                    // Other windows (a file dialog) keep their shortcuts.
                                                    const bool cmd = e.modifierFlags & NSEventModifierFlagCommand;
                                                    return cmd && e.window == ours ? nil : e;
                                                  }];
}

}  // namespace rd
