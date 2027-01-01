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
#include <sys/resource.h>

#include <algorithm>
#include <chrono>
#include <deque>

#include <media/NdkMediaCodec.h>

#include <core/LogWriter.h>

#include <rfb/LionVideoDecoder.h>
#include <rfb/MediaCodecDecoder.h>
#include <rfb/MediaCodecStream.h>

using namespace rfb;

static core::LogWriter vlog("MediaCodec");

// How long a picture may be held back to make up for an uneven network
static const double longestHold = 24;
// How long it takes to draw it
static const double drawTime = 4;
// A decoder has only so many buffers
static const size_t mostHeld = 3;
// Later than this and the decoder keeps pictures to itself, or is stuck
static const double longestDecode = 1000;

static double nowMs()
{
  using namespace std::chrono;
  return duration<double, std::milli>(
    steady_clock::now().time_since_epoch()).count();
}

MediaCodecStream::MediaCodecStream(VideoSink* sink_)
  : sink(sink_), mc(nullptr), currentCodec(-1), width(0), height(0),
    stop(false), broken(false), lastTime(0), pictures(0), skipped(0),
    decodeMs(0), heldMs(0), screenRefresh(0), screenPeriod(0), screenLead(0)
{
  lc_present_init(&presenter);
  lc_phase_init(&phase);
}

MediaCodecStream::~MediaCodecStream()
{
  close();
}

void MediaCodecStream::close()
{
  if (!mc)
    return;
  stop = true;
  thread.join();
  AMediaCodec_stop(mc);
  AMediaCodec_delete(mc);
  mc = nullptr;
  currentCodec = -1;
  inputs.clear();
  if (pictures)
    vlog.info("%u pictures, %u of them skipped, on average %.1f ms to decode "
              "and %.1f ms held back", pictures, skipped, decodeMs / pictures,
              heldMs / pictures);
}

bool MediaCodecStream::decode(int codec, bool key, const uint8_t* data,
                              size_t len, const core::Region& changed,
                              double made)
{
  ssize_t index;
  uint8_t* buffer;
  size_t size;
  int64_t time;

  if (broken || !MediaCodecDecoder::available(codec))
    return false;

  if (key) {
    int w, h;
    if (!VideoDecoder::pictureSize(codec, data, len, &w, &h))
      return false;
    if (!mc || codec != currentCodec || w != width || h != height) {
      ANativeWindow* window;
      close();
      window = sink->open(w, h);
      if (!window)
        return false;
      mc = MediaCodecDecoder::start(codec, w, h, data, len, window);
      if (!mc)
        return false;
      currentCodec = codec;
      width = w;
      height = h;
      pictures = skipped = 0;
      decodeMs = heldMs = 0;
      lc_present_init(&presenter);
      lc_phase_init(&phase);
      stop = false;
      thread = std::thread(&MediaCodecStream::run, this);
    }
  } else if (!mc || codec != currentCodec) {
    return false;
  }

  index = AMediaCodec_dequeueInputBuffer(mc, 300000);
  if (index < 0)
    return false;
  buffer = AMediaCodec_getInputBuffer(mc, index, &size);
  if (!buffer || size < len)
    return false;
  memcpy(buffer, data, len);

  time = std::max(lastTime + 1, (int64_t)(nowMs() * 1000));
  lastTime = time;
  {
    std::lock_guard<std::mutex> guard(lock);
    inputs[time] = { made, nowMs() };
  }
  sink->expect(time, changed);
  return AMediaCodec_queueInputBuffer(mc, index, 0, len, time, 0) ==
         AMEDIA_OK;
}

void MediaCodecStream::setScreen(double refresh, double period, double lead)
{
  std::lock_guard<std::mutex> guard(lock);
  screenRefresh = refresh;
  screenPeriod = period;
  screenLead = std::min(std::max(lead, 0.0), 15.0);
}

bool MediaCodecStream::failed()
{
  std::lock_guard<std::mutex> guard(lock);
  return broken || (!inputs.empty() &&
                    nowMs() - inputs.begin()->second.at > longestDecode);
}

void MediaCodecStream::run()
{
  struct Picture { ssize_t index; double due; };
  std::deque<Picture> waiting;

  // What Android uses for the threads that draw
  setpriority(PRIO_PROCESS, 0, -8);

  while (!stop) {
    AMediaCodecBufferInfo info;
    double now = nowMs(), wait = 20;
    ssize_t index;
    size_t count;

    if (!waiting.empty())
      wait = std::min(wait, std::max(waiting.front().due - now, 0.0));
    index = AMediaCodec_dequeueOutputBuffer(mc, &info, wait * 1000);
    now = nowMs();

    if (index >= 0) {
      std::lock_guard<std::mutex> guard(lock);
      std::map<int64_t, Input>::iterator i =
        inputs.find(info.presentationTimeUs);
      double due = now;
      if (i != inputs.end()) {
        due = lc_present_at(&presenter, i->second.made, now, longestHold);
        if (screenPeriod > 0) {
          double lead = screenLead + drawTime;
          double seen = lc_phase_align(&phase, due + lead, screenRefresh,
                                       screenPeriod);
          due = std::max(now, seen - lead);
        }
        pictures++;
        decodeMs += now - i->second.at;
        heldMs += due - now;
        // Nothing comes out for those before it any more
        inputs.erase(inputs.begin(), ++i);
      }
      waiting.push_back({ index, due });
    } else if (index != AMEDIACODEC_INFO_TRY_AGAIN_LATER &&
               index != AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED &&
               index != AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
      vlog.error("The decoder stopped: %d", (int)index);
      broken = true;
      break;
    }

    count = waiting.size() > mostHeld ? waiting.size() - mostHeld : 0;
    while (count < waiting.size() && waiting[count].due <= now + 0.2)
      count++;
    while (count--) {
      // Only the newest is worth the trouble
      AMediaCodec_releaseOutputBuffer(mc, waiting.front().index, count == 0);
      if (count > 0)
        skipped++;
      waiting.pop_front();
    }
  }

  for (const Picture& p : waiting)
    AMediaCodec_releaseOutputBuffer(mc, p.index, false);
  blood_thread_leave();
}
