/* Copyright 2026 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// The hardware encoder in every Mac, used directly because FFmpeg can't
// change the quality or the bitrate while it runs.

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <math.h>
#include <string.h>

#include <algorithm>

#include <VideoToolbox/VideoToolbox.h>

#include <core/LogWriter.h>

#include <rfb/VideoToolboxEncoder.h>

using namespace rfb;

static core::LogWriter vlog("VideoToolbox");

namespace {

  class VideoToolboxEncoder : public VideoEncoder {
  public:
    VideoToolboxEncoder(VideoCodec codec, int width, int height, int fps);
    ~VideoToolboxEncoder() override;

    bool open();

    VideoCodec codec() const override { return codec_; }
    const char* name() const override { return "videotoolbox"; }
    bool hardware() const override { return true; }
    bool planar() const override { return false; }

    bool encode(const VideoPicture& picture, const VideoSettings& settings,
                bool forceKey, std::vector<uint8_t>* out, bool* key) override;

  private:
    static void encoded(void* self, void* frame, OSStatus status,
                        VTEncodeInfoFlags flags, CMSampleBufferRef sample);
    void append(CMSampleBufferRef sample);
    void applySettings(const VideoSettings& settings);
    void set(CFStringRef key, double value);

    VideoCodec codec_;
    int width, height, fps;
    VTCompressionSessionRef session;
    int64_t pts;
    double lastQuality, lastBitrate;

    // Written by the callback, which is done before encode() returns
    std::vector<uint8_t>* output;
    bool gotKey, failed;
  };

}

VideoToolboxEncoder::VideoToolboxEncoder(VideoCodec codec, int width_,
                                         int height_, int fps_)
  : codec_(codec), width(width_), height(height_), fps(fps_),
    session(nullptr), pts(0), lastQuality(-1), lastBitrate(-1),
    output(nullptr), gotKey(false), failed(false)
{
}

VideoToolboxEncoder::~VideoToolboxEncoder()
{
  if (session) {
    VTCompressionSessionInvalidate(session);
    CFRelease(session);
  }
}

void VideoToolboxEncoder::set(CFStringRef key, double value)
{
  CFNumberRef number = CFNumberCreate(nullptr, kCFNumberDoubleType, &value);
  VTSessionSetProperty(session, key, number);
  CFRelease(number);
}

bool VideoToolboxEncoder::open()
{
  const void *specKeys[1], *specValues[1];
  const void *attrKeys[2], *attrValues[2];
  CFDictionaryRef spec, attributes, surface;
  CFNumberRef format;
  int32_t nv12 = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
  OSStatus status;

  specKeys[0] =
    kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder;
  specValues[0] = kCFBooleanTrue;
  spec = CFDictionaryCreate(nullptr, specKeys, specValues, 1,
                            &kCFTypeDictionaryKeyCallBacks,
                            &kCFTypeDictionaryValueCallBacks);

  format = CFNumberCreate(nullptr, kCFNumberSInt32Type, &nv12);
  surface = CFDictionaryCreate(nullptr, nullptr, nullptr, 0,
                               &kCFTypeDictionaryKeyCallBacks,
                               &kCFTypeDictionaryValueCallBacks);
  attrKeys[0] = kCVPixelBufferPixelFormatTypeKey;
  attrValues[0] = format;
  attrKeys[1] = kCVPixelBufferIOSurfacePropertiesKey;
  attrValues[1] = surface;
  attributes = CFDictionaryCreate(nullptr, attrKeys, attrValues, 2,
                                  &kCFTypeDictionaryKeyCallBacks,
                                  &kCFTypeDictionaryValueCallBacks);

  status = VTCompressionSessionCreate(nullptr, width, height,
                                      codec_ == videoCodecHEVC ?
                                        kCMVideoCodecType_HEVC :
                                        kCMVideoCodecType_H264,
                                      spec, attributes, nullptr,
                                      encoded, this, &session);
  CFRelease(attributes);
  CFRelease(surface);
  CFRelease(format);
  CFRelease(spec);
  if (status != noErr) {
    session = nullptr;
    return false;
  }

  VTSessionSetProperty(session, kVTCompressionPropertyKey_RealTime,
                       kCFBooleanTrue);
  VTSessionSetProperty(session,
                       kVTCompressionPropertyKey_AllowFrameReordering,
                       kCFBooleanFalse);
  VTSessionSetProperty(
    session,
    kVTCompressionPropertyKey_PrioritizeEncodingSpeedOverQuality,
    kCFBooleanTrue);
  VTSessionSetProperty(session, kVTCompressionPropertyKey_ProfileLevel,
                       codec_ == videoCodecHEVC ?
                         kVTProfileLevel_HEVC_Main_AutoLevel :
                         kVTProfileLevel_H264_High_AutoLevel);
  VTSessionSetProperty(session, kVTCompressionPropertyKey_ColorPrimaries,
                       kCMFormatDescriptionColorPrimaries_ITU_R_709_2);
  VTSessionSetProperty(session, kVTCompressionPropertyKey_TransferFunction,
                       kCMFormatDescriptionTransferFunction_ITU_R_709_2);
  VTSessionSetProperty(session, kVTCompressionPropertyKey_YCbCrMatrix,
                       kCMFormatDescriptionYCbCrMatrix_ITU_R_709_2);
  // Key frames are only sent when somebody needs one
  set(kVTCompressionPropertyKey_MaxKeyFrameInterval, 1 << 20);
  set(kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration, 1e6);
  set(kVTCompressionPropertyKey_ExpectedFrameRate, fps);
  set(kVTCompressionPropertyKey_MaxFrameDelayCount, 0);

  return VTCompressionSessionPrepareToEncodeFrames(session) == noErr;
}

void VideoToolboxEncoder::applySettings(const VideoSettings& settings)
{
  if (fabs(settings.quality - lastQuality) >= 0.5) {
    // Our scale is the quantizer of H.264: 16 is nearly perfect
    double quality = 0.9 - (settings.quality - 16) * 0.02;
    set(kVTCompressionPropertyKey_Quality,
        std::min(std::max(quality, 0.1), 0.95));
    lastQuality = settings.quality;
  }

  if (fabs(settings.bitrate - lastBitrate) > lastBitrate * 0.05) {
    // At most this many bytes in this many seconds
    double bytes = settings.bitrate / 8 / 4, seconds = 0.25;
    const void* limit[2];
    CFArrayRef limits;

    limit[0] = CFNumberCreate(nullptr, kCFNumberDoubleType, &bytes);
    limit[1] = CFNumberCreate(nullptr, kCFNumberDoubleType, &seconds);
    limits = CFArrayCreate(nullptr, limit, 2, &kCFTypeArrayCallBacks);
    VTSessionSetProperty(session, kVTCompressionPropertyKey_DataRateLimits,
                         limits);
    CFRelease(limits);
    CFRelease(limit[0]);
    CFRelease(limit[1]);
    lastBitrate = settings.bitrate;
  }
}

void VideoToolboxEncoder::encoded(void* self_, void*, OSStatus status,
                                  VTEncodeInfoFlags flags,
                                  CMSampleBufferRef sample)
{
  VideoToolboxEncoder* self = (VideoToolboxEncoder*)self_;

  if (status != noErr || (flags & kVTEncodeInfo_FrameDropped) || !sample)
    self->failed = true;
  else
    self->append(sample);
}

// VideoToolbox puts a length before every NAL unit and keeps the parameter
// sets apart. Everybody else wants start codes and everything in one stream.
void VideoToolboxEncoder::append(CMSampleBufferRef sample)
{
  static const uint8_t startCode[4] = { 0, 0, 0, 1 };

  CFArrayRef attachments;
  CMBlockBufferRef block;
  size_t pos, size;

  gotKey = true;
  attachments = CMSampleBufferGetSampleAttachmentsArray(sample, false);
  if (attachments && CFArrayGetCount(attachments) > 0) {
    CFDictionaryRef first =
      (CFDictionaryRef)CFArrayGetValueAtIndex(attachments, 0);
    CFBooleanRef notSync = (CFBooleanRef)
      CFDictionaryGetValue(first, kCMSampleAttachmentKey_NotSync);
    gotKey = !(notSync && CFBooleanGetValue(notSync));
  }

  if (gotKey) {
    CMFormatDescriptionRef format = CMSampleBufferGetFormatDescription(sample);
    size_t count = 1;
    for (size_t i = 0; i < count; i++) {
      const uint8_t* set_;
      size_t length;
      OSStatus status;

      if (codec_ == videoCodecHEVC)
        status = CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(
                   format, i, &set_, &length, &count, nullptr);
      else
        status = CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
                   format, i, &set_, &length, &count, nullptr);
      if (status != noErr) {
        failed = true;
        return;
      }
      output->insert(output->end(), startCode, startCode + 4);
      output->insert(output->end(), set_, set_ + length);
    }
  }

  block = CMSampleBufferGetDataBuffer(sample);
  size = CMBlockBufferGetDataLength(block);
  pos = output->size();
  output->resize(pos + size);
  if (CMBlockBufferCopyDataBytes(block, 0, size, output->data() + pos) !=
      noErr) {
    failed = true;
    return;
  }

  while (size >= 4) {
    uint8_t* p = output->data() + pos;
    size_t length = (size_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
    if (length > size - 4) {
      failed = true;
      return;
    }
    memcpy(p, startCode, 4);
    pos += length + 4;
    size -= length + 4;
  }
}

bool VideoToolboxEncoder::encode(const VideoPicture& picture,
                                 const VideoSettings& settings, bool forceKey,
                                 std::vector<uint8_t>* out, bool* key)
{
  CVPixelBufferPoolRef pool;
  CVPixelBufferRef buffer;
  CFDictionaryRef options;
  OSStatus status;
  CMTime time;

  out->clear();
  *key = false;

  applySettings(settings);

  pool = VTCompressionSessionGetPixelBufferPool(session);
  if (!pool ||
      CVPixelBufferPoolCreatePixelBuffer(nullptr, pool, &buffer) !=
        kCVReturnSuccess)
    return false;

  CVPixelBufferLockBaseAddress(buffer, 0);
  for (int plane = 0; plane < 2; plane++) {
    uint8_t* dst =
      (uint8_t*)CVPixelBufferGetBaseAddressOfPlane(buffer, plane);
    size_t stride = CVPixelBufferGetBytesPerRowOfPlane(buffer, plane);
    const uint8_t* src = picture.planes[plane];
    for (int y = 0; y < (plane ? height / 2 : height); y++) {
      memcpy(dst, src, width);
      dst += stride;
      src += picture.strides[plane];
    }
  }
  CVPixelBufferUnlockBaseAddress(buffer, 0);

  options = nullptr;
  if (forceKey) {
    const void* k = kVTEncodeFrameOptionKey_ForceKeyFrame;
    const void* v = kCFBooleanTrue;
    options = CFDictionaryCreate(nullptr, &k, &v, 1,
                                 &kCFTypeDictionaryKeyCallBacks,
                                 &kCFTypeDictionaryValueCallBacks);
  }

  output = out;
  failed = gotKey = false;
  time = CMTimeMake(pts++, fps);
  status = VTCompressionSessionEncodeFrame(session, buffer, time,
                                           kCMTimeInvalid, options,
                                           nullptr, nullptr);
  CVPixelBufferRelease(buffer);
  if (options)
    CFRelease(options);
  if (status == noErr)
    status = VTCompressionSessionCompleteFrames(session, time);
  output = nullptr;

  if (status != noErr) {
    vlog.error("Encoding failed (%d)", (int)status);
    return false;
  }

  *key = gotKey;
  return !failed && !out->empty();
}

std::unique_ptr<VideoEncoder> rfb::createVideoToolboxEncoder(VideoCodec codec,
                                                             int width,
                                                             int height,
                                                             int fps)
{
  std::unique_ptr<VideoToolboxEncoder> encoder;

  encoder.reset(new VideoToolboxEncoder(codec, width, height, fps));
  if (!encoder->open())
    return nullptr;
  return std::unique_ptr<VideoEncoder>(encoder.release());
}
