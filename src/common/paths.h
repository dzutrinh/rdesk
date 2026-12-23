// UTF-8 <-> std::filesystem::path helpers. On Windows, a path built from a
// plain std::string uses the ANSI code page and mangles non-ASCII names.
#pragma once
#include <cstdlib>
#include <filesystem>
#include <string>

namespace rd {

inline std::filesystem::path pathFromUtf8(const std::string& s) {
  return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

#ifdef __APPLE__
// macOS often stores "Ả" as "A" plus an accent. Everyone else expects one character, so that is
// what names look like when they leave here. macOS finds the file by either form. (paths_mac.mm)
std::string pathToUtf8(const std::filesystem::path& p);
#else
inline std::string pathToUtf8(const std::filesystem::path& p) {
  std::u8string u = p.u8string();
  return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}
#endif

// ~/Downloads (or the home folder if unknown).
inline std::filesystem::path downloadsDir() {
#ifdef _WIN32
  if (const wchar_t* home = _wgetenv(L"USERPROFILE")) return std::filesystem::path(home) / L"Downloads";
#else
  if (const char* home = std::getenv("HOME")) return std::filesystem::path(home) / "Downloads";
#endif
  return std::filesystem::current_path();
}

}  // namespace rd
