#include "viewer/file_sender.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

#include "common/paths.h"

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace rd {

FileSender::FileSender(SecureChannel& ch, Status status) : ch_(ch), status_(std::move(status)) {
  thread_ = std::thread([this] { run(); });
}

FileSender::~FileSender() {
  {
    std::lock_guard<std::mutex> lock(mu_);
    stop_ = true;
  }
  cv_.notify_all();
  thread_.join();
}

void FileSender::enqueue(const std::string& utf8Path) {
  {
    std::lock_guard<std::mutex> lock(mu_);
    queue_.push_back(utf8Path);
  }
  cv_.notify_all();
}

void FileSender::onAck(uint32_t id, uint64_t bytesWritten) {
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (id == currentId_ && bytesWritten > acked_) acked_ = bytesWritten;
  }
  cv_.notify_all();
}

void FileSender::onResult(uint32_t id, FileStatus status, const std::string& message) {
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (id != currentId_) return;
    haveResult_ = true;
    result_ = status;
    resultMsg_ = message;
  }
  cv_.notify_all();
}

void FileSender::run() {
  for (;;) {
    std::string path;
    {
      std::unique_lock<std::mutex> lock(mu_);
      cv_.wait(lock, [this] { return stop_ || !queue_.empty(); });
      if (stop_) return;
      path = queue_.front();
      queue_.pop_front();
    }
    sendOne(path);
  }
}

void FileSender::sendOne(const std::string& utf8Path) {
  fs::path p = pathFromUtf8(utf8Path);
  std::string name = pathToUtf8(p.filename());
  std::error_code ec;
  if (fs::is_directory(p, ec)) { status_(name + ": folders aren't supported yet"); return; }
  uint64_t size = fs::file_size(p, ec);
  std::ifstream in(p, std::ios::binary);
  if (ec || !in) { status_(name + ": cannot read"); return; }

  uint32_t id;
  {
    std::lock_guard<std::mutex> lock(mu_);
    id = currentId_ = nextId_++;
    acked_ = 0;
    haveResult_ = false;
  }
  Writer begin;
  begin.put(id).put(size).bytes(name.data(), name.size());
  if (!ch_.sendMessage(Msg::FileBegin, begin.data())) return;

  std::vector<uint8_t> msg(4 + kFileChunk);
  std::memcpy(msg.data(), &id, 4);
  uint64_t sent = 0;
  int lastPct = -1;
  auto lastReport = Clock::now();
  auto started = Clock::now();
  bool aborted = false;

  while (sent < size) {
    {
      // Flow control: wait for the host to catch up, or for a refusal.
      std::unique_lock<std::mutex> lock(mu_);
      cv_.wait(lock, [&] { return stop_ || haveResult_ || sent - acked_ < kFileWindow; });
      if (stop_) return;
      if (haveResult_) { aborted = true; break; }
    }
    size_t n = static_cast<size_t>(std::min<uint64_t>(kFileChunk, size - sent));
    in.read(reinterpret_cast<char*>(msg.data() + 4), static_cast<std::streamsize>(n));
    if (static_cast<size_t>(in.gcount()) != n) { status_(name + ": read error"); return; }
    if (!ch_.sendMessage(Msg::FileData, msg.data(), 4 + n)) return;
    sent += n;

    uint64_t acked;
    {
      std::lock_guard<std::mutex> lock(mu_);
      acked = acked_;
    }
    int pct = size ? static_cast<int>(acked * 100 / size) : 100;
    if (pct != lastPct && Clock::now() - lastReport >= std::chrono::milliseconds(250)) {
      status_("sending " + name + " " + std::to_string(pct) + "%");
      lastPct = pct;
      lastReport = Clock::now();
    }
  }

  if (!aborted) {
    Writer end;
    end.put(id);
    if (!ch_.sendMessage(Msg::FileEnd, end.data())) return;
  }

  std::unique_lock<std::mutex> lock(mu_);
  cv_.wait(lock, [this] { return stop_ || haveResult_; });
  if (stop_) return;
  FileStatus st = result_;
  std::string msgText = resultMsg_;
  currentId_ = 0;
  lock.unlock();

  double secs = std::chrono::duration<double>(Clock::now() - started).count();
  char rate[64] = "";
  if (st == FileStatus::Saved && secs > 0.05)
    std::snprintf(rate, sizeof rate, " (%.1f MB/s)", size / secs / 1e6);
  switch (st) {
    case FileStatus::Saved: status_(name + " saved on host: " + msgText + rate); break;
    case FileStatus::Refused: status_(name + " refused: " + msgText); break;
    case FileStatus::Failed: status_(name + " failed: " + msgText); break;
  }
}

}  // namespace rd
