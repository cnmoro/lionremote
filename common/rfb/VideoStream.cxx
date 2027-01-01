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
#include <chrono>

#include <core/LogWriter.h>
#include <core/i18n.h>

#include <rfb/PixelBuffer.h>
#include <rfb/VideoStream.h>

using namespace rfb;

static core::LogWriter vlog("VideoStream");

// Constant quality limits. At 16 text is indistinguishable from the
// original at normal viewing distance, at 42 it is barely readable.
static const double BestQuality = 16;
static const double WorstQuality = 42;

static double nowMs()
{
  using namespace std::chrono;
  return duration<double, std::milli>(
    steady_clock::now().time_since_epoch()).count();
}

VideoStream::VideoStream(unsigned codecs_, const std::string& encoder_,
                         int fps_)
  : codecs(codecs_), wanted(encoder_), fps(fps_),
    stop(false), pending(false), broken(false), encoderPlanar(false),
    inFlight(false), wantKey(true), congested(false), nextNumber(1),
    width(0), height(0), jobBitrate(0),
    frames(0), bytes(0), convertMs(0), encodeMs(0)
{
  memset(&picture, 0, sizeof(picture));
  lc_quality_init(&quality, BestQuality, WorstQuality);
  thread = std::thread(&VideoStream::worker, this);
}

VideoStream::~VideoStream()
{
  {
    std::lock_guard<std::mutex> lock(mutex);
    stop = true;
  }
  wake.notify_one();
  thread.join();

  if (frames > 0)
    vlog.info(_("%u video frames, on average %.1f KiB, %.1f ms to convert "
                "and %.1f ms to encode"), frames, bytes / 1024 / frames,
              convertMs / frames, encodeMs / frames);
}

bool VideoStream::failed()
{
  std::lock_guard<std::mutex> lock(mutex);
  return broken;
}

const char* VideoStream::encoderName()
{
  std::lock_guard<std::mutex> lock(mutex);
  return encoder ? encoder->name() : "none";
}

void VideoStream::damage(const core::Region& region)
{
  stale.assign_union(region);
}

void VideoStream::resize(int width_, int height_)
{
  size_t luma;
  int stride;

  width = width_;
  height = height_;

  {
    // The worker is idle, or we wouldn't be here
    std::lock_guard<std::mutex> lock(mutex);
    encoder = VideoEncoder::create(codecs, wanted, (width + 1) & ~1,
                                   (height + 1) & ~1, fps);
    broken = !encoder;
    if (broken)
      return;
    encoderPlanar = encoder->planar();
  }

  picture.width = (width + 1) & ~1;
  picture.height = (height + 1) & ~1;
  picture.planar = encoderPlanar;

  stride = (picture.width + 63) & ~63;
  luma = (size_t)stride * picture.height;
  storage.assign(luma + luma / 2 + 64, 0);
  picture.planes[0] = storage.data();
  picture.strides[0] = stride;
  picture.planes[1] = storage.data() + luma;
  if (encoderPlanar) {
    picture.planes[2] = storage.data() + luma + luma / 4;
    picture.strides[1] = picture.strides[2] = stride / 2;
  } else {
    picture.planes[2] = nullptr;
    picture.strides[1] = stride;
  }

  wantKey = true;
}

// Converts one rectangle with even coordinates. It may reach one pixel
// outside the framebuffer when that has an odd size.
void VideoStream::convert(const PixelBuffer* pb, const core::Rect& r,
                          const core::Point& origin)
{
  static const PixelFormat bgrx(32, 24, false, true, 255, 255, 255, 16, 8, 0);

  std::vector<uint8_t> line;
  core::Rect inside, aligned;
  const uint8_t* src;
  int stride;
  size_t srcStride, srcSize;
  int w, h;

  aligned = r.translate(origin.negate());
  inside = aligned.intersect(pb->getRect());
  if (inside.is_empty())
    return;
  w = r.width();
  h = r.height();

  src = pb->getBuffer(inside, &stride);
  srcStride = (size_t)stride * (pb->getPF().bpp / 8);

  if (!(pb->getPF() == bgrx) || inside != aligned) {
    // Uncommon format or an odd edge: go through a temporary copy
    line.resize((size_t)w * h * 4);
    bgrx.bufferFromBuffer(line.data(), pb->getPF(), src,
                          inside.width(), inside.height(), w, stride);
    if (inside.width() < w) {
      for (int y = 0; y < inside.height(); y++)
        memcpy(&line[((size_t)y * w + w - 1) * 4],
               &line[((size_t)y * w + w - 2) * 4], 4);
    }
    if (inside.height() < h)
      memcpy(&line[(size_t)(h - 1) * w * 4],
             &line[(size_t)(h - 2) * w * 4], (size_t)w * 4);
    src = line.data();
    srcStride = (size_t)w * 4;
  }
  srcSize = srcStride * (h - 1) + (size_t)w * 4;

  uint8_t* y = picture.planes[0] + (size_t)r.tl.y * picture.strides[0] + r.tl.x;
  size_t yStride = picture.strides[0];
  size_t ySize = yStride * (h - 1) + w;
  size_t uvStride = picture.strides[1];
  size_t uvRow = (size_t)(r.tl.y / 2) * uvStride;

  if (picture.planar) {
    size_t uvSize = uvStride * (h / 2 - 1) + w / 2;
    lc_bgrx_to_i420(src, srcSize, srcStride, y, ySize, yStride,
                    picture.planes[1] + uvRow + r.tl.x / 2, uvSize,
                    picture.planes[2] + uvRow + r.tl.x / 2, uvSize,
                    uvStride, w, h);
  } else {
    size_t uvSize = uvStride * (h / 2 - 1) + w;
    lc_bgrx_to_nv12(src, srcSize, srcStride, y, ySize, yStride,
                    picture.planes[1] + uvRow + r.tl.x, uvSize,
                    uvStride, w, h);
  }

  if (blood_last_trap_code() != 0)
    vlog.error("Colour conversion failed: %s", blood_last_trap_msg());
}

void VideoStream::copyRegion(const PixelBuffer* pb, const core::Region& region)
{
  std::vector<core::Rect> rects;

  region.get_rects(&rects);
  for (core::Rect r : rects) {
    r.tl.x &= ~1;
    r.tl.y &= ~1;
    r.br.x = (r.br.x + 1) & ~1;
    r.br.y = (r.br.y + 1) & ~1;
    stripes.run(r.height(), [&](int first, int last) {
      convert(pb, {r.tl.x, r.tl.y + first, r.br.x, r.tl.y + last}, {0, 0});
    });
  }
}

// The cursor can start at an odd position, and then a bit of what is around
// it is needed as well
void VideoStream::copyCursor(const PixelBuffer* pb, const PixelBuffer* cursor,
                             const core::Rect& r_)
{
  core::Rect r, even, inside;
  const uint8_t* src;
  int stride;

  r = r_.intersect(pb->getRect());
  if (r.is_empty())
    return;
  even.setXYWH(r.tl.x & ~1, r.tl.y & ~1, 0, 0);
  even.br.x = (r.br.x + 1) & ~1;
  even.br.y = (r.br.y + 1) & ~1;
  inside = even.intersect(pb->getRect());

  ManagedPixelBuffer both(pb->getPF(), inside.width(), inside.height());
  src = pb->getBuffer(inside, &stride);
  both.imageRect(both.getRect(), src, stride);
  src = cursor->getBuffer(r, &stride);
  both.imageRect(cursor->getPF(), r.translate(inside.tl.negate()), src,
                 stride);
  convert(&both, even, inside.tl);
}

void VideoStream::submit(const PixelBuffer* pb, const core::Region& changed_,
                         const PixelBuffer* cursor,
                         const core::Rect& cursorRect, double bitrate)
{
  std::unique_ptr<VideoFrame> frame;
  core::Region changed(changed_);
  double started;

  if (pb->width() != width || pb->height() != height) {
    resize(pb->width(), pb->height());
    if (broken)
      return;
    stale.assign_union(pb->getRect());
    lastCursor.clear();
  }

  // The stream always shows the whole desktop, so bring the parts up to
  // date that reached the client some other way. The client only copies
  // the changed part to the screen, though.
  stale.assign_union(changed);
  stale.assign_union(lastCursor);
  stale.assign_intersect(pb->getRect());
  started = nowMs();
  copyRegion(pb, stale);
  convertMs += nowMs() - started;
  stale.clear();

  lastCursor.clear();
  if (cursor != nullptr && !cursorRect.is_empty()) {
    copyCursor(pb, cursor, cursorRect);
    lastCursor = cursorRect;
  }

  frame.reset(new VideoFrame);
  frame->key = wantKey;
  frame->number = nextNumber++;
  frame->width = width;
  frame->height = height;
  if (changed.numRects() > videoMaxRects)
    frame->rects.push_back(changed.get_bounding_rect());
  else
    changed.get_rects(&frame->rects);
  wantKey = false;
  inFlight = true;

  {
    std::lock_guard<std::mutex> lock(mutex);
    job = std::move(frame);
    jobBitrate = bitrate;
    pending = true;
  }
  wake.notify_one();
}

std::unique_ptr<VideoFrame> VideoStream::take()
{
  std::unique_ptr<VideoFrame> frame;

  std::lock_guard<std::mutex> lock(mutex);
  if (broken && !pending)
    inFlight = false;
  if (done) {
    frame = std::move(done);
    inFlight = false;
    frames++;
    bytes += frame->data.size();
    encodeMs += frame->encodeUs / 1000.0;
  }
  return frame;
}

void VideoStream::worker()
{
  std::unique_lock<std::mutex> lock(mutex);

  while (true) {
    std::unique_ptr<VideoFrame> frame;
    lioncore_Plan plan;
    VideoSettings settings;
    double start, area;
    bool ok, key;

    wake.wait(lock, [this] { return stop || pending; });
    if (stop)
      return;
    frame = std::move(job);

    area = 0;
    for (const core::Rect& r : frame->rects)
      area += r.area();
    area /= (double)width * height;

    start = nowMs();
    plan = lc_quality_plan(&quality, start, jobBitrate, fps,
                           area, frame->key);
    settings.quality = plan.cq;
    settings.bitrate = plan.bitrate;
    settings.buffer = plan.buffer;

    lock.unlock();
    ok = encoder->encode(picture, settings, frame->key, &frame->data, &key);
    lock.lock();

    pending = false;
    if (!ok) {
      vlog.error("%s failed, falling back to classic encodings",
                 encoder->name());
      broken = true;
      continue;
    }

    frame->codec = encoder->codec();
    frame->key = key;
    frame->encodeUs = (unsigned)((nowMs() - start) * 1000);
    lc_quality_result(&quality, frame->data.size(), jobBitrate, fps,
                      key, congested);
    done = std::move(frame);
  }
}
