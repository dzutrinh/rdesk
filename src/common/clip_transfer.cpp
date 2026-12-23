#include "common/clip_transfer.h"

#include <algorithm>
#include <cstring>
#include <fstream>

#include "common/paths.h"
#include "host/file_receiver.h"  // sanitizeFileName

namespace fs = std::filesystem;

namespace rd {

struct PullReader::State {
  std::mutex mu;
  std::condition_variable cv;
  uint32_t id = 0;
  std::string name;
  std::vector<uint8_t> buf;  // received, not yet read: buf[off..]
  size_t off = 0;
  uint64_t size = 0, received = 0, pos = 0, lastAck = 0;
  bool ended = false, failed = false;
  std::string err;
};

struct PullReader::Link {
  std::mutex mu;  // held while using xfer
  ClipTransfer* xfer = nullptr;
};

struct ClipTransfer::Job {
  uint32_t id = 0;
  fs::path path;
  std::string name;
  uint64_t size = 0, sent = 0, acked = 0;  // sent/acked: under ClipTransfer::mu_
  bool cancel = false;
  std::thread thread;
  std::atomic<bool> done{false};
};

bool sanitizeClipPath(const std::string& in, std::string& out) {
  out.clear();
  size_t start = 0;
  while (start <= in.size()) {
    size_t slash = in.find('/', start);
    std::string part = in.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
    if (part.empty() || part == "." || part == ".." || part.find('\\') != std::string::npos) return false;
    if (!out.empty()) out += '/';
    out += sanitizeFileName(part);
    if (slash == std::string::npos) break;
    start = slash + 1;
  }
  return !out.empty();
}

ClipTotal clipTotal(const std::vector<ClipEntry>& entries) {
  ClipTotal t;
  for (const ClipEntry& e : entries) {
    if (e.folder) continue;
    ++t.files;
    t.bytes = e.size > UINT64_MAX - t.bytes ? UINT64_MAX : t.bytes + e.size;
  }
  return t;
}

std::string ClipTotal::text() const {
  char s[64];
  std::snprintf(s, sizeof s, "%zu file(s), %.1f MB", files, bytes / 1e6);
  return s;
}

bool pullFile(const ClipTransfer::Opener& open, uint32_t listId, uint32_t index, const fs::path& target,
              std::string& err, const std::function<bool(size_t)>& onData) {
  std::shared_ptr<PullReader> reader = open ? open(listId, index) : nullptr;
  if (!reader) { err = "no longer available"; return false; }
  std::ofstream out(target, std::ios::binary);
  if (!out) { err = "cannot create the file"; return false; }
  std::vector<char> buf(kFileChunk);
  bool go = true;
  long long n;
  while ((n = reader->read(buf.data(), buf.size())) > 0) {
    out.write(buf.data(), static_cast<std::streamsize>(n));
    go = !onData || onData(static_cast<size_t>(n));
    if (!out || !go) break;
  }
  out.close();
  if (n == 0 && out) return true;
  err = n < 0 ? reader->error() : !out ? "write error (disk full?)" : "cancelled";
  std::error_code ec;
  fs::remove(target, ec);
  return false;
}

// ---- PullReader ----------------------------------------------------------------

PullReader::PullReader(std::shared_ptr<State> st, std::shared_ptr<Link> link)
    : st_(std::move(st)), link_(std::move(link)) {}

PullReader::~PullReader() {
  bool unfinished;
  {
    std::lock_guard<std::mutex> lk(st_->mu);
    unfinished = !st_->ended;  // also after a local timeout: stop the sender
  }
  std::lock_guard<std::mutex> lk(link_->mu);
  if (ClipTransfer* x = link_->xfer) {
    if (unfinished) {
      Writer w;
      w.put(st_->id);
      x->ch_.sendMessage(Msg::PullCancel, w.data());
    }
    std::lock_guard<std::mutex> lk2(x->mu_);
    x->pulls_.erase(st_->id);
  }
}

long long PullReader::read(void* out, size_t n, int timeoutMs) {
  std::unique_lock<std::mutex> lk(st_->mu);
  auto ready = [&] { return st_->off < st_->buf.size() || st_->ended || st_->failed; };
  if (!st_->cv.wait_for(lk, std::chrono::milliseconds(timeoutMs), ready)) {
    st_->failed = true;
    st_->err = "timed out";
    return -1;
  }
  if (st_->off < st_->buf.size()) {
    size_t k = std::min(n, st_->buf.size() - st_->off);
    std::memcpy(out, st_->buf.data() + st_->off, k);
    st_->off += k;
    if (st_->off == st_->buf.size()) {
      st_->buf.clear();
      st_->off = 0;
    }
    st_->pos += k;
    const bool ack = st_->pos - st_->lastAck >= kFileAckEvery;
    if (ack) st_->lastAck = st_->pos;
    const uint64_t pos = st_->pos;
    const uint32_t id = st_->id;
    lk.unlock();
    if (ack) {
      std::lock_guard<std::mutex> l(link_->mu);
      if (link_->xfer) {
        Writer w;
        w.put(id).put(pos);
        link_->xfer->ch_.sendMessage(Msg::PullAck, w.data());
      }
    }
    return static_cast<long long>(k);
  }
  return st_->failed ? -1 : 0;
}

uint64_t PullReader::size() const {
  std::lock_guard<std::mutex> lk(st_->mu);
  return st_->size;
}

uint64_t PullReader::position() const {
  std::lock_guard<std::mutex> lk(st_->mu);
  return st_->pos;
}

std::string PullReader::error() const {
  std::lock_guard<std::mutex> lk(st_->mu);
  return st_->err;
}

// ---- ClipTransfer ----------------------------------------------------------------

ClipTransfer::ClipTransfer(SecureChannel& ch, std::string peer, bool allowed, Log log)
    : ch_(ch), peer_(std::move(peer)), allowed_(allowed), log_(std::move(log)),
      link_(std::make_shared<PullReader::Link>()) {
  link_->xfer = this;
}

ClipTransfer::~ClipTransfer() { close(); }

void ClipTransfer::close() {
  {
    std::lock_guard<std::mutex> lk(link_->mu);  // no reader can reach us after this
    link_->xfer = nullptr;
  }
  std::map<uint32_t, std::shared_ptr<Job>> jobs;
  {
    std::lock_guard<std::mutex> lk(mu_);
    if (closed_) return;
    closed_ = true;
    for (auto& [id, weak] : pulls_)
      if (auto st = weak.lock()) {
        std::lock_guard<std::mutex> l(st->mu);
        if (!st->ended) {
          st->failed = true;
          st->err = "disconnected";
        }
        st->cv.notify_all();
      }
    pulls_.clear();
    jobs.swap(jobs_);
  }
  jobCv_.notify_all();
  for (auto& [id, job] : jobs)
    if (job->thread.joinable()) job->thread.join();
}

ClipTransfer::Opener ClipTransfer::opener() {
  std::shared_ptr<PullReader::Link> link = link_;
  return [link](uint32_t listId, uint32_t index) -> std::shared_ptr<PullReader> {
    std::lock_guard<std::mutex> lk(link->mu);
    ClipTransfer* x = link->xfer;
    if (!x) return nullptr;
    auto st = std::make_shared<PullReader::State>();
    {
      std::lock_guard<std::mutex> l(x->mu_);
      if (x->closed_ || listId != x->remoteListId_ || index >= x->remote_.size() ||
          x->remote_[index].folder)
        return nullptr;
      st->id = x->nextPullId_++;
      st->name = x->remote_[index].path;
      st->size = x->remote_[index].size;
      x->pulls_[st->id] = st;
    }
    Writer w;
    w.put(st->id).put(listId).put(index);
    if (!x->ch_.sendMessage(Msg::PullOpen, w.data())) return nullptr;
    return std::make_shared<PullReader>(st, link);
  };
}

void ClipTransfer::announce(const std::vector<fs::path>& paths) {
  if (!allowed_) return;
  std::vector<ClipEntry> entries;
  std::vector<fs::path> sources;
  auto add = [&](const std::string& rel, const fs::path& src, bool folder) {
    std::error_code ec;
    const uint64_t size = folder ? 0 : fs::file_size(src, ec);
    if (ec) return;  // gone meanwhile
    entries.push_back(ClipEntry{rel, size, folder});
    sources.push_back(folder ? fs::path() : src);
  };
  for (const fs::path& p : paths) {
    std::error_code ec;
    const std::string name = pathToUtf8(p.filename());
    if (name.empty()) continue;  // a drive root
    if (fs::is_directory(p, ec)) {
      add(name, p, true);
      for (fs::recursive_directory_iterator it(p, fs::directory_options::skip_permission_denied, ec), end;
           !ec && it != end && entries.size() <= kMaxClipEntries; it.increment(ec)) {
        std::string rel = pathToUtf8(it->path().lexically_relative(p));
        std::replace(rel.begin(), rel.end(), '\\', '/');
        std::error_code e2;
        if (it->is_directory(e2)) add(name + "/" + rel, it->path(), true);
        else if (it->is_regular_file(e2)) add(name + "/" + rel, it->path(), false);
      }
      if (ec) {  // e.g. macOS doesn't let this program into the folder: better nothing than a part
        log_("copied files not offered to the " + peer_ + ": can't read all of " + name + " (" + ec.message() + ")");
        return;
      }
    } else if (fs::is_regular_file(p, ec)) {
      add(name, p, false);
    }
    if (entries.size() > kMaxClipEntries) break;
  }
  if (entries.empty()) return;
  if (entries.size() > kMaxClipEntries) {
    log_("copied files not offered to the " + peer_ + ": more than " + std::to_string(kMaxClipEntries) +
         " files and folders");
    return;
  }

  Writer w;
  uint32_t id;
  {
    std::lock_guard<std::mutex> lk(mu_);
    if (closed_) return;
    id = ++listId_;
    entries_ = entries;
    sources_.swap(sources);
  }
  w.put(id).put(static_cast<uint32_t>(entries.size()));
  for (const ClipEntry& e : entries) {
    w.put<uint8_t>(e.folder ? 1 : 0).put(e.size).put(static_cast<uint16_t>(e.path.size()));
    w.bytes(e.path.data(), e.path.size());
  }
  if (!ch_.sendMessage(Msg::ClipFiles, w.data())) return;
  log_("copied " + clipTotal(entries).text() + ": available to paste on the " + peer_);
}

bool ClipTransfer::handle(Msg type, const std::vector<uint8_t>& payload) {
  Reader r(payload);
  switch (type) {
    case Msg::ClipFiles:
      onRemoteList(r);
      return true;
    case Msg::PullOpen:
      onPullOpen(r);
      return true;
    case Msg::PullData: {
      uint32_t id;
      if (!r.get(id)) return true;
      std::shared_ptr<PullReader::State> st;
      {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = pulls_.find(id);
        if (it != pulls_.end()) st = it->second.lock();
      }
      if (!st) return true;  // cancelled meanwhile
      std::lock_guard<std::mutex> lk(st->mu);
      if (st->ended || st->failed) return true;
      st->received += r.remaining();
      if (st->received > st->size || st->buf.size() - st->off > 2 * kFileWindow) {
        st->failed = true;  // more than announced, or ignoring the window
        st->err = "protocol error";
      } else {
        st->buf.insert(st->buf.end(), r.rest(), r.rest() + r.remaining());
      }
      st->cv.notify_all();
      return true;
    }
    case Msg::PullEnd: {
      uint32_t id;
      uint8_t status;
      if (!r.get(id) || !r.get(status)) return true;
      std::shared_ptr<PullReader::State> st;
      {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = pulls_.find(id);
        if (it != pulls_.end()) st = it->second.lock();
      }
      if (!st) return true;
      std::lock_guard<std::mutex> lk(st->mu);
      if (status == static_cast<uint8_t>(FileStatus::Saved) && st->received == st->size) {
        st->ended = true;
      } else if (!st->failed) {
        st->failed = true;
        st->err.assign(reinterpret_cast<const char*>(r.rest()), r.remaining());
        if (st->err.empty()) st->err = "incomplete";
      }
      st->cv.notify_all();
      return true;
    }
    case Msg::PullAck:
    case Msg::PullCancel: {
      uint32_t id;
      uint64_t consumed = 0;
      if (!r.get(id) || (type == Msg::PullAck && !r.get(consumed))) return true;
      {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = jobs_.find(id);
        if (it == jobs_.end()) return true;
        if (type == Msg::PullCancel) it->second->cancel = true;
        else it->second->acked = std::max(it->second->acked, std::min(consumed, it->second->sent));
      }
      jobCv_.notify_all();
      return true;
    }
    default:
      return false;
  }
}

void ClipTransfer::onRemoteList(Reader& r) {
  if (!allowed_) return;
  uint32_t listId = 0, count = 0;
  if (!r.get(listId) || !r.get(count) || count == 0 || count > kMaxClipEntries) return;
  std::vector<ClipEntry> entries;
  entries.reserve(count);
  for (uint32_t i = 0; i < count; ++i) {
    uint8_t flags;
    uint64_t size;
    uint16_t n;
    if (!r.get(flags) || !r.get(size) || !r.get(n) || r.remaining() < n) return;
    std::string raw(reinterpret_cast<const char*>(r.rest()), n), clean;
    r.skip(n);
    if (!sanitizeClipPath(raw, clean)) {
      log_("ignored files copied on the " + peer_ + ": unusable name");
      return;
    }
    entries.push_back(ClipEntry{clean, (flags & 1) ? 0 : size, (flags & 1) != 0});
  }
  {
    std::lock_guard<std::mutex> lk(mu_);
    if (closed_) return;
    remoteListId_ = listId;
    remote_ = entries;
  }
  if (onList_) onList_(listId, entries);
}

void ClipTransfer::onPullOpen(Reader& r) {
  uint32_t pullId, listId, index;
  if (!r.get(pullId) || !r.get(listId) || !r.get(index)) return;
  std::string refuse;
  {
    std::lock_guard<std::mutex> lk(mu_);
    reapJobs();
    if (!allowed_ || closed_) refuse = "file transfer is not allowed";
    else if (listId != listId_ || index >= entries_.size() || entries_[index].folder)
      refuse = "no longer available";
    else if (jobs_.count(pullId)) refuse = "duplicate request";
    else if (jobs_.size() >= 8) refuse = "too many files at once";
    else {
      auto job = std::make_shared<Job>();
      job->id = pullId;
      job->path = sources_[index];
      job->name = entries_[index].path;
      job->size = entries_[index].size;
      jobs_[pullId] = job;
      job->thread = std::thread([this, job] { serve(job); });
    }
  }
  if (!refuse.empty()) {
    Writer w;
    w.put(pullId).put(static_cast<uint8_t>(FileStatus::Refused)).bytes(refuse.data(), refuse.size());
    ch_.sendMessage(Msg::PullEnd, w.data());
  }
}

void ClipTransfer::reapJobs() {
  for (auto it = jobs_.begin(); it != jobs_.end();) {
    if (it->second->done) {
      if (it->second->thread.joinable()) it->second->thread.join();
      it = jobs_.erase(it);
    } else {
      ++it;
    }
  }
}

void ClipTransfer::serve(std::shared_ptr<Job> job) {
  log_("clipboard file -> " + peer_ + ": " + job->name + " (" + std::to_string(job->size) + " bytes)");
  auto end = [&](FileStatus st, const std::string& msg) {
    Writer w;
    w.put(job->id).put(static_cast<uint8_t>(st)).bytes(msg.data(), msg.size());
    ch_.sendMessage(Msg::PullEnd, w.data());
    if (st != FileStatus::Saved && !msg.empty()) log_("clipboard file " + job->name + ": " + msg);
  };
  std::ifstream in(job->path, std::ios::binary);
  if (!in) {
    end(FileStatus::Failed, "cannot read the file");
  } else {
    std::vector<char> chunk(kFileChunk);
    uint64_t sent = 0;
    for (;;) {
      {
        std::unique_lock<std::mutex> lk(mu_);
        jobCv_.wait(lk, [&] { return closed_ || job->cancel || job->sent - job->acked < kFileWindow; });
        if (closed_ || job->cancel) break;
      }
      in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
      const size_t n = static_cast<size_t>(in.gcount());
      if (n == 0) {
        if (in.bad()) end(FileStatus::Failed, "read error");
        else if (sent != job->size) end(FileStatus::Failed, "the file changed while copying");
        else end(FileStatus::Saved, "");
        break;
      }
      if (sent + n > job->size) {
        end(FileStatus::Failed, "the file changed while copying");
        break;
      }
      Writer w;
      w.put(job->id).bytes(chunk.data(), n);
      if (!ch_.sendMessage(Msg::PullData, w.data())) break;
      sent += n;
      std::lock_guard<std::mutex> lk(mu_);
      job->sent = sent;
    }
  }
  job->done = true;
}

}  // namespace rd
