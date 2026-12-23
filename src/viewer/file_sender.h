// Sends files dropped on the viewer window to the host, one at a time, on a
// background thread. At most kFileWindow bytes are in flight (unacknowledged)
// so mouse/keyboard messages don't queue up behind file data.
#pragma once
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

#include "common/protocol.h"
#include "common/secure.h"

namespace rd {

class FileSender {
 public:
  // `status` receives short human-readable progress lines, from the worker thread.
  using Status = std::function<void(const std::string&)>;

  FileSender(SecureChannel& ch, Status status);
  ~FileSender();  // abandons queued and in-progress transfers
  FileSender(const FileSender&) = delete;
  FileSender& operator=(const FileSender&) = delete;

  void enqueue(const std::string& utf8Path);

  // Called by the network thread.
  void onAck(uint32_t id, uint64_t bytesWritten);
  void onResult(uint32_t id, FileStatus status, const std::string& message);

 private:
  void run();
  void sendOne(const std::string& utf8Path);

  SecureChannel& ch_;
  Status status_;
  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<std::string> queue_;
  bool stop_ = false;
  uint32_t nextId_ = 1;
  uint32_t currentId_ = 0;
  uint64_t acked_ = 0;
  bool haveResult_ = false;
  FileStatus result_ = FileStatus::Failed;
  std::string resultMsg_;
  std::thread thread_;
};

}  // namespace rd
