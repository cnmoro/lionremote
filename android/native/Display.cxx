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

#include <algorithm>

#include <GLES3/gl3.h>

#include <core/LogWriter.h>

#include <rfb/PixelBuffer.h>

#include "Display.h"

static core::LogWriter vlog("Display");

// A rectangle, given as x, y, width and height from 0 to 1 with y down
static const char* vertexSource = R"(#version 300 es
uniform vec4 rect;
out highp vec2 uv;
void main() {
  uv = vec2(gl_VertexID & 1, gl_VertexID >> 1);
  vec2 pos = rect.xy + uv * rect.zw;
  gl_Position = vec4(pos.x * 2.0 - 1.0, 1.0 - pos.y * 2.0, 0.0, 1.0);
}
)";

// Larger than life, the edges of pixels get no wider than one pixel of the
// screen. That keeps text sharp, without the uneven pixels of GL_NEAREST.
// Smaller, every pixel of the desktop has to count.
static const char* desktopSource = R"(#version 300 es
precision highp float;
uniform sampler2D tex;
uniform vec2 size;
uniform float scale;
in vec2 uv;
out vec4 color;
void main() {
  vec2 p = uv * size;
  vec3 c = vec3(0.0);
  if (scale >= 0.999) {
    vec2 q = p - 0.5;
    vec2 f = fract(q);
    vec2 s = clamp((f - 0.5) * scale + 0.5, 0.0, 1.0);
    c = texture(tex, (floor(q) + s + 0.5) / size).rgb;
  } else {
    int n = scale < 0.4 ? 4 : 2;
    float len = 1.0 / scale;
    for (int i = 0; i < n * n; i++) {
      vec2 o = (vec2(i % n, i / n) + 0.5) / float(n) - 0.5;
      c += texture(tex, (p + o * len) / size).rgb;
    }
    c /= float(n * n);
  }
  color = vec4(c.bgr, 1.0);
}
)";

static const char* cursorSource = R"(#version 300 es
precision mediump float;
uniform sampler2D tex;
in highp vec2 uv;
out vec4 color;
void main() {
  color = texture(tex, uv);
}
)";

// For a server that hides the cursor, as you would be lost without one
static const int dotSize = 7;
static const char* dotShape =
  " ##### "
  "#.....#"
  "#.....#"
  "#.....#"
  "#.....#"
  "#.....#"
  " ##### ";

Display::Display()
  : width(0), height(0), resized(false), cursorWidth(0), cursorHeight(0),
    hotX(0), hotY(0), cursorChanged(false), program(0), cursorProgram(0),
    texture(0), cursorTexture(0), array(0), textureWidth(0),
    textureHeight(0), uRect(0), uSize(0), uScale(0), uCursorRect(0)
{
  setCursor(0, 0, 0, 0, nullptr);
}

void Display::resize(int width_, int height_)
{
  std::lock_guard<std::mutex> guard(lock);
  std::vector<uint32_t> bigger((size_t)width_ * height_, 0xff000000);

  if (width == width_ && height == height_)
    return;
  for (int y = 0; y < std::min(height, height_); y++)
    memcpy(&bigger[(size_t)y * width_], &pixels[(size_t)y * width],
           std::min(width, width_) * 4);
  pixels.swap(bigger);
  width = width_;
  height = height_;
  resized = true;
  dirty.clear();
}

void Display::update(const core::Region& changed, const rfb::PixelBuffer* pb)
{
  std::lock_guard<std::mutex> guard(lock);
  std::vector<core::Rect> rects;
  const core::Rect all(0, 0, width, height);

  changed.get_rects(&rects);
  for (const core::Rect& changedRect : rects) {
    core::Rect r = changedRect.intersect(all);
    const uint8_t* src;
    int stride;

    if (r.is_empty())
      continue;
    src = pb->getBuffer(r, &stride);
    for (int y = r.tl.y; y < r.br.y; y++) {
      memcpy(&pixels[(size_t)y * width + r.tl.x], src, r.width() * 4);
      src += (size_t)stride * 4;
    }
    dirty.assign_union(r);
  }
}

void Display::setCursor(int w, int h, int x, int y, const uint8_t* rgba)
{
  std::lock_guard<std::mutex> guard(lock);
  bool visible = false;

  for (int i = 0; i < w * h; i++)
    visible = visible || rgba[i * 4 + 3] != 0;
  if (visible) {
    cursorPixels.assign(rgba, rgba + (size_t)w * h * 4);
  } else {
    w = h = dotSize;
    x = y = dotSize / 2;
    cursorPixels.assign((size_t)w * h * 4, 0);
    for (int i = 0; i < w * h; i++) {
      memset(&cursorPixels[i * 4], dotShape[i] == '.' ? 255 : 0, 3);
      cursorPixels[i * 4 + 3] = dotShape[i] == ' ' ? 0 : 255;
    }
  }
  cursorWidth = w;
  cursorHeight = h;
  hotX = x;
  hotY = y;
  cursorChanged = true;
}

static unsigned compile(const char* fragmentSource)
{
  unsigned program = glCreateProgram();
  int ok;

  for (int i = 0; i < 2; i++) {
    unsigned shader = glCreateShader(i ? GL_FRAGMENT_SHADER :
                                         GL_VERTEX_SHADER);
    const char* source = i ? fragmentSource : vertexSource;
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    glAttachShader(program, shader);
    glDeleteShader(shader);
  }
  glLinkProgram(program);
  glGetProgramiv(program, GL_LINK_STATUS, &ok);
  if (!ok) {
    char text[1000] = "";
    glGetProgramInfoLog(program, sizeof(text), nullptr, text);
    vlog.error("Shader: %s", text);
  }
  return program;
}

static unsigned makeTexture()
{
  unsigned texture;
  glGenTextures(1, &texture);
  glBindTexture(GL_TEXTURE_2D, texture);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  return texture;
}

void Display::contextCreated()
{
  std::lock_guard<std::mutex> guard(lock);

  // Everything of an older context is gone already
  program = compile(desktopSource);
  cursorProgram = compile(cursorSource);
  uRect = glGetUniformLocation(program, "rect");
  uSize = glGetUniformLocation(program, "size");
  uScale = glGetUniformLocation(program, "scale");
  uCursorRect = glGetUniformLocation(cursorProgram, "rect");
  texture = makeTexture();
  cursorTexture = makeTexture();
  glGenVertexArrays(1, &array);
  textureWidth = textureHeight = 0;
  cursorChanged = true;
}

void Display::upload()
{
  std::vector<core::Rect> rects;

  glBindTexture(GL_TEXTURE_2D, texture);
  if (textureWidth != width || textureHeight != height || resized) {
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, pixels.data());
    textureWidth = width;
    textureHeight = height;
    resized = false;
  } else if (!dirty.is_empty()) {
    dirty.get_rects(&rects);
    // Every call has a price of its own
    if (rects.size() > 24) {
      rects.clear();
      rects.push_back(dirty.get_bounding_rect());
    }
    glPixelStorei(GL_UNPACK_ROW_LENGTH, width);
    for (const core::Rect& r : rects)
      glTexSubImage2D(GL_TEXTURE_2D, 0, r.tl.x, r.tl.y, r.width(),
                      r.height(), GL_RGBA, GL_UNSIGNED_BYTE,
                      &pixels[(size_t)r.tl.y * width + r.tl.x]);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  }
  dirty.clear();

  if (cursorChanged) {
    glBindTexture(GL_TEXTURE_2D, cursorTexture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, cursorWidth, cursorHeight, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, cursorPixels.data());
    cursorChanged = false;
  }
}

void Display::render(const View& view)
{
  std::lock_guard<std::mutex> guard(lock);
  float w = view.width, h = view.height;

  glViewport(0, 0, view.width, view.height);
  glClearColor(0.055f, 0.05f, 0.06f, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  if (width == 0 || height == 0)
    return;

  upload();

  glBindVertexArray(array);
  glDisable(GL_BLEND);
  glUseProgram(program);
  glBindTexture(GL_TEXTURE_2D, texture);
  glUniform4f(uRect, view.x / w, view.y / h, width * view.scale / w,
              height * view.scale / h);
  glUniform2f(uSize, width, height);
  glUniform1f(uScale, view.scale);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

  if (view.cursor) {
    float s = view.cursorScale;
    glEnable(GL_BLEND);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE);
    glUseProgram(cursorProgram);
    glBindTexture(GL_TEXTURE_2D, cursorTexture);
    glUniform4f(uCursorRect, (view.cursorX - hotX * s) / w,
                (view.cursorY - hotY * s) / h, cursorWidth * s / w,
                cursorHeight * s / h);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  }
}

bool Display::snapshot(uint8_t* out, int w, int h, size_t stride)
{
  std::lock_guard<std::mutex> guard(lock);

  if (width == 0 || height == 0 || w <= 0 || h <= 0)
    return false;
  for (int y = 0; y < h; y++) {
    int y0 = (int64_t)y * height / h;
    int y1 = std::max(y0 + 1, (int)((int64_t)(y + 1) * height / h));
    for (int x = 0; x < w; x++) {
      int x0 = (int64_t)x * width / w;
      int x1 = std::max(x0 + 1, (int)((int64_t)(x + 1) * width / w));
      unsigned r = 0, g = 0, b = 0, n = (x1 - x0) * (y1 - y0);
      for (int sy = y0; sy < y1; sy++) {
        for (int sx = x0; sx < x1; sx++) {
          uint32_t p = pixels[(size_t)sy * width + sx];
          r += p >> 16 & 255;
          g += p >> 8 & 255;
          b += p & 255;
        }
      }
      uint8_t* o = out + y * stride + x * 4;
      o[0] = r / n;
      o[1] = g / n;
      o[2] = b / n;
      o[3] = 255;
    }
  }
  return true;
}
