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

#include <string.h>

#include <mutex>

#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>

#include <core/LogWriter.h>

#include <rfb/MediaCodecDecoder.h>
#include <rfb/VideoProtocol.h>

using namespace rfb;

static core::LogWriter vlog("MediaCodec");

static std::mutex hardwareLock;
static std::string hardware[videoCodecMax];

// From MediaCodecInfo.CodecCapabilities
static const int colourPlanar = 19;
static const int colourSemiPlanar = 21;
static const int colourFlexible = 0x7f420888;

void MediaCodecDecoder::setHardware(int codec, const char* name)
{
  std::lock_guard<std::mutex> lock(hardwareLock);
  if (codec >= 0 && codec < videoCodecMax)
    hardware[codec] = name;
}

bool MediaCodecDecoder::available(int codec)
{
  std::lock_guard<std::mutex> lock(hardwareLock);
  return codec >= 0 && codec < videoCodecMax && !hardware[codec].empty();
}

void MediaCodecDecoder::giveUp(int codec)
{
  vlog.error("The hardware decoder doesn't work, not using it any more");
  setHardware(codec, "");
}

MediaCodecDecoder::MediaCodecDecoder()
  : mc(nullptr), codec(-1), codedWidth(0), codedHeight(0),
    haveFormat(false), cropLeft(0), cropTop(0), cropRight(0),
    cropBottom(0), held(-1), inputs(0), late(0)
{
  memset(planes, 0, sizeof(planes));
  memset(&current, 0, sizeof(current));
}

MediaCodecDecoder::~MediaCodecDecoder()
{
  close();
}

void MediaCodecDecoder::close()
{
  memset(&current, 0, sizeof(current));
  if (!mc)
    return;
  if (late)
    vlog.info("%u of %u pictures were late", late, inputs);
  if (held >= 0)
    AMediaCodec_releaseOutputBuffer(mc, held, false);
  held = -1;
  AMediaCodec_stop(mc);
  AMediaCodec_delete(mc);
  mc = nullptr;
}

// The parameter sets are what comes before the first slice
static size_t parameterSets(int codec, const uint8_t* data, size_t len)
{
  for (size_t i = 0; i + 4 < len; i++) {
    if (data[i] != 0 || data[i + 1] != 0 || data[i + 2] != 1)
      continue;
    int type = codec == videoCodecH264 ? data[i + 3] & 0x1f :
                                         (data[i + 3] >> 1) & 0x3f;
    if (codec == videoCodecH264 ? type >= 1 && type <= 5 : type < 32)
      return i > 0 && data[i - 1] == 0 ? i - 1 : i;
    i += 3;
  }
  return 0;
}

AMediaCodec* MediaCodecDecoder::start(int codec, int width, int height,
                                      const uint8_t* data, size_t len,
                                      ANativeWindow* window)
{
  std::string name;
  size_t sets = parameterSets(codec, data, len);

  {
    std::lock_guard<std::mutex> lock(hardwareLock);
    name = hardware[codec];
  }
  if (name.empty())
    return nullptr;

  // Not every decoder takes what it doesn't know well
  for (bool tuned : { true, false }) {
    AMediaCodec* mc = AMediaCodec_createCodecByName(name.c_str());
    AMediaFormat* format;
    media_status_t status;

    if (!mc)
      return nullptr;
    format = AMediaFormat_new();
    AMediaFormat_setString(format, AMEDIAFORMAT_KEY_MIME,
                           codec == videoCodecH264 ? "video/avc" :
                                                     "video/hevc");
    AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_WIDTH, width);
    AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_HEIGHT, height);
    if (!window)
      AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_COLOR_FORMAT,
                            colourFlexible);
    AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_MAX_INPUT_SIZE,
                          width * height * 3 / 2 + 65536);
    if (sets > 0)
      AMediaFormat_setBuffer(format, "csd-0", data, sets);
    // BT.709 with the limited range, as VideoEncoder says as well
    AMediaFormat_setInt32(format, "color-standard", 1);
    AMediaFormat_setInt32(format, "color-range", 2);
    AMediaFormat_setInt32(format, "color-transfer", 3);
    if (tuned) {
      // Give out pictures without waiting for more. The first is the
      // official one, since Android 11, the rest are what it was called
      // before.
      for (const char* key : {
             "low-latency",
             "vendor.qti-ext-dec-low-latency.enable",
             "vendor.qti-ext-dec-picture-order.enable",
             "vendor.rtc-ext-dec-low-latency.enable",
             "vendor.low-latency.enable",
             "vendor.hisi-ext-low-latency-video-dec.video-scene-for-low-latency-req" })
        AMediaFormat_setInt32(format, key, 1);
      AMediaFormat_setInt32(format, "priority", 0);
      // Faster than needed, as each picture should be ready soon
      AMediaFormat_setInt32(format, "operating-rate", 240);
    }

    status = AMediaCodec_configure(mc, format, window, nullptr, 0);
    if (status == AMEDIA_OK)
      status = AMediaCodec_start(mc);
    AMediaFormat_delete(format);
    if (status == AMEDIA_OK) {
      vlog.info("Using %s for %dx%d%s", name.c_str(), width, height,
                window ? ", without copies" : "");
      return mc;
    }
    vlog.error("Failed to start %s: %d", name.c_str(), (int)status);
    AMediaCodec_delete(mc);
  }
  return nullptr;
}

bool MediaCodecDecoder::open(int codec_, int width, int height,
                             const uint8_t* data, size_t len)
{
  close();
  mc = start(codec_, width, height, data, len, nullptr);
  if (!mc)
    return false;
  codec = codec_;
  codedWidth = width;
  codedHeight = height;
  haveFormat = false;
  inputs = late = 0;
  return true;
}

// MediaImage2 in VideoAPI.h of Android, which is how newer decoders describe
// what they call a flexible format
struct ImageData {
  uint32_t type, count, width, height, bits, allocatedBits;
  struct {
    uint32_t offset;
    int32_t step, stride;
    uint32_t subX, subY;
  } planes[4];
};

bool MediaCodecDecoder::readFormat()
{
  AMediaFormat* format = AMediaCodec_getOutputFormat(mc);
  int w = codedWidth, h = codedHeight, colour = 0, stride, sliceHeight;
  void* data;
  size_t size;
  bool ok = true;

  AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_WIDTH, &w);
  AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_HEIGHT, &h);
  stride = w;
  sliceHeight = h;
  AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_COLOR_FORMAT, &colour);
  AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_STRIDE, &stride);
  AMediaFormat_getInt32(format, "slice-height", &sliceHeight);
  if (stride < w)
    stride = w;
  if (sliceHeight < h)
    sliceHeight = h;
  if (!AMediaFormat_getRect(format, "crop", &cropLeft, &cropTop,
                            &cropRight, &cropBottom)) {
    cropLeft = cropTop = 0;
    cropRight = w - 1;
    cropBottom = h - 1;
  }

  planes[0] = { 0, (size_t)stride, 1 };
  if (AMediaFormat_getBuffer(format, "image-data", &data, &size) &&
      size >= sizeof(ImageData)) {
    ImageData image;
    memcpy(&image, data, sizeof(image));
    ok = image.type == 1 && image.count >= 3 && image.allocatedBits == 8;
    for (int i = 0; ok && i < 3; i++) {
      planes[i] = { image.planes[i].offset, (size_t)image.planes[i].stride,
                    (size_t)image.planes[i].step };
      ok = image.planes[i].stride > 0 && image.planes[i].step > 0 &&
           image.planes[i].subX == (i ? 2u : 1u) &&
           image.planes[i].subY == (i ? 2u : 1u);
    }
    // Either three planes, or the chroma together in one
    ok = ok && planes[0].step == 1 && planes[1].step == planes[2].step &&
         planes[1].stride == planes[2].stride &&
         (planes[1].step == 1 ||
          (planes[1].step == 2 &&
           (planes[2].offset == planes[1].offset + 1 ||
            planes[1].offset == planes[2].offset + 1)));
  } else if (colour == colourPlanar) {
    size_t chroma = (stride + 1) / 2;
    planes[1] = { (size_t)stride * sliceHeight, chroma, 1 };
    planes[2] = { planes[1].offset + chroma * ((sliceHeight + 1) / 2),
                  chroma, 1 };
  } else if (colour == colourSemiPlanar || colour == colourFlexible) {
    planes[1] = { (size_t)stride * sliceHeight, (size_t)stride, 2 };
    planes[2] = { planes[1].offset + 1, (size_t)stride, 2 };
  } else {
    ok = false;
  }
  if (!ok)
    vlog.error("Unknown format: %s", AMediaFormat_toString(format));
  AMediaFormat_delete(format);
  haveFormat = ok;
  return ok;
}

bool MediaCodecDecoder::output(int64_t timeoutUs, bool* got)
{
  AMediaCodecBufferInfo info;
  const uint8_t* data;
  size_t size, needed;
  ssize_t index;

  for (;;) {
    index = AMediaCodec_dequeueOutputBuffer(mc, &info, timeoutUs);
    if (index == AMEDIACODEC_INFO_TRY_AGAIN_LATER)
      return true;
    if (index == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED)
      continue;
    if (index == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
      if (!readFormat())
        return false;
      continue;
    }
    if (index < 0)
      return false;
    break;
  }

  if (held >= 0)
    AMediaCodec_releaseOutputBuffer(mc, held, false);
  held = index;
  if (!haveFormat && !readFormat())
    return false;

  data = AMediaCodec_getOutputBuffer(mc, index, &size);
  if (!data)
    return false;
  data += info.offset;
  size -= info.offset;

  current.width = cropRight - cropLeft + 1;
  current.height = cropBottom - cropTop + 1;
  needed = 0;
  for (int i = 0; i < 3; i++) {
    size_t rows = i ? (cropBottom + 2) / 2 : cropBottom + 1;
    size_t columns = i ? (cropRight + 2) / 2 : cropRight + 1;
    size_t end = planes[i].offset + (rows - 1) * planes[i].stride +
                 (columns - 1) * planes[i].step + 1;
    if (end > needed)
      needed = end;
  }
  if (size < needed) {
    vlog.error("Picture is too small: %d, not %d", (int)size, (int)needed);
    memset(&current, 0, sizeof(current));
    return false;
  }

  const uint8_t* start[3];
  for (int i = 0; i < 3; i++)
    start[i] = data + planes[i].offset +
               (i ? cropTop / 2 : cropTop) * planes[i].stride +
               (i ? cropLeft / 2 : cropLeft) * planes[i].step;
  current.y = start[0];
  current.u = start[1];
  current.v = start[2];
  current.yStride = planes[0].stride;
  current.uvStride = planes[1].stride;
  if (planes[1].step == 2) {
    current.v = nullptr;
    if (start[2] < start[1]) {
      size_t width = (current.width + 1) / 2 * 2;
      size_t rows = (current.height + 1) / 2;
      swapped.resize(width * rows);
      for (size_t y = 0; y < rows; y++) {
        const uint8_t* in = start[2] + y * planes[1].stride;
        uint8_t* out = &swapped[y * width];
        for (size_t x = 0; x < width; x += 2) {
          out[x] = in[x + 1];
          out[x + 1] = in[x];
        }
      }
      current.u = swapped.data();
      current.uvStride = width;
    }
  }
  *got = true;
  return true;
}

bool MediaCodecDecoder::decode(const uint8_t* data, size_t len)
{
  ssize_t index;
  size_t size;
  uint8_t* buffer;
  bool got = false;

  // What was too late the last time. There is no use in showing it, but it
  // has to go to make room.
  if (late && !output(0, &got))
    return false;

  index = AMediaCodec_dequeueInputBuffer(mc, 500000);
  if (index < 0)
    return false;
  buffer = AMediaCodec_getInputBuffer(mc, index, &size);
  if (!buffer || size < len)
    return false;
  memcpy(buffer, data, len);
  if (AMediaCodec_queueInputBuffer(mc, index, 0, len, inputs * 16667ull,
                                   0) != AMEDIA_OK)
    return false;
  inputs++;

  // The first picture tells if this decoder gives them out one by one. It
  // also takes longer, as the hardware has to wake up.
  got = false;
  if (!output(inputs == 1 ? 700000 : 150000, &got))
    return false;
  if (!got) {
    if (inputs == 1)
      return false;
    late++;
  } else {
    // There can be more than one after a late one
    for (bool more = late != 0; more; ) {
      more = false;
      if (!output(0, &more))
        return false;
    }
  }
  return current.y != nullptr;
}
