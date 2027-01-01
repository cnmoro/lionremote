/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// What is on the screen: a copy of the framebuffer that is always complete,
// and the cursor. It outlives a connection, so that reconnecting doesn't
// make everything go dark.

#ifndef __DISPLAY_H__
#define __DISPLAY_H__

#include <stdint.h>

#include <mutex>
#include <vector>

#include <core/Region.h>

namespace rfb { class PixelBuffer; }

class Display {
public:
  Display();

  // From the connection

  void resize(int width, int height);
  void update(const core::Region& changed, const rfb::PixelBuffer* pb);
  void setCursor(int width, int height, int hotX, int hotY,
                 const uint8_t* rgba);

  // From the thread that has the GL context

  struct View {
    int width, height;            // of the surface
    float x, y, scale;            // where the desktop is
    float cursorX, cursorY, cursorScale;
    bool cursor;
  };

  void contextCreated();
  void render(const View& view);

  // Draws a small picture of everything into 32 bit RGBA
  bool snapshot(uint8_t* out, int width, int height, size_t stride);

private:
  void upload();

  std::mutex lock;
  int width, height;
  std::vector<uint32_t> pixels;
  core::Region dirty;
  bool resized;

  int cursorWidth, cursorHeight, hotX, hotY;
  std::vector<uint8_t> cursorPixels;
  bool cursorChanged;

  unsigned program, cursorProgram, texture, cursorTexture, array;
  int textureWidth, textureHeight;
  int uRect, uSize, uScale, uCursorRect;
};

#endif
