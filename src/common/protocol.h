// Wire protocol shared by host and viewer.
//
// Handshake messages (Hello..Confirm, Reject) are sent in the clear as
// [u32 type][u32 payload length][payload], little-endian. Everything after the
// handshake goes through SecureChannel (common/secure.h), encrypted.
#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace rd {

constexpr uint16_t kDefaultPort     = 47800;
constexpr uint32_t kMagic           = 0x4B534452;  // "RDSK"
constexpr uint32_t kProtocolVersion = 6;  // 2: SPAKE2 + encryption, 3: H.264, 4: files, 5: cursor,
                                          // 6: files on the clipboard
constexpr uint32_t kMaxPayload      = 64u << 20;   // 64 MiB sanity limit

enum class Msg : uint32_t {
  // Handshake (clear text; see common/secure.h)
  Hello       = 1,   // viewer->host: u32 magic, u32 version
  Reject      = 3,   // host->viewer: reason text
  Challenge   = 4,   // host->viewer: salt, SPAKE2 S
  Response    = 5,   // viewer->host: SPAKE2 T, confirmation, stream header
  Confirm     = 6,   // host->viewer: confirmation, stream header

  // Encrypted
  Welcome     = 2,   // host->viewer: u32 width, u32 height, u32 Codec, u32 features (kFeature*)

  Frame       = 10,  // host->viewer: u32 width, u32 height, JPEG bytes
  Video       = 11,  // host->viewer: u32 width, u32 height, u8 flags (1 = IDR),
                     //               H.264 Annex-B bytes (SPS/PPS precede each IDR)

  MouseMove   = 20,  // viewer->host: u16 x, u16 y (normalized 0..65535)
  MouseButton = 21,  // viewer->host: u8 button (1=L 2=M 3=R 4=X1 5=X2), u8 down
  MouseWheel  = 22,  // viewer->host: i16 dx, i16 dy (120 = one notch)
  Key         = 23,  // viewer->host: u16 USB HID usage, u8 down
  KeyframeRequest = 24,  // viewer->host: empty; viewer lost sync, send an IDR

  Clipboard   = 30,  // both ways: u32 ClipFormat, data. Text is UTF-8 with
                     // "\n" line endings; each side converts to its OS form.
  ClipFiles   = 31,  // both ways: files were copied on this side. u32 listId, u32 count,
                     // count x {u8 flags (1 = folder), u64 size, u16 n, n bytes path}.
                     // Paths are relative, UTF-8, "/"-separated; a folder precedes
                     // its contents. Replaces the previous list.

  // File transfer, viewer -> host (files dropped on the viewer window).
  FileBegin   = 40,  // viewer->host: u32 id, u64 size, UTF-8 file name (no path)
  FileData    = 41,  // viewer->host: u32 id, up to kFileChunk bytes, in order
  FileEnd     = 42,  // viewer->host: u32 id
  FileAck     = 43,  // host->viewer: u32 id, u64 bytes written so far
  FileResult  = 44,  // host->viewer: u32 id, u8 FileStatus, UTF-8 message

  // Pulling a file of the peer's ClipFiles list, when it is pasted (both ways).
  PullCancel  = 45,  // puller->owner: u32 pullId
  PullOpen    = 46,  // puller->owner: u32 pullId, u32 listId, u32 index
  PullData    = 47,  // owner->puller: u32 pullId, up to kFileChunk bytes, in order
  PullEnd     = 48,  // owner->puller: u32 pullId, u8 FileStatus (Saved = complete), message
  PullAck     = 49,  // puller->owner: u32 pullId, u64 bytes consumed (flow control)

  // Remote mouse pointer (the video doesn't include it).
  CursorPos   = 50,  // host->viewer: u16 x, u16 y (hotspot, normalized 0..65535), u8 visible
  CursorShape = 51,  // host->viewer: u16 width, u16 height, u16 hotX, u16 hotY,
                     //               width*height BGRA pixels, straight alpha
};

constexpr int kMaxCursorSize = 256;  // pixels, each side

// Finding hosts on the local network (common/discovery.h): UDP datagrams over IPv4, in the clear.
//   Question, broadcast to port kDefaultPort: u32 kMagic, u8 FindMsg, u64 nonce, zeros up to
//             kFindQuestionSize. No answer is longer, so nobody can use a host to multiply traffic.
//   Answer,   to the asker only: u32 kMagic, u8 FindMsg, u64 nonce, u64 host id (random, new each
//             start), u32 kProtocolVersion, u16 TCP port, u8 HostOs, u8 busy, u8 n, n bytes name
//             (UTF-8). Later versions may add fields at the end.
enum class FindMsg : uint8_t { Question = 1, Answer = 2 };
enum class HostOs : uint8_t { Other = 0, Windows = 1, Mac = 2 };
constexpr size_t kFindQuestionSize = 128;
constexpr size_t kMaxHostName = 64;  // bytes

constexpr uint32_t kFeatureClipFiles = 1;  // Welcome: host allows files on the clipboard
constexpr uint32_t kFeatureCmdKey = 2;     // Welcome: the host is a Mac, its shortcuts use Cmd
constexpr uint32_t kMaxClipEntries = 20000;  // files + folders in one ClipFiles list

enum class FileStatus : uint8_t {
  Saved = 0,    // message: where it was saved
  Refused = 1,  // message: why (disabled, no space, ...)
  Failed = 2,   // message: what went wrong
};
constexpr size_t kFileChunk = 64u << 10;      // FileData payload size
constexpr uint64_t kFileWindow = 1u << 20;    // max bytes sent but not yet acked
constexpr uint64_t kFileAckEvery = 256u << 10;

enum class ClipFormat : uint32_t {
  Text = 1,
};
constexpr size_t kMaxClipboardBytes = 8u << 20;  // larger clipboards aren't synced

// "\r\n" and lone "\r" -> "\n" (wire form of clipboard text).
inline std::string toLf(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '\r') {
      out += '\n';
      if (i + 1 < s.size() && s[i + 1] == '\n') ++i;
    } else {
      out += s[i];
    }
  }
  return out;
}

enum class Codec : uint32_t {
  Jpeg = 0,  // Msg::Frame
  H264 = 1,  // Msg::Video
};

// Minimal little-endian serializer. (Both target platforms are little-endian.)
class Writer {
 public:
  template <class T> Writer& put(T v) {
    size_t n = buf_.size();
    buf_.resize(n + sizeof(T));
    std::memcpy(buf_.data() + n, &v, sizeof(T));
    return *this;
  }
  Writer& bytes(const void* p, size_t n) {
    const auto* b = static_cast<const uint8_t*>(p);
    buf_.insert(buf_.end(), b, b + n);
    return *this;
  }
  const std::vector<uint8_t>& data() const { return buf_; }

 private:
  std::vector<uint8_t> buf_;
};

class Reader {
 public:
  Reader(const uint8_t* p, size_t n) : p_(p), n_(n) {}
  explicit Reader(const std::vector<uint8_t>& v) : Reader(v.data(), v.size()) {}

  template <class T> bool get(T& v) {
    if (n_ - pos_ < sizeof(T)) return false;
    std::memcpy(&v, p_ + pos_, sizeof(T));
    pos_ += sizeof(T);
    return true;
  }
  const uint8_t* rest() const { return p_ + pos_; }
  size_t remaining() const { return n_ - pos_; }
  bool skip(size_t n) {
    if (n_ - pos_ < n) return false;
    pos_ += n;
    return true;
  }

 private:
  const uint8_t* p_;
  size_t n_;
  size_t pos_ = 0;
};

}  // namespace rd
