#include "common/discovery.h"

#include <sodium.h>

#include <algorithm>
#include <chrono>
#include <set>

#include "common/utf8.h"

namespace rd {
namespace {

using Clock = std::chrono::steady_clock;

constexpr size_t kMaxFound = 100;  // a flood of fake answers must not fill the memory
constexpr int kMaxMissed = 4;      // Wi-Fi loses broadcasts now and then

// Names come from the network: no control characters, which a terminal might obey.
std::string cleanName(const std::string& s) {
  const std::string valid = validUtf8(s);
  std::string out;
  for (size_t i = 0; i < valid.size(); ++i) {
    const auto c = static_cast<unsigned char>(valid[i]);
    const auto next = i + 1 < valid.size() ? static_cast<unsigned char>(valid[i + 1]) : 0;
    if (c == 0xC2 && next < 0xA0) { ++i; continue; }  // U+0080..U+009F
    if (c >= 0x20 && c != 0x7F) out += valid[i];
  }
  return cutUtf8(out, kMaxHostName);
}

bool onLocalNetwork(uint32_t ip) {
  for (const LocalNet& n : localNets())
    if ((ip & n.mask) == (n.ip & n.mask)) return true;
  return false;
}

bool before(const FoundHost& a, const FoundHost& b) {
  auto lower = [](std::string s) {
    for (char& c : s)
      if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return s;
  };
  const std::string na = lower(a.name), nb = lower(b.name);
  return na != nb ? na < nb : a.address() < b.address();
}

}  // namespace

std::string FoundHost::address() const {
  return port == kDefaultPort ? ip : ip + ":" + std::to_string(port);
}

std::vector<uint8_t> makeAnswer(uint64_t nonce, const FoundHost& self) {
  const std::string name = cleanName(self.name);
  Writer w;
  w.put(kMagic).put(FindMsg::Answer).put(nonce).put(self.id).put(self.version).put(self.port);
  w.put(self.os).put(static_cast<uint8_t>(self.busy)).put(static_cast<uint8_t>(name.size()));
  w.bytes(name.data(), name.size());
  return w.data();
}

bool parseAnswer(const uint8_t* data, size_t n, uint64_t nonce, FoundHost& out) {
  Reader r(data, n);
  uint32_t magic;
  FindMsg kind;
  uint64_t echo;
  uint8_t busy, len;
  if (!r.get(magic) || !r.get(kind) || !r.get(echo) || magic != kMagic || kind != FindMsg::Answer ||
      echo != nonce)
    return false;
  if (!r.get(out.id) || !r.get(out.version) || !r.get(out.port) || !r.get(out.os) || !r.get(busy) ||
      !r.get(len) || r.remaining() < len || out.port == 0)
    return false;
  out.busy = busy != 0;
  out.name = cleanName(std::string(reinterpret_cast<const char*>(r.rest()), len));
  return true;
}

// ---- host -----------------------------------------------------------------------

bool HostAnnouncer::start(uint16_t tcpPort, std::function<bool()> busy, std::string& err) {
  stop();
  sock_ = Socket::openUdp(kDefaultPort, err);
  if (!sock_.valid()) return false;
  randombytes_buf(&self_.id, sizeof self_.id);
  self_.name = cleanName(hostName());
  self_.port = tcpPort;
  self_.version = kProtocolVersion;
#if defined(_WIN32)
  self_.os = HostOs::Windows;
#elif defined(__APPLE__)
  self_.os = HostOs::Mac;
#endif
  busy_ = std::move(busy);
  running_ = true;
  thread_ = std::thread([this] { loop(); });
  return true;
}

void HostAnnouncer::stop() {
  running_ = false;
  if (thread_.joinable()) thread_.join();
  sock_.close();
  self_ = {};
}

void HostAnnouncer::loop() {
  while (running_) {
    if (!sock_.waitReadable(200)) continue;  // poll so stop() is noticed
    uint8_t buf[512];  // room for the longer questions of later versions
    Endpoint from;
    const int n = sock_.recvFrom(buf, sizeof buf, from);
    if (n < static_cast<int>(kFindQuestionSize)) continue;  // shorter than an answer may be
    Reader r(buf, static_cast<size_t>(n));
    uint32_t magic;
    FindMsg kind;
    uint64_t nonce;
    if (!r.get(magic) || !r.get(kind) || !r.get(nonce) || magic != kMagic || kind != FindMsg::Question)
      continue;
    if (!onLocalNetwork(from.ip)) continue;  // strangers don't need to know this computer's name
    FoundHost self = self_;
    self.busy = busy_ && busy_();
    const std::vector<uint8_t> answer = makeAnswer(nonce, self);
    sock_.sendTo(answer.data(), answer.size(), from);
  }
}

// ---- viewer ---------------------------------------------------------------------

HostFinder::HostFinder() {
  randombytes_buf(&nonce_, sizeof nonce_);
  thread_ = std::thread([this] { loop(); });
}

HostFinder::~HostFinder() {
  {
    std::lock_guard<std::mutex> lock(mu_);
    quit_ = true;
  }
  cv_.notify_all();
  thread_.join();
}

void HostFinder::setActive(bool on) {
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (active_ == on) return;
    active_ = on;
  }
  cv_.notify_all();
}

std::vector<FoundHost> HostFinder::hosts() const {
  std::vector<FoundHost> out;
  {
    std::lock_guard<std::mutex> lock(mu_);
    for (const Entry& e : found_) out.push_back(e.host);
  }
  std::sort(out.begin(), out.end(), before);
  return out;
}

HostFinder::State HostFinder::state() const {
  std::lock_guard<std::mutex> lock(mu_);
  return state_;
}

void HostFinder::loop() {
  std::string err;
  Socket sock;
  int asked = 0;
  while (!quit_) {
    if (!active_) {
      std::unique_lock<std::mutex> lock(mu_);
      cv_.wait(lock, [this] { return quit_ || active_; });
      asked = 0;
      continue;
    }
    if (!sock.valid()) sock = Socket::openUdp(0, err);
    const State state = ask(sock);
    {
      std::lock_guard<std::mutex> lock(mu_);
      state_ = state;
    }
    if (state == State::Blocked) sock.close();  // a new one each time notices when the user allows it
    listen(sock, ++asked < 4 ? 600 : 3000);  // quick at first: the list fills while you look
  }
}

HostFinder::State HostFinder::ask(Socket& sock) {
  {
    std::lock_guard<std::mutex> lock(mu_);
    std::erase_if(found_, [](Entry& e) { return ++e.missed > kMaxMissed; });
  }
  std::vector<uint8_t> question = Writer().put(kMagic).put(FindMsg::Question).put(nonce_).data();
  question.resize(kFindQuestionSize);
  std::set<uint32_t> targets;  // two adapters can be on the same network
  for (const LocalNet& n : localNets())
    if (n.canBroadcast) targets.insert(n.ip | ~n.mask);
  bool sent = false, blocked = false;
  for (uint32_t ip : targets) {
    const Socket::Sent result = sock.sendTo(question.data(), question.size(), {ip, kDefaultPort});
    sent = sent || result == Socket::Sent::Ok;
    blocked = blocked || result == Socket::Sent::Blocked;
  }
  return sent ? State::Searching : blocked ? State::Blocked : State::NoNetwork;
}

void HostFinder::listen(Socket& sock, int ms) {
  const auto until = Clock::now() + std::chrono::milliseconds(ms);
  while (active_ && !quit_) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - Clock::now()).count();
    if (left <= 0) return;
    if (!sock.valid()) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (!sock.waitReadable(static_cast<int>(std::min<long long>(left, 200)))) continue;
    uint8_t buf[512];
    Endpoint from;
    const int n = sock.recvFrom(buf, sizeof buf, from);
    FoundHost h;
    if (n <= 0 || !parseAnswer(buf, static_cast<size_t>(n), nonce_, h)) continue;
    h.ip = ipText(from.ip);
    add(h);
  }
}

void HostFinder::add(const FoundHost& h) {
  std::lock_guard<std::mutex> lock(mu_);
  // The same address with another id: sharing was stopped and started again.
  std::erase_if(found_, [&h](const Entry& e) {
    return e.host.id != h.id && e.host.ip == h.ip && e.host.port == h.port;
  });
  for (Entry& e : found_) {
    if (e.host.id != h.id) continue;
    // A computer with two adapters answers from both. Stay with one, or the list would flicker.
    if (e.host.ip != h.ip && e.missed < 3) return;
    e = {h, 0};
    return;
  }
  if (found_.size() < kMaxFound) found_.push_back({h, 0});
}

}  // namespace rd
