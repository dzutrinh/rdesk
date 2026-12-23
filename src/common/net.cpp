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

#include <cstring>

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

Socket Socket::connectTo(const std::string& host, uint16_t port, std::string& err) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* res = nullptr;
  if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0) {
    err = "cannot resolve " + host;
    return {};
  }
  for (addrinfo* ai = res; ai; ai = ai->ai_next) {
    sock_t s = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (s == static_cast<sock_t>(-1)) continue;
    if (::connect(s, ai->ai_addr, static_cast<int>(ai->ai_addrlen)) == 0) {
      freeaddrinfo(res);
      Socket out(static_cast<intptr_t>(s));
      out.setNoDelay();
      return out;
    }
    closeSock(s);
  }
  freeaddrinfo(res);
  err = "cannot connect to " + host + ":" + std::to_string(port);
  return {};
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
