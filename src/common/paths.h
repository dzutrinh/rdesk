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

inline std::string pathToUtf8(const std::filesystem::path& p) {
  std::u8string u = p.u8string();
  return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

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
