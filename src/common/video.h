// H.264 encode/decode through FFmpeg (libavcodec + libswscale).
//
// The encoder picks the first H.264 encoder that opens on this machine:
//   Windows: h264_nvenc, h264_qsv, h264_amf, h264_mf, libx264
//   macOS:   h264_videotoolbox, libx264
// all tuned for low latency (no B-frames, no lookahead, CBR, IDR on demand).
// The decoder is FFmpeg's software H.264 decoder, which works on both platforms.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct AVCodecContext;
struct AVFrame;
struct AVPacket;
struct SwsContext;

namespace rd {

struct EncoderConfig {
  int width = 0;
  int height = 0;
  int fps = 30;
  int bitrateKbps = 0;   // 0 = choose from resolution and fps
  std::string encoder;   // force one FFmpeg encoder by name; empty = auto
};

class H264Encoder {
 public:
  H264Encoder() = default;
  ~H264Encoder();
  H264Encoder(const H264Encoder&) = delete;
  H264Encoder& operator=(const H264Encoder&) = delete;

  bool open(const EncoderConfig& cfg, std::string& err);
  void close();
  bool isOpen() const { return ctx_ != nullptr; }
  const std::string& name() const { return name_; }
  int width() const { return width_; }    // encoded size (even); input may be 1px larger
  int height() const { return height_; }
  int bitrateKbps() const { return bitrateKbps_; }

  // Encodes one BGRA frame of the configured size. `out` receives the Annex-B
  // bitstream (SPS/PPS included before every IDR); it can be empty if the
  // encoder is still buffering. `isKey` is set when out holds an IDR frame.
  bool encode(const uint8_t* bgra, int pitch, bool forceKey, std::vector<uint8_t>& out, bool& isKey);

 private:
  bool tryOpen(const char* encoderName, const EncoderConfig& cfg);

  AVCodecContext* ctx_ = nullptr;
  AVFrame* frame_ = nullptr;
  AVPacket* pkt_ = nullptr;
  SwsContext* sws_ = nullptr;
  std::string name_;
  int width_ = 0, height_ = 0, bitrateKbps_ = 0;
  int64_t pts_ = 0;
};

// A decoded picture in planar YUV 4:2:0, BT.709 limited range.
struct YuvFrame {
  int width = 0, height = 0;
  int pitchY = 0, pitchUV = 0;
  std::vector<uint8_t> y, u, v;
};

// Converts a YuvFrame to tightly packed BGRA (for snapshots and tests).
bool yuvToBgra(const YuvFrame& in, std::vector<uint8_t>& bgra);

class H264Decoder {
 public:
  H264Decoder() = default;
  ~H264Decoder();
  H264Decoder(const H264Decoder&) = delete;
  H264Decoder& operator=(const H264Decoder&) = delete;

  bool open(std::string& err);
  // Returns 1 if a new picture was written to `out`, 0 if the decoder needs
  // more data, -1 on a decoding error (ask the host for a keyframe).
  int decode(const uint8_t* data, size_t n, YuvFrame& out);

 private:
  AVCodecContext* ctx_ = nullptr;
  AVFrame* frame_ = nullptr;
  AVFrame* conv_ = nullptr;  // used when the stream isn't yuv420p
  AVPacket* pkt_ = nullptr;
  SwsContext* sws_ = nullptr;
};

}  // namespace rd
