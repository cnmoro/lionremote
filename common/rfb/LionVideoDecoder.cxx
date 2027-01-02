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

#include <string.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#ifdef WIN32
#include <libavutil/hwcontext_d3d11va.h>
#endif
}

#include <core/LogWriter.h>
#include <core/Region.h>
#include <core/i18n.h>

#include <rdr/InStream.h>
#include <rdr/MemInStream.h>
#include <rdr/OutStream.h>

#include <rfb/Exception.h>
#include <rfb/LcevcCommon.h>
#include <rfb/LioncoreFast.h>
#include <rfb/LionVideoDecoder.h>
#include <rfb/PixelBuffer.h>

#include <lioncore.h>

using namespace rfb;

static core::LogWriter vlog("LionVideo");

namespace rfb {

  struct LcevcDecoderState {
    int width, height;
    std::vector<uint8_t> prevY, prevU, prevV;
    std::vector<uint8_t> curY, curU, curV;
    std::vector<uint8_t> dirtyY, dirtyU, dirtyV;
    std::vector<uint8_t> outY, outU, outV;
    std::vector<uint8_t> mvs;
    AVFrame* frame;
    bool havePrev;
    bool prevScreen;

    LcevcDecoderState() : width(0), height(0), frame(av_frame_alloc()),
                          havePrev(false), prevScreen(false) {}
    ~LcevcDecoderState() { if (frame) av_frame_free(&frame); }

    void clearState() {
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

    void reset(int w, int h) {
      width = w;
      height = h;
      havePrev = false;
      prevScreen = false;
      if (frame)
        av_frame_unref(frame);
      if (w <= 0 || h <= 0) {
        prevY.clear(); prevU.clear(); prevV.clear();
        curY.clear(); curU.clear(); curV.clear();
        dirtyY.clear(); dirtyU.clear(); dirtyV.clear();
        outY.clear(); outU.clear(); outV.clear();
        mvs.clear();
        return;
      }
      int cw = w / 2, ch = h / 2;
      size_t ySize = (size_t)h * w * 2;
      size_t cSize = (size_t)ch * cw * 2;
      size_t yDirty = (size_t)(w / 8) * (h / 8) * 4 + 64;
      size_t cDirty = (size_t)(w / 4) * (h / 4) * 4 + 64;
      prevY.assign(ySize, 0);
      prevU.assign(cSize, 0);
      prevV.assign(cSize, 0);
      curY.assign(ySize, 0);
      curU.assign(cSize, 0);
      curV.assign(cSize, 0);
      dirtyY.assign(yDirty, 0);
      dirtyU.assign(cDirty, 0);
      dirtyV.assign(cDirty, 0);
      outY.assign((size_t)w * h, 0);
      outU.assign((size_t)cw * ch, 0);
      outV.assign((size_t)cw * ch, 0);
      int gw = (cw + 7) / 8, gh = (ch + 7) / 8;
      mvs.assign((size_t)gw * gh * 4, 0);
    }
  };

}

static const size_t headerSize = 12;

static AVCodecID codecId(int codec)
{
  switch (codec) {
  case videoCodecH264: return AV_CODEC_ID_H264;
  case videoCodecHEVC: return AV_CODEC_ID_HEVC;
  case videoCodecAV1:  return AV_CODEC_ID_AV1;
  }
  return AV_CODEC_ID_NONE;
}

static const AVCodec* findDecoder(int codec)
{
  // FFmpeg's own AV1 decoder only works with hardware
  if (codec == videoCodecAV1)
    return avcodec_find_decoder_by_name("libdav1d");
  return avcodec_find_decoder(codecId(codec));
}

#if defined(WIN32) || defined(__APPLE__)
#ifdef WIN32
static const AVHWDeviceType hwDevice = AV_HWDEVICE_TYPE_D3D11VA;
static const AVPixelFormat hwFormat = AV_PIX_FMT_D3D11;
#else
static const AVHWDeviceType hwDevice = AV_HWDEVICE_TYPE_VIDEOTOOLBOX;
static const AVPixelFormat hwFormat = AV_PIX_FMT_VIDEOTOOLBOX;
#endif

#ifdef WIN32
static bool hasHevc(AVBufferRef* device)
{
  static const GUID main = { 0x5b11d51b, 0x2f4c, 0x4452,
    { 0xbc, 0xc3, 0x09, 0xf2, 0xa1, 0x16, 0x0c, 0xc0 } };
  AVD3D11VADeviceContext* d3d = (AVD3D11VADeviceContext*)
    ((AVHWDeviceContext*)device->data)->hwctx;
  BOOL supported = FALSE;

  return d3d->video_device->CheckVideoDecoderFormat(
           &main, DXGI_FORMAT_NV12, &supported) == S_OK && supported;
}
#endif

static AVPixelFormat chooseFormat(AVCodecContext*, const AVPixelFormat* list)
{
  const AVPixelFormat* format;

  for (format = list; *format != AV_PIX_FMT_NONE; format++) {
    if (*format == hwFormat)
      return *format;
  }
  // Software formats are always last
  return format[-1];
}
#endif

VideoDecoder::VideoDecoder()
  : codec(-1), ctx(nullptr), device(nullptr), packet(av_packet_alloc()),
    frame(av_frame_alloc()), incoming(av_frame_alloc()),
    software(av_frame_alloc()), picture(nullptr), lcevc(new LcevcDecoderState())
{
}

VideoDecoder::~VideoDecoder()
{
  close();
  av_buffer_unref(&device);
  av_packet_free(&packet);
  av_frame_free(&frame);
  av_frame_free(&incoming);
  av_frame_free(&software);
  delete lcevc;
}

bool VideoDecoder::supported(int codec)
{
  if (codec == videoCodecLCEVC)
    return findDecoder(videoCodecH264) != nullptr;
  return findDecoder(codec) != nullptr;
}

bool VideoDecoder::fast(int codec)
{
  if (!supported(codec))
    return false;
  if (codec == videoCodecH264)
    return true;
  if (codec == videoCodecLCEVC)
    return false;
#ifdef __ANDROID__
  return MediaCodecDecoder::available(codec);
#endif
#if defined(WIN32) || defined(__APPLE__)
  if (codec == videoCodecHEVC) {
    AVBufferRef* test = nullptr;
    bool ok = av_hwdevice_ctx_create(&test, hwDevice, nullptr,
                                     nullptr, 0) >= 0;
#ifdef WIN32
    // Not every GPU has an HEVC decoder
    ok = ok && hasHevc(test);
#endif
    av_buffer_unref(&test);
    return ok;
  }
#endif
  return false;
}

void VideoDecoder::close()
{
  picture = nullptr;
  av_frame_unref(frame);
  av_frame_unref(software);
  avcodec_free_context(&ctx);
  codec = -1;
  lcevc->reset(0, 0);
#ifdef __ANDROID__
  media.close();
#endif
}

bool VideoDecoder::open(int codec_)
{
  const AVCodec* decoder;
  bool lcevcCodec = codec_ == videoCodecLCEVC;
  int baseCodec = lcevcCodec ? videoCodecH264 : codec_;

  close();

  decoder = findDecoder(baseCodec);
  if (!decoder)
    return false;
  ctx = avcodec_alloc_context3(decoder);
  if (!ctx)
    return false;

  // Frame threads would hold back one picture for each thread
  ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
  if (lcevcCodec) {
    // Slice threads decode the base layer faster without adding a frame of
    // latency. The enhancement still needs the exact motion vectors.
    int threads = std::max(1, std::min(4, (int)std::thread::hardware_concurrency()));
    ctx->thread_type = threads > 1 ? FF_THREAD_SLICE : 0;
    ctx->thread_count = threads;
    ctx->flags2 |= AV_CODEC_FLAG2_FAST | AV_CODEC_FLAG2_EXPORT_MVS;
  } else {
    ctx->thread_type = FF_THREAD_SLICE;
    ctx->thread_count = codec_ == videoCodecAV1 ? 4 : 0;
  }

#if defined(WIN32) || defined(__APPLE__)
  if (codec_ != videoCodecAV1 && !lcevcCodec) {
    if (!device)
      av_hwdevice_ctx_create(&device, hwDevice, nullptr, nullptr, 0);
    if (device) {
      ctx->hw_device_ctx = av_buffer_ref(device);
      ctx->get_format = chooseFormat;
    }
  }
#endif

  if (avcodec_open2(ctx, decoder, nullptr) < 0) {
    avcodec_free_context(&ctx);
    return false;
  }

  codec = codec_;
  vlog.info(_("Receiving %s video"), videoCodecName(codec));
  return true;
}

#ifdef __ANDROID__
bool VideoDecoder::pictureSize(int codec, const uint8_t* data, size_t len,
                               int* width, int* height)
{
  AVCodecParserContext* parser = av_parser_init(codecId(codec));
  AVCodecContext* ctx = avcodec_alloc_context3(findDecoder(codec));
  std::vector<uint8_t> padded(data, data + len);
  uint8_t* out;
  int size;

  *width = *height = 0;
  if (parser && ctx) {
    padded.resize(len + AV_INPUT_BUFFER_PADDING_SIZE);
    parser->flags |= PARSER_FLAG_COMPLETE_FRAMES;
    av_parser_parse2(parser, ctx, &out, &size, padded.data(), len,
                     AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
    *width = parser->width;
    *height = parser->height;
  }
  avcodec_free_context(&ctx);
  av_parser_close(parser);
  return *width > 0 && *height > 0;
}

bool VideoDecoder::hardware(int codec_, bool key, const uint8_t* data,
                            size_t len, bool* ok)
{
  bool first = false;

  if (!MediaCodecDecoder::available(codec_))
    return false;
  // Already decoding this in software
  if (ctx && codec_ == codec && !key)
    return false;

  if (key) {
    int width, height;
    if (!pictureSize(codec_, data, len, &width, &height))
      return false;
    if (!media.isOpen() || codec_ != codec ||
        width != media.width() || height != media.height()) {
      close();
      if (!media.open(codec_, width, height, data, len)) {
        MediaCodecDecoder::giveUp(codec_);
        return false;
      }
      codec = codec_;
      first = true;
    }
  } else if (!media.isOpen() || codec_ != codec) {
    return false;
  }

  *ok = media.decode(data, len);
  if (!*ok) {
    close();
    MediaCodecDecoder::giveUp(codec_);
    // Software can take over, but only from a key frame on
    return !(first || key);
  }

  const MediaCodecDecoder::Picture& p = media.picture();
  av_frame_unref(frame);
  frame->format = p.v ? AV_PIX_FMT_YUV420P : AV_PIX_FMT_NV12;
  frame->width = p.width;
  frame->height = p.height;
  frame->data[0] = (uint8_t*)p.y;
  frame->data[1] = (uint8_t*)p.u;
  frame->data[2] = (uint8_t*)p.v;
  frame->linesize[0] = p.yStride;
  frame->linesize[1] = frame->linesize[2] = p.uvStride;
  picture = frame;
  return true;
}
#endif

bool VideoDecoder::decodeLcevc(bool key, const uint8_t* data, size_t len)
{
  const uint8_t *base, *enh;
  size_t baseLen, enhLen;
  int ret;
  bool got;

  if (codec != videoCodecLCEVC) {
    if (!key || !open(videoCodecLCEVC))
      return false;
  }
  if (!lcevcParseAccessUnit(data, len, &base, &baseLen, &enh, &enhLen))
    return false;

  if (av_new_packet(packet, (int)baseLen) < 0)
    return false;
  memcpy(packet->data, base, baseLen);
  if (key)
    packet->flags |= AV_PKT_FLAG_KEY;
  ret = avcodec_send_packet(ctx, packet);
  av_packet_unref(packet);
  if (ret < 0)
    return false;

  got = false;
  while (avcodec_receive_frame(ctx, incoming) >= 0) {
    got = true;
    av_frame_unref(frame);
    av_frame_move_ref(frame, incoming);
  }
  if (!got)
    return false;

  if (frame->width <= 0 || frame->height <= 0 ||
      frame->width * 2 < 8 || frame->height * 2 < 8 ||
      (frame->width * 2) % 8 != 0 || (frame->height * 2) % 8 != 0 ||
      (frame->format != AV_PIX_FMT_YUV420P &&
       frame->format != AV_PIX_FMT_YUVJ420P)) {
    vlog.error(_("Unexpected base picture in LCEVC video"));
    return false;
  }

  int w = frame->width * 2;
  int h = frame->height * 2;
  int cw = w / 2;
  int ch = h / 2;
  if (lcevc->width != w || lcevc->height != h)
    lcevc->reset(w, h);

  bool screen = enhLen >= 6 && (enh[4] & 4u) != 0u;
  if (lcevc->havePrev && screen != lcevc->prevScreen)
    lcevc->clearState();

  lcevcExtractMvs(frame, lcevc->mvs.data(), (cw + 7) / 8, (ch + 7) / 8);

  const size_t yBaseSize = (size_t)frame->linesize[0] * frame->height;
  const size_t uBaseSize = (size_t)frame->linesize[1] * (frame->height / 2);
  const size_t vBaseSize = (size_t)frame->linesize[2] * (frame->height / 2);
  bool parallelPlanes = enhLen >= lcevcParallelHeaderSize &&
                        enh[0] == 'L' && enh[1] == 'F' &&
                        enh[2] == 'E' && enh[3] == '1' &&
                        (enh[4] & lcevcFlagParallelPlanes) != 0;
  if (parallelPlanes) {
    const uint32_t payload = lcevcGetU32(enh + 8);
    const uint32_t yLen = lcevcGetU32(enh + 16);
    const uint32_t uLen = lcevcGetU32(enh + 20);
    const uint32_t vLen = lcevcGetU32(enh + 24);
    const uint32_t flags = enh[4];
    const uint32_t qshift = enh[5];
    const bool temporal = (flags & 1u) != 0;
    const bool mc = (flags & 2u) != 0;
    const int gw = (cw + 7) / 8;
    const int gh = (ch + 7) / 8;
    bool bad = yLen == 0 || uLen == 0 || vLen == 0 ||
               payload < 12u || payload > enhLen - 16 ||
               12u + (uint64_t)yLen + uLen + vLen != payload ||
               (flags & 4u) != 0 || qshift < 1 || qshift > 20 ||
               w % 64 != 0 || h < 16 ||
               (mc && lcevc->mvs.size() < (size_t)gw * gh * 4);
    if (!bad) {
      const uint8_t* pY = enh + lcevcParallelHeaderSize;
      const uint8_t* pU = pY + yLen;
      const uint8_t* pV = pU + uLen;
      const uint64_t yStride = (uint64_t)w * 2;
      const uint64_t cStride = (uint64_t)w;
      const int pw = w / 2;
      const int ph = h / 2;
      std::atomic<bool> ok(true);
      stripes.runTasks(3, [&](int first, int last) {
        for (int plane = first; plane < last; plane++) {
          int32_t r;
          if (plane == 0) {
            r = fast::lcevc_decode_plane_residuals(
              pY, yLen,
              lcevc->prevY.data(), lcevc->prevY.size(), yStride,
              lcevc->curY.data(), lcevc->curY.size(), yStride,
              (uint64_t)w, (uint64_t)h, qshift, temporal,
              lcevc->mvs.data(), lcevc->mvs.size(), (uint64_t)gw,
              (uint64_t)gh, mc, false,
              lcevc->dirtyY.data(), lcevc->dirtyY.size());
          } else if (plane == 1) {
            r = fast::lcevc_decode_plane_residuals(
              pU, uLen,
              lcevc->prevU.data(), lcevc->prevU.size(), cStride,
              lcevc->curU.data(), lcevc->curU.size(), cStride,
              (uint64_t)pw, (uint64_t)ph, qshift, temporal,
              lcevc->mvs.data(), lcevc->mvs.size(), (uint64_t)gw,
              (uint64_t)gh, mc, true,
              lcevc->dirtyU.data(), lcevc->dirtyU.size());
          } else {
            r = fast::lcevc_decode_plane_residuals(
              pV, vLen,
              lcevc->prevV.data(), lcevc->prevV.size(), cStride,
              lcevc->curV.data(), lcevc->curV.size(), cStride,
              (uint64_t)pw, (uint64_t)ph, qshift, temporal,
              lcevc->mvs.data(), lcevc->mvs.size(), (uint64_t)gw,
              (uint64_t)gh, mc, true,
              lcevc->dirtyV.data(), lcevc->dirtyV.size());
          }
          if (r != 0)
            ok = false;
        }
      });
      if (!ok)
        bad = true;
    }
    if (bad) {
      vlog.error(_("LCEVC parallel enhancement decode failed"));
      return false;
    }
    ret = 1;
  } else {
    ret = fast::lcevc_decode_frame_prepare(
      frame->data[0], yBaseSize, frame->linesize[0],
      frame->data[1], uBaseSize, frame->linesize[1],
      frame->data[2], vBaseSize, frame->linesize[2],
      lcevc->prevY.data(), lcevc->prevY.size(), (uint64_t)w * 2,
      lcevc->prevU.data(), lcevc->prevU.size(), (uint64_t)w,
      lcevc->prevV.data(), lcevc->prevV.size(), (uint64_t)w,
      lcevc->curY.data(), lcevc->curY.size(), (uint64_t)w * 2,
      lcevc->curU.data(), lcevc->curU.size(), (uint64_t)w,
      lcevc->curV.data(), lcevc->curV.size(), (uint64_t)w,
      lcevc->dirtyY.data(), lcevc->dirtyY.size(),
      lcevc->dirtyU.data(), lcevc->dirtyU.size(),
      lcevc->dirtyV.data(), lcevc->dirtyV.size(),
      lcevc->outY.data(), lcevc->outY.size(), (uint64_t)w,
      lcevc->outU.data(), lcevc->outU.size(), (uint64_t)cw,
      lcevc->outV.data(), lcevc->outV.size(), (uint64_t)cw,
      enh, enhLen, (uint64_t)w, (uint64_t)h,
      lcevc->mvs.data(), lcevc->mvs.size());
    if (ret < 0) {
      vlog.error(_("LCEVC enhancement decode failed (%d)"), ret);
      return false;
    }
  }
  if (ret == 1) {
    // Natural mode: the upscale and residual add are independent per row and
    // plane, so spread all three planes over the worker threads in one pass.
    static const int16_t k0 = -2360, k1 = 15855, k2 = 4165, k3 = -1276;
    const int bw = w / 2;
    const int bh = h / 2;
    const int bcw = w / 4;
    const int bch = h / 4;
    const int total = bh + 2 * bch;
    std::atomic<bool> ok(true);
    stripes.run(total, [&](int first, int last) {
      int y0 = first, y1 = std::min(last, bh);
      if (y0 < y1 &&
          fast::enhance_2d_rows(
            lcevc->outY.data(), lcevc->outY.size(), (uint64_t)w,
            frame->data[0], yBaseSize, frame->linesize[0],
            lcevc->curY.data(), lcevc->curY.size(), (uint64_t)w * 2,
            bw, bh, k0, k1, k2, k3, true,
            (uint64_t)y0, (uint64_t)y1) != 0)
        ok = false;

      int u0 = std::max(first, bh) - bh;
      int u1 = std::min(last, bh + bch) - bh;
      if (u0 < u1 &&
          fast::enhance_2d_rows(
            lcevc->outU.data(), lcevc->outU.size(), (uint64_t)cw,
            frame->data[1], uBaseSize, frame->linesize[1],
            lcevc->curU.data(), lcevc->curU.size(), (uint64_t)w,
            bcw, bch, k0, k1, k2, k3, true,
            (uint64_t)u0, (uint64_t)u1) != 0)
        ok = false;

      int v0 = std::max(first, bh + bch) - (bh + bch);
      int v1 = last - (bh + bch);
      if (v0 < v1 &&
          fast::enhance_2d_rows(
            lcevc->outV.data(), lcevc->outV.size(), (uint64_t)cw,
            frame->data[2], vBaseSize, frame->linesize[2],
            lcevc->curV.data(), lcevc->curV.size(), (uint64_t)w,
            bcw, bch, k0, k1, k2, k3, true,
            (uint64_t)v0, (uint64_t)v1) != 0)
        ok = false;
    });
    if (!ok) {
      vlog.error(_("LCEVC enhancement decode failed"));
      return false;
    }
  }

  std::swap(lcevc->prevY, lcevc->curY);
  std::swap(lcevc->prevU, lcevc->curU);
  std::swap(lcevc->prevV, lcevc->curV);
  lcevc->havePrev = true;
  lcevc->prevScreen = screen;

  av_frame_unref(lcevc->frame);
  lcevc->frame->format = AV_PIX_FMT_YUV420P;
  lcevc->frame->width = w;
  lcevc->frame->height = h;
  lcevc->frame->data[0] = lcevc->outY.data();
  lcevc->frame->data[1] = lcevc->outU.data();
  lcevc->frame->data[2] = lcevc->outV.data();
  lcevc->frame->linesize[0] = w;
  lcevc->frame->linesize[1] = cw;
  lcevc->frame->linesize[2] = cw;
  picture = lcevc->frame;
  return true;
}

bool VideoDecoder::decode(int codec_, bool key, const uint8_t* data,
                          size_t len)
{
  bool got;
  int ret;

  if (codec_ == videoCodecLCEVC)
    return decodeLcevc(key, data, len);

#ifdef __ANDROID__
  bool ok;
  if (hardware(codec_, key, data, len, &ok))
    return ok;
  if (!ctx)
    codec = -1;
#endif

  if (codec_ != codec) {
    if (!key || !open(codec_))
      return false;
  }

  if (av_new_packet(packet, len) < 0)
    return false;
  memcpy(packet->data, data, len);
  if (key)
    packet->flags |= AV_PKT_FLAG_KEY;
  ret = avcodec_send_packet(ctx, packet);
  av_packet_unref(packet);
  if (ret < 0)
    return false;

  got = false;
  // A failed receive also clears the frame it was given
  while (avcodec_receive_frame(ctx, incoming) >= 0) {
    got = true;
    av_frame_unref(frame);
    av_frame_move_ref(frame, incoming);
  }
  if (!got)
    return false;
  picture = frame;

  if (frame->hw_frames_ctx != nullptr) {
    av_frame_unref(software);
    if (av_hwframe_transfer_data(software, frame, 0) < 0)
      return false;
    picture = software;
  }

  switch (picture->format) {
  case AV_PIX_FMT_YUV420P:
  case AV_PIX_FMT_YUVJ420P:
  case AV_PIX_FMT_NV12:
    return true;
  }
  vlog.error(_("Unexpected video pixel format"));
  picture = nullptr;
  return false;
}

bool VideoDecoder::presentYuv(ModifiablePixelBuffer* pb,
                              const std::vector<core::Rect>& rects)
{
  std::vector<core::Rect> clipped;

  if (!picture ||
      (picture->format != AV_PIX_FMT_YUV420P &&
       picture->format != AV_PIX_FMT_YUVJ420P))
    return false;
  core::Rect bounds(0, 0, std::min(picture->width, pb->width()),
                    std::min(picture->height, pb->height()));
  for (const core::Rect& r : rects) {
    core::Rect part = r.intersect(bounds);
    if (!part.is_empty())
      clipped.push_back(part);
  }
  if (clipped.empty())
    return true;
  return pb->presentVideoYuv(picture->data[0], picture->linesize[0],
                             picture->data[1], picture->linesize[1],
                             picture->data[2], picture->linesize[2],
                             picture->width, picture->height,
                             clipped.data(), (int)clipped.size());
}

void VideoDecoder::draw(const core::Rect& r_, ModifiablePixelBuffer* pb)
{
  static const PixelFormat bgrx(32, 24, false, true, 255, 255, 255, 16, 8, 0);

  core::Rect r, even;
  const uint8_t *y, *u, *v;
  size_t yStride, uvStride, step, w, h, chroma;
  uint8_t* dst;
  int stride;
  bool direct;

  if (!picture)
    return;
  r = r_.intersect(pb->getRect());
  r = r.intersect({0, 0, picture->width, picture->height});
  if (r.is_empty())
    return;

  // Chroma covers 2x2 pixels, so start on an even one
  even = r;
  even.tl.x &= ~1;
  even.tl.y &= ~1;
  even.br.x = (even.br.x + 1) & ~1;
  w = even.width();
  h = even.height();

  yStride = picture->linesize[0];
  uvStride = picture->linesize[1];
  step = picture->format == AV_PIX_FMT_NV12 ? 2 : 1;
  y = picture->data[0] + even.tl.y * yStride + even.tl.x;
  chroma = (even.tl.y / 2) * uvStride + (even.tl.x / 2) * step;
  u = picture->data[1] + chroma;
  v = step == 2 ? nullptr : picture->data[2] + chroma;

  direct = pb->getPF() == bgrx && even == r;
  if (direct) {
    dst = pb->getBufferRW(r, &stride);
  } else {
    line.resize(w * h * 4);
    dst = line.data();
    stride = w;
  }

  stripes.run(h, [&](int first, int last) {
    size_t rows = last - first;
    size_t ySize = yStride * (rows - 1) + w;
    size_t uvSize = uvStride * ((rows + 1) / 2 - 1) + w / 2 * step;
    size_t dstSize = ((size_t)stride * (rows - 1) + w) * 4;
    uint8_t* out = dst + (size_t)stride * 4 * first;
    size_t uvStart = first / 2 * uvStride;
    if (step == 2)
      fast::nv12_to_bgrx(y + first * yStride, ySize, yStride,
                      u + uvStart, uvSize, uvStride,
                      out, dstSize, (size_t)stride * 4, w, rows);
    else
      fast::i420_to_bgrx(y + first * yStride, ySize, yStride,
                      u + uvStart, uvSize, v + uvStart, uvSize, uvStride,
                      out, dstSize, (size_t)stride * 4, w, rows);
    if (blood_last_trap_code() != 0)
      vlog.error("Colour conversion failed: %s", blood_last_trap_msg());
  });

  if (direct) {
    pb->commitBufferRW(r);
  } else {
    size_t skip = (r.tl.y - even.tl.y) * w + (r.tl.x - even.tl.x);
    pb->imageRect(bgrx, r, line.data() + skip * 4, w);
  }
}

static double nowMs()
{
  using namespace std::chrono;
  return duration<double, std::milli>(
    steady_clock::now().time_since_epoch()).count();
}

LionVideoDecoder::LionVideoDecoder()
  : Decoder(DecoderOrdered), frames(0), decodeMs(0), drawMs(0)
{
}

LionVideoDecoder::~LionVideoDecoder()
{
  if (frames > 0)
    vlog.info(_("%u video frames, on average %.1f ms to decode and %.1f ms "
                "to draw"), frames, decodeMs / frames, drawMs / frames);
}

bool LionVideoDecoder::readRect(const core::Rect& /*r*/, rdr::InStream* is,
                                const ServerParams& /*server*/,
                                rdr::OutStream* os)
{
  uint8_t codec, frameFlags;
  uint16_t rects;
  uint32_t number, length;

  if (!is->hasData(headerSize))
    return false;
  is->setRestorePoint();

  codec = is->readU8();
  frameFlags = is->readU8();
  rects = is->readU16();
  number = is->readU32();
  length = is->readU32();
  if (codec >= videoCodecMax || rects > videoMaxRects ||
      length > videoMaxFrameBytes)
    throw protocol_error(_("Invalid video frame"));

  if (!is->hasDataOrRestore((size_t)rects * 8 + length))
    return false;
  is->clearRestorePoint();

  os->writeU8(codec);
  os->writeU8(frameFlags);
  os->writeU16(rects);
  os->writeU32(number);
  os->writeU32(length);
  os->copyBytes(is, (size_t)rects * 8 + length);
  return true;
}

static std::vector<core::Rect> readRects(rdr::MemInStream* is, int count)
{
  std::vector<core::Rect> rects;

  while (count--) {
    int x = is->readU16();
    int y = is->readU16();
    int w = is->readU16();
    int h = is->readU16();
    rects.push_back({x, y, x + w, y + h});
  }
  return rects;
}

void LionVideoDecoder::getAffectedRegion(const core::Rect& rect,
                                         const uint8_t* buffer,
                                         size_t buflen,
                                         const ServerParams& /*server*/,
                                         core::Region* region)
{
  rdr::MemInStream is(buffer, buflen);
  int count;

  is.skip(2);
  count = is.readU16();
  is.skip(8);
  region->clear();
  for (const core::Rect& r : readRects(&is, count))
    region->assign_union(r.intersect(rect));
}

void LionVideoDecoder::decodeRect(const core::Rect& r, const uint8_t* buffer,
                                  size_t buflen,
                                  const ServerParams& /*server*/,
                                  ModifiablePixelBuffer* pb)
{
  rdr::MemInStream is(buffer, buflen);
  std::vector<core::Rect> rects;
  uint8_t codec, frameFlags;
  uint16_t count;
  uint32_t length;
  double start, decoded;

  codec = is.readU8();
  frameFlags = is.readU8();
  count = is.readU16();
  is.skip(4);
  length = is.readU32();
  rects = readRects(&is, count);

  start = nowMs();
  if (!decoder.decode(codec, frameFlags & videoFlagKey, is.getptr(length), length))
    throw std::runtime_error(_("Failed to decode video"));
  decoded = nowMs();
  if (!decoder.presentYuv(pb, rects)) {
    for (const core::Rect& changed : rects)
      decoder.draw(changed.intersect(r), pb);
    // The connection thread does not wait for LCEVC anymore. If the GPU
    // presentation was refused after all, make sure the CPU picture is
    // still shown without waiting for another video frame.
    if (codec == videoCodecLCEVC)
      pb->videoFrameReady();
  }
  frames++;
  decodeMs += decoded - start;
  drawMs += nowMs() - decoded;
}
