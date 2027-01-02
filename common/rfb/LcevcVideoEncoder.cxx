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
    LcevcVideoEncoder(int width, int height, int fps);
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
    Stripes stripes;

    AVCodecContext* enc;
    AVCodecContext* dec;
    AVFrame* targetFrame;
    AVFrame* baseIn;
    AVFrame* baseFrame;
    AVPacket* encPkt;
    AVPacket* decPkt;
    int64_t pts;

    std::vector<uint8_t> prevY, prevU, prevV;
    std::vector<uint8_t> curY, curU, curV;
    std::vector<uint8_t> dirtyY, dirtyU, dirtyV;
    std::vector<uint8_t> predBuf, tmpBuf, bs;
    std::vector<uint8_t> mvs;
    std::vector<uint8_t> baseBytes;

    bool havePrev;
    bool prevScreen;
  };

  LcevcVideoEncoder::LcevcVideoEncoder(int width_, int height_, int fps_)
    : width(width_), height(height_), fps(fps_),
      lcevcW((width_ + 63) & ~63), lcevcH((height_ + 7) & ~7),
      baseW(lcevcW / 2), baseH(lcevcH / 2),
      gw((baseW + 7) / 8), gh((baseH + 7) / 8),
      baseThreads(std::max(1, std::min(4, (int)std::thread::hardware_concurrency()))),
      enc(nullptr), dec(nullptr), targetFrame(nullptr), baseIn(nullptr),
      baseFrame(nullptr), encPkt(nullptr), decPkt(nullptr), pts(0),
      havePrev(false), prevScreen(false)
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

  void LcevcVideoEncoder::close()
  {
    if (baseIn) av_frame_free(&baseIn);
    if (targetFrame) av_frame_free(&targetFrame);
    if (baseFrame) av_frame_free(&baseFrame);
    if (encPkt) av_packet_free(&encPkt);
    if (decPkt) av_packet_free(&decPkt);
    if (enc) avcodec_free_context(&enc);
    if (dec) avcodec_free_context(&dec);
  }

  bool LcevcVideoEncoder::open()
  {
    const AVCodec* codec;
    int ret;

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
    if (ret < 0) {
      vlog.error("Cannot open libx264 for the LCEVC base layer (%d)", ret);
      close();
      return false;
    }

    codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!codec) {
      close();
      return false;
    }
    dec = avcodec_alloc_context3(codec);
    if (!dec) {
      close();
      return false;
    }
    dec->width = baseW;
    dec->height = baseH;
    dec->thread_count = baseThreads;
    dec->thread_type = baseThreads > 1 ? FF_THREAD_SLICE : 0;
    dec->flags |= AV_CODEC_FLAG_LOW_DELAY;
    dec->flags2 |= AV_CODEC_FLAG2_FAST | AV_CODEC_FLAG2_EXPORT_MVS;
    ret = avcodec_open2(dec, codec, nullptr);
    if (ret < 0) {
      vlog.error("Cannot open H.264 decoder for LCEVC base reconstruction (%d)",
                 ret);
      close();
      return false;
    }

    targetFrame = av_frame_alloc();
    baseIn = av_frame_alloc();
    baseFrame = av_frame_alloc();
    encPkt = av_packet_alloc();
    decPkt = av_packet_alloc();
    if (!targetFrame || !baseIn || !baseFrame || !encPkt || !decPkt) {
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
    predBuf.assign((size_t)lcevcW * lcevcH * 2, 0);
    tmpBuf.assign((size_t)baseW * baseH * 2, 0);
    bs.assign((size_t)lcevcW * lcevcH * 2 + 65536, 0);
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

    if (!enc)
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

    av_opt_set_double(enc->priv_data, "crf", baseCrf, 0);
    baseIn->pts = pts++;
    baseIn->pict_type = forceKey ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
    baseIn->color_range = AVCOL_RANGE_MPEG;
    baseIn->colorspace = AVCOL_SPC_BT709;

    ret = avcodec_send_frame(enc, baseIn);
    if (ret < 0) {
      vlog.error("LCEVC base encode failed (%d)", ret);
      return false;
    }
    baseBytes.clear();
    baseKey = false;
    while (true) {
      ret = avcodec_receive_packet(enc, encPkt);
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

    lcevcExtractMvs(baseFrame, mvs.data(), gw, gh);

    // The screen and natural modes store their previous picture in different
    // layouts. When the detector switches between them, this frame has to be
    // coded without temporal prediction and with zeroed reconstruction state
    // so the next one starts cleanly.
    if (havePrev && screen != prevScreen)
      clearState();
    temporal = havePrev && !baseKey && screen == prevScreen;
    n = fast::lcevc_encode_frame(
      targetY, (size_t)targetYStride * lcevcH, targetYStride,
      targetU, (size_t)targetUStride * (lcevcH / 2), targetUStride,
      targetV, (size_t)targetVStride * (lcevcH / 2), targetVStride,
      baseFrame->data[0], (size_t)baseFrame->linesize[0] * baseH,
      baseFrame->linesize[0],
      baseFrame->data[1], (size_t)baseFrame->linesize[1] * (baseH / 2),
      baseFrame->linesize[1],
      baseFrame->data[2], (size_t)baseFrame->linesize[2] * (baseH / 2),
      baseFrame->linesize[2],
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
                                                           int fps)
{
  std::unique_ptr<LcevcVideoEncoder> encoder(
    new LcevcVideoEncoder(width, height, fps));
  if (!encoder->init())
    return nullptr;
  return std::unique_ptr<VideoEncoder>(encoder.release());
}
