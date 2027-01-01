/* Copyright 2026 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// Captures one display with ScreenCaptureKit into normal memory.

#ifndef __SCREENCAPTURE_H__
#define __SCREENCAPTURE_H__

#include <CoreGraphics/CoreGraphics.h>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include <core/Region.h>

class ScreenCapture {
public:
  // notify is called on a thread of ScreenCaptureKit for every new frame
  // and sound for everything the computer plays, as 48 kHz stereo
  typedef std::function<void(const int16_t*, size_t)> Sound;
  ScreenCapture(CGDirectDisplayID display, int width, int height, int fps,
                const std::function<void()>& notify, const Sound& sound);
  ~ScreenCapture();

  int width() const { return width_; }
  int height() const { return height_; }

  // failed() is true when macOS ended the capture
  bool failed() const { return failed_; }

  // take() returns what changed since the last call, and copies those
  // pixels (BGRX) to dst. stride is in bytes.
  core::Region take(uint8_t* dst, size_t stride);

  // Called from the delegate
  void frame(const uint8_t* src, size_t stride, int w, int h);
  void heard(const float* left, const float* right, size_t frames);
  void stopped() { failed_ = true; notify(); }

private:
  int width_, height_;
  std::function<void()> notify;
  Sound sound;
  std::vector<int16_t> samples;
  std::atomic<bool> failed_;

  std::mutex mutex;
  std::vector<uint8_t> pixels;
  core::Region changed;
  bool first;

  struct Objects;
  Objects* objects;
};

#endif
