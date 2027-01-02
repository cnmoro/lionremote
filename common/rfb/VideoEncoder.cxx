/* Copyright 2026 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <math.h>
#include <string.h>

#include <algorithm>
#include <chrono>
#include <mutex>
#include <set>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/opt.h>
}

#include <core/LogWriter.h>
#include <core/i18n.h>

#include <rfb/VideoEncoder.h>
#include <rfb/LcevcVideoEncoder.h>
#include <rfb/NvencGuard.h>
#ifdef __APPLE__
#include <rfb/VideoToolboxEncoder.h>
#endif

using namespace rfb;

static core::LogWriter vlog("VideoEncoder");

namespace {

  // How an encoder takes a new bitrate while it runs
  enum RateChange {
    rateQuality,    // new quality and limit for every frame
    rateExact,      // new quality for every frame, which it always meets
    rateLive,       // the same, for other encoders
    rateLimit,      // new limit for every frame, fixed quality
    rateReopen,     // only by starting over, so avoid it
  };

  struct Candidate {
    const char* name;
    VideoCodec codec;
    bool hardware;
    bool planar;
    bool vaapi;
    RateChange rate;
    const char* options;
  };

  // In order of preference within a codec
  const Candidate candidates[] = {
    { "av1_nvenc",   videoCodecAV1,  true, false, false, rateLimit,
      "preset=p3:tune=ull:rc=vbr:zerolatency=1:delay=0:forced-idr=1" },
    { "av1_amf",     videoCodecAV1,  true, false, false, rateReopen,
      "usage=ultralowlatency:quality=speed" },
    { "av1_qsv",     videoCodecAV1,  true, false, false, rateReopen,
      "preset=veryfast:async_depth=1:low_power=1:forced_idr=1" },
    { "av1_vaapi",   videoCodecAV1,  true, false, true,  rateReopen,
      "async_depth=1" },
    { "hevc_nvenc",  videoCodecHEVC, true, false, false, rateLimit,
      "preset=p3:tune=ull:rc=vbr:zerolatency=1:delay=0:forced-idr=1" },
    { "hevc_amf",    videoCodecHEVC, true, false, false, rateReopen,
      "usage=ultralowlatency:quality=speed" },
    { "hevc_qsv",    videoCodecHEVC, true, false, false, rateReopen,
      "preset=veryfast:async_depth=1:low_power=1:forced_idr=1" },
    { "hevc_vaapi",  videoCodecHEVC, true, false, true,  rateReopen,
      "async_depth=1" },
    { "h264_nvenc",  videoCodecH264, true, false, false, rateLimit,
      "preset=p3:tune=ull:rc=vbr:zerolatency=1:delay=0:forced-idr=1" },
    { "h264_amf",    videoCodecH264, true, false, false, rateReopen,
      "usage=ultralowlatency:quality=speed" },
    { "h264_qsv",    videoCodecH264, true, false, false, rateReopen,
      "preset=veryfast:async_depth=1:low_power=1:forced_idr=1" },
    { "h264_vaapi",  videoCodecH264, true, false, true,  rateReopen,
      "async_depth=1" },
    { "h264_mf",     videoCodecH264, true, false, false, rateReopen,
      "hw_encoding=1:scenario=display_remoting:rate_control=ld_vbr" },
    { "libx264",     videoCodecH264, false, false, false, rateQuality,
      "preset=superfast:tune=zerolatency:forced-idr=1"
      ":x264-params=scenecut=0\\:repeat-headers=1" },
    { "libopenh264", videoCodecH264, false, true, false, rateReopen,
      "allow_skip_frames=0" },
    { "libsvtav1",   videoCodecAV1,  false, true, false, rateReopen,
      "preset=11:svtav1-params=pred-struct=1\\:scm=1\\:lookahead=0"
      "\\:fast-decode=1" },
  };

  class LibavEncoder : public VideoEncoder {
  public:
    LibavEncoder(const Candidate& c, int width, int height, int fps);
    ~LibavEncoder() override;

    VideoCodec codec() const override { return candidate.codec; }
    const char* name() const override { return candidate.name; }
    bool hardware() const override { return candidate.hardware; }
    bool planar() const override { return candidate.planar; }

    bool encode(const VideoPicture& picture, const VideoSettings& settings,
                bool forceKey, std::vector<uint8_t>* out, bool* key) override;

    bool open(const VideoSettings& settings);

  private:
    void close();
    bool isNvenc() const { return strstr(candidate.name, "nvenc"); }
    void applySettings(const VideoSettings& settings);
    bool openDevice();
    AVFrame* wrapPicture(const VideoPicture& picture);

    Candidate candidate;
    int width, height, fps;
    AVCodecContext* ctx;
    AVBufferRef* device;
    AVPacket* packet;
    AVFrame* frame;
    AVFrame* hwFrame;
    int64_t pts;
    double openBitrate;
    double averageMs;
    bool fastest;
  };

}

// NVIDIA's driver starts a thread with the first session, which looks at that
// session every 10 seconds for as long as there are any. It doesn't notice
// when the first one is closed before the others, and crashes. That happens
// with every new size, as well as with several clients. So the oldest one is
// kept until it is alone.
class NvencSessions {
public:
  int open(AVCodecContext* ctx, const AVCodec* codec, AVDictionary** options)
  {
    std::lock_guard<std::mutex> lock(mutex);
    int ret = avcodec_open2(ctx, codec, options);
    if (ret >= 0) {
      active.insert(ctx);
      if (!oldest)
        oldest = ctx;
    }
    return ret;
  }

  void close(AVCodecContext** ctx)
  {
    std::lock_guard<std::mutex> lock(mutex);
    active.erase(*ctx);
    if (*ctx != oldest)
      avcodec_free_context(ctx);
    *ctx = nullptr;
    if (active.empty())
      avcodec_free_context(&oldest);
  }

private:
  std::mutex mutex;
  // Those in use, which can include the oldest
  std::set<AVCodecContext*> active;
  AVCodecContext* oldest = nullptr;
};

static NvencSessions nvencSessions;

namespace rfb {

  int nvencOpen(AVCodecContext* ctx, const AVCodec* codec,
                AVDictionary** options)
  {
    return nvencSessions.open(ctx, codec, options);
  }

  void nvencClose(AVCodecContext** ctx)
  {
    nvencSessions.close(ctx);
  }

}

LibavEncoder::LibavEncoder(const Candidate& c, int width_, int height_,
                           int fps_)
  : candidate(c), width(width_), height(height_), fps(fps_),
    ctx(nullptr), device(nullptr), packet(av_packet_alloc()),
    frame(av_frame_alloc()), hwFrame(av_frame_alloc()),
    pts(0), openBitrate(0), averageMs(0), fastest(false)
{
}

LibavEncoder::~LibavEncoder()
{
  close();
  av_buffer_unref(&device);
  av_packet_free(&packet);
  av_frame_free(&frame);
  av_frame_free(&hwFrame);
}

void LibavEncoder::close()
{
  av_frame_unref(hwFrame);
  if (isNvenc())
    nvencSessions.close(&ctx);
  else
    avcodec_free_context(&ctx);
}

bool LibavEncoder::openDevice()
{
  AVBufferRef* framesRef;
  AVHWFramesContext* frames;

  if (!device &&
      av_hwdevice_ctx_create(&device, AV_HWDEVICE_TYPE_VAAPI,
                             nullptr, nullptr, 0) < 0)
    return false;

  framesRef = av_hwframe_ctx_alloc(device);
  if (!framesRef)
    return false;
  frames = (AVHWFramesContext*)framesRef->data;
  frames->format = AV_PIX_FMT_VAAPI;
  frames->sw_format = AV_PIX_FMT_NV12;
  frames->width = width;
  frames->height = height;
  frames->initial_pool_size = 4;
  if (av_hwframe_ctx_init(framesRef) < 0) {
    av_buffer_unref(&framesRef);
    return false;
  }
  ctx->hw_frames_ctx = framesRef;
  ctx->pix_fmt = AV_PIX_FMT_VAAPI;
  return true;
}

void LibavEncoder::applySettings(const VideoSettings& settings)
{
  int64_t bitrate = (int64_t)settings.bitrate;

  // These are limits. The quality setting normally keeps the encoder
  // far below them.
  ctx->rc_max_rate = bitrate;
  ctx->rc_buffer_size = (int)std::min(settings.buffer, 2e9);

  switch (candidate.rate) {
  case rateQuality:
    av_opt_set_double(ctx->priv_data, "crf", settings.quality, 0);
    break;
  case rateExact:
    // AV1 counts to 255 instead of 51
    av_opt_set_int(ctx->priv_data, "qp",
                   lround(settings.quality *
                          (candidate.codec == videoCodecAV1 ? 5 : 1)), 0);
    break;
  case rateLive:
    ctx->flags |= AV_CODEC_FLAG_QSCALE;
    ctx->global_quality = (int)lround(settings.quality * FF_QP2LAMBDA);
    break;
  case rateLimit:
    // The encoder itself spends less on easy pictures. These settings stay
    // for many frames, so the buffer can't depend on a single one.
    ctx->bit_rate = bitrate;
    ctx->rc_buffer_size = (int)std::min(settings.bitrate / fps * 3, 2e9);
    break;
  case rateReopen:
    ctx->bit_rate = bitrate;
    break;
  }
}

bool LibavEncoder::open(const VideoSettings& settings)
{
  const AVCodec* codec;
  AVDictionary* options;
  int ret;

  close();

  codec = avcodec_find_encoder_by_name(candidate.name);
  if (!codec)
    return false;

  ctx = avcodec_alloc_context3(codec);
  if (!ctx)
    return false;

  ctx->width = width;
  ctx->height = height;
  ctx->time_base = AVRational{1, fps};
  ctx->framerate = AVRational{fps, 1};
  ctx->pix_fmt = candidate.planar ? AV_PIX_FMT_YUV420P : AV_PIX_FMT_NV12;
  ctx->max_b_frames = 0;
  // Key frames are only sent when somebody needs one
  ctx->gop_size = 1 << 20;
  ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
  ctx->color_range = AVCOL_RANGE_MPEG;
  ctx->colorspace = AVCOL_SPC_BT709;
  ctx->color_primaries = AVCOL_PRI_BT709;
  ctx->color_trc = AVCOL_TRC_BT709;
  ctx->refs = 1;

  if (candidate.vaapi && !openDevice())
    return false;

  options = nullptr;
  av_dict_parse_string(&options, candidate.options, "=", ":", 0);
  if (isNvenc()) {
    // Only our own FFmpeg can change the quality without a key frame, see
    // lion/deps/live-quality.patch. NVENC's own rate control takes many frames to
    // react, and wastes bits on top of that.
    if (av_opt_find(ctx->priv_data, "live_quality", nullptr, 0, 0)) {
      candidate.rate = rateExact;
      av_dict_set(&options, "live_quality", "1", 0);
      av_dict_set(&options, "rc", "constqp", 0);
    } else {
      av_dict_set(&options, "cq", "23", 0);
    }
  }
  if (candidate.rate == rateLive) {
    if (candidate.vaapi)
      av_dict_set(&options, "rc_mode", "CQP", 0);
    else
      av_dict_set(&options, "rc", "cqp", 0);
  }
  // Twice the pictures leave half the time for each
  if (isNvenc() && fps > 75)
    av_dict_set(&options, "preset", "p1", 0);
  // Lets a client decode in software on several cores
  if (candidate.codec == videoCodecH264)
    ctx->slices = 4;

  applySettings(settings);
  if (candidate.rate == rateQuality)
    av_dict_set_int(&options, "crf", (int)lround(settings.quality), 0);
  if (fastest)
    av_dict_set(&options, "preset", "ultrafast", 0);
  openBitrate = settings.bitrate;

  ret = isNvenc() ? nvencSessions.open(ctx, codec, &options) :
                    avcodec_open2(ctx, codec, &options);
  av_dict_free(&options);
  if (ret < 0) {
    close();
    return false;
  }

  return true;
}

AVFrame* LibavEncoder::wrapPicture(const VideoPicture& picture)
{
  av_frame_unref(frame);
  frame->format = picture.planar ? AV_PIX_FMT_YUV420P : AV_PIX_FMT_NV12;
  frame->width = width;
  frame->height = height;
  for (int i = 0; i < (picture.planar ? 3 : 2); i++) {
    frame->data[i] = picture.planes[i];
    frame->linesize[i] = picture.strides[i];
  }
  frame->color_range = AVCOL_RANGE_MPEG;
  frame->colorspace = AVCOL_SPC_BT709;

  if (!candidate.vaapi)
    return frame;

  av_frame_unref(hwFrame);
  if (av_hwframe_get_buffer(ctx->hw_frames_ctx, hwFrame, 0) < 0 ||
      av_hwframe_transfer_data(hwFrame, frame, 0) < 0)
    return nullptr;
  return hwFrame;
}

bool LibavEncoder::encode(const VideoPicture& picture,
                          const VideoSettings& settings, bool forceKey,
                          std::vector<uint8_t>* out, bool* key)
{
  std::chrono::steady_clock::time_point started;
  AVFrame* input;
  int ret;

  out->clear();
  *key = false;

  if (candidate.rate == rateReopen) {
    // Starting over costs a key frame, so wait for a real difference
    double ratio = settings.bitrate / openBitrate;
    if ((ratio < 0.7 || ratio > 1.8) && !open(settings))
      return false;
  } else if (candidate.rate == rateLimit) {
    // libavcodec also makes a key frame for every change here
    double ratio = settings.bitrate / openBitrate;
    if (ratio < 0.75 || ratio > 1.6) {
      openBitrate = settings.bitrate;
      applySettings(settings);
    }
  } else if (candidate.rate == rateQuality && !fastest &&
             averageMs > 750.0 / std::min(fps, 60)) {
    // This computer can't keep up, so trade bits for time
    vlog.info(_("%s needs %.1f ms for a frame, switching to its fastest "
                "preset"), candidate.name, averageMs);
    fastest = true;
    if (!open(settings))
      return false;
  } else {
    applySettings(settings);
  }

  started = std::chrono::steady_clock::now();
  input = wrapPicture(picture);
  if (!input)
    return false;
  input->pts = pts++;
  input->pict_type = forceKey ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;

  ret = avcodec_send_frame(ctx, input);
  if (ret < 0)
    return false;

  while (true) {
    ret = avcodec_receive_packet(ctx, packet);
    if (ret == AVERROR(EAGAIN))
      break;
    if (ret < 0)
      return false;
    out->insert(out->end(), packet->data, packet->data + packet->size);
    if (packet->flags & AV_PKT_FLAG_KEY)
      *key = true;
    av_packet_unref(packet);
  }

  averageMs += (std::chrono::duration<double, std::milli>(
                  std::chrono::steady_clock::now() - started).count() -
                averageMs) * 0.05;

  // Every encoder here is set up to answer right away. One that holds
  // on to pictures would add latency without anybody noticing.
  return !out->empty();
}

// Whether an encoder really follows the quality from one picture to the next.
// That depends on the driver, and on the FFmpeg, see
// lion/deps/live-quality.patch.
static bool followsQuality(VideoEncoder* encoder, VideoPicture picture,
                           VideoSettings settings)
{
  std::vector<uint8_t> luma(picture.width * picture.height), out;
  size_t sizes[3];
  uint32_t noise = 1;
  bool key;

  for (uint8_t& v : luma) {
    noise = noise * 1664525 + 1013904223;
    v = 64 + (noise >> 25);
  }
  picture.planes[0] = luma.data();
  for (int i = 0; i < 3; i++) {
    settings.quality = i == 1 ? 20 : 45;
    if (!encoder->encode(picture, settings, false, &out, &key) || key)
      return false;
    sizes[i] = out.size();
  }
  return sizes[1] > sizes[0] * 1.3 && sizes[2] * 1.3 < sizes[1];
}

static std::unique_ptr<VideoEncoder> tryCandidate(const Candidate& c,
                                                  int width, int height,
                                                  int fps)
{
  std::unique_ptr<LibavEncoder> encoder;
  VideoSettings settings;
  VideoPicture picture;
  std::vector<uint8_t> luma, chroma, out;
  bool key;

  encoder.reset(new LibavEncoder(c, width, height, fps));
  settings.quality = 24;
  settings.bitrate = 10e6;
  settings.buffer = 2e6;
  if (!encoder->open(settings))
    return nullptr;

  // Some encoders open fine and then fail on the first picture
  luma.resize(width * height, 16);
  chroma.resize(width * height / 2, 128);
  picture.width = width;
  picture.height = height;
  picture.planar = c.planar;
  picture.planes[0] = luma.data();
  picture.strides[0] = width;
  picture.planes[1] = chroma.data();
  picture.planes[2] = chroma.data() + chroma.size() / 2;
  picture.strides[1] = picture.strides[2] = c.planar ? width / 2 : width;
  if (!encoder->encode(picture, settings, true, &out, &key) || !key) {
    vlog.debug("%s opens but does not encode with low latency", c.name);
    return nullptr;
  }
  if (c.rate == rateLive) {
    if (!followsQuality(encoder.get(), picture, settings)) {
      vlog.debug("%s has to start over for another quality", c.name);
      return nullptr;
    }
  }

  return encoder;
}

std::unique_ptr<VideoEncoder> VideoEncoder::create(unsigned codecs,
                                                   const std::string& wanted,
                                                   int width, int height,
                                                   int fps,
                                                   bool lcevcPlanes)
{
  static bool quiet = false;

  if (!quiet) {
    av_log_set_level(AV_LOG_QUIET);
    quiet = true;
  }

  // Experimental H.264 + LCEVC mode. It is only chosen when the viewer asked
  // for it (or the server was told to use it), never as a silent default.
  if ((codecs & (1u << videoCodecLCEVC)) &&
      (wanted == "lcevc" || wanted == "h264_lcevc")) {
    std::unique_ptr<VideoEncoder> encoder =
      createLcevcVideoEncoder(width, height, fps, lcevcPlanes);
    if (encoder) {
      vlog.info("Using %s (%s, software)", encoder->name(),
                videoCodecName(encoder->codec()));
      return encoder;
    }
    vlog.error("The experimental LCEVC encoder could not be opened");
  }
  if ((codecs & (1u << videoCodecLCEVC)) &&
      (codecs & ~(1u << videoCodecLCEVC)) == 0 &&
      wanted == "auto") {
    std::unique_ptr<VideoEncoder> encoder =
      createLcevcVideoEncoder(width, height, fps, lcevcPlanes);
    if (encoder) {
      vlog.info("Using %s (%s, software)", encoder->name(),
                videoCodecName(encoder->codec()));
      return encoder;
    }
    vlog.error("The experimental LCEVC encoder could not be opened");
  }

#ifdef __APPLE__
  if (wanted == "auto" || wanted == "videotoolbox") {
    std::unique_ptr<VideoEncoder> native;
    for (VideoCodec codec : { videoCodecHEVC, videoCodecH264 }) {
      if (!(codecs & (1u << codec)))
        continue;
      native = createVideoToolboxEncoder(codec, width, height, fps);
      if (native) {
        vlog.info("Using %s (%s, hardware)", native->name(),
                  videoCodecName(codec));
        return native;
      }
    }
  }
#endif

  for (const Candidate& c : candidates) {
    std::unique_ptr<VideoEncoder> encoder;

    if (!(codecs & (1u << c.codec)))
      continue;
    if (wanted != "auto" && wanted != c.name)
      continue;
    // Software AV1 is too slow to be a silent default
    if (wanted == "auto" && !c.hardware && c.codec != videoCodecH264)
      continue;

    // Most encoders of AMD and Intel can also change the quality at any time
    if (c.rate == rateReopen && c.codec != videoCodecAV1 &&
        (c.vaapi || strstr(c.name, "_amf"))) {
      Candidate live = c;
      live.rate = rateLive;
      encoder = tryCandidate(live, width, height, fps);
    }
    if (!encoder)
      encoder = tryCandidate(c, width, height, fps);
    if (encoder) {
      vlog.info("Using %s (%s, %s)", c.name, videoCodecName(c.codec),
                c.hardware ? "hardware" : "software");
      return encoder;
    }
  }

  return nullptr;
}
