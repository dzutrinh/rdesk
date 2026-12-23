#include "common/video.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <libavutil/log.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <cstring>

namespace rd {
namespace {

#if defined(_WIN32)
const char* const kEncoders[] = {"h264_nvenc", "h264_qsv", "h264_amf", "h264_mf", "libx264"};
#elif defined(__APPLE__)
const char* const kEncoders[] = {"h264_videotoolbox", "libx264"};
#else
const char* const kEncoders[] = {"h264_nvenc", "h264_vaapi", "libx264"};
#endif

// Low-latency settings per encoder. Unknown keys are ignored by avcodec_open2.
void lowLatencyOptions(const std::string& name, AVDictionary** d) {
  auto set = [d](const char* k, const char* v) { av_dict_set(d, k, v, 0); };
  if (name == "h264_nvenc") {
    set("preset", "p3");
    set("tune", "ull");
    set("zerolatency", "1");
    set("rc", "cbr");
    set("delay", "0");
    set("forced-idr", "1");
  } else if (name == "h264_qsv") {
    set("preset", "veryfast");
    set("async_depth", "1");
    set("forced_idr", "1");
    set("scenario", "displayremoting");
  } else if (name == "h264_amf") {
    set("usage", "ultralowlatency");
    set("rc", "cbr");
  } else if (name == "h264_mf") {
    set("scenario", "display_remoting");
    set("rate_control", "cbr");
  } else if (name == "h264_videotoolbox") {
    set("realtime", "1");
    set("prio_speed", "1");
  } else if (name == "libx264") {
    set("preset", "veryfast");
    set("tune", "zerolatency");
    set("forced-idr", "1");
  }
}

AVPixelFormat pickPixelFormat(const AVCodecContext* ctx, const AVCodec* codec) {
  const void* list = nullptr;
  int n = 0;
  if (avcodec_get_supported_config(ctx, codec, AV_CODEC_CONFIG_PIX_FORMAT, 0, &list, &n) < 0 || !list)
    return AV_PIX_FMT_YUV420P;  // "anything goes"
  const auto* fmts = static_cast<const AVPixelFormat*>(list);
  for (AVPixelFormat want : {AV_PIX_FMT_NV12, AV_PIX_FMT_YUV420P})
    for (int i = 0; i < n; ++i)
      if (fmts[i] == want) return want;
  return AV_PIX_FMT_NONE;
}

void copyPlane(uint8_t* dst, int dstPitch, const uint8_t* src, int srcPitch, int rowBytes, int rows) {
  for (int r = 0; r < rows; ++r) std::memcpy(dst + r * dstPitch, src + r * srcPitch, rowBytes);
}

}  // namespace

// ---- encoder -----------------------------------------------------------------

H264Encoder::~H264Encoder() { close(); }

void H264Encoder::close() {
  if (sws_) sws_freeContext(sws_);
  if (frame_) av_frame_free(&frame_);
  if (pkt_) av_packet_free(&pkt_);
  if (ctx_) avcodec_free_context(&ctx_);
  sws_ = nullptr;
  name_.clear();
  pts_ = 0;
}

bool H264Encoder::open(const EncoderConfig& cfg, std::string& err) {
  close();
  // Probing prints errors for encoders without hardware (e.g. AMF on NVIDIA).
  int oldLevel = av_log_get_level();
  av_log_set_level(AV_LOG_FATAL);
  bool ok = false;
  if (!cfg.encoder.empty()) {
    ok = tryOpen(cfg.encoder.c_str(), cfg);
  } else {
    for (const char* e : kEncoders)
      if ((ok = tryOpen(e, cfg))) break;
  }
  av_log_set_level(oldLevel);
  if (!ok) {
    err = cfg.encoder.empty() ? "no working H.264 encoder found"
                              : "encoder " + cfg.encoder + " failed to open";
    close();
  }
  return ok;
}

bool H264Encoder::tryOpen(const char* encoderName, const EncoderConfig& cfg) {
  close();
  const AVCodec* codec = avcodec_find_encoder_by_name(encoderName);
  if (!codec) return false;
  ctx_ = avcodec_alloc_context3(codec);
  if (!ctx_) return false;

  width_ = cfg.width & ~1;  // 4:2:0 needs even dimensions
  height_ = cfg.height & ~1;
  int fps = std::clamp(cfg.fps, 1, 120);
  bitrateKbps_ = cfg.bitrateKbps > 0
                     ? cfg.bitrateKbps
                     : std::clamp(static_cast<int>(int64_t(width_) * height_ * fps / 14000), 1500, 40000);

  AVPixelFormat pixFmt = pickPixelFormat(ctx_, codec);
  if (pixFmt == AV_PIX_FMT_NONE) { close(); return false; }

  ctx_->width = width_;
  ctx_->height = height_;
  ctx_->pix_fmt = pixFmt;
  ctx_->time_base = AVRational{1, fps};
  ctx_->framerate = AVRational{fps, 1};
  ctx_->gop_size = fps * 10;  // periodic IDR every 10 s; more on request
  ctx_->max_b_frames = 0;     // B-frames add a frame of latency each
  // Without this, FFmpeg returns each VideoToolbox picture only with the next one.
  if (std::strcmp(encoderName, "h264_videotoolbox") == 0) ctx_->flags |= AV_CODEC_FLAG_LOW_DELAY;
  ctx_->bit_rate = int64_t(bitrateKbps_) * 1000;
  ctx_->rc_max_rate = ctx_->bit_rate;
  ctx_->rc_buffer_size = static_cast<int>(ctx_->bit_rate);  // 1 s: room for big screen changes
  ctx_->color_range = AVCOL_RANGE_MPEG;
  ctx_->colorspace = AVCOL_SPC_BT709;
  ctx_->color_primaries = AVCOL_PRI_BT709;
  ctx_->color_trc = AVCOL_TRC_BT709;

  AVDictionary* opts = nullptr;
  lowLatencyOptions(encoderName, &opts);
  int r = avcodec_open2(ctx_, codec, &opts);
  av_dict_free(&opts);
  if (r < 0) { close(); return false; }

  frame_ = av_frame_alloc();
  pkt_ = av_packet_alloc();
  if (!frame_ || !pkt_) { close(); return false; }
  frame_->format = pixFmt;
  frame_->width = width_;
  frame_->height = height_;
  frame_->color_range = AVCOL_RANGE_MPEG;
  frame_->colorspace = AVCOL_SPC_BT709;
  if (av_frame_get_buffer(frame_, 0) < 0) { close(); return false; }

  sws_ = sws_getContext(width_, height_, AV_PIX_FMT_BGRA, width_, height_, pixFmt, SWS_POINT,
                        nullptr, nullptr, nullptr);
  if (!sws_) { close(); return false; }
  const int* bt709 = sws_getCoefficients(SWS_CS_ITU709);
  sws_setColorspaceDetails(sws_, bt709, /*srcRange full*/ 1, bt709, /*dstRange limited*/ 0, 0,
                           1 << 16, 1 << 16);

  // Encode one throwaway frame: some encoders (no hardware, driver missing)
  // only fail here, not in avcodec_open2.
  std::vector<uint8_t> black(size_t(width_) * height_ * 4, 0), out;
  bool key = false;
  if (!encode(black.data(), width_ * 4, true, out, key)) { close(); return false; }
  name_ = encoderName;
  return true;
}

bool H264Encoder::encode(const uint8_t* bgra, int pitch, bool forceKey, std::vector<uint8_t>& out,
                         bool& isKey) {
  out.clear();
  isKey = false;
  if (!ctx_ || av_frame_make_writable(frame_) < 0) return false;

  const uint8_t* src[1] = {bgra};
  const int srcStride[1] = {pitch};
  sws_scale(sws_, src, srcStride, 0, height_, frame_->data, frame_->linesize);

  frame_->pts = pts_++;
  frame_->pict_type = forceKey ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
  if (forceKey) frame_->flags |= AV_FRAME_FLAG_KEY;
  else frame_->flags &= ~AV_FRAME_FLAG_KEY;

  if (avcodec_send_frame(ctx_, frame_) < 0) return false;
  int r;
  while ((r = avcodec_receive_packet(ctx_, pkt_)) == 0) {
    out.insert(out.end(), pkt_->data, pkt_->data + pkt_->size);
    if (pkt_->flags & AV_PKT_FLAG_KEY) isKey = true;
    av_packet_unref(pkt_);
  }
  return r == AVERROR(EAGAIN) || r == AVERROR_EOF;
}

// ---- decoder -----------------------------------------------------------------

bool yuvToBgra(const YuvFrame& in, std::vector<uint8_t>& bgra) {
  if (in.width <= 0 || in.height <= 0) return false;
  SwsContext* sws = sws_getContext(in.width, in.height, AV_PIX_FMT_YUV420P, in.width, in.height,
                                   AV_PIX_FMT_BGRA, SWS_BILINEAR, nullptr, nullptr, nullptr);
  if (!sws) return false;
  const int* bt709 = sws_getCoefficients(SWS_CS_ITU709);
  sws_setColorspaceDetails(sws, bt709, /*srcRange limited*/ 0, bt709, /*dstRange full*/ 1, 0,
                           1 << 16, 1 << 16);
  bgra.resize(size_t(in.width) * in.height * 4);
  const uint8_t* src[3] = {in.y.data(), in.u.data(), in.v.data()};
  const int srcStride[3] = {in.pitchY, in.pitchUV, in.pitchUV};
  uint8_t* dst[1] = {bgra.data()};
  const int dstStride[1] = {in.width * 4};
  sws_scale(sws, src, srcStride, 0, in.height, dst, dstStride);
  sws_freeContext(sws);
  return true;
}

H264Decoder::~H264Decoder() {
  if (sws_) sws_freeContext(sws_);
  if (conv_) av_frame_free(&conv_);
  if (frame_) av_frame_free(&frame_);
  if (pkt_) av_packet_free(&pkt_);
  if (ctx_) avcodec_free_context(&ctx_);
}

bool H264Decoder::open(std::string& err) {
  const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_H264);
  if (!codec) { err = "FFmpeg has no H.264 decoder"; return false; }
  ctx_ = avcodec_alloc_context3(codec);
  frame_ = av_frame_alloc();
  pkt_ = av_packet_alloc();
  if (!ctx_ || !frame_ || !pkt_) { err = "out of memory"; return false; }
  ctx_->flags |= AV_CODEC_FLAG_LOW_DELAY;
  ctx_->thread_type = FF_THREAD_SLICE;  // frame threading would add frames of delay
  ctx_->thread_count = 0;
  if (avcodec_open2(ctx_, codec, nullptr) < 0) { err = "cannot open H.264 decoder"; return false; }
  return true;
}

int H264Decoder::decode(const uint8_t* data, size_t n, YuvFrame& out) {
  pkt_->data = const_cast<uint8_t*>(data);  // not ref-counted: the decoder copies
  pkt_->size = static_cast<int>(n);
  int r = avcodec_send_packet(ctx_, pkt_);
  pkt_->data = nullptr;
  pkt_->size = 0;
  if (r < 0 && r != AVERROR(EAGAIN)) return -1;

  int got = 0;
  while (avcodec_receive_frame(ctx_, frame_) == 0) {
    const AVFrame* f = frame_;
    if (f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P) {
      // Unusual stream format: convert to yuv420p.
      if (!conv_ || conv_->width != f->width || conv_->height != f->height) {
        if (conv_) av_frame_free(&conv_);
        conv_ = av_frame_alloc();
        conv_->format = AV_PIX_FMT_YUV420P;
        conv_->width = f->width;
        conv_->height = f->height;
        if (av_frame_get_buffer(conv_, 0) < 0) { av_frame_unref(frame_); return -1; }
      }
      sws_ = sws_getCachedContext(sws_, f->width, f->height, static_cast<AVPixelFormat>(f->format),
                                  f->width, f->height, AV_PIX_FMT_YUV420P, SWS_POINT, nullptr,
                                  nullptr, nullptr);
      if (!sws_) { av_frame_unref(frame_); return -1; }
      sws_scale(sws_, f->data, f->linesize, 0, f->height, conv_->data, conv_->linesize);
      f = conv_;
    }

    out.width = f->width;
    out.height = f->height;
    out.pitchY = f->width;
    out.pitchUV = (f->width + 1) / 2;
    int hUV = (f->height + 1) / 2;
    out.y.resize(size_t(out.pitchY) * f->height);
    out.u.resize(size_t(out.pitchUV) * hUV);
    out.v.resize(size_t(out.pitchUV) * hUV);
    copyPlane(out.y.data(), out.pitchY, f->data[0], f->linesize[0], f->width, f->height);
    copyPlane(out.u.data(), out.pitchUV, f->data[1], f->linesize[1], out.pitchUV, hUV);
    copyPlane(out.v.data(), out.pitchUV, f->data[2], f->linesize[2], out.pitchUV, hUV);
    bool corrupt = (frame_->flags & AV_FRAME_FLAG_CORRUPT) || frame_->decode_error_flags;
    av_frame_unref(frame_);
    if (corrupt) return -1;
    got = 1;
  }
  return got;
}

}  // namespace rd
