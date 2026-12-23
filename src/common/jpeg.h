// JPEG encode/decode via libjpeg-turbo. A stand-in codec for the first prototype;
// to be replaced by H.264/VP8 (hardware encoders) once the pipeline works.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace rd {

class JpegEncoder {
 public:
  explicit JpegEncoder(int quality = 70);
  ~JpegEncoder();
  JpegEncoder(const JpegEncoder&) = delete;
  JpegEncoder& operator=(const JpegEncoder&) = delete;

  // Input is 32-bit BGRA. On success, data()/size() hold the JPEG.
  bool encode(const uint8_t* bgra, int width, int height, int pitch);
  const uint8_t* data() const { return buf_; }
  size_t size() const { return size_; }

 private:
  void* tj_ = nullptr;
  unsigned char* buf_ = nullptr;
  size_t size_ = 0;
};

class JpegDecoder {
 public:
  JpegDecoder();
  ~JpegDecoder();
  JpegDecoder(const JpegDecoder&) = delete;
  JpegDecoder& operator=(const JpegDecoder&) = delete;

  // Output is 32-bit BGRA, tightly packed (pitch = width * 4).
  bool decode(const uint8_t* jpeg, size_t n, std::vector<uint8_t>& bgra, int& width, int& height);

 private:
  void* tj_ = nullptr;
};

}  // namespace rd
