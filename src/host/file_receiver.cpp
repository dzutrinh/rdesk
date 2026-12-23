#include "host/file_receiver.h"

#include <cctype>
#include <cstdio>

#include "common/paths.h"

namespace fs = std::filesystem;

namespace rd {
namespace {

constexpr size_t kMaxActive = 4;
constexpr size_t kMaxNameBytes = 200;
constexpr uint64_t kSpaceMargin = 64ull << 20;  // keep 64 MiB free

// Replaces bytes that aren't valid UTF-8 with '_'.
std::string validUtf8(const std::string& s) {
  std::string out;
  size_t i = 0;
  while (i < s.size()) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    size_t len = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
    bool ok = len > 0 && i + len <= s.size();
    for (size_t k = 1; ok && k < len; ++k)
      ok = (static_cast<unsigned char>(s[i + k]) & 0xC0) == 0x80;
    if (ok && len == 2 && c < 0xC2) ok = false;  // overlong
    if (ok) {
      out.append(s, i, len);
      i += len;
    } else {
      out += '_';
      ++i;
    }
  }
  return out;
}

bool isReservedWindowsName(const std::string& name) {
  std::string stem = name.substr(0, name.find('.'));
  while (!stem.empty() && stem.back() == ' ') stem.pop_back();
  for (char& c : stem) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL") return true;
  if (stem.size() == 4 && (stem.rfind("COM", 0) == 0 || stem.rfind("LPT", 0) == 0) &&
      stem[3] >= '1' && stem[3] <= '9')
    return true;
  return false;
}

// Splits "name.ext" into ("name", ".ext"); a leading dot isn't an extension.
void splitExt(const std::string& name, std::string& stem, std::string& ext) {
  size_t dot = name.rfind('.');
  if (dot == std::string::npos || dot == 0) { stem = name; ext.clear(); }
  else { stem = name.substr(0, dot); ext = name.substr(dot); }
}

// Cuts to at most n bytes without splitting a UTF-8 sequence.
std::string cutUtf8(const std::string& s, size_t n) {
  if (s.size() <= n) return s;
  while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
  return s.substr(0, n);
}

}  // namespace

std::string sanitizeFileName(const std::string& requested) {
  // Only the last path component, whatever separator the sender used.
  std::string name = requested;
  size_t slash = name.find_last_of("/\\");
  if (slash != std::string::npos) name = name.substr(slash + 1);
  name = validUtf8(name);

  std::string clean;
  for (char ch : name) {
    unsigned char c = static_cast<unsigned char>(ch);
    if (c < 0x20 || c == 0x7F || std::string_view("<>:\"/\\|?*").find(ch) != std::string_view::npos)
      clean += '_';
    else
      clean += ch;
  }
  // Windows drops trailing dots/spaces; leading spaces are trouble everywhere.
  while (!clean.empty() && (clean.back() == '.' || clean.back() == ' ')) clean.pop_back();
  size_t start = clean.find_first_not_of(' ');
  clean = start == std::string::npos ? "" : clean.substr(start);
  if (clean.empty() || clean.find_first_not_of('.') == std::string::npos) clean = "file";
  if (isReservedWindowsName(clean)) clean = "_" + clean;

  if (clean.size() > kMaxNameBytes) {
    std::string stem, ext;
    splitExt(clean, stem, ext);
    if (ext.size() > 20) { stem = clean; ext.clear(); }
    clean = cutUtf8(stem, kMaxNameBytes - ext.size()) + ext;
  }
  return clean;
}

FileReceiver::FileReceiver(SecureChannel& ch, fs::path dir, bool enabled, std::string refuseReason,
                           Log log)
    : ch_(ch), dir_(std::move(dir)), enabled_(enabled), refuseReason_(std::move(refuseReason)),
      log_(log ? std::move(log) : [](const std::string& line) { std::printf("  %s\n", line.c_str()); }) {}

FileReceiver::~FileReceiver() {
  for (auto& [id, in] : active_) {
    in.out.close();
    std::error_code ec;
    fs::remove(in.partPath, ec);
    log_("file cancelled: " + in.name);
  }
}

bool FileReceiver::handle(Msg type, const std::vector<uint8_t>& payload) {
  Reader r(payload);
  switch (type) {
    case Msg::FileBegin: begin(r); return true;
    case Msg::FileData: data(r); return true;
    case Msg::FileEnd: end(r); return true;
    default: return false;
  }
}

void FileReceiver::result(uint32_t id, FileStatus status, const std::string& message) {
  Writer w;
  w.put(id).put(static_cast<uint8_t>(status)).bytes(message.data(), message.size());
  ch_.sendMessage(Msg::FileResult, w.data());
}

void FileReceiver::fail(uint32_t id, const std::string& message) {
  auto it = active_.find(id);
  if (it != active_.end()) {
    it->second.out.close();
    std::error_code ec;
    fs::remove(it->second.partPath, ec);
    log_("file failed: " + it->second.name + ": " + message);
    active_.erase(it);
  }
  result(id, FileStatus::Failed, message);
}

void FileReceiver::begin(Reader& r) {
  uint32_t id = 0;
  uint64_t size = 0;
  if (!r.get(id) || !r.get(size)) return;
  std::string requested(reinterpret_cast<const char*>(r.rest()), r.remaining());

  if (!enabled_) return result(id, FileStatus::Refused, refuseReason_);
  if (active_.count(id)) return fail(id, "duplicate transfer id");
  if (active_.size() >= kMaxActive) return result(id, FileStatus::Refused, "too many transfers at once");

  std::error_code ec;
  fs::create_directories(dir_, ec);
  fs::space_info space = fs::space(dir_, ec);
  if (ec) return result(id, FileStatus::Refused, "cannot use folder " + pathToUtf8(dir_));
  if (space.available < kSpaceMargin || size > space.available - kSpaceMargin)
    return result(id, FileStatus::Refused, "not enough disk space on the host");

  // A name not used by an existing file, a .part file, or another transfer.
  std::string base = sanitizeFileName(requested), stem, ext, name = base;
  splitExt(base, stem, ext);
  auto taken = [&](const std::string& n) {
    for (const auto& [_, in] : active_)
      if (in.name == n) return true;
    return fs::exists(dir_ / pathFromUtf8(n), ec) || fs::exists(dir_ / pathFromUtf8(n + ".part"), ec);
  };
  for (int i = 1; taken(name) && i < 10000; ++i) name = stem + " (" + std::to_string(i) + ")" + ext;
  if (taken(name)) return result(id, FileStatus::Refused, "no free file name");

  Incoming in;
  in.name = name;
  in.size = size;
  in.partPath = dir_ / pathFromUtf8(name + ".part");
  in.out.open(in.partPath, std::ios::binary | std::ios::trunc);
  if (!in.out) return result(id, FileStatus::Failed, "cannot create " + pathToUtf8(in.partPath));
  log_("receiving " + name + " (" + std::to_string(size) + " bytes)");
  active_.emplace(id, std::move(in));
}

void FileReceiver::data(Reader& r) {
  uint32_t id = 0;
  if (!r.get(id)) return;
  auto it = active_.find(id);
  if (it == active_.end()) return;  // refused or failed earlier: drop silently
  Incoming& in = it->second;
  size_t n = r.remaining();
  if (in.received + n > in.size) return fail(id, "more data than announced");
  in.out.write(reinterpret_cast<const char*>(r.rest()), static_cast<std::streamsize>(n));
  if (!in.out) return fail(id, "write error on the host (disk full?)");
  in.received += n;
  if (in.received - in.lastAck >= kFileAckEvery) {
    in.lastAck = in.received;
    Writer w;
    w.put(id).put(in.received);
    ch_.sendMessage(Msg::FileAck, w.data());
  }
}

void FileReceiver::end(Reader& r) {
  uint32_t id = 0;
  if (!r.get(id)) return;
  auto it = active_.find(id);
  if (it == active_.end()) return;
  Incoming& in = it->second;
  if (in.received != in.size) return fail(id, "transfer incomplete");
  in.out.close();
  if (!in.out) return fail(id, "write error on the host (disk full?)");

  std::error_code ec;
  fs::path finalPath = dir_ / pathFromUtf8(in.name);
  if (fs::exists(finalPath, ec)) return fail(id, "a file named " + in.name + " appeared meanwhile");
  fs::rename(in.partPath, finalPath, ec);
  if (ec) return fail(id, "cannot rename: " + ec.message());

  std::string where = pathToUtf8(fs::path(finalPath).make_preferred());
  log_("saved " + where);
  active_.erase(it);
  result(id, FileStatus::Saved, where);
}

}  // namespace rd
