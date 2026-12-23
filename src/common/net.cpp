#include "common/net.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using sock_t = SOCKET;
static void closeSock(sock_t s) { closesocket(s); }
constexpr int kShutBoth = SD_BOTH;
constexpr int kSendFlags = 0;
#else
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using sock_t = int;
static void closeSock(sock_t s) { ::close(s); }
constexpr int kShutBoth = SHUT_RDWR;
#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif
#endif

#include <chrono>
#include <cstring>
#include <string>
#include <thread>

#ifdef __APPLE__
#include <cerrno>
// macOS asks the user whether an app may use the local network (Apple's technote TN3179). Until
// they answer, and after a no, connections fail with this error and .local names aren't found.
static bool maybeBlocked() { return errno == EHOSTUNREACH; }
static bool maybeBlocked(const std::string& name) { return name.ends_with(".local"); }
constexpr const char* kBlockedHint =
    "\nmacOS may be blocking it: see System Settings > Privacy & Security > Local Network.";
#else
static bool maybeBlocked() { return false; }
static bool maybeBlocked(const std::string&) { return false; }
constexpr const char* kBlockedHint = "";
#endif

namespace rd {

static sock_t S(intptr_t fd) { return static_cast<sock_t>(fd); }

bool netInit() {
#ifdef _WIN32
  WSADATA wsa;
  return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
#else
  return true;
#endif
}

std::string ipText(uint32_t ip) {
  in_addr a{};
  a.s_addr = htonl(ip);
  char buf[INET_ADDRSTRLEN] = {};
  return inet_ntop(AF_INET, &a, buf, sizeof buf) ? buf : "";
}

std::vector<LocalNet> localNets() {
  std::vector<LocalNet> out;
#ifdef _WIN32
  sock_t s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s == static_cast<sock_t>(-1)) return out;
  INTERFACE_INFO list[64];
  DWORD bytes = 0;
  if (WSAIoctl(s, SIO_GET_INTERFACE_LIST, nullptr, 0, list, sizeof list, &bytes, nullptr, nullptr) == 0) {
    for (DWORD i = 0; i < bytes / sizeof list[0]; ++i) {
      if (!(list[i].iiFlags & IFF_UP)) continue;
      out.push_back({ntohl(list[i].iiAddress.AddressIn.sin_addr.s_addr),
                     ntohl(list[i].iiNetmask.AddressIn.sin_addr.s_addr),
                     (list[i].iiFlags & IFF_BROADCAST) && !(list[i].iiFlags & IFF_LOOPBACK)});
    }
  }
  closeSock(s);
#else
  ifaddrs* all = nullptr;
  if (getifaddrs(&all) != 0) return out;
  for (ifaddrs* i = all; i; i = i->ifa_next) {
    if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !i->ifa_netmask || !(i->ifa_flags & IFF_UP))
      continue;
    out.push_back({ntohl(reinterpret_cast<sockaddr_in*>(i->ifa_addr)->sin_addr.s_addr),
                   ntohl(reinterpret_cast<sockaddr_in*>(i->ifa_netmask)->sin_addr.s_addr),
                   (i->ifa_flags & IFF_BROADCAST) && !(i->ifa_flags & IFF_LOOPBACK)});
  }
  freeifaddrs(all);
#endif
  return out;
}

std::string hostName() {
#ifdef _WIN32
  wchar_t wide[256];
  DWORD n = 256;
  if (!GetComputerNameExW(ComputerNameDnsHostname, wide, &n)) return {};
  char name[1024];
  const int len = WideCharToMultiByte(CP_UTF8, 0, wide, static_cast<int>(n), name, sizeof name, nullptr, nullptr);
  return std::string(name, len > 0 ? static_cast<size_t>(len) : 0);
#else
  char buf[256] = {};
  if (gethostname(buf, sizeof buf - 1) != 0) return {};
  const std::string name = buf;
  return name.substr(0, name.find('.'));  // "Some-Mac.local" -> "Some-Mac"
#endif
}

std::string localIPv4() {
  sock_t s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s == static_cast<sock_t>(-1)) return {};
  sockaddr_in dst{};
  dst.sin_family = AF_INET;
  dst.sin_port = htons(53);
  inet_pton(AF_INET, "192.0.2.1", &dst.sin_addr);  // TEST-NET-1: never actually contacted
  std::string out;
  if (::connect(s, reinterpret_cast<sockaddr*>(&dst), sizeof dst) == 0) {
    sockaddr_in me{};
    socklen_t len = sizeof me;
    char buf[INET_ADDRSTRLEN] = {};
    if (getsockname(s, reinterpret_cast<sockaddr*>(&me), &len) == 0 &&
        inet_ntop(AF_INET, &me.sin_addr, buf, sizeof buf))
      out = buf;
  }
  closeSock(s);
  return out == "0.0.0.0" ? std::string() : out;
}

bool Socket::waitReadable(int ms) {
  if (fd_ == -1) return false;
  fd_set set;
  FD_ZERO(&set);
  FD_SET(S(fd_), &set);
  timeval tv{ms / 1000, (ms % 1000) * 1000};
  return ::select(static_cast<int>(S(fd_)) + 1, &set, nullptr, nullptr, &tv) > 0;
}

Socket& Socket::operator=(Socket&& o) noexcept {
  if (this != &o) {
    close();
    fd_ = o.fd_;
    o.fd_ = -1;
  }
  return *this;
}

void Socket::close() {
  if (fd_ != -1) {
    closeSock(S(fd_));
    fd_ = -1;
  }
}

void Socket::shutdown() {
  if (fd_ != -1) ::shutdown(S(fd_), kShutBoth);
}

void Socket::setNoDelay() {
  int one = 1;
  setsockopt(S(fd_), IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
#if defined(__APPLE__)
  setsockopt(S(fd_), SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
}

Socket Socket::listenOn(uint16_t port, std::string& err) {
  sock_t s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == static_cast<sock_t>(-1)) { err = "socket() failed"; return {}; }
  int one = 1;
#ifdef _WIN32
  setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&one), sizeof one);
#else
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#endif
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  addr.sin_port = htons(port);
  if (::bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0) {
    closeSock(s);
    err = "bind() failed (port in use?)";
    return {};
  }
  if (::listen(s, 4) != 0) {
    closeSock(s);
    err = "listen() failed";
    return {};
  }
  return Socket(static_cast<intptr_t>(s));
}

Socket Socket::accept(std::string* peer) {
  sockaddr_in addr{};
  socklen_t len = sizeof addr;
  sock_t c = ::accept(S(fd_), reinterpret_cast<sockaddr*>(&addr), &len);
  if (c == static_cast<sock_t>(-1)) return {};
  if (peer) {
    char buf[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &addr.sin_addr, buf, sizeof buf);
    *peer = std::string(buf) + ":" + std::to_string(ntohs(addr.sin_port));
  }
  Socket out(static_cast<intptr_t>(c));
  out.setNoDelay();
  return out;
}

Socket Socket::openUdp(uint16_t port, std::string& err) {
  sock_t s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s == static_cast<sock_t>(-1)) { err = "socket() failed"; return {}; }
  const int one = 1;
  auto enable = [&](int option) {
    setsockopt(s, SOL_SOCKET, option, reinterpret_cast<const char*>(&one), sizeof one);
  };
  enable(SO_BROADCAST);
  if (port != 0) enable(SO_REUSEADDR);
#ifdef SO_REUSEPORT  // what macOS and Linux want for the same
  if (port != 0) enable(SO_REUSEPORT);
#endif
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  addr.sin_port = htons(port);
  if (::bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0) {
    closeSock(s);
    err = "UDP port " + std::to_string(port) + " is in use";
    return {};
  }
  return Socket(static_cast<intptr_t>(s));
}

Socket::Sent Socket::sendTo(const void* data, size_t n, const Endpoint& to) {
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(to.ip);
  addr.sin_port = htons(to.port);
  const auto sent = ::sendto(S(fd_), static_cast<const char*>(data), static_cast<int>(n), 0,
                             reinterpret_cast<sockaddr*>(&addr), sizeof addr);
  if (sent == static_cast<int>(n)) return Sent::Ok;
  return maybeBlocked() ? Sent::Blocked : Sent::Failed;
}

int Socket::recvFrom(void* data, size_t n, Endpoint& from) {
  sockaddr_in addr{};
  socklen_t len = sizeof addr;
  const auto got = ::recvfrom(S(fd_), static_cast<char*>(data), static_cast<int>(n), 0,
                              reinterpret_cast<sockaddr*>(&addr), &len);
  if (got < 0) return -1;
  from = {ntohl(addr.sin_addr.s_addr), ntohs(addr.sin_port)};
  return static_cast<int>(got);
}

static Socket tryConnect(const std::string& host, uint16_t port, std::string& err, bool& blocked) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* res = nullptr;
  if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0) {
    err = "cannot resolve " + host;
    blocked = maybeBlocked(host);
    return {};
  }
  int tried = 0, refused = 0;
  for (addrinfo* ai = res; ai; ai = ai->ai_next) {
    sock_t s = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (s == static_cast<sock_t>(-1)) continue;
    if (::connect(s, ai->ai_addr, static_cast<int>(ai->ai_addrlen)) == 0) {
      freeaddrinfo(res);
      Socket out(static_cast<intptr_t>(s));
      out.setNoDelay();
      return out;
    }
    ++tried;
    if (maybeBlocked()) ++refused;
    closeSock(s);
  }
  freeaddrinfo(res);
  blocked = tried > 0 && refused == tried;  // one other answer, and the network isn't blocked
  err = "cannot connect to " + host + ":" + std::to_string(port);
  return {};
}

Socket Socket::connectTo(const std::string& host, uint16_t port, std::string& err) {
  using namespace std::chrono;
  const auto giveUp = steady_clock::now() + seconds(15);
  for (;;) {
    bool blocked = false;
    Socket s = tryConnect(host, port, err, blocked);
    if (s.valid() || !blocked) return s;
    if (steady_clock::now() >= giveUp) {
      err += kBlockedHint;
      return {};
    }
    std::this_thread::sleep_for(milliseconds(500));  // the user may be about to allow it
  }
}

bool Socket::sendAll(const void* data, size_t n) {
  const char* p = static_cast<const char*>(data);
  while (n > 0) {
    int chunk = static_cast<int>(n > (1u << 30) ? (1u << 30) : n);
    int sent = ::send(S(fd_), p, chunk, kSendFlags);
    if (sent <= 0) return false;
    p += sent;
    n -= static_cast<size_t>(sent);
  }
  return true;
}

bool Socket::recvAll(void* data, size_t n) {
  char* p = static_cast<char*>(data);
  while (n > 0) {
    int chunk = static_cast<int>(n > (1u << 30) ? (1u << 30) : n);
    int got = ::recv(S(fd_), p, chunk, 0);
    if (got <= 0) return false;
    p += got;
    n -= static_cast<size_t>(got);
  }
  return true;
}

bool Socket::sendMessage(Msg type, const void* payload, size_t n) {
  if (n > kMaxPayload) return false;
  uint32_t hdr[2] = {static_cast<uint32_t>(type), static_cast<uint32_t>(n)};
  std::lock_guard<std::mutex> lock(sendMu_);
  return sendAll(hdr, sizeof hdr) && (n == 0 || sendAll(payload, n));
}

bool Socket::recvMessage(Msg& type, std::vector<uint8_t>& payload) {
  uint32_t hdr[2];
  if (!recvAll(hdr, sizeof hdr)) return false;
  if (hdr[1] > kMaxPayload) return false;
  type = static_cast<Msg>(hdr[0]);
  payload.resize(hdr[1]);
  return hdr[1] == 0 || recvAll(payload.data(), hdr[1]);
}

}  // namespace rd
