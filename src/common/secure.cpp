#include "common/secure.h"

#include <cstring>

namespace rd {
namespace {

constexpr size_t kPt = crypto_core_ristretto255_BYTES;          // 32
constexpr size_t kSc = crypto_core_ristretto255_SCALARBYTES;    // 32
constexpr size_t kMac = crypto_auth_hmacsha512256_BYTES;        // 32
constexpr size_t kHdr = crypto_secretstream_xchacha20poly1305_HEADERBYTES;  // 24
constexpr size_t kAbytes = crypto_secretstream_xchacha20poly1305_ABYTES;

// SPAKE2 blinding points M and N: hashes of fixed strings, so nobody knows
// their discrete logs.
struct Points {
  uint8_t M[kPt], N[kPt];
  Points() {
    uint8_t h[crypto_hash_sha512_BYTES];
    const char m[] = "rdesk SPAKE2 point M";
    const char n[] = "rdesk SPAKE2 point N";
    crypto_hash_sha512(h, reinterpret_cast<const uint8_t*>(m), sizeof m - 1);
    crypto_core_ristretto255_from_hash(M, h);
    crypto_hash_sha512(h, reinterpret_cast<const uint8_t*>(n), sizeof n - 1);
    crypto_core_ristretto255_from_hash(N, h);
  }
};
const Points& points() {
  static const Points p;
  return p;
}

// Keys derived from the shared SPAKE2 result.
struct SessionKeys {
  uint8_t transcript[crypto_hash_sha512_BYTES];
  uint8_t confirmViewer[kMac], confirmHost[kMac];
  uint8_t viewerToHost[crypto_secretstream_xchacha20poly1305_KEYBYTES];
  uint8_t hostToViewer[crypto_secretstream_xchacha20poly1305_KEYBYTES];
  ~SessionKeys() { sodium_memzero(this, sizeof *this); }
};

void absorb(crypto_hash_sha512_state& st, const void* p, size_t n) {
  uint8_t len[8];
  for (int i = 0; i < 8; ++i) len[i] = static_cast<uint8_t>(static_cast<uint64_t>(n) >> (8 * i));
  crypto_hash_sha512_update(&st, len, sizeof len);
  crypto_hash_sha512_update(&st, static_cast<const uint8_t*>(p), n);
}

void subkey(uint8_t* out, size_t outLen, const uint8_t key[32], const char* label) {
  crypto_generichash(out, outLen, reinterpret_cast<const uint8_t*>(label), std::strlen(label), key, 32);
}

void deriveKeys(const PasswordSecret& sec, const uint8_t T[kPt], const uint8_t S[kPt],
                const uint8_t K[kPt], SessionKeys& k) {
  crypto_hash_sha512_state st;
  crypto_hash_sha512_init(&st);
  absorb(st, "rdesk-spake2-v2", 15);
  absorb(st, "viewer", 6);
  absorb(st, "host", 4);
  absorb(st, sec.salt, kSaltBytes);
  absorb(st, T, kPt);
  absorb(st, S, kPt);
  absorb(st, K, kPt);
  absorb(st, sec.w, kSc);
  crypto_hash_sha512_final(&st, k.transcript);

  const uint8_t* ke = k.transcript;       // encryption half
  const uint8_t* ka = k.transcript + 32;  // confirmation half
  uint8_t kcV[32], kcH[32];
  subkey(kcV, sizeof kcV, ka, "confirm viewer");
  subkey(kcH, sizeof kcH, ka, "confirm host");
  crypto_auth_hmacsha512256(k.confirmViewer, k.transcript, sizeof k.transcript, kcV);
  crypto_auth_hmacsha512256(k.confirmHost, k.transcript, sizeof k.transcript, kcH);
  subkey(k.viewerToHost, sizeof k.viewerToHost, ke, "viewer to host");
  subkey(k.hostToViewer, sizeof k.hostToViewer, ke, "host to viewer");
  sodium_memzero(kcV, sizeof kcV);
  sodium_memzero(kcH, sizeof kcH);
}

// K = s * (P - w*Q); rejects invalid points and an identity result.
bool unblind(const uint8_t s[kSc], const uint8_t P[kPt], const uint8_t w[kSc],
             const uint8_t Q[kPt], uint8_t K[kPt]) {
  if (!crypto_core_ristretto255_is_valid_point(P)) return false;
  uint8_t wQ[kPt], diff[kPt];
  if (crypto_scalarmult_ristretto255(wQ, w, Q) != 0) return false;
  crypto_core_ristretto255_sub(diff, P, wQ);
  return crypto_scalarmult_ristretto255(K, s, diff) == 0;  // fails on identity
}

// out = s*G + w*Q
bool blind(const uint8_t s[kSc], const uint8_t w[kSc], const uint8_t Q[kPt], uint8_t out[kPt]) {
  uint8_t sG[kPt], wQ[kPt];
  if (crypto_scalarmult_ristretto255_base(sG, s) != 0) return false;
  if (crypto_scalarmult_ristretto255(wQ, w, Q) != 0) return false;
  crypto_core_ristretto255_add(out, sG, wQ);
  return true;
}

bool readExact(const std::vector<uint8_t>& p, size_t n) { return p.size() == n; }

}  // namespace

bool cryptoInit() { return sodium_init() >= 0; }

bool derivePasswordSecret(const std::string& password, const uint8_t salt[kSaltBytes],
                          PasswordSecret& out) {
  static_assert(kSaltBytes == crypto_pwhash_SALTBYTES);
  uint8_t wide[64];
  if (crypto_pwhash(wide, sizeof wide, password.data(), password.size(), salt,
                    crypto_pwhash_OPSLIMIT_INTERACTIVE, crypto_pwhash_MEMLIMIT_INTERACTIVE,
                    crypto_pwhash_ALG_ARGON2ID13) != 0)
    return false;
  std::memcpy(out.salt, salt, kSaltBytes);
  crypto_core_ristretto255_scalar_reduce(out.w, wide);
  sodium_memzero(wide, sizeof wide);
  return true;
}

SecureChannel::Auth SecureChannel::acceptHost(const PasswordSecret& sec) {
  Msg type;
  std::vector<uint8_t> p;

  // 1. Hello
  if (!s_.recvMessage(type, p) || type != Msg::Hello) return Auth::ProtocolError;
  Reader r(p);
  uint32_t magic = 0, version = 0;
  if (!r.get(magic) || !r.get(version) || magic != kMagic) return Auth::ProtocolError;
  if (version != kProtocolVersion) {
    const char reason[] = "protocol version mismatch";
    s_.sendMessage(Msg::Reject, reason, sizeof reason - 1);
    return Auth::VersionMismatch;
  }

  // 2. Challenge: salt, S = y*G + w*N
  uint8_t y[kSc], S[kPt];
  crypto_core_ristretto255_scalar_random(y);
  if (!blind(y, sec.w, points().N, S)) return Auth::ProtocolError;
  Writer ch;
  ch.bytes(sec.salt, kSaltBytes).bytes(S, kPt);
  if (!s_.sendMessage(Msg::Challenge, ch.data())) return Auth::ProtocolError;

  // 3. Response: T, viewer confirmation, viewer->host stream header
  if (!s_.recvMessage(type, p) || type != Msg::Response || !readExact(p, kPt + kMac + kHdr))
    return Auth::ProtocolError;
  const uint8_t* T = p.data();
  const uint8_t* macV = T + kPt;
  const uint8_t* hdrV = macV + kMac;

  uint8_t K[kPt];
  SessionKeys keys;
  bool ok = unblind(y, T, sec.w, points().M, K);
  sodium_memzero(y, sizeof y);
  if (ok) {
    deriveKeys(sec, T, S, K, keys);
    ok = crypto_verify_32(macV, keys.confirmViewer) == 0;
  }
  sodium_memzero(K, sizeof K);
  if (!ok) {
    const char reason[] = "wrong password";
    s_.sendMessage(Msg::Reject, reason, sizeof reason - 1);
    return Auth::BadPassword;
  }
  if (crypto_secretstream_xchacha20poly1305_init_pull(&rx_, hdrV, keys.viewerToHost) != 0)
    return Auth::ProtocolError;

  // 4. Confirm: host confirmation, host->viewer stream header
  uint8_t hdrH[kHdr];
  crypto_secretstream_xchacha20poly1305_init_push(&tx_, hdrH, keys.hostToViewer);
  Writer cf;
  cf.bytes(keys.confirmHost, kMac).bytes(hdrH, kHdr);
  if (!s_.sendMessage(Msg::Confirm, cf.data())) return Auth::ProtocolError;
  return Auth::Ok;
}

SecureChannel::Auth SecureChannel::connectViewer(const std::string& password) {
  Writer hello;
  hello.put(kMagic).put(kProtocolVersion);
  if (!s_.sendMessage(Msg::Hello, hello.data())) return Auth::ProtocolError;

  Msg type;
  std::vector<uint8_t> p;
  if (!s_.recvMessage(type, p)) return Auth::ProtocolError;
  if (type == Msg::Reject) return Auth::VersionMismatch;
  if (type != Msg::Challenge || !readExact(p, kSaltBytes + kPt)) return Auth::ProtocolError;
  uint8_t S[kPt];
  std::memcpy(S, p.data() + kSaltBytes, kPt);

  PasswordSecret sec;
  if (!derivePasswordSecret(password, p.data(), sec)) return Auth::ProtocolError;

  // T = x*G + w*M ; K = x*(S - w*N)
  uint8_t x[kSc], T[kPt], K[kPt];
  crypto_core_ristretto255_scalar_random(x);
  bool ok = blind(x, sec.w, points().M, T) && unblind(x, S, sec.w, points().N, K);
  sodium_memzero(x, sizeof x);
  if (!ok) { sodium_memzero(&sec, sizeof sec); return Auth::ProtocolError; }

  SessionKeys keys;
  deriveKeys(sec, T, S, K, keys);
  sodium_memzero(K, sizeof K);
  sodium_memzero(&sec, sizeof sec);

  uint8_t hdrV[kHdr];
  crypto_secretstream_xchacha20poly1305_init_push(&tx_, hdrV, keys.viewerToHost);
  Writer resp;
  resp.bytes(T, kPt).bytes(keys.confirmViewer, kMac).bytes(hdrV, kHdr);
  if (!s_.sendMessage(Msg::Response, resp.data())) return Auth::ProtocolError;

  if (!s_.recvMessage(type, p)) return Auth::ProtocolError;
  if (type == Msg::Reject) return Auth::BadPassword;
  if (type != Msg::Confirm || !readExact(p, kMac + kHdr)) return Auth::ProtocolError;
  // A host that doesn't know the password can't produce this.
  if (crypto_verify_32(p.data(), keys.confirmHost) != 0) return Auth::BadPassword;
  if (crypto_secretstream_xchacha20poly1305_init_pull(&rx_, p.data() + kMac, keys.hostToViewer) != 0)
    return Auth::ProtocolError;
  return Auth::Ok;
}

bool SecureChannel::sendMessage(Msg type, const void* payload, size_t n) {
  if (n > kMaxPayload) return false;
  std::lock_guard<std::mutex> lock(txMu_);
  txPlain_.resize(4 + n);
  uint32_t t = static_cast<uint32_t>(type);
  std::memcpy(txPlain_.data(), &t, 4);
  if (n) std::memcpy(txPlain_.data() + 4, payload, n);

  txCipher_.resize(4 + txPlain_.size() + kAbytes);
  unsigned long long clen = 0;
  crypto_secretstream_xchacha20poly1305_push(&tx_, txCipher_.data() + 4, &clen, txPlain_.data(),
                                             txPlain_.size(), nullptr, 0,
                                             crypto_secretstream_xchacha20poly1305_TAG_MESSAGE);
  uint32_t len = static_cast<uint32_t>(clen);
  std::memcpy(txCipher_.data(), &len, 4);
  return s_.sendAll(txCipher_.data(), 4 + clen);
}

bool SecureChannel::recvMessage(Msg& type, std::vector<uint8_t>& payload) {
  uint32_t len = 0;
  if (!s_.recvAll(&len, 4)) return false;
  if (len < 4 + kAbytes || len > kMaxPayload + 4 + kAbytes) return false;
  rxCipher_.resize(len);
  if (!s_.recvAll(rxCipher_.data(), len)) return false;

  rxPlain_.resize(len - kAbytes);
  unsigned long long mlen = 0;
  unsigned char tag = 0;
  if (crypto_secretstream_xchacha20poly1305_pull(&rx_, rxPlain_.data(), &mlen, &tag,
                                                 rxCipher_.data(), len, nullptr, 0) != 0)
    return false;  // tampered, replayed, reordered or truncated
  if (mlen < 4 || tag != crypto_secretstream_xchacha20poly1305_TAG_MESSAGE) return false;

  uint32_t t;
  std::memcpy(&t, rxPlain_.data(), 4);
  type = static_cast<Msg>(t);
  payload.assign(rxPlain_.begin() + 4, rxPlain_.begin() + static_cast<ptrdiff_t>(mlen));
  return true;
}

}  // namespace rd
