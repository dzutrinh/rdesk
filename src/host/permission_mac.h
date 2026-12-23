// macOS grants Screen Recording and Accessibility to apps. For rdesk.app that is rdesk itself, for
// rdesk-host the app it was started from. The messages about missing permissions name that app.
#pragma once
#include <dlfcn.h>
#include <libproc.h>
#include <unistd.h>

#include <string>

namespace rd {

inline std::string permissionApp() {
  // Not a public function, but the permission system goes by the same answer. Guessing
  // from the parent processes fails for iTerm, tmux and apps with several helpers.
  using ResponsibleFor = pid_t (*)(pid_t);
  const auto responsibleFor =
      reinterpret_cast<ResponsibleFor>(dlsym(RTLD_DEFAULT, "responsibility_get_pid_responsible_for_pid"));
  char path[PROC_PIDPATHINFO_MAXSIZE];
  if (!responsibleFor || proc_pidpath(responsibleFor(getpid()), path, sizeof path) <= 0)
    return "the app you start rdesk-host from (for example Terminal)";

  std::string name = path;  // /Applications/Some.app/Contents/MacOS/Some -> Some
  if (const size_t app = name.find(".app/"); app != std::string::npos) name.resize(app);
  return name.substr(name.rfind('/') + 1);
}

// The first two steps to a missing permission. `list` is its name in System Settings.
inline std::string permissionSteps(const std::string& list) {
  const std::string app = permissionApp();
  std::string steps = "  1. Open System Settings > Privacy & Security > " + list + ".\n"
                      "  2. Turn it on for " + app + ".\n";
  if (app == "rdesk")  // signed without a certificate, every build is a new app to macOS (CMakeLists.txt)
    steps += "     (Already on? That was an older build: remove it with the - button and start sharing again.)\n";
  return steps;
}

}  // namespace rd
