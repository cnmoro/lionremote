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
#include <deque>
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
    VideoStream(unsigned codecs, const std::string& encoder, int fps,
                bool lcevcPlanes = false);
    ~VideoStream();

    // All methods are called from the same thread, normally the main one

    // failed() is true when nothing on this machine can encode
    bool failed();
    // active() is true from submit() until the last frame has been taken
    bool active() const { return inFlight > 0; }
    // busy() is true when another frame would just have to wait. A fast
    // encoder can work on one frame while the next one is prepared.
    bool busy();

    // damage() notes a change without sending it, for when the client
    // got those pixels in some other way
    void damage(const core::Region& region);

    // submit() copies the changed pixels and starts to encode them.
    // bitrate is what the network can take.
    void submit(const PixelBuffer* pb, const core::Region& changed,
                const PixelBuffer* cursor, const core::Rect& cursorRect,
                double bitrate);

    // refine() sends the picture that the client already has once more,
    // only sharper. To be repeated for as long as unrefined() is true.
    void refine(const PixelBuffer* pb, const PixelBuffer* cursor,
                const core::Rect& cursorRect, double bitrate);
    bool unrefined();
    // refineAll() starts that over, for the whole picture
    void refineAll() { soft = core::Rect(0, 0, width, height); }
    // stillMs() is how long ago the last change was submitted
    double stillMs();
    double frameMs() { return 1000.0 / fps; }

    // take() returns the finished frame, or nullptr if it isn't ready
    std::unique_ptr<VideoFrame> take();

    // requestKey() makes the next frame decodable on its own
    void requestKey() { wantKey = true; }

    // setCongested() stops the picture from getting sharper while the
    // network is struggling
    void setCongested(bool value) { congested = value; }

    const char* encoderName();
    // hardware() is false until there is an encoder
    bool hardware();

  private:
    void start(const PixelBuffer* pb, const core::Region& visible,
               const PixelBuffer* cursor, const core::Rect& cursorRect,
               double bitrate, bool refine);
    void worker();
    void resize(int width, int height);
    void copyRegion(const PixelBuffer* pb, const core::Region& region,
                    const VideoPicture& picture);
    // origin is where pb is in the framebuffer
    void convert(const PixelBuffer* pb, const core::Rect& r,
                 const core::Point& origin, const VideoPicture& picture);
    void copyCursor(const PixelBuffer* pb, const PixelBuffer* cursor,
                    const core::Rect& r, const VideoPicture& picture);

  private:
    unsigned codecs;
    std::string wanted;
    int fps;
    bool lcevcPlanes;

    std::thread thread;
    std::mutex mutex;
    std::condition_variable wake;
    std::condition_variable idle;
    bool stop;

    // The worker uses the encoder and the picture of the first job
    std::unique_ptr<VideoEncoder> encoder;
    struct Job {
      std::unique_ptr<VideoFrame> frame;
      double bitrate;
      bool refine;
    };
    std::deque<Job> jobs;
    std::deque<std::unique_ptr<VideoFrame>> done;
    double averageMs;             // for encoding one
    bool broken;
    bool encoderPlanar;

    // Only touched by submit() and take()
    int inFlight;
    bool wantKey;
    bool congested;
    uint32_t nextNumber;
    core::Region soft;            // not at its best on the client
    double lastChange, lastSoft;

    int width, height;            // framebuffer
    // Two pictures, used in turns
    struct Slot {
      VideoPicture picture;
      std::vector<uint8_t> storage;
      core::Region stale;         // not up to date
    };
    Slot slots[2];

    lioncore_Quality quality;
    std::vector<uint8_t> seen, seenNext;  // by lc_novelty()

    Stripes stripes;

    unsigned frames;
    double bytes, convertMs, encodeMs;
  };

}

#endif
