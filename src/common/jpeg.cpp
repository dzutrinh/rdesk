#include "common/jpeg.h"

#include <turbojpeg.h>

namespace rd {

JpegEncoder::JpegEncoder(int quality) {
  tj_ = tj3Init(TJINIT_COMPRESS);
  if (tj_) {
    tj3Set(tj_, TJPARAM_QUALITY, quality);
    tj3Set(tj_, TJPARAM_SUBSAMP, TJSAMP_420);
    tj3Set(tj_, TJPARAM_FASTDCT, 1);
  }
}

JpegEncoder::~JpegEncoder() {
  if (buf_) tj3Free(buf_);
  if (tj_) tj3Destroy(tj_);
}

bool JpegEncoder::encode(const uint8_t* bgra, int width, int height, int pitch) {
  if (!tj_) return false;
  // buf_ is reused between calls; turbojpeg grows it when needed.
  size_t cap = size_;
  if (tj3Compress8(tj_, bgra, width, pitch, height, TJPF_BGRA, &buf_, &cap) != 0) return false;
  size_ = cap;
  return true;
}

JpegDecoder::JpegDecoder() { tj_ = tj3Init(TJINIT_DECOMPRESS); }

JpegDecoder::~JpegDecoder() {
  if (tj_) tj3Destroy(tj_);
}

bool JpegDecoder::decode(const uint8_t* jpeg, size_t n, std::vector<uint8_t>& bgra, int& width,
                         int& height) {
  if (!tj_ || tj3DecompressHeader(tj_, jpeg, n) != 0) return false;
  width = tj3Get(tj_, TJPARAM_JPEGWIDTH);
  height = tj3Get(tj_, TJPARAM_JPEGHEIGHT);
  if (width <= 0 || height <= 0) return false;
  bgra.resize(static_cast<size_t>(width) * height * 4);
  return tj3Decompress8(tj_, jpeg, n, bgra.data(), width * 4, TJPF_BGRA) == 0;
}

}  // namespace rd
