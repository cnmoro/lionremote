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

#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include <string.h>

#include <algorithm>
#include <stdexcept>

#include <core/LogWriter.h>

#include <lioncore.h>

#include "ScreenCapture.h"

static core::LogWriter vlog("ScreenCapture");

static const int tileSize = 64;

@interface LionStreamOutput : NSObject <SCStreamOutput, SCStreamDelegate>
@property (nonatomic, assign) ScreenCapture* capture;
@end

@implementation LionStreamOutput

- (void)stream:(SCStream*)stream
    didOutputSampleBuffer:(CMSampleBufferRef)sample
                   ofType:(SCStreamOutputType)type
{
  CVImageBufferRef buffer;

  if (@available(macOS 13.0, *)) {
    if (type == SCStreamOutputTypeAudio) {
      [self heard:sample];
      return;
    }
  }
  if (type != SCStreamOutputTypeScreen || !CMSampleBufferIsValid(sample))
    return;
  // Frames without new content have no picture
  buffer = CMSampleBufferGetImageBuffer(sample);
  if (buffer == nullptr)
    return;

  CVPixelBufferLockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly);
  @synchronized (self) {
    if (self.capture)
      self.capture->frame(
        (const uint8_t*)CVPixelBufferGetBaseAddress(buffer),
        CVPixelBufferGetBytesPerRow(buffer),
        (int)CVPixelBufferGetWidth(buffer),
        (int)CVPixelBufferGetHeight(buffer));
  }
  CVPixelBufferUnlockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly);
}

- (void)heard:(CMSampleBufferRef)sample
{
  // Both sides are apart, but that isn't promised
  struct { AudioBufferList list; AudioBuffer more; } space;
  const AudioStreamBasicDescription* format;
  CMBlockBufferRef block = nullptr;
  CMItemCount frames;

  if (!CMSampleBufferIsValid(sample))
    return;
  frames = CMSampleBufferGetNumSamples(sample);
  format = CMAudioFormatDescriptionGetStreamBasicDescription(
    CMSampleBufferGetFormatDescription(sample));
  if (!format || frames <= 0 || format->mBitsPerChannel != 32 ||
      !(format->mFormatFlags & kAudioFormatFlagIsFloat) ||
      !(format->mFormatFlags & kAudioFormatFlagIsNonInterleaved))
    return;
  if (CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(
        sample, nullptr, &space.list, sizeof(space), nullptr, nullptr,
        kCMSampleBufferFlag_AudioBufferList_Assure16ByteAlignment,
        &block) != noErr)
    return;

  const AudioBuffer* buffers = space.list.mBuffers;
  int other = space.list.mNumberBuffers > 1 ? 1 : 0;
  if (space.list.mNumberBuffers > 0 &&
      buffers[0].mDataByteSize >= frames * sizeof(float)) {
    @synchronized (self) {
      if (self.capture)
        self.capture->heard((const float*)buffers[0].mData,
                            (const float*)buffers[other].mData, frames);
    }
  }
  CFRelease(block);
}

- (void)stream:(SCStream*)stream didStopWithError:(NSError*)error
{
  vlog.error("Capture stopped: %s", error.localizedDescription.UTF8String);
  @synchronized (self) {
    if (self.capture)
      self.capture->stopped();
  }
}

@end

struct ScreenCapture::Objects {
  SCStream* stream;
  LionStreamOutput* output;
  dispatch_queue_t queue;
};

ScreenCapture::ScreenCapture(CGDirectDisplayID display, int width, int height,
                             int fps, const std::function<void()>& notify_,
                             const Sound& sound_)
  : width_(width), height_(height), notify(notify_), sound(sound_),
    failed_(false),
    pixels((size_t)width * height * 4), first(true), objects(nullptr)
{
  dispatch_semaphore_t done = dispatch_semaphore_create(0);
  dispatch_time_t limit = dispatch_time(DISPATCH_TIME_NOW,
                                        10 * NSEC_PER_SEC);
  __block SCShareableContent* content = nil;
  __block NSError* problem = nil;

  [SCShareableContent
    getShareableContentExcludingDesktopWindows:NO
                           onScreenWindowsOnly:YES
                             completionHandler:^(SCShareableContent* c,
                                                 NSError* e) {
    content = c;
    problem = e;
    dispatch_semaphore_signal(done);
  }];
  if (dispatch_semaphore_wait(done, limit) != 0)
    throw std::runtime_error("macOS did not answer about the screen");
  if (content == nil)
    throw std::runtime_error(problem.localizedDescription.UTF8String);

  SCDisplay* found = nil;
  for (SCDisplay* d in content.displays) {
    if (d.displayID == display)
      found = d;
  }
  if (found == nil)
    throw std::runtime_error("The display can't be captured");

  SCContentFilter* filter =
    [[SCContentFilter alloc] initWithDisplay:found excludingWindows:@[]];
  SCStreamConfiguration* config = [[SCStreamConfiguration alloc] init];
  config.width = width;
  config.height = height;
  config.minimumFrameInterval = CMTimeMake(1, fps);
  config.pixelFormat = kCVPixelFormatType_32BGRA;
  config.colorSpaceName = kCGColorSpaceSRGB;
  config.showsCursor = NO;
  config.queueDepth = 4;
  bool audio = false;
  if (@available(macOS 13.0, *)) {
    audio = (bool)sound;
    config.capturesAudio = audio;
    config.sampleRate = 48000;
    config.channelCount = 2;
    config.excludesCurrentProcessAudio = YES;
  }

  objects = new Objects;
  objects->output = [[LionStreamOutput alloc] init];
  objects->output.capture = this;
  objects->queue = dispatch_queue_create(
    "lionremote.capture",
    dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL,
                                            QOS_CLASS_USER_INTERACTIVE, 0));
  objects->stream = [[SCStream alloc] initWithFilter:filter
                                       configuration:config
                                            delegate:objects->output];

  NSError* error = nil;
  [objects->stream addStreamOutput:objects->output
                              type:SCStreamOutputTypeScreen
                sampleHandlerQueue:objects->queue
                             error:&error];
  problem = error;
  if (@available(macOS 13.0, *)) {
    // The screen matters more, so go on without it
    if (audio && ![objects->stream addStreamOutput:objects->output
                                              type:SCStreamOutputTypeAudio
                                sampleHandlerQueue:dispatch_queue_create(
                                                     "lionremote.sound",
                                                     DISPATCH_QUEUE_SERIAL)
                                             error:&error])
      vlog.error("No sound: %s", error.localizedDescription.UTF8String);
  }
  if (problem == nil) {
    [objects->stream startCaptureWithCompletionHandler:^(NSError* e) {
      problem = e;
      dispatch_semaphore_signal(done);
    }];
    dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW,
                                                10 * NSEC_PER_SEC));
  }
  if (problem != nil) {
    std::string message = problem.localizedDescription.UTF8String;
    objects->output.capture = nullptr;
    delete objects;
    throw std::runtime_error(message);
  }
}

ScreenCapture::~ScreenCapture()
{
  dispatch_semaphore_t done = dispatch_semaphore_create(0);

  @synchronized (objects->output) {
    objects->output.capture = nullptr;
  }
  [objects->stream stopCaptureWithCompletionHandler:^(NSError*) {
    dispatch_semaphore_signal(done);
  }];
  dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW,
                                              2 * NSEC_PER_SEC));
  delete objects;
}

// ScreenCaptureKit has a list of changed areas, but those are often much
// larger than what really changed. Comparing is cheap and exact.
void ScreenCapture::frame(const uint8_t* src, size_t stride, int w, int h)
{
  size_t own = (size_t)width_ * 4;
  core::Region dirty;

  w = std::min(w, width_);
  h = std::min(h, height_);

  {
    std::lock_guard<std::mutex> lock(mutex);

    for (int y = 0; y < h; y += tileSize) {
      int th = std::min(tileSize, h - y);
      int start = -1;
      for (int x = 0; x <= w; x += tileSize) {
        int tw = std::min(tileSize, w - x);
        bool differs = false;
        for (int row = y; tw > 0 && row < y + th && !differs; row++)
          differs = memcmp(&pixels[row * own + x * 4],
                           src + row * stride + x * 4, tw * 4) != 0;
        if (tw > 0 && (differs || first)) {
          for (int row = y; row < y + th; row++)
            memcpy(&pixels[row * own + x * 4],
                   src + row * stride + x * 4, tw * 4);
          if (start < 0)
            start = x;
        } else if (start >= 0) {
          dirty.assign_union(core::Rect(start, y, std::min(x, w), y + th));
          start = -1;
        }
      }
      if (start >= 0)
        dirty.assign_union(core::Rect(start, y, w, y + th));
    }
    first = false;
    changed.assign_union(dirty);
  }

  if (!dirty.is_empty())
    notify();
}

void ScreenCapture::heard(const float* left, const float* right,
                          size_t frames)
{
  samples.resize(frames * 2);
  lc_sound_join(left, frames, right, frames, samples.data(), samples.size());
  sound(samples.data(), frames);
}

core::Region ScreenCapture::take(uint8_t* dst, size_t stride)
{
  std::lock_guard<std::mutex> lock(mutex);
  std::vector<core::Rect> rects;
  core::Region result = changed;
  size_t own = (size_t)width_ * 4;

  changed.clear();
  result.get_rects(&rects);
  for (const core::Rect& r : rects) {
    for (int y = r.tl.y; y < r.br.y; y++)
      memcpy(dst + y * stride + r.tl.x * 4, &pixels[y * own + r.tl.x * 4],
             r.width() * 4);
  }
  return result;
}
