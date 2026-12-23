// Tests for sanitizeFileName: names come from the remote viewer and are untrusted.
#include <cstdio>
#include <string>

#include "common/clip_transfer.h"
#include "host/file_receiver.h"

int main() {
  struct Case { const char* in; const char* want; };
  const Case cases[] = {
      {"report.pdf", "report.pdf"},
      {"b\xC3\xA1o c\xC3\xA1o.txt", "b\xC3\xA1o c\xC3\xA1o.txt"},  // UTF-8 kept
      {"../../evil.exe", "evil.exe"},                                // no traversal
      {"..\\..\\Windows\\System32\\evil.dll", "evil.dll"},
      {"C:\\Users\\x\\file.txt", "file.txt"},
      {"/etc/passwd", "passwd"},
      {"..", "file"},
      {".", "file"},
      {"", "file"},
      {"a<b>c:d\"e|f?g*h.txt", "a_b_c_d_e_f_g_h.txt"},
      {"tab\there.txt", "tab_here.txt"},
      {"trailing. . ", "trailing"},
      {"  leading.txt", "leading.txt"},
      {"CON", "_CON"},
      {"con.txt", "_con.txt"},
      {"LPT9.log", "_LPT9.log"},
      {"COM0.txt", "COM0.txt"},       // only COM1..9 are reserved
      {"CONSOLE.txt", "CONSOLE.txt"},
      {"bad\xFF\xFEutf8.txt", "bad__utf8.txt"},
      {".bashrc", ".bashrc"},
  };
  int failed = 0;
  for (const Case& c : cases) {
    std::string got = rd::sanitizeFileName(c.in);
    if (got != c.want) {
      std::printf("FAIL: \"%s\" -> \"%s\" (want \"%s\")\n", c.in, got.c_str(), c.want);
      ++failed;
    }
  }
  // Long names are cut to <= 200 bytes, keep the extension, and don't split UTF-8.
  std::string longName;
  for (int i = 0; i < 150; ++i) longName += "\xC3\xA1";  // 300 bytes of 'á'
  longName += ".txt";
  std::string got = rd::sanitizeFileName(longName);
  if (got.size() > 200 || got.substr(got.size() - 4) != ".txt" ||
      (static_cast<unsigned char>(got[got.size() - 5]) & 0xC0) == 0xC0) {
    std::printf("FAIL: long name -> %zu bytes\n", got.size());
    ++failed;
  }
  // Relative paths of copied folders (clipboard files): sanitized per component,
  // traversal and absolute paths rejected outright.
  struct PathCase { const char* in; bool ok; const char* want; };
  const PathCase paths[] = {
      {"photos", true, "photos"},
      {"photos/2026/a.jpg", true, "photos/2026/a.jpg"},
      {"a/b:c/CON.txt", true, "a/b_c/_CON.txt"},
      {"../evil", false, ""},
      {"a/../../evil", false, ""},
      {"a/./b", false, ""},
      {"/etc/passwd", false, ""},
      {"a//b", false, ""},
      {"a/", false, ""},
      {"", false, ""},
      {"C:\\Windows\\evil.dll", false, ""},
      {"a\\..\\b", false, ""},
  };
  for (const PathCase& c : paths) {
    std::string out;
    bool ok = rd::sanitizeClipPath(c.in, out);
    if (ok != c.ok || (ok && out != c.want)) {
      std::printf("FAIL: path \"%s\" -> %d \"%s\"\n", c.in, ok, out.c_str());
      ++failed;
    }
  }
  std::printf("%s: %d failure(s)\n", failed ? "FAILED" : "OK", failed);
  return failed ? 1 : 0;
}
