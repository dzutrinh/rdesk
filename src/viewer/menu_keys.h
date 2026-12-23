// The menu SDL gives a Mac program takes Cmd+Q, Cmd+W, Cmd+M and Cmd+H for itself: closing a
// tab on the remote computer would close the viewer as well. Elsewhere there is no such menu.
#pragma once

struct SDL_Window;

namespace rd {

// From now on Cmd shortcuts typed into `window` skip the menu; SDL still reports the keys.
// nullptr: back to normal. UI thread.
void keepCmdKeysFromMenu(SDL_Window* window);

}  // namespace rd
