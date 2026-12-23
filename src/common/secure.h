// Password-authenticated encrypted channel.
//
// Handshake: SPAKE2 (RFC 9382 construction) over ristretto255 with libsodium.
// Both sides prove they know the password without sending it, and an attacker
// gets one password guess per connection attempt: recorded traffic cannot be
// brute-forced offline, even when the password is a short code.
//
//   viewer -> host   Hello        u32 magic, u32 version              (clear)
//   host   -> viewer Challenge    salt[16], S[32]                     (clear)
//   viewer -> host   Response     T[32], confirmViewer[32], hdr[24]   (clear)
//   host   -> viewer Confirm      confirmHost[32], hdr[24]            (clear)
//   ... every later message is encrypted with XChaCha20-Poly1305
//       (crypto_secretstream), one key per direction.
//
// Record format after the handshake: [u32 length][ciphertext of (u32 type, payload)].
#pragma once
#include <sodium.h>

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "common/net.h"
#include "common/protocol.h"

namespace rd {

bool cryptoInit();  // sodium_init(); call once at startup

constexpr size_t kSaltBytes = 16;

// The password-derived secret: Argon2id(password, salt) reduced to a scalar.
struct PasswordSecret {
  uint8_t salt[kSaltBytes];
  uint8_t w[32];
};
bool derivePasswordSecret(const std::string& password, const uint8_t salt[kSaltBytes],
                          PasswordSecret& out);

class SecureChannel {
 public:
  enum class Auth { Ok, BadPassword, VersionMismatch, ProtocolError };

  explicit SecureChannel(Socket& s) : s_(s) {}

  // Host side. `secret` is derived once at startup with a random salt.
  Auth acceptHost(const PasswordSecret& secret);
  // Viewer side.
  Auth connectViewer(const std::string& password);

  // Encrypted messages. sendMessage may be called from several threads;
  // recvMessage from one thread only.
  bool sendMessage(Msg type, const void* payload, size_t n);
  bool sendMessage(Msg type, const std::vector<uint8_t>& p) { return sendMessage(type, p.data(), p.size()); }
  bool recvMessage(Msg& type, std::vector<uint8_t>& payload);

 private:
  Socket& s_;
  crypto_secretstream_xchacha20poly1305_state tx_{}, rx_{};
  std::mutex txMu_;
  std::vector<uint8_t> txPlain_, txCipher_, rxCipher_, rxPlain_;
};

}  // namespace rd
