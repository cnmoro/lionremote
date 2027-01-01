/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */


// Decodes video straight into a surface, so that no picture has to go
// through the CPU. decode() doesn't wait: pictures come out later, in a
// thread of their own, at the moment they should be seen.

#ifndef __RFB_MEDIACODECSTREAM_H__
#define __RFB_MEDIACODECSTREAM_H__

#include <stddef.h>
#include <stdint.h>

#include <atomic>
#include <map>
#include <mutex>
#include <thread>

#include <core/Region.h>

#include <lioncore.h>

struct AMediaCodec;
struct ANativeWindow;

namespace rfb {

  // Where the pictures go. Each has a time, which is only a name for it.
  class VideoSink {
  public:
    virtual ~VideoSink() {}
    // open() returns where to draw pictures of this size. What it returned
    // before isn't used any more.
    virtual ANativeWindow* open(int width, int height) = 0;
    // expect() announces a picture and what changed in it. Any picture can be
    // missing, and then the next one has those changes as well.
    virtual void expect(int64_t time, const core::Region& changed) = 0;
  };

  class MediaCodecStream {
  public:
    MediaCodecStream(VideoSink* sink);
    ~MediaCodecStream();

    // decode() returns false if this can't be decoded here. made is when the
    // server made the picture, in ms of its own clock.
    bool decode(int codec, bool key, const uint8_t* data, size_t len,
                const core::Region& changed, double made);
    // failed() is true if the decoder turned out not to work
    bool failed();
    void close();

    // setScreen() tells when the screen took a picture, on the steady clock,
    // how long it is until the next one, and how much earlier Android has to
    // have a picture. In ms, and from any thread.
    void setScreen(double refresh, double period, double lead);

    int codec() const { return currentCodec; }

  private:
    void run();

    VideoSink* sink;
    AMediaCodec* mc;
    int currentCodec, width, height;
    std::thread thread;
    std::atomic<bool> stop, broken;

    std::mutex lock;
    struct Input { double made, at; };
    std::map<int64_t, Input> inputs;      // not decoded yet
    int64_t lastTime;
    unsigned pictures, skipped;
    double decodeMs, heldMs;
    double screenRefresh, screenPeriod, screenLead;
    lioncore_Presenter presenter;
    lioncore_Phase phase;
  };

}

#endif
