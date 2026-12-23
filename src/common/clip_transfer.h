// Files on the clipboard, across the connection (portable part).
//
// When files are copied on one side, that side ("owner") announces a list:
// names, sizes, folders, but no data. The other side puts virtual files on its
// clipboard (see clipfiles.h); when something pastes them, each file is pulled
// from the owner then, chunk by chunk, with the same 1 MiB window as dropped
// files. macOS has no virtual files: there they are pulled before that, small
// ones by themselves, large ones when the user says so.
//
// Security: an owner serves only the entries of the list it announced last,
// by index; a puller sanitizes every path component it gets from the peer.
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common/protocol.h"
#include "common/secure.h"

namespace rd {

struct ClipEntry {
  std::string path;  // relative, "/"-separated, every component sanitized
  uint64_t size = 0;
  bool folder = false;
};

// What a list adds up to. The sizes come from the peer, so the sum stops at the maximum.
struct ClipTotal {
  size_t files = 0;
  uint64_t bytes = 0;
  std::string text() const;  // "3 file(s), 12.3 MB"
};
ClipTotal clipTotal(const std::vector<ClipEntry>& entries);

class ClipTransfer;

// One remote file being read (pasted). Any thread. Destroying it before the
// end cancels the transfer.
class PullReader {
 public:
  struct State;
  struct Link;
  PullReader(std::shared_ptr<State> st, std::shared_ptr<Link> link);
  ~PullReader();
  PullReader(const PullReader&) = delete;
  PullReader& operator=(const PullReader&) = delete;

  // Blocks until data, end or error. Returns bytes read, 0 at the end, -1 on
  // error or after `timeoutMs` without data.
  long long read(void* buf, size_t n, int timeoutMs = 30000);
  uint64_t size() const;
  uint64_t position() const;
  std::string error() const;

 private:
  std::shared_ptr<State> st_;
  std::shared_ptr<Link> link_;
};

class ClipTransfer {
 public:
  using Log = std::function<void(const std::string&)>;
  using Opener = std::function<std::shared_ptr<PullReader>(uint32_t listId, uint32_t index)>;
  using ListHandler = std::function<void(uint32_t listId, const std::vector<ClipEntry>&)>;

  // `peer` names the other side in log lines ("viewer" / "host"). When not
  // `allowed`, nothing is announced, remote lists are ignored and pulls refused.
  ClipTransfer(SecureChannel& ch, std::string peer, bool allowed, Log log);
  ~ClipTransfer();
  ClipTransfer(const ClipTransfer&) = delete;
  ClipTransfer& operator=(const ClipTransfer&) = delete;

  // Called with each list the peer announces (receive thread). Set before
  // messages flow.
  void setListHandler(ListHandler h) { onList_ = std::move(h); }

  // Files were copied locally: walk them and announce the list. Any thread.
  void announce(const std::vector<std::filesystem::path>& paths);
  // Opens a file of a list the peer announced. Safe to call after this object
  // is gone (returns nullptr).
  Opener opener();

  // Handles ClipFiles and Pull* messages; false for anything else.
  bool handle(Msg type, const std::vector<uint8_t>& payload);
  // Fails pending reads and stops serving. Call before tearing down whatever
  // may be blocked in a read (the OS clipboard thread); the destructor does too.
  void close();

 private:
  struct Job;  // a file being served
  void onRemoteList(Reader& r);
  void onPullOpen(Reader& r);
  void serve(std::shared_ptr<Job> job);
  void reapJobs();

  SecureChannel& ch_;
  std::string peer_;
  bool allowed_;
  Log log_;
  ListHandler onList_;
  std::shared_ptr<PullReader::Link> link_;

  std::mutex mu_;  // guards everything below
  bool closed_ = false;
  // Owner side: the list announced last.
  uint32_t listId_ = 0;
  std::vector<ClipEntry> entries_;
  std::vector<std::filesystem::path> sources_;  // empty for folders
  std::map<uint32_t, std::shared_ptr<Job>> jobs_;
  std::condition_variable jobCv_;
  // Puller side.
  uint32_t nextPullId_ = 1;
  std::map<uint32_t, std::weak_ptr<PullReader::State>> pulls_;
  uint32_t remoteListId_ = 0;
  std::vector<ClipEntry> remote_;

  friend class PullReader;
};

// Downloads one file of a list the peer announced. If that fails, `err` says why and nothing is
// left at `target`. `onData` gets the size of each piece and can return false to stop.
bool pullFile(const ClipTransfer::Opener& open, uint32_t listId, uint32_t index,
              const std::filesystem::path& target, std::string& err,
              const std::function<bool(size_t)>& onData = {});

// Validates a peer path: every component sanitized, no empty / "." / ".."
// parts. Returns false if unusable.
bool sanitizeClipPath(const std::string& in, std::string& out);

}  // namespace rd
