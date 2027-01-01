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

#include <chrono>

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
#include <rfb/LionVideoDecoder.h>
#include <rfb/PixelBuffer.h>

#include <lioncore.h>

using namespace rfb;

static core::LogWriter vlog("LionVideo");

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
    software(av_frame_alloc()), picture(nullptr)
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
}

bool VideoDecoder::supported(int codec)
{
  return findDecoder(codec) != nullptr;
}

bool VideoDecoder::fast(int codec)
{
  if (!supported(codec))
    return false;
  if (codec == videoCodecH264)
    return true;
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
#ifdef __ANDROID__
  media.close();
#endif
}

bool VideoDecoder::open(int codec_)
{
  const AVCodec* decoder;

  close();

  decoder = findDecoder(codec_);
  if (!decoder)
    return false;
  ctx = avcodec_alloc_context3(decoder);
  if (!ctx)
    return false;

  // Frame threads would hold back one picture for each thread
  ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
  ctx->thread_type = FF_THREAD_SLICE;
  ctx->thread_count = codec_ == videoCodecAV1 ? 4 : 0;

#if defined(WIN32) || defined(__APPLE__)
  if (codec_ != videoCodecAV1) {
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

bool VideoDecoder::decode(int codec_, bool key, const uint8_t* data,
                          size_t len)
{
  bool got;
  int ret;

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
      lc_nv12_to_bgrx(y + first * yStride, ySize, yStride,
                      u + uvStart, uvSize, uvStride,
                      out, dstSize, (size_t)stride * 4, w, rows);
    else
      lc_i420_to_bgrx(y + first * yStride, ySize, yStride,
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
  for (const core::Rect& changed : rects)
    decoder.draw(changed.intersect(r), pb);
  frames++;
  decodeMs += decoded - start;
  drawMs += nowMs() - decoded;
}
