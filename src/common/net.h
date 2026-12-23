// Thin, portable TCP socket wrapper (Winsock on Windows, BSD sockets elsewhere).
#pragma once
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "common/protocol.h"

namespace rd {

bool netInit();  // call once at startup (WSAStartup on Windows)

// An IPv4 address and port, in host byte order.
struct Endpoint {
  uint32_t ip = 0;
  uint16_t port = 0;
};
std::string ipText(uint32_t ip);  // "192.168.1.20"

// The IPv4 networks this computer is connected to, including loopback.
struct LocalNet {
  uint32_t ip = 0, mask = 0;  // host byte order
  bool canBroadcast = false;
};
std::vector<LocalNet> localNets();

std::string hostName();  // of this computer, without a domain; UTF-8

// This machine's LAN IPv4 address (the one used to reach the internet), or "".
// Sends nothing: it only asks the OS which interface a UDP route would use.
std::string localIPv4();

class Socket {
 public:
  Socket() = default;
  explicit Socket(intptr_t fd) : fd_(fd) {}
  ~Socket() { close(); }
  Socket(Socket&& o) noexcept : fd_(o.fd_) { o.fd_ = -1; }
  Socket& operator=(Socket&& o) noexcept;
  Socket(const Socket&) = delete;
  Socket& operator=(const Socket&) = delete;

  static Socket listenOn(uint16_t port, std::string& err);
  static Socket connectTo(const std::string& host, uint16_t port, std::string& err);
  Socket accept(std::string* peer = nullptr);

  // UDP over IPv4, able to broadcast. Port 0 = any free one. Several programs can open the same
  // port; each of them gets every broadcast.
  static Socket openUdp(uint16_t port, std::string& err);
  enum class Sent { Ok, Failed, Blocked };  // Blocked: macOS keeps this app off the local network
  Sent sendTo(const void* data, size_t n, const Endpoint& to);
  int recvFrom(void* data, size_t n, Endpoint& from);  // bytes in the datagram; -1 on failure

  bool valid() const { return fd_ != -1; }
  void close();
  void shutdown();  // unblocks a thread stuck in recv()
  void setNoDelay();
  // Waits up to `ms` for incoming data (or a pending accept). Returns false on timeout.
  bool waitReadable(int ms);

  bool sendAll(const void* data, size_t n);
  bool recvAll(void* data, size_t n);

  // Framed messages. sendMessage is safe to call from several threads.
  bool sendMessage(Msg type, const void* payload, size_t n);
  bool sendMessage(Msg type, const std::vector<uint8_t>& p) { return sendMessage(type, p.data(), p.size()); }
  bool recvMessage(Msg& type, std::vector<uint8_t>& payload);

 private:
  intptr_t fd_ = -1;
  std::mutex sendMu_;
};

}  // namespace rd
