/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// What is on the screen: the desktop, and the cursor. It outlives a
// connection, so that reconnecting doesn't make everything go dark.
//
// The desktop is a texture. What came in the classic way is uploaded from a
// copy of the framebuffer, and video goes there from the decoder without
// ever being in the memory of the processor.

#ifndef __DISPLAY_H__
#define __DISPLAY_H__

#include <stdint.h>

#include <atomic>
#include <deque>
#include <functional>
#include <mutex>
#include <vector>

#include <core/Region.h>

struct AImage;
struct AImageReader;
struct ANativeWindow;

namespace rfb { class PixelBuffer; }

class Display {
public:
  Display();
  ~Display();

  // From the connection

  void resize(int width, int height);
  void clearVideo();
  void update(const core::Region& changed, const rfb::PixelBuffer* pb);
  bool presentYuv(int width, int height,
                  const uint8_t* y, int yStride,
                  const uint8_t* u, int uStride,
                  const uint8_t* v, int vStride,
                  const core::Rect* rects, int count);
  bool videoYuvReady();
  void setCursor(int width, int height, int hotX, int hotY,
                 const uint8_t* rgba);

  // Video, where owner is whoever has the connection. ready() is called
  // from any thread when there is a new picture.

  ANativeWindow* openVideo(const void* owner, int width, int height,
                           std::function<void()> ready);
  void expectVideo(const void* owner, int64_t time,
                   const core::Region& changed);
  void closeVideo(const void* owner);

  // From the thread that has the GL context

  struct View {
    int width, height;            // of the surface
    float x, y, scale;            // where the desktop is
    float cursorX, cursorY, cursorScale;
    bool cursor;
  };

  // Returns false if parts of the desktop were lost with the old context
  bool contextCreated();
  void render(const View& view);

  // Draws a small picture of everything into 32 bit RGBA
  bool snapshot(uint8_t* out, int width, int height, size_t stride);

private:
  void upload();
  void drawVideo();
  void drawYuvVideo();
  bool checkYuvProgram();
  bool checkRawVideo(const float* part);
  void drawDesktop(const View& view);
  void imageAvailable(AImageReader* reader);
  static void imageCallback(void* context, AImageReader* reader);

  std::mutex lock;
  int width, height;
  std::vector<uint32_t> pixels;
  core::Region dirty;
  bool resized;
  core::Region stale;             // video that isn't in pixels

  // From the decoder
  const void* videoOwner;
  AImageReader* reader;
  std::mutex readyLock;
  std::function<void()> ready;
  struct Expected { int64_t time; core::Region changed; };
  std::deque<Expected> expected;
  AImage *newest, *shown;
  core::Region newestChanged;
  void* shownFence;
  double shownAt, intervalSum, unevenSum;
  unsigned intervals, replaced;

  int cursorWidth, cursorHeight, hotX, hotY;
  std::vector<uint8_t> cursorPixels;
  bool cursorChanged;

  unsigned program, cursorProgram, videoProgram, rawVideoProgram,
    rawPictures, texture, cursorTexture,
    videoTexture, framebuffer, array;
  int textureWidth, textureHeight;
  int uRect, uSize, uScale, uCursorRect, uVideoRect, uVideoPart,
    uRawRect, uRawPart;

  // Software-decoded I420 video, colour converted on the GPU
  std::vector<uint8_t> yuvY, yuvU, yuvV;
  std::vector<uint8_t> yuvPackY, yuvPackU, yuvPackV;
  int yuvWidth, yuvHeight, yuvCWidth, yuvCHeight;
  int yuvTexWidth, yuvTexHeight;
  // Two texture sets avoid overwriting a picture the GPU may still read.
  // Each set remembers what changed since the last time it was used.
  core::Region yuvDirty, yuvValid;
  core::Region yuvPending[2];
  int yuvTexIndex;
  std::atomic<bool> yuvReady;
  unsigned yuvProgram, yuvTexture[2][3];
  int uYuvRect, uYuvPart, uYuvY, uYuvU, uYuvV;
};

#endif
