/* Copyright 2027 The LionRemote authors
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
#include <atomic>
#include <thread>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/opt.h>
}

#include <core/LogWriter.h>
#include <core/i18n.h>

#include <lioncore.h>

#include <rfb/LcevcCommon.h>
#include <rfb/LioncoreFast.h>
#include <rfb/NvencGuard.h>
#include <rfb/Stripes.h>
#include <rfb/LcevcVideoEncoder.h>

using namespace rfb;

static core::LogWriter vlog("LcevcEncoder");

namespace {

  // Enhancement lambda as a function of the base quantizer. The points come
  // from the matched-bitrate measurements of the codec; log-linear
  // interpolation keeps quality control responsive between them.
  struct Knot {
    double crf, lambda;
  };

  static const Knot naturalKnots[] = {
    { 14.0,   700000.0 },
    { 17.0,  1000000.0 },
    { 19.5,  1512952.0 },
    { 20.75, 1863636.0 },
    { 22.0,  2851768.0 },
    { 25.0,  5150000.0 },
    { 28.0, 21700000.0 },
    { 32.0, 50000000.0 },
  };

  static double naturalLambda(double crf)
  {
    const int n = sizeof(naturalKnots) / sizeof(naturalKnots[0]);
    if (crf <= naturalKnots[0].crf) {
      double slope = log(naturalKnots[1].lambda / naturalKnots[0].lambda) /
                     (naturalKnots[1].crf - naturalKnots[0].crf);
      double value = naturalKnots[0].lambda * exp(slope * (crf - naturalKnots[0].crf));
      return std::max(200000.0, std::min(80000000.0, value));
    }
    for (int i = 1; i < n; i++) {
      if (crf <= naturalKnots[i].crf) {
        double t = (crf - naturalKnots[i - 1].crf) /
                   (naturalKnots[i].crf - naturalKnots[i - 1].crf);
        double a = log(naturalKnots[i - 1].lambda);
        double b = log(naturalKnots[i].lambda);
        return exp(a + (b - a) * t);
      }
    }
    int last = n - 1;
    double slope = log(naturalKnots[last].lambda / naturalKnots[last - 1].lambda) /
                   (naturalKnots[last].crf - naturalKnots[last - 1].crf);
    double value = naturalKnots[last].lambda *
                   exp(slope * (crf - naturalKnots[last].crf));
    return std::max(200000.0, std::min(80000000.0, value));
  }

  static double screenLambda(double crf)
  {
    double value = 30500000.0 * exp2((crf - 43.0) / 2.0);
    return std::max(1000000.0, std::min(250000000.0, value));
  }

  // Same cheap sampling rule as the Blood codec: more than half of 64 sampled
  // 8x8 luma blocks are flat means the frame is screen content.
  static bool detectScreen(const uint8_t* y, int stride, int w, int h)
  {
    int nbw, nbh, flat = 0;
    if (w < 64 || h < 64 || (w & 7) || (h & 7))
      return false;
    nbw = w / 8;
    nbh = h / 8;
    for (int gy = 0; gy < 8; gy++) {
      int by = (gy * nbh) / 8;
      for (int gx = 0; gx < 8; gx++) {
        int bx = (gx * nbw) / 8;
        const uint8_t* p = y + (size_t)(by * 8) * stride + bx * 8;
        uint8_t v = p[0];
        bool ok = true;
        for (int yy = 0; yy < 8 && ok; yy++) {
          const uint8_t* row = p + (size_t)yy * stride;
          for (int xx = 0; xx < 8; xx++) {
            if (row[xx] != v) {
              ok = false;
              break;
            }
          }
        }
        if (ok)
          flat++;
      }
    }
    return flat * 2 > 64;
  }

  class LcevcVideoEncoder : public VideoEncoder {
  public:
    LcevcVideoEncoder(int width, int height, int fps, bool parallelPlanes_);
    ~LcevcVideoEncoder() override;

    VideoCodec codec() const override { return videoCodecLCEVC; }
    const char* name() const override { return "lcevc"; }
    bool hardware() const override { return false; }
    bool planar() const override { return true; }

    bool encode(const VideoPicture& picture, const VideoSettings& settings,
                bool forceKey, std::vector<uint8_t>* out, bool* key) override;

    bool init() { return open(); }

  private:
    bool open();
    bool openHardwareBase();
    bool openDecoder(bool mvOnly);
    void close();
    bool usesTargetDirectly() const;
    void fillTarget(const VideoPicture& picture);
    void downscaleBase(const uint8_t* targetY, int targetYStride,
                       const uint8_t* targetU, int targetUStride,
                       const uint8_t* targetV, int targetVStride);
    void clearState();
    void resetBuffers();

    int width, height, fps;
    int lcevcW, lcevcH;
    int baseW, baseH;
    int gw, gh;
    int baseThreads;
    bool parallelPlanes;
    Stripes stripes;

    AVCodecContext* enc;
    AVCodecContext* encHw;
    AVCodecContext* dec;
    AVFrame* targetFrame;
    AVFrame* baseIn;
    AVFrame* baseFrame;
    AVFrame* reconFrame;
    AVPacket* encPkt;
    AVPacket* decPkt;
    int64_t pts;

    std::vector<uint8_t> prevY, prevU, prevV;
    std::vector<uint8_t> curY, curU, curV;
    std::vector<uint8_t> dirtyY, dirtyU, dirtyV;
    std::vector<uint8_t> predBuf, resU, resV, tmpBuf, bs;
    std::vector<uint8_t> planeBs[3];
    std::vector<uint8_t> mvs;
    std::vector<uint8_t> baseBytes;
    std::vector<uint8_t> baseUPlane, baseVPlane;

    bool havePrev;
    bool prevScreen;
    bool encRecon;
    bool hwBase;
  };

  LcevcVideoEncoder::LcevcVideoEncoder(int width_, int height_, int fps_,
                                       bool parallelPlanes_)
    : width(width_), height(height_), fps(fps_),
      lcevcW((width_ + 63) & ~63), lcevcH((height_ + 7) & ~7),
      baseW(lcevcW / 2), baseH(lcevcH / 2),
      gw((baseW + 7) / 8), gh((baseH + 7) / 8),
      baseThreads(std::max(1, std::min(4, (int)std::thread::hardware_concurrency()))),
      parallelPlanes(parallelPlanes_),
      enc(nullptr), encHw(nullptr), dec(nullptr), targetFrame(nullptr),
      baseIn(nullptr), baseFrame(nullptr), reconFrame(nullptr),
      encPkt(nullptr), decPkt(nullptr), pts(0),
      havePrev(false), prevScreen(false), encRecon(false), hwBase(false)
  {
    if (lcevcW < 64) lcevcW = 64;
    if (lcevcH < 8) lcevcH = 8;
    baseW = lcevcW / 2;
    baseH = lcevcH / 2;
    gw = (baseW + 7) / 8;
    gh = (baseH + 7) / 8;
  }

  LcevcVideoEncoder::~LcevcVideoEncoder()
  {
    close();
  }

  bool LcevcVideoEncoder::openDecoder(bool mvOnly)
  {
    const AVCodec* codec;
    int ret;

    if (dec)
      avcodec_free_context(&dec);
    codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!codec)
      return false;
    dec = avcodec_alloc_context3(codec);
    if (!dec)
      return false;
    dec->width = baseW;
    dec->height = baseH;
    dec->thread_count = baseThreads;
    dec->thread_type = baseThreads > 1 ? FF_THREAD_SLICE : 0;
    dec->flags |= AV_CODEC_FLAG_LOW_DELAY;
    if (mvOnly)
      dec->skip_loop_filter = AVDISCARD_ALL;
    dec->flags2 |= AV_CODEC_FLAG2_FAST | AV_CODEC_FLAG2_EXPORT_MVS;
    ret = avcodec_open2(dec, codec, nullptr);
    if (ret < 0) {
      vlog.error("Cannot open H.264 decoder for LCEVC base reconstruction (%d)",
                 ret);
      avcodec_free_context(&dec);
      return false;
    }
    return true;
  }

  void LcevcVideoEncoder::close()
  {
    if (baseIn) av_frame_free(&baseIn);
    if (targetFrame) av_frame_free(&targetFrame);
    if (baseFrame) av_frame_free(&baseFrame);
    if (reconFrame) av_frame_free(&reconFrame);
    if (encPkt) av_packet_free(&encPkt);
    if (decPkt) av_packet_free(&decPkt);
    if (encHw)
      nvencClose(&encHw);
    if (enc)
      avcodec_free_context(&enc);
    if (dec) avcodec_free_context(&dec);
  }

  bool LcevcVideoEncoder::openHardwareBase()
  {
    const AVCodec* codec = avcodec_find_encoder_by_name("h264_nvenc");
    AVCodecContext* ctx;
    AVDictionary* options = nullptr;
    int ret;

    if (!codec)
      return false;
    ctx = avcodec_alloc_context3(codec);
    if (!ctx)
      return false;
    // Without the patched per-frame quality option the base quality could
    // not follow the LCEVC encoder's quantizer. Keep libx264 in that case.
    if (!av_opt_find(ctx->priv_data, "live_quality", nullptr, 0, 0)) {
      avcodec_free_context(&ctx);
      return false;
    }
    ctx->width = baseW;
    ctx->height = baseH;
    ctx->pix_fmt = AV_PIX_FMT_YUV420P;
    ctx->time_base = AVRational{ 1, fps };
    ctx->framerate = AVRational{ fps, 1 };
    ctx->max_b_frames = 0;
    ctx->gop_size = 1 << 20;
    ctx->refs = 1;
    ctx->slices = baseThreads;
    ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
    ctx->color_range = AVCOL_RANGE_MPEG;
    ctx->colorspace = AVCOL_SPC_BT709;
    ctx->color_primaries = AVCOL_PRI_BT709;
    ctx->color_trc = AVCOL_TRC_BT709;

    av_dict_set(&options, "preset", "p3", 0);
    av_dict_set(&options, "tune", "ull", 0);
    av_dict_set(&options, "profile", "high", 0);
    av_dict_set(&options, "rc", "constqp", 0);
    av_dict_set(&options, "zerolatency", "1", 0);
    av_dict_set(&options, "delay", "0", 0);
    av_dict_set(&options, "forced-idr", "1", 0);
    av_dict_set(&options, "live_quality", "1", 0);
    ret = nvencOpen(ctx, codec, &options);
    av_dict_free(&options);
    if (ret < 0) {
      avcodec_free_context(&ctx);
      return false;
    }
    encHw = ctx;
    hwBase = true;
    vlog.info("Using %s for the LCEVC base layer", codec->name);
    return true;
  }

  bool LcevcVideoEncoder::open()
  {
    const AVCodec* codec;
    int ret;

    hwBase = false;
    encRecon = false;
    pts = 0;

    openHardwareBase();

    bool canRecon = false;
    if (!hwBase) {
      codec = avcodec_find_encoder_by_name("libx264");
      if (!codec) {
        vlog.error("libx264 is not available for the experimental LCEVC mode");
        return false;
      }
      enc = avcodec_alloc_context3(codec);
      if (!enc)
        return false;
      enc->width = baseW;
      enc->height = baseH;
      enc->pix_fmt = AV_PIX_FMT_YUV420P;
      enc->time_base = AVRational{ 1, fps };
      enc->framerate = AVRational{ fps, 1 };
      enc->max_b_frames = 0;
      enc->gop_size = 1 << 20;
      enc->thread_count = baseThreads;
      enc->thread_type = baseThreads > 1 ? FF_THREAD_SLICE : 0;
      enc->refs = 1;
      enc->flags |= AV_CODEC_FLAG_LOW_DELAY;
      canRecon = (codec->capabilities & AV_CODEC_CAP_ENCODER_RECON_FRAME) != 0;
      if (canRecon)
        enc->flags |= AV_CODEC_FLAG_RECON_FRAME;
      enc->color_range = AVCOL_RANGE_MPEG;
      enc->colorspace = AVCOL_SPC_BT709;
      enc->color_primaries = AVCOL_PRI_BT709;
      enc->color_trc = AVCOL_TRC_BT709;

      av_opt_set(enc->priv_data, "preset", "veryfast", 0);
      av_opt_set(enc->priv_data, "tune", "psnr", 0);
      av_opt_set_double(enc->priv_data, "crf", 22.0, 0);
      av_opt_set_int(enc->priv_data, "forced-idr", 1, 0);
      ret = av_opt_set(enc->priv_data, "x264-params",
        "scenecut=0:repeat-headers=1:bframes=0:rc-lookahead=0:"
        "sync-lookahead=0:mbtree=0:subme=4:me=dia:merange=8:force-cfr=1"
        ":sliced-threads=1", 0);
      if (ret < 0) {
        vlog.error("Cannot configure libx264 for the LCEVC base layer (%d)",
                   ret);
        close();
        return false;
      }
      ret = avcodec_open2(enc, codec, nullptr);
      if (ret < 0 && canRecon) {
        canRecon = false;
        enc->flags &= ~AV_CODEC_FLAG_RECON_FRAME;
        ret = avcodec_open2(enc, codec, nullptr);
      }
      if (ret < 0) {
        vlog.error("Cannot open libx264 for the LCEVC base layer (%d)", ret);
        close();
        return false;
      }
    }
    encRecon = canRecon && !hwBase;
    if (!openDecoder(encRecon)) {
      close();
      return false;
    }
    if (parallelPlanes && lcevcH >= 16 && lcevcW % 64 == 0)
      vlog.info("Encoding LCEVC planes in parallel");

    targetFrame = av_frame_alloc();
    baseIn = av_frame_alloc();
    baseFrame = av_frame_alloc();
    reconFrame = av_frame_alloc();
    encPkt = av_packet_alloc();
    decPkt = av_packet_alloc();
    if (!targetFrame || !baseIn || !baseFrame || !reconFrame ||
        !encPkt || !decPkt) {
      close();
      return false;
    }

    targetFrame->format = AV_PIX_FMT_YUV420P;
    targetFrame->width = lcevcW;
    targetFrame->height = lcevcH;
    if (av_frame_get_buffer(targetFrame, 32) < 0) {
      close();
      return false;
    }
    baseIn->format = AV_PIX_FMT_YUV420P;
    baseIn->width = baseW;
    baseIn->height = baseH;
    if (av_frame_get_buffer(baseIn, 32) < 0) {
      close();
      return false;
    }

    resetBuffers();
    return true;
  }

  void LcevcVideoEncoder::clearState()
  {
    std::fill(prevY.begin(), prevY.end(), 0);
    std::fill(prevU.begin(), prevU.end(), 0);
    std::fill(prevV.begin(), prevV.end(), 0);
    std::fill(curY.begin(), curY.end(), 0);
    std::fill(curU.begin(), curU.end(), 0);
    std::fill(curV.begin(), curV.end(), 0);
    std::fill(dirtyY.begin(), dirtyY.end(), 0);
    std::fill(dirtyU.begin(), dirtyU.end(), 0);
    std::fill(dirtyV.begin(), dirtyV.end(), 0);
  }

  void LcevcVideoEncoder::resetBuffers()
  {
    size_t cw = (size_t)lcevcW / 2;
    size_t ch = (size_t)lcevcH / 2;
    size_t ySize = (size_t)lcevcH * lcevcW * 2;
    size_t cSize = ch * cw * 2;
    size_t yBlocks = (size_t)(lcevcW / 8) * (lcevcH / 8);
    size_t cBlocks = (size_t)(lcevcW / 16) * (lcevcH / 16);
    size_t cAlloc = std::max(cBlocks * 4 + 64,
                             (size_t)(lcevcW / 4) * (lcevcH / 4) * 4 + 64);

    prevY.assign(ySize, 0);
    prevU.assign(cSize, 0);
    prevV.assign(cSize, 0);
    curY.assign(ySize, 0);
    curU.assign(cSize, 0);
    curV.assign(cSize, 0);
    dirtyY.assign(yBlocks * 4 + 64, 0);
    dirtyU.assign(cAlloc, 0);
    dirtyV.assign(cAlloc, 0);
    baseUPlane.assign((size_t)(baseW / 2) * (baseH / 2), 0);
    baseVPlane.assign((size_t)(baseW / 2) * (baseH / 2), 0);
    predBuf.assign((size_t)lcevcW * lcevcH * 2, 0);
    resU.assign((size_t)lcevcW * lcevcH / 2, 0);
    resV.assign((size_t)lcevcW * lcevcH / 2, 0);
    tmpBuf.assign((size_t)baseW * baseH * 2, 0);
    bs.assign((size_t)lcevcW * lcevcH * 2 + 65536, 0);
    planeBs[0].assign(bs.size(), 0);
    planeBs[1].assign((size_t)lcevcW * lcevcH / 2 + 65536, 0);
    planeBs[2].assign((size_t)lcevcW * lcevcH / 2 + 65536, 0);
    mvs.assign((size_t)gw * gh * 4, 0);
    havePrev = false;
    prevScreen = false;
  }

  void LcevcVideoEncoder::fillTarget(const VideoPicture& picture)
  {
    int pw = picture.width;
    int ph = picture.height;
    int pcw = pw / 2;
    int pch = ph / 2;
    int tw = lcevcW;
    int th = lcevcH;
    int tcw = tw / 2;
    int tch = th / 2;

    av_frame_make_writable(targetFrame);

    stripes.run(th, [&](int first, int last) {
      for (int y = first; y < last; y++) {
        uint8_t* dst = targetFrame->data[0] + (size_t)y * targetFrame->linesize[0];
        int sy = std::min(y, ph - 1);
        const uint8_t* src = picture.planes[0] + (size_t)sy * picture.strides[0];
        memcpy(dst, src, pw);
        if (pw < tw)
          memset(dst + pw, src[pw - 1], tw - pw);
      }
    });

    for (int p = 1; p < 3; p++) {
      uint8_t* dstPlane = targetFrame->data[p];
      int dstStride = targetFrame->linesize[p];
      stripes.run(tch, [&](int first, int last) {
        for (int y = first; y < last; y++) {
          uint8_t* dst = dstPlane + (size_t)y * dstStride;
          int sy = std::min(y, pch - 1);
          const uint8_t* src = picture.planes[p] + (size_t)sy * picture.strides[p];
          memcpy(dst, src, pcw);
          if (pcw < tcw)
            memset(dst + pcw, src[pcw - 1], tcw - pcw);
        }
      });
    }
  }

  bool LcevcVideoEncoder::usesTargetDirectly() const
  {
    return width == lcevcW && height == lcevcH;
  }

  void LcevcVideoEncoder::downscaleBase(const uint8_t* targetY,
                                        int targetYStride,
                                        const uint8_t* targetU,
                                        int targetUStride,
                                        const uint8_t* targetV,
                                        int targetVStride)
  {
    const int bx = baseIn->linesize[0];
    const int by = baseIn->linesize[1];
    const int bw = baseW;
    const int bh = baseH;

    av_frame_make_writable(baseIn);

    stripes.run(bh, [&](int first, int last) {
      for (int y = first; y < last; y++) {
        const uint8_t* s0 = targetY + (size_t)(2 * y) * targetYStride;
        const uint8_t* s1 = s0 + targetYStride;
        uint8_t* d = baseIn->data[0] + (size_t)y * bx;
        for (int x = 0; x < bw; x++) {
          int sum = s0[2 * x] + s0[2 * x + 1] + s1[2 * x] + s1[2 * x + 1];
          d[x] = (uint8_t)((sum + 2) >> 2);
        }
      }
    });
    const uint8_t* chroma[2] = { targetU, targetV };
    const int chromaStride[2] = { targetUStride, targetVStride };
    for (int p = 1; p < 3; p++) {
      int cw = bw / 2;
      int ch = bh / 2;
      const uint8_t* src = chroma[p - 1];
      int stride = chromaStride[p - 1];
      stripes.run(ch, [&](int first, int last) {
        for (int y = first; y < last; y++) {
          const uint8_t* s0 = src + (size_t)(2 * y) * stride;
          const uint8_t* s1 = s0 + stride;
          uint8_t* d = baseIn->data[p] + (size_t)y * by;
          for (int x = 0; x < cw; x++) {
            int sum = s0[2 * x] + s0[2 * x + 1] + s1[2 * x] + s1[2 * x + 1];
            d[x] = (uint8_t)((sum + 2) >> 2);
          }
        }
      });
    }
  }

  bool LcevcVideoEncoder::encode(const VideoPicture& picture,
                                 const VideoSettings& settings,
                                 bool forceKey, std::vector<uint8_t>* out,
                                 bool* key)
  {
    double baseCrf, lambda;
    bool screen, temporal, baseKey;
    int ret;
    int64_t n;

    if (!enc && !encHw)
      return false;
    if (!picture.planar || picture.width > lcevcW || picture.height > lcevcH)
      return false;

    out->clear();
    *key = false;

    bool direct = usesTargetDirectly() && picture.width == lcevcW &&
                  picture.height == lcevcH;
    if (!direct)
      fillTarget(picture);
    const uint8_t* targetY = direct ? picture.planes[0] : targetFrame->data[0];
    const uint8_t* targetU = direct ? picture.planes[1] : targetFrame->data[1];
    const uint8_t* targetV = direct ? picture.planes[2] : targetFrame->data[2];
    int targetYStride = direct ? picture.strides[0] : targetFrame->linesize[0];
    int targetUStride = direct ? picture.strides[1] : targetFrame->linesize[1];
    int targetVStride = direct ? picture.strides[2] : targetFrame->linesize[2];
    downscaleBase(targetY, targetYStride, targetU, targetUStride,
                  targetV, targetVStride);

    screen = detectScreen(targetY, targetYStride, lcevcW, lcevcH);
    if (screen) {
      baseCrf = std::max(30.0, std::min(50.0, settings.quality + 23.4));
      lambda = screenLambda(baseCrf);
    } else {
      baseCrf = std::max(14.0, std::min(45.0, settings.quality));
      lambda = naturalLambda(baseCrf);
    }

    AVCodecContext* baseEnc = hwBase ? encHw : enc;
    if (hwBase) {
      baseEnc->rc_max_rate = (int64_t)settings.bitrate;
      baseEnc->rc_buffer_size = (int)std::min(settings.buffer, 2e9);
      int qp = (int)lround(baseCrf) + 4;
      if (qp < 0) qp = 0;
      if (qp > 51) qp = 51;
      av_opt_set_int(baseEnc->priv_data, "qp", qp, 0);
    } else {
      av_opt_set_double(baseEnc->priv_data, "crf", baseCrf, 0);
    }
    baseIn->pts = pts++;
    baseIn->pict_type = forceKey ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
    baseIn->color_range = AVCOL_RANGE_MPEG;
    baseIn->colorspace = AVCOL_SPC_BT709;

    ret = avcodec_send_frame(baseEnc, baseIn);
    if (ret < 0) {
      vlog.error("LCEVC base encode failed (%d)", ret);
      return false;
    }
    baseBytes.clear();
    baseKey = false;
    while (true) {
      ret = avcodec_receive_packet(baseEnc, encPkt);
      if (ret == AVERROR(EAGAIN))
        break;
      if (ret < 0) {
        vlog.error("LCEVC base encode failed (%d)", ret);
        return false;
      }
      baseBytes.insert(baseBytes.end(), encPkt->data,
                       encPkt->data + encPkt->size);
      if (encPkt->flags & AV_PKT_FLAG_KEY)
        baseKey = true;
      av_packet_unref(encPkt);
    }
    if (baseBytes.empty()) {
      vlog.error("LCEVC base encoder produced no access unit");
      return false;
    }

    // The encoder can hand back its own reconstructed picture. Then the
    // decoder only has to provide the exact motion vectors, which is faster
    // with loop filtering disabled. Fall back to the decoder output if the
    // FFmpeg build or codec cannot give us the reconstruction.
    bool haveRecon = false;
    if (encRecon) {
      av_frame_unref(reconFrame);
      ret = avcodec_receive_frame(enc, reconFrame);
      if (ret >= 0 &&
          reconFrame->width == baseW && reconFrame->height == baseH &&
          (reconFrame->format == AV_PIX_FMT_YUV420P ||
           reconFrame->format == AV_PIX_FMT_YUVJ420P ||
           reconFrame->format == AV_PIX_FMT_NV12)) {
        haveRecon = true;
      } else {
        encRecon = false;
        if (!openDecoder(false)) {
          vlog.error("Cannot reopen H.264 decoder for LCEVC base");
          return false;
        }
      }
    }

    av_packet_unref(decPkt);
    if (av_new_packet(decPkt, (int)baseBytes.size()) < 0)
      return false;
    memcpy(decPkt->data, baseBytes.data(), baseBytes.size());
    ret = avcodec_send_packet(dec, decPkt);
    if (ret < 0) {
      vlog.error("LCEVC base reconstruction failed (%d)", ret);
      return false;
    }
    av_frame_unref(baseFrame);
    ret = avcodec_receive_frame(dec, baseFrame);
    if (ret < 0) {
      vlog.error("LCEVC base reconstruction produced no frame (%d)", ret);
      return false;
    }
    if (baseFrame->width != baseW || baseFrame->height != baseH ||
        (baseFrame->format != AV_PIX_FMT_YUV420P &&
         baseFrame->format != AV_PIX_FMT_YUVJ420P)) {
      vlog.error("LCEVC base reconstruction has an unexpected format");
      return false;
    }

    const uint8_t* baseY;
    const uint8_t* baseU;
    const uint8_t* baseV;
    int baseYStride, baseUStride, baseVStride;
    if (haveRecon) {
      baseYStride = reconFrame->linesize[0];
      baseY = reconFrame->data[0];
      if (reconFrame->format == AV_PIX_FMT_NV12) {
        int cw = baseW / 2, ch = baseH / 2;
        baseUStride = baseVStride = cw;
        baseU = baseUPlane.data();
        baseV = baseVPlane.data();
        for (int y = 0; y < ch; y++) {
          const uint8_t* uv =
            reconFrame->data[1] + (size_t)y * reconFrame->linesize[1];
          uint8_t* du = baseUPlane.data() + (size_t)y * cw;
          uint8_t* dv = baseVPlane.data() + (size_t)y * cw;
          for (int x = 0; x < cw; x++) {
            du[x] = uv[2 * x];
            dv[x] = uv[2 * x + 1];
          }
        }
      } else {
        baseUStride = reconFrame->linesize[1];
        baseVStride = reconFrame->linesize[2];
        baseU = reconFrame->data[1];
        baseV = reconFrame->data[2];
      }
    } else {
      baseY = baseFrame->data[0];
      baseU = baseFrame->data[1];
      baseV = baseFrame->data[2];
      baseYStride = baseFrame->linesize[0];
      baseUStride = baseFrame->linesize[1];
      baseVStride = baseFrame->linesize[2];
    }

    lcevcExtractMvs(baseFrame, mvs.data(), gw, gh);

    // The screen and natural modes store their previous picture in different
    // layouts. When the detector switches between them, this frame has to be
    // coded without temporal prediction and with zeroed reconstruction state
    // so the next one starts cleanly.
    if (havePrev && screen != prevScreen)
      clearState();
    temporal = havePrev && !baseKey && screen == prevScreen;
    bool residuals = !screen && lcevcH >= 16 && lcevcW % 64 == 0;
    if (residuals) {
      // Predict the base upscale for all three planes in parallel. The
      // enhancement blocks then only have to read the S16 residuals.
      static const int16_t k0 = -2360, k1 = 15855, k2 = 4165, k3 = -1276;
      const int bh = baseH;
      const int bch = baseH / 2;
      const int total = bh + 2 * bch;
      const uint64_t yStride = (uint64_t)lcevcW * 2;
      const uint64_t cStride = (uint64_t)lcevcW;
      const uint64_t yTargetSize = (size_t)targetYStride * lcevcH;
      const uint64_t uTargetSize = (size_t)targetUStride * (lcevcH / 2);
      const uint64_t vTargetSize = (size_t)targetVStride * (lcevcH / 2);
      const uint64_t baseYSize = (size_t)baseYStride * baseH;
      const uint64_t baseUSize = (size_t)baseUStride * (baseH / 2);
      const uint64_t baseVSize = (size_t)baseVStride * (baseH / 2);
      std::atomic<bool> ok(true);

      stripes.run(total, [&](int first, int last) {
        int y0 = first, y1 = std::min(last, bh);
        if (y0 < y1 &&
            fast::upscale_u8_residual_s16_pa_rows(
              predBuf.data(), predBuf.size(), yStride,
              baseY, baseYSize, baseYStride,
              targetY, yTargetSize, targetYStride,
              baseW, bh, k0, k1, k2, k3,
              (uint64_t)y0, (uint64_t)y1) != 0)
          ok = false;

        int u0 = std::max(first, bh) - bh;
        int u1 = std::min(last, bh + bch) - bh;
        if (u0 < u1 &&
            fast::upscale_u8_residual_s16_pa_rows(
              resU.data(), resU.size(), cStride,
              baseU, baseUSize, baseUStride,
              targetU, uTargetSize, targetUStride,
              baseW / 2, bch, k0, k1, k2, k3,
              (uint64_t)u0, (uint64_t)u1) != 0)
          ok = false;

        int v0 = std::max(first, bh + bch) - (bh + bch);
        int v1 = last - (bh + bch);
        if (v0 < v1 &&
            fast::upscale_u8_residual_s16_pa_rows(
              resV.data(), resV.size(), cStride,
              baseV, baseVSize, baseVStride,
              targetV, vTargetSize, targetVStride,
              baseW / 2, bch, k0, k1, k2, k3,
              (uint64_t)v0, (uint64_t)v1) != 0)
          ok = false;
      });

      if (ok && parallelPlanes) {
        // Three independent range-coded plane streams can be encoded at the
        // same time. A client that did not ask for them gets the classic
        // interleaved stream below.
        const int wc = lcevcW / 2;
        const int hc = lcevcH / 2;
        const bool mc = temporal && mvs.size() >= (size_t)gw * gh * 4;
        int64_t lens[3] = { -1, -1, -1 };
        std::atomic<bool> planeOk(true);

        stripes.runTasks(3, [&](int first, int last) {
          for (int plane = first; plane < last; plane++) {
            const uint8_t* resPlane;
            size_t resPlaneLen;
            const uint8_t* prev;
            uint8_t* cur;
            uint8_t* dirty;
            size_t dirtyLen;
            std::vector<uint8_t>* outBuf = &planeBs[plane];
            uint64_t w, h;
            bool chroma;
            if (plane == 0) {
              resPlane = predBuf.data();
              resPlaneLen = predBuf.size();
              prev = prevY.data();
              cur = curY.data();
              dirty = dirtyY.data();
              dirtyLen = dirtyY.size();
              w = lcevcW;
              h = lcevcH;
              chroma = false;
            } else if (plane == 1) {
              resPlane = resU.data();
              resPlaneLen = resU.size();
              prev = prevU.data();
              cur = curU.data();
              dirty = dirtyU.data();
              dirtyLen = dirtyU.size();
              w = wc;
              h = hc;
              chroma = true;
            } else {
              resPlane = resV.data();
              resPlaneLen = resV.size();
              prev = prevV.data();
              cur = curV.data();
              dirty = dirtyV.data();
              dirtyLen = dirtyV.size();
              w = wc;
              h = hc;
              chroma = true;
            }
            const uint64_t planeStride = (uint64_t)lcevcW * (chroma ? 1 : 2);
            lens[plane] = fast::lcevc_encode_plane_residuals(
              resPlane, resPlaneLen,
              prev, (size_t)planeStride * h, planeStride,
              cur, (size_t)planeStride * h, planeStride,
              w, h, 12u, (int64_t)lambda, (int64_t)16, temporal,
              mvs.data(), mvs.size(), (uint64_t)gw, (uint64_t)gh,
              mc, chroma, dirty, dirtyLen,
              outBuf->data(), outBuf->size());
            if (lens[plane] <= 0)
              planeOk = false;
          }
        });

        if (planeOk) {
          const uint64_t payload = 12u + (uint64_t)lens[0] +
                                   (uint64_t)lens[1] + (uint64_t)lens[2];
          const uint64_t totalLen = 16u + payload;
          if (totalLen <= 0xFFFFFFFFull) {
            if (bs.size() < totalLen)
              bs.resize((size_t)totalLen);
            auto put32 = [&](size_t off, uint32_t v) {
              bs[off] = (uint8_t)v;
              bs[off + 1] = (uint8_t)(v >> 8);
              bs[off + 2] = (uint8_t)(v >> 16);
              bs[off + 3] = (uint8_t)(v >> 24);
            };
            bs[0] = 'L'; bs[1] = 'F'; bs[2] = 'E'; bs[3] = '1';
            bs[4] = (uint8_t)((temporal ? 1u : 0u) |
                              (mc ? 2u : 0u) |
                              lcevcFlagParallelPlanes);
            bs[5] = 12u;
            bs[6] = 0;
            bs[7] = 0;
            put32(8, (uint32_t)payload);
            put32(12, 0);
            put32(16, (uint32_t)lens[0]);
            put32(20, (uint32_t)lens[1]);
            put32(24, (uint32_t)lens[2]);
            size_t off = lcevcParallelHeaderSize;
            for (int i = 0; i < 3; i++) {
              memcpy(bs.data() + off, planeBs[i].data(), (size_t)lens[i]);
              off += (size_t)lens[i];
            }
            n = (int64_t)totalLen;
          } else {
            n = -1;
          }
        } else {
          n = -1;
        }
        if (n < 16) {
          // Fall back to the interleaved stream on any plane failure.
          n = fast::lcevc_encode_frame_residuals(
            predBuf.data(), predBuf.size(),
            resU.data(), resU.size(), resV.data(), resV.size(),
            prevY.data(), prevY.size(), (uint64_t)lcevcW * 2,
            prevU.data(), prevU.size(), (uint64_t)lcevcW,
            prevV.data(), prevV.size(), (uint64_t)lcevcW,
            curY.data(), curY.size(), (uint64_t)lcevcW * 2,
            curU.data(), curU.size(), (uint64_t)lcevcW,
            curV.data(), curV.size(), (uint64_t)lcevcW,
            dirtyY.data(), dirtyY.size(),
            dirtyU.data(), dirtyU.size(),
            dirtyV.data(), dirtyV.size(),
            bs.data(), bs.size(),
            (uint64_t)lcevcW, (uint64_t)lcevcH,
            12u, (int64_t)lambda, (int64_t)16, temporal,
            mvs.data(), mvs.size());
        }
      } else if (ok) {
        n = fast::lcevc_encode_frame_residuals(
          predBuf.data(), predBuf.size(),
          resU.data(), resU.size(), resV.data(), resV.size(),
          prevY.data(), prevY.size(), (uint64_t)lcevcW * 2,
          prevU.data(), prevU.size(), (uint64_t)lcevcW,
          prevV.data(), prevV.size(), (uint64_t)lcevcW,
          curY.data(), curY.size(), (uint64_t)lcevcW * 2,
          curU.data(), curU.size(), (uint64_t)lcevcW,
          curV.data(), curV.size(), (uint64_t)lcevcW,
          dirtyY.data(), dirtyY.size(),
          dirtyU.data(), dirtyU.size(),
          dirtyV.data(), dirtyV.size(),
          bs.data(), bs.size(),
          (uint64_t)lcevcW, (uint64_t)lcevcH,
          12u, (int64_t)lambda, (int64_t)16, temporal,
          mvs.data(), mvs.size());
      } else {
        n = -1;
      }
      if (n < 16) {
        // The split path should never fail for encoder dimensions; keep the
        // original path as a safety net.
        n = fast::lcevc_encode_frame(
          targetY, (size_t)targetYStride * lcevcH, targetYStride,
          targetU, (size_t)targetUStride * (lcevcH / 2), targetUStride,
          targetV, (size_t)targetVStride * (lcevcH / 2), targetVStride,
          baseY, (size_t)baseYStride * baseH, baseYStride,
          baseU, (size_t)baseUStride * (baseH / 2), baseUStride,
          baseV, (size_t)baseVStride * (baseH / 2), baseVStride,
          prevY.data(), prevY.size(), (uint64_t)lcevcW * 2,
          prevU.data(), prevU.size(), (uint64_t)lcevcW,
          prevV.data(), prevV.size(), (uint64_t)lcevcW,
          curY.data(), curY.size(), (uint64_t)lcevcW * 2,
          curU.data(), curU.size(), (uint64_t)lcevcW,
          curV.data(), curV.size(), (uint64_t)lcevcW,
          dirtyY.data(), dirtyY.size(),
          dirtyU.data(), dirtyU.size(),
          dirtyV.data(), dirtyV.size(),
          predBuf.data(), predBuf.size(), tmpBuf.data(), tmpBuf.size(),
          bs.data(), bs.size(),
          (uint64_t)lcevcW, (uint64_t)lcevcH,
          12u, (int64_t)lambda, (int64_t)16, temporal,
          mvs.data(), mvs.size());
      }
    } else {
      n = fast::lcevc_encode_frame(
        targetY, (size_t)targetYStride * lcevcH, targetYStride,
        targetU, (size_t)targetUStride * (lcevcH / 2), targetUStride,
        targetV, (size_t)targetVStride * (lcevcH / 2), targetVStride,
        baseY, (size_t)baseYStride * baseH, baseYStride,
        baseU, (size_t)baseUStride * (baseH / 2), baseUStride,
        baseV, (size_t)baseVStride * (baseH / 2), baseVStride,
        prevY.data(), prevY.size(), (uint64_t)lcevcW * 2,
        prevU.data(), prevU.size(), (uint64_t)lcevcW,
        prevV.data(), prevV.size(), (uint64_t)lcevcW,
        curY.data(), curY.size(), (uint64_t)lcevcW * 2,
        curU.data(), curU.size(), (uint64_t)lcevcW,
        curV.data(), curV.size(), (uint64_t)lcevcW,
        dirtyY.data(), dirtyY.size(),
        dirtyU.data(), dirtyU.size(),
        dirtyV.data(), dirtyV.size(),
        predBuf.data(), predBuf.size(), tmpBuf.data(), tmpBuf.size(),
        bs.data(), bs.size(),
        (uint64_t)lcevcW, (uint64_t)lcevcH,
        12u, (int64_t)lambda, (int64_t)16, temporal,
        mvs.data(), mvs.size());
    }
    if (n < 16 || (size_t)n > bs.size()) {
      vlog.error("LCEVC enhancement encode failed (%lld)", (long long)n);
      return false;
    }

    lcevcBuildAccessUnit(baseBytes.data(), baseBytes.size(),
                         bs.data(), (size_t)n, out);

    std::swap(prevY, curY);
    std::swap(prevU, curU);
    std::swap(prevV, curV);
    havePrev = true;
    prevScreen = screen;
    *key = baseKey;
    return true;
  }

}

std::unique_ptr<VideoEncoder> rfb::createLcevcVideoEncoder(int width,
                                                           int height,
                                                           int fps,
                                                           bool parallelPlanes)
{
  std::unique_ptr<LcevcVideoEncoder> encoder(
    new LcevcVideoEncoder(width, height, fps, parallelPlanes));
  if (!encoder->init())
    return nullptr;
  return std::unique_ptr<VideoEncoder>(encoder.release());
}
