// Finding hosts on the local network, so that nobody has to type an address.
//
// The viewer broadcasts a question and every host that is sharing answers (messages: protocol.h).
// Anyone on the network can read the answers, and fake them. They only fill a list: the password
// still decides who gets in, and a fake host doesn't learn it from a login (secure.h).
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common/net.h"
#include "common/protocol.h"

namespace rd {

struct FoundHost {
  uint64_t id = 0;       // random, new each time the host starts; the same on all its networks
  std::string name;      // cleaned: safe to show
  std::string ip;        // where the answer came from
  uint16_t port = 0;     // TCP
  uint32_t version = 0;  // its kProtocolVersion
  HostOs os = HostOs::Other;
  bool busy = false;     // a viewer is connected: another one would have to wait

  std::string address() const;  // "192.168.1.20", plus ":port" if it isn't the default one
};

std::vector<uint8_t> makeAnswer(uint64_t nonce, const FoundHost& self);
bool parseAnswer(const uint8_t* data, size_t n, uint64_t nonce, FoundHost& out);  // all but `ip`

// Host side: answers questions from this computer's networks, on its own thread.
class HostAnnouncer {
 public:
  ~HostAnnouncer() { stop(); }
  // `busy` is asked for every answer. Fails if the UDP port is taken; sharing works without.
  bool start(uint16_t tcpPort, std::function<bool()> busy, std::string& err);
  void stop();
  uint64_t id() const { return self_.id; }
  const std::string& name() const { return self_.name; }

 private:
  void loop();

  FoundHost self_;
  std::function<bool()> busy_;
  Socket sock_;
  std::thread thread_;
  std::atomic<bool> running_{false};
};

// Viewer side: keeps asking, on its own thread, while somebody looks at the list.
class HostFinder {
 public:
  enum class State {
    Searching,
    NoNetwork,
    Blocked,  // macOS keeps this app off the local network, until the user allows it
  };

  HostFinder();
  ~HostFinder();
  void setActive(bool on);              // off at first
  std::vector<FoundHost> hosts() const;  // sorted by name; those that stopped answering are gone
  State state() const;

 private:
  struct Entry {
    FoundHost host;
    int missed = 0;  // questions since the last answer
  };
  void loop();
  State ask(Socket& sock);
  void listen(Socket& sock, int ms);
  void add(const FoundHost& h);

  uint64_t nonce_ = 0;
  mutable std::mutex mu_;
  std::condition_variable cv_;
  std::vector<Entry> found_;
  State state_ = State::Searching;
  std::atomic<bool> active_{false}, quit_{false};
  std::thread thread_;
};

}  // namespace rd
