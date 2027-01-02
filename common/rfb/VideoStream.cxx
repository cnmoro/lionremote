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
#include <rfb/LioncoreFast.h>
#include <rfb/VideoStream.h>

using namespace rfb;

static core::LogWriter vlog("VideoStream");

// Constant quality limits. At 14 text is indistinguishable from the
// original at normal viewing distance, at 42 it is barely readable.
static const double BestQuality = 14;
static const double WorstQuality = 42;
// For a picture that doesn't move
static const double FinestQuality = 12;

// As lion/core/motion.blood wants it
static const size_t SeenBytes = 65536;

static double nowMs()
{
  using namespace std::chrono;
  return duration<double, std::milli>(
    steady_clock::now().time_since_epoch()).count();
}

VideoStream::VideoStream(unsigned codecs_, const std::string& encoder_,
                         int fps_, bool lcevcPlanes_)
  : codecs(codecs_), wanted(encoder_), fps(fps_),
    lcevcPlanes(lcevcPlanes_),
    stop(false), averageMs(0), broken(false), encoderPlanar(false),
    inFlight(0), wantKey(true), congested(false), nextNumber(1),
    lastChange(0), lastSoft(0),
    width(0), height(0),
    frames(0), bytes(0), convertMs(0), encodeMs(0)
{
  for (Slot& slot : slots)
    memset(&slot.picture, 0, sizeof(slot.picture));
  lc_quality_init(&quality, BestQuality, WorstQuality, FinestQuality,
                  1920 * 1080);
  seen.assign(SeenBytes, 0);
  seenNext.assign(SeenBytes, 0);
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

bool VideoStream::hardware()
{
  std::lock_guard<std::mutex> lock(mutex);
  return encoder && encoder->hardware();
}

void VideoStream::damage(const core::Region& region)
{
  for (Slot& slot : slots)
    slot.stale.assign_union(region);
  soft.assign_subtract(region);
}

bool VideoStream::unrefined()
{
  if (soft.is_empty())
    return false;
  if (inFlight > 0)
    return true;

  std::lock_guard<std::mutex> lock(mutex);
  if (!broken && !quality.settled)
    return true;
  soft.clear();
  return false;
}

double VideoStream::stillMs()
{
  return nowMs() - lastChange;
}

bool VideoStream::busy()
{
  std::lock_guard<std::mutex> lock(mutex);
  // If the encoder can't keep up, then a second one only adds delay
  if (encoder && encoder->hardware() && averageMs < 1000.0 / fps)
    return inFlight > 1;
  return inFlight > 0;
}

void VideoStream::resize(int width_, int height_)
{
  size_t luma;
  int stride;

  width = width_;
  height = height_;

  {
    std::unique_lock<std::mutex> lock(mutex);
    idle.wait(lock, [this] { return jobs.empty(); });
    averageMs = 0;
    encoder = VideoEncoder::create(codecs, wanted, (width + 1) & ~1,
                                   (height + 1) & ~1, fps, lcevcPlanes);
    broken = !encoder;
    if (broken)
      return;
    encoderPlanar = encoder->planar();
    lc_quality_init(&quality, BestQuality, WorstQuality, FinestQuality,
                    (double)width * height);
  }
  soft.clear();

  for (Slot& slot : slots) {
    VideoPicture& picture = slot.picture;

    picture.width = (width + 1) & ~1;
    picture.height = (height + 1) & ~1;
    picture.planar = encoderPlanar;

    stride = (picture.width + 63) & ~63;
    luma = (size_t)stride * picture.height;
    slot.storage.assign(luma + luma / 2 + 64, 0);
    picture.planes[0] = slot.storage.data();
    picture.strides[0] = stride;
    picture.planes[1] = slot.storage.data() + luma;
    if (encoderPlanar) {
      picture.planes[2] = slot.storage.data() + luma + luma / 4;
      picture.strides[1] = picture.strides[2] = stride / 2;
    } else {
      picture.planes[2] = nullptr;
      picture.strides[1] = stride;
    }
    slot.stale = core::Rect(0, 0, width, height);
  }

  wantKey = true;
}

// Converts one rectangle with even coordinates. It may reach one pixel
// outside the framebuffer when that has an odd size.
void VideoStream::convert(const PixelBuffer* pb, const core::Rect& r,
                          const core::Point& origin,
                          const VideoPicture& picture)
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
    fast::bgrx_to_i420(src, srcSize, srcStride, y, ySize, yStride,
                    picture.planes[1] + uvRow + r.tl.x / 2, uvSize,
                    picture.planes[2] + uvRow + r.tl.x / 2, uvSize,
                    uvStride, w, h);
  } else {
    size_t uvSize = uvStride * (h / 2 - 1) + w;
    fast::bgrx_to_nv12(src, srcSize, srcStride, y, ySize, yStride,
                    picture.planes[1] + uvRow + r.tl.x, uvSize,
                    uvStride, w, h);
  }

  if (blood_last_trap_code() != 0)
    vlog.error("Colour conversion failed: %s", blood_last_trap_msg());
}

void VideoStream::copyRegion(const PixelBuffer* pb, const core::Region& region,
                             const VideoPicture& picture)
{
  std::vector<core::Rect> rects;

  region.get_rects(&rects);
  for (core::Rect r : rects) {
    r.tl.x &= ~1;
    r.tl.y &= ~1;
    r.br.x = (r.br.x + 1) & ~1;
    r.br.y = (r.br.y + 1) & ~1;
    stripes.run(r.height(), [&](int first, int last) {
      convert(pb, {r.tl.x, r.tl.y + first, r.br.x, r.tl.y + last}, {0, 0},
              picture);
    });
  }
}

// The cursor can start at an odd position, and then a bit of what is around
// it is needed as well
void VideoStream::copyCursor(const PixelBuffer* pb, const PixelBuffer* cursor,
                             const core::Rect& r_,
                             const VideoPicture& picture)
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
  convert(&both, even, inside.tl, picture);
}

void VideoStream::submit(const PixelBuffer* pb, const core::Region& changed_,
                         const PixelBuffer* cursor,
                         const core::Rect& cursorRect, double bitrate)
{
  core::Region visible(changed_);
  double now = nowMs();

  // The stream always shows the whole desktop, so bring the parts up to
  // date that reached the client some other way. The client only copies
  // the changed part to the screen, though.
  damage(changed_);

  // While something small keeps moving, the rest gets better as well
  if (now - lastSoft > 100) {
    visible.assign_union(soft);
    lastSoft = now;
  }
  soft.assign_union(changed_);
  lastChange = now;

  start(pb, visible, cursor, cursorRect, bitrate, false);
}

void VideoStream::refine(const PixelBuffer* pb, const PixelBuffer* cursor,
                         const core::Rect& cursorRect, double bitrate)
{
  start(pb, soft, cursor, cursorRect, bitrate, true);
}

void VideoStream::start(const PixelBuffer* pb, const core::Region& visible,
                        const PixelBuffer* cursor,
                        const core::Rect& cursorRect, double bitrate,
                        bool refine)
{
  std::unique_ptr<VideoFrame> frame;
  double started;

  if (pb->width() != width || pb->height() != height) {
    resize(pb->width(), pb->height());
    if (broken)
      return;
    soft = visible;
  }

  Slot& slot = slots[nextNumber % 2];
  slot.stale.assign_intersect(pb->getRect());
  started = nowMs();
  copyRegion(pb, slot.stale, slot.picture);
  convertMs += nowMs() - started;
  slot.stale.clear();

  if (cursor != nullptr && !cursorRect.is_empty()) {
    copyCursor(pb, cursor, cursorRect, slot.picture);
    slot.stale = cursorRect;
  }

  frame.reset(new VideoFrame);
  frame->key = wantKey;
  frame->number = nextNumber++;
  frame->width = width;
  frame->height = height;
  if (visible.numRects() > videoMaxRects)
    frame->rects.push_back(visible.get_bounding_rect());
  else
    visible.get_rects(&frame->rects);
  wantKey = false;
  inFlight++;

  {
    std::lock_guard<std::mutex> lock(mutex);
    jobs.push_back({ std::move(frame), bitrate, refine });
  }
  wake.notify_one();
}

std::unique_ptr<VideoFrame> VideoStream::take()
{
  std::unique_ptr<VideoFrame> frame;

  std::lock_guard<std::mutex> lock(mutex);
  if (broken)
    inFlight = 0;
  if (!done.empty()) {
    frame = std::move(done.front());
    done.pop_front();
    inFlight = std::max(inFlight - 1, 0);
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
    lioncore_Plan plan;
    VideoSettings settings;
    double start, area, novel;
    bool ok, key;

    wake.wait(lock, [this] { return stop || !jobs.empty(); });
    if (stop)
      return;
    // It stays there, as that is what makes the picture ours
    VideoFrame* frame = jobs.front().frame.get();
    double bitrate = jobs.front().bitrate;

    area = 0;
    for (const core::Rect& r : frame->rects)
      area += r.area();
    area /= (double)width * height;

    start = nowMs();
    novel = 1;
    if (!jobs.front().refine && area > 0.1) {
      const VideoPicture& picture = slots[frame->number % 2].picture;
      lock.unlock();
      novel = lc_novelty(picture.planes[0],
                         (size_t)picture.strides[0] * picture.height,
                         picture.strides[0], picture.width, picture.height,
                         seen.data(), seen.size(),
                         seenNext.data(), seenNext.size());
      lock.lock();
      seen.swap(seenNext);
    }
    if (jobs.front().refine && !frame->key)
      plan = lc_quality_refine(&quality, bitrate, fps);
    else
      plan = lc_quality_plan(&quality, start, bitrate, fps,
                             area, novel, frame->key);
    settings.quality = plan.cq;
    settings.bitrate = plan.bitrate;
    settings.buffer = plan.buffer;

    lock.unlock();
    ok = encoder->encode(slots[frame->number % 2].picture, settings,
                         frame->key, &frame->data, &key);
    lock.lock();

    if (!ok) {
      vlog.error("%s failed, falling back to classic encodings",
                 encoder->name());
      broken = true;
      jobs.clear();
      done.clear();
      idle.notify_all();
      continue;
    }

    frame->codec = encoder->codec();
    frame->key = key;
    frame->encodeUs = (unsigned)((nowMs() - start) * 1000);
    lc_quality_result(&quality, frame->data.size(), bitrate, fps,
                      key, congested);
    averageMs += (frame->encodeUs / 1000.0 - averageMs) * 0.1;
    vlog.debug("Frame %u: %s quality %.1f, %u bytes of %.0f Mbit/s, %.0f %% new, "
               "%.1f ms",
               frame->number, key ? "key" : quality.refining ? "refined" : "",
               plan.cq, (unsigned)frame->data.size(), bitrate / 1e6, novel * 100,
               frame->encodeUs / 1000.0);
    done.push_back(std::move(jobs.front().frame));
    jobs.pop_front();
    idle.notify_all();
  }
}
