// Tests for sanitizeFileName: names come from the remote viewer and are untrusted.
// Also for what else is worked out from a list of copied files, and for answers to HostFinder.
#include <cstdio>
#include <string>
#include <vector>

#include "common/clip_transfer.h"
#include "common/discovery.h"
#include "common/paths.h"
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
  // Their sizes are untrusted too: the sum must not wrap around to something small.
  const rd::ClipTotal total = rd::clipTotal({{"a", UINT64_MAX, false}, {"b", 6, false}, {"c", 0, true}});
  if (total.files != 2 || total.bytes != UINT64_MAX) {
    std::printf("FAIL: total is %zu files, %llu bytes\n", total.files, static_cast<unsigned long long>(total.bytes));
    ++failed;
  }
  // Anyone on the network can answer when a viewer looks for hosts.
  rd::FoundHost host, seen;
  host.id = 7;
  host.name = "T\xE1\xBA\xA6NG-2 pc";
  host.port = 47800;
  host.version = rd::kProtocolVersion;
  host.busy = true;
  std::vector<uint8_t> answer = rd::makeAnswer(42, host);
  bool ok = rd::parseAnswer(answer.data(), answer.size(), 42, seen) && seen.id == 7 && seen.name == host.name &&
            seen.port == 47800 && seen.version == rd::kProtocolVersion && seen.busy;
  ok = ok && !rd::parseAnswer(answer.data(), answer.size(), 43, seen);  // meant for someone else
  for (size_t n = 0; n < answer.size(); ++n) ok = ok && !rd::parseAnswer(answer.data(), n, 42, seen);
  answer[answer.size() - 3] = 0x1B;  // a name mustn't control the terminal it is printed on
  ok = ok && rd::parseAnswer(answer.data(), answer.size(), 42, seen) && seen.name == "T\xE1\xBA\xA6NG-2pc";
  host.name.assign(300, 'x');
  ok = ok && rd::makeAnswer(42, host).size() <= rd::kFindQuestionSize;
  if (!ok) {
    std::printf("FAIL: answers from hosts\n");
    ++failed;
  }
#ifdef __APPLE__
  // Names leave a Mac with composed accents, and unchanged if they aren't UTF-8.
  if (rd::pathToUtf8("a\xCC\x81.txt") != "\xC3\xA1.txt" || rd::pathToUtf8("bad\xFF.txt") != "bad\xFF.txt") {
    std::printf("FAIL: accents in names\n");
    ++failed;
  }
#endif
  std::printf("%s: %d failure(s)\n", failed ? "FAILED" : "OK", failed);
  return failed ? 1 : 0;
}
