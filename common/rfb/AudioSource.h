/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// The sound of a desktop, for clients that want to hear it. How it is
// captured depends on the system, and what happens to it after that is
// calculated by sound.blood.

#ifndef __RFB_AUDIOSOURCE_H__
#define __RFB_AUDIOSOURCE_H__

#include <stddef.h>
#include <stdint.h>

#include <list>
#include <memory>
#include <mutex>
#include <vector>

struct lioncore_Feed;

namespace rfb {

  // What one client hears
  class AudioFeed {
  public:
    AudioFeed();
    ~AudioFeed();

    // Takes the values of the QEMU audio messages, and returns false if they
    // make no sense
    bool setFormat(unsigned format, unsigned channels, unsigned rate);

    // Adds 48 kHz stereo. This is called on any thread.
    void put(const int16_t* samples, size_t frames);

    // Replaces data with everything there is, which is nothing if there is
    // silence. Returns whether a stream is going on after that.
    bool take(std::vector<uint8_t>* data);

  private:
    std::mutex mutex;
    std::unique_ptr<lioncore_Feed> feed;
    std::vector<int16_t> ring;
  };

  class AudioSource {
  public:
    AudioSource() {}
    virtual ~AudioSource() {}

    // Sound is only captured while somebody listens
    void add(AudioFeed* feed);
    void remove(AudioFeed* feed);

  protected:
    virtual void start() = 0;
    virtual void stop() = 0;

    // To be called with everything that is captured, on any thread, as
    // 48 kHz stereo
    void captured(const int16_t* samples, size_t frames);

  private:
    AudioSource(const AudioSource&) = delete;
    AudioSource& operator=(const AudioSource&) = delete;

    std::mutex mutex;
    std::list<AudioFeed*> feeds;
  };

}

#endif
