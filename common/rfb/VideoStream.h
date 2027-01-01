/* Copyright 2026 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// The video side of one connection: turns damage into encoded frames on a
// thread of its own, so a slow encoder never blocks the desktop.

#ifndef __RFB_VIDEOSTREAM_H__
#define __RFB_VIDEOSTREAM_H__

#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <core/Region.h>

#include <rfb/Stripes.h>
#include <rfb/VideoEncoder.h>

#include <lioncore.h>

namespace rfb {

  class PixelBuffer;

  struct VideoFrame {
    VideoCodec codec;
    bool key;
    uint32_t number;
    uint16_t width, height;
    std::vector<core::Rect> rects;
    std::vector<uint8_t> data;
    unsigned encodeUs;
  };

  class VideoStream {
  public:
    // codecs is a bit mask of 1 << VideoCodec the client can decode
    VideoStream(unsigned codecs, const std::string& encoder, int fps);
    ~VideoStream();

    // All methods are called from the same thread, normally the main one

    // failed() is true when nothing on this machine can encode
    bool failed();
    // busy() is true from submit() until the frame has been taken
    bool busy() const { return inFlight; }

    // damage() notes a change without sending it, for when the client
    // got those pixels in some other way
    void damage(const core::Region& region);

    // submit() copies the changed pixels and starts to encode them.
    // bitrate is what the network can take.
    void submit(const PixelBuffer* pb, const core::Region& changed,
                const PixelBuffer* cursor, const core::Rect& cursorRect,
                double bitrate);

    // take() returns the finished frame, or nullptr if it isn't ready
    std::unique_ptr<VideoFrame> take();

    // requestKey() makes the next frame decodable on its own
    void requestKey() { wantKey = true; }

    // setCongested() stops the picture from getting sharper while the
    // network is struggling
    void setCongested(bool value) { congested = value; }

    const char* encoderName();

  private:
    void worker();
    void resize(int width, int height);
    void copyRegion(const PixelBuffer* pb, const core::Region& region);
    // origin is where pb is in the framebuffer
    void convert(const PixelBuffer* pb, const core::Rect& r,
                 const core::Point& origin);
    void copyCursor(const PixelBuffer* pb, const PixelBuffer* cursor,
                    const core::Rect& r);

  private:
    unsigned codecs;
    std::string wanted;
    int fps;

    std::thread thread;
    std::mutex mutex;
    std::condition_variable wake;
    bool stop, pending;

    // Owned by whoever holds the frame: the worker while one is pending
    std::unique_ptr<VideoEncoder> encoder;
    std::unique_ptr<VideoFrame> job;
    std::unique_ptr<VideoFrame> done;
    bool broken;
    bool encoderPlanar;

    // Only touched by submit() and take()
    bool inFlight;
    bool wantKey;
    bool congested;
    uint32_t nextNumber;
    core::Region stale;
    core::Rect lastCursor;

    int width, height;            // framebuffer
    VideoPicture picture;
    std::vector<uint8_t> storage;

    double jobBitrate;
    lioncore_Quality quality;

    Stripes stripes;

    unsigned frames;
    double bytes, convertMs, encodeMs;
  };

}

#endif
