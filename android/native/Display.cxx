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
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <chrono>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <android/hardware_buffer.h>
#include <media/NdkImageReader.h>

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

// Pictures of the decoder can be larger than what is in them, and only the
// driver knows their format
static const char* videoSource = R"(#version 300 es
#extension GL_OES_EGL_image_external_essl3 : require
precision highp float;
uniform samplerExternalOES tex;
uniform vec4 part;
in vec2 uv;
out vec4 color;
void main() {
  color = vec4(texture(tex, part.xy + uv * part.zw).bgr, 1.0);
}
)";

// Drivers don't agree on which matrix they use to make RGB of a picture, and
// the wrong one changes the colours of whatever moves. So where it is possible
// this is done here. It is BT.709 with the limited range, like the server.
static const char* rawVideoSource = R"(#version 300 es
#extension GL_OES_EGL_image_external_essl3 : require
#extension GL_EXT_YUV_target : require
precision highp float;
uniform __samplerExternal2DY2YEXT tex;
uniform vec4 part;
in vec2 uv;
out vec4 color;
void main() {
  vec3 c = texture(tex, part.xy + uv * part.zw).xyz -
           vec3(16.0, 128.0, 128.0) / 255.0;
  float y = c.x * 1.164384;
  vec3 rgb = vec3(y + 1.792741 * c.z,
                  y - 0.213249 * c.y - 0.532909 * c.z,
                  y + 2.112402 * c.y);
  color = vec4(clamp(rgb, 0.0, 1.0).bgr, 1.0);
}
)";

// Software-decoded I420 video: Y, U and V are separate textures and the
// BT.709 limited-range colour conversion happens here, not on the CPU.
static const char* yuvFragmentSource = R"(#version 300 es
precision highp float;
uniform sampler2D texY;
uniform sampler2D texU;
uniform sampler2D texV;
uniform vec4 part;
in highp vec2 uv;
out vec4 color;
void main() {
  vec2 t = part.xy + uv * part.zw;
  float y = (texture(texY, t).r - 16.0 / 255.0) * 1.164384;
  float cb = texture(texU, t).r - 128.0 / 255.0;
  float cr = texture(texV, t).r - 128.0 / 255.0;
  vec3 rgb = vec3(y + 1.792741 * cr,
                  y - 0.213249 * cb - 0.532909 * cr,
                  y + 2.112402 * cb);
  vec3 c = clamp(rgb, 0.0, 1.0);
  color = vec4(c.b, c.g, c.r, 1.0);
}
)";

// Compiles a program from separate vertex and fragment sources.
static unsigned linkProgram(const char* vertex, const char* fragment)
{
  unsigned program = glCreateProgram();
  unsigned shaders[2] = { 0, 0 };
  int ok = 0;
  if (!program)
    return 0;
  for (int i = 0; i < 2; i++) {
    shaders[i] = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
    const char* source = i ? fragment : vertex;
    glShaderSource(shaders[i], 1, &source, nullptr);
    glCompileShader(shaders[i]);
    glGetShaderiv(shaders[i], GL_COMPILE_STATUS, &ok);
    if (!ok) {
      char text[1000] = "";
      glGetShaderInfoLog(shaders[i], sizeof(text), nullptr, text);
      vlog.error("Shader: %s", text);
      glDeleteShader(shaders[i]);
      glDeleteShader(shaders[0]);
      glDeleteProgram(program);
      return 0;
    }
    glAttachShader(program, shaders[i]);
  }
  glLinkProgram(program);
  glGetProgramiv(program, GL_LINK_STATUS, &ok);
  if (!ok) {
    char text[1000] = "";
    glGetProgramInfoLog(program, sizeof(text), nullptr, text);
    vlog.error("Shader: %s", text);
  }
  glDeleteShader(shaders[0]);
  glDeleteShader(shaders[1]);
  if (!ok) {
    glDeleteProgram(program);
    return 0;
  }
  return program;
}

// How many pixels across are compared to see if that works
static const int checkSize = 32;

// For a server that hides the cursor, as you would be lost without one
static const int dotSize = 7;
// One that is drawn, one that waits, and two while a newer one comes in
static const int mostImages = 4;

static double nowMs()
{
  using namespace std::chrono;
  return duration<double, std::milli>(
    steady_clock::now().time_since_epoch()).count();
}

static const char* dotShape =
  " ##### "
  "#.....#"
  "#.....#"
  "#.....#"
  "#.....#"
  "#.....#"
  " ##### ";

Display::Display()
  : width(0), height(0), resized(false), videoOwner(nullptr),
    reader(nullptr), newest(nullptr), shown(nullptr),  shownFence(nullptr),
    shownAt(0), intervalSum(0), unevenSum(0), intervals(0), replaced(0),
    cursorWidth(0), cursorHeight(0),
    hotX(0), hotY(0), cursorChanged(false), program(0), cursorProgram(0),
    videoProgram(0), rawVideoProgram(0), rawPictures(0), texture(0), cursorTexture(0), videoTexture(0),
    framebuffer(0), array(0), textureWidth(0), textureHeight(0), uRect(0),
    uSize(0), uScale(0), uCursorRect(0), uVideoRect(0), uVideoPart(0),
    uRawRect(0), uRawPart(0),
    yuvWidth(0), yuvHeight(0), yuvCWidth(0), yuvCHeight(0),
    yuvTexWidth(0), yuvTexHeight(0), yuvTexIndex(1), yuvReady(false),
    yuvProgram(0), yuvTexture{},
    uYuvRect(0), uYuvPart(0), uYuvY(0), uYuvU(0), uYuvV(0)
{
  setCursor(0, 0, 0, 0, nullptr);
}

Display::~Display()
{
  closeVideo(videoOwner);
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
  yuvDirty.clear();
  yuvValid.clear();
  yuvPending[0].clear();
  yuvPending[1].clear();
  yuvWidth = yuvHeight = yuvCWidth = yuvCHeight = 0;
  yuvTexWidth = yuvTexHeight = 0;
  // Whatever still comes is for the old size
  for (Expected& e : expected)
    e.changed.clear();
  newestChanged.clear();
}

void Display::clearVideo()
{
  std::lock_guard<std::mutex> guard(lock);
  yuvDirty.clear();
  yuvValid.clear();
  yuvPending[0].clear();
  yuvPending[1].clear();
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

  // This is newer than any video until now
  stale.assign_subtract(changed);
  newestChanged.assign_subtract(changed);
  yuvDirty.assign_subtract(changed);
  yuvValid.assign_subtract(changed);
  yuvPending[0].assign_subtract(changed);
  yuvPending[1].assign_subtract(changed);
  for (Expected& e : expected)
    e.changed.assign_subtract(changed);
}

bool Display::presentYuv(int picWidth, int picHeight,
                         const uint8_t* y, int yStride,
                         const uint8_t* u, int uStride,
                         const uint8_t* v, int vStride,
                         const core::Rect* rects, int count)
{
  std::lock_guard<std::mutex> guard(lock);

  if (!yuvReady || yuvProgram == 0)
    return false;
  if (picWidth <= 0 || picHeight <= 0 || width <= 0 || height <= 0)
    return false;
  if ((picWidth & 1) || (picHeight & 1))
    return false;
  if (yuvWidth != picWidth || yuvHeight != picHeight) {
    yuvWidth = picWidth;
    yuvHeight = picHeight;
    yuvCWidth = picWidth / 2;
    yuvCHeight = picHeight / 2;
    yuvY.assign((size_t)yuvWidth * yuvHeight, 0);
    yuvU.assign((size_t)yuvCWidth * yuvCHeight, 0);
    yuvV.assign((size_t)yuvCWidth * yuvCHeight, 0);
    yuvDirty.clear();
    yuvValid.clear();
    yuvPending[0].clear();
    yuvPending[1].clear();
    yuvTexWidth = yuvTexHeight = 0;
  }

  core::Rect bounds(0, 0, std::min(width, yuvWidth),
                    std::min(height, yuvHeight));
  for (int i = 0; i < count; i++) {
    core::Rect r = rects[i].intersect(bounds);
    if (r.is_empty())
      continue;
    int rw = r.width(), rh = r.height();
    for (int row = 0; row < rh; row++) {
      memcpy(&yuvY[(size_t)(r.tl.y + row) * yuvWidth + r.tl.x],
             y + (size_t)(r.tl.y + row) * yStride + r.tl.x, rw);
    }
    int cx0 = r.tl.x / 2, cy0 = r.tl.y / 2;
    int cx1 = (r.br.x + 1) / 2, cy1 = (r.br.y + 1) / 2;
    cx0 = std::max(0, std::min(cx0, yuvCWidth));
    cx1 = std::max(cx0, std::min(cx1, yuvCWidth));
    cy0 = std::max(0, std::min(cy0, yuvCHeight));
    cy1 = std::max(cy0, std::min(cy1, yuvCHeight));
    int cw = cx1 - cx0, ch = cy1 - cy0;
    for (int row = 0; row < ch; row++) {
      memcpy(&yuvU[(size_t)(cy0 + row) * yuvCWidth + cx0],
             u + (size_t)(cy0 + row) * uStride + cx0, cw);
      memcpy(&yuvV[(size_t)(cy0 + row) * yuvCWidth + cx0],
             v + (size_t)(cy0 + row) * vStride + cx0, cw);
    }
    yuvDirty.assign_union(r);
    yuvValid.assign_union(r);
    yuvPending[0].assign_union(r);
    yuvPending[1].assign_union(r);
    stale.assign_union(r);
  }
  return true;
}

ANativeWindow* Display::openVideo(const void* owner, int w, int h,
                                  std::function<void()> ready_)
{
  AImageReader_ImageListener listener = { this, imageCallback };
  AImageReader* fresh = nullptr;
  ANativeWindow* window = nullptr;

  closeVideo(videoOwner);
  if (AImageReader_newWithUsage(w, h, AIMAGE_FORMAT_PRIVATE,
                                AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE,
                                mostImages, &fresh) != AMEDIA_OK) {
    vlog.error("There is no surface for video");
    return nullptr;
  }
  AImageReader_getWindow(fresh, &window);
  {
    std::lock_guard<std::mutex> guard(readyLock);
    ready = std::move(ready_);
  }
  {
    std::lock_guard<std::mutex> guard(lock);
    reader = fresh;
    videoOwner = owner;
  }
  AImageReader_setImageListener(fresh, &listener);
  return window;
}

void Display::expectVideo(const void* owner, int64_t time,
                          const core::Region& changed)
{
  std::lock_guard<std::mutex> guard(lock);

  if (owner != videoOwner)
    return;
  expected.push_back({ time, changed.intersect(
                               core::Rect(0, 0, width, height)) });
  stale.assign_union(expected.back().changed);
}

void Display::closeVideo(const void* owner)
{
  AImageReader* old;

  {
    std::lock_guard<std::mutex> guard(readyLock);
    if (!owner || owner != videoOwner)
      return;
    ready = nullptr;
  }
  {
    std::lock_guard<std::mutex> guard(lock);
    old = reader;
    reader = nullptr;
    videoOwner = nullptr;
    expected.clear();
    newestChanged.clear();
    // The GPU might still read from it, but the buffer isn't ours alone
    if (newest)
      AImage_delete(newest);
    if (shown)
      AImage_delete(shown);
    newest = shown = nullptr;
    if (intervals)
      vlog.info("%u pictures on the screen and %u replaced, %.1f ms apart, "
                "on average %.1f ms off", intervals, replaced,
                intervalSum / intervals, unevenSum / intervals);
    intervals = replaced = 0;
    intervalSum = unevenSum = shownAt = 0;
  }
  // This waits for the callback, which wants the locks
  AImageReader_setImageListener(old, nullptr);
  AImageReader_delete(old);
}

void Display::imageCallback(void* context, AImageReader* reader)
{
  ((Display*)context)->imageAvailable(reader);
}

void Display::imageAvailable(AImageReader* from)
{
  {
    std::lock_guard<std::mutex> guard(lock);
    AImage* image;
    int64_t time = 0;

    if (from != reader)
      return;
    while (AImageReader_acquireNextImage(reader, &image) == AMEDIA_OK) {
      if (newest) {
        AImage_delete(newest);
        replaced++;
      }
      newest = image;
    }
    if (!newest)
      return;
    AImage_getTimestamp(newest, &time);
    while (!expected.empty() && expected.front().time <= time / 1000) {
      newestChanged.assign_union(expected.front().changed);
      expected.pop_front();
    }
  }

  std::lock_guard<std::mutex> guard(readyLock);
  if (ready)
    ready();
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

static bool hasExtension(const char* name)
{
  int count = 0;

  glGetIntegerv(GL_NUM_EXTENSIONS, &count);
  for (int i = 0; i < count; i++) {
    const char* other = (const char*)glGetStringi(GL_EXTENSIONS, i);
    if (other && strcmp(other, name) == 0)
      return true;
  }
  return false;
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

bool Display::contextCreated()
{
  std::lock_guard<std::mutex> guard(lock);
  bool complete = stale.is_empty();

  // Everything of an older context is gone already
  program = compile(desktopSource);
  cursorProgram = compile(cursorSource);
  uRect = glGetUniformLocation(program, "rect");
  uSize = glGetUniformLocation(program, "size");
  uScale = glGetUniformLocation(program, "scale");
  uCursorRect = glGetUniformLocation(cursorProgram, "rect");
  videoProgram = compile(videoSource);
  uVideoRect = glGetUniformLocation(videoProgram, "rect");
  uVideoPart = glGetUniformLocation(videoProgram, "part");
  rawVideoProgram = 0;
  rawPictures = 0;
  if (hasExtension("GL_EXT_YUV_target")) {
    rawVideoProgram = compile(rawVideoSource);
    uRawRect = glGetUniformLocation(rawVideoProgram, "rect");
    uRawPart = glGetUniformLocation(rawVideoProgram, "part");
    if (uRawRect < 0 || uRawPart < 0) {
      glDeleteProgram(rawVideoProgram);
      rawVideoProgram = 0;
    }
  }
  yuvProgram = linkProgram(vertexSource, yuvFragmentSource);
  if (yuvProgram) {
    uYuvRect = glGetUniformLocation(yuvProgram, "rect");
    uYuvPart = glGetUniformLocation(yuvProgram, "part");
    uYuvY = glGetUniformLocation(yuvProgram, "texY");
    uYuvU = glGetUniformLocation(yuvProgram, "texU");
    uYuvV = glGetUniformLocation(yuvProgram, "texV");
  } else {
    uYuvRect = uYuvPart = uYuvY = uYuvU = uYuvV = -1;
  }
  texture = makeTexture();
  cursorTexture = makeTexture();
  for (int set = 0; set < 2; set++) {
    for (int plane = 0; plane < 3; plane++)
      yuvTexture[set][plane] = makeTexture();
  }
  for (int set = 0; set < 2; set++) {
    for (int plane = 0; plane < 3; plane++) {
      glBindTexture(GL_TEXTURE_2D, yuvTexture[set][plane]);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
  }
  yuvTexWidth = yuvTexHeight = 0;
  yuvTexIndex = 1;
  yuvDirty.clear();
  glGenTextures(1, &videoTexture);
  glGenFramebuffers(1, &framebuffer);
  glGenVertexArrays(1, &array);
  yuvReady = checkYuvProgram();
  if (!yuvReady) {
    if (yuvProgram)
      glDeleteProgram(yuvProgram);
    yuvProgram = 0;
    yuvDirty.clear();
    yuvPending[0].clear();
    yuvPending[1].clear();
  } else if (yuvWidth > 0 && !yuvValid.is_empty()) {
    // The new context has none of the pictures that were shown before
    yuvDirty.assign_union(yuvValid);
    yuvPending[0].assign_union(yuvValid);
    yuvPending[1].assign_union(yuvValid);
  }
  textureWidth = textureHeight = 0;
  cursorChanged = true;
  shownFence = nullptr;
  return complete;
}

void Display::upload()
{
  std::vector<core::Rect> rects;

  glBindTexture(GL_TEXTURE_2D, texture);
  if (textureWidth == 0 || width == 0) {
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, pixels.data());
    textureWidth = width;
    textureHeight = height;
    resized = false;
  } else if (resized) {
    // Only the texture has everything
    unsigned bigger = makeTexture(), from;
    int w = std::min(width, textureWidth);
    int h = std::min(height, textureHeight);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, nullptr);
    glGenFramebuffers(1, &from);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, from);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, texture, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, bigger, 0);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT,
                      GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &from);
    glDeleteTextures(1, &texture);
    texture = bigger;
    textureWidth = width;
    textureHeight = height;
    resized = false;
    glBindTexture(GL_TEXTURE_2D, texture);
  }

  if (!dirty.is_empty()) {
    core::Rect bounds = dirty.get_bounding_rect();
    dirty.get_rects(&rects);
    // Every call has a price of its own
    if (rects.size() > 24 && stale.intersect(bounds).is_empty()) {
      rects.clear();
      rects.push_back(bounds);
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

// Copies what changed from the newest picture of the decoder

// Whether our own colours are close to those of the driver. The matrix may
// be another one, but anything beyond that means that it doesn't work here.
bool Display::checkRawVideo(const float* part)
{
  std::vector<uint8_t> pictures[2];
  unsigned target, small;
  int different = 0;

  small = makeTexture();
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, checkSize, checkSize, 0, GL_RGBA,
               GL_UNSIGNED_BYTE, nullptr);
  glGenFramebuffers(1, &target);
  glBindFramebuffer(GL_FRAMEBUFFER, target);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                         GL_TEXTURE_2D, small, 0);
  glViewport(0, 0, checkSize, checkSize);
  glBindVertexArray(array);
  glDisable(GL_BLEND);
  for (int i = 0; i < 2; i++) {
    pictures[i].resize(checkSize * checkSize * 4);
    glUseProgram(i ? rawVideoProgram : videoProgram);
    glUniform4f(i ? uRawRect : uVideoRect, 0, 0, 1, 1);
    glUniform4fv(i ? uRawPart : uVideoPart, 1, part);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glReadPixels(0, 0, checkSize, checkSize, GL_RGBA, GL_UNSIGNED_BYTE,
                 pictures[i].data());
  }
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &target);
  glDeleteTextures(1, &small);

  for (size_t i = 0; i < pictures[0].size(); i += 4) {
    int most = 0;
    for (int j = 0; j < 3; j++)
      most = std::max(most, abs(pictures[0][i + j] - pictures[1][i + j]));
    if (most > 48)
      different++;
  }
  return glGetError() == GL_NO_ERROR &&
         different * 20 <= checkSize * checkSize;
}

void Display::drawVideo()
{
  static const PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC getClientBuffer =
    (PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC)
      eglGetProcAddress("eglGetNativeClientBufferANDROID");
  static const PFNEGLCREATEIMAGEKHRPROC createImage =
    (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
  static const PFNEGLDESTROYIMAGEKHRPROC destroyImage =
    (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
  static const PFNGLEGLIMAGETARGETTEXTURE2DOESPROC imageTarget =
    (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)
      eglGetProcAddress("glEGLImageTargetTexture2DOES");

  const EGLint attributes[] = { EGL_NONE };
  AHardwareBuffer* buffer = nullptr;
  AHardwareBuffer_Desc desc;
  AImageCropRect crop;
  std::vector<core::Rect> rects;
  EGLImageKHR image;
  double now;
  bool raw;

  if (!newest)
    return;
  if (shownFence) {
    glClientWaitSync((GLsync)shownFence, GL_SYNC_FLUSH_COMMANDS_BIT,
                     20000000);
    glDeleteSync((GLsync)shownFence);
    shownFence = nullptr;
  }
  if (shown)
    AImage_delete(shown);
  shown = newest;
  newest = nullptr;

  now = nowMs();
  // Longer than this and nothing was moving
  if (now - shownAt < 100) {
    double average = intervals ? intervalSum / intervals : now - shownAt;
    intervals++;
    intervalSum += now - shownAt;
    unevenSum += fabs(now - shownAt - average);
  }
  shownAt = now;

  if (newestChanged.is_empty() ||
      AImage_getHardwareBuffer(shown, &buffer) != AMEDIA_OK)
    return;
  AHardwareBuffer_describe(buffer, &desc);
  if (AImage_getCropRect(shown, &crop) != AMEDIA_OK ||
      crop.right <= crop.left || crop.bottom <= crop.top)
    crop = { 0, 0, (int)desc.width, (int)desc.height };

  image = createImage(eglGetCurrentDisplay(), EGL_NO_CONTEXT,
                      EGL_NATIVE_BUFFER_ANDROID, getClientBuffer(buffer),
                      attributes);
  if (image == EGL_NO_IMAGE_KHR) {
    vlog.error("The GPU can't use the picture: 0x%x", eglGetError());
    return;
  }
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_EXTERNAL_OES, videoTexture);
  glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER,
                  GL_NEAREST);
  glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER,
                  GL_NEAREST);
  glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S,
                  GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T,
                  GL_CLAMP_TO_EDGE);
  imageTarget(GL_TEXTURE_EXTERNAL_OES, image);

  // Some decoders give out RGB
  raw = rawVideoProgram != 0 &&
        desc.format != AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM &&
        desc.format != AHARDWAREBUFFER_FORMAT_R8G8B8X8_UNORM;
  if (!raw && rawPictures == 0) {
    vlog.info("The colours of video are up to the %s, format 0x%x",
              rawVideoProgram ? "decoder" : "driver", desc.format);
    rawPictures = 1;
  }
  // The first picture can be all grey, so that isn't the only one to look at
  if (raw) {
    unsigned n = rawPictures++;
    if (n == 0 || n == 30 || n == 300) {
      const float part[4] = {
        (float)crop.left / desc.width, (float)crop.top / desc.height,
        (float)(crop.right - crop.left) / desc.width,
        (float)(crop.bottom - crop.top) / desc.height };
      raw = checkRawVideo(part);
      if (!raw) {
        vlog.error("Can't make RGB of video here, leaving it to the driver");
        glDeleteProgram(rawVideoProgram);
        rawVideoProgram = 0;
      } else if (n == 0) {
        vlog.info("Making RGB of video here, from format 0x%x", desc.format);
      }
    }
  }

  glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                         GL_TEXTURE_2D, texture, 0);
  glViewport(0, 0, width, height);
  glBindVertexArray(array);
  glDisable(GL_BLEND);
  glUseProgram(raw ? rawVideoProgram : videoProgram);
  newestChanged.get_rects(&rects);
  for (const core::Rect& r : rects) {
    // The first row of a texture is the lowest one for GL
    float y = (float)r.tl.y / height, h = (float)r.height() / height;
    glUniform4f(raw ? uRawRect : uVideoRect, (float)r.tl.x / width, 1 - y,
                (float)r.width() / width, -h);
    glUniform4f(raw ? uRawPart : uVideoPart,
                (float)(crop.left + r.tl.x) / desc.width,
                (float)(crop.top + r.tl.y) / desc.height,
                (float)r.width() / desc.width,
                (float)r.height() / desc.height);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  }
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  newestChanged.clear();
  shownFence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
  destroyImage(eglGetCurrentDisplay(), image);
}

bool Display::videoYuvReady()
{
  return yuvReady;
}

bool Display::checkYuvProgram()
{
  unsigned texY = 0, texU = 0, texV = 0, outTex = 0, fbo = 0;
  const int size = 8;
  uint8_t pixels[8 * 8 * 4];
  bool ok = false;

  if (!yuvProgram)
    return false;
  while (glGetError() != GL_NO_ERROR) {}

  glGenTextures(1, &texY);
  glGenTextures(1, &texU);
  glGenTextures(1, &texV);
  glGenTextures(1, &outTex);
  glGenFramebuffers(1, &fbo);
  if (!texY || !texU || !texV || !outTex || !fbo)
    goto done;

  for (unsigned t : { texY, texU, texV }) {
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  }
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  {
    uint8_t y[8 * 8], uv[4 * 4];
    for (int row = 0; row < size; row++)
      for (int x = 0; x < size; x++)
        y[row * size + x] = row < size / 2 ? 40 : 200;
    memset(uv, 128, sizeof(uv));
    glBindTexture(GL_TEXTURE_2D, texY);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, size, size, 0, GL_RED,
                 GL_UNSIGNED_BYTE, y);
    glBindTexture(GL_TEXTURE_2D, texU);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, size / 2, size / 2, 0, GL_RED,
                 GL_UNSIGNED_BYTE, uv);
    glBindTexture(GL_TEXTURE_2D, texV);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, size / 2, size / 2, 0, GL_RED,
                 GL_UNSIGNED_BYTE, uv);
  }
  glBindTexture(GL_TEXTURE_2D, outTex);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, size, size, 0, GL_RGBA,
               GL_UNSIGNED_BYTE, nullptr);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                         GL_TEXTURE_2D, outTex, 0);
  if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
    goto done;
  glViewport(0, 0, size, size);
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_BLEND);
  glBindVertexArray(array);
  glUseProgram(yuvProgram);
  glUniform1i(uYuvY, 0);
  glUniform1i(uYuvU, 1);
  glUniform1i(uYuvV, 2);
  glUniform4f(uYuvRect, 0, 1, 1, -1);
  glUniform4f(uYuvPart, 0, 0, 1, 1);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, texY);
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, texU);
  glActiveTexture(GL_TEXTURE2);
  glBindTexture(GL_TEXTURE_2D, texV);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glReadPixels(0, 0, size, size, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
  glPixelStorei(GL_PACK_ALIGNMENT, 4);
  if (glGetError() == GL_NO_ERROR) {
    const uint8_t* dark = &pixels[(1 * size + size / 2) * 4];
    const uint8_t* light = &pixels[(6 * size + size / 2) * 4];
    int diff = (int)light[0] - (int)dark[0];
    ok = dark[0] < 160 && light[0] > 80 && diff > 40 &&
         abs((int)dark[0] - (int)dark[1]) <= 32 &&
         abs((int)dark[1] - (int)dark[2]) <= 32 &&
         abs((int)light[0] - (int)light[1]) <= 32 &&
         abs((int)light[1] - (int)light[2]) <= 32;
  }
done:
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glActiveTexture(GL_TEXTURE0);
  if (fbo)
    glDeleteFramebuffers(1, &fbo);
  if (outTex)
    glDeleteTextures(1, &outTex);
  if (texY)
    glDeleteTextures(1, &texY);
  if (texU)
    glDeleteTextures(1, &texU);
  if (texV)
    glDeleteTextures(1, &texV);
  while (glGetError() != GL_NO_ERROR) {}
  if (ok)
    vlog.info("Using GPU YUV video path");
  else
    vlog.error("GPU YUV video is not usable, falling back to CPU conversion");
  return ok;
}

void Display::drawYuvVideo()
{
  std::vector<core::Rect> rects;
  int set;
  unsigned texY, texU, texV;
  core::Region* pending;

  if (yuvWidth == 0 || yuvHeight == 0 || yuvDirty.is_empty() ||
      !yuvReady || yuvProgram == 0)
    return;
  // Alternate texture sets so the upload never touches the set that the
  // previous frame may still be sampling while the GPU finishes it.
  set = (yuvTexIndex + 1) & 1;
  pending = &yuvPending[set];
  if (pending->is_empty())
    *pending = yuvDirty;
  pending->get_rects(&rects);
  if (rects.empty()) {
    yuvDirty.clear();
    return;
  }
  while (glGetError() != GL_NO_ERROR) {}
  texY = yuvTexture[set][0];
  texU = yuvTexture[set][1];
  texV = yuvTexture[set][2];

  glActiveTexture(GL_TEXTURE0);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  glBindTexture(GL_TEXTURE_2D, texY);
  if (yuvTexWidth != yuvWidth || yuvTexHeight != yuvHeight) {
    for (int i = 0; i < 2; i++) {
      glBindTexture(GL_TEXTURE_2D, yuvTexture[i][0]);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, yuvWidth, yuvHeight, 0,
                   GL_RED, GL_UNSIGNED_BYTE, nullptr);
      glBindTexture(GL_TEXTURE_2D, yuvTexture[i][1]);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, yuvCWidth, yuvCHeight, 0,
                   GL_RED, GL_UNSIGNED_BYTE, nullptr);
      glBindTexture(GL_TEXTURE_2D, yuvTexture[i][2]);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, yuvCWidth, yuvCHeight, 0,
                   GL_RED, GL_UNSIGNED_BYTE, nullptr);
    }
    yuvTexWidth = yuvWidth;
    yuvTexHeight = yuvHeight;
  }
  for (const core::Rect& r : rects) {
    int rw = r.width(), rh = r.height();
    const uint8_t* y;
    if (r.tl.x == 0 && rw == yuvWidth) {
      y = &yuvY[(size_t)r.tl.y * yuvWidth];
    } else {
      yuvPackY.resize((size_t)rw * rh);
      for (int row = 0; row < rh; row++)
        memcpy(&yuvPackY[(size_t)row * rw],
               &yuvY[(size_t)(r.tl.y + row) * yuvWidth + r.tl.x], rw);
      y = yuvPackY.data();
    }
    glBindTexture(GL_TEXTURE_2D, texY);
    glTexSubImage2D(GL_TEXTURE_2D, 0, r.tl.x, r.tl.y, rw, rh,
                    GL_RED, GL_UNSIGNED_BYTE, y);

    int cx0 = r.tl.x / 2, cy0 = r.tl.y / 2;
    int cx1 = (r.br.x + 1) / 2, cy1 = (r.br.y + 1) / 2;
    int cw = cx1 - cx0, ch = cy1 - cy0;
    if (cw > 0 && ch > 0) {
      const uint8_t *up, *vp;
      if (cx0 == 0 && cw == yuvCWidth) {
        up = &yuvU[(size_t)cy0 * yuvCWidth];
        vp = &yuvV[(size_t)cy0 * yuvCWidth];
      } else {
        yuvPackU.resize((size_t)cw * ch);
        yuvPackV.resize((size_t)cw * ch);
        for (int row = 0; row < ch; row++) {
          memcpy(&yuvPackU[(size_t)row * cw],
                 &yuvU[(size_t)(cy0 + row) * yuvCWidth + cx0], cw);
          memcpy(&yuvPackV[(size_t)row * cw],
                 &yuvV[(size_t)(cy0 + row) * yuvCWidth + cx0], cw);
        }
        up = yuvPackU.data();
        vp = yuvPackV.data();
      }
      glBindTexture(GL_TEXTURE_2D, texU);
      glTexSubImage2D(GL_TEXTURE_2D, 0, cx0, cy0, cw, ch,
                      GL_RED, GL_UNSIGNED_BYTE, up);
      glBindTexture(GL_TEXTURE_2D, texV);
      glTexSubImage2D(GL_TEXTURE_2D, 0, cx0, cy0, cw, ch,
                      GL_RED, GL_UNSIGNED_BYTE, vp);
    }
  }

  glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                         GL_TEXTURE_2D, texture, 0);
  bool complete =
    glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  if (complete) {
    glViewport(0, 0, width, height);
    glBindVertexArray(array);
    glDisable(GL_BLEND);
    glUseProgram(yuvProgram);
    glUniform1i(uYuvY, 0);
    glUniform1i(uYuvU, 1);
    glUniform1i(uYuvV, 2);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texY);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, texU);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, texV);
    for (const core::Rect& r : rects) {
      float y = (float)r.tl.y / height, h = (float)r.height() / height;
      glUniform4f(uYuvRect, (float)r.tl.x / width, 1 - y,
                  (float)r.width() / width, -h);
      glUniform4f(uYuvPart, (float)r.tl.x / yuvWidth,
                  (float)r.tl.y / yuvHeight,
                  (float)r.width() / yuvWidth,
                  (float)r.height() / yuvHeight);
      glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
  }
  GLenum err = complete ? glGetError() : GL_INVALID_FRAMEBUFFER_OPERATION;
  glActiveTexture(GL_TEXTURE0);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  if (err != GL_NO_ERROR) {
    vlog.error("GPU YUV video failed (0x%x), falling back to CPU conversion",
               err);
    yuvReady = false;
    yuvDirty.clear();
    yuvValid.clear();
    yuvPending[0].clear();
    yuvPending[1].clear();
    return;
  }
  yuvTexIndex = set;
  pending->clear();
  yuvDirty.clear();
}

void Display::render(const View& view)
{
  std::lock_guard<std::mutex> guard(lock);

  if (width != 0 && height != 0) {
    upload();
    drawVideo();
    drawYuvVideo();
  }
  drawDesktop(view);
}

void Display::drawDesktop(const View& view)
{
  float w = view.width, h = view.height;

  glViewport(0, 0, view.width, view.height);
  glClearColor(0.055f, 0.05f, 0.06f, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  if (width == 0 || height == 0)
    return;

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
  unsigned target, small;
  bool ok;

  if (width == 0 || height == 0 || w <= 0 || h <= 0 ||
      textureWidth == 0 || eglGetCurrentContext() == EGL_NO_CONTEXT)
    return false;
  upload();
  drawVideo();
  drawYuvVideo();

  small = makeTexture();
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA,
               GL_UNSIGNED_BYTE, nullptr);
  glGenFramebuffers(1, &target);
  glBindFramebuffer(GL_FRAMEBUFFER, target);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                         GL_TEXTURE_2D, small, 0);
  ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  if (ok) {
    std::vector<uint8_t> rows((size_t)w * h * 4);
    View view = { w, h, 0, 0, (float)w / width, 0, 0, 1, false };
    drawDesktop(view);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rows.data());
    ok = glGetError() == GL_NO_ERROR;
    for (int y = 0; y < h; y++)
      memcpy(out + y * stride, &rows[(size_t)(h - 1 - y) * w * 4],
             (size_t)w * 4);
  }
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &target);
  glDeleteTextures(1, &small);
  return ok;
}
