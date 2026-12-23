// Receives files the viewer sends (dropped on its window) into one folder.
// Portable (std::filesystem). Names from the viewer are untrusted: only the
// final component is used, sanitized, and never overwrites an existing file.
// Data goes to "<name>.part" and is renamed when complete; unfinished
// transfers are deleted on disconnect.
#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "common/protocol.h"
#include "common/secure.h"

namespace rd {

// Exposed for tests: the file name that would be used for `requested`.
std::string sanitizeFileName(const std::string& requested);

class FileReceiver {
 public:
  using Log = std::function<void(const std::string&)>;
  // If `enabled` is false every transfer is refused with `refuseReason`.
  FileReceiver(SecureChannel& ch, std::filesystem::path dir, bool enabled, std::string refuseReason,
               Log log = {});
  ~FileReceiver();
  FileReceiver(const FileReceiver&) = delete;
  FileReceiver& operator=(const FileReceiver&) = delete;

  // Handles FileBegin/FileData/FileEnd. Returns false for other messages.
  bool handle(Msg type, const std::vector<uint8_t>& payload);

 private:
  struct Incoming {
    std::ofstream out;
    std::filesystem::path partPath;
    std::string name;  // sanitized
    uint64_t size = 0, received = 0, lastAck = 0;
  };

  void begin(Reader& r);
  void data(Reader& r);
  void end(Reader& r);
  void result(uint32_t id, FileStatus status, const std::string& message);
  void fail(uint32_t id, const std::string& message);  // drops the transfer

  SecureChannel& ch_;
  std::filesystem::path dir_;
  bool enabled_;
  std::string refuseReason_;
  Log log_;
  std::map<uint32_t, Incoming> active_;
};

}  // namespace rd
